/* tests/test_file_commit.c: the save commit of src/runtime_file.c (a save file is written to a copy that replaces it
 * when closed) under the faults that must never cost the player the save they had: a write that fails part way (a
 * full disk), a target held by another program for a moment, one held for good, and a reader with delete sharing.
 * runtime_file.c is compiled in with the few runtime functions it calls stubbed.
 *   file-commit-test <scratch folder> */
#define _GNU_SOURCE
#include "../src/runtime_file.c"

#include <assert.h>

/* ---- the runtime's side ---------------------------------------------------------------------------------------- */
static int notices;
static int guest_errno_value;
int runtime_guest_errno(int e) { return e; }
int *runtime_errno(void) { return &guest_errno_value; }
int runtime_skip_intro(void) { return 0; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    (void)table; (void)count; (void)nid;
    return 0;
}
void bbgpu_save_failed_notice(const char *file, const char *why) {
    ++notices;
    printf("notice: %s (%s)\n", file, why);
}

/* ---- helpers ------------------------------------------------------------------------------------------------------ */
static int failures;
static void check(int ok, const char *what) {
    if (!ok) {
        ++failures;
        printf("FAIL: %s\n", what);
    }
}
static char dir[600];
static void host_path(const char *name, char *out, size_t size) { snprintf(out, size, "%s/%s", dir, name); }
static long read_host(const char *name, char *out, size_t size) {
    char path[700];
    host_path(name, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    long n = (long)fread(out, 1, size - 1, f);
    fclose(f);
    out[n] = 0;
    return n;
}
static int exists_host(const char *name) {
    char path[700];
    HostStat st;
    host_path(name, path, sizeof(path));
    return !host_stat(path, &st);
}
/* No .bbtmp left in the folder. */
static int no_temps(void) {
    DIR *d = opendir(dir);
    int clean = 1;
    for (struct dirent *e; d && (e = readdir(d));)
        if (ends_with(e->d_name, ".bbtmp")) clean = 0;
    if (d) closedir(d);
    return clean;
}
#define GUEST_WRONLY 1
#define GUEST_CREAT 0x200
#define GUEST_TRUNC 0x400
/* The game saves `text` as USR-DATA (a whole new file); returns close()'s result. */
static int64_t save(const char *text) {
    int64_t fd = runtime_file_open("/savedata0/USR-DATA", GUEST_WRONLY | GUEST_CREAT | GUEST_TRUNC, 0644);
    assert(fd >= 3);
    assert(runtime_file_write((int)fd, text, strlen(text)) == (int64_t)strlen(text));
    return runtime_file_close((int)fd);
}
/* What the game reads back as USR-DATA. */
static void load(char *out, size_t size) {
    int64_t fd = runtime_file_open("/savedata0/USR-DATA", 0, 0);
    out[0] = 0;
    if (fd < 0) return;
    int64_t n = runtime_file_read((int)fd, out, size - 1);
    out[n > 0 ? n : 0] = 0;
    runtime_file_close((int)fd);
}

#ifdef _WIN32
static HANDLE hold(const char *name, DWORD share) {
    char path[700];
    host_path(name, path, sizeof(path));
    return CreateFileA(path, GENERIC_READ, share, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
}
static DWORD WINAPI release_later(void *handle) {
    Sleep(300);
    CloseHandle((HANDLE)handle);
    return 0;
}
#endif

int main(int argc, char **argv) {
    if (argc < 2) {
        printf("usage: file-commit-test <scratch folder>\n");
        return 2;
    }
    snprintf(dir, sizeof(dir), "%s/savedata", argv[1]);
    mkdir(argv[1], 0755);
    mkdir(dir, 0755);
    char path[700], text[256];
    host_path("USR-DATA", path, sizeof(path));
    unlink(path);
    host_path("USR-DATA" RUNTIME_FILE_PENDING, path, sizeof(path));
    unlink(path);
    assert(!runtime_file_mount("/savedata0", dir));

    /* 1. A save written whole replaces the file. */
    check(save("good save") == 0, "1 a whole save commits");
    check(read_host("USR-DATA", text, sizeof(text)) == 9 && !strcmp(text, "good save"), "1 the file is the new save");
    check(no_temps(), "1 no copy left");

    /* 2. A write that fails part way (here: from memory the system cannot read, as a full disk fails a write): the
     *    copy is never committed, close() says so, the old save stays, the player is told once. */
    {
        int64_t fd = runtime_file_open("/savedata0/USR-DATA", GUEST_WRONLY | GUEST_TRUNC, 0);
        assert(fd >= 3);
        assert(runtime_file_write((int)fd, "cut", 3) == 3);
#ifdef _WIN32
        void *unreadable = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
#else
        void *unreadable = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
        check(runtime_file_write((int)fd, unreadable, 4096) < 0, "2 the failing write reports an error");
        check(runtime_file_close((int)fd) < 0, "2 close() reports the save as not written");
        check(read_host("USR-DATA", text, sizeof(text)) == 9 && !strcmp(text, "good save"),
              "2 the old save is kept whole");
        check(no_temps(), "2 the failed copy is removed");
        check(notices == 1, "2 the player is told");
        check(save("second save") == 0, "2 the next save commits");
        check(notices == 1, "2 told only once a session");
    }

    /* 3. A short write (fewer bytes than asked: a full disk) counts as a failed one. */
    {
        int64_t fd = runtime_file_open("/savedata0/USR-DATA", GUEST_WRONLY | GUEST_TRUNC, 0);
        assert(fd >= 3);
        assert(runtime_file_write((int)fd, "short", 5) == 5);
        errno = ENOSPC;
        check_write((int)fd, 5, 10);   /* (as a write of 10 bytes that wrote 5) */
        check(runtime_file_close((int)fd) < 0, "3 a copy written short is not committed");
        check(read_host("USR-DATA", text, sizeof(text)) > 0 && !strcmp(text, "second save"), "3 the old save stays");
    }

#ifdef _WIN32
    /* 4. A reader with delete sharing (the launchers now): the replace goes through at once. */
    {
        HANDLE h = hold("USR-DATA", FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
        assert(h != INVALID_HANDLE_VALUE);
        check(save("posix replace") == 0, "4 a save commits past a reader with delete sharing");
        CloseHandle(h);
        check(read_host("USR-DATA", text, sizeof(text)) > 0 && !strcmp(text, "posix replace"), "4 the file is the new save");
    }
    /* 5. A reader without delete sharing (an older launcher, an antivirus scan) for a moment: tried again. */
    {
        HANDLE h = hold("USR-DATA", FILE_SHARE_READ);
        assert(h != INVALID_HANDLE_VALUE);
        HANDLE t = CreateThread(NULL, 0, release_later, h, 0, NULL);
        check(save("after the scan") == 0, "5 a save commits once a short hold ends");
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
        check(read_host("USR-DATA", text, sizeof(text)) > 0 && !strcmp(text, "after the scan"), "5 the file is the new save");
    }
    /* 6. Held for good: the old file is never written over in place or truncated; the new save waits complete beside
     *    it, the game reads its own save back, and the next mount puts it in place. */
    {
        HANDLE h = hold("USR-DATA", FILE_SHARE_READ);
        assert(h != INVALID_HANDLE_VALUE);
        check(save("held save") < 0, "6 close() reports the save as not in place");
        check(read_host("USR-DATA", text, sizeof(text)) > 0 && !strcmp(text, "after the scan"),
              "6 the old save is whole (not truncated, not written in place)");
        check(read_host("USR-DATA" RUNTIME_FILE_PENDING, text, sizeof(text)) > 0 && !strcmp(text, "held save"),
              "6 the new save waits complete beside it");
        load(text, sizeof(text));
        check(!strcmp(text, "held save"), "6 the game reads back what it saved");
        CloseHandle(h);
        runtime_file_unmount("/savedata0");
        assert(!runtime_file_mount("/savedata0", dir));
        check(read_host("USR-DATA", text, sizeof(text)) > 0 && !strcmp(text, "held save"), "6 the next mount puts it in place");
        check(!exists_host("USR-DATA" RUNTIME_FILE_PENDING), "6 and nothing waits any more");
    }
    /* 7. A save that waits, then a later save that commits: the waiting (older) one goes. */
    {
        HANDLE h = hold("USR-DATA", FILE_SHARE_READ);
        check(save("older") < 0 && exists_host("USR-DATA" RUNTIME_FILE_PENDING), "7 a save waits");
        CloseHandle(h);
        check(save("newer") == 0, "7 the next save commits");
        check(!exists_host("USR-DATA" RUNTIME_FILE_PENDING), "7 the older waiting save is gone");
        runtime_file_unmount("/savedata0");
        assert(!runtime_file_mount("/savedata0", dir));
        check(read_host("USR-DATA", text, sizeof(text)) > 0 && !strcmp(text, "newer"), "7 the newer save stays");
    }
#endif
    check(no_temps(), "no copies left at the end");
    printf("%s: save commit (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
