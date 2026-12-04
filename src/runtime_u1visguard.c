/* Uncharted 1: a guard on the render frame's per-collection visibility bits (BB_U1_VIS_GUARD=0: off).
 *
 * A game-frame job (1.02 0x339b90; 1.00 the same logic, another code layout) walks the drawable objects and, for each, looks up its
 * background collection in the render frame's table (g_renderMgr's frame data +0x10, 0x30 bytes an entry: +0xc flags,
 * bit 1 = it has visibility bits, flags >> 2 = their words; +0x20 the pointer to the bits, big-endian words) and tests
 * the object's bit. On an RTX 3050 laptop (2026-12-02, test3, U1 chapter 22 on the cargo ship) that pointer held two
 * floats (0x3f5947e440308a6a): the job read through it and the game stopped (CPU fault at 0x339ed2). Where the floats
 * came from is not known yet: the render frame's rebuild of the table never overlapped the job's reads in ~270 000
 * reads (runs and play with BB_U1_FRAME_RACE=1, 2026-12-04).
 *
 * The guard runs where the job loads that pointer (1.02 0x339e66 mov rax, [rax+rdx+0x20]; 1.00 0x3396d8 mov rdi,
 * [rax+rcx+0x20]): a pointer that is not 0 and not mapped guest memory for the words the job reads is loaded as 0
 * instead, the game's own "no visibility bits" case: the object is drawn this frame (not culled by those bits). The
 * first such entry is logged with its bytes (the evidence for the cause), later ones are counted.
 * Each site is checked against the game's bytes first. */
#include "runtime.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int enabled(void) {
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("BB_U1_VIS_GUARD");
        on = !(v && v[0] == '0');
    }
    return on;
}

static const uint64_t zero_pointer = 0; /* what the guarded load reads instead */
static atomic_uint guarded;

/* The entry at `entry` (host address of the 0x30 bytes): its bits pointer is usable for the job? */
static int bits_ok(uintptr_t entry) {
    uint32_t flags;
    uint64_t bits;
    memcpy(&flags, (const void *)(entry + 0xc), 4);
    memcpy(&bits, (const void *)(entry + 0x20), 8);
    if (!bits) return 1; /* the game's own "none" */
    uint64_t words = flags >> 2;
    if (!words) words = 1;
    if (words > 0x40000) words = 0x40000; /* (a sane table is far smaller; a garbage count is checked as 1 MiB) */
    return (bits & 3) == 0 && runtime_memory_is_mapped((uintptr_t)bits, words * 4);
}

/* BB_U1_VIS_GUARD_TEST=<n> (a test): every n-th entry is taken as bad, so the guarded path runs in normal play. */
static unsigned test_every(void) {
    static int n = -1;
    if (n < 0) {
        const char *v = getenv("BB_U1_VIS_GUARD_TEST");
        n = v && *v ? atoi(v) : 0;
        if (n < 0) n = 0;
    }
    return (unsigned)n;
}
static atomic_uint test_count;

static void guard(uintptr_t entry, uint64_t *base_reg, uint64_t offset, const char *version) {
    const unsigned every = test_every();
    const int test_bad = every && (atomic_fetch_add(&test_count, 1) + 1) % every == 0;
    if (!test_bad && bits_ok(entry)) return;
    /* the moved load reads [base + offset + 0x20]: point it at a zero */
    *base_reg = (uint64_t)(uintptr_t)&zero_pointer - offset - 0x20;
    const unsigned n = atomic_fetch_add(&guarded, 1) + 1;
    if (n == 1 || (n & (n - 1)) == 0) {
        const unsigned char *e = (const unsigned char *)entry;
        char hex[0x30 * 3 + 1];
        for (int i = 0; i < 0x30; ++i) snprintf(hex + 3 * i, 4, "%02x ", e[i]);
        uint64_t bits;
        memcpy(&bits, e + 0x20, 8);
        printf("U1 visibility guard (%s): a collection's visibility bits pointer %#" PRIx64 " is not game memory: read as "
               "none (the object is drawn this frame, no crash) [%u so far]; entry %#" PRIxPTR ": %s\n",
               version, bits, n, entry, hex);
        fflush(stdout);
    }
}

/* regs: rbx r11 r10 r9 r8 rdx rcx rax rflags (written back) */
static void __attribute__((ms_abi)) load_102(uint64_t rdi, uint64_t rsi, uint64_t image, uint64_t r14, const uint64_t *regs) {
    (void)rdi, (void)rsi, (void)image, (void)r14;
    uint64_t *r = (uint64_t *)regs;
    guard((uintptr_t)(r[7] + r[5]), &r[7], r[5], "1.02"); /* mov rax, [rax + rdx + 0x20] */
}
static void __attribute__((ms_abi)) load_100(uint64_t rdi, uint64_t rsi, uint64_t image, uint64_t r14, const uint64_t *regs) {
    (void)rdi, (void)rsi, (void)image, (void)r14;
    uint64_t *r = (uint64_t *)regs;
    guard((uintptr_t)(r[7] + r[6]), &r[7], r[6], "1.00"); /* mov rdi, [rax + rcx + 0x20] */
}

/* mov rax, [rax+rdx+0x20]; mov [rbp-0x78], rax; shr ecx, 2 (after test cl, 2; je) */
static const unsigned char code_102[] = {0x48, 0x8b, 0x44, 0x10, 0x20, 0x48, 0x89, 0x45, 0x88, 0xc1, 0xe9, 0x02};
/* mov rdi, [rax+rcx+0x20]; mov rbx, r8; mov r8, r11 */
static const unsigned char code_100[] = {0x48, 0x8b, 0x7c, 0x08, 0x20, 0x4c, 0x89, 0xc3, 0x4d, 0x89, 0xd8};

static const RuntimeGuestCallback sites[] = {
    {"U1 visibility bits guard (1.02)", 0x339e66, code_102, sizeof(code_102), 5, load_102, NULL},
    {"U1 visibility bits guard (1.00)", 0x3396d8, code_100, sizeof(code_100), 5, load_100, NULL},
};

const RuntimeGuestCallback *runtime_u1visguard_callbacks(size_t *count) {
    *count = enabled() ? sizeof(sites) / sizeof(sites[0]) : 0;
    return sites;
}
