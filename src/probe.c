/* Minimal x86-64 native loader experiment. Not a PS4 emulator or game port. */
#define _GNU_SOURCE
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <time.h>
#include <x86intrin.h>
#include <cpuid.h>
#include "runtime.h"
#include "gpu/bbgpu.h"
#include "runtime_cheats.h"
#include "gpu/shim/bbport_upscaler_order.h"
#include "gpu/shim/bbport_sizes.h"
/* BB_TIME_SCALE: rdtsc instructions of the game patched to ud2 (patch_rdtsc). */
static int is_patched_rdtsc(uintptr_t rip);
uint64_t runtime_guest_tsc(void);
#include "red_zone.h"
#include "cpu_check.h"
#include "runtime_mouselook.h"
#include "runtime_menumouse.h"
#include "isa_rewrite.h"
#if !defined(__x86_64__) || !defined(__GNUC__)
#error This prototype requires x86-64 GCC or Clang (including MinGW).
#endif
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#include <io.h>
#include <fcntl.h>
#else
#include <sys/mman.h>
#include <malloc.h>
#include <unistd.h>
#include <sched.h>
#include <signal.h>
#include <ucontext.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <dirent.h>
/* (the MSVCRT call the Windows code uses to set a variable for this process and the GPU library) */
#define _putenv_s(name, value) setenv((name), (value), 1)
#endif

typedef struct { uint64_t address, size, flags; } Segment;
typedef struct { uint64_t target, kind, value, addend; } Reloc;
static char (*names)[128];
static uint64_t import_count;
static unsigned char *image;
static size_t page_size;
typedef struct { uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module; } LinkedModule;
static LinkedModule modules[16];
static uint64_t module_count;
static int entered_game;
static int gpu_enabled;
/* Load-time rewrite of the instructions the host CPU lacks (check_cpu, isa_rewrite.c). */
static IsaTable *isa_table;
static unsigned isa_sets;
int vulkan_smoke(void);

/* The boot file (run.py's out/<game>/boot-linked.bin) while it is read: a fault in it says how to get a new one. */
static const char *boot_file_reading;
static void fail(const char *message) {
    fprintf(stderr, "ERROR: %s\n", message);
    if (boot_file_reading)
        fprintf(stderr, "The prepared boot file %s is damaged or was made by another version of the port: delete "
                "the folder it is in (the next start prepares it again).\n", boot_file_reading);
    exit(1);
}
static uint64_t read64(FILE *f) {
    unsigned char b[8];
    if (fread(b, 1, 8, f) != 8) fail("truncated boot file");
    uint64_t n = 0;
    for (int i = 7; i >= 0; --i) n = (n << 8) | b[i];
    return n;
}
static size_t round_page(size_t size) { return (size + page_size - 1) & ~(page_size - 1); }
#ifdef _WIN32
/* BB_WATCH=offset:type,... (diagnosis): guest image variables printed every 5 seconds.
 * Types: f float, d double, b byte, i int32, q int64. */
/* BB_POKE=offset:type=value,... (experiments): written before each print. */
static void apply_pokes(void) {
    const char *p=getenv("BB_POKE");
    while (p && *p) {
        char *end; uint64_t offset=strtoull(p,&end,16);
        char type=*end==':' ? end[1] : 'f';
        const char *value=strchr(end,'=');
        if (!value) break;
        unsigned char *at=image+offset;
        if (type=='d') *(double *)at=strtod(value+1,NULL);
        else if (type=='b') *at=(unsigned char)strtoul(value+1,NULL,0);
        else if (type=='i') *(int32_t *)at=(int32_t)strtol(value+1,NULL,0);
        else *(float *)at=strtof(value+1,NULL);
        p=strchr(value,',');
        if (p) ++p;
    }
}
static DWORD WINAPI watch_thread(void *argument) {
    const char *list=argument;
    for (;;) {
        Sleep(5000);
        apply_pokes();
        char line[1024]; size_t used=0;
        for (const char *p=list; *p && used<sizeof(line)-64; ) {
            char *end; uint64_t offset=strtoull(p,&end,16);
            char type=*end==':' ? end[1] : 'f';
            const unsigned char *at=image+offset;
            if (type=='d') used+=snprintf(line+used,sizeof(line)-used," %llx=%g",(unsigned long long)offset,*(const double *)at);
            else if (type=='b') used+=snprintf(line+used,sizeof(line)-used," %llx=%u",(unsigned long long)offset,*at);
            else if (type=='i') used+=snprintf(line+used,sizeof(line)-used," %llx=%d",(unsigned long long)offset,*(const int32_t *)at);
            else if (type=='q') used+=snprintf(line+used,sizeof(line)-used," %llx=%lld",(unsigned long long)offset,*(const long long *)at);
            else used+=snprintf(line+used,sizeof(line)-used," %llx=%g",(unsigned long long)offset,*(const float *)at);
            p=strchr(end,',');
            if (!p) break;
            ++p;
        }
        printf("Watch:%s\n",line);
        fflush(stdout);
    }
    return 0;
}
#endif
static void *allocate(size_t size) {
    void *low=runtime_low_map(size,PROT_READ|PROT_WRITE);
    if (low) return low;
#ifdef _WIN32
    void *p = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) fail("VirtualAlloc failed");
#else
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) fail("mmap failed");
#endif
    return p;
}
static void protect(void *p, size_t size, unsigned flags) {
#ifdef _WIN32
    DWORD old, mode = PAGE_NOACCESS;
    if (flags & 1) mode = (flags & 2) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    else if (flags & 2) mode = PAGE_READWRITE;
    else if (flags & 4) mode = PAGE_READONLY;
    if (!VirtualProtect(p, size, mode, &old)) fail("VirtualProtect failed");
    FlushInstructionCache(GetCurrentProcess(), p, size);
#else
    int mode = ((flags & 4) ? PROT_READ : 0) | ((flags & 2) ? PROT_WRITE : 0) | ((flags & 1) ? PROT_EXEC : 0);
    if (mprotect(p, size, mode)) fail("mprotect failed");
#endif
}
static ABI __attribute__((noreturn)) void unresolved(uint32_t id, uintptr_t argument) {
    if (id >= import_count) fail("bad import trap index");
    printf("STOP: first unsupported PS4 import: %s (index %u)\n", names[id], id);
    printf("API: %s\n", runtime_import_name(names[id]));
    printf("Caller return offset: 0x%" PRIxPTR "; first argument: 0x%" PRIxPTR "\n",
           (uintptr_t)__builtin_return_address(0) - (uintptr_t)image, argument);
    uintptr_t caller=(uintptr_t)__builtin_return_address(0)-(uintptr_t)image;
    for (uint64_t m=0;m<module_count;++m)
        if (caller>=modules[m].base && caller-modules[m].base<modules[m].size)
            printf("Caller in linked module %" PRIu64 " (%s): +0x%" PRIxPTR "\n",m,m==0 ? "libc.prx" : "system module",caller-modules[m].base);
    runtime_report();
    puts(entered_game ? "Original guest entry instructions executed; game initialization is incomplete." :
                        "Native libc initialization is incomplete; game entry has not run.");
    fflush(NULL);
    runtime_quit(20); /* no destructors: GPU, audio and guest threads are still running */
}
void runtime_quit(int code) {
    static volatile long quitting;
    fflush(NULL);
    /* (the first quit: a save being written finishes first, runtime_savedata.c; then bbgpu_prepare_exit freezes the
     * game while the shader files are saved) */
    if (!__atomic_exchange_n(&quitting,1,__ATOMIC_ACQ_REL)) {
        runtime_savedata_finish_for_exit();
        if (gpu_enabled) bbgpu_prepare_exit();
    }
    /* even presents: no present left behind a host-released GPU wait (else a zombie process) */
    if (gpu_enabled) bbgpu_release_presents();
    fflush(NULL);
#ifdef _WIN32
    runtime_output_flush();
    TerminateProcess(GetCurrentProcess(),(UINT)code);
#endif
    _exit(code);
}
#ifndef _WIN32
/* enter_on_stack(entry, arg0, arg1, stack_top): call entry(arg0,arg1) on a new stack. */
void enter_on_stack(void *entry, void *arg0, void *arg1, void *top);
__asm__(".text\n.globl enter_on_stack\nenter_on_stack:\n"
        " push %rbp\n mov %rsp,%rbp\n and $-16,%rcx\n mov %rcx,%rsp\n"
        " mov %rdi,%rax\n mov %rsi,%rdi\n mov %rdx,%rsi\n call *%rax\n"
        " mov %rbp,%rsp\n pop %rbp\n ret\n");
#endif
static ABI void guest_exit(void) { puts("Runtime: process finalizer callback reached"); }
/* The game is built for the PS4's AMD Jaguar CPU: AVX throughout, and BMI1 (andn, bextr, blsi, blsr,
 * tzcnt), MOVBE, LZCNT, F16C and POPCNT in thousands of places, its libc's string functions among
 * them. AVX, SSE4.2 and POPCNT are required (Intel Sandy Bridge, 2011, or AMD FX and newer). A CPU
 * without BMI1, MOVBE, LZCNT or F16C (Sandy and Ivy Bridge, issues #197 and #515) runs the game with
 * those instructions rewritten at load time (isa_rewrite.c, from the table scripts/isa_rewrite.py
 * made; run.py passes it with --isa-rewrite). Without them the code stopped at the first one with an
 * illegal instruction (0xc000001d in libc.prx while module 0 initialized), except LZCNT and TZCNT,
 * which older CPUs run as BSR and BSF (other results), so they have to be rewritten before the game runs.
 * BB_FORCE_LEGACY_CPU=1 rewrites all of them on any CPU (tests); BB_SKIP_CPU_CHECK=1 starts without
 * any check. Returns the CPU_SET_* mask to rewrite; exit code 24 with a message when AVX, SSE4.2 or
 * POPCNT is missing. */
static unsigned check_cpu(char *names_out, size_t names_size) {
    if (names_size) names_out[0]=0;
    if (getenv("BB_SKIP_CPU_CHECK")) return 0;
    unsigned a=0, b=0, c=0, d=0, basic=0;
    if (__get_cpuid(1,&a,&b,&c,&d)) basic=c;
    int avx=0;
    if (((basic>>27)&1) && ((basic>>28)&1)) { /* OSXSAVE and AVX: the OS also has to save YMM state */
        unsigned low, high;
        __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
        avx=(low&6)==6;
    }
    const struct { int present; const char *name; } features[]={
        {avx,"AVX"}, {(basic>>23)&1,"POPCNT"}, {(basic>>20)&1,"SSE4.2"},
    };
    char missing[64]="";
    for (size_t i=0;i<sizeof(features)/sizeof(*features);++i) {
        if (features[i].present) continue;
        if (*missing) strcat(missing,", ");
        strcat(missing,features[i].name);
    }
    if (*missing) {
        unsigned words[12]={0};
        char brand[49]="";
        if (__get_cpuid_max(0x80000000,NULL)>=0x80000004)
            for (unsigned i=0;i<3;++i) __get_cpuid(0x80000002+i,&words[i*4],&words[i*4+1],&words[i*4+2],&words[i*4+3]);
        memcpy(brand,words,48);
        for (size_t n=strlen(brand); n && brand[n-1]==' '; --n) brand[n-1]=0;
        const char *name=brand;
        while (*name==' ') ++name;
        if (!*name) name="unknown processor";
        fprintf(stderr,"STOP: unsupported CPU %s: missing %s (needs AVX: Intel Core 2nd generation or newer, or AMD FX or Ryzen)\n",name,missing);
#ifdef _WIN32
        char text[512];
        snprintf(text,sizeof(text),"This processor cannot run the game:\n%s\n\nMissing instructions: %s\n\n"
                 "The game needs AVX: an Intel Core of the 2nd generation (Sandy Bridge, 2011) or newer, "
                 "an AMD FX or an AMD Ryzen.",name,missing);
        MessageBoxA(NULL,text,"Uncharted",MB_OK|MB_ICONERROR|MB_SETFOREGROUND);
#endif
        exit(24);
    }
    const CpuFeatureWords none={0,0,0};
    const int forced=getenv("BB_FORCE_LEGACY_CPU") && strcmp(getenv("BB_FORCE_LEGACY_CPU"),"0");
    return cpu_missing_rewritable(forced ? none : cpu_feature_words(),names_out,names_size);
}
static uint64_t guest_image_size;   /* the loaded segments' end (install_game_callbacks) */
#ifdef _WIN32
static void describe_address(char *out, size_t size, uintptr_t address) {
    HMODULE module=NULL;
    char name[MAX_PATH]="?";
    /* The port's own code near the image first (the red-zone thunks 64 MiB above it, the hooks' thunk pool 32 MiB
     * above it, the ISA stubs right after it): inside the 512 MiB window below, but not the game's code (review
     * 2026-11-27 B3: a fault in a thunk was named as a guest offset that holds no code). */
    uint64_t site;
    if (red_zone_site(address,&site)) { snprintf(out,size,"red-zone thunk for guest offset %#" PRIx64,site); return; }
    if (runtime_near_image_owns(address)) {
        snprintf(out,size,"port thunk (hooks' pool) near the image, image+0x%" PRIxPTR,address-(uintptr_t)image); return;
    }
    if (image && guest_image_size && address-(uintptr_t)image<guest_image_size) {
        snprintf(out,size,"guest offset 0x%" PRIxPTR,address-(uintptr_t)image); return;
    }
    if (image && address-(uintptr_t)image<0x20000000) {
        snprintf(out,size,"port code past the guest image, image+0x%" PRIxPTR,address-(uintptr_t)image); return;
    }
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)address,&module) && module) {
        GetModuleFileNameA(module,name,sizeof(name));
        const char *base=strrchr(name,'\\');
        snprintf(out,size,"%s+0x%" PRIxPTR,base ? base+1 : name,address-(uintptr_t)module);
        return;
    }
    snprintf(out,size,"%p",(void *)address);
}
/* For the hitch report (gpu/shim/bbport_sampler.cpp): guest offset, red-zone thunk or module+offset. */
void bb_describe_address(char *out, size_t size, uintptr_t address) { describe_address(out,size,address); }
/* Every thread's stack into the log, once a session: called when the GPU stall report fires (a
 * wait for a tick nobody submits is a deadlock between the port's threads; a player's log then
 * shows which threads wait where). Each thread is suspended only while its registers and frames
 * are collected, without allocating or printing (it may hold the heap or stdout lock); frames
 * with unwind data are unwound by RtlVirtualUnwind, guest code by its frame-pointer chain. */
enum { DUMP_THREADS=192, DUMP_FRAMES=40 };
typedef struct { DWORD tid; char name[64]; int frames; DWORD64 pc[DUMP_FRAMES]; } ThreadStack;
static int dump_readable(DWORD64 address, size_t size) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!address || !VirtualQuery((const void *)(uintptr_t)address,&mbi,sizeof(mbi))) return 0;
    if (mbi.State!=MEM_COMMIT || (mbi.Protect&(PAGE_NOACCESS|PAGE_GUARD))) return 0;
    return address+size<=(DWORD64)(uintptr_t)mbi.BaseAddress+mbi.RegionSize;
}
static void dump_walk(CONTEXT c, ThreadStack *t) {
    t->frames=0;
    while (t->frames<DUMP_FRAMES && c.Rip) {
        t->pc[t->frames++]=c.Rip;
        const int guest=image && c.Rip-(DWORD64)(uintptr_t)image<0x20000000;
        DWORD64 base=0;
        PRUNTIME_FUNCTION function=guest ? NULL : RtlLookupFunctionEntry(c.Rip,&base,NULL);
        if (function) {
            void *handler_data; DWORD64 frame;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,c.Rip,function,&c,&handler_data,&frame,NULL);
        } else if (guest) {
            if (!dump_readable(c.Rbp,16)) break;
            const DWORD64 *fp=(const DWORD64 *)(uintptr_t)c.Rbp;
            if (fp[0]<=c.Rbp) { if (t->frames<DUMP_FRAMES) t->pc[t->frames++]=fp[1]; break; }
            c.Rsp=c.Rbp+16; c.Rip=fp[1]; c.Rbp=fp[0];
        } else {                                       /* a leaf function: return address at rsp */
            if (!dump_readable(c.Rsp,8)) break;
            c.Rip=*(const DWORD64 *)(uintptr_t)c.Rsp; c.Rsp+=8;
        }
    }
}
void runtime_dump_thread_stacks(const char *reason) {
    static LONG done;
    if (InterlockedExchange(&done,1)) return;
    static ThreadStack stacks[DUMP_THREADS];
    int count=0;
    typedef HRESULT (WINAPI *GetDescription)(HANDLE,PWSTR *);
    const GetDescription describe=(GetDescription)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"),"GetThreadDescription");
    const DWORD self=GetCurrentThreadId(), pid=GetCurrentProcessId();
    HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
    THREADENTRY32 entry={.dwSize=sizeof(entry)};
    for (BOOL ok=Thread32First(snapshot,&entry); ok && count<DUMP_THREADS; ok=Thread32Next(snapshot,&entry)) {
        if (entry.th32OwnerProcessID!=pid) continue;
        ThreadStack *t=&stacks[count];
        t->tid=entry.th32ThreadID; t->name[0]=0; t->frames=0;
        if (t->tid==self) {
            CONTEXT c; RtlCaptureContext(&c);
            dump_walk(c,t);
            snprintf(t->name,sizeof(t->name),"(reporting thread)");
            ++count;
            continue;
        }
        HANDLE thread=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT|THREAD_QUERY_LIMITED_INFORMATION,FALSE,t->tid);
        if (!thread) continue;
        PWSTR description=NULL;                        /* before suspending: it allocates */
        if (describe && SUCCEEDED(describe(thread,&description)) && description) {
            WideCharToMultiByte(CP_UTF8,0,description,-1,t->name,sizeof(t->name),NULL,NULL);
            LocalFree(description);
        }
        if (SuspendThread(thread)!=(DWORD)-1) {
            CONTEXT c={.ContextFlags=CONTEXT_FULL};
            if (GetThreadContext(thread,&c)) dump_walk(c,t);
            ResumeThread(thread);
        }
        CloseHandle(thread);
        ++count;
    }
    CloseHandle(snapshot);
    printf("Thread stacks (%s): %d threads\n",reason,count);
    for (int i=0;i<count;++i) {
        const ThreadStack *t=&stacks[i];
        printf("  thread %lu '%s':",t->tid,t->name);
        for (int f=0;f<t->frames;++f) {
            char where[MAX_PATH+64];
            describe_address(where,sizeof(where),(uintptr_t)t->pc[f]);
            printf(" %s%s",where,f+1<t->frames ? " <" : "");
        }
        printf("\n");
    }
    fflush(stdout);
}
static DWORD WINAPI stack_dump_after(void *unused) {
    (void)unused;
    Sleep((DWORD)(strtoul(getenv("BB_STACK_DUMP_AFTER"),NULL,10)*1000u));
    runtime_dump_thread_stacks("BB_STACK_DUMP_AFTER");
    return 0;
}
/* An address in committed executable memory (a return address candidate). */
static int executable_address(uintptr_t address) {
    MEMORY_BASIC_INFORMATION m;
    if (address<0x10000 || !VirtualQuery((const void *)address,&m,sizeof(m)) || m.State!=MEM_COMMIT) return 0;
    return (m.Protect&(PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY))!=0;
}
/* user/crash.dmp (threads, modules, stacks and the memory they point at, no full memory: the
 * guest maps gigabytes; about 2-5 MB): a player's crash can be read with a debugger. dbghelp is
 * loaded at start (not in a crashed process); a helper thread writes the dump and gets 15 s, so
 * a lock held by the faulting code (heap, loader) costs the dump, never a hung process.
 * BB_NO_CRASH_DUMP=1: none. (Upstream 0.3.12, Jhojan Jimenez.) */
typedef BOOL (WINAPI *MiniDumpWriteDumpFn)(HANDLE,DWORD,HANDLE,int,const void *,const void *,const void *);
static MiniDumpWriteDumpFn crash_dump_write;
static char crash_dump_path[MAX_PATH];
/* MINIDUMP_EXCEPTION_INFORMATION is 4-byte packed (dbghelp.h, pshpack4): with natural alignment
 * the pointer sits 4 bytes off and MiniDumpWriteDump fails. */
#pragma pack(push,4)
static struct { DWORD thread; EXCEPTION_POINTERS *pointers; BOOL client; } crash_exception;
#pragma pack(pop)
static void crash_dump_configure(const char *user) {
    if (getenv("BB_NO_CRASH_DUMP")) return;
    snprintf(crash_dump_path,sizeof(crash_dump_path),"%s\\crash.dmp",user);
    HMODULE dbghelp=LoadLibraryA("dbghelp.dll");
    if (dbghelp) crash_dump_write=(MiniDumpWriteDumpFn)(void *)GetProcAddress(dbghelp,"MiniDumpWriteDump");
}
static DWORD WINAPI crash_dump_thread(void *unused) {
    (void)unused;
    HANDLE file=CreateFileA(crash_dump_path,GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if (file==INVALID_HANDLE_VALUE) return 1;
    /* MiniDumpWithIndirectlyReferencedMemory | WithUnloadedModules | WithProcessThreadData | WithThreadInfo */
    const BOOL ok=crash_dump_write(GetCurrentProcess(),GetCurrentProcessId(),file,0x40|0x20|0x100|0x1000,&crash_exception,NULL,NULL);
    CloseHandle(file);
    return ok ? 0 : 2;
}
static void write_crash_dump(EXCEPTION_POINTERS *info) {
    if (!crash_dump_write) return;
    crash_exception.thread=GetCurrentThreadId(); crash_exception.pointers=info; crash_exception.client=FALSE;
    HANDLE helper=CreateThread(NULL,0,crash_dump_thread,NULL,0,NULL);
    DWORD code=3;
    if (helper && WaitForSingleObject(helper,15000)==WAIT_OBJECT_0) GetExitCodeThread(helper,&code);
    if (code==0) fprintf(stderr,"Crash dump: %s\n",crash_dump_path);
    else fprintf(stderr,"Crash dump: not written (%s)\n",code==1 ? "cannot create the file" : code==2 ? "dbghelp failed" : "timed out");
}
static int fatal_reported;
static LONG fatal_exception(EXCEPTION_POINTERS *info) {
    if (__atomic_exchange_n(&fatal_reported,1,__ATOMIC_ACQ_REL)) { Sleep(INFINITE); }
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    const CONTEXT *c=info->ContextRecord;
    char where[MAX_PATH+64];
    describe_address(where,sizeof(where),(uintptr_t)c->Rip);
    /* The guest thread and fiber the fault ran on, or "host" (from upstream PR #743, marks-jhojan). */
    char thread[96];
    const char *guest=runtime_thread_name_here(), *fiber=runtime_fiber_name_here();
    if (fiber) snprintf(thread,sizeof(thread),"thread %lu '%s', fiber '%s'",GetCurrentThreadId(),guest ? guest : "?",fiber);
    else if (guest) snprintf(thread,sizeof(thread),"thread %lu '%s'",GetCurrentThreadId(),guest);
    else snprintf(thread,sizeof(thread),"thread %lu, host",GetCurrentThreadId());
    char game_frame[96]; /* the last game frame started, submitted and presented (loads only) */
    bbgpu_game_frame_text(game_frame,sizeof(game_frame),1);
    if (record->ExceptionCode==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2)
        fprintf(stderr,"Fault: %s access to %p at %s (%s; %s)\n",
                record->ExceptionInformation[0]==1 ? "write" : record->ExceptionInformation[0]==8 ? "execute" : "read",
                (void *)record->ExceptionInformation[1],where,thread,game_frame);
    else
        fprintf(stderr,"Fault: exception 0x%08lx at %s (%s; %s)\n",record->ExceptionCode,where,thread,game_frame);
    fprintf(stderr,"  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n"
            "  r8=%016llx  r9=%016llx  r10=%016llx r11=%016llx\n  r12=%016llx r13=%016llx r14=%016llx r15=%016llx\n",
            c->Rax,c->Rbx,c->Rcx,c->Rdx,c->Rsi,c->Rdi,c->Rbp,c->Rsp,
            c->R8,c->R9,c->R10,c->R11,c->R12,c->R13,c->R14,c->R15);
    if (gpu_enabled) bbgpu_dump_guest_writes(info);
    if (isa_table) {
        int site=isa_rewrite_site_of_stub(isa_table,(uintptr_t)c->Rip);
        if (site>=0) fprintf(stderr,"  While emulating site 0x%llx (%s)\n",(unsigned long long)isa_table->sites[site].offset,
                             isa_kind_name(isa_table->sites[site].kind));
        isa_rewrite_report(isa_table,stderr);
    }
    /* The code bytes around rip: shows a jump into the middle of an instruction or a stub. */
    {
        unsigned char code[64];
        SIZE_T got=0;
        if (ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)(c->Rip-48),code,sizeof(code),&got) && got==sizeof(code)) {
            fprintf(stderr,"  code at rip-48:");
            for (int i=0;i<64;++i) fprintf(stderr,"%s%02x",i==48?" |":" ",code[i]);
            fprintf(stderr,"\n");
        }
    }
    /* BB_FAULT_TABLE=1 (diagnosis, U1 EU 0x33972d: a bit-array pointer read from a 48-byte table
     * entry was garbage under VRAM give-back stress, 2026-10-27): the chain the game followed
     * (rsi+0x600 -> index at +0x118; [rbp-0x68]+0x10 -> entries; entry + 0x20 -> pointer). */
    if (getenv("BB_FAULT_TABLE") && image && c->Rip-(uint64_t)(uintptr_t)image==0x33972d) {
        uint64_t d=0,p=0,e=0; uint32_t idx=0; unsigned char entry[48]; SIZE_T got=0;
        HANDLE self=GetCurrentProcess();
        ReadProcessMemory(self,(void *)(uintptr_t)(c->Rsi+0x600),&d,8,&got);
        ReadProcessMemory(self,(void *)(uintptr_t)(d+0x118),&idx,4,&got);
        ReadProcessMemory(self,(void *)(uintptr_t)(c->Rbp-0x68),&p,8,&got);
        ReadProcessMemory(self,(void *)(uintptr_t)(p+0x10),&e,8,&got);
        const uint64_t at=e+(uint64_t)idx*48;
        fprintf(stderr,"  Table: object %016llx index %u, table %016llx entries %016llx, entry %016llx:",
                (unsigned long long)d,idx,(unsigned long long)p,(unsigned long long)e,(unsigned long long)at);
        if (ReadProcessMemory(self,(void *)(uintptr_t)at,entry,sizeof(entry),&got) && got==sizeof(entry))
            for (int i=0;i<48;++i) fprintf(stderr,"%s%02x",i%8?"":" ",entry[i]);
        fprintf(stderr,"\n");
    }
    /* The stack words at rsp that point into code, guest or host (drivers, the port): a jump to a
     * bad address leaves its caller's return address there, which the rbp chain below skips, and
     * host code without frame pointers has no chain. Return address candidates, not a verified
     * call chain; bounded by the thread's stack (fibers set the TEB's to their own). Host part
     * from upstream 0.3.12 (Jhojan Jimenez). */
    {
        uintptr_t top, limit; /* NT_TIB StackBase, StackLimit */
        __asm__ volatile("mov %%gs:8,%0\n mov %%gs:16,%1" : "=r"(top), "=r"(limit));
        const uintptr_t sp=(uintptr_t)c->Rsp&~(uintptr_t)7;
        if (sp<limit || sp>=top || top-sp>32768) top=sp+32768;
        uint64_t last=0;
        int shown=0;
        for (uintptr_t at=sp; at<top && shown<24; at+=8) {
            uint64_t word=0;
            SIZE_T got=0;
            if (!ReadProcessMemory(GetCurrentProcess(),(void *)at,&word,8,&got) || got!=8) break;
            if (word==last) continue;
            const int guest=image && word-(uint64_t)(uintptr_t)image<0x4000000;
            if (!guest && !executable_address((uintptr_t)word)) continue;
            describe_address(where,sizeof(where),(uintptr_t)word);
            fprintf(stderr,"  [rsp+%#llx] %s\n",(unsigned long long)(at-(uintptr_t)c->Rsp),where);
            last=word; ++shown;
        }
    }
    /* rbp chain (guest and host code keep frame pointers). */
    uintptr_t rbp=(uintptr_t)c->Rbp;
    for (int depth=0; depth<24 && rbp; ++depth) {
        uintptr_t frame[2];
        SIZE_T got=0;
        if (!ReadProcessMemory(GetCurrentProcess(),(void *)rbp,frame,sizeof(frame),&got) || got!=sizeof(frame) || frame[0]<=rbp) break;
        describe_address(where,sizeof(where),frame[1]);
        fprintf(stderr,"  #%d %s\n",depth,where);
        rbp=frame[0];
    }
    fflush(NULL);
    write_crash_dump(info);
    fflush(NULL);
    if (gpu_enabled) bbgpu_release_presents(); /* even presents: else a zombie process */
    runtime_output_flush();
    TerminateProcess(GetCurrentProcess(),3);
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif
/* AMD FX (Piledriver) has everything the PS4's code needs except MOVBE (byte-swapped loads and
 * stores, a few hundred places in each game). There it raises an illegal instruction: the load
 * or store is done here and the guest goes on after it (issue #251). Register operand forms do
 * not exist; segment and address-size prefixes are left to the fault report. */
/* Decodes a MOVBE with a memory operand at p (regs: Rax, Rcx, Rdx, Rbx, Rsp, Rbp, Rsi, Rdi,
 * R8-R15, as in CONTEXT): its length, or 0 when it is not one. */
static int movbe_decode(const unsigned char *p, const uint64_t *regs, uint64_t rip, uint64_t *address,
                        int *reg, int *width, int *store) {
    int n=0, size16=0, rex=0;
    while (n<3 && p[n]==0x66) { size16=1; ++n; }
    if ((p[n]&0xf0)==0x40) rex=p[n++];
    if (p[n]!=0x0f || p[n+1]!=0x38 || (p[n+2]!=0xf0 && p[n+2]!=0xf1)) return 0;
    *store=p[n+2]==0xf1;
    n+=3;
    const unsigned char modrm=p[n++];
    const int mod=modrm>>6, rm=modrm&7;
    *reg=((modrm>>3)&7)|((rex&4)<<1);
    if (mod==3) return 0;
    uint64_t at=0;
    int rip_relative=0;
    if (rm==4) {
        const unsigned char sib=p[n++];
        const int index=((sib>>3)&7)|((rex&2)<<2), base=(sib&7)|((rex&1)<<3);
        if (index!=4) at+=regs[index]<<(sib>>6);
        if ((sib&7)==5 && mod==0) { int32_t d; memcpy(&d,p+n,4); n+=4; at+=(uint64_t)(int64_t)d; }
        else at+=regs[base];
    } else if (rm==5 && mod==0) {
        int32_t d; memcpy(&d,p+n,4); n+=4; at=(uint64_t)(int64_t)d; rip_relative=1;
    } else {
        at=regs[rm|((rex&1)<<3)];
    }
    if (mod==1) { at+=(uint64_t)(int64_t)(int8_t)p[n]; n+=1; }
    else if (mod==2) { int32_t d; memcpy(&d,p+n,4); n+=4; at+=(uint64_t)(int64_t)d; }
    if (rip_relative) at+=rip+(uint64_t)n;
    *address=at;
    *width=(rex&8) ? 8 : size16 ? 2 : 4;
    return n;
}
#ifndef _WIN32
/* The load or store of a decoded MOVBE on the registers (x86 order); returns its length or 0 (the Linux fault handler). */
static int movbe_run(const unsigned char *p, uint64_t *regs, uint64_t rip) {
    uint64_t address;
    int reg, width, store;
    const int n=movbe_decode(p,regs,rip,&address,&reg,&width,&store);
    if (!n) return 0;
    void *memory=(void *)(uintptr_t)address;
    if (store) {
        const uint64_t v=regs[reg];
        if (width==8) { uint64_t s=__builtin_bswap64(v); memcpy(memory,&s,8); }
        else if (width==4) { uint32_t s=__builtin_bswap32((uint32_t)v); memcpy(memory,&s,4); }
        else { uint16_t s=__builtin_bswap16((uint16_t)v); memcpy(memory,&s,2); }
    } else if (width==8) {
        uint64_t v; memcpy(&v,memory,8); regs[reg]=__builtin_bswap64(v);
    } else if (width==4) {
        uint32_t v; memcpy(&v,memory,4); regs[reg]=__builtin_bswap32(v);
    } else {
        uint16_t v; memcpy(&v,memory,2); regs[reg]=(regs[reg]&~(uint64_t)0xffff)|__builtin_bswap16(v);
    }
    return n;
}
#endif
#ifdef _WIN32
static volatile LONG64 movbe_emulated;
static int emulate_movbe(CONTEXT *c) {
    DWORD64 *regs=&c->Rax;
    uint64_t address;
    int reg, width, store;
    const int n=movbe_decode((const unsigned char *)(uintptr_t)c->Rip,(const uint64_t *)regs,c->Rip,
                             &address,&reg,&width,&store);
    if (!n) return 0;
    void *memory=(void *)(uintptr_t)address;
    if (store) {
        const uint64_t v=regs[reg];
        if (width==8) { uint64_t s=__builtin_bswap64(v); memcpy(memory,&s,8); }
        else if (width==4) { uint32_t s=__builtin_bswap32((uint32_t)v); memcpy(memory,&s,4); }
        else { uint16_t s=__builtin_bswap16((uint16_t)v); memcpy(memory,&s,2); }
    } else if (width==8) {
        uint64_t v; memcpy(&v,memory,8); regs[reg]=__builtin_bswap64(v);
    } else if (width==4) {
        uint32_t v; memcpy(&v,memory,4); regs[reg]=__builtin_bswap32(v);
    } else {
        uint16_t v; memcpy(&v,memory,2); regs[reg]=(regs[reg]&~(DWORD64)0xffff)|__builtin_bswap16(v);
    }
    c->Rip+=(DWORD64)n;
    InterlockedIncrement64(&movbe_emulated);
    return 1;
}
/* runtime_memory.c (declared here, beside its only caller): also retries a fault raised in a
 * carve that ended before the handler ran, when the page now allows the access. */
int runtime_memory_carve_retry(uintptr_t address, int access);
static LONG CALLBACK vectored_fault(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    DWORD code=record->ExceptionCode;
    if (code==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2 &&
        runtime_memory_carve_retry((uintptr_t)record->ExceptionInformation[1],(int)record->ExceptionInformation[0]))
        return EXCEPTION_CONTINUE_EXECUTION; /* the page was briefly remapped (runtime_memory.c) */
    if (code==EXCEPTION_ILLEGAL_INSTRUCTION && is_patched_rdtsc((uintptr_t)info->ContextRecord->Rip)) {
        const uint64_t tsc=runtime_guest_tsc();
        info->ContextRecord->Rax=(uint32_t)tsc;
        info->ContextRecord->Rdx=tsc>>32;
        info->ContextRecord->Rip+=2;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2) {
        /* GPU page tracking (write-protected guest pages) is resolved first. */
        if (gpu_enabled && bbgpu_handle_fault(info,(void *)record->ExceptionInformation[1])) {
            red_zone_fault_handled(info->ContextRecord->Rip);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (runtime_fault_recover) {
            /* A speculative guest memory read (GPU draw preparation) faulted: the thread resumes
             * in bb_longjmp, outside the exception dispatcher, back at its recovery point. */
            unsigned long long *buffer=*runtime_fault_recover;
            runtime_fault_recover=NULL;
            CONTEXT *c=info->ContextRecord;
            c->Rsp=((c->Rsp-128)&~(DWORD64)15)-40;
            c->Rcx=(DWORD64)(uintptr_t)buffer;
            c->Rdx=1;
            c->Rip=(DWORD64)(uintptr_t)bb_longjmp;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code==EXCEPTION_BREAKPOINT && isa_table && record->ExceptionAddress) {
        /* An int3 that isa_rewrite.c put over a 4-byte instruction it could not jump from: emulated here. */
        CONTEXT *c=info->ContextRecord;
        IsaRegs regs;
        regs.rflags=c->EFlags;
        memcpy(regs.gpr,&c->Rax,sizeof(regs.gpr));   /* CONTEXT holds rax..r15 in x86 order */
        uintptr_t next;
        if (isa_rewrite_trap(isa_table,(uintptr_t)record->ExceptionAddress,&regs,&next)) {
            memcpy(&c->Rax,regs.gpr,sizeof(regs.gpr));
            c->EFlags=(DWORD)regs.rflags;
            c->Rip=next;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code==EXCEPTION_ILLEGAL_INSTRUCTION && image &&
        (uintptr_t)info->ContextRecord->Rip-(uintptr_t)image<0x20000000 &&
        emulate_movbe(info->ContextRecord)) return EXCEPTION_CONTINUE_EXECUTION;
    if (code==EXCEPTION_ACCESS_VIOLATION || code==EXCEPTION_ILLEGAL_INSTRUCTION || code==EXCEPTION_PRIV_INSTRUCTION ||
        code==EXCEPTION_STACK_OVERFLOW || code==EXCEPTION_INT_DIVIDE_BY_ZERO || code==EXCEPTION_DATATYPE_MISALIGNMENT) {
        /* Faults in guest code, the loader or the runtime end the process with a report; drivers
         * and system libraries may handle their own exceptions. */
        uintptr_t rip=(uintptr_t)info->ContextRecord->Rip;
        HMODULE self=GetModuleHandleA(NULL), module=NULL;
        int ours=(image && rip-(uintptr_t)image<0x20000000) ||
                 (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)rip,&module) && module==self) ||
                 !module;
        if (ours) return fatal_exception(info);
    }
    /* BB_STRICT_HANDLES=1: a closed or invalid handle used anywhere is reported (diagnostics). */
    if (code==0xC0000008 /* STATUS_INVALID_HANDLE */) return fatal_exception(info);
    return EXCEPTION_CONTINUE_SEARCH;
}
static LONG WINAPI unhandled_fault(EXCEPTION_POINTERS *info) { return fatal_exception(info); }
/* Guest code reads its TCB with `mov rax, gs:[0]` (link_*.py rewrote fs:[0]); on Windows
 * the displacement becomes the TEB TLS slot that holds the guest TCB (runtime_thread.c). */
uint32_t runtime_thread_tcb_offset(void);
static uint64_t patch_tcb_loads(const Segment *segments, uint64_t count) {
    static const unsigned char load[]={0x65,0x48,0x8b,0x04,0x25,0,0,0,0};
    uint32_t displacement=runtime_thread_tcb_offset();
    uint64_t patched=0;
    for (uint64_t s=0;s<count;++s) {
        if (!(segments[s].flags&1) || segments[s].size<sizeof(load)) continue;
        unsigned char *at=image+segments[s].address, *end=at+segments[s].size-sizeof(load);
        for (; at<=end; ++at)
            if (at[0]==0x65 && !memcmp(at,load,sizeof(load))) { memcpy(at+5,&displacement,4); ++patched; at+=sizeof(load)-1; }
    }
    return patched;
}
#endif
#ifndef _WIN32
/* gregs index of each register in x86 order (rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8-r15). */
static const int x86_gregs[16]={REG_RAX,REG_RCX,REG_RDX,REG_RBX,REG_RSP,REG_RBP,REG_RSI,REG_RDI,
                                REG_R8,REG_R9,REG_R10,REG_R11,REG_R12,REG_R13,REG_R14,REG_R15};
/* A read of this process's memory that cannot fault (process_vm_readv): the crash report's. */
static int linux_read(uintptr_t at, void *out, size_t size) {
    struct iovec local = {out, size}, remote = {(void *)at, size};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)size;
}
/* An address for the crash report, as describe_address on Windows: the hooks' thunk pool, a guest offset, the port's
 * code past the image, a host module + offset (and its symbol), or the plain address. */
static void linux_describe(char *out, size_t size, uintptr_t address) {
    Dl_info module;
    if (runtime_near_image_owns(address)) {
        snprintf(out, size, "port thunk (hooks' pool) near the image, image+0x%" PRIxPTR, address - (uintptr_t)image); return;
    }
    if (image && guest_image_size && address - (uintptr_t)image < guest_image_size) {
        snprintf(out, size, "guest offset 0x%" PRIxPTR, address - (uintptr_t)image); return;
    }
    if (image && address - (uintptr_t)image < 0x20000000) {
        snprintf(out, size, "port code past the guest image, image+0x%" PRIxPTR, address - (uintptr_t)image); return;
    }
    if (address > 0x10000 && dladdr((void *)address, &module) && module.dli_fname) {
        const char *base = strrchr(module.dli_fname, '/');
        snprintf(out, size, "%s+0x%" PRIxPTR " (%s)", base ? base + 1 : module.dli_fname,
                 address - (uintptr_t)module.dli_fbase, module.dli_sname ? module.dli_sname : "?");
        return;
    }
    snprintf(out, size, "%p", (void *)address);
}
static void fault(int sig, siginfo_t *info, void *context) {
    greg_t *gregs = ((ucontext_t *)context)->uc_mcontext.gregs;
    /* BB_TIME_SCALE: the game's rdtsc made ud2 (patch_rdtsc) reads the scaled TSC. */
    if (sig == SIGILL && is_patched_rdtsc((uintptr_t)gregs[REG_RIP])) {
        const uint64_t tsc = runtime_guest_tsc();
        gregs[REG_RAX] = (greg_t)(uint32_t)tsc;
        gregs[REG_RDX] = (greg_t)(tsc >> 32);
        gregs[REG_RIP] += 2;
        return;
    }
    /* No MOVBE (AMD FX): the guest's MOVBE is done here (movbe_run). */
    if (sig == SIGILL && image && (uintptr_t)gregs[REG_RIP] - (uintptr_t)image < 0x20000000) {
        uint64_t regs[16];
        for (int i = 0; i < 16; ++i) regs[i] = (uint64_t)gregs[x86_gregs[i]];
        const int n = movbe_run((const unsigned char *)(uintptr_t)gregs[REG_RIP], regs, (uint64_t)gregs[REG_RIP]);
        if (n) {
            for (int i = 0; i < 16; ++i) gregs[x86_gregs[i]] = (greg_t)regs[i];
            gregs[REG_RIP] += n;
            return;
        }
    }
    /* GPU page tracking (write-protected guest pages) is resolved first. */
    if (gpu_enabled && sig == SIGSEGV && bbgpu_handle_fault(context, info->si_addr)) return;
    /* A speculative guest memory read (runtime_memory.c) failed: resume its recovery point. */
    if ((sig == SIGSEGV || sig == SIGBUS) && runtime_fault_recover) {
        sigjmp_buf *recover = runtime_fault_recover;
        runtime_fault_recover = NULL;
        sigset_t unblock;
        sigemptyset(&unblock);
        sigaddset(&unblock, sig);
        pthread_sigmask(SIG_UNBLOCK, &unblock, NULL);
        siglongjmp(*recover, 1);
    }
    /* The process is terminating: dladdr/fprintf are acceptable here. The report as on Windows (fatal_exception):
     * where, what access, which guest thread and fiber, the game frame, the registers, the code around rip, the stack
     * words that point into code and the rbp chain. Memory is read with process_vm_readv: a bad pointer cannot fault. */
    static int reporting;
    if (__atomic_exchange_n(&reporting, 1, __ATOMIC_ACQ_REL)) { for (;;) pause(); } /* another thread is reporting */
    ucontext_t *uc = context;
    const uintptr_t rip = (uintptr_t)gregs[REG_RIP];
    char where[640];
    linux_describe(where, sizeof(where), rip);
    char thread[96];
    const char *guest = runtime_thread_name_here(), *fiber = runtime_fiber_name_here();
    if (fiber) snprintf(thread, sizeof(thread), "thread %ld '%s', fiber '%s'", (long)gettid(), guest ? guest : "?", fiber);
    else if (guest) snprintf(thread, sizeof(thread), "thread %ld '%s'", (long)gettid(), guest);
    else snprintf(thread, sizeof(thread), "thread %ld, host", (long)gettid());
    char game_frame[96]; /* the last game frame started, submitted and presented (loads only) */
    bbgpu_game_frame_text(game_frame, sizeof(game_frame), 1);
    fflush(stdout);
    if (sig == SIGSEGV || sig == SIGBUS) {
        /* x86 page fault error code: bit 1 write, bit 4 instruction fetch */
        const unsigned long err = (unsigned long)gregs[REG_ERR];
        fprintf(stderr, "Fault: %s access to %p at %s (signal %d; %s; %s)\n",
                (err & 16) ? "execute" : (err & 2) ? "write" : "read", info->si_addr, where, sig, thread, game_frame);
    } else {
        fprintf(stderr, "Fault: signal %d (code %d) at %s (%s; %s)\n", sig, info->si_code, where, thread, game_frame);
    }
    fprintf(stderr, "  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n"
            "  r8=%016llx  r9=%016llx  r10=%016llx r11=%016llx\n  r12=%016llx r13=%016llx r14=%016llx r15=%016llx\n",
            (unsigned long long)gregs[REG_RAX], (unsigned long long)gregs[REG_RBX], (unsigned long long)gregs[REG_RCX],
            (unsigned long long)gregs[REG_RDX], (unsigned long long)gregs[REG_RSI], (unsigned long long)gregs[REG_RDI],
            (unsigned long long)gregs[REG_RBP], (unsigned long long)gregs[REG_RSP], (unsigned long long)gregs[REG_R8],
            (unsigned long long)gregs[REG_R9], (unsigned long long)gregs[REG_R10], (unsigned long long)gregs[REG_R11],
            (unsigned long long)gregs[REG_R12], (unsigned long long)gregs[REG_R13], (unsigned long long)gregs[REG_R14],
            (unsigned long long)gregs[REG_R15]);
    if (gpu_enabled) bbgpu_dump_guest_writes(context);
    {   /* the code bytes around rip: a jump into the middle of an instruction or a stub shows */
        unsigned char code[64];
        if (linux_read(rip - 48, code, sizeof(code))) {
            fprintf(stderr, "  code at rip-48:");
            for (int i = 0; i < 64; ++i) fprintf(stderr, "%s%02x", i == 48 ? " |" : " ", code[i]);
            fprintf(stderr, "\n");
        }
    }
    {   /* stack words at rsp that point into code (guest, or a host module dladdr knows): return address candidates */
        const uintptr_t sp = (uintptr_t)gregs[REG_RSP] & ~(uintptr_t)7;
        uint64_t last = 0;
        int shown = 0;
        for (uintptr_t at = sp; at < sp + 32768 && shown < 24; at += 8) {
            uint64_t word = 0;
            if (!linux_read(at, &word, 8)) break;
            if (word == last) continue;
            Dl_info module;
            const int guest = image && word - (uint64_t)(uintptr_t)image < 0x4000000;
            if (!guest && !(word > 0x10000 && dladdr((void *)(uintptr_t)word, &module) && module.dli_fname)) continue;
            linux_describe(where, sizeof(where), (uintptr_t)word);
            fprintf(stderr, "  [rsp+%#llx] %s\n", (unsigned long long)(at - (uintptr_t)gregs[REG_RSP]), where);
            last = word;
            ++shown;
        }
    }
    {   /* rbp chain (guest and host code keep frame pointers) */
        uintptr_t rbp = (uintptr_t)gregs[REG_RBP];
        for (int depth = 0; depth < 24 && rbp; ++depth) {
            uintptr_t frame[2];
            if (!linux_read(rbp, frame, sizeof(frame)) || frame[0] <= rbp) break;
            linux_describe(where, sizeof(where), frame[1]);
            fprintf(stderr, "  #%d %s\n", depth, where);
            rbp = frame[0];
        }
    }
    (void)uc;
    fflush(NULL);
    if (gpu_enabled) bbgpu_release_presents(); /* even presents: else a zombie process */
    runtime_output_flush();
    _exit(128 + sig);
}
#endif
#ifndef _WIN32
/* Watchdog: dump RIP and the rbp frame chain of every thread (guest offsets
 * when inside the image). Reads use process_vm_readv so bad frames cannot fault. */
static uintptr_t exe_base;
static void write_hex(char *out, uint64_t v) {
    const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) out[i] = digits[(v >> (60 - i * 4)) & 15];
}
static void dump_frames(ucontext_t *uc) {
    char line[] = "  tid=0000000000000000 rip=0000000000000000 image-relative=0000000000000000 host-relative=0000000000000000\n";
    uintptr_t rip=(uintptr_t)uc->uc_mcontext.gregs[REG_RIP], rbp=(uintptr_t)uc->uc_mcontext.gregs[REG_RBP];
    uint64_t tid=(uint64_t)gettid();
    /* First argument register: the lock address when a thread waits on a futex. */
    char arg[]="  tid=0000000000000000 rdi=0000000000000000\n";
    write_hex(arg+6,tid); write_hex(arg+27,(uint64_t)uc->uc_mcontext.gregs[REG_RDI]);
    { ssize_t written_=write(2,arg,sizeof(arg)-1); (void)written_; }
    for (int depth=0; depth<24; ++depth) {
        write_hex(line+6,tid); write_hex(line+27,rip); write_hex(line+59,rip-(uintptr_t)image); write_hex(line+90,rip-exe_base);
        { ssize_t written_=write(2,line,sizeof(line)-1); (void)written_; }
        uintptr_t frame[2];
        struct iovec local={frame,sizeof(frame)}, remote={(void *)rbp,sizeof(frame)};
        if (!rbp || process_vm_readv(getpid(),&local,1,&remote,1,0)!=(ssize_t)sizeof(frame)) break;
        if (frame[0]<=rbp) break;
        rbp=frame[0]; rip=frame[1];
    }
}
/* Every thread's stack into the log, once a session (the GPU stall report calls it, as on Windows): each thread is
 * signalled (SIGUSR2) and records its own frames into one slot (the interrupted rip, then the guest's frame-pointer
 * chain in guest code or the host unwinder in host code); the caller waits for it, then names and prints them. */
enum { LDUMP_THREADS=192, LDUMP_FRAMES=40 };
typedef struct { pid_t tid; char name[32]; int frames, answered; uintptr_t pc[LDUMP_FRAMES]; } LinuxThreadStack;
static LinuxThreadStack ldump_slot;
static volatile int ldump_collect, ldump_ready;
static void ldump_record(ucontext_t *uc) {
    LinuxThreadStack *t=&ldump_slot;
    t->frames=0;
    uintptr_t rip=(uintptr_t)uc->uc_mcontext.gregs[REG_RIP], rbp=(uintptr_t)uc->uc_mcontext.gregs[REG_RBP];
    t->pc[t->frames++]=rip;
    if (image && rip-(uintptr_t)image<0x20000000) {
        while (t->frames<LDUMP_FRAMES && rbp) {        /* guest code: its frame pointers */
            uintptr_t frame[2];
            if (!linux_read(rbp,frame,sizeof(frame)) || frame[0]<=rbp) break;
            t->pc[t->frames++]=frame[1];
            rbp=frame[0];
        }
    } else {
        void *frames[LDUMP_FRAMES+2];                  /* host code: the unwinder, through the signal frame */
        const int n=backtrace(frames,LDUMP_FRAMES+2);
        for (int i=2;i<n && t->frames<LDUMP_FRAMES;++i)   /* (its first frame is the interrupted rip again) */
            if (t->frames>1 || (uintptr_t)frames[i]!=rip) t->pc[t->frames++]=(uintptr_t)frames[i];
    }
}
static void thread_dump(int sig, siginfo_t *info, void *context) {
    (void)sig; (void)info;
    if (ldump_collect) { ldump_record(context); __atomic_store_n(&ldump_ready,1,__ATOMIC_RELEASE); return; }
    dump_frames(context);
}
void runtime_dump_thread_stacks(const char *reason) {
    static int done;
    if (__atomic_exchange_n(&done,1,__ATOMIC_ACQ_REL)) return;
    static LinuxThreadStack stacks[LDUMP_THREADS];
    int count=0;
    { void *warm[2]; backtrace(warm,2); }              /* (loads the unwinder before any thread is signalled) */
    const pid_t self=gettid();
    ldump_collect=1;
    DIR *dir=opendir("/proc/self/task");
    for (struct dirent *e; dir && (e=readdir(dir)) && count<LDUMP_THREADS;) {
        const pid_t tid=(pid_t)strtol(e->d_name,NULL,10);
        if (tid<=0) continue;
        LinuxThreadStack *t=&stacks[count];
        t->tid=tid; t->frames=0; t->answered=0; snprintf(t->name,sizeof(t->name),"?");
        char path[64];
        snprintf(path,sizeof(path),"/proc/self/task/%d/comm",(int)tid);
        FILE *f=fopen(path,"r");
        if (f) { if (fgets(t->name,sizeof(t->name),f)) t->name[strcspn(t->name,"\n")]=0; fclose(f); }
        if (tid==self) { snprintf(t->name,sizeof(t->name),"(reporting thread)"); t->answered=1; ++count; continue; }
        __atomic_store_n(&ldump_ready,0,__ATOMIC_RELEASE);
        if (syscall(SYS_tgkill,getpid(),tid,SIGUSR2)) continue;
        for (int w=0; w<200 && !__atomic_load_n(&ldump_ready,__ATOMIC_ACQUIRE); ++w) usleep(1000);
        if (__atomic_load_n(&ldump_ready,__ATOMIC_ACQUIRE)) { ldump_slot.tid=tid; memcpy(t->pc,ldump_slot.pc,sizeof(t->pc)); t->frames=ldump_slot.frames; t->answered=1; }
        ++count;
    }
    if (dir) closedir(dir);
    ldump_collect=0;
    printf("Thread stacks (%s): %d threads\n",reason,count);
    for (int i=0;i<count;++i) {
        const LinuxThreadStack *t=&stacks[i];
        printf("  thread %d '%s':%s",(int)t->tid,t->name,t->answered ? "" : " (no answer: signals blocked)");
        for (int f=0;f<t->frames;++f) {
            char where[640];
            linux_describe(where,sizeof(where),t->pc[f]);
            printf(" %s%s",where,f+1<t->frames ? " <" : "");
        }
        printf("\n");
    }
    fflush(stdout);
}
static void watchdog(int sig, siginfo_t *info, void *context) {
    (void)info;
    const char head[]="STOP: watchdog timeout; thread stacks:\n";
    { ssize_t written_=write(2,head,sizeof(head)-1); (void)written_; }
    dump_frames(context);
    int dir=open("/proc/self/task",O_RDONLY|O_DIRECTORY);
    char buffer[4096];
    long n;
    pid_t self=gettid();
    while (dir>=0 && (n=syscall(SYS_getdents64,dir,buffer,sizeof(buffer)))>0)
        for (long at=0; at<n;) {
            struct { uint64_t ino; int64_t off; unsigned short reclen; unsigned char type; char name[]; } *d=(void *)(buffer+at);
            pid_t tid=(pid_t)strtol(d->name,NULL,10);
            if (tid>0 && tid!=self) { syscall(SYS_tgkill,getpid(),tid,SIGUSR2); usleep(20000); }
            at+=d->reclen;
        }
    usleep(100000);
    _exit(128 + sig);
}
static void *stack_dump_after(void *unused) {
    (void)unused;
    sleep((unsigned)strtoul(getenv("BB_STACK_DUMP_AFTER"),NULL,10));
    runtime_dump_thread_stacks("BB_STACK_DUMP_AFTER");
    return NULL;
}
#endif
/* param.sfo lookup: string or integer value of key, 0 when absent. */
static int sfo_value(const char *path, const char *key, char *text, size_t text_size, uint32_t *number) {
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    unsigned char data[65536];
    size_t n=fread(data,1,sizeof(data),f); fclose(f);
    if (n<20 || memcmp(data,"\0PSF",4)) return 0;
    uint32_t keys, values, count;
    memcpy(&keys,data+8,4); memcpy(&values,data+12,4); memcpy(&count,data+16,4);
    size_t key_size=strlen(key)+1;
    for (uint32_t i=0;i<count && 20+(uint64_t)i*16+16<=n;++i) {
        const unsigned char *e=data+20+i*16;
        uint16_t key_offset, format; uint32_t length, offset;
        memcpy(&key_offset,e,2); memcpy(&format,e+2,2); memcpy(&length,e+4,4); memcpy(&offset,e+12,4);
        /* (64-bit sums: an edited file's offsets must not wrap round into a read outside the data; the key compared
         * only within it, with its end) */
        uint64_t at=(uint64_t)keys+key_offset;
        if (at+key_size>n || (uint64_t)values+offset+length>n || memcmp(data+at,key,key_size)) continue;
        if (format==0x0404 && number && length>=4) { memcpy(number,data+values+offset,4); return 1; }
        if (text && text_size) {
            size_t copy=length<text_size-1 ? length : text_size-1;
            memcpy(text,data+values+offset,copy); text[copy]=0;
        }
        return 1;
    }
    return 0;
}
static int mapped(Segment *segments, uint64_t count, uint64_t address, uint64_t bytes) {
    for (uint64_t i = 0; i < count; ++i)
        if (address >= segments[i].address && bytes <= segments[i].size &&
            address - segments[i].address <= segments[i].size - bytes) return 1;
    return 0;
}
/* BBPATCH2 (patches.py): the patches' image base, then byte writes at image offsets, applied
 * after relocation. A write may replace a whole base-relative pointer slot (60/90 FPS++ swap
 * function pointers): the patch holds the address at the patches' base, rebased here. */
static void apply_patches(const char *path, Segment *segments, uint64_t ns, const Reloc *relocs, uint64_t nr) {
    FILE *f=fopen(path,"rb");
    char magic[8];
    if (!f || fread(magic,1,8,f)!=8 || memcmp(magic,"BBPATCH2",8)) fail("invalid patch file");
    uint64_t base=read64(f), count=read64(f), bytes=0, rebased=0;
    unsigned char data[4096];
    for (uint64_t i=0;i<count;++i) {
        uint64_t offset=read64(f), length=read64(f);
        if (!length || length>sizeof(data) || !mapped(segments,ns,offset,length) || fread(data,1,length,f)!=length)
            fail("bad patch entry");
        uint64_t slots[sizeof(data)/8]; size_t nslots=0;
        for (uint64_t r=0;r<nr;++r) {
            if (!(relocs[r].target<offset+length && offset<relocs[r].target+8)) continue;
            uint64_t target=relocs[r].target, value;
            if (relocs[r].kind || target<offset || target+8>offset+length) fail("patch overlaps a relocation");
            memcpy(&value,data+(target-offset),8);
            if (value<base || !mapped(segments,ns,value-base,1)) fail("patch writes a pointer outside the image");
            slots[nslots++]=target;
        }
        memcpy(image+offset,data,length);
        for (size_t s=0;s<nslots;++s) {
            uint64_t value;
            memcpy(&value,image+slots[s],8);
            value=(uint64_t)(uintptr_t)image+(value-base);
            memcpy(image+slots[s],&value,8);
        }
        rebased+=nslots;
        bytes+=length;
    }
    if (fgetc(f)!=EOF) fail("trailing data in patch file");
    fclose(f);
    printf("Patches: %" PRIu64 " writes, %" PRIu64 " bytes applied, %" PRIu64 " pointers rebased\n",count,bytes,rebased);
}
/* BB_GUEST_HOOKS="offset:bytes,...,START-END": diagnostic call counters on guest functions.
 * The first `bytes` (>= 5, whole position-independent instructions) at each image offset move
 * to a thunk near the image, which counts the call and keeps its first two arguments; START-END
 * hooks every 16-byte aligned function in that range that begins with a frame-pointer prologue.
 * The counts that changed are printed every 2 s. */
#include <pthread.h>
typedef struct { volatile uint64_t calls, rdi, rsi, rdx, rcx, r8, r15; uint64_t offset, printed; } GuestHook;
static GuestHook *guest_hooks;
static size_t guest_hook_count;
static uint64_t guest_image_size;
/* 1 once the image is loaded, patched and protected: its code can be read (it is reserved, unreadable, before). */
static int image_ready;
int runtime_image_ready(void) { return __atomic_load_n(&image_ready, __ATOMIC_ACQUIRE); }
uintptr_t runtime_image_base(void) { return (uintptr_t)image; }
size_t runtime_image_size(void) { return (size_t)guest_image_size; }
/* A pointer argument into the image (or guest memory the tracker knows) shown as text. */
static void print_hook_string(const char *name, uint64_t value) {
    const unsigned char *p=(const unsigned char *)(uintptr_t)value;
    if (value<(uint64_t)(uintptr_t)image || value>=(uint64_t)(uintptr_t)image+guest_image_size-64) return;
    char text[65]; size_t n=0;
    while (n<64 && p[n]>=32 && p[n]<127) { text[n]=(char)p[n]; ++n; }
    text[n]=0;
    if (n>=3) printf("    %s -> \"%s\"\n",name,text);
}
static void *report_guest_hooks(void *unused) {
    (void)unused;
    for (;;) {
#ifdef _WIN32
        Sleep(2000);
#else
        sleep(2);
#endif
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC,&now);
        printf("Hooks at %.1f s\n",(double)now.tv_sec+now.tv_nsec/1e9);
        for (size_t i=0;i<guest_hook_count;++i) {
            GuestHook *h=&guest_hooks[i];
            uint64_t calls=h->calls;
            if (calls==h->printed) continue;
            printf("Hook %#" PRIx64 ": %" PRIu64 " calls (+%" PRIu64 ", last rdi %#" PRIx64 " rsi %#" PRIx64 " rdx %#" PRIx64
                   " rcx %#" PRIx64 " r8 %#" PRIx64 " r15 %#" PRIx64 ")\n",h->offset,calls,calls-h->printed,(uint64_t)h->rdi,
                   (uint64_t)h->rsi,(uint64_t)h->rdx,(uint64_t)h->rcx,(uint64_t)h->r8,(uint64_t)h->r15);
            h->printed=calls;
            print_hook_string("rdi",h->rdi); print_hook_string("rsi",h->rsi);
            print_hook_string("rdx",h->rdx); print_hook_string("rcx",h->rcx);
        }
        fflush(stdout);
    }
    return NULL;
}
/* BB_HOOK_DUMP=<hook offset>:<bytes>:<file>: every 20 ms the memory at the hook's last rdi
 * (an object) is appended to <file> as [double time][bytes] records (finding fields that follow
 * a value, e.g. a camera angle). */
static void *dump_hook_object(void *unused) {
    (void)unused;
    const char *spec=getenv("BB_HOOK_DUMP");
    char *end;
    const uint64_t offset=strtoull(spec,&end,0);
    const size_t bytes=*end==':' ? (size_t)strtoull(end+1,&end,0) : 0;
    FILE *f=*end==':' ? fopen(end+1,"wb") : NULL;
    GuestHook *h=NULL;
    for (size_t i=0;i<guest_hook_count;++i) if (guest_hooks[i].offset==offset) h=&guest_hooks[i];
    if (!f || !h || !bytes) { printf("BB_HOOK_DUMP: bad specification\n"); return NULL; }
    unsigned char *copy=malloc(bytes);
    const uint64_t before=getenv("BB_HOOK_DUMP_BEFORE") ? strtoull(getenv("BB_HOOK_DUMP_BEFORE"),NULL,0) : 0;
    for (;;) {
#ifdef _WIN32
        Sleep(50);
#else
        usleep(50000);
#endif
        const uint64_t object=h->rdi ? h->rdi-before : 0;
        if (!object) continue;
#ifdef _WIN32
        MEMORY_BASIC_INFORMATION info;
        if (!VirtualQuery((const void *)(uintptr_t)object,&info,sizeof(info)) || info.State!=MEM_COMMIT ||
            (uint64_t)(uintptr_t)info.BaseAddress+info.RegionSize<object+bytes) continue;
#endif
        memcpy(copy,(const void *)(uintptr_t)object,bytes);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC,&now);
        const double t=(double)now.tv_sec+now.tv_nsec/1e9;
        fwrite(&t,sizeof(t),1,f);
        fwrite(copy,1,bytes,f);
        fflush(f);
    }
    return NULL;
}
/* Bytes of whole instructions (>= 5) a frame-pointer prologue at `f` can move, 0 if unknown. */
static size_t prologue_bytes(const unsigned char *f) {
    if (memcmp(f,"\x55\x48\x89\xe5",4)) return 0;
    if (f[4]==0x41 && f[5]>=0x50 && f[5]<=0x57) return 6;
    if (f[4]>=0x50 && f[4]<=0x57) return 5;
    if (f[4]==0x48 && f[5]==0x83 && f[6]==0xec) return 8;
    if (f[4]==0x48 && f[5]==0x81 && f[6]==0xec) return 11;
    return 0;
}
static void install_guest_hooks(Segment *segments, uint64_t ns) {
    const char *spec=getenv("BB_GUEST_HOOKS");
    if (!spec || !*spec) return;
    enum { MAX_HOOKS=16384, THUNK=80 };
    guest_hooks=calloc(MAX_HOOKS,sizeof(*guest_hooks));
    uint64_t end_of_image=0;
    for (uint64_t s=0;s<ns;++s) if (segments[s].address+segments[s].size>end_of_image) end_of_image=segments[s].address+segments[s].size;
    guest_image_size=end_of_image;
    unsigned char *thunks=NULL;
#ifdef _WIN32
    /* rel32 jumps: the thunks within 2 GiB of the image. */
    uint64_t base=((uint64_t)(uintptr_t)image+end_of_image+0xffff)&~(uint64_t)0xffff;
    for (uint64_t step=0;!thunks && step<(1900ull<<20);step+=1u<<16) {
        thunks=VirtualAlloc((void *)(uintptr_t)(base+step),(size_t)MAX_HOOKS*THUNK,MEM_RESERVE|MEM_COMMIT,PAGE_EXECUTE_READWRITE);
        if (!thunks && (uint64_t)(uintptr_t)image>step+(2u<<20))
            thunks=VirtualAlloc((void *)(uintptr_t)(((uint64_t)(uintptr_t)image-step-(2u<<20))&~(uint64_t)0xffff),
                                (size_t)MAX_HOOKS*THUNK,MEM_RESERVE|MEM_COMMIT,PAGE_EXECUTE_READWRITE);
    }
#endif
    if (!thunks) fail("BB_GUEST_HOOKS: no thunk memory near the image");
    for (const char *p=spec;*p;) {
        char *end;
        uint64_t first=strtoull(p,&end,0), last=first, n=0;
        if (*end==':') n=strtoull(end+1,&end,0);
        else if (*end=='-') last=strtoull(end+1,&end,0);
        else fail("bad BB_GUEST_HOOKS entry");
        if (*end && *end!=',') fail("bad BB_GUEST_HOOKS entry");
        p=*end==',' ? end+1 : end;
        for (uint64_t offset=first;offset<=last;offset+=first==last ? 1 : 16) {
            if (!mapped(segments,ns,offset,16)) { if (first==last) fail("bad BB_GUEST_HOOKS entry"); continue; }
            unsigned char *f=image+offset;
            size_t moved=first==last ? (size_t)n : prologue_bytes(f);
            if (first!=last && !moved) continue;
            if (moved<5 || moved>16 || guest_hook_count==MAX_HOOKS) fail("bad BB_GUEST_HOOKS entry");
            GuestHook *h=&guest_hooks[guest_hook_count];
            unsigned char *t=thunks+guest_hook_count*THUNK;
            ++guest_hook_count;
            h->offset=offset;
            uintptr_t slot=(uintptr_t)h;
            size_t k=0;
            t[k++]=0x50;                                                /* push rax */
            t[k++]=0x48; t[k++]=0xb8; memcpy(t+k,&slot,8); k+=8;        /* movabs rax, hook */
            t[k++]=0xf0; t[k++]=0x48; t[k++]=0xff; t[k++]=0x00;         /* lock inc qword [rax] */
            t[k++]=0x48; t[k++]=0x89; t[k++]=0x78; t[k++]=0x08;         /* mov [rax+8], rdi */
            t[k++]=0x48; t[k++]=0x89; t[k++]=0x70; t[k++]=0x10;         /* mov [rax+16], rsi */
            t[k++]=0x48; t[k++]=0x89; t[k++]=0x50; t[k++]=0x18;         /* mov [rax+24], rdx */
            t[k++]=0x48; t[k++]=0x89; t[k++]=0x48; t[k++]=0x20;         /* mov [rax+32], rcx */
            t[k++]=0x4c; t[k++]=0x89; t[k++]=0x40; t[k++]=0x28;         /* mov [rax+40], r8 */
            t[k++]=0x4c; t[k++]=0x89; t[k++]=0x78; t[k++]=0x30;         /* mov [rax+48], r15 */
            t[k++]=0x58;                                                /* pop rax */
            memcpy(t+k,f,moved); k+=moved;                              /* the moved instructions */
            int32_t back=(int32_t)((int64_t)(uintptr_t)(f+moved)-(int64_t)(uintptr_t)(t+k+5));
            t[k++]=0xe9; memcpy(t+k,&back,4); k+=4;                     /* jmp offset+moved */
            int32_t to=(int32_t)((int64_t)(uintptr_t)t-(int64_t)(uintptr_t)(f+5));
            f[0]=0xe9; memcpy(f+1,&to,4); memset(f+5,0x90,moved-5);
        }
    }
    printf("Hooks: %zu guest functions counted\n",guest_hook_count);
    pthread_t thread;
    pthread_create(&thread,NULL,report_guest_hooks,NULL);
    if (getenv("BB_HOOK_DUMP")) pthread_create(&thread,NULL,dump_hook_object,NULL);
}
/* Game callbacks (runtime_guest_callbacks: mouse camera): a guest function whose code matches
 * the expected bytes calls a host function first, with rdi, rsi, the image base and r14 (Microsoft
 * x64 convention on every host). The thunk keeps the guest's registers and flags, so it also
 * works inside a function. */
static unsigned char *near_image_memory(size_t size) { return runtime_near_image_alloc(size); }
/* A thunk inside a guest function that calls host code keeps all of ymm0-15 whole: under the Microsoft x64
 * convention xmm6-15 keep only their low halves across a call and every upper half is free to change (a vzeroupper
 * in host code clears them all), while the guest may hold 256-bit values in any of them there (review 2026-11-27
 * guest_patches A2; the game's job worker loop moves ymm data). vmovdqu [rsp+base+32x], ymmx (store) or back
 * (load); 16 x 9 bytes. AVX is required at start (cpu_check.c). */
static size_t emit_ymm_spill(unsigned char *t, uint32_t base, int store) {
    size_t k=0;
    for (int x=0;x<16;++x) {
        const uint32_t disp=base+32u*(uint32_t)x;
        t[k++]=0xc5; t[k++]=x<8 ? 0xfe : 0x7e; t[k++]=store ? 0x7f : 0x6f; t[k++]=(unsigned char)(0x84|(x&7)<<3); t[k++]=0x24;
        memcpy(t+k,&disp,4); k+=4;
    }
    return k;
}
/* A thunk that calls `callback` (Microsoft x64: rdi, rsi, the image base, r14) with the guest's
 * registers and flags kept, runs the `moved` bytes of position-independent instructions from `f`
 * and jumps back; `f` jumps to it. 0 without thunk memory. */
#define CALLBACK_THUNK_BYTES 32768 /* ~310 bytes per thunk (saves, red-zone step, ymm spills): about 100 hooks */
static unsigned char *callback_thunks;
static size_t callback_thunks_used;
/* `resume` (or NULL: f + moved): where the thunk jumps back to. */
static int callback_thunk_to(unsigned char *f, size_t moved, const void *callback, unsigned char *resume) {
    if (!callback_thunks && !(callback_thunks=near_image_memory(CALLBACK_THUNK_BYTES))) {
        printf("Callbacks: no thunk memory\n");
        return 0;
    }
    if (callback_thunks_used+512>CALLBACK_THUNK_BYTES) {
        printf("Callbacks: thunk memory full\n");
        return 0;
    }
    unsigned char *t=callback_thunks+callback_thunks_used;
    size_t k=0;
    /* lea rsp, [rsp-0x80] (a hook inside a leaf function must not touch the 128 bytes below rsp
     * it keeps locals in; after drakolordx7, upstream PR #396); pushfq; push rax rcx rdx r8-r11 rbx;
     * mov rbx, rsp; and rsp, -16; sub rsp, 0x230; mov [rsp+0x20], rbx (works at a function's start
     * and inside it). The callback's 5th argument is rbx: the saved registers rbx r11 r10 r9 r8
     * rdx rcx rax rflags (Umar-Qayyum-dev's raw mouse), then the 128-byte red-zone step, then (at
     * a function's start) the return address: regs[9 + 16]. ymm0-15 whole at +0x30 (emit_ymm_spill). */
    static const unsigned char save[]={0x48,0x8d,0x64,0x24,0x80,0x9c,0x50,0x51,0x52,0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53,0x53,
                                       0x48,0x89,0xe3,0x48,0x83,0xe4,0xf0,0x48,0x81,0xec,0x30,0x02,0x00,0x00,
                                       0x48,0x89,0x5c,0x24,0x20};
    memcpy(t+k,save,sizeof(save)); k+=sizeof(save);
    k+=emit_ymm_spill(t+k,0x30,1);
    t[k++]=0x48; t[k++]=0x89; t[k++]=0xf9;                      /* mov rcx, rdi */
    t[k++]=0x48; t[k++]=0x89; t[k++]=0xf2;                      /* mov rdx, rsi */
    const uintptr_t base=(uintptr_t)image, host=(uintptr_t)callback;
    t[k++]=0x49; t[k++]=0xb8; memcpy(t+k,&base,8); k+=8;        /* movabs r8, image */
    t[k++]=0x4d; t[k++]=0x89; t[k++]=0xf1;                      /* mov r9, r14 */
    t[k++]=0x48; t[k++]=0xb8; memcpy(t+k,&host,8); k+=8;        /* movabs rax, callback */
    t[k++]=0xff; t[k++]=0xd0;                                   /* call rax */
    k+=emit_ymm_spill(t+k,0x30,0);
    /* mov rsp, rbx; pop rbx r11-r8 rdx rcx rax; popfq; lea rsp, [rsp+0x80] */
    static const unsigned char restore[]={0x48,0x89,0xdc,0x5b,0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,
                                          0x5a,0x59,0x58,0x9d,0x48,0x8d,0xa4,0x24,0x80,0x00,0x00,0x00};
    memcpy(t+k,restore,sizeof(restore)); k+=sizeof(restore);
    memcpy(t+k,f,moved); k+=moved;                              /* the moved instructions */
    int32_t back=(int32_t)((int64_t)(uintptr_t)(resume ? resume : f+moved)-(int64_t)(uintptr_t)(t+k+5));
    t[k++]=0xe9; memcpy(t+k,&back,4); k+=4;
    int32_t to=(int32_t)((int64_t)(uintptr_t)t-(int64_t)(uintptr_t)(f+5));
    f[0]=0xe9; memcpy(f+1,&to,4);
    if (moved>5) memset(f+5,0x90,moved-5);
    callback_thunks_used+=(k+15)&~(size_t)15;
    return 1;
}
/* The guest's xmm0-15 (the low halves of its ymm registers) as the thunk saved them (and restores them after the
 * callback): a callback may change them. `regs` is the callback's 5th argument (the thunk's rsp after its pushes);
 * the thunk aligned it down to 16, took 0x230 off and stored ymm x at +0x30 + 32 x. */
float *runtime_callback_xmm(const uint64_t *regs, int x) {
    return (float *)(((uintptr_t)regs & ~(uintptr_t)15) - 0x230 + 0x30 + 32u * (unsigned)x);
}
static int callback_thunk(unsigned char *f, size_t moved, const void *callback) {
    return callback_thunk_to(f,moved,callback,NULL);
}
static void install_game_callbacks(Segment *segments, uint64_t ns, uint64_t image_size) {
    size_t count=0, look_count=0, menu_count=0;
    const RuntimeGuestCallback *callbacks=runtime_guest_callbacks(&count);
    guest_image_size=image_size;
    /* Mouse look (runtime_mouselook.c): its sites after the others, for the game and version found here. */
    runtime_mouselook_prepare(image,image_size);
    const RuntimeGuestCallback *look=runtime_mouselook_callbacks(&look_count);
    /* The mouse in the menus (runtime_menumouse.c, by antikmewzik): the sites of the code found here. */
    runtime_menumouse_prepare(image,image_size);
    const RuntimeGuestCallback *menu=runtime_menumouse_callbacks(&menu_count);
    /* The scene at its own size (runtime_scenesize.c, BB_SCENE_OWN_SIZE=1): the target setup and its creators. */
    size_t scene_count=0;
    runtime_scenesize_prepare(image,image_size);
    const RuntimeGuestCallback *scene=runtime_scenesize_callbacks(&scene_count);
    /* A patch in two parts (a stub in a dead path, ", stub)", then the jump or call to it, ", jump)" or ", call)",
     * the next entry): the jump goes in only after its stub did. */
    int stub_in=0;
    for (size_t i=0;i<count+look_count+menu_count+scene_count;++i) {
        const RuntimeGuestCallback *c=i<count ? &callbacks[i] : i<count+look_count ? &look[i-count] :
                                      i<count+look_count+menu_count ? &menu[i-count-look_count] : &scene[i-count-look_count-menu_count];
        const int is_stub=strstr(c->name,", stub)")!=NULL;
        const int needs_stub=strstr(c->name,", jump)")!=NULL || strstr(c->name,", call)")!=NULL;
        if (is_stub) stub_in=0;
        if (!mapped(segments,ns,c->offset,c->signature_size) ||
            memcmp(image+c->offset,c->signature,c->signature_size)) continue;
        if (needs_stub && !stub_in) {
            printf("Callbacks: %s at %#" PRIx64 " left out (its stub did not go in)\n",c->name,c->offset);
            continue;
        }
        /* BB_SKIP_CALLBACKS=<text;text>: leave out the callbacks and patches whose name contains one of them (tests) */
        const char *skip=getenv("BB_SKIP_CALLBACKS");
        if (skip && *skip) {
            char list[512];
            snprintf(list,sizeof(list),"%s",skip);
            int skipped=0;
            for (char *tok=strtok(list,";"); tok; tok=strtok(NULL,";")) if (*tok && strstr(c->name,tok)) skipped=1;
            if (skipped) { printf("Callbacks: %s at %#" PRIx64 " SKIPPED (BB_SKIP_CALLBACKS)\n",c->name,c->offset); continue; }
        }
        /* Single fixes with a switch of their own (name contains the text, the variable is 0: left out). */
        static const struct { const char *text, *env; } switches[]={{"light ortho guard","BB_LIGHT_ORTHO_GUARD"},
                                                                      {"buddy zone","BB_U2_BUDDY_ZONE"},
                                                                      {"camera additive fade-out","BB_CAMERA_ADDITIVE_FADE"}};
        const char *off=NULL;
        for (size_t k=0;k<sizeof(switches)/sizeof(*switches);++k) {
            const char *e=getenv(switches[k].env);
            if (strstr(c->name,switches[k].text) && e && e[0]=='0') off=switches[k].env;
        }
        if (off) { printf("Callbacks: %s at %#" PRIx64 " off (%s=0)\n",c->name,c->offset,off); continue; }
        /* Diagnosis hooks (name contains "(diagnosis"): only with BB_NPC_LOG=1 (runtime_npcdiag.c). */
        /* (BB_BUDDY_ZONE_TRACE=1 also installs the buddy zone ones, runtime_buddyzone.c) */
        /* "sniper trace" hooks: only with BB_SNIPER_TRACE=1 (runtime_u2sniper.c) */
        if (strstr(c->name,"sniper trace")) {
            const char *e=getenv("BB_SNIPER_TRACE");
            if (!(e && e[0]=='1')) continue;
        }
        if (strstr(c->name,"(diagnosis")) {
            const char *e=getenv("BB_NPC_LOG"), *t=getenv("BB_BUDDY_ZONE_TRACE");
            if (!(e && e[0]=='1') && !(strstr(c->name,"buddy") && t && t[0]=='1')) continue;
        }
        if (!c->callback) {
            memcpy(image+c->offset,c->patch,c->moved);
            if (is_stub) stub_in=1;
            printf("Callbacks: %s at %#" PRIx64 " (patch)\n",c->name,c->offset);
            continue;
        }
        if (!callback_thunk(image+c->offset,c->moved,(const void *)c->callback)) return;
        printf("Callbacks: %s at %#" PRIx64 "\n",c->name,c->offset);
    }
}
/* Render command contexts (ndgi): Begin and End are hooked to keep a per-thread flag, set while a
 * job worker has a context open (runtime_ndgi_open, cleared too when a fiber leaves the thread,
 * runtime_fiber.c), used by the job wait patch below. A context records its worker at Begin
 * (+0xe810) and asserts the same one at End ("m_workerThreadIndex == GetCurrentWorkerThreadIndex()"). */
extern _Thread_local int runtime_ndgi_open; /* runtime_fiber.c */
static void __attribute__((ms_abi)) ndgi_end(uint64_t rdi, uint64_t rsi, uint64_t base, uint64_t r14) {
    (void)rdi; (void)rsi; (void)base; (void)r14;
    runtime_ndgi_open=0;
}
static void __attribute__((ms_abi)) ndgi_begin(uint64_t rdi, uint64_t rsi, uint64_t base, uint64_t r14) {
    (void)rdi; (void)rsi; (void)base; (void)r14;
    runtime_ndgi_open=1;
}
static int64_t find_masked(const char *hex, uint64_t size);
static void install_ndgi_hooks(uint64_t image_size) {
    const char *wait=getenv("BB_JOB_LOCK_WAIT_MS");
    if (wait && wait[0]=='0' && !wait[1]) return; /* nothing uses the flag */
    static const unsigned char begin[]={0x49,0x89,0x84,0x24,0x10,0xe8,0x00,0x00}; /* mov [r12+0xe810], rax */
    int64_t begin_at=-1;
    for (uint64_t at=0;at+16<=image_size;++at) {
        if (image[at]!=0x49 || memcmp(image+at,begin,sizeof(begin))) continue;
        if (begin_at>=0) { begin_at=-2; break; }
        begin_at=(int64_t)at;
    }
    size_t begin_len=8;
    if (begin_at==-1) {
        /* US 1.02 (as CUSA02344): the worker path's mov [r15+0xe810], r12 */
        begin_at=find_masked("4d89a710e80000",image_size);
        begin_len=7;
    }
    if (begin_at>=0 && callback_thunk(image+begin_at,begin_len,(const void *)ndgi_begin))
        printf("Render contexts: begin hooked at %#" PRIx64 "\n",(uint64_t)begin_at);
    else
        printf("Render contexts: begin site %s\n",begin_at==-2 ? "not unique" : "not found");
    /* End: mov rbx,[r14+0xe810]; call GetCurrentWorkerThreadIndex; cmp rbx,rax; je */
    static const unsigned char head[]={0x49,0x8b,0x9e,0x10,0xe8,0x00,0x00,0xe8};
    static const unsigned char tail[]={0x48,0x39,0xc3,0x74};
    int64_t found=-1;
    for (uint64_t at=0;at+16<=image_size;++at) {
        if (image[at]!=0x49 || memcmp(image+at,head,sizeof(head)) || memcmp(image+at+12,tail,sizeof(tail))) continue;
        if (found>=0) { printf("Render contexts: end site not unique\n"); return; }
        found=(int64_t)at;
    }
    if (found<0) {
        /* US 1.02: cmp byte [r15+0xe7dc],0; je; mov r12,[r15+0xe810] (the index call is inlined) */
        const int64_t us=find_masked("4180bfdce70000 00 0f84???????? 4d8ba710e80000",image_size);
        if (us>=0) found=us+14;
    }
    if (found<0) { printf("Render contexts: end site not found\n"); return; }
    if (callback_thunk(image+found,7,(const void *)ndgi_end))
        printf("Render contexts: end hooked at %#" PRIx64 "\n",(uint64_t)found);
}
/* Naughty Dog's job system: a worker with no job checks the queues again after a pause and only
 * sleeps (scePthreadCondTimedwait) when a flag of the scheduler allows it, which it does not here:
 * U2's museum, standing, 4-5 workers at 75-93 % CPU spun there on Umar's 4-core/8-thread PC
 * (CPU at 98 %), and the game's main thread and the port's GPU threads got less of it. On the
 * PS4 every worker has a core of its own. At the point both idle paths meet (mov r8, r14; cmp
 * r13d, 3; ja; ...; rdtsc), found by its code in any version of the three games, the worker now
 * yields its CPU to a thread that wants one (SwitchToThread: no wait when none does).
 * BB_JOB_YIELD=0: off; BB_TOGGLE_FILE bit 61: off while running. */
extern uint64_t runtime_disabled_optimizations;
static int job_yield_on;     /* the idle check yields; 0: the hook is there for the deferred counter free only */
static int cf_on, cf_want;   /* the deferred counter free (cf_free_deferred): on, wanted (BB_COUNTER_FREE) */
static int job_idle_hooked;
static void cf_pass(void);
static void cf_idle_flush(void);
static void __attribute__((ms_abi)) job_idle_yield(uint64_t rdi, uint64_t rsi, uint64_t base,
                                                   uint64_t r14) {
    (void)rdi; (void)rsi; (void)base; (void)r14;
    /* A freeze (the preparation page, the background and menu pauses) stops idle workers here too: they spin with
     * 12+ hardware threads and otherwise kept running queued jobs while the game was to stand still (review
     * 2026-11-27 hle_core B3). The worker holds no job or lock here. */
    runtime_freeze_point();
    if (cf_on) { cf_pass(); cf_idle_flush(); }   /* the worker holds no job (or lock) here (the deferred counter free) */
    if (!job_yield_on) return;
    if (__atomic_load_n(&runtime_disabled_optimizations,__ATOMIC_RELAXED) & (UINT64_C(1)<<61)) return;
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
}
/* Windows' Meltdown mitigation (kernel VA shadow, on Intel CPUs before about the 8th generation)
 * makes every kernel call much dearer, and the idle workers call SwitchToThread thousands of times
 * a second: an i7-7700K player's U3 (CPU-bound, ~1900 draws) ran ~50 FPS with the yield and ~55
 * without it, while newer CPUs gain ~4 % from it (2026-10-26). */
static int kernel_va_shadow_on(void) {
#ifdef _WIN32
    typedef LONG (WINAPI *QuerySystem)(ULONG,void *,ULONG,ULONG *);
    const QuerySystem query=(QuerySystem)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"),"NtQuerySystemInformation");
    ULONG flags=0;
    /* SystemKernelVaShadowInformation (196): bit 0 = KvaShadowEnabled */
    return query && query(196,&flags,sizeof(flags),NULL)>=0 && (flags&1);
#else
    /* Linux's: page table isolation ("Mitigation: PTI") */
    char text[128]="";
    FILE *f=fopen("/sys/devices/system/cpu/vulnerabilities/meltdown","r");
    if (f) { if (!fgets(text,sizeof(text),f)) text[0]=0; fclose(f); }
    return strstr(text,"PTI")!=NULL;
#endif
}
static void install_job_idle_yield(uint64_t image_size) {
    const char *env=getenv("BB_JOB_YIELD");
    { const char *cf=getenv("BB_COUNTER_FREE"); cf_want=!(cf && cf[0]=='0'); }
    job_yield_on=1;
    if (env && env[0]=='0') { printf("Job workers: idle ones do not yield (BB_JOB_YIELD=0)\n"); job_yield_on=0; }
    else if (!(env && env[0]=='1') && kernel_va_shadow_on()) {
        printf("Job workers: idle ones do not yield (kernel VA shadow on: kernel calls are slow; BB_JOB_YIELD=1 yields)\n");
        job_yield_on=0;
    }
    if (!job_yield_on && !cf_want) return;
    /* US / EU-Russian 1.02: mov r8,r14; cmp r13d,3; ja; mov rax,[r15]; mov rcx,[rax+r12*8+d32]; rdtsc.
     * EU 1.02 (CUSA02343): the same with other registers: cmp r12d,3; mov rax,[r13]. */
    static const struct { unsigned char head[7]; unsigned char tail[8]; size_t tail_len; } forms[]={
        {{0x4d,0x89,0xf0,0x41,0x83,0xfd,0x03},{0x49,0x8b,0x07,0x4a,0x8b,0x8c,0xe0},7},
        {{0x4d,0x89,0xf0,0x41,0x83,0xfc,0x03},{0x49,0x8b,0x45,0x00,0x4a,0x8b,0x8c,0xe0},8},
    };
    int hooked=0;
    for (uint64_t at=0;at+32<=image_size;++at) {
        const unsigned char *c=image+at;
        if (c[0]!=0x4d) continue;
        int form=-1;
        for (int f=0;f<2 && form<0;++f) if (!memcmp(c,forms[f].head,7)) form=f;
        if (form<0) continue;
        size_t j=7;
        if (c[j]==0x0f && c[j+1]==0x87) j+=6;       /* ja rel32 */
        else if (c[j]==0x77) j+=2;                  /* ja rel8 */
        else continue;
        const size_t tl=forms[form].tail_len;
        if (memcmp(c+j,forms[form].tail,tl) || c[j+tl+4]!=0x0f || c[j+tl+5]!=0x31) continue;
        if (!callback_thunk(image+at,sizeof(forms[form].head),(const void *)job_idle_yield)) break;
        if (job_yield_on) printf("Job workers: the idle check at %#" PRIx64 " yields the CPU\n",at);
        ++hooked;
    }
    job_idle_hooked=hooked==1;
    if (!hooked) printf("Job workers: idle check not found\n");
}
/* Naughty Dog's FrameBegin (ndlib/render/fg-draw-mgr.cpp) asserts that the frame it recycles,
 * three back, has its GPU end-of-pipe tick (set by the game's EOP interrupt handler). It never
 * waits: on PS4 the GPU always keeps up. Here the GPU side can fall behind (shaders building on a
 * first run, an upscaler starting) and the game stopped right after U1's first cutscene. The
 * assertion's branch is found through its message, in any version of the three games, and the
 * failed check now waits (pause, check again) instead. */
/* BB_EOP_WAIT_STATS=1 (diagnosis): FrameBegin's EOP tick wait goes through here once per spin: consecutive calls
 * under 1 ms apart are one wait. Every 5 s: waits per second and the time spent waiting. */
static void eop_wait_spin(void) {
    static uint64_t last, window_tsc, waits, wait_ticks;
    static struct timespec window_wall;
    const uint64_t now=__rdtsc();
    if (!window_tsc) { window_tsc=now; timespec_get(&window_wall,TIME_UTC); }
    if (now-last>4000000ull) ++waits; else wait_ticks+=now-last;  /* ~1 ms at 4 GHz */
    last=now;
    __builtin_ia32_pause();
    if (now-window_tsc>20000000000ull) {                             /* ~5 s */
        struct timespec wall; timespec_get(&wall,TIME_UTC);
        const double seconds=(double)(wall.tv_sec-window_wall.tv_sec)+(wall.tv_nsec-window_wall.tv_nsec)*1e-9;
        const double ticks_per_ms=(double)(now-window_tsc)/(seconds*1000.0);
        printf("EOP tick waits: %.0f/s, %.1f ms/s waiting (%.2f ms each)\n",waits/seconds,
               wait_ticks/ticks_per_ms/seconds,waits ? wait_ticks/ticks_per_ms/(double)waits : 0.0);
        fflush(stdout);
        window_tsc=now; window_wall=wall; waits=0; wait_ticks=0;
    }
}
static void patch_eop_tick_wait(uint64_t image_size) {
    static const char message[]="GetRenderFrameParams(frameToFreeInstancesFor)->m_gfxEopTick";
    unsigned char *text=NULL;
    for (uint64_t i=0;i+sizeof(message)<=image_size;++i)
        if (image[i]=='G' && !memcmp(image+i,message,sizeof(message))) { text=image+i; break; }
    if (!text) return;
    int patched=0;
    for (uint64_t at=0;at+7<=image_size;++at) {
        /* lea reg, [rip+rel32] -> the message (REX.W, any register) */
        if ((image[at]&0xfb)!=0x48 || image[at+1]!=0x8d || (image[at+2]&0xc7)!=0x05) continue;
        int32_t rel; memcpy(&rel,image+at+3,4);
        if (image+at+7+rel!=text) continue;
        /* The assertion path ends in the int 0x41 shortly after the message is loaded. */
        unsigned char *trap=NULL;
        for (unsigned char *q=image+at+7;q<image+at+0x80 && q+2<=image+image_size;++q)
            if (q[0]==0xcd && q[1]==0x41) { trap=q; break; }
        if (!trap) continue;
        /* Up to 0x100 bytes before the trap: cmp qword [base(+index*scale)+disp8/32], 0 (REX.W 83 /7,
         * mod 01/10, with or without SIB: 1.00 has [rax+0xa08], US 1.02 [rax+rcx+0xa08]), then a short or
         * near jne past the trap (the assertion is the fall-through) or je to the assertion. The assertion
         * path is dead code ending in the trap; its first 7 bytes become pause; jmp back to the cmp. */
        for (unsigned char *c=trap-2;c>image && trap-c<=0x100;--c) {
            if ((c[0]&0xf8)!=0x48 || c[1]!=0x83 || ((c[2]>>3)&7)!=7) continue;
            const int mod=c[2]>>6, sib=(c[2]&7)==4;
            if (mod!=1 && mod!=2) continue;
            const int length=3+sib+(mod==2 ? 4 : 1);
            if (c[length]!=0x00) continue;
            unsigned char *j=c+length+1, *target, *after;
            int jne;
            if (j[0]==0x75 || j[0]==0x74) { target=j+2+(int8_t)j[1]; after=j+2; jne=j[0]==0x75; }
            else if (j[0]==0x0f && (j[1]==0x85 || j[1]==0x84)) {
                int32_t d; memcpy(&d,j+2,4); target=j+6+d; after=j+6; jne=j[1]==0x85;
            } else continue;
            unsigned char *path=jne ? after : target;
            if (jne ? target<=trap : target<=c) continue;
            if (path<c || path+7>trap+2) continue;
            const char *eop_stats=getenv("BB_EOP_WAIT_STATS");
            if (eop_stats && eop_stats[0]=='1' && callback_thunk_to(path,0,(const void *)eop_wait_spin,c)) {
                printf("Frame pacing: EOP tick waits measured (BB_EOP_WAIT_STATS=1)\n");
            } else {
                const int32_t back=(int32_t)(c-(path+7));
                path[0]=0xf3; path[1]=0x90; path[2]=0xe9; memcpy(path+3,&back,4);
            }
            printf("Frame pacing: the EOP tick check at %#" PRIx64 " waits for the GPU\n",(uint64_t)(c-image));
            ++patched;
            break;
        }
    }
    if (!patched) printf("Frame pacing: EOP tick check not found\n");
}
/* U1 without the collection menu (BB_SKIP_COLLECTION_MENU=1, the launcher's Drake's Fortune card).
 * eboot.bin holds the collection's front end and U1 in one menu host (menuhost.cpp) and boots through the tasks
 * of the level main-menu: ndi (the logos), boot-loader, menu (dc1 tasks.bin). The boot-loader task's manager
 * (TaskManagerBootLoader) opens the collection's front end from its menu callback (1.00, EU and US:
 * image+0x65d540, title page 0x14b0b0; 1.02: image+0x6734a0, 0x14b570). The carousel's U1 card goes on to the
 * task menu, whose manager (TaskManagerMainMenu) opens U1's front end; the music manager plays the playlist of
 * the task that runs (U1's: *music-playlist-main-menu*, Nate's theme; the boot-loader's:
 * *music-playlist-shell-main-menu*, the collection's). The callback has the game's own way past the collection:
 * when the boot loader is not to be shown (cfg+0x39c0; u1data's gameconfig.txt passes "showbootloader", which
 * clears it) it completes its task (TaskManager::Complete, vtable +0x90) and the game goes on to the task menu.
 * The first call takes that branch (a thunk at the callback's start), so the collection's title never shows and
 * U1's front end and music come as after the U1 card; later calls (back to the collection from U1's menu) open
 * the collection as before. (Until #41 the skip opened U1's front end inside the boot-loader task: the
 * collection's music played on.) */
/* BB_TIME_SCALE (runtime_kernel.c) slows the clocks the guest reads through the kernel; U2 and U3
 * also read the TSC themselves. Their rdtsc instructions become ud2 (same length) and the fault
 * handler returns the scaled TSC (vectored_fault). All sites of a list must match, else nothing
 * is patched. */
#include "u2_rdtsc_sites.h"
#include "u3_rdtsc_sites.h"
#include "u2_us_rdtsc_sites.h"
#include "u3_us_rdtsc_sites.h"
static const uint32_t *rdtsc_sites;
static size_t rdtsc_count;
uint64_t runtime_guest_tsc(void);
uint64_t runtime_tsc_frequency(void);  /* runtime_kernel.c */
double runtime_time_scale_now(void);
int runtime_time_scaled(void);
static int rdtsc_patched;
static int64_t paced_clock_site=-1; /* the frame clock read (find_frame_clock): not one of the time scale ud2 sites */
void runtime_patch_ultrawide(unsigned char *code, uint64_t size, uint64_t image_end);
extern int runtime_ultrawide_fill;
void runtime_patch_resolution(unsigned char *code, uint64_t size, uint64_t image_end);
void runtime_patch_projection_jitter(unsigned char *code, uint64_t size);
void runtime_reserve_projection_jitter(unsigned char *image, uint64_t size);
static void patch_rdtsc(uint64_t image_size) {
    if (!runtime_time_scaled()) return;
    static const struct { const uint32_t *sites; size_t count; } lists[]={
        {u3_rdtsc_sites,sizeof(u3_rdtsc_sites)/sizeof(u3_rdtsc_sites[0])},
        {u2_rdtsc_sites,sizeof(u2_rdtsc_sites)/sizeof(u2_rdtsc_sites[0])},
        {u2_us_rdtsc_sites,sizeof(u2_us_rdtsc_sites)/sizeof(u2_us_rdtsc_sites[0])},
        {u3_us_rdtsc_sites,sizeof(u3_us_rdtsc_sites)/sizeof(u3_us_rdtsc_sites[0])},
    };
    for (size_t l=0;l<sizeof(lists)/sizeof(lists[0]) && !rdtsc_sites;++l) {
        size_t i=0;
        while (i<lists[l].count) {
            const uint32_t at=lists[l].sites[i];
            if ((int64_t)at==paced_clock_site) { ++i; continue; } /* the frame clock: the frame start's TSC */
            if (at+2>image_size || image[at]!=0x0f || image[at+1]!=0x31) break;
            ++i;
        }
        if (i==lists[l].count) { rdtsc_sites=lists[l].sites; rdtsc_count=lists[l].count; }
    }
    if (!rdtsc_sites) {
        printf("Time scale: this game's rdtsc sites are not known, its own TSC reads stay unscaled\n");
        return;
    }
    for (size_t i=0;i<rdtsc_count;++i)
        if ((int64_t)rdtsc_sites[i]!=paced_clock_site) image[rdtsc_sites[i]+1]=0x0b; /* 0f 31 rdtsc -> 0f 0b ud2 */
    rdtsc_patched=1;
    printf("Time scale: %zu rdtsc instructions in the game scaled\n",rdtsc_count);
}
static int is_patched_rdtsc(uintptr_t rip) {
    if (!rdtsc_patched || !image || rip<(uintptr_t)image) return 0;
    const uint64_t off=rip-(uintptr_t)image;
    size_t lo=0, hi=rdtsc_count;
    while (lo<hi) {
        size_t mid=(lo+hi)/2;
        if (rdtsc_sites[mid]<off) lo=mid+1; else hi=mid;
    }
    return lo<rdtsc_count && rdtsc_sites[lo]==off;
}

static int64_t find_masked(const char *hex, uint64_t size);
/* The game's frame start, for the low latency mode (NVIDIA Reflex / AMD Anti-Lag 2, BB_LOW_LATENCY; vk_low_latency.h).
 * Each game's main loop is `do { Frame(); ++g_frameState.m_frameCount; scePthreadYield(); } while (!quit)`, the only
 * write of m_frameCount in the program; KickJob asserts it steps by 1 per frame, and the games pass it as the flip
 * argument. At the entry of the loop's frame function (called directly in U2/U3 1.02, run as the job the loop waits
 * for in 1.00 and U1 1.02) m_frameCount is the number of the frame that starts: the low latency mode sleeps there
 * and marks the frame's start with that number, and its submit and present by their flip argument, the same number. */
/* The same number names the frame in the crash, device-lost, hitch, stall and frame stats lines (bbgpu_game_frame_text):
 * found always (one search at boot, nothing per frame); the frame start is hooked only when something runs there. */
extern const volatile uint64_t *runtime_game_frame_count; /* runtime_ultrawide.c: g_frameState.m_frameCount */
extern const volatile uint64_t *runtime_draw_frame_number; /* runtime_ultrawide.c: KickJob's lastFrameNumber */
/* The games' frame clock (U1, U2, U3, 1.00 and 1.02): the frame function reads the TSC once per frame, after it waited
 * for the frame's render job (find_frame_clock; U1 1.02 0x9d419), and the next frame's clock update steps the world
 * by the difference to the last read (U1: step = min(1 / minimum frame rate, dt * time scale)). The render
 * job's end moves with the GPU: the guest's submits wait for the GPU inside it (gnmdriver WaitGpuIdle), by a
 * different amount every frame when the GPU is the limit. The frames are shown at the pace of their starts (the low
 * latency sleep or the frame rate cap at the frame start), so the world stepped by the job's end times while the
 * frames were shown evenly: U1 at 4K, 130-144 FPS, present intervals sd 0.5 ms, world steps sd 1.9 ms, 26% of the
 * steps more than 2 ms off their frame's present interval (the U1 4K judder; 1.7% with a 120 cap the GPU keeps). That read now gives the TSC of the
 * frame's own start, taken right after the frame start's sleep: the steps are the frames' start intervals (the
 * same total time, each start counted once), the game's own scaling and step cap unchanged. BB_PACED_CLOCK=0: the
 * game's own read. */
static volatile uint64_t *paced_clock;   /* near the image (rip-relative load at the read): the last frame start */
static uint64_t paced_clock_frame=UINT64_MAX;
static uint64_t paced_clock_last;        /* the last value written there (0: none yet) */
static int frame_start_sleeps;           /* the low latency mode or the cap at the frame start */
static int game_frame_hooked;            /* game_frame_start runs at every frame start */
/* BB_FRAME_CLOCK_LOG=<file> (diagnosis): per frame start, after the sleep: the game's frame number, the TSC and the
 * game's last frame time read ([now]: the previous frame's read, so its steps are the differences), and the host ms
 * (CLOCK_MONOTONIC, PresentMon's QPC clock); with BB_LATENCY_FRAMES joined by the frame number (its id - 1). */
static FILE *frame_clock_log;
static const volatile uint64_t *frame_clock_now;
static uint64_t frame_clock_logged=UINT64_MAX;
/* The game's last frame time read (find_frame_clock's [now]: the next frame steps the world by the difference to it).
 * A pause (runtime_freeze_reason: the port's menu, the background, the preparation's hold) stops the game's clocks
 * but not the TSC it reads itself (runtime_kernel.c), so the first frame after it stepped the world by the whole
 * pause (up to the game's step cap): that time is added to the last read here, before the frame's own read, so the
 * step is the frame's own. Paced (the read takes the frame start's stamp): the pauses between the last two frame
 * starts; the game's own read: the pauses since that read (one that came between this frame's start and its read is
 * in that frame's step already). */
static volatile uint64_t *frame_time_last;
static uint64_t frame_pause_frame=UINT64_MAX, frame_pause_start_tsc;
uint64_t runtime_tsc_paused_between(uint64_t from, uint64_t to); /* runtime_kernel.c */
static void __attribute__((ms_abi)) game_frame_start(uint64_t rdi, uint64_t rsi, uint64_t base, uint64_t r14) {
    (void)rdi; (void)rsi; (void)base; (void)r14;
    runtime_scenesize_frame();
    const uint64_t frame=*runtime_game_frame_count;
    /* the cheats asked for in the in-game menu are taken over here, between two frames (runtime_cheats.c) */
    runtime_cheats_frame();
    if (frame_start_sleeps) {
        const volatile uint64_t *kicked=runtime_draw_frame_number;
        bbgpu_game_frame_start(frame, kicked ? *kicked : UINT64_MAX);
    }
    if (frame_time_last && frame!=frame_pause_frame) {
        frame_pause_frame=frame;
        const uint64_t now=__rdtsc(), last_start=frame_pause_start_tsc;
        frame_pause_start_tsc=now;
        /* (the game's own read is the scaled TSC under BB_TIME_SCALE: its pauses are not told apart there) */
        const uint64_t from=paced_clock ? last_start : rdtsc_patched ? 0 : *frame_time_last;
        uint64_t paused=from ? runtime_tsc_paused_between(from,now) : 0;
        if (paused) {
            if (rdtsc_patched) paused=(uint64_t)((double)paused*runtime_time_scale_now());
            *frame_time_last+=paused;
            printf("Frame clock: %.1f ms the game stood still left out of frame %llu's step\n",
                   (double)paused*1e3/(double)runtime_tsc_frequency(),(unsigned long long)frame);
            fflush(stdout);
        }
    }
    /* the frame function is also entered again within a frame (it is in a table of named functions): one stamp */
    if (paced_clock && frame!=paced_clock_frame) {
        paced_clock_frame=frame;
        /* the time scale's TSC when the game's own reads are scaled (patch_rdtsc), as theirs; plus the time to the
         * frame's present target (even presents, vk_low_latency.cpp): the world steps are then the intervals
         * between the presents' targets, the intervals the frames are shown at */
        int64_t lead=frame_start_sleeps ? bbgpu_present_lead_ns() : 0;
        if (lead<-50000000 || lead>100000000) lead=0;
        double ticks=(double)lead*(double)runtime_tsc_frequency()/1e9;
        double min_ticks=1e-4*(double)runtime_tsc_frequency(); /* 0.1 ms */
        if (rdtsc_patched) { const double scale=runtime_time_scale_now(); ticks*=scale; min_ticks*=scale; }
        uint64_t value=(rdtsc_patched ? runtime_guest_tsc() : __rdtsc())+(uint64_t)(int64_t)ticks;
        /* never back: the game's step is an unsigned difference (a step back wraps to a huge one); the lead is
         * kept continuous (vk_low_latency.cpp UnpacedClock, PacedClock), this only guards its edges */
        if (paced_clock_last && (int64_t)(value-(paced_clock_last+(uint64_t)min_ticks))<0)
            value=paced_clock_last+(uint64_t)min_ticks;
        paced_clock_last=value;
        *paced_clock=value;
    }
    if (frame_clock_log && frame!=frame_clock_logged) {
        frame_clock_logged=frame;
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts);
        fprintf(frame_clock_log,"%llu %llu %llu %.3f\n",(unsigned long long)frame,(unsigned long long)__rdtsc(),
                (unsigned long long)*frame_clock_now,(double)ts.tv_sec*1000.0+ts.tv_nsec/1e6);
        if (!(frame&63)) fflush(frame_clock_log);
    }
}
/* find_masked within [from, to): the offset, -1 (none) or -2 (not unique). */
static int64_t find_masked_in(const char *hex, uint64_t from, uint64_t to) {
    unsigned char bytes[64], mask[64];
    int n=0;
    for (const char *p=hex; *p && n<64;) {
        if (*p==' ') { ++p; continue; }
        if (p[0]=='?') { bytes[n]=0; mask[n++]=0; p+=2; continue; }
        unsigned v; sscanf(p,"%2x",&v); bytes[n]=(unsigned char)v; mask[n++]=1; p+=2;
    }
    int64_t found=-1;
    for (uint64_t i=from; i+n<=to; ++i) {
        int k=0;
        while (k<n && (!mask[k] || image[i+k]==bytes[k])) ++k;
        if (k<n) continue;
        if (found>=0) return -2;
        found=(int64_t)i;
    }
    return found;
}
/* The frame clock read inside the frame function at `frame` (the rdtsc's offset), or -1. Two forms, each unique in
 * the frame function's first 0x1000 bytes, after the render job's wait:
 *   U1 1.00 + 1.02, U2 1.00, U3 1.00: lea rsi,[now]; mov rax,[rsi]; lea rdi,[last]; mov [rdi],rax; rdtsc;
 *     mov rcx,rdx; shl rcx,32; or rcx,rax; mov [rsi],rcx; sub rcx,[rdi] (U1 1.02 +0xe55, 1.00 +0xd9f; U2 1.00 +0x485,
 *     U3 1.00 +0x521)
 *   U2 1.02, U3 1.02: mov rsi,[now]; mov [last],rsi; rdtsc; mov rcx,rdx; shl rcx,32; or rcx,rax; mov [now],rcx;
 *     sub rcx,rsi (U2 +0xbb2, U3 +0xaf9), both [now] the same variable
 * After it rax and rdx are set again before any use (mov rax,rcx / xor edx,edx; div). */
static int64_t find_frame_clock(int64_t frame, uint64_t image_size, int64_t *now) {
    if (frame<0 || (uint64_t)frame+0x1000+64>image_size) return -1;
    const uint64_t from=(uint64_t)frame, to=(uint64_t)frame+0x1000;
    int64_t at=find_masked_in("488d35???????? 488b06 488d3d???????? 488907 0f31 4889d1 48c1e120 4809c1 48890e 482b0f",from,to);
    int32_t r1, r2;
    if (at>=0) { memcpy(&r1,image+at+3,4); *now=at+7+r1; return at+20; }
    if (at==-2) return -1;
    at=find_masked_in("488b35???????? 488935???????? 0f31 4889d1 48c1e120 4809c1 48890d???????? 4829f1",from,to);
    if (at<0) return -1;
    memcpy(&r1,image+at+3,4); memcpy(&r2,image+at+29,4);
    if (at+7+r1!=at+33+r2) return -1; /* the value read before is the one written after */
    *now=at+7+r1;
    return at+14;
}
static void install_game_frame_start(uint64_t image_size) {
    const char *env=getenv("BB_LOW_LATENCY");
    const char *pace=getenv("BB_LATENCY_PACING");
    /* the frame start is hooked for the low latency mode and for the frame rate cap at the frame start
     * (vk_low_latency.cpp Pace; on unless BB_LATENCY_PACING=0) */
    const int low_latency=(env && env[0] && env[0]!='0') || !(pace && pace[0]=='0');
    /* U1 1.00 + 1.02, U2 1.00, U3 1.00: lea r14, [frame]; lea rbx; lea r12, [g_frameState]; nop; the job call
     * (rdi = r14, esi 0, edx 5, r8d 0, rcx = r9 = rbx); inc qword [r12 + d8]; call yield; cmp byte [r15], 0 */
    int64_t frame=-1, count=-1;
    const int64_t a=find_masked("4c8d35???????? 488d1d???????? 4c8d25???????? 0f1f00 31f6 ba05000000 4531c0 4c89f7 "
                                "4889d9 4989d9 e8???????? 49ff4424?? e8???????? 41803f00",image_size);
    /* U2 1.02, U3 1.02: lea rbx, [g_frameState]; nop; xor edi, edi; call frame; inc qword [rbx + d8]; call yield;
     * cmp byte [r14], 0; je loop */
    const int64_t b=a<0 ? find_masked("488d1d???????? 0f1f440000 31ff e8???????? 48ff43?? e8???????? 41803e00 74ea",image_size) : -1;
    int32_t rel;
    if (a>=0) {
        memcpy(&rel,image+a+3,4); frame=a+7+rel;
        memcpy(&rel,image+a+17,4); count=a+21+rel+image[a+52];
    } else if (b>=0) {
        memcpy(&rel,image+b+3,4); count=b+7+rel+image[b+22];
        memcpy(&rel,image+b+15,4); frame=b+19+rel;
    }
    /* push rbp; mov rbp, rsp; push r15 (moved into the thunk) */
    static const unsigned char entry[]={0x55,0x48,0x89,0xe5,0x41,0x57};
    if (count<0 || (uint64_t)count+8>image_size) {
        printf("Game frame: the game's frame number was not found (%s); reports carry no frame number\n",
               a==-2 || b==-2 ? "main loop not unique" : "no main loop");
        if (low_latency) {
            printf("Low latency: the game's frame start was not found\n");
            bbgpu_game_frame_source(0);
        }
        return;
    }
    runtime_game_frame_count=(const volatile uint64_t *)(image+count);
    printf("Game frame: the game's frame number at %#" PRIx64 " (main loop at %#" PRIx64 "): named in the frame stats, "
           "hitch, stall, fault and device-lost lines\n",(uint64_t)count,(uint64_t)(a>=0 ? a : b));
    /* The frame clock follows the frame starts whenever something sleeps there: the frame rate cap at the frame
     * start (on by default) or the low latency mode's sleep (Reflex, Anti-Lag 2). With neither, the game keeps its
     * own read (nothing then holds a frame's start apart from its previous frame's end). */
    int64_t now=-1;
    const int64_t found=find_frame_clock(frame,image_size,&now);
    const char *paced_env=getenv("BB_PACED_CLOCK"), *log_env=getenv("BB_FRAME_CLOCK_LOG");
    /* BB_LOW_LATENCY=m: markers only, no sleep */
    const int sleeps=(env && (env[0]=='1' || env[0]=='2')) || !(pace && pace[0]=='0');
    const int64_t clock=!sleeps || (paced_env && paced_env[0]=='0') ? -1 : found;
    if (found>=0 && now>=0 && (uint64_t)now+8<=image_size && log_env && *log_env) {
        frame_clock_log=fopen(log_env,"w");
        frame_clock_now=(const volatile uint64_t *)(image+now);
    }
    /* (also for the pauses' step alone: game_frame_start) */
    const int pause_step=found>=0 && now>=0 && (uint64_t)now+8<=image_size;
    if (!low_latency && clock<0 && !frame_clock_log && !pause_step && !runtime_cheats_want_frame()) return;
    frame_start_sleeps=low_latency;
    if (frame<0 || (uint64_t)frame+16>image_size || memcmp(image+frame,entry,sizeof(entry))) {
        printf("Low latency: the game's frame start was not found (unexpected frame function)\n");
        if (low_latency) bbgpu_game_frame_source(0);
        return;
    }
    /* the clock's variable before the hook: the hook stamps it from its first call */
    unsigned char *variable=clock>=0 ? near_image_memory(64) : NULL;
    if (variable) {
        paced_clock=(volatile uint64_t *)variable;
        *paced_clock=__rdtsc(); /* the first frame start overwrites it before the read runs */
        paced_clock_last=0;
    }
    if (!callback_thunk(image+frame,sizeof(entry),(const void *)game_frame_start)) {
        paced_clock=NULL;
        if (low_latency) bbgpu_game_frame_source(0);
        return;
    }
    game_frame_hooked=1;
    if (pause_step) frame_time_last=(volatile uint64_t *)(image+now);
    if (low_latency) {
        printf("Low latency: the game's frame start at %#" PRIx64 " (main loop at %#" PRIx64 ", frame number at %#" PRIx64 ")\n",
               (uint64_t)frame,(uint64_t)(a>=0 ? a : b),(uint64_t)count);
        bbgpu_game_frame_source(1);
    }
    if (variable && image[clock]==0x0f && image[clock+1]==0x31) {
        /* rdtsc; mov rcx,rdx; shl rcx,32; or rcx,rax (12 bytes, the TSC in rcx; rax and rdx are set again before
         * their next use) -> mov rcx,[rip+rel32] (the frame start's TSC); nop5 */
        unsigned char *p=image+clock;
        const int32_t rel=(int32_t)((int64_t)(uintptr_t)variable-(int64_t)(uintptr_t)(p+7));
        static const unsigned char load[]={0x48,0x8b,0x0d}, nop5[]={0x0f,0x1f,0x44,0x00,0x00};
        memcpy(p,load,3); memcpy(p+3,&rel,4); memcpy(p+7,nop5,5);
        paced_clock_site=clock;
        printf("Frame clock: the game's frame time read at %#" PRIx64 " takes the frame start's TSC (after the frame "
               "start's sleep), so the world steps follow the frame starts (BB_PACED_CLOCK=0: the game's own read)\n",
               (uint64_t)clock);
    } else if (clock>=0) {
        paced_clock=NULL;
        printf("Frame clock: %s, the game's own frame time read kept\n",variable ? "unexpected bytes at the read" : "no memory near the image");
    }
}
/* One reading of the start variables for every part of the start (here and gpu/shim/bbport_start.cpp, as
 * bbport_benchmark.cpp reads BB_BENCHMARK): a variable asks for its start when it is set, not empty and not "0". */
int runtime_start_env(const char *name) {
    const char *v=getenv(name);
    return v && v[0] && strcmp(v,"0");
}
/* A start straight into play was asked for (BB_START_CHECKPOINT, BB_START_CONTINUE, BB_BENCHMARK). */
static int start_into_play(void) {
    return runtime_start_env("BB_START_CHECKPOINT") || runtime_start_env("BB_START_CONTINUE") ||
           runtime_start_env("BB_BENCHMARK");
}
/* ... at the boot (not BB_START_VIA_TITLE=1, whose start waits for the title with its level). */
static int start_at_boot(void) {
    const char *v=getenv("BB_START_VIA_TITLE");
    return start_into_play() && !(v && v[0]=='1');
}
/* Uncharted 2, a start straight into play: its title task's first update does not ask for the title level while the
 * start holds it. The title task (its manager: Enter 1.02 0x4d4a30, the menu host's entry; Update 0x4d48b0 / 1.00
 * 0x8f0e60; Exit 0x4d46b0) asks for "menu-temple" in its first update (task+0x14c clear) with no condition - U3's
 * title update skips it while a load is under way, U2's has no such test - and its Exit takes the request back when it
 * finds it. A start's Continue has to follow the task's Enter (the entry resets the menu host to its black title
 * state; runtime_start.c) and the task keeps updating through the load's fade, so the title level loaded hidden under
 * the cover for ~0.5 s (runs c2_cont, v2_100). For a start that request is held (a thunk on that call: while the hold
 * is on it returns and notes the request it skipped) until the start ends (runtime_start_release_title_level): in
 * play the skipped request stays dropped (the Exit then finds nothing to take back); when the game stays at its title
 * (a failure, the title route) the request is made then, on the game's thread, as the task's first update would have
 * made it - while that title task still lives: the same update switches the levels' title flag (levels+0x5bf9) to 1
 * for as long as the task lives (its owner), so a request is never left behind without the task whose Exit takes it
 * back. Later title tasks (back to the main menu) ask for it as always. 1.02: cmp byte [r14+0x14c], 0; jne; lea rbx,
 * [levels]; lea rsi, ["menu-temple"]; mov rdi, rbx; call; mov byte [rbp-0x21], 1; mov [rsp], r14; add rbx, 0x5bf9.
 * 1.00: the same with rbx / r14 swapped and a short jne, then lea rdi, [r14+0x5bf9]. */
typedef void (__attribute__((sysv_abi)) *LevelWant)(void *levels, const char *name);
static volatile unsigned char *u2_level_hold, *u2_level_skipped;
static unsigned char *u2_levels;
static volatile unsigned char *u2_title_flag;
static const char *u2_level_name;
static LevelWant u2_level_want;
static int u2_level_put_back;          /* the skipped request is to be made while the title task lives */
static double u2_level_put_back_until;
static double probe_now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (double)t.tv_sec+(double)t.tv_nsec*1e-9;
}
static void u2_title_level_frame(void) {
    if (!u2_level_put_back) return;
    if (!*u2_level_skipped) {
        u2_level_put_back=0;   /* (a title task asked for it itself since) */
    } else if (*u2_title_flag==1) {
        *u2_level_skipped=0;
        u2_level_put_back=0;
        u2_level_want(u2_levels,u2_level_name);
        printf("Start: Uncharted 2's title task gets its title level (%s): the request it skipped, made now\n",u2_level_name);
        fflush(stdout);
    } else if (probe_now_s()>u2_level_put_back_until) {
        u2_level_put_back=0;
        printf("Start: Uncharted 2's title task is gone: its skipped title level request is not made\n");
        fflush(stdout);
    }
}
static void patch_u2_title_level(uint64_t image_size) {
    if (!start_at_boot()) return;
    static const char p102[]="41 80 be 4c 01 00 00 00 0f 85 ?? ?? ?? ?? 48 8d 1d ?? ?? ?? ?? 48 8d 35 ?? ?? ?? ?? "
                             "48 89 df e8 ?? ?? ?? ?? c6 45 df 01 4c 89 34 24 48 81 c3 ?? ?? ?? ??";
    static const char p100[]="80 bb 4c 01 00 00 00 75 ?? 4c 8d 35 ?? ?? ?? ?? 48 8d 35 ?? ?? ?? ?? 4c 89 f7 "
                             "e8 ?? ?? ?? ?? c6 45 df 01 49 8d be ?? ?? ?? ??";
    int64_t at=find_masked(p102,image_size);
    int levels_lea=14, name_lea=21, call=31, flag_imm=47;
    if (at<0) { at=find_masked(p100,image_size); levels_lea=9; name_lea=16; call=26; flag_imm=38; }
    if (at<0) return;   /* (not Uncharted 2) */
    int32_t rel;
    memcpy(&rel,image+at+name_lea+3,4);
    const char *name=(const char *)(image+at+name_lea+7+rel);
    if (strcmp(name,"menu-temple")) {
        printf("Start: Uncharted 2's title task asks for another level (%.32s): left as it is\n",name);
        return;
    }
    memcpy(&rel,image+at+levels_lea+3,4);
    const int64_t levels_at=at+levels_lea+7+rel;
    uint32_t flag_offset;
    memcpy(&flag_offset,image+at+flag_imm,4);
    if (levels_at<0 || flag_offset>=0x10000 || (uint64_t)levels_at+flag_offset>=image_size) {
        printf("Start: Uncharted 2's title task's levels are not where expected: left as it is\n");
        return;
    }
    unsigned char *const site=image+at+call;
    memcpy(&rel,site+1,4);
    unsigned char *const target=site+5+rel;
    unsigned char *t=near_image_memory(48);
    if (!t) { printf("Start: no thunk memory: Uncharted 2's title task asks for its title level\n"); return; }
    unsigned char *const hold=t+46, *const skipped=t+47;
    size_t k=0;
    t[k++]=0x80; t[k++]=0x3d; rel=(int32_t)(hold-(t+k+5)); memcpy(t+k,&rel,4); k+=4; t[k++]=0x00;    /* cmp byte [hold], 0 */
    t[k++]=0x74; t[k++]=0x08;                                                                        /* je the request */
    t[k++]=0xc6; t[k++]=0x05; rel=(int32_t)(skipped-(t+k+5)); memcpy(t+k,&rel,4); k+=4; t[k++]=0x01; /* mov byte [skipped], 1 */
    t[k++]=0xc3;                                                                                      /* ret (held) */
    t[k++]=0xc6; t[k++]=0x05; rel=(int32_t)(skipped-(t+k+5)); memcpy(t+k,&rel,4); k+=4; t[k++]=0x00; /* mov byte [skipped], 0 */
    t[k++]=0xe9; rel=(int32_t)(target-(t+k+4)); memcpy(t+k,&rel,4); k+=4;                            /* jmp the request */
    *hold=1;
    *skipped=0;
    u2_level_hold=hold; u2_level_skipped=skipped;
    u2_levels=image+levels_at; u2_title_flag=image+levels_at+flag_offset; u2_level_name=name;
    u2_level_want=(LevelWant)(void *)target;
    rel=(int32_t)(t-(site+5));
    memcpy(site+1,&rel,4);
    printf("Start: a start straight into play: Uncharted 2's title task does not ask for its title level (menu-temple) "
           "until the start ends (its request at %#" PRIx64 ", title flag levels+%#x)\n",(uint64_t)(at+call),flag_offset);
}
/* Uncharted 3, a start straight into play: its title task's update asks for the title level (title-screen,
 * sky-desert-teaser: 1.02 0x575690, the level manager's want, every update while no load is under way, gate 0x17d5c61).
 * A Continue at the boot follows the title task's entry into the menu host (runtime_start.c: before it, that entry
 * reset the host from its load state to its title state 4 and the pause menu never opened in play, runs tr3_cont /
 * tr3_title), and the update after the entry asked for title-screen before the load set the gate (run tr4_cont). For a
 * start those two wants are held (a thunk on each call: return while the hold is on) until the start ends
 * (runtime_start_release_title_level: in play, or a failure / the title route, which want the title). 1.02: lea rsi,
 * [name]; mov rdi, r15; call; twice; 1.00: lea rsi, [name]; lea rbx, [levels]; mov rdi, rbx; call; lea rsi, [name];
 * mov rdi, rbx; call. Both names checked. */
static volatile unsigned char *title_level_hold;
/* The start ends (bbport_start.cpp, runtime_start.c; the game's thread): title 1 when the game stays at its title with
 * no load under way (a failure, the title route), 0 in play or while a load is under way. */
void runtime_start_release_title_level(int title) {
    if (title_level_hold && *title_level_hold) {
        *title_level_hold=0;
        printf("Start: Uncharted 3's title task may ask for its title level again\n");
    }
    if (u2_level_hold && *u2_level_hold) {
        *u2_level_hold=0;
        printf("Start: Uncharted 2's title task may ask for its title level again\n");
    }
    if (u2_level_skipped && *u2_level_skipped) {
        if (title) {
            u2_level_put_back=1;
            u2_level_put_back_until=probe_now_s()+2.0;
            u2_title_level_frame();
        } else {
            *u2_level_skipped=0;   /* (in play or loading: the title task's request stays dropped) */
        }
    }
    fflush(stdout);
}
/* Each frame hook on the game's thread (bbport_start.cpp): a skipped request still to be made. */
void runtime_start_title_level_frame(void) {
    if (u2_level_put_back) u2_title_level_frame();
}
static void patch_u3_title_level(uint64_t image_size) {
    if (!start_at_boot()) return;
    /* each lea rsi, [rip+x] of "title-screen", then the rest of either form (1.02: mov rdi, r15; call; lea rsi; mov rdi,
     * r15; call - 1.00: lea rbx, [levels]; mov rdi, rbx; call; lea rsi; mov rdi, rbx; call), the second name checked */
    int64_t at=-1;
    int name2=0, call1=0, call2=0;
    for (uint64_t i=0;i+40<image_size && at<0;++i) {
        if (image[i]!=0x48 || image[i+1]!=0x8d || image[i+2]!=0x35) continue;
        int32_t r;
        memcpy(&r,image+i+3,4);
        const int64_t str=(int64_t)i+7+r;
        if (str<0 || (uint64_t)str+32>image_size || memcmp(image+str,"title-screen",13)) continue;
        const unsigned char *c=image+i;
        if (c[7]==0x4c && c[8]==0x89 && c[9]==0xff && c[10]==0xe8 && c[15]==0x48 && c[16]==0x8d && c[17]==0x35 &&
            c[22]==0x4c && c[23]==0x89 && c[24]==0xff && c[25]==0xe8) { name2=15; call1=10; call2=25; }
        else if (c[7]==0x48 && c[8]==0x8d && c[9]==0x1d && c[14]==0x48 && c[15]==0x89 && c[16]==0xdf && c[17]==0xe8 &&
                 c[22]==0x48 && c[23]==0x8d && c[24]==0x35 && c[29]==0x48 && c[30]==0x89 && c[31]==0xdf && c[32]==0xe8) {
            name2=22; call1=17; call2=32;
        } else continue;
        memcpy(&r,c+name2+3,4);
        const int64_t str2=(int64_t)i+name2+7+r;
        if (str2>=0 && (uint64_t)str2+32<image_size && !memcmp(image+str2,"sky-desert-teaser",18)) at=(int64_t)i;
    }
    if (at<0) return;   /* (not Uncharted 3) */
    int32_t rel;
    unsigned char *const s1=image+at+call1, *const s2=image+at+call2;
    memcpy(&rel,s1+1,4);
    unsigned char *const target=s1+5+rel;
    memcpy(&rel,s2+1,4);
    if (s2+5+rel!=target) { printf("Start: Uncharted 3's title level wants call two functions: left as they are\n"); return; }
    unsigned char *t=near_image_memory(32);
    if (!t) { printf("Start: no thunk memory: Uncharted 3's title task asks for its title level\n"); return; }
    unsigned char *const flag=t+31;
    size_t k=0;
    t[k++]=0x80; t[k++]=0x3d; rel=(int32_t)(flag-(t+k+5)); memcpy(t+k,&rel,4); k+=4; t[k++]=0x00; /* cmp byte [flag], 0 */
    t[k++]=0x74; t[k++]=0x01;                                                                      /* je the want */
    t[k++]=0xc3;                                                                                    /* ret (held) */
    t[k++]=0xe9; rel=(int32_t)(target-(t+k+4)); memcpy(t+k,&rel,4); k+=4;                          /* jmp the want */
    *flag=1;
    title_level_hold=flag;
    rel=(int32_t)(t-(s1+5)); memcpy(s1+1,&rel,4);
    rel=(int32_t)(t-(s2+5)); memcpy(s2+1,&rel,4);
    printf("Start: a start straight into play: Uncharted 3's title task does not ask for its title level until the start "
           "ends (its wants at %#" PRIx64 ", %#" PRIx64 ")\n",(uint64_t)(at+call1),(uint64_t)(at+call2));
}
/* Uncharted 1 1.02 reads the save in play at the boot for a start (below): 1 patched; its boot route needs it
 * (runtime_start.c runtime_start_boot_ready). */
int runtime_start_u1_boot_reads;
static void patch_collection_skip(uint64_t image_size) {
    /* BB_SKIP_COLLECTION_MENU=1 (run.py: the launcher's Uncharted 1 card), and always for a start straight into play:
     * the collection's menu wants a button, and the start holds the controls until play begins. */
    const char *skip=getenv("BB_SKIP_COLLECTION_MENU");
    const int asked=skip && skip[0]=='1';
    if (!asked && !start_into_play()) return;
    /* The menu callback, found by its code (the same in 1.00 and 1.02): push rbp; mov rbp, rsp; lea rax, [cfg];
     * cmp byte [rax + 0x39c0], 0; je; mov rax, [rdi]; pop rbp; jmp [rax + 0x90] (no boot loader: Complete);
     * call (the menu host); mov rdi, rax; pop rbp; jmp (the collection's front end). */
    static const char decide[]="55 48 89 e5 48 8d 05 ?? ?? ?? ?? 80 b8 c0 39 00 00 00 74 0a 48 8b 07 5d ff a0 90 00 00 00 "
                               "e8 ?? ?? ?? ?? 48 89 c7 5d e9 ?? ?? ?? ??";
    const int64_t at=find_masked(decide,image_size);
    if (at<0) {
        if (asked) printf("Collection menu: not found, the menu stays\n");   /* (else a start of U2 or U3) */
        return;
    }
    unsigned char *t=near_image_memory(64);
    if (!t) { printf("Collection menu: no thunk memory, the menu stays\n"); return; }
    unsigned char *const f=image+at, *flag=t+63;
    int32_t cfg_rel;
    memcpy(&cfg_rel,f+7,4);
    unsigned char *const cfg=f+11+cfg_rel;
    size_t k=0;
    int32_t rel;
#define THUNK_REL(target) (rel=(int32_t)((int64_t)(uintptr_t)(target)-(int64_t)(uintptr_t)(t+k+4)), memcpy(t+k,&rel,4), k+=4)
    t[k++]=0x55; t[k++]=0x48; t[k++]=0x89; t[k++]=0xe5;                                            /* push rbp; mov rbp, rsp */
    t[k++]=0x80; t[k++]=0x3d; rel=(int32_t)(flag-(t+k+5)); memcpy(t+k,&rel,4); k+=4; t[k++]=0x00; /* cmp byte [flag], 0 */
    t[k++]=0x74; const size_t je=k++;                                                               /* je the callback */
    t[k++]=0xc6; t[k++]=0x05; rel=(int32_t)(flag-(t+k+5)); memcpy(t+k,&rel,4); k+=4; t[k++]=0x00; /* mov byte [flag], 0 */
    t[k++]=0xe9; THUNK_REL(f+20);                       /* jmp the no-boot-loader branch: mov rax, [rdi]; pop rbp; ... */
    t[je]=(unsigned char)(k-(je+1));
    t[k++]=0x48; t[k++]=0x8d; t[k++]=0x05; THUNK_REL(cfg);                                         /* lea rax, [cfg] */
    t[k++]=0xe9; THUNK_REL(f+11);                                                                  /* jmp the cmp */
#undef THUNK_REL
    *flag=1;
    /* The callback's first 11 bytes (push rbp; mov rbp, rsp; lea rax, [cfg]): jmp the thunk; nop6 */
    static const unsigned char nop6[]={0x66,0x0f,0x1f,0x44,0x00,0x00};
    f[0]=0xe9; rel=(int32_t)((int64_t)(uintptr_t)t-(int64_t)(uintptr_t)(f+5)); memcpy(f+1,&rel,4);
    memcpy(f+5,nop6,sizeof(nop6));
    printf("Collection menu: skipped once at %#" PRIx64 ": the boot-loader task completes, U1's main menu task "
           "follows (its front end and music)\n",(uint64_t)at);
    /* A start straight into play (BB_START_CHECKPOINT, BB_START_CONTINUE, BB_BENCHMARK): the save manager's first
     * update reads the profile and the latest save at the boot, as Uncharted 1 1.00 does. Its first update requests the
     * collection's save (load, data id 0xb) and, unless the game is in the collection, the profile (0x5c1790: load,
     * id 10, SAVEDATA01P) and the latest save (load, id 0xe, slot 3: the save in play). 1.00 tests the command line's
     * "showbootloader" (cfg+0x4814, not set: the reads come at the boot, run v100_u1); 1.02 tests cfg+0x39c0, which
     * u1data's gameconfig.txt "showbootloader" clears (its parser at 1.02 0x5cf263), so U1's front end requests them
     * at its entry (0x14bc51), with its music: the Continue waited for that save, and 534_NatesTheme opened under the
     * cover (runs u1c, mu1_cont). For a start the 1.02 test is 1.00's: cmp byte [cfg+0x4814], 0; jne. Nothing else
     * changes (cfg+0x39c0 stays as the game set it: the collection's menus, the deferred requests 0x5bfa32). */
    if (start_into_play()) {
        /* SetRequest(mgr, 2, 0xb, 4, 5, -1); lea rax, [cfg]; cmp byte [rax+0x39c0], 0; je +0x28; mov rdi, rbx;
         * call (the profile load); mov esi, 2; mov edx, 0xe (1.02 0x5bf4d3; 1.00 has cmp [rax+0x4814]; jne) */
        static const char first[]="be 02 00 00 00 ba 0b 00 00 00 b9 04 00 00 00 41 b8 05 00 00 00 41 b9 ff ff ff ff "
                                  "48 89 df e8 ?? ?? ?? ?? 48 8d 05 ?? ?? ?? ?? 80 b8 c0 39 00 00 00 74 28 48 89 df "
                                  "e8 ?? ?? ?? ?? be 02 00 00 00 ba 0e 00 00 00";
        const int64_t c=find_masked(first,image_size);
        int32_t lea_rel=0;
        if (c>=0) memcpy(&lea_rel,image+c+38,4);
        if (c>=0 && image+c+42+lea_rel==cfg) {
            static const unsigned char test100[]={0x80,0xb8,0x14,0x48,0x00,0x00,0x00,0x75};
            memcpy(image+c+42,test100,sizeof(test100));
            runtime_start_u1_boot_reads=1;
            printf("Collection menu: a start straight into play: the save manager reads the profile and the save in "
                   "play at the boot, as in 1.00 (its test at %#" PRIx64 ")\n",(uint64_t)(c+42));
        } else if (c>=0) {
            printf("Collection menu: the save manager's first update reads another flag: its reads stay as they are\n");
        }
    }
}
/* The movie manager's Start (all six executables: one class; its fields at +0x2256c state, +0x22570 request
 * pending): Start(manager, name, flags, volume) at vtable +0x10 only stores the request, the movie thread opens
 * the stream and decodes the first picture some frames later. Each call goes through movie_start_called first:
 * the ultrawide switch (vk_rasterizer.cpp TakeSceneFrame) takes it as the movie about to start. Found by
 * IsPlaying's code (vtable +0x38, unique in each executable), its one vtable slot and Start's prologue (push
 * rbp; mov rbp,rsp; push r15: the 6 bytes moved).
 * Fast boot (BB_SKIP_INTRO=1): the three games boot through a task list whose movie task (TaskManagerPlayMovie)
 * asks for shareddata/movies/ps4/sce-ndi-logos (the Sony, Naughty Dog and Bluepoint logos) and moves on when
 * IsPlaying is false. For that name Start answers 1 at once without the request: the task finds nothing playing on
 * its next update and ends the normal way (as at the movie's end), the boot goes on to the title, which waits for its
 * own loads as before; no movie file, decoder or logo music (the movie player starts it with the movie). Without
 * the hook (code not found): the stand-in movie of runtime_file.c. */
volatile int runtime_movie_starts;
volatile int runtime_logo_skipped; /* the logo movie was not asked for: vk_presenter.cpp shows black until the title */
/* The logo skip: BB_SKIP_INTRO=1 (the launcher's skip_intro), and always for a start straight into play (a Continue,
 * a checkpoint, the benchmark: user 2026-11-27; a normal start keeps the setting). */
static int skip_intro_on(void) {
    static int on=-1;
    if (on<0) { const char *e=getenv("BB_SKIP_INTRO"); on=(e && e[0]=='1') || start_into_play(); }
    return on;
}
int runtime_skip_intro(void) { return skip_intro_on(); }   /* runtime_file.c */
static int __attribute__((ms_abi)) movie_start_called(const char *name, void *manager) {
    (void)manager;
    if (skip_intro_on() && name && !strcmp(name,"sce-ndi-logos")) {
        printf("Intro: logo movie not asked for (BB_SKIP_INTRO): the boot goes on to the title\n");
        __atomic_store_n(&runtime_logo_skipped,1,__ATOMIC_RELEASE);
        return 1;
    }
    __atomic_add_fetch(&runtime_movie_starts,1,__ATOMIC_RELEASE);
    printf("Movie: Start(%.64s)\n",name ? name : "?");
    return 0; /* nonzero: not asked for (Start answers 1 at once) */
}
static void patch_movie_start(uint64_t image_size) {
    /* IsPlaying: mov al,1; cmp dword [rdi+0x2256c],0; jne; cmp byte [rdi+0x22570],0; setne al; ret */
    const int64_t playing=find_masked("b0 01 83 bf 6c 25 02 00 00 75 ?? 80 bf 70 25 02 00 00 0f 95 c0 c3",image_size);
    uint64_t start=0;
    int slots=0;
    if (playing>=0) {
        const uint64_t want=(uint64_t)(uintptr_t)image+(uint64_t)playing;
        for (uint64_t a=0x28;a+8<=image_size;a+=8) {
            uint64_t v;
            memcpy(&v,image+a,8);
            if (v!=want) continue;
            uint64_t s;
            memcpy(&s,image+a-0x28,8);
            ++slots;
            start=s-(uint64_t)(uintptr_t)image;
        }
    }
    static const unsigned char prologue[]={0x55,0x48,0x89,0xe5,0x41,0x57};
    if (playing<0 || slots!=1 || start>=image_size || memcmp(image+start,prologue,sizeof(prologue))) {
        printf("Movie: the movie manager's Start not found (%lld, %d slots): the ultrawide switch waits for the "
               "first movie picture; BB_SKIP_INTRO plays the stand-in logo movie\n",(long long)playing,slots);
        return;
    }
    unsigned char *t=near_image_memory(160);
    if (!t) { printf("Movie: no thunk memory for the Start hook\n"); return; }
    /* The guest's arguments (rdi rsi rdx rcx r8 r9, xmm0 xmm1) kept around a Microsoft x64 call of
       movie_start_called(name, manager); nonzero: return 1 (asked for) without the original. */
    static const unsigned char head[]={
        0x55,0x48,0x89,0xe5,                                           /* push rbp; mov rbp,rsp */
        0x57,0x56,0x52,0x51,0x41,0x50,0x41,0x51,                       /* push rdi rsi rdx rcx r8 r9 */
        0x48,0x83,0xec,0x40,                                           /* sub rsp,64 */
        0xf3,0x0f,0x7f,0x45,0xc0,                                      /* movdqu [rbp-64],xmm0 */
        0xf3,0x0f,0x7f,0x4d,0xb0,                                      /* movdqu [rbp-80],xmm1 */
        0x48,0x83,0xe4,0xf0,0x48,0x83,0xec,0x20,                       /* and rsp,-16; sub rsp,32 */
        0x48,0x89,0xf1,0x48,0x89,0xfa,                                 /* mov rcx,rsi; mov rdx,rdi */
        0x48,0xb8,0,0,0,0,0,0,0,0,                                     /* movabs rax, movie_start_called (at 42) */
        0xff,0xd0,                                                     /* call rax */
        0xf3,0x0f,0x6f,0x45,0xc0,                                      /* movdqu xmm0,[rbp-64] */
        0xf3,0x0f,0x6f,0x4d,0xb0,                                      /* movdqu xmm1,[rbp-80] */
        0x48,0x8d,0x65,0xd0,                                           /* lea rsp,[rbp-48] */
        0x41,0x59,0x41,0x58,0x59,0x5a,0x5e,0x5f,0x5d,                  /* pop r9 r8 rcx rdx rsi rdi rbp */
        0x85,0xc0,                                                     /* test eax,eax */
        0x75,0x00,                                                     /* jnz skip (rel at 78) */
    };
    _Static_assert(sizeof(head)==79,"movie Start thunk layout");
    size_t k=sizeof(head);
    memcpy(t,head,k);
    const uintptr_t note=(uintptr_t)movie_start_called;
    memcpy(t+42,&note,8);
    memcpy(t+k,image+start,sizeof(prologue)); k+=sizeof(prologue);   /* Start as it is */
    int32_t rel=(int32_t)((int64_t)(uintptr_t)(image+start+sizeof(prologue))-(int64_t)(uintptr_t)(t+k+5));
    t[k++]=0xe9; memcpy(t+k,&rel,4); k+=4;
    t[78]=(unsigned char)(k-79);
    static const unsigned char skip[]={0xb8,0x01,0x00,0x00,0x00,0xc3}; /* mov eax,1; ret */
    memcpy(t+k,skip,sizeof(skip)); k+=sizeof(skip);
    rel=(int32_t)((int64_t)(uintptr_t)t-(int64_t)(uintptr_t)(image+start+5));
    image[start]=0xe9; memcpy(image+start+1,&rel,4); image[start+5]=0x90;
    printf("Movie: the movie manager's Start at %#" PRIx64 " hooked (%s)\n",start,
           runtime_ultrawide_fill ? (skip_intro_on() ? "the ultrawide switch, the logo skip" : "the ultrawide switch")
                                  : "the logo skip");
}
/* Every chapter in Chapter Select and Brutal from the start (BB_UNLOCK_CHAPTERS=1, all three
 * games). From BilalReloaded's Uncharted port (tools/probe_uncharted.py UNLOCK_PATCHES,
 * GPL-2.0-or-later, made for CUSA02344 1.02); the EU release keeps the same code with other field
 * offsets and two copies of it. The games keep Bluepoint's tweak flags "Crushing", "Brutal" and
 * "Chapter Select" unlocked by default as three bytes; a constructor clears them (mov byte
 * [rbx+F],1 / [rbx+F+1],0 / [rbx+F+2],0) and the tweak table read fills Crushing and Chapter
 * Select (U2/U3: setne from [rax] and [rax+4]; U1: bytes [rax] and [rax+1]). Chapter Select is
 * now set where the table is read, Brutal where it is cleared. Saves are not touched. */
static int patch_unlock_one(int64_t at, unsigned field) {
    /* Brutal: mov byte [rbx+field-1], 0 just after mov byte [rbx+field-2], 1 before the read. */
    for (int64_t b=at-0x100; b<at; ++b) {
        if (b<0 || image[b]!=0xc6 || image[b+1]!=0x83) continue;
        uint32_t f0, f1;
        memcpy(&f0,image+b+2,4); memcpy(&f1,image+b+9,4);
        if (f0==field-2 && image[b+6]==1 && image[b+7]==0xc6 && image[b+8]==0x83 && f1==field-1 && image[b+13]==0) {
            image[b+13]=1;
            return 1;
        }
    }
    return 0;
}
/* Uncharted 1 (EU and US 1.02): the rigid-body integrator holds still any body slower than "Sticky Speed
 * (nothing-moves speed)" or "Sticky Omega (nothing-rotates omega)", both 0.1 (EU 0x988674 / 0x988670, the game's own
 * names). A body at rest gains g*dt per step: 0.16 m/s at 60 FPS gets it moving, 0.07 m/s at 144 FPS does not, so
 * above 60 FPS bodies that should tip or drop off a ledge stay put and fall asleep (jet ski river barrels hanging in
 * mid-air). The world step (EU 0x235350, dt in xmm0) scales both thresholds by min(1, 60*dt), so every step behaves
 * as at 60 FPS. BB_U1_STICKY=0 keeps the game's values.
 * The same step also scales "Max Stop Frames" (10) and "Max Crawl Frames" (30): a body that stays that slow for that many
 * steps comes to rest (step counters at body+0x136 / +0x138), 0.17 s / 0.5 s at 60 FPS but 0.07 s / 0.21 s at 144, so
 * objects and ragdolls settled early. They become N / min(1, 60*dt) steps, the same time at any rate. BB_U1_SETTLE=0:
 * the game's counts. */
static float *u1_sticky_omega, *u1_sticky_speed, u1_sticky_omega0, u1_sticky_speed0;
static uint32_t *u1_settle_stop, *u1_settle_crawl, u1_settle_stop0, u1_settle_crawl0;
/* "Artificial Damping V" / "W" (0.9998) multiply the velocities every step: 0.9998^(60*dt) per step is the 60 FPS loss
 * per second at any rate. BB_U1_DAMPING=0: the game's factors. */
static float *u1_damp_v, *u1_damp_w, u1_damp_v0, u1_damp_w0;
static ABI void u1_sticky_step(float dt) {
    if (!(dt>0.0f)) return;
    const float scale=dt*60.0f<1.0f ? dt*60.0f : 1.0f;
    if (u1_sticky_omega) {
        *u1_sticky_omega=u1_sticky_omega0*scale;
        *u1_sticky_speed=u1_sticky_speed0*scale;
    }
    if (u1_settle_stop) {
        *u1_settle_stop=(uint32_t)((float)u1_settle_stop0/scale+0.5f);
        *u1_settle_crawl=(uint32_t)((float)u1_settle_crawl0/scale+0.5f);
    }
    if (u1_damp_w) {
        *u1_damp_v=powf(u1_damp_v0,scale);
        *u1_damp_w=powf(u1_damp_w0,scale);
    }
}
static void patch_u1_sticky(uint64_t image_size) {
    const char *env=getenv("BB_U1_STICKY"), *settle_env=getenv("BB_U1_SETTLE"), *damping_env=getenv("BB_U1_DAMPING");
    const int sticky=!(env && env[0]=='0'), settle=!(settle_env && settle_env[0]=='0'),
              damping=!(damping_env && damping_env[0]=='0');
    if (!sticky && !settle && !damping) return;
    /* push rbp; mov rbp,rsp; push r14 | push rbx; sub rsp,0x10; mov r14,rsi; vmovss [rbp-0x14],xmm0; mov rbx,rdi;
     * mov dword [rbx+0x14eb4],0 */
    const int64_t at=find_masked("554889e5 4156 53 4883ec10 4989f6 c5fa1145ec 4889fb c783b44e010000000000",image_size);
    if (at<0) return; /* not Uncharted 1 */
    /* the integrator's tests: vaddss; lea rax,[omega]; vucomiss xmm0,[rax]; jae; mov qword [r15],0 and
     * vmulss xmm3,xmm3,xmm3; vmulss xmm2,xmm2,xmm3; lea rax,[speed]; vmovss xmm3,[rax]; vmulss xmm3,xmm3,xmm3 */
    const int64_t o=find_masked("c5f258c0 488d05???????? c5f82e00 73?? 49c70700000000",image_size);
    const int64_t v=find_masked("c5e259db c5ea59d3 488d05???????? c5fa1018 c5e259db",image_size);
    /* the settle test: movzx eax,word [rcx+0x136]; lea rdx,[stop]; cmp eax,[rdx]; ja; movzx eax,word [rcx+0x138];
     * lea rcx,[crawl]; cmp eax,[rcx]; ja (EU 0x1c7b63, US 0x1c80d3) */
    const int64_t c=find_masked("0fb78136010000 488d15???????? 3b02 77?? 0fb78138010000 488d0d???????? 3b01 77",image_size);
    /* the artificial damping: vmovss xmm4,[rbp-0x2c]; lea rsi,[W]; vmulss xmm2,xmm4,[rsi] (EU 0x1c1e20, US 0x1c2390)
     * and lea rsi,[V]; vmulss xmm2,xmm4,[rsi]; vmulss xmm0,xmm0,xmm2 (EU 0x1c1e50, US 0x1c23c0) */
    const int64_t dw=find_masked("c5fa1065d4 488d35???????? c5da5916",image_size);
    const int64_t dv=find_masked("488d35???????? c5da5916 c5fa59c2",image_size);
    unsigned char *t=near_image_memory(512);
    int32_t d;
    if (damping && dw>=0 && dv>=0) {
        memcpy(&d,image+dw+8,4); u1_damp_w=(float *)(image+dw+12+d);
        memcpy(&d,image+dv+3,4); u1_damp_v=(float *)(image+dv+7+d);
        u1_damp_w0=*u1_damp_w; u1_damp_v0=*u1_damp_v;
        if (!(u1_damp_w0>0.9f && u1_damp_w0<=1.0f && u1_damp_v0>0.9f && u1_damp_v0<=1.0f)) u1_damp_w=NULL;
    }
    if (damping && !u1_damp_w) printf("U1 physics: artificial damping not found, not scaled\n");
    if (sticky && o>=0 && v>=0) {
        memcpy(&d,image+o+7,4); u1_sticky_omega=(float *)(image+o+11+d);
        memcpy(&d,image+v+11,4); u1_sticky_speed=(float *)(image+v+15+d);
        u1_sticky_omega0=*u1_sticky_omega; u1_sticky_speed0=*u1_sticky_speed;
    } else if (sticky) {
        printf("U1 physics: sticky thresholds not found, not scaled\n");
    }
    if (settle && c>=0) {
        memcpy(&d,image+c+10,4); u1_settle_stop=(uint32_t *)(image+c+14+d);
        memcpy(&d,image+c+28,4); u1_settle_crawl=(uint32_t *)(image+c+32+d);
        u1_settle_stop0=*u1_settle_stop; u1_settle_crawl0=*u1_settle_crawl;
        if (!u1_settle_stop0 || !u1_settle_crawl0 || u1_settle_stop0>1000 || u1_settle_crawl0>1000) u1_settle_stop=NULL;
    }
    if (settle && !u1_settle_stop) printf("U1 physics: settle frame counts not found, not scaled\n");
    if ((!u1_sticky_omega && !u1_settle_stop && !u1_damp_w) || !t) return;
    unsigned char *p=image+at;
    size_t k=0;
    static const unsigned char save[]={0x57,0x56,0x50,0x51,0x52,0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53}; /* push rdi rsi rax rcx rdx r8-r11 */
    memcpy(t+k,save,sizeof(save)); k+=sizeof(save);
    /* The world step's float arguments (dt in xmm0, read right after the prologue) and every other XMM register are
     * live here and caller-saved for u1_sticky_step: sub rsp,0x100; movdqu [rsp+16*n],xmmN for N = 0..15 (13 pushes
     * on the entry's rsp-8 leave rsp 16-byte aligned). */
    static const unsigned char sub_rsp[]={0x48,0x81,0xec,0x00,0x01,0x00,0x00}, add_rsp[]={0x48,0x81,0xc4,0x00,0x01,0x00,0x00};
    memcpy(t+k,sub_rsp,sizeof(sub_rsp)); k+=sizeof(sub_rsp);
    for (int n=0;n<16;++n) {
        const int32_t disp=n*16;
        t[k++]=0xf3; if (n>=8) t[k++]=0x44; t[k++]=0x0f; t[k++]=0x7f;  /* movdqu [rsp+disp32], xmmN */
        t[k++]=(unsigned char)(0x84|((n&7)<<3)); t[k++]=0x24; memcpy(t+k,&disp,4); k+=4;
    }
    const uintptr_t host=(uintptr_t)u1_sticky_step;
    t[k++]=0x48; t[k++]=0xb8; memcpy(t+k,&host,8); k+=8; /* movabs rax, u1_sticky_step */
    t[k++]=0xff; t[k++]=0xd0;                            /* call rax: u1_sticky_step(xmm0) */
    for (int n=0;n<16;++n) {
        const int32_t disp=n*16;
        t[k++]=0xf3; if (n>=8) t[k++]=0x44; t[k++]=0x0f; t[k++]=0x6f;  /* movdqu xmmN, [rsp+disp32] */
        t[k++]=(unsigned char)(0x84|((n&7)<<3)); t[k++]=0x24; memcpy(t+k,&disp,4); k+=4;
    }
    memcpy(t+k,add_rsp,sizeof(add_rsp)); k+=sizeof(add_rsp);
    static const unsigned char restore[]={0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,0x5a,0x59,0x58,0x5e,0x5f};
    memcpy(t+k,restore,sizeof(restore)); k+=sizeof(restore);
    memcpy(t+k,p,6); k+=6;                               /* push rbp; mov rbp,rsp; push r14 */
    const uint64_t back=(uint64_t)(uintptr_t)(p+6);
    t[k++]=0xff; t[k++]=0x25; memset(t+k,0,4); k+=4; memcpy(t+k,&back,8); k+=8; /* jmp [rip]: p+6 */
    const int32_t to=(int32_t)((int64_t)(uintptr_t)t-(int64_t)(uintptr_t)(p+5));
    p[0]=0xe9; memcpy(p+1,&to,4); p[5]=0x90;
    if (u1_sticky_omega)
        printf("U1 physics: sticky speed %.3f and omega %.3f scale with the step (world step %#" PRIx64 ")\n",
               u1_sticky_speed0,u1_sticky_omega0,(uint64_t)at);
    if (u1_settle_stop)
        printf("U1 physics: bodies settle after %u / %u steps at 60 FPS, the same time at any rate (counts at %#" PRIx64 ")\n",
               u1_settle_stop0,u1_settle_crawl0,(uint64_t)c);
    if (u1_damp_w)
        printf("U1 physics: artificial damping %.4f / %.4f per 60 FPS step, the same loss per second at any rate\n",
               u1_damp_v0,u1_damp_w0);
}
/* BB_U1_FRAME_STATS=1 (diagnosis): Uncharted 1's frame steps. The game times each frame with the CPU clock (rdtsc
 * between two passes of its main loop, 1.02 0x9d419) and its clock update (1.02 0xfac70, 1.00 0xfab40) takes
 * min(1 / "Minimum Framerate", dt * scale) as the frame's step: with frames that start unevenly the world moves
 * unevenly per shown frame, at an even present rate (U1 ch7 jeep judder, sleeping job workers, patch_job_sleep).
 * Every 300 frames a line with the step's mean, spread and range; BB_U1_DT_LOG=<file>: one line per frame
 * (host ms, the game's dt and step in ms). */
static int u1_dt_stats_on;
static FILE *u1_dt_log;
static struct { uint32_t frames, cut; double want, out, sq, lo, hi; } u1_dt_stats;
static ABI float u1_frame_time(float want, float cap) {
    const float out=cap<want ? cap : want;               /* vminss xmm0, xmm2, xmm0: the game's step */
    if (u1_dt_log) {
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts);
        fprintf(u1_dt_log,"%.3f %.3f %.3f\n",(double)ts.tv_sec*1000.0+ts.tv_nsec/1e6,want*1000.0,out*1000.0);
    }
    if (u1_dt_stats_on) {
        if (!u1_dt_stats.frames) { u1_dt_stats.lo=1e9; u1_dt_stats.hi=0; }
        ++u1_dt_stats.frames;
        u1_dt_stats.want+=want; u1_dt_stats.out+=out; u1_dt_stats.sq+=(double)out*out;
        if (out<u1_dt_stats.lo) u1_dt_stats.lo=out;
        if (out>u1_dt_stats.hi) u1_dt_stats.hi=out;
        if (want>cap) ++u1_dt_stats.cut;
        if (u1_dt_stats.frames>=300) {
            const double n=u1_dt_stats.frames, mean=u1_dt_stats.out/n, sd=sqrt(fmax(0.0,u1_dt_stats.sq/n-mean*mean));
            char game_frame[96];
            printf("U1 frame time: %u frames, step %.2f ms (sd %.2f, %.2f-%.2f), %u cut by the %.0f ms cap; %s\n",
                   u1_dt_stats.frames,mean*1000.0,sd*1000.0,u1_dt_stats.lo*1000.0,u1_dt_stats.hi*1000.0,
                   u1_dt_stats.cut,cap*1000.0,bbgpu_game_frame_text(game_frame,sizeof(game_frame),0));
            fflush(stdout);
            memset(&u1_dt_stats,0,sizeof(u1_dt_stats));
        }
    }
    return out;
}
static void patch_u1_frame_time(uint64_t image_size) {
    const char *stats=getenv("BB_U1_FRAME_STATS"), *log=getenv("BB_U1_DT_LOG");
    u1_dt_stats_on=stats && stats[0]=='1';
    if (log && *log) u1_dt_log=fopen(log,"w");
    if (!u1_dt_stats_on && !u1_dt_log) return;
    /* vminss xmm0,xmm2,xmm0; vmovss [rbx+8],xmm0; lea rax,[settings]; vmovss xmm2,[rax+0x47e4] ("forcefps");
     * vxorps xmm3,xmm3,xmm3 (1.02 0xfad1c, 1.00 0xfabec; the same bytes in EU and US) */
    const int64_t at=find_masked("c5ea5dc0 c5fa114308 488d05???????? c5fa1090e4470000 c5e057db",image_size);
    if (at==-2) { printf("U1 frame time: clock update not unique, not changed\n"); return; }
    if (at<0) return; /* not Uncharted 1 */
    unsigned char *t=near_image_memory(512); /* about 352 bytes */
    if (!t) { printf("U1 frame time: no thunk memory, not changed\n"); return; }
    unsigned char *p=image+at;
    size_t k=0;
    /* push rdi rsi rax rcx rdx r8-r11 (9: rsp was 16-aligned here, now 8 off); sub rsp,0x208; ymm0-15 at [rsp+32n]
     * (inside the function: emit_ymm_spill) */
    static const unsigned char save[]={0x57,0x56,0x50,0x51,0x52,0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53};
    memcpy(t+k,save,sizeof(save)); k+=sizeof(save);
    static const unsigned char sub_rsp[]={0x48,0x81,0xec,0x08,0x02,0x00,0x00}, add_rsp[]={0x48,0x81,0xc4,0x08,0x02,0x00,0x00};
    memcpy(t+k,sub_rsp,sizeof(sub_rsp)); k+=sizeof(sub_rsp);
    k+=emit_ymm_spill(t+k,0,1);
    t[k++]=0xc5; t[k++]=0xf8; t[k++]=0x28; t[k++]=0xca;   /* vmovaps xmm1, xmm2: u1_frame_time(want xmm0, cap xmm1) */
    const uintptr_t host=(uintptr_t)u1_frame_time;
    t[k++]=0x48; t[k++]=0xb8; memcpy(t+k,&host,8); k+=8; /* movabs rax, u1_frame_time */
    t[k++]=0xff; t[k++]=0xd0;                            /* call rax */
    t[k++]=0xf3; t[k++]=0x0f; t[k++]=0x11; t[k++]=0x04; t[k++]=0x24; /* movss [rsp], xmm0: the result into xmm0's slot */
    k+=emit_ymm_spill(t+k,0,0);
    memcpy(t+k,add_rsp,sizeof(add_rsp)); k+=sizeof(add_rsp);
    static const unsigned char restore[]={0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,0x5a,0x59,0x58,0x5e,0x5f};
    memcpy(t+k,restore,sizeof(restore)); k+=sizeof(restore);
    memcpy(t+k,p+4,5); k+=5;                             /* vmovss [rbx+8], xmm0 */
    const uint64_t back=(uint64_t)(uintptr_t)(p+9);
    t[k++]=0xff; t[k++]=0x25; memset(t+k,0,4); k+=4; memcpy(t+k,&back,8); k+=8; /* jmp [rip]: p+9 */
    const int32_t to=(int32_t)((int64_t)(uintptr_t)t-(int64_t)(uintptr_t)(p+5));
    p[0]=0xe9; memcpy(p+1,&to,4); memset(p+5,0x90,4);
    printf("U1 frame time: steps measured (clock update %#" PRIx64 ")\n",(uint64_t)at);
}
static void patch_unlock_chapters(uint64_t image_size) {
    const char *on=getenv("BB_UNLOCK_CHAPTERS");
    if (!on || on[0]!='1') return;
    int chapters=0, brutal=0;
    for (uint64_t i=0; i+27<=image_size; ++i) {
        const unsigned char *p=image+i;
        uint32_t field;
        /* U2/U3: cmp dword [rax],0; setne [rbx+F-2]; cmp dword [rax+4],0; setne [rbx+F] */
        if (p[0]==0x83 && p[1]==0x38 && p[2]==0 && p[3]==0x0f && p[4]==0x95 && p[5]==0x83 &&
            !memcmp(p+10,"\x83\x78\x04\x00\x0f\x95\x83",7)) {
            memcpy(&field,p+17,4);
            uint32_t crushing; memcpy(&crushing,p+6,4);
            if (crushing+2!=field) continue;
            static const unsigned char set[11]={0xc6,0x83,0,0,0,0,1,0x0f,0x1f,0x40,0x00};
            unsigned char *q=image+i+10;
            memcpy(q,set,11); memcpy(q+2,&field,4);
            ++chapters; brutal+=patch_unlock_one((int64_t)i,field);
            continue;
        }
        /* U1: test rax,rax; je +0x11; mov cl,[rax]; mov [rbx+F-2],cl; mov al,[rax+1]; mov [rbx+F],al */
        if (p[0]==0x48 && p[1]==0x85 && p[2]==0xc0 && p[3]==0x74 && p[4]==0x11 && p[5]==0x8a && p[6]==0x08 &&
            p[7]==0x88 && p[8]==0x8b && !memcmp(p+13,"\x8a\x40\x01\x88\x83",5)) {
            memcpy(&field,p+18,4);
            uint32_t crushing; memcpy(&crushing,p+9,4);
            if (crushing+2!=field) continue;
            unsigned char *q=image+i+13;
            q[0]=0xc6; q[1]=0x83; memcpy(q+2,&field,4); q[6]=1; q[7]=0x66; q[8]=0x90;
            ++chapters; brutal+=patch_unlock_one((int64_t)i,field);
        }
    }
    printf("Unlock all chapters: %d chapter select and %d Brutal flags set\n",chapters,brutal);
}
/* Idle job workers sleep (all three games). From BilalReloaded's Uncharted port
 * (github.com/bc160201983/Uncharted-The-Nathan-Drake-Collection-PC-port, GPL-2.0-or-later,
 * tools/probe_uncharted.py JOB_SLEEP_PATCHES, made for CUSA02344 1.02), with the EU release's
 * encodings (CUSA02343 1.02: other registers, short jumps) added. The engine's six job worker
 * threads spin on their queues unless the job manager's sleep flag (byte +0x59, the
 * engine's own SetSleepMode) is set; with it, an idle worker waits on the manager's condition
 * variable after 1000 spins (10 ms timeout) and each job submission wakes them. On the PS4 every
 * worker owns a core and the flag stays off; on a PC the spinning workers take cores from the
 * GPU command thread. The flag is treated as set in the worker loop, its re-check before
 * waiting and the submission path: all three or none. BB_JOB_SLEEP=0 keeps the original. */
struct masked_pattern { const char *hex; int at; int len; const unsigned char *with; };
static int64_t find_masked(const char *hex, uint64_t size) {
    unsigned char bytes[64], mask[64];
    int n=0;
    for (const char *p=hex; *p && n<64;) {
        if (*p==' ') { ++p; continue; }
        if (p[0]=='?') { bytes[n]=0; mask[n++]=0; p+=2; continue; }
        unsigned v; sscanf(p,"%2x",&v); bytes[n]=(unsigned char)v; mask[n++]=1; p+=2;
    }
    int64_t found=-1;
    for (uint64_t i=0; i+n<=size; ++i) {
        if (image[i]!=bytes[0]) continue;
        int k=1;
        while (k<n && (!mask[k] || image[i+k]==bytes[k])) ++k;
        if (k<n) continue;
        if (found>=0) return -2; /* not unique */
        found=(int64_t)i;
    }
    return found;
}
/* Sticky wake-ups (docs/investigations/sticky_wakeups.md). An idle worker checks the job queues,
 * then takes the job manager's mutex and waits on its condition variable; a job submitted between
 * the check and the wait signalled nobody, and the worker slept the whole timeout with work queued
 * (a frame's work a frame late: U3's flashlight light missing for a frame). Both the submission's
 * signal and the worker's wait run with the manager's mutex held: the signal now also sets a flag,
 * and a worker about to wait while it is set clears it and returns at once instead (a spurious
 * wake-up, which the worker loop allows: it looks at the queues again). */
static volatile unsigned char job_signal_pending;
static uint64_t job_wake_stub; /* the sticky signal stub: sets the flag and broadcasts (install_job_resume_wake) */
static int install_job_sticky(int64_t recheck, int64_t submission) {
    /* The wait: the first call after the re-check (mov rsi, rax; call at +0x19). The signal: EU, the
     * call after "add rsi, 0x60" (rsi = the mutex at +0x60, rdi = the condition at +0x80), +0x22;
     * US 1.02 (as CUSA02344), the call after "sub rdi, -0x80" (rdi = the condition), +0x9c, past the
     * lock's inlined error checks. */
    int64_t wait_call=-1, signal_call=-1;
    for (int64_t o=recheck+6;o<recheck+48;++o) if (image[o]==0xe8) { wait_call=o; break; }
    for (int64_t o=submission+6;o<submission+0x100;++o)
        if (!memcmp(image+o,"\x48\x83\xc6\x60\xe8",5) || !memcmp(image+o,"\x48\x83\xef\x80\xe8",5)) { signal_call=o+4; break; }
    if (wait_call<0 || signal_call<0) {
        printf("Job workers: sticky wake-ups not installed (%s call not found)\n",wait_call<0 ? "wait" : "signal");
        return 0;
    }
    unsigned char *t=near_image_memory(64);
    if (!t) { printf("Job workers: sticky wake-ups not installed (no thunk memory)\n"); return 0; }
    int32_t rel;
    memcpy(&rel,image+wait_call+1,4);
    const uint64_t wait_fn=(uint64_t)(uintptr_t)(image+wait_call+5+rel);
    memcpy(&rel,image+signal_call+1,4);
    const uint64_t signal_fn=(uint64_t)(uintptr_t)(image+signal_call+5+rel);
    const uint64_t flag=(uint64_t)(uintptr_t)&job_signal_pending;
    size_t k=0;
    /* wait: mov rax, &flag; xor ecx, ecx; xchg [rax], cl; test cl, cl; jz +3; xor eax, eax; ret;
     * jmp [rip] wait */
    unsigned char *wait_stub=t+k;
    t[k++]=0x48; t[k++]=0xb8; memcpy(t+k,&flag,8); k+=8;
    t[k++]=0x31; t[k++]=0xc9; t[k++]=0x86; t[k++]=0x08; t[k++]=0x84; t[k++]=0xc9;
    t[k++]=0x74; t[k++]=0x03; t[k++]=0x31; t[k++]=0xc0; t[k++]=0xc3;
    t[k++]=0xff; t[k++]=0x25; memset(t+k,0,4); k+=4; memcpy(t+k,&wait_fn,8); k+=8;
    /* signal: mov rax, &flag; mov byte [rax], 1; jmp [rip] signal */
    unsigned char *signal_stub=t+k;
    t[k++]=0x48; t[k++]=0xb8; memcpy(t+k,&flag,8); k+=8;
    t[k++]=0xc6; t[k++]=0x00; t[k++]=0x01;
    t[k++]=0xff; t[k++]=0x25; memset(t+k,0,4); k+=4; memcpy(t+k,&signal_fn,8); k+=8;
    rel=(int32_t)((int64_t)(uintptr_t)wait_stub-(int64_t)(uintptr_t)(image+wait_call+5));
    memcpy(image+wait_call+1,&rel,4);
    rel=(int32_t)((int64_t)(uintptr_t)signal_stub-(int64_t)(uintptr_t)(image+signal_call+5));
    memcpy(image+signal_call+1,&rel,4);
    printf("Job workers: sticky wake-ups (wait call 0x%" PRIx64 ", signal call 0x%" PRIx64 ")\n",
           (uint64_t)wait_call,(uint64_t)signal_call);
    job_wake_stub=(uint64_t)(uintptr_t)signal_stub;
    return 1;
}
static int job_sleep_installed;
static void patch_job_sleep(uint64_t image_size) {
    const char *env=getenv("BB_JOB_SLEEP");
    if (env && env[0]=='0') { printf("Job workers: idle ones spin (BB_JOB_SLEEP=0)\n"); return; }
    /* Sleeping workers make the camera judder: U1-U3 run their camera and pad work in jobs, and
     * the main thread waits for each job phase, so a frame's work starts late by a varying
     * amount and the game, which times frames with the real clock, turns the camera unevenly per
     * shown frame (a steady turn: every ~4th frame a third of the others; measured 2026-10-24
     * with BB_CAMERA_LOG; mouse or stick alike). They spin unless the CPU is small: BB_JOB_SLEEP
     * unset or "auto" sleeps up to 8 hardware threads (as SuperMedo's 0.3.7), 1 always. Spinning
     * costs about 5 cores and 3-5% FPS on 16 threads (U3 square 120 -> 114-117). */
    if (!env || !*env || !strcmp(env,"auto")) {
        long threads=0;
#ifdef _WIN32
        DWORD_PTR mask=0, system_mask=0;
        if (GetProcessAffinityMask(GetCurrentProcess(),&mask,&system_mask)) threads=__builtin_popcountll((unsigned long long)mask);
#else
        /* the threads this process may run on (taskset, cgroups, containers), as Windows' affinity mask */
        cpu_set_t set;
        CPU_ZERO(&set);
        threads=sched_getaffinity(0,sizeof(set),&set)==0 ? CPU_COUNT(&set) : sysconf(_SC_NPROCESSORS_ONLN);
#endif
        if (threads>8) {
            printf("Job workers: idle ones spin (%ld hardware threads; BB_JOB_SLEEP=1 sleeps)\n",threads);
            return;
        }
    }
    static const unsigned char nop2[]={0x66,0x90}, nop6[]={0x66,0x0f,0x1f,0x44,0x00,0x00};
    /* Each site: alternatives (EU CUSA02343, CUSA02344); the first one found exactly once is used. */
    static const struct masked_pattern sites[3][2]={
        {{"80 7f 59 00 74 ?? 49 81 f8 e8 03 00 00",4,2,nop2}, {0}},                   /* worker loop */
        {{"80 78 59 00 74 ?? 48 89 c7 48 83 ef 80",4,2,nop2}, {0}},                   /* re-check */
        {{"80 7f 59 00 74 ?? 48 83 c7 60 be ff ff ff ff e8",4,2,nop2},                 /* submission, EU */
         {"80 78 59 00 0f 84 ?? ?? 00 00 48 83 c0 60",4,6,nop6}},                      /* submission, CUSA02344 */
    };
    int64_t at[3];
    const struct masked_pattern *use[3];
    for (int s=0; s<3; ++s) {
        at[s]=-1;
        for (int a=0; a<2 && sites[s][a].hex && at[s]<0; ++a) {
            const int64_t f=find_masked(sites[s][a].hex,image_size);
            if (f>=0) { at[s]=f; use[s]=&sites[s][a]; }
        }
        if (at[s]<0) { printf("Job workers: site %d not found, they keep spinning\n",s); return; }
    }
    for (int s=0; s<3; ++s) memcpy(image+at[s]+use[s]->at,use[s]->with,(size_t)use[s]->len);
    /* The worker then waits up to 10 ms without looking at the queue again: a job submitted after
     * its last look (the wake-up already given) waited for the timeout, and a frame's work finished
     * a frame late (U3's mine: the flashlight's light missing for a frame). The wait after the
     * re-check (mov edx, 10) is shortened to BB_JOB_SLEEP_MS (default 1, 10 the game's). */
    /* The wake-up is not lost instead (install_job_sticky below), so the worker can keep the game's
     * 1000 spins. BB_JOB_STICKY=0: off (the 50000 spins). The wait stays 1 ms with them: at the game's
     * 10 ms some of a frame's work still waited for a sleeping worker's timeout (a job a counter resumes:
     * the game's release wakes nobody, see install_job_resume_wake), so the frames started up to ~10 ms late, by a different
     * amount each, and U1, which times its frames with the real clock, stepped 6-23 ms at an even
     * 60 FPS (ch7 jeep judder on an 8-thread laptop; this PC with BB_JOB_SLEEP=1, 2026-11-14: step
     * sd 5.1 ms at 10 ms, 1.1 ms at 1 ms, 0.8 ms spinning). BB_JOB_SLEEP_MS=10: the game's wait. */
    const char *sticky_env=getenv("BB_JOB_STICKY");
    const int sticky=!(sticky_env && sticky_env[0]=='0') && install_job_sticky(at[1],at[2]);
    const char *ms_env=getenv("BB_JOB_SLEEP_MS");
    const int ms=ms_env ? atoi(ms_env) : 1;
    /* EU: mov edx, 10 (milliseconds); US 1.02 (as CUSA02344): mov edx, 10000 (microseconds, another
     * timed wait). */
    unsigned char *wait=image+at[1]+17;
    int32_t wait_value=0;
    if (wait[0]==0xba) memcpy(&wait_value,wait+1,4);
    const int is_wait=wait_value==10, is_wait_us=wait_value==10000;
    if (is_wait && ms>0 && ms<128) wait[1]=(unsigned char)ms;
    if (is_wait_us && ms>0 && ms<128) { const int32_t us=ms*1000; memcpy(wait+1,&us,4); }
    /* A sleeping worker starts a job only once the host has woken it: work a frame does not wait for
     * could then miss it. BB_JOB_SLEEP_SPINS (default 50000, the game's 1000: cmp r8, 1000) keeps a
     * worker spinning through a frame's bursts of jobs; it sleeps when the game is idle. */
    const char *spin_env=getenv("BB_JOB_SLEEP_SPINS");
    const long spins=spin_env ? atol(spin_env) : sticky ? 1000 : 50000;
    unsigned char *spin=image+at[0]+6;
    int32_t old_spins=0;
    memcpy(&old_spins,spin+3,4);
    const int is_spin=spin[0]==0x49 && spin[1]==0x81 && spin[2]==0xf8 && old_spins==1000;
    if (is_spin && spins>0 && spins<=0x7fffffff) { const int32_t v=(int32_t)spins; memcpy(spin+3,&v,4); }
    int32_t now_spins=-1;
    if (is_spin) memcpy(&now_spins,spin+3,4);
    job_sleep_installed=1;
    printf("Job workers: idle ones sleep (0x%" PRIx64 ", 0x%" PRIx64 ", 0x%" PRIx64 "), wait %d ms after %d spins\n",
           at[0],at[1],at[2],is_wait ? wait[1] : is_wait_us ? (int)(((uint32_t)wait[1]|(uint32_t)wait[2]<<8)/1000) : -1,
           (int)now_spins);
}
/* Resumed jobs wake the sleeping workers (U1 ch7 jeep judder, root cause). A job that waits for a counter (a
 * fiber wait: WaitForCounter) sits in the job manager's wait list (+0x4ed8, +0x4ee0 entries). When the counter gets
 * there, the thread that changed it calls the release (U1 1.02 0x45c950, 1.00 0x366690, from the counter update
 * 1.02 0x449e80 and one more site), which moves the job into its priority's resume list (queues at +0x4f10, 0x2078
 * apart, count at +0x2038) and wakes nobody: on the PS4 the workers never sleep. A worker picks it up when it next
 * looks, so with idle workers asleep (patch_job_sleep) the job waited for a worker's timed wait to run out, up to
 * 10 ms, and so did the frame: the counter is often changed outside the workers (the GPU end-of-pipe handler, the
 * main thread), e.g. U1's render-frame job resumes when the GPU is done, and its end times U1's frame. The call
 * sites of the release now go through job_release_wake, which broadcasts the workers' condition (through the
 * sticky signal, so a worker on its way to the wait does not miss it) when the release moved a job.
 * BB_JOB_RESUME_WAKE=0: off. BB_JOB_WAKE_STATS=1: every 5 s, releases per second and how many moved a job. */
static uint64_t job_release_fn, job_manager_global;
static int job_resume_wake_on, job_layout_ok;
static int64_t job_release_sites[2]={-1,-1}; /* the release's 2 call sites, before they are re-pointed */
static int job_wake_stats_on;
static volatile long job_release_calls, job_release_moved;
static uint64_t job_resume_count(void) {
    const uint64_t manager=*(const volatile uint64_t *)(uintptr_t)job_manager_global;
    if (!manager) return 0;
    const uint64_t queues=*(const volatile uint64_t *)(uintptr_t)(manager+0x4f10);
    if (!queues) return 0;
    uint64_t n=0;
    for (int q=0;q<8;++q) n+=*(const volatile uint64_t *)(uintptr_t)(queues+(uint64_t)q*0x2078+0x2038);
    return n;
}
/* Job counters are freed only when nothing can still lower them (freeze_log9_analysis.md; the cutscene freeze).
 * The game frees a counter right after the wait it cares about, but not every job that lowers a counter is waited
 * for: U3's particle setup (0xf6dc50, the gparams+0x11 == 0 path) kicks a dependency link onto block+0x98 that
 * nothing waits on, and the frame frees its 27 counters (0xeba720) as soon as MainDraw's wait is over. On the PS4
 * that link has long run by then. Here a job worker can lose its core between taking a job and lowering its counter
 * (the job system unlocks in between); the link then lowers a freed slot, the counter pool hands the lowest free slot
 * to the next new counter, and that counter gets one decrement too many: a job list that starts at == 0 sees -1 and
 * stays parked for good (Log 9: block+0xa0 at -1).
 * So FreeCounter and the free of WaitForCounterAndFree (their call sites) defer the free while anything names the
 * counter, all checked under the manager lock +0xd50:
 * - a job the manager holds: the wait list, the woken lists, the workers' handoff slots, the queued and the parked job
 *   lists (completion +0x10, wait counters +0x18 / +0x20, a list's start counter +0x20);
 * - a job a worker has TAKEN: at every take the taken job's completion counter is published in the worker's 'held'
 *   slot before the game drops the manager lock after the take (cf_take_hook), and cleared in the release right after
 *   that job's completion (its lock xadd and release, under the same lock) or at the worker's next idle pass;
 * - a GPU counter signal still pending on it (cf_gpu_table).
 * A counter nothing names is freed at once; one that something names waits on a list and is freed as soon as nothing
 * does. The free itself is the game's FreeCounter, run after the manager lock is dropped (or the pool's own steps
 * inside RunJobs, which holds the pool lock). Same mechanism in the three games, EU and US, 1.00 and 1.02. About every
 * 10 s one line: frees, frees that waited, most waiting at once, pool use. BB_COUNTER_FREE=0: off. */
enum { CFL_WORKERS=64 };
typedef struct { uint64_t counter; } CfEntry;
static uint64_t cf_free_fn, cf_wait_fn, cf_completion_ret, cf_alloc_fn;
static long cf_alloc_waits, cf_runjobs_waits;
static uint64_t cf_pool_alloc_fn;   /* the counter pool's slot allocator (called with manager+0xae0) */
/* Frees nothing names any more, waiting for the game's FreeCounter (taken under the manager lock, freed after it is
 * dropped: the manager lock +0xd50 is never held around the pool lock +0xc10) */
static uint64_t *cf_ready; static size_t cf_ready_n, cf_ready_cap;
static uintptr_t cf_lock_fn, cf_unlock_fn;
static uint64_t cf_tls_var;   /* the game's global holding the TLS offset of the current worker's index */
/* The GPU's counter signals (corelib GpuJobSystemCounterSync): slots {counter +0, op dword +8} 16 bytes apart, labels at
 * [+0x200], pending bits at +0x208. The GfxEop handler lowers or sets a slot's counter (lock xadd / xchg), calls
 * CounterChanged, and only then clears the slot and its pending bit, so a pending slot names its counter from the
 * signal's registration until after its decrement and release. 0: not found (then nothing GPU-side is checked). */
static uint64_t cf_gpu_table;
/* Per worker (the game's own worker index), the completion counter of the job it has taken and not yet completed. */
static volatile uint64_t cf_held[CFL_WORKERS];
static int64_t cf_done_off;   /* the taken job's completion in the worker loop's frame: 1.02 [rbp+off], 1.00 [rsp+off] */
/* The game's own worker index of this thread (corelib GetCurrentWorkerThreadIndex: the TLS word v, v^0x8000 when bit
 * 15 is set, else no worker): -1 when it is none. */
static int64_t cf_worker_index(void) {
    uint64_t tcb;
#ifdef _WIN32
    tcb=__readgsqword(runtime_thread_tcb_offset());
#else
    __asm__ volatile("mov %%fs:0,%0" : "=r"(tcb));
#endif
    if (!tcb || !cf_tls_var) return -1;
    const uint64_t v=*(const volatile uint64_t *)(uintptr_t)(tcb+*(const int64_t *)(uintptr_t)cf_tls_var);
    return (v&0x8000) ? (int64_t)(v^0x8000) : -1;
}
/* Cached once the thread is a worker; -1 is not cached (a worker's first call may come before the game set its
 * index: it would never publish its taken jobs). */
static _Thread_local int cf_widx=-1;
static inline int cf_my_index(void) {
    if (cf_widx<0) { const int64_t i=cf_worker_index(); if (i>=0 && i<CFL_WORKERS) cf_widx=(int)i; }
    return cf_widx;
}
/* Under the manager lock: counters some job or signal still names, waiting to be freed */
static CfEntry *cf_named; static size_t cf_named_n, cf_named_cap;
static size_t cf_named_peak;
static long cf_deferred, cf_freed, cf_named_seen;
static uint64_t cf_last_drain;
/* The worker holds no taken job any more: after its job's completion and release (under the manager lock), or at its
 * idle pass (it took nothing). */
static void cf_pass(void) {
    const int i=cf_my_index();
    if (i>=0) __atomic_store_n(&cf_held[i],0,__ATOMIC_RELEASE);
}
static inline int cf_list_refs(uint64_t l, uint64_t c) {
    const volatile uint64_t *w=(const volatile uint64_t *)(uintptr_t)l;
    if (w[4]==c) return 1;
    const uint32_t head=*(const volatile uint32_t *)(uintptr_t)l, left=*(const volatile uint32_t *)(uintptr_t)(l+8);
    const uint32_t cap=*(const volatile uint32_t *)(uintptr_t)(l+0x18);
    const uint64_t decls=w[2];
    if (!decls || !cap || cap>0x10000 || left>cap) return 0;
    for (uint32_t k=0;k<left;++k) {
        const volatile uint64_t *d=(const volatile uint64_t *)(uintptr_t)(decls+(uint64_t)((head+k)%cap)*0x40);
        if (d[2]==c || d[3]==c || d[4]==c) return 1;
    }
    return 0;
}
/* Under the manager lock: does anything still name the counter? */
static int cf_referenced(uint64_t m, uint64_t c) {
    uint64_t workers=*(const volatile uint64_t *)(uintptr_t)(m+0x100);
    if (workers>CFL_WORKERS) workers=CFL_WORKERS;
    for (uint64_t w=0;w<workers;++w) if (__atomic_load_n(&cf_held[w],__ATOMIC_ACQUIRE)==c) return 1;   /* a taken job */
    uint64_t n=*(const volatile uint64_t *)(uintptr_t)(m+0x4ee0);
    const uint64_t waits=*(const volatile uint64_t *)(uintptr_t)(m+0x4ed8);
    if (n>0x100) n=0x100;
    for (uint64_t i=0;i<n && waits;++i) {
        const volatile uint64_t *e=(const volatile uint64_t *)(uintptr_t)(waits+i*0x80);
        if (e[2]==c || e[3]==c || e[4]==c) return 1;
    }
    const uint64_t q=*(const volatile uint64_t *)(uintptr_t)(m+0x4f10);
    for (int p=0;p<8 && q;++p) {
        const uint64_t base=q+(uint64_t)p*0x2078;
        uint64_t woken=*(const volatile uint64_t *)(uintptr_t)(base+0x2038);
        const uint64_t entries=*(const volatile uint64_t *)(uintptr_t)(base+0x2070);
        if (woken>0x100) woken=0x100;
        for (uint64_t i=0;i<woken && entries;++i) {
            const volatile uint64_t *e=(const volatile uint64_t *)(uintptr_t)(entries+i*0x80);
            if (e[2]==c || e[3]==c || e[4]==c) return 1;
        }
        uint64_t lists=*(const volatile uint64_t *)(uintptr_t)base;
        if (lists>0x400) lists=0x400;
        for (uint64_t i=0;i<lists;++i) {
            const uint64_t l=*(const volatile uint64_t *)(uintptr_t)(base+0x38+i*8);
            if (l && cf_list_refs(l,c)) return 1;
        }
    }
    for (uint64_t w=0;w<workers;++w) {
        const volatile uint64_t *e=(const volatile uint64_t *)(uintptr_t)(m+0x780+w*0x80);
        if (e[2]==c || e[3]==c || e[4]==c) return 1;
    }
    if (cf_gpu_table) {   /* a GPU signal still pending on it */
        const uint64_t pend=*(const volatile uint64_t *)(uintptr_t)(cf_gpu_table+0x208);
        for (uint64_t b=pend;b;b&=b-1) {
            const int k=__builtin_ctzll(b);
            if (*(const volatile uint64_t *)(uintptr_t)(cf_gpu_table+(uint64_t)k*16)==c) return 1;
        }
    }
    uint64_t node=*(const volatile uint64_t *)(uintptr_t)(m+0x4ed0);
    for (int k=0;k<1024 && node;++k) {
        const volatile uint64_t *nd=(const volatile uint64_t *)(uintptr_t)node;
        if (nd[0] && cf_list_refs(nd[0],c)) return 1;
        node=nd[1];
    }
    return 0;
}
static void cf_ready_push(uint64_t c) {
    if (cf_ready_n==cf_ready_cap) {
        const size_t cap=cf_ready_cap ? cf_ready_cap*2 : 1024;
        uint64_t *r=realloc(cf_ready,cap*sizeof(*r));
        if (!r) { fprintf(stderr,"STOP: job counter free: out of memory\n"); runtime_quit(21); }
        cf_ready=r; cf_ready_cap=cap;
    }
    cf_ready[cf_ready_n++]=c;
}
static void cf_name(uint64_t c) {
    if (cf_named_n==cf_named_cap) {
        const size_t cap=cf_named_cap ? cf_named_cap*2 : 64;
        CfEntry *r=realloc(cf_named,cap*sizeof(*r));
        if (!r) { fprintf(stderr,"STOP: job counter free: out of memory\n"); runtime_quit(21); }
        cf_named=r; cf_named_cap=cap;
    }
    cf_named[cf_named_n++].counter=c;
    if (cf_named_n>cf_named_peak) cf_named_peak=cf_named_n;
}
/* About every 10 s one line: the numbers are taken under the manager lock (cf_stats_take) and printed after it is
 * dropped (cf_stats_print): a printf that blocks (a full output pipe) must not hold up every worker that wants it. */
typedef struct { int due; long deferred, freed, seen; size_t named, peak; int held; uint64_t used; uint32_t size; } CfStats;
static void cf_stats_take(uint64_t m, CfStats *out) {
    const uint64_t now=__builtin_ia32_rdtsc();
    static uint64_t printed;
    out->due=0;
    if (!printed) printed=now;
    if (now-printed<=UINT64_C(40000000000)) return;   /* about every 10 s */
    printed=now;
    /* the pool (manager+0xae0): bitmap +0x20 (32 words), size +0x128 */
    const uint64_t pool=m+0xae0;
    uint64_t used=0;
    for (int k=0;k<32;++k) used+=(uint64_t)__builtin_popcountll(*(const volatile uint64_t *)(uintptr_t)(pool+0x20+k*8));
    int held=0; for (int k=0;k<CFL_WORKERS;++k) held+=cf_held[k]!=0;
    *out=(CfStats){1,cf_deferred,__atomic_load_n(&cf_freed,__ATOMIC_RELAXED),cf_named_seen,cf_named_n,cf_named_peak,held,used,
                   *(const volatile uint32_t *)(uintptr_t)(pool+0x128)};
}
static void cf_stats_print(const CfStats *st) {
    if (!st->due) return;
    printf("Job counters: %ld frees, %ld done, %ld waited (a job or signal still named the counter), waiting now %zu, most "
           "waiting at once %zu, taken jobs holding a counter now %d; pool %llu of %u in use\n",st->deferred,st->freed,st->seen,
           st->named,st->peak,st->held,(unsigned long long)st->used,st->size);
    fflush(stdout);
}

/* Under the manager lock: the waiting counters nothing names any more go to the ready list. */
static void cf_drain(uint64_t m) {
    for (size_t i=0;i<cf_named_n;) {
        if (cf_referenced(m,cf_named[i].counter)) { ++i; continue; }
        cf_ready_push(cf_named[i].counter);
        cf_named[i]=cf_named[--cf_named_n];
    }
    cf_last_drain=__builtin_ia32_rdtsc();
}
/* The ready frees are taken under the manager lock and freed after it is dropped: by the game's FreeCounter (it takes
 * the pool lock +0xc10 itself), or, from inside RunJobs (which holds +0xc10 already), by the pool's own steps: the slot
 * spin lock (pool+0), the name/line/user/TSC words cleared, the slot's bit cleared, the spin lock dropped. The caller
 * holds no manager lock. */
static void cf_flush(uint64_t m, int pool_locked) {
    typedef int32_t (ABI *MutexOp)(uint64_t);
    typedef void (ABI *Free)(uint64_t);
    uint64_t batch[256];
    for (;;) {
        size_t n=0;
        ((MutexOp)cf_lock_fn)(m+0xd50);
        while (cf_ready_n && n<256) batch[n++]=cf_ready[--cf_ready_n];
        ((MutexOp)cf_unlock_fn)(m+0xd50);
        if (!n) return;
        for (size_t k=0;k<n;++k) {
            if (!pool_locked) { ((Free)(uintptr_t)cf_free_fn)(batch[k]); continue; }
            const uint64_t pool=m+0xae0, c=batch[k];
            volatile uint64_t *spin=(volatile uint64_t *)(uintptr_t)pool;
            for (;;) { uint64_t z=0; if (__atomic_compare_exchange_n(spin,&z,~UINT64_C(0),0,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED)) break; __builtin_ia32_pause(); }
            const uint64_t idx=(c-*(const volatile uint64_t *)(uintptr_t)(pool+0x120))>>7;
            volatile uint64_t *w=(volatile uint64_t *)(uintptr_t)c;
            w[3]=0; w[2]=0; w[1]=0; w[0]=0;
            *(volatile uint64_t *)(uintptr_t)(pool+0x20+(idx>>6)*8)&=~(UINT64_C(1)<<(idx&63));
            __atomic_store_n(spin,0,__ATOMIC_RELEASE);
        }
        __atomic_add_fetch(&cf_freed,(long)n,__ATOMIC_RELAXED);
    }
}
static __attribute__((noinline)) void cf_free_deferred(uint64_t c) {
    typedef int32_t (ABI *MutexOp)(uint64_t);
    typedef void (ABI *Free)(uint64_t);
    const uint64_t m=*(const volatile uint64_t *)(uintptr_t)job_manager_global;
    if (!c || !m) { ((Free)(uintptr_t)cf_free_fn)(c); return; }
    ((MutexOp)cf_lock_fn)(m+0xd50);
    ++cf_deferred;
    if (cf_referenced(m,c)) { cf_name(c); ++cf_named_seen; }   /* something still names it: it waits */
    else cf_ready_push(c);
    if (cf_named_n && __builtin_ia32_rdtsc()-cf_last_drain>100000) cf_drain(m);   /* at most about every 25 us */
    CfStats st;
    cf_stats_take(m,&st);
    ((MutexOp)cf_unlock_fn)(m+0xd50);
    cf_stats_print(&st);
    cf_flush(m,0);
}
static ABI void cf_free_hook(uint64_t c) { cf_free_deferred(c); }
/* The take: the worker has taken a job under the manager lock and is about to drop it (this hook is the call of the
 * unlock right after the take). The job's completion counter is already in the worker loop's frame (the slot the
 * completion reads later); it is published before the unlock, so a free (which checks under the same lock) sees the
 * job either still in the manager's lists or here. frame: 1.02 rbp, 1.00 the caller's rsp. */
static ABI int32_t cf_take_hook(uint64_t mutex, uint64_t frame) {
    typedef int32_t (ABI *MutexOp)(uint64_t);
    const int i=cf_my_index();
    if (i>=0) __atomic_store_n(&cf_held[i],*(const volatile uint64_t *)(uintptr_t)(frame+(uint64_t)cf_done_off),__ATOMIC_RELEASE);
    return ((MutexOp)cf_unlock_fn)(mutex);
}
/* Under the manager lock, after a drain: will a slot come back without this thread? A free on the ready list will; a
 * waiting one comes back once what names it is done, unless that is this worker's own taken job (its completion
 * comes only after this allocation returns: waiting for it never ends). */
static int cf_frees_on_their_way(void) {
    if (cf_ready_n) return 1;
    const int me=cf_my_index();
    const uint64_t mine=me>=0 ? __atomic_load_n(&cf_held[me],__ATOMIC_ACQUIRE) : 0;
    for (size_t i=0;i<cf_named_n;++i) if (!mine || cf_named[i].counter!=mine) return 1;
    return 0;
}
/* The pool full while frees wait: drain and try again until a slot comes, or until no free can come back without
 * this thread (then the game's own result: the pool is full, as it would be without the deferral). What a free waits
 * for is a taken job's completion, a queued job or a GPU signal; a wait of more than 2 s is logged (with what the
 * frees wait for), so a stall shows. `pool_locked`: the caller holds the pool lock (RunJobs). */
typedef uint64_t (*CfRetry)(const uint64_t *args);
static uint64_t cf_wait_for_slot(uint64_t r, CfRetry retry, const uint64_t *args, int pool_locked, long *waits, const char *who) {
    typedef int32_t (ABI *MutexOp)(uint64_t);
    const uint64_t m=*(const volatile uint64_t *)(uintptr_t)job_manager_global;
    uint64_t since=0; int told=0;
    for (int first=1;m && !r;first=0) {
        ((MutexOp)cf_lock_fn)(m+0xd50);
        cf_drain(m);
        const int coming=cf_frees_on_their_way();
        const size_t named=cf_named_n, ready=cf_ready_n;
        ((MutexOp)cf_unlock_fn)(m+0xd50);
        cf_flush(m,pool_locked);
        r=retry(args);
        if (r) break;
        if (!coming) {
            if (named) { static long own; const long n=__atomic_add_fetch(&own,1,__ATOMIC_RELAXED);
                         if (n<=20) { printf("Job counters: %s found the pool full; the %zu frees that wait are for this worker's own "
                                             "job: the game's own result (no counter)\n",who,named); fflush(stdout); } }
            break;
        }
        const uint64_t now=__builtin_ia32_rdtsc();
        if (first) {
            since=now;
            const long n=__atomic_add_fetch(waits,1,__ATOMIC_RELAXED);
            if (n<=20) { printf("Job counters: %s found the pool full while frees wait: waiting for them (%ld)\n",who,n); fflush(stdout); }
        } else if (!told && now-since>UINT64_C(8000000000)) {   /* about 2 s */
            told=1;
            printf("WARNING: Job counters: %s has waited about 2 s for a counter (%zu frees wait for a job or GPU signal, %zu ready)\n",
                   who,named,ready);
            fflush(stdout);
        }
#ifdef _WIN32
        SwitchToThread();
#else
        sched_yield();
#endif
    }
    return r;
}
/* AllocateCounter (its call sites): the game's own, and on a full pool while frees wait the wait above. */
static uint64_t cf_alloc_retry(const uint64_t *a) {
    typedef uint64_t (ABI *Alloc)(uint64_t, uint64_t, uint64_t, uint64_t);
    return ((Alloc)(uintptr_t)cf_alloc_fn)(a[0],a[1],a[2],a[3]);
}
static ABI uint64_t cf_alloc_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    const uint64_t args[4]={a,b,c,d};
    return cf_wait_for_slot(cf_alloc_retry(args),cf_alloc_retry,args,0,&cf_alloc_waits,"AllocateCounter");
}
/* RunJobs' own counter allocation (it inlines AllocateCounter: +0xc10 locked, the pool's slot allocator called): the
 * same wait, with the frees done by the pool's own steps (this thread holds +0xc10; it takes the manager lock only
 * around the drain, and nothing takes +0xc10 inside the manager lock). Otherwise the game's own result (RunJobs then
 * gives its jobs no completion counter, as without the deferral). */
static uint64_t cf_pool_retry(const uint64_t *a) {
    typedef uint64_t (ABI *Alloc)(uint64_t);
    return ((Alloc)(uintptr_t)cf_pool_alloc_fn)(a[0]);
}
static ABI uint64_t cf_runjobs_pool_hook(uint64_t pool) {
    const uint64_t args[1]={pool};
    return cf_wait_for_slot(cf_pool_retry(args),cf_pool_retry,args,1,&cf_runjobs_waits,"RunJobs");
}
/* WaitForCounterAndFree: the game's wait, then the deferred free (the game's own body frees at once). The wait may
 * suspend this job and resume it on another worker: nothing thread-local is kept across it. */
static ABI void cf_wait_free_hook(uint64_t c, uint64_t a, uint64_t b) {
    typedef void (ABI *Wait)(uint64_t, uint64_t, uint64_t);
    ((Wait)(uintptr_t)cf_wait_fn)(c,a,b);
    cf_free_deferred(c);
}
static void cf_idle_flush(void) {
    if (!__atomic_load_n(&cf_ready_n,__ATOMIC_RELAXED)) return;
    const uint64_t m=*(const volatile uint64_t *)(uintptr_t)job_manager_global;
    if (m) cf_flush(m,0);
}
static ABI uint64_t job_release_wake(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    typedef uint64_t (ABI *Release)(uint64_t, uint64_t, uint64_t, uint64_t);
    typedef int32_t (ABI *Broadcast)(uint64_t);
    const int wake=job_resume_wake_on;
    const uint64_t before=wake ? job_resume_count() : 0;
    const uint64_t r=((Release)(uintptr_t)job_release_fn)(a,b,c,d);
    if (wake) {
        const uint64_t after=job_resume_count();
        if (job_wake_stats_on) __atomic_add_fetch(&job_release_calls,1,__ATOMIC_RELAXED);
        if (after>before) {
            if (job_wake_stats_on) __atomic_add_fetch(&job_release_moved,1,__ATOMIC_RELAXED);
            const uint64_t manager=*(const volatile uint64_t *)(uintptr_t)job_manager_global;
            ((Broadcast)(uintptr_t)job_wake_stub)(manager+0x80);
        }
    }
    if (cf_on) {
        /* the release after a job's completion (the worker's lock xadd): this worker holds no job now */
        if ((uint64_t)(uintptr_t)__builtin_return_address(0)==cf_completion_ret) cf_pass();
        if (cf_named_n && __builtin_ia32_rdtsc()-cf_last_drain>100000)
            cf_drain(*(const volatile uint64_t *)(uintptr_t)job_manager_global);
    }
    return r;
}
static void *job_wake_stats(void *unused) {
    (void)unused;
    for (;;) {
#ifdef _WIN32
        Sleep(5000);
#else
        sleep(5);
#endif
        const long calls=__atomic_exchange_n(&job_release_calls,0,__ATOMIC_RELAXED);
        const long moved=__atomic_exchange_n(&job_release_moved,0,__ATOMIC_RELAXED);
        printf("Job wake: %.0f releases/s, %.0f/s moved a job and woke the workers\n",calls/5.0,moved/5.0);
        fflush(stdout);
    }
    return NULL;
}
/* The release's call sites go through job_release_wake when the workers sleep (the wake) or for the deferred
 * counter free (its job-free point and its frees; with spinning workers too). */
static void install_job_resume_wake(uint64_t image_size) {
    const char *env=getenv("BB_JOB_RESUME_WAKE");
    int wake=1;
    if (env && env[0]=='0') { printf("Job workers: resumed jobs do not wake them (BB_JOB_RESUME_WAKE=0)\n"); wake=0; }
    else if (!job_sleep_installed) wake=0; /* spinning workers find the jobs themselves */
    else if (!job_wake_stub) { printf("Job workers: resumed jobs do not wake them (no sticky wake-ups)\n"); wake=0; }
    if (!wake && !cf_want) return;
    /* the release: push rbp..rbx; sub rsp,0x38; mov [rbp-0x50],rsi; mov [rbp-0x40],rdi; mov rax,[stack guard];
     * (U3: lea rax,[stack guard]); mov rax,[rax]; mov [rbp-0x30],rax; then within 0x30 bytes lea reg,[manager]; and
     * cmp qword [rbx+0x4ee0],0. Found in U1 1.02 0x45c950 / 1.00 0x366690, U2 0xb3bbf0 / 0x4ebbc0, U3 0xda5c20 / 0x49e1e0. */
    static const char head[]="554889e54157415641554154534883ec38488975b048897dc048??05???????? 488b00 488945d0";
    int64_t fn=-1;
    for (uint64_t from=0;from<image_size;) {
        /* find_masked returns -2 on several: scan by hand through the matches */
        int64_t at=-1;
        unsigned char bytes[64], mask[64]; int n=0;
        for (const char *q=head;*q && n<64;) {
            if (*q==' ') { ++q; continue; }
            if (q[0]=='?') { bytes[n]=0; mask[n++]=0; q+=2; continue; }
            unsigned v; sscanf(q,"%2x",&v); bytes[n]=(unsigned char)v; mask[n++]=1; q+=2;
        }
        for (uint64_t i=from;i+n+0x60<=image_size;++i) {
            if (image[i]!=bytes[0]) continue;
            int k=1; while (k<n && (!mask[k] || image[i+k]==bytes[k])) ++k;
            if (k==n) { at=(int64_t)i; break; }
        }
        if (at<0) break;
        from=(uint64_t)at+1;
        int ok=0;
        for (int o=n;o<n+0x30;++o) if (!memcmp(image+at+o,"\x48\x83\xbb\xe0\x4e\x00\x00\x00",8)) ok=1;
        if (!ok) continue;
        if (fn>=0) { printf("Job workers: resumed jobs do not wake them (release not unique)\n"); return; }
        fn=at;
    }
    if (fn<0) { printf("Job workers: resumed jobs do not wake them (release not found)\n"); return; }
    for (int o=0x1c;o<0x40 && !job_manager_global;++o) {
        const unsigned char *c=image+fn+o;
        if ((c[0]==0x4c || c[0]==0x48) && c[1]==0x8d && (c[2]&0xc7)==0x05) {
            int32_t d; memcpy(&d,c+3,4);
            job_manager_global=(uint64_t)(uintptr_t)(c+7+d);
        }
    }
    if (!job_manager_global) { printf("Job workers: resumed jobs do not wake them (manager not found)\n"); return; }
    /* The layout the deferred counter free reads: the release's 0x560 bytes name each of these offsets exactly as
     * often as in all twelve executables (U1-U3, 1.00 and 1.02, EU and US): +0x4ed0 (the parked-list chain) 2,
     * +0x4ed8 (the wait list) 2, +0x4ee0 (its count) 5, +0x4f10 (the queues) 1, +0x4eb0 and +0x4eb8 (the chain's node
     * pool) 2 each, +0x2038 (a priority's woken count) 2, +0x2070 (its woken entries) 1, +0x2040 (its per-worker
     * woken counts) 1, +0x100 (the worker count) 3. */
    static const struct { uint32_t disp; int count; } fp[]={
        {0x4ed0,2},{0x4ed8,2},{0x4ee0,5},{0x4f10,1},{0x4eb0,2},{0x4eb8,2},{0x2038,2},{0x2070,1},{0x2040,1},{0x100,3}};
    job_layout_ok=(uint64_t)fn+0x560<=image_size;
    for (size_t k=0;k<sizeof(fp)/sizeof(*fp) && job_layout_ok;++k) {
        int n=0;
        for (uint64_t i=(uint64_t)fn;i+4<=(uint64_t)fn+0x560;++i) if (!memcmp(image+i,&fp[k].disp,4)) ++n;
        if (n!=fp[k].count) {
            job_layout_ok=0;
            printf("Job manager: the release names +%#x %d times (%d expected): layout not confirmed\n",fp[k].disp,n,fp[k].count);
        }
    }
    job_release_fn=(uint64_t)(uintptr_t)(image+fn);
    unsigned char *t=near_image_memory(64*16);
    if (!t) { printf("Job workers: resumed jobs do not wake them (no thunk memory)\n"); return; }
    const uintptr_t host=(uintptr_t)job_release_wake;
    t[0]=0x48; t[1]=0xb8; memcpy(t+2,&host,8); t[10]=0xff; t[11]=0xe0;   /* movabs rax, job_release_wake; jmp rax */
    /* The release has exactly 2 call sites in all six executables; anything else (a chance e8 + rel32 in data) and
     * nothing is patched. */
    uint64_t at[2]; int sites=0;
    for (uint64_t i=0;i+5<=image_size;++i) {
        if (image[i]!=0xe8) continue;
        int32_t d; memcpy(&d,image+i+1,4);
        if ((int64_t)i+5+d!=fn) continue;
        if (sites<2) at[sites]=i;
        ++sites;
    }
    if (sites!=2) { printf("Job workers: resumed jobs do not wake them (%d release call sites, 2 expected)\n",sites); return; }
    for (int n=0;n<2;++n) {
        const int32_t to=(int32_t)((int64_t)(uintptr_t)t-(int64_t)(uintptr_t)(image+at[n]+5));
        memcpy(image+at[n]+1,&to,4);
    }
    job_release_sites[0]=(int64_t)at[0]; job_release_sites[1]=(int64_t)at[1];
    job_resume_wake_on=wake;
    if (wake) printf("Job workers: resumed jobs wake them (release %#" PRIx64 ", %d call sites; BB_JOB_RESUME_WAKE=0: off)\n",
                     (uint64_t)fn,sites);
    const char *stats=getenv("BB_JOB_WAKE_STATS");
    if (stats && stats[0]=='1') { job_wake_stats_on=1; pthread_t th; pthread_create(&th,NULL,job_wake_stats,NULL); }
}
/* The deferred counter free (cf_free_deferred): FreeCounter and WaitForCounterAndFree are the two functions that clear
 * a counter's bit in the pool bitmap (and [reg+rcx*8+0xb00], rax) within 0x200 bytes of their push rbp; mov rbp,rsp.
 * WaitForCounterAndFree first calls the counter wait, then FreeCounter's own first call (the pool lock); FreeCounter's
 * first call is that lock. Their call sites (call or jmp rel32) are re-pointed. The completion's release site (the one
 * with the completion's lock xadd [reg+0x20] just before) marks a worker's job-free point. */
/* mov edi,0xd50 within the first n bytes (1.00's manager lock helpers) */
static int cf_has(const unsigned char *p, size_t n) {
    for (size_t i=0;i+5<=n;++i) if (p[i]==0xbf && p[i+1]==0x50 && p[i+2]==0x0d && !p[i+3] && !p[i+4]) return 1;
    return 0;
}
static int install_counter_free_checked(uint64_t image_size, const Segment *segments, uint64_t ns);
static void install_counter_free(uint64_t image_size, const Segment *segments, uint64_t ns) {
    /* The call sites below are found by their bytes: each must be an instruction of the game's code. */
    RedZoneSegment *loaded=calloc(ns ? ns : 1,sizeof(*loaded));
    if (!loaded) { printf("Job counters: freed at once (out of memory)\n"); return; }
    for (uint64_t s=0;s<ns;++s) loaded[s]=(RedZoneSegment){segments[s].address,segments[s].size,segments[s].flags};
    const int table=red_zone_code_open(image,image_size,loaded,ns);
    free(loaded);
    if (!table) { red_zone_code_close(); printf("Job counters: freed at once (no function table to check the call sites)\n"); return; }
    install_counter_free_checked(image_size,segments,ns);
    red_zone_code_close();
}
/* A call site found by its bytes: in an executable segment, and an instruction start of a listed function.
 * -1: not code at all (skipped), 0: in code but not an instruction start (the deferral is refused), 1: a call. */
static int cf_site_kind(uint64_t at, const Segment *segments, uint64_t ns) {
    int code=0;
    for (uint64_t s=0;s<ns;++s)
        if ((segments[s].flags&1) && at-segments[s].address<segments[s].size && segments[s].size-(at-segments[s].address)>=5) code=1;
    if (!code) return -1;
    return red_zone_code_start(at);
}
static int install_counter_free_checked(uint64_t image_size, const Segment *segments, uint64_t ns) {
    if (!cf_want) { printf("Job counters: freed at once (BB_COUNTER_FREE=0)\n"); return 0; }
    if (!job_layout_ok || job_release_sites[0]<0) { printf("Job counters: freed at once (job manager layout not confirmed)\n"); return 0; }
    if (!job_idle_hooked) { printf("Job counters: freed at once (the workers' idle check is not hooked)\n"); return 0; }
    int64_t fns[4]; int nf=0;
    for (uint64_t i=0x200;i+8<=image_size;++i) {
        const unsigned char *c=image+i;
        if (c[0]!=0x21 || c[1]!=0x84 || c[3]!=0x00 || c[4]!=0x0b || c[5]!=0x00 || c[6]!=0x00) continue;
        int64_t p=-1;
        for (int64_t k=(int64_t)i-4;k>(int64_t)i-0x200;--k) if (!memcmp(image+k,"\x55\x48\x89\xe5",4)) { p=k; break; }
        if (p<0) continue;
        int dup=0; for (int n=0;n<nf;++n) dup|=fns[n]==p;
        if (!dup && nf<4) fns[nf++]=p;
    }
    if (nf!=2) { printf("Job counters: freed at once (%d pool free functions, 2 expected)\n",nf); return 0; }
    /* the first two rel32 calls of each (within 0x40 bytes of the start) */
    int64_t first[2][2]={{-1,-1},{-1,-1}};
    for (int f=0;f<2;++f) {
        int got=0;
        for (int64_t k=fns[f]+4;k<fns[f]+0x60 && got<2;++k) {
            if (image[k]!=0xe8) continue;
            int32_t d; memcpy(&d,image+k+1,4);
            const int64_t t=k+5+d;
            if (t<0 || (uint64_t)t>=image_size) continue;
            first[f][got++]=t;
        }
    }
    int wf=-1;
    if (first[0][1]>=0 && first[0][1]==first[1][0]) wf=0;
    else if (first[1][1]>=0 && first[1][1]==first[0][0]) wf=1;
    if (wf<0) { printf("Job counters: freed at once (FreeCounter / WaitForCounterAndFree not told apart)\n"); return 0; }
    const int64_t fr=fns[1-wf], wfr=fns[wf], wait=first[wf][0];
    /* The worker index's TLS offset global: before the completion, 1.02 has it inline (fs:[0] + [rip+X]), 1.00 calls
     * GetCurrentWorkerThreadIndex (push rbp; mov rbp,rsp; the same) after the job; fs:[0] is gs:[slot] once
     * patch_tcb_loads ran. Exactly one such global, or the free stays the game's. */
    uint64_t tls=0; int tls_n=0;
    {
        int64_t at_comp=-1;
        for (int n=0;n<2 && at_comp<0;++n) {
            const int64_t s=job_release_sites[n];
            for (int b=0x0c;b<=0x30 && s-b>=0;++b) {
                const unsigned char *x=image+s-b;
                if (x[0]==0xf0 && x[1]==0x48 && x[2]==0x0f && x[3]==0xc1 && x[5]==0x20) { at_comp=s; break; }
            }
        }
        for (int64_t k=at_comp-0x900;at_comp>0x900 && k<at_comp;++k) {
            const unsigned char *c=image+k;
            int64_t at=-1;
            if ((c[0]==0x64 || c[0]==0x65) && c[1]==0x48 && c[2]==0x8b && c[3]==0x04 && c[4]==0x25 && c[9]==0x48 && c[10]==0x03 && c[11]==0x05) at=k;
            else if (c[0]==0xe8) {
                int32_t d; memcpy(&d,c+1,4);
                const int64_t t=k+5+d;
                if (t>0 && (uint64_t)t+0x20<image_size && !memcmp(image+t,"\x55\x48\x89\xe5",4)) {
                    const unsigned char *f=image+t+4;
                    if ((f[0]==0x64 || f[0]==0x65) && f[1]==0x48 && f[2]==0x8b && f[3]==0x04 && f[4]==0x25 && f[9]==0x48 && f[10]==0x03 && f[11]==0x05) at=t+4;
                }
            }
            if (at<0) continue;
            int32_t d; memcpy(&d,image+at+12,4);
            const uint64_t x=(uint64_t)(uintptr_t)(image+at+16+d);
            if (x!=tls) { tls=x; ++tls_n; }
        }
    }
    if (tls_n!=1) { printf("Job counters: freed at once (%d worker index globals found, 1 expected)\n",tls_n); return 0; }
    cf_tls_var=tls;
    /* the GPU signal table: the slot processing (mov reg,[base+0x208] ... mov reg,[base+0x200] ... two lock xadd and an
     * xchg within 0x140 bytes), and next to it (within 0x2000 bytes) the one function naming +0x2e0 (the table's spin
     * lock) whose callers enter it with lea rdi,[table]: all of them the same table, or none is used */
    {
        uint64_t table=0; int bad=0, proc=0;
        int64_t lockfns[64]; int nlockfns=0;   /* the functions naming +0x2e0 near a slot processing site */
        for (uint64_t i=0;i+0x140<=image_size && !bad;++i) {
            const unsigned char *x=image+i;
            if (!((x[0]&0xf0)==0x40 && x[1]==0x8b && (x[2]&0xc0)==0x80 && x[3]==0x08 && x[4]==0x02 && !x[5] && !x[6])) continue;
            int has200=0, xadds=0, xchg=0;
            for (int k=0;k+7<0x140;++k) {
                const unsigned char *y=x+k;
                if ((y[0]&0xf0)==0x40 && y[1]==0x8b && (y[2]&0xc0)==0x80 && y[3]==0x00 && y[4]==0x02 && !y[5] && !y[6]) has200=1;
                if (y[0]==0xf0 && y[1]==0x48 && y[2]==0x0f && y[3]==0xc1) ++xadds;
                if (y[0]==0x48 && y[1]==0x87) xchg=1;
            }
            if (!has200 || xadds<2 || !xchg) continue;
            ++proc;
            for (uint64_t a=i>0x2000 ? i-0x2000 : 0;a+4<=i+0x2000 && a+4<=image_size;++a) {
                if (memcmp(image+a,"\xe0\x02\x00\x00",4)) continue;
                int64_t f=-1;
                for (int64_t k=(int64_t)a-1;k>(int64_t)a-0x200 && k>=0;--k) if (!memcmp(image+k,"\x55\x48\x89\xe5",4)) { f=k; break; }
                if (f<0) continue;
                int dup=0; for (int n=0;n<nlockfns;++n) dup|=lockfns[n]==f;
                if (dup) continue;
                if (nlockfns==(int)(sizeof(lockfns)/sizeof(*lockfns))) { bad=1; break; }
                lockfns[nlockfns++]=f;
            }
        }
        /* their callers in one pass over the image (one pass per candidate before: review 2026-11-27 M3) */
        for (uint64_t s=5;s+5<=image_size && nlockfns && !bad;++s) {
            if (image[s]!=0xe8) continue;
            int32_t d; memcpy(&d,image+s+1,4);
            const int64_t to=(int64_t)s+5+d;
            int known=0; for (int n=0;n<nlockfns;++n) known|=lockfns[n]==to;
            if (!known) continue;
            for (int64_t k=(int64_t)s-1;k>(int64_t)s-0x40 && k>=0;--k)
                if (image[k]==0x48 && image[k+1]==0x8d && image[k+2]==0x3d) {
                    int32_t e; memcpy(&e,image+k+3,4);
                    const uint64_t t=(uint64_t)(uintptr_t)(image+k+7+e);
                    if (table && t!=table) bad=1;
                    table=t; break;
                }
        }
        if (proc==1 && !bad && table) cf_gpu_table=table;
        printf("Job counters: GPU counter signals %s (table %#llx, %d slot processing sites)\n",cf_gpu_table ? "checked" : "NOT checked",
               (unsigned long long)(table ? table-(uint64_t)(uintptr_t)image : 0),proc);
    }
    /* the completion's release site */
    int64_t comp=-1;
    for (int n=0;n<2;++n) {
        const int64_t s=job_release_sites[n];
        for (int b=0x0c;b<=0x30 && s-b>=0;++b) {
            const unsigned char *x=image+s-b;
            if (x[0]==0xf0 && x[1]==0x48 && x[2]==0x0f && x[3]==0xc1 && x[5]==0x20) { comp=s; break; }
        }
    }
    if (comp<0) { printf("Job counters: freed at once (the completion's release site not found)\n"); return 0; }
    /* The manager lock +0xd50 the completion takes for its lock xadd and the release, and drops after it: 1.02 calls
     * scePthreadMutexLock / Unlock on manager+0xd50 (add rdi,0xd50; call), 1.00 calls ND's own helpers that name
     * +0xd50 themselves (mov edi,0xd50; add rdi,[manager]). The free calls the same two functions with manager+0xd50
     * (the 1.00 helpers ignore it). */
    int64_t xa=-1;
    for (int b=0x0c;b<=0x30 && xa<0;++b) {
        const unsigned char *x=image+comp-b;
        if (x[0]==0xf0 && x[1]==0x48 && x[2]==0x0f && x[3]==0xc1 && x[5]==0x20) xa=comp-b;
    }
    int64_t lock_t=-1, unlock_t=-1;
    for (int64_t k=xa-5;k>xa-0xd0 && k>=7 && lock_t<0;--k) {
        if (image[k]!=0xe8) continue;
        int32_t d; memcpy(&d,image+k+1,4);
        const int64_t t=k+5+d;
        if (t<0 || (uint64_t)t+0x20>image_size) continue;
        if (!memcmp(image+k-7,"\x48\x81\xc7\x50\x0d\x00\x00",7) || cf_has(image+t,0x20)) lock_t=t;
    }
    for (int64_t k=comp+5;k<comp+0x20 && unlock_t<0;++k) {
        if (image[k]!=0xe8) continue;
        int32_t d; memcpy(&d,image+k+1,4);
        const int64_t t=k+5+d;
        if (t<0 || (uint64_t)t+0x20>image_size) continue;
        if (!memcmp(image+k-7,"\x48\x81\xc7\x50\x0d\x00\x00",7) || cf_has(image+t,0x20)) unlock_t=t;
    }
    if (lock_t<0 || unlock_t<0) { printf("Job counters: freed at once (the manager lock +0xd50 not found at the completion)\n"); return 0; }
    /* The taken job's completion in the worker loop's frame, as the completion reads it right before its lock xadd:
     * 1.02 mov rdi,[rbp+d8] (rbp frame), 1.00 mov rbx,[rsp+d32] (rsp frame). The take: the one call of that same unlock
     * in the worker loop that is followed (within 0x70 bytes) by the test of the taken job's entry (test r15,r15 or
     * test r14,r14; je): the unlock right after the take. */
    /* The load's destination must be the xadd's base register (modrm reg against rm; the xadd is [base+0x20], disp8).
     * In all six releases every path from a store of that frame slot to the completion passes the take, so the value
     * the take publishes is the one the completion lowers (review 2026-11-27 B4, checked on the game code). */
    int frame_rbp=-1, load_reg=-1;
    if (xa>=4 && image[xa-4]==0x48 && image[xa-3]==0x8b && image[xa-2]==0x7d) {
        frame_rbp=1; cf_done_off=(int8_t)image[xa-1]; load_reg=(image[xa-2]>>3)&7;
    } else for (int64_t k=xa-0x40;k<xa;++k)
        if (k>=0 && !memcmp(image+k,"\x48\x8b\x9c\x24",4)) { int32_t d; memcpy(&d,image+k+4,4); frame_rbp=0; cf_done_off=d; load_reg=(image[k+2]>>3)&7; }
    if (frame_rbp>=0 && ((image[xa+4]>>6)!=1 || (image[xa+4]&7)!=load_reg || (image[xa+1]&1))) {
        printf("Job counters: freed at once (the completion's xadd does not lower the counter loaded from the frame)\n");
        return 0;
    }
    int64_t take=-1; int ntake=0;
    for (int64_t k=comp-0x2000;k<comp;++k) {
        if (k<0 || image[k]!=0xe8) continue;
        int32_t d; memcpy(&d,image+k+1,4);
        if (k+5+d!=unlock_t) continue;
        for (int j=0;j<0x70;++j) {
            const unsigned char *x=image+k+5+j;
            if (x[0]==0x4d && x[1]==0x85 && (x[2]==0xff || x[2]==0xf6) && x[3]==0x0f && x[4]==0x84) { take=k; ++ntake; break; }
        }
    }
    if (frame_rbp<0 || ntake!=1) { printf("Job counters: freed at once (the take: %d sites, frame %s)\n",ntake,frame_rbp<0 ? "not found" : "found"); return 0; }
    unsigned char *t=near_image_memory(96);
    if (!t) { printf("Job counters: freed at once (no thunk memory)\n"); return 0; }
    {   /* the take: pass the frame (1.02 rbp, 1.00 the caller's rsp) and go to cf_take_hook */
        unsigned char *k=t+64; int n=0;
        if (frame_rbp) { k[n++]=0x48; k[n++]=0x89; k[n++]=0xee; }                       /* mov rsi, rbp */
        else { k[n++]=0x48; k[n++]=0x8d; k[n++]=0x74; k[n++]=0x24; k[n++]=0x08; }        /* lea rsi, [rsp+8] */
        const uintptr_t h=(uintptr_t)cf_take_hook;
        k[n++]=0x48; k[n++]=0xb8; memcpy(k+n,&h,8); n+=8; k[n++]=0xff; k[n++]=0xe0;      /* movabs rax, cf_take_hook; jmp rax */
    }
    const uintptr_t h1=(uintptr_t)cf_free_hook, h2=(uintptr_t)cf_wait_free_hook, h3=(uintptr_t)cf_alloc_hook, h4=(uintptr_t)cf_runjobs_pool_hook;
    /* AllocateCounter: the function that stamps a new counter's +0x18 with rdtsc (rdtsc; shl rdx,0x20; or rdx,rax;
     * mov [rbx+0x18],rdx), within 0x180 bytes of its push rbp; mov rbp,rsp; exactly one. */
    int64_t al=-1; int nal=0;
    for (uint64_t i=0x180;i+13<=image_size;++i) {
        if (memcmp(image+i,"\x0f\x31\x48\xc1\xe2\x20\x48\x09\xc2\x48\x89\x53\x18",13)) continue;
        int64_t p=-1;
        for (int64_t k=(int64_t)i-4;k>(int64_t)i-0x180;--k) if (!memcmp(image+k,"\x55\x48\x89\xe5",4)) { p=k; break; }
        if (p>=0 && p!=al) { al=p; ++nal; }
    }
    if (nal!=1) { printf("Job counters: freed at once (%d counter allocators found, 1 expected)\n",nal); return 0; }
    cf_alloc_fn=(uint64_t)(uintptr_t)(image+al);
    /* the pool's slot allocator: the calls right after add rdi,0xae0 (manager+0xae0 = the pool), all to one function:
     * one inside AllocateCounter, the others RunJobs' inlined allocation (re-pointed) */
    int64_t pool_fn=-1, rj_site[4]; int nrj=0, npool=0, pool_bad=0;
    for (uint64_t i=7;i+5<=image_size;++i) {
        if (image[i]!=0xe8 || memcmp(image+i-7,"\x48\x81\xc7\xe0\x0a\x00\x00",7)) continue;
        int32_t d; memcpy(&d,image+i+1,4);
        const int64_t t=(int64_t)i+5+d;
        if (pool_fn>=0 && t!=pool_fn) { pool_bad=1; break; }
        pool_fn=t; ++npool;
        if ((int64_t)i>=al && (int64_t)i<al+0x180) continue;
        if (nrj<4) rj_site[nrj]=(int64_t)i;
        ++nrj;
    }
    if (pool_bad || pool_fn<0 || npool!=nrj+1 || nrj<1 || nrj>4) {
        printf("Job counters: freed at once (pool allocator calls: %d, RunJobs sites %d%s)\n",npool,nrj,pool_bad ? ", several targets" : "");
        return 0;
    }
    /* The pool layout cf_flush's own steps use (review 2026-11-27 A3), as FreeCounter's own code has it within 0x200
     * bytes: the pool at manager+0xae0 (lea), the slots' base at +0xc00 (= pool+0x120; mov), the slot index by sar 7
     * (0x80-byte slots), the pool's spin lock taken with lock cmpxchg. */
    {
        const unsigned char *f=image+fr;
        int lea=0, base=0, sar=0, spin=0;
        for (int i=0;i+8<=0x200 && (uint64_t)fr+0x200<=image_size;++i) {
            for (int k=2;k<=3;++k) {
                if (f[i]==0x8d && !memcmp(f+i+k,"\xe0\x0a\x00\x00",4)) lea=1;
                if (f[i]==0x8b && !memcmp(f+i+k,"\x00\x0c\x00\x00",4)) base=1;
            }
            if ((f[i]==0x48 || f[i]==0x49) && f[i+1]==0xc1 && (f[i+2]&0xf8)==0xf8 && f[i+3]==7) sar=1;
            if (f[i]==0xf0 && (f[i+1]&0xf0)==0x40 && f[i+2]==0x0f && f[i+3]==0xb1) spin=1;
        }
        if (!lea || !base || !sar || !spin) {
            printf("Job counters: freed at once (FreeCounter's pool layout not confirmed: pool %d, slots %d, stride %d, spin lock %d)\n",
                   lea,base,sar,spin);
            return 0;
        }
    }
    /* Each RunJobs site holds the pool lock +0xc10 (cf_flush frees by the pool's own steps there): the nearest call
     * before it of AllocateCounter's own pool lock or unlock (the calls around its pool allocation) is the lock, and
     * the nearest after it the unlock. */
    {
        int64_t ap=-1, plock=-1, punlock=-1;
        for (int64_t i=al;i<al+0x180 && ap<0;++i)
            if (image[i]==0xe8 && i>=7 && !memcmp(image+i-7,"\x48\x81\xc7\xe0\x0a\x00\x00",7)) ap=i;
        for (int64_t k=ap-1;ap>0 && k>ap-0x100 && plock<0;--k)
            if (image[k]==0xe8) { int32_t d; memcpy(&d,image+k+1,4); plock=k+5+d; }
        for (int64_t k=ap+5;ap>0 && k<ap+0x100 && punlock<0;++k)
            if (image[k]==0xe8) { int32_t d; memcpy(&d,image+k+1,4); punlock=k+5+d; }
        for (int r=0;r<nrj;++r) {
            int64_t before=-1, after=-1;
            for (int64_t k=rj_site[r]-1;k>rj_site[r]-0x200 && k>=0 && before<0;--k)
                if (image[k]==0xe8) { int32_t d; memcpy(&d,image+k+1,4); if (k+5+d==plock || k+5+d==punlock) before=k+5+d; }
            for (int64_t k=rj_site[r]+5;k<rj_site[r]+0x200 && (uint64_t)k+5<=image_size && after<0;++k)
                if (image[k]==0xe8) { int32_t d; memcpy(&d,image+k+1,4); if (k+5+d==plock || k+5+d==punlock) after=k+5+d; }
            if (plock<0 || punlock<0 || plock==punlock || before!=plock || after!=punlock) {
                printf("Job counters: freed at once (RunJobs' pool allocation at %#" PRIx64 " not inside the pool lock)\n",(uint64_t)rj_site[r]);
                return 0;
            }
        }
    }
    /* The call sites of FreeCounter, WaitForCounterAndFree and AllocateCounter (call or jmp rel32): only in executable
     * segments, and each must be an instruction start (review 2026-11-27 A4: a chance e8/e9 + rel32 in data or
     * inside another instruction would be rewritten). Collected first: one that is not refuses the whole deferral. */
    uint64_t *site_at=NULL; unsigned char *site_which=NULL; size_t nsites=0, site_cap=0; int skipped=0;
    for (uint64_t i=0;i+5<=image_size;++i) {
        if (image[i]!=0xe8 && image[i]!=0xe9) continue;
        int32_t d; memcpy(&d,image+i+1,4);
        const int64_t to=(int64_t)i+5+d;
        const int which=to==fr ? 0 : to==wfr ? 1 : to==al ? 2 : -1;
        if (which<0) continue;
        const int kind=cf_site_kind(i,segments,ns);
        if (kind<0) { ++skipped; continue; }
        if (!kind) {
            printf("Job counters: freed at once (a call of a counter function at %#" PRIx64 " is not an instruction start)\n",i);
            free(site_at); free(site_which); return 0;
        }
        if (nsites==site_cap) {
            site_cap=site_cap ? site_cap*2 : 256;
            uint64_t *a=realloc(site_at,site_cap*sizeof(*a));
            if (a) site_at=a;
            unsigned char *w=a ? realloc(site_which,site_cap) : NULL;
            if (!a || !w) { printf("Job counters: freed at once (out of memory)\n"); free(site_at); free(site_which); return 0; }
            site_which=w;
        }
        site_at[nsites]=i; site_which[nsites++]=(unsigned char)which;
    }
    cf_pool_alloc_fn=(uint64_t)(uintptr_t)(image+pool_fn);
    t[0]=0x48; t[1]=0xb8; memcpy(t+2,&h1,8); t[10]=0xff; t[11]=0xe0;          /* movabs rax, cf_free_hook; jmp rax */
    t[16]=0x48; t[17]=0xb8; memcpy(t+18,&h2,8); t[26]=0xff; t[27]=0xe0;       /* movabs rax, cf_wait_free_hook; jmp rax */
    t[32]=0x48; t[33]=0xb8; memcpy(t+34,&h3,8); t[42]=0xff; t[43]=0xe0;       /* movabs rax, cf_alloc_hook; jmp rax */
    t[48]=0x48; t[49]=0xb8; memcpy(t+50,&h4,8); t[58]=0xff; t[59]=0xe0;       /* movabs rax, cf_runjobs_pool_hook; jmp rax */
    for (int k=0;k<nrj;++k) {
        const int32_t nd=(int32_t)((int64_t)(uintptr_t)(t+48)-(int64_t)(uintptr_t)(image+rj_site[k]+5));
        memcpy(image+rj_site[k]+1,&nd,4);
    }
    cf_free_fn=(uint64_t)(uintptr_t)(image+fr);
    cf_wait_fn=(uint64_t)(uintptr_t)(image+wait);
    cf_completion_ret=(uint64_t)(uintptr_t)(image+comp+5);
    cf_lock_fn=(uintptr_t)(image+lock_t); cf_unlock_fn=(uintptr_t)(image+unlock_t);
    int sites[3]={0,0,0};
    for (size_t n=0;n<nsites;++n) {
        const uint64_t i=site_at[n]; const int which=site_which[n];
        const int32_t nd=(int32_t)((int64_t)(uintptr_t)(t+16*which)-(int64_t)(uintptr_t)(image+i+5));
        memcpy(image+i+1,&nd,4);
        ++sites[which];
    }
    free(site_at); free(site_which);
    if (skipped) printf("Job counters: %d byte matches of a counter call outside the code left as they are\n",skipped);
    {
        const int32_t nd=(int32_t)((int64_t)(uintptr_t)(t+64)-(int64_t)(uintptr_t)(image+take+5));
        memcpy(image+take+1,&nd,4);
    }
    cf_on=1;
    printf("Job counters: the take at %#" PRIx64 " publishes the taken job's completion (frame %s%+lld)\n",(uint64_t)take,
           frame_rbp ? "rbp" : "rsp",(long long)cf_done_off);
    printf("Job counters: freed once no job can still lower them (FreeCounter %#" PRIx64 " %d sites, WaitForCounterAndFree %#"
           PRIx64 " %d sites, AllocateCounter %#" PRIx64 " %d sites, RunJobs' pool allocation %d sites, completion release %#" PRIx64
           "; BB_COUNTER_FREE=0: off)\n",(uint64_t)fr,sites[0],(uint64_t)wfr,sites[1],(uint64_t)al,sites[2],nrj,(uint64_t)comp);
    return 1;
}
/* The job system's counter wait (corelib job scheduling: until [counter+0x20] == or <= a target):
 * a job worker that finds the counter not there yet suspends its job (SuspendJob) and retries when
 * the job runs again, which may be on another worker; other threads sleep 1 ms and retry in place.
 * On the PS4 each worker owns a core and the counter is there in time. With 4 cores the jobs it
 * waits for lag: U2's water Draw waits with a render command context open, resumed on another
 * worker and failed
 * "m_workerThreadIndex == GetCurrentWorkerThreadIndex()" (End) and "cmdBuf.m_bInUse == false"
 * (Begin, on the worker it left) within 1-7 deaths of a 4-core death loop. A worker with a render
 * context open (the Begin/End hooks above) now first retries in place (SwitchToThread, then 1 ms
 * sleeps, up to BB_JOB_LOCK_WAIT_MS, default 250; 0: off) and suspends its job only after that, as
 * before (the jobs it waits for still get a free worker); other workers suspend at once. The
 * counter is read again on every try. */
static uint64_t job_lock_try;
static unsigned job_lock_wait_ms=250;
static volatile long job_lock_fallbacks;
static ABI int job_lock_wait(uint64_t counter, uint64_t a, uint32_t b) {
    typedef int (ABI *Try)(uint64_t, uint64_t, uint32_t);
    const Try try_value=(Try)(uintptr_t)job_lock_try;
    const volatile uint64_t *value=(const volatile uint64_t *)(uintptr_t)(counter+0x20);
#define try_lock(c,x,y) try_value(*value,(x),(y))
    /* Without a render context open the job may move: suspend at once, as the game does (waiting
     * in place for every taken lock starved the job system: 3.6 fps loading with 4 cores; on Linux,
     * where this check was missing until 2026-11-30, ~3 fps in play on 8 cores: every worker slept
     * in place while the main thread polled for their counters). */
    if (!runtime_ndgi_open) return 0;
    for (unsigned i=0;i<16;++i) {
        if (try_lock(counter,a,b)&0xff) return 1;
#ifdef _WIN32
        SwitchToThread();
#else
        sched_yield();
#endif
    }
    for (unsigned ms=0;ms<job_lock_wait_ms;++ms) {
        if (try_lock(counter,a,b)&0xff) return 1;
#ifdef _WIN32
        Sleep(1);
#else
        { struct timespec nap={0,1000000}; nanosleep(&nap,NULL); }
#endif
    }
    if (try_lock(counter,a,b)&0xff) return 1;
    const long n=__atomic_add_fetch(&job_lock_fallbacks,1,__ATOMIC_RELAXED);
    if (n<=20) printf("Job wait: a worker with a render context open waited %u ms in vain, its job suspends (%ld)\n",
                      job_lock_wait_ms,n);
    return 0;
#undef try_lock
}
/* US 1.02 (CUSA02320, as CUSA02344), all three games: the try is inlined (counter r15, target r14,
 * mode ebx) and the worker check is in al:
 *   mov rcx,[r15+0x20]; cmp ebx,1; jne; cmp rcx,r14; setle cl; jmp; test ebx,ebx; jne; cmp rcx,r14;
 *   sete cl; test cl,cl; jne done; test al,al; je not_a_worker; nop10; (suspend loop:) mov rdi,r15;
 *   mov rsi,r14; mov edx,ebx; call SuspendJob
 * The game keeps an uncalled copy of the try function, which job_lock_wait calls. */
static void patch_job_lock_wait_us(uint64_t image_size) {
    const int64_t at=find_masked("498b4f20 83fb01 75?? 4c39f1 0f9ec1 eb?? 85db 75?? 4c39f1 0f94c1 84c9 75?? 84c0 74?? "
                                 "662e0f1f840000000000 4c89ff 4c89f6 89da e8????????",image_size);
    const int64_t try_at=find_masked("83fa01 7507 4839f7 0f9ec0 c3 85d2 7507 4839f7 0f94c0 c3",image_size);
    if (at<0 || try_at<0) { printf("Job wait: pattern not found, not patched\n"); return; }
    unsigned char *p=image+at;
    job_lock_try=(uint64_t)(uintptr_t)(image+try_at);
    const uint64_t done=(uint64_t)(uintptr_t)(p+31+(int8_t)p[30]);
    const uint64_t not_worker=(uint64_t)(uintptr_t)(p+35+(int8_t)p[34]);
    const uint64_t suspend_loop=(uint64_t)(uintptr_t)(p+45);
    unsigned char *t=near_image_memory(4096);
    if (!t) { printf("Job wait: no thunk memory, not patched\n"); return; }
    size_t k=0;
    const uintptr_t host=(uintptr_t)job_lock_wait;
    t[k++]=0x84; t[k++]=0xc0; t[k++]=0x75; t[k++]=0x0e;                                   /* test al,al; jnz worker */
    t[k++]=0xff; t[k++]=0x25; memset(t+k,0,4); k+=4; memcpy(t+k,&not_worker,8); k+=8;    /* jmp [rip]: not a worker */
    static const unsigned char args[]={0x4c,0x89,0xff,0x4c,0x89,0xf6,0x89,0xda};        /* rdi=r15 (the counter), rsi=r14, edx=ebx */
    memcpy(t+k,args,sizeof(args)); k+=sizeof(args);
    t[k++]=0x48; t[k++]=0xb8; memcpy(t+k,&host,8); k+=8;   /* movabs rax, job_lock_wait */
    t[k++]=0xff; t[k++]=0xd0;                              /* call rax (rsp aligned as at the original call) */
    t[k++]=0x84; t[k++]=0xc0;                              /* test al,al */
    t[k++]=0x74; t[k++]=0x0e;                              /* jz suspend */
    t[k++]=0xff; t[k++]=0x25; memset(t+k,0,4); k+=4; memcpy(t+k,&done,8); k+=8;          /* jmp [rip]: there */
    t[k++]=0xff; t[k++]=0x25; memset(t+k,0,4); k+=4; memcpy(t+k,&suspend_loop,8); k+=8;  /* jmp [rip]: suspend as before */
    const int32_t to=(int32_t)((int64_t)(uintptr_t)t-(int64_t)(uintptr_t)(p+31+5));
    p[31]=0xe9; memcpy(p+32,&to,4);                        /* replaces test al,al; je */
    memset(p+36,0x90,9);
    printf("Job wait: workers with a render context open wait for a job counter in place for up to %u ms before suspending their job (0x%" PRIx64 ", US)\n",
           job_lock_wait_ms,(uint64_t)at);
}
static void patch_job_lock_wait(uint64_t image_size) {
    const char *env=getenv("BB_JOB_LOCK_WAIT_MS");
    if (env) job_lock_wait_ms=(unsigned)strtoul(env,NULL,10);
    if (!job_lock_wait_ms) { printf("Job wait: BB_JOB_LOCK_WAIT_MS=0, workers suspend at once\n"); return; }
    /* mov rdi,[rbx+0x20]; mov rsi,r15; mov edx,r14d; call try; test al,al; jne done;
     * test r12b,r12b; je not_a_worker; nop5; (suspend loop:) mov rdi,rbx; mov rsi,r15; mov edx,r14d; call SuspendJob */
    const int64_t at=find_masked("488b7b20 4c89fe 4489f2 e8???????? 84c0 75?? 4584e4 74?? 0f1f440000 4889df 4c89fe 4489f2 e8????????",
                                 image_size);
    if (at==-1) { patch_job_lock_wait_us(image_size); return; }
    if (at<0) { printf("Job wait: %s\n",at==-2 ? "pattern not unique, not patched" : "pattern not found, not patched"); return; }
    unsigned char *p=image+at;
    int32_t rel; memcpy(&rel,p+11,4);
    job_lock_try=(uint64_t)(uintptr_t)(p+15+rel);
    const uint64_t done=(uint64_t)(uintptr_t)(p+19+(int8_t)p[18]);
    const uint64_t not_worker=(uint64_t)(uintptr_t)(p+24+(int8_t)p[23]);
    const uint64_t suspend_loop=(uint64_t)(uintptr_t)(p+29);
    unsigned char *t=near_image_memory(4096);
    if (!t) { printf("Job wait: no thunk memory, not patched\n"); return; }
    size_t k=0;
    const uintptr_t host=(uintptr_t)job_lock_wait;
    static const unsigned char test_r12b[]={0x45,0x84,0xe4,0x75,0x0e};      /* test r12b,r12b; jnz worker */
    memcpy(t+k,test_r12b,sizeof(test_r12b)); k+=sizeof(test_r12b);
    t[k++]=0xff; t[k++]=0x25; memset(t+k,0,4); k+=4; memcpy(t+k,&not_worker,8); k+=8;  /* jmp [rip]: not a worker */
    /* worker: */
    static const unsigned char args[]={0x48,0x89,0xdf,0x90,0x4c,0x89,0xfe,0x44,0x89,0xf2}; /* rdi=rbx (the counter), rsi=r15, edx=r14d */
    memcpy(t+k,args,sizeof(args)); k+=sizeof(args);
    t[k++]=0x48; t[k++]=0xb8; memcpy(t+k,&host,8); k+=8;   /* movabs rax, job_lock_wait */
    t[k++]=0xff; t[k++]=0xd0;                              /* call rax (rsp aligned as at the original calls) */
    t[k++]=0x84; t[k++]=0xc0;                              /* test al,al */
    t[k++]=0x74; t[k++]=0x0e;                              /* jz suspend */
    t[k++]=0xff; t[k++]=0x25; memset(t+k,0,4); k+=4; memcpy(t+k,&done,8); k+=8;          /* jmp [rip]: acquired */
    t[k++]=0xff; t[k++]=0x25; memset(t+k,0,4); k+=4; memcpy(t+k,&suspend_loop,8); k+=8;  /* jmp [rip]: suspend as before */
    const int32_t to=(int32_t)((int64_t)(uintptr_t)t-(int64_t)(uintptr_t)(p+19+5));
    p[19]=0xe9; memcpy(p+20,&to,4);                        /* replaces test r12b,r12b; je */
    printf("Job wait: workers with a render context open wait for a job counter in place for up to %u ms before suspending their job (0x%" PRIx64 ")\n",
           job_lock_wait_ms,(uint64_t)at);
}
/* The shader resource binding loop (U1 0x63e260) calls a handler per bound input through a
 * pointer-to-member table indexed by the input's type; only a few types have handlers and the rest
 * are null. An input of an unhandled type (a zeroed entry) called address 0 and stopped the game in
 * the jungle chapters. The call now skips a null handler. Same code in all three games:
 *   test cl,1; je +8; mov rdx,[rdi]; mov rcx,[rcx+rdx-1]; movzx esi,byte [rax+2]; <set rdx>; call rcx
 * where <set rdx> is `mov rdx, r15` (1.02, 3 bytes) or `lea rdx,[rbp-0x60]` (1.00, 4 bytes).
 * By soni424, with drakolordx7's 1.00 variant (their community fork, cbeb43e6 + 9e2ab8fd). */
static void patch_null_binding_handler(uint64_t image_size);
/* BB_DEV_MENU=1 (experiment, Uncharted 3 EU 1.02): the debug camera manager (Manual Camera, ...) is created at start
 * only when a check at guest offset 0x160527 says a heap (0x152b310, apparently the debug memory pool) exists, which
 * retail lacks: the je at 0x16052e that skips it is removed. Its menu items are attached to a "Camera..." item the
 * retail Dev Menu does not have: the name looked up at 0x12c22b is pointed at "Player Menu..." (0xf60afe), an item
 * the root has and leaves empty. */
static void patch_dev_menu_camera(uint64_t image_size) {
    const char *env = getenv("BB_DEV_MENU");
    if (!env || env[0] != '1' || image_size < 0x1000000) return;
    static const unsigned char skip_je[] = {0x74, 0x2c};                               /* je 0x16055c */
    static const unsigned char camera_name[] = {0x48, 0x8d, 0x35, 0x5b, 0x0f, 0xe3, 0x00}; /* lea rsi, "Camera..." */
    if (memcmp(image + 0x16052e, skip_je, sizeof(skip_je)) || memcmp(image + 0x12c22b, camera_name, sizeof(camera_name)) ||
        memcmp(image + 0xf5d18d, "Camera...", 10) || memcmp(image + 0xf60afe, "Player Menu...", 15)) {
        printf("Dev menu: camera items not patched (not Uncharted 3 EU 1.02)\n");
        return;
    }
    /* It allocates in memory context 8 (the debug pool, absent in retail: a null pool at the first allocation);
     * the menus' own context 0x13 (the Debug DMENU pool, as the menu builder at 0x160046 uses) instead, at the
     * three context switches on its path (mov dword [rbp-..], 8). */
    static const unsigned int context_imm[] = {0x160536, 0x12be5c, 0x12c1e4};
    for (unsigned i = 0; i < 3; ++i) {
        if (memcmp(image + context_imm[i], "\x08\x00\x00\x00", 4)) {
            printf("Dev menu: camera items not patched (context switch %#x differs)\n", context_imm[i]);
            return;
        }
    }
    for (unsigned i = 0; i < 3; ++i) image[context_imm[i]] = 0x13;
    image[0x16052e] = 0x66; /* 2-byte nop: the camera manager is always created */
    image[0x16052f] = 0x90;
    const int32_t disp = (int32_t)(0xf60afe - (0x12c22b + 7));
    memcpy(image + 0x12c22b + 3, &disp, 4);
    printf("Dev menu: debug camera manager created (menu memory), its items under Player Menu...\n");
}
static void patch_null_binding_handler(uint64_t image_size) {
    static const unsigned char head[]={0xf6,0xc1,0x01,0x74,0x08,0x48,0x8b,0x17,0x48,0x8b,0x4c,0x11,0xff,
                                       0x0f,0xb6,0x70,0x02};      /* 17 bytes, common to both */
    struct Variant { unsigned char tail[6]; unsigned tail_len; unsigned char guard[16]; unsigned guard_len; };
    static const struct Variant variants[]={
        /* 1.02: mov rdx, r15; call rcx -> call thunk (thunk: mov rdx, r15; test rcx, rcx; je ret;
         * jmp rcx (returns to the game's call site); ret) */
        {{0x4c,0x89,0xfa,0xff,0xd1},5,{0x4c,0x89,0xfa,0x48,0x85,0xc9,0x74,0x02,0xff,0xe1,0xc3},11},
        /* 1.00: lea rdx,[rbp-0x60]; call rcx -> call thunk + nop */
        {{0x48,0x8d,0x55,0xa0,0xff,0xd1},6,{0x48,0x8d,0x55,0xa0,0x48,0x85,0xc9,0x74,0x02,0xff,0xe1,0xc3},12},
    };
    unsigned char *thunk=NULL;
    int patched=0;
    for (uint64_t at=0;at+sizeof(head)+6<=image_size;++at) {
        if (image[at]!=0xf6 || memcmp(image+at,head,sizeof(head))) continue;
        for (size_t v=0;v<sizeof(variants)/sizeof(variants[0]);++v) {
            const struct Variant *var=&variants[v];
            if (memcmp(image+at+sizeof(head),var->tail,var->tail_len)) continue;
            if (!thunk && !(thunk=near_image_memory(4096))) { printf("Shader bindings: no thunk memory\n"); return; }
            if (16*(patched+1)>4096) return;
            unsigned char *t=thunk+16*patched, *f=image+at+sizeof(head);
            memcpy(t,var->guard,var->guard_len);
            int32_t to=(int32_t)((int64_t)(uintptr_t)t-(int64_t)(uintptr_t)(f+5));
            f[0]=0xe8; memcpy(f+1,&to,4);                        /* call thunk */
            if (var->tail_len>5) f[5]=0x90;
            printf("Shader bindings: null handler guard at %#" PRIx64 "\n",(uint64_t)(f-image));
            ++patched;
            break;
        }
    }
    if (!patched) printf("Shader bindings: null handler call site not found\n");
}
/* U2 chapter 21 (convoy), issue #638: assertion IsFinite(m_targetSpeed_mps) in SetTargetSpeed_mps
 * (game/vehicle/rail-vehicle.cpp:1941). The convoy's rail controller divides the change of its
 * distance error by the gameplay clock's frame time in whole 1/300 s ticks ([clocks+0x90],
 * kGameplayClock), which the clock rounds down and carries over. A frame shorter than one tick
 * gets 0 ticks while its time in seconds is not 0 (the controller only skips frames whose time is
 * 0): x/0, an infinite or NaN speed. On PS4 a frame is 5 ticks (60 FPS); at 120 FPS it is 2.5 and
 * at 240 FPS 1.25, so a short frame now reaches 0. The tick count the controller reads is taken as
 * at least 1 (the 15 bytes of lea rax, clocks; vcvtsi2ss xmmN, xmm0, [rax+0x90]):
 *   mov eax, [rip+clocks+0x90]; cmp eax, 1; adc al, 0; vcvtsi2ss xmmN, xmm0, eax
 * Builds 102 (US and EU, 0xa8e732) and 100 (0x45d9d2). BB_CONVOY_TICKS=0: off. */
static void patch_u2_convoy_ticks(uint64_t image_size) {
    static const struct { const char *pattern; unsigned char modrm; } sites[]={
        {"488d05???????? c5fa2a8890000000 c5f2590d???????? c4c17a105f40 c4c17a10574c",0xc8}, /* 102: xmm1 */
        {"488d05???????? c5fa2a8090000000 c4c17a10542440 c4c17a104c244c",0xc0},             /* 100: xmm0 */
    };
    const char *env=getenv("BB_CONVOY_TICKS");
    if (env && env[0]=='0') return;
    for (size_t i=0;i<sizeof(sites)/sizeof(*sites);++i) {
        const int64_t at=find_masked(sites[i].pattern,image_size);
        if (at==-2) { printf("Convoy ticks: pattern not unique, not patched\n"); return; }
        if (at<0) continue;
        unsigned char *p=image+at;
        int32_t lea; memcpy(&lea,p+3,4);
        const int64_t field=at+7+lea+0x90;                 /* the clock's tick count, image offset */
        const int32_t disp=(int32_t)(field-(at+6));
        unsigned char code[15]={0x8b,0x05,0,0,0,0, 0x83,0xf8,0x01, 0x14,0x00, 0xc5,0xfa,0x2a,sites[i].modrm};
        memcpy(code+2,&disp,4);
        memcpy(p,code,sizeof(code));
        printf("Convoy ticks: the convoy's speed controller counts at least one tick per frame (%#" PRIx64 ")\n",(uint64_t)at);
        return;
    }
}
/* U2 chapter 21 (convoy): Elena's truck sinks 2-4 m into the snow for ~0.5 s after a bump. The bump
 * plays an animation on the truck by adding a node to its animation blend (US 0x399700, EU 0x102330:
 * node, anim, params). Adding a node copies the params' bool at +0x11 into bit 2 of the previous
 * node's flags as (flag << 2). The play-animation call the convoy uses (US 0xa21b20) never writes
 * that bool: it is whatever was on the stack. With 0x64 there, 0x64 << 2 = 0x90 also sets bit 4 of
 * the previous node, "the reference frame follows the object", so the rail animation that keeps the
 * truck on its rail now takes the truck's own last position as its base each frame and the bump's
 * offsets pile up (traced: flags 0xc8 -> 0xd8 at each sink, 0x64 at +0x11 each time). PS4 stack
 * contents differ (the PS4 version does not sink). Only bit 0 of the bool is used:
 *   and cl, 1; shl cl, 2; and byte [rax+0x80], 0xfb; or [rax+0x80], cl; nop  (same 20 bytes)
 * Builds 102 US and EU. BB_CONVOY_SINK=0: off. */
static void patch_u2_convoy_sink(uint64_t image_size) {
    const char *env=getenv("BB_CONVOY_SINK");
    if (env && env[0]=='0') return;
    /* (mov cl, [r+0x11];) mov dl, [rax+0x80]; shl cl, 2; and dl, 0xfb; or dl, cl; mov [rax+0x80], dl */
    const int64_t at=find_masked("11 8a9080000000 c0e102 80e2fb 08ca 889080000000",image_size);
    if (at==-2) { printf("Convoy sink: pattern not unique, not patched\n"); return; }
    if (at<0) return;
    static const unsigned char code[20]={0x80,0xe1,0x01, 0xc0,0xe1,0x02, 0x80,0xa0,0x80,0x00,0x00,0x00,0xfb,
                                         0x08,0x88,0x80,0x00,0x00,0x00, 0x90};
    memcpy(image+at+1,code,sizeof(code));
    printf("Convoy sink: animation node flag uses only bit 0 of its bool (%#" PRIx64 ")\n",(uint64_t)at+1);
}
/* Package loads that wait a whole second (U1/U2 boot: particle.pak, hud.pak ~3-4 s each). The package
 * manager's blocking load (package-mgr.cpp; the loop that ends with ReleaseLoadedVramPages) repeats
 * sceKernelUsleep(1000); the VRAM manager's update (it moves at most 5 MB, three 2 MB pages, per call);
 * ConsumeData(time slice 1.0 s); release the pages the update finished. ConsumeData returns early when it
 * waits for file data, but once all of the package's data is read and pages still wait for the VRAM
 * manager, it polls until the slice is over: only the caller's next update frees them. On the PS4 the
 * disc/HDD reads take longer than the updates, so few pages queue up and the slice rarely runs out; here
 * the whole file is read in a few ms, 10-20 pages queue, and every three of them cost a full second
 * (traced: U2 hud.pak, 3 pages per 1.0 s step, ~4 s). The slice the loop passes becomes one PS4 frame
 * (1/60 s): the same loop, the same order of work; it only gets back to the update sooner. The game's
 * per-frame package streaming already calls ConsumeData with short slices. Found by its code (all six
 * releases): the float load right before the ConsumeData call that precedes the "ReleaseLoadedVramPages"
 * assertion, loading 1.0f. BB_LOAD_SLICE_MS=<ms> (diagnosis) other value, 0: off. */
static void patch_package_load_slice(uint64_t image_size) {
    const char *env=getenv("BB_LOAD_SLICE_MS");
    const float slice=env ? (float)atof(env)/1000.0f : 1.0f/60.0f;
    if (env && !(slice>0.0f)) return;
    static const char name[]="ReleaseLoadedVramPages";
    int64_t text=-1;
    for (uint64_t i=0;i+sizeof(name)<=image_size;++i)
        if (image[i]=='R' && !memcmp(image+i,name,sizeof(name))) { text=(int64_t)i; break; }
    if (text<0) return; /* not a Naughty Dog engine game */
    int64_t site=-1; int sites=0;
    for (uint64_t i=0;i+7<=image_size;++i) {
        /* lea r64, [rip+disp32] to the name */
        if ((image[i]!=0x48 && image[i]!=0x4c) || image[i+1]!=0x8d || (image[i+2]&0xc7)!=0x05) continue;
        int32_t disp; memcpy(&disp,image+i+3,4);
        if ((int64_t)i+7+disp!=text) continue;
        /* vmovss xmm0, [rip+disp32]; call rel32 within 0x180 bytes before it, the float 1.0 */
        for (uint64_t o=i>0x180 ? i-0x180 : 0;o+13<=i;++o) {
            if (image[o]!=0xc5 || image[o+1]!=0xfa || image[o+2]!=0x10 || image[o+3]!=0x05 || image[o+8]!=0xe8) continue;
            int32_t d; memcpy(&d,image+o+4,4);
            const int64_t t=(int64_t)o+8+d;
            float v; if (t<0 || (uint64_t)t+4>image_size) continue;
            memcpy(&v,image+t,4);
            if (v!=1.0f) continue;
            if (site!=(int64_t)o) { site=(int64_t)o; ++sites; }
        }
    }
    if (sites!=1) { printf("Package loads: blocking-load time slice %s, not patched\n",sites ? "not unique" : "not found"); return; }
    float *value=(float *)near_image_memory(64);
    if (!value) { printf("Package loads: no memory near the image, not patched\n"); return; }
    *value=slice;
    const int64_t rel=(int64_t)(uintptr_t)value-(int64_t)(uintptr_t)(image+site+8);
    if (rel!=(int32_t)rel) { printf("Package loads: slice out of reach, not patched\n"); return; }
    const int32_t disp=(int32_t)rel;
    memcpy(image+site+4,&disp,4);
    printf("Package loads: blocking-load time slice 1 s -> %.1f ms (%#" PRIx64 ")\n",slice*1000.0f,(uint64_t)site);
}
/* Restarts the game (the in-game menu's "Apply and restart", loading another save): the process ends with
 * RUNTIME_RESTART_EXIT and run.py, which waits for it, starts the game again with the options as bbport.ini has them
 * now. The launcher's pipe and job stay those of run.py. */
#define RUNTIME_RESTART_EXIT 102
void runtime_restart(void) {
    fflush(NULL);
    runtime_savedata_finish_for_exit(); /* a save being written finishes first (runtime_savedata.c) */
#ifdef _WIN32
    puts("Runtime: restarting through run.py");
    fflush(NULL);
    if (gpu_enabled) bbgpu_release_presents(); /* even presents: else the process never ends */
    runtime_output_flush();
    TerminateProcess(GetCurrentProcess(),RUNTIME_RESTART_EXIT);
#else
    /* Linux (2026-11-30): as on Windows. It used to exec "bash run.sh", which the Linux package does not ship
     * (play.sh starts run.py): "Apply and restart" and loading another save from the menu ended the game. */
    puts("Runtime: restarting through run.py");
    fflush(NULL);
    if (gpu_enabled) bbgpu_release_presents(); /* even presents: else the process never ends */
    runtime_output_flush();
    _exit(RUNTIME_RESTART_EXIT);
#endif
}

#ifdef _WIN32
/* BB_ISA_STATS=1: the most executed rewritten sites every 30 seconds (how much the rewrite costs). */
static DWORD WINAPI isa_stats_thread(void *unused) {
    (void)unused;
    for (;;) { Sleep(30000); if (isa_table) isa_rewrite_report(isa_table, stdout); }
}

/* The port's console output (stdout and stderr) goes into a pipe of its own with a large buffer,
 * which a writer thread copies to where the output went before (the launcher's pipe, a log file or
 * a console). A thread that prints never waits for that destination: the launcher's pipe holds
 * about 4 KB and its reader is a Python thread, so a full pipe held the printing thread (the
 * present thread's 5-second frame stats, the GPU thread's draw preparation line, the frame thread's
 * trace) until the launcher read it, and with frames shown as soon as they are done that was a
 * visible late frame every 5 seconds. One pipe for both streams keeps the lines in order;
 * runtime_output_flush() lets the writer finish before the process ends (every exit and crash
 * path). BB_DIRECT_OUTPUT=1: write straight through as before. */
static HANDLE output_read = NULL, output_target = NULL;
static HANDLE output_thread = NULL;
static DWORD WINAPI output_writer(void *unused) {
    (void)unused;
    static char buffer[1 << 16];
    int target_ok = 1;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(output_read, buffer, sizeof(buffer), &got, NULL) || !got) return 0;
        for (DWORD at = 0; target_ok && at < got;) {
            DWORD put = 0;
            if (!WriteFile(output_target, buffer + at, got - at, &put, NULL)) target_ok = 0; /* gone: drop */
            at += put;
        }
    }
}
/* The process is about to end: the console streams are closed, so the writer reads what is left, then the end of
 * the pipe, and stops; waited for at most 2 s. (42299e98 asked the pipe how much was left, PeekNamedPipe, which
 * waited behind the writer's own pending ReadFile on that handle (synchronous I/O on one file object runs one call
 * at a time) for good: every exit through it hung, the launcher's 'bb-probe --controller-info' included.) */
void runtime_output_flush(void) {
    if (!output_thread) return; /* not redirected (BB_DIRECT_OUTPUT=1, or the start failed) */
    static volatile LONG closed;
    if (!InterlockedExchange(&closed, 1)) {
        fflush(NULL);
        _close(1);
        _close(2);
    }
    if (output_thread) WaitForSingleObject(output_thread, 2000);
}
static void output_start(void) {
    const char *direct = getenv("BB_DIRECT_OUTPUT");
    if (direct && direct[0] == '1') return;
    /* The CRT's own handles behind fd 1 and fd 2. Run by the launcher (stderr=STDOUT) both can be the same
     * handle, which _dup2 would close twice (the second time possibly a reused value): the originals are kept
     * from being closed while the descriptors move; the writer thread then owns stdout's original. */
    const HANDLE out = (HANDLE)_get_osfhandle(1), err = (HANDLE)_get_osfhandle(2);
    if (!out || out == INVALID_HANDLE_VALUE) return;
    HANDLE write_end = NULL;
    if (!CreatePipe(&output_read, &write_end, NULL, 16u << 20)) { output_read = NULL; return; }
    output_target = out;
    output_thread = CreateThread(NULL, 0, output_writer, NULL, 0, NULL);
    if (!output_thread) { CloseHandle(output_read); CloseHandle(write_end); output_read = NULL; return; }
    fflush(NULL);
    /* the same text/binary mode as the streams had (text: LF -> CRLF, as before) */
    const int mode = _setmode(1, _O_BINARY);
    _setmode(1, mode);
    const int fd = _open_osfhandle((intptr_t)write_end, mode == -1 ? _O_TEXT : mode);
    if (fd < 0) { /* the writer gets the pipe's end at once and stops; the streams stay as they were */
        CloseHandle(write_end); CloseHandle(output_thread); output_thread = NULL; return;
    }
    SetHandleInformation(out, HANDLE_FLAG_PROTECT_FROM_CLOSE, HANDLE_FLAG_PROTECT_FROM_CLOSE);
    const int err_separate = err && err != INVALID_HANDLE_VALUE && err != out;
    if (err_separate) SetHandleInformation(err, HANDLE_FLAG_PROTECT_FROM_CLOSE, HANDLE_FLAG_PROTECT_FROM_CLOSE);
    _dup2(fd, 1);
    _dup2(fd, 2);
    _close(fd);
    SetHandleInformation(out, HANDLE_FLAG_PROTECT_FROM_CLOSE, 0);
    if (err_separate) { SetHandleInformation(err, HANDLE_FLAG_PROTECT_FROM_CLOSE, 0); CloseHandle(err); }
    SetStdHandle(STD_OUTPUT_HANDLE, (HANDLE)_get_osfhandle(1));
    SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(2));
    atexit(runtime_output_flush);
}
#else
void runtime_output_flush(void) { fflush(NULL); } /* no writer thread: straight through */
#endif
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
#ifdef _WIN32
    output_start();
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
#endif
#ifndef _WIN32
    /* Keep host heap objects handed to the guest (thread handles, TLS) in the
       non-PIE brk heap, i.e. below 1 TiB: the guest packs pointers into 40 bits. */
    mallopt(M_ARENA_MAX,1);
    mallopt(M_MMAP_THRESHOLD,32*1024*1024);
#endif
    /* DLSS rework 12 (bb_scaled_before_post, gpu/shim/bbport_upscaler_order.h): Quality .. Performance upscale
     * before the game's
     * post-processing. The game is then patched to the OUTPUT size like Native (its post effects, HUD and display
     * buffer at full size) and only the scene's passes are drawn at the render size, into reduced stand-ins
     * (SceneTargets); the upscaler runs on the HDR scene before the post (TemporalUpscaler::Run). Set up here,
     * before anything reads the sizes: BB_SCENE_SIZE takes the render size, BB_RENDER_RES the output size
     * (only in this process: after the menu's Apply and restart, run.py starts the game from the store again and
     * the order is decided anew, for the upscaler chosen then). */
    {
        const char *render = getenv("BB_RENDER_RES"), *output = getenv("BB_OUTPUT_RES"), *upscaler = getenv("BB_UPSCALER");
        const char *on = getenv("BB_SCALED_BEFORE_POST");
        unsigned rw = 0, rh = 0, ow = 0, oh = 0;
        /* (the patched sizes compared, as the scene size and the upscaler do: bb_render_scaled, bbport_sizes.h) */
        const int scaled = bb_size_parse(render, &rw, &rh) && bb_size_parse(output, &ow, &oh) &&
                           bb_render_scaled(rw, rh, ow, oh) == 1;
        /* (the upscale before the post needs the renderer's native-before-post path, which BB_NATIVE_BEFORE_POST=0 turns
         * off: the scaled mode then goes after the post, the game patched to the render size) */
        const char *native_before = getenv("BB_NATIVE_BEFORE_POST");
        if (scaled && bb_scaled_before_post(upscaler ? upscaler : "") && !(native_before && native_before[0] == '0')) {
            char scene[32], out[32];
            snprintf(scene, sizeof(scene), "%ux%u", rw, rh);
            snprintf(out, sizeof(out), "%s", output);
            _putenv_s("BB_SCENE_SIZE", scene);
            _putenv_s("BB_RENDER_RES", out);
            printf("Render resolution: scene %s upscaled to %s before the post-processing (BB_UPSCALER=%s, "
                   "BB_SCALED_BEFORE_POST=%s): the game runs at the output size\n", scene, out,
                   upscaler ? upscaler : "unset", on && on[0] ? on : "unset");
        } else if (scaled) {
            printf("Render resolution: %s upscaled to %s after the post-processing (BB_UPSCALER=%s, "
                   "BB_SCALED_BEFORE_POST=%s): the game runs at the render size\n", render, output,
                   upscaler ? upscaler : "unset", on && on[0] ? on : "unset");
        }
    }
    if (argc == 2 && !strcmp(argv[1], "--vulkan-only")) return vulkan_smoke();
    if (argc == 2 && !strcmp(argv[1], "--controller-info")) return runtime_pad_tool(0,100);
    if (argc == 3 && !strcmp(argv[1], "--controller-test"))
        return runtime_pad_tool(1,atoi(argv[2]));
#ifndef _WIN32
    if (argc == 2 && !strcmp(argv[1], "--display-mode")) {   /* port_options.py: the primary display (Windows asks user32) */
        int runtime_desktop_size(unsigned *w, unsigned *h, unsigned *hz); /* runtime_ultrawide.c */
        unsigned w = 0, h = 0, hz = 0;
        if (!runtime_desktop_size(&w, &h, &hz)) return 1;
        printf("%ux%u@%u\n", w, h, hz);
        return 0;
    }
#endif
    char isa_names[64];
    isa_sets=check_cpu(isa_names,sizeof(isa_names));
    if (argc == 2 && !strcmp(argv[1], "--cpu-features")) {   /* run.py: does the game need the rewrite table? */
        if (isa_sets) printf("CPU: missing %s\n",isa_names);
        else puts("CPU: complete");
        return 0;
    }
    /* The PS4 user range must stay free of host allocations (GPU driver, heaps): reserved before anything else
     * loads, on Linux too (runtime_memory.c). Windows: the guest TCB needs one of the 64 TEB TLS slots before DLLs
     * (Vulkan drivers) take them. */
    runtime_memory_reserve();
#ifdef _WIN32
    runtime_thread_tcb_offset();
#endif
    int cpu_only = 0, strict_imports = 0, list_missing = 0;
    unsigned timeout_seconds = 10;
    const char *content_profile=NULL, *app0=NULL, *user_dir=NULL, *patch_file=NULL, *cheats_file=NULL, *guest_argv_file=NULL, *trophy_dir=NULL, *isa_file=NULL;
    for (int i = 2; i < argc; ++i) {
        if (!strcmp(argv[i], "--cpu-only")) cpu_only = 1;
        else if (!strcmp(argv[i], "--strict-imports")) strict_imports = 1;
        else if (!strcmp(argv[i], "--list-missing")) list_missing = 1;
        else if (!strcmp(argv[i], "--content-profile") && i+1<argc) content_profile=argv[++i];
        else if (!strcmp(argv[i], "--app0") && i+1<argc) app0=argv[++i];
        else if (!strcmp(argv[i], "--user") && i+1<argc) user_dir=argv[++i];
        else if (!strcmp(argv[i], "--patches") && i+1<argc) patch_file=argv[++i];
        else if (!strcmp(argv[i], "--cheats") && i+1<argc) cheats_file=argv[++i];
        else if (!strcmp(argv[i], "--guest-argv") && i+1<argc) guest_argv_file=argv[++i];
        else if (!strcmp(argv[i], "--trophies") && i+1<argc) trophy_dir=argv[++i];
        else if (!strcmp(argv[i], "--isa-rewrite") && i+1<argc) isa_file=argv[++i];
        else if (!strcmp(argv[i], "--timeout") && i+1<argc) timeout_seconds=(unsigned)strtoul(argv[++i],NULL,10);
        else { fprintf(stderr, "Unknown option: %s\n", argv[i]); return 1; }
    }
    if (argc < 2) {
        fprintf(stderr, "Usage: %s boot.bin [--cpu-only] [--strict-imports] [--list-missing] [--content-profile file] [--app0 dir] [--user dir] [--patches file] [--guest-argv file] [--trophies dir] [--isa-rewrite table] [--timeout seconds] | --vulkan-only | --controller-info | --controller-test 0..100\n", argv[0]);
        return 1;
    }
    if (content_profile) {
        FILE *profile=fopen(content_profile,"rb");
        unsigned char data[28];
        if (!profile) fail("cannot open content profile");
        if (fread(data,1,sizeof(data),profile)!=sizeof(data) || fgetc(profile)!=EOF || memcmp(data,"BBCONT01",8)) fail("invalid content profile");
        fclose(profile);
        uint32_t values[5];
        for (unsigned i=0;i<5;++i) {
            unsigned char *p=data+8+i*4;
            values[i]=(uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
        }
        runtime_content_configure(values);
    }
    if (app0) {
        runtime_file_configure(app0, user_dir ? user_dir : "user");
#ifdef _WIN32
        crash_dump_configure(user_dir ? user_dir : "user");
#endif
        _putenv_s("BB_APP0_DIR", app0); /* the GPU side reads shader code from the game files (variant replay) */
        char sfo[4096], id[16]="";
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0);
        if (sfo_value(sfo,"INSTALL_DIR_SAVEDATA",id,sizeof(id),NULL) || sfo_value(sfo,"TITLE_ID",id,sizeof(id),NULL))
            runtime_savedata_configure(id);
        char serial[16]="", title[128]="", version[16]="";
        sfo_value(sfo,"TITLE_ID",serial,sizeof(serial),NULL);
        if (!runtime_title_id_shape(serial)) serial[0]=0;
        sfo_value(sfo,"TITLE",title,sizeof(title),NULL);
        sfo_value(sfo,"APP_VER",version,sizeof(version),NULL);
        bbnet_configure(app0,serial,title,version);
    }
    if (trophy_dir) runtime_trophy_configure(trophy_dir);
    bbgpu_register_kernel();
#ifdef _WIN32
    SYSTEM_INFO system_info; GetSystemInfo(&system_info); page_size = system_info.dwPageSize;
    AddVectoredExceptionHandler(1, vectored_fault);
    SetUnhandledExceptionFilter(unhandled_fault);
    if (getenv("BB_STRICT_HANDLES")) {
        PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY strict={0};
        strict.RaiseExceptionOnInvalidHandleReference=1;
        strict.HandleExceptionsPermanentlyEnabled=1;
        if (!SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy,&strict,sizeof(strict)))
            fprintf(stderr,"BB_STRICT_HANDLES: policy not set (%lu)\n",GetLastError());
    }
    (void)timeout_seconds; /* no watchdog on Windows */
#else
    page_size = (size_t)sysconf(_SC_PAGESIZE);
    struct sigaction sa = {0}; sa.sa_sigaction = fault; sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    Dl_info self_info;
    if (dladdr((void *)main,&self_info)) exe_base=(uintptr_t)self_info.dli_fbase;
    struct sigaction dump = {0}; dump.sa_sigaction = thread_dump; dump.sa_flags = SA_SIGINFO|SA_RESTART;
    sigemptyset(&dump.sa_mask); sigaction(SIGUSR2, &dump, NULL);
    struct sigaction alarm_action = {0}; alarm_action.sa_sigaction = watchdog; alarm_action.sa_flags = SA_SIGINFO;
    sigemptyset(&alarm_action.sa_mask); sigaction(SIGALRM, &alarm_action, NULL);
    alarm(timeout_seconds); /* 0 disables the watchdog */
#endif
    FILE *f = fopen(argv[1], "rb");
    if (!f) fail("cannot open boot file; run prepare.py first");
    boot_file_reading = argv[1];
    char magic[8];
    if (fread(magic, 1, 8, f) != 8 || (memcmp(magic, "BBPROBE1", 8) && memcmp(magic, "BBPROBE2", 8) && memcmp(magic,"BBPROBE3",8) && memcmp(magic,"BBPROBE4",8) && memcmp(magic,"BBPROBE5",8))) fail("bad boot file signature");
    uint64_t size = read64(f), entry = read64(f), ns = read64(f), nr = read64(f);
    import_count = read64(f);
    uint64_t capabilities = memcmp(magic, "BBPROBE1", 8) ? read64(f) : 0;
    if (capabilities & ~UINT64_C(1)) fail("unknown runtime capabilities");
    runtime_start(strict_imports ? 0 : capabilities);
    if (!size || size > 512*1024*1024 || entry >= size || !ns || ns > 64 || nr > 1000000 || import_count > 100000)
        fail("boot file limits exceeded");
    int multi=!memcmp(magic,"BBPROBE5",8);
    int linked=!memcmp(magic,"BBPROBE3",8) || !memcmp(magic,"BBPROBE4",8) || multi;
    int native_libc=linked && !strict_imports && (capabilities&1);
    uint64_t main_tls[4]={0};
    uint64_t nb=0,procparam=0;
    uint64_t *bindings=calloc(import_count ? import_count : 1,sizeof(*bindings));
    uint64_t *binding_kinds=calloc(import_count ? import_count : 1,sizeof(*binding_kinds));
    if (!bindings || !binding_kinds) fail("allocation failed");
    if (multi) {
        /* BBPROBE5: procparam, eboot TLS, module table, bindings (link_modules.py). */
        procparam=read64(f);
        for (int i=0;i<4;++i) main_tls[i]=read64(f);
        module_count=read64(f);
        if (!module_count || module_count>sizeof(modules)/sizeof(*modules)) fail("invalid module count");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            x->base=read64(f); x->size=read64(f); x->init=read64(f); x->tls_address=read64(f);
            x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=read64(f);
        }
        nb=read64(f);
    } else if (linked) {
        LinkedModule *x=&modules[0];
        module_count=1;
        x->base=read64(f); x->size=read64(f); x->init=read64(f);
        x->tls_address=read64(f); x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=2; nb=read64(f);
        procparam=read64(f);
        if (!memcmp(magic,"BBPROBE4",8)) for (int i=0;i<4;++i) main_tls[i]=read64(f);
    }
    if (linked) {
        if (main_tls[1]>main_tls[2] || main_tls[2]>1024*1024 || main_tls[0]>size ||
            main_tls[1]>size-main_tls[0] || (main_tls[3] & (main_tls[3]-1)) || main_tls[3]>4096)
            fail("invalid eboot TLS metadata");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            if (x->base>=size || !x->size || x->size>size-x->base || x->init<x->base || x->init-x->base>=x->size ||
                (x->tls_module && (x->tls_address>=size || x->tls_memsz>size-x->tls_address || x->tls_memsz>1024*1024 ||
                                   x->tls_filesz>x->tls_memsz || x->tls_module<2 || x->tls_module>7)))
                fail("invalid linked module metadata");
        }
        if (nb>import_count) fail("invalid binding count");
        for (uint64_t i=0;i<nb;++i) {
            uint64_t index=read64(f),address=read64(f),kind=read64(f);
            int inside=0;
            for (uint64_t m=0;m<module_count;++m)
                if (address>=modules[m].base && address-modules[m].base<modules[m].size) inside=1;
            if (index>=import_count || !inside || (kind!=1 && kind!=2) || bindings[index]) fail("invalid native binding");
            bindings[index]=address; binding_kinds[index]=kind;
        }
    }
    Segment *segments = calloc(ns, sizeof(*segments));
    Reloc *relocs = calloc(nr ? nr : 1, sizeof(*relocs));
    names = calloc(import_count ? import_count : 1, sizeof(*names));
    if (!segments || !relocs || !names) fail("allocation failed");
    for (uint64_t i = 0; i < ns; ++i) {
        segments[i].address = read64(f);
        segments[i].size = read64(f);
        segments[i].flags = read64(f);
        if (segments[i].address > size || segments[i].size > size - segments[i].address ||
            segments[i].address % page_size || segments[i].flags > 7) fail("bad segment");
    }
    if (fread(names, 128, import_count, f) != import_count) fail("truncated import names");
    for (uint64_t i = 0; i < import_count; ++i)
        if (!memchr(names[i], 0, 128)) fail("unterminated import name");
    for (uint64_t i = 0; i < nr; ++i) {
        relocs[i].target = read64(f);
        relocs[i].kind = read64(f);
        relocs[i].value = read64(f);
        relocs[i].addend = read64(f);
        if (!mapped(segments, ns, relocs[i].target, 8) || relocs[i].kind > 2 ||
            (relocs[i].kind && relocs[i].value >= import_count) ||
            (relocs[i].kind != 2 && relocs[i].addend) || relocs[i].addend >= page_size) fail("bad relocation");
    }
    for (uint64_t m=0;m<module_count;++m)
        if (!mapped(segments,ns,modules[m].init,1) || (modules[m].tls_module && !mapped(segments,ns,modules[m].tls_address,modules[m].tls_memsz)))
            fail("unmapped module metadata");
    if (module_count && !mapped(segments,ns,procparam,64)) fail("unmapped procparam");
    for (uint64_t i=0;i<import_count;++i) {
        if (!bindings[i]) continue;
        if (!mapped(segments,ns,bindings[i],1)) fail("unmapped native export");
        if (binding_kinds[i]==1) {
            int executable=0;
            for (uint64_t s=0;s<ns;++s)
                if ((segments[s].flags&1) && bindings[i]>=segments[s].address &&
                    bindings[i]-segments[s].address<segments[s].size) executable=1;
            if (!executable) fail("native function is not executable");
        }
    }
    if (list_missing) {
        unsigned char *kinds=calloc(import_count ? import_count : 1,1);
        if (!kinds) fail("allocation failed");
        for (uint64_t i=0;i<nr;++i) if (relocs[i].kind) kinds[relocs[i].value]=(unsigned char)relocs[i].kind;
        uint64_t missing=0;
        for (uint64_t i=0;i<import_count;++i) {
            if (!kinds[i] || runtime_resolve(names[i],kinds[i]==2) || (native_libc && bindings[i])) continue;
            const char *symbol=runtime_symbol(names[i]);
            printf("missing %s %s%s\n",names[i],symbol ? symbol : "?",kinds[i]==2 ? " (data)" : "");
            ++missing;
        }
        printf("%" PRIu64 " of %" PRIu64 " imports missing\n",missing,import_count);
        return missing ? 20 : 0;
    }
    /* The rewrite stubs sit right behind the image, so every jmp between the two reaches. */
    size_t isa_area = 0;
    if (isa_sets) {
        const int forced = getenv("BB_FORCE_LEGACY_CPU") && strcmp(getenv("BB_FORCE_LEGACY_CPU"), "0");
#ifdef _WIN32
        if (isa_file) {
            if (!(isa_table = isa_table_load(isa_file))) {
                fprintf(stderr, "STOP: this CPU lacks %s and the rewrite table cannot be used\n", isa_names);
                exit(24);
            }
            isa_area = round_page(isa_stub_area_size(isa_table));
        } else if (isa_sets != CPU_SET_MOVBE || forced) {
            fprintf(stderr, "STOP: this CPU lacks %s (or BB_FORCE_LEGACY_CPU is set) and no rewrite table was given "
                    "(start the game through run.py or the launcher, which make it)\n", isa_names);
            exit(24);
        } else {
            printf("CPU: no MOVBE, the game's MOVBE instructions are emulated (slower)\n");
        }
#else
        (void)forced;
        fprintf(stderr, "STOP: this CPU lacks %s (the instruction rewrite is Windows only)\n", isa_names);
        exit(24);
#endif
    }
    image = runtime_image_map(round_page(size) + isa_area, PROT_READ | PROT_WRITE);
    if (!image) image = allocate(round_page(size) + isa_area);
#ifdef _WIN32
    red_zone_reserve(image, size); /* (Linux delivers signals below the red zone) */
#endif
    /* The hooks' thunk pool, before the GPU starts (the Radeon driver takes the space near the image). */
    runtime_near_image_reserve(image, round_page(size) + isa_area);
    /* The projection jitter's stub page, near the image and below 2 GiB, also before the GPU starts. */
    runtime_reserve_projection_jitter(image, size);
    if (fread(image, 1, size, f) != size || fgetc(f) != EOF) fail("incorrect memory image size");
    fclose(f);
    boot_file_reading = NULL;
    if (isa_table && isa_table_matches(isa_table, image, size)) {
        fprintf(stderr, "STOP: the rewrite table %s was made for another image (delete it; run.py makes it again)\n", isa_file);
        exit(24);
    }
    if (!cpu_only) {
        char title[128]="Bloodborne", serial[16]="UNKNOWN", sfo[4096];
        uint32_t attributes=0;
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
        sfo_value(sfo,"TITLE",title,sizeof(title),NULL);
        sfo_value(sfo,"TITLE_ID",serial,sizeof(serial),NULL);
        /* (the shader cache's folder is <title id>-<build>: only a real title id, runtime_savedata.c) */
        if (!runtime_title_id_shape(serial)) snprintf(serial,sizeof(serial),"UNKNOWN");
        sfo_value(sfo,"ATTRIBUTE",NULL,0,&attributes);
        uint64_t sdk=0;
        if (procparam) memcpy(&sdk,image+procparam+16,8); /* procparam: size, magic, count, sdk_version */
        BbGpuConfig gpu={title,serial,user_dir ? user_dir : "user",(uint32_t)sdk,attributes,1920,1080};
        gpu_enabled=1; /* page tracking starts while the rasterizer registers guest memory */
#ifdef _WIN32
        /* NVIDIA's CUDA JIT cache for DLSS (NGX JIT-compiles its CUDA kernels when it makes the DLSS feature): in the
         * port's cache folder unless set. The default one (%APPDATA%/NVIDIA/ComputeCache) stored no new entries on the
         * test PC, and the creation took 10-11 s at every start (2026-11-27 runs d1, d2, c1); with a folder of its own the
         * second start found the kernels: 128 ms (run c2). Set before the GPU library loads NGX and CUDA. */
        if (!getenv("CUDA_CACHE_PATH")) {
            char cuda_cache[1024];
            snprintf(cuda_cache,sizeof(cuda_cache),"%s/cache/cuda",user_dir ? user_dir : "user");
            for (char *c=cuda_cache;*c;++c) if (*c=='/') *c=0x5c; /* backslash */
            CreateDirectoryA(cuda_cache,NULL);
            SetEnvironmentVariableA("CUDA_CACHE_PATH",cuda_cache);
            _putenv_s("CUDA_CACHE_PATH",cuda_cache);
            if (!getenv("CUDA_CACHE_MAXSIZE")) {
                SetEnvironmentVariableA("CUDA_CACHE_MAXSIZE","1073741824");
                _putenv_s("CUDA_CACHE_MAXSIZE","1073741824");
            }
            printf("DLSS: CUDA kernel cache in %s (CUDA_CACHE_PATH)\n",cuda_cache);
        }
        bbgpu_thread_stack_dump=runtime_dump_thread_stacks;
        /* Never in Windows' efficiency mode (EcoQoS): it slows and moves the threads of processes
         * it judges to be in the background, onto efficiency cores on hybrid CPUs (BB_PCORES=0:
         * left to Windows; bbport_threads.h keeps the render threads on performance cores). */
        if (!getenv("BB_PCORES") || strcmp(getenv("BB_PCORES"),"0")) {
            PROCESS_POWER_THROTTLING_STATE power={PROCESS_POWER_THROTTLING_CURRENT_VERSION,PROCESS_POWER_THROTTLING_EXECUTION_SPEED,0};
            SetProcessInformation(GetCurrentProcess(),ProcessPowerThrottling,&power,sizeof(power));
        }
        /* BB_TIMER_RES=<100 ns units> (test, e.g. 5000 = 0.5 ms): the Windows timer resolution, so
         * timed waits (the job workers' idle waits) end closer to when they should. */
        if (getenv("BB_TIMER_RES")) {
            typedef LONG (NTAPI *SetRes)(ULONG, BOOLEAN, PULONG);
            const SetRes set=(SetRes)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"),"NtSetTimerResolution");
            ULONG actual=0;
            if (set) set((ULONG)strtoul(getenv("BB_TIMER_RES"),NULL,10),TRUE,&actual);
            printf("Timer resolution: %.3f ms (BB_TIMER_RES)\n",actual/10000.0);
        }
        /* BB_STACK_DUMP_AFTER=<seconds> (diagnosis): the thread stacks once, that long after start. */
        if (getenv("BB_STACK_DUMP_AFTER")) CloseHandle(CreateThread(NULL,0,stack_dump_after,NULL,0,NULL));
#else
        bbgpu_thread_stack_dump=runtime_dump_thread_stacks;
        /* BB_STACK_DUMP_AFTER=<seconds> (diagnosis): the thread stacks once, that long after start. */
        if (getenv("BB_STACK_DUMP_AFTER")) { pthread_t dump_thread; if (!pthread_create(&dump_thread,NULL,stack_dump_after,NULL)) pthread_detach(dump_thread); }
#endif
        if (bbgpu_init(&gpu)) fail("GPU initialization failed");
        printf("GPU: window and Vulkan presenter ready; SDK 0x%08x, %u HLE symbols\n",(unsigned)sdk,bbgpu_symbol_count());
    }
    unsigned char *traps = allocate(round_page((import_count + 1) * 32));
    unsigned char *data_traps = allocate((import_count + 1) * page_size);
    protect(data_traps, (import_count + 1) * page_size, 0);
    for (uint64_t i = 0; i < import_count; ++i) {
        unsigned char *t = traps + i * 32;
        /* SysV: mov edi, index; movabs rax, handler; jmp rax. No fake return values. */
        uint32_t index = (uint32_t)i;
        uintptr_t handler = (uintptr_t)unresolved;
        t[0] = 0x48; t[1] = 0x89; t[2] = 0xfe; /* mov rsi,rdi: preserve arg0 */
        t[3] = 0xbf; memcpy(t + 4, &index, 4);
        t[8] = 0x48; t[9] = 0xb8; memcpy(t + 10, &handler, 8);
        t[18] = 0xff; t[19] = 0xe0;
    }
    for (uint64_t i = 0; i < nr; ++i) {
        uintptr_t value = relocs[i].kind == 2 ? (uintptr_t)(data_traps + page_size * relocs[i].value + relocs[i].addend)
                        : relocs[i].kind == 1 ? (uintptr_t)(traps + 32 * relocs[i].value)
                        : (uintptr_t)image + relocs[i].value;
        if (relocs[i].kind) {
            uintptr_t resolved = runtime_resolve(names[relocs[i].value], relocs[i].kind == 2);
            if (resolved) value = resolved + relocs[i].addend;
            else if (native_libc && bindings[relocs[i].value]) {
                uint64_t address=bindings[relocs[i].value];
                if (binding_kinds[relocs[i].value]!=relocs[i].kind || !mapped(segments,ns,address,relocs[i].addend+1)) fail("native export kind/range mismatch");
                value=(uintptr_t)image+address+relocs[i].addend;
            }
        }
        memcpy(image + relocs[i].target, &value, 8);
    }
    if (patch_file) apply_patches(patch_file, segments, ns, relocs, nr);
    /* The game's cheats (run.py: scripts/cheats.py's table): read here, with the code as the game's file has it;
     * their stubs go in after the passes below (runtime_cheats_install). */
    runtime_cheats_load(cheats_file, image, size);
    install_guest_hooks(segments, ns);
    {
        uint64_t image_end=0;
        for (uint64_t s=0;s<ns;++s) if (segments[s].address+segments[s].size>image_end) image_end=segments[s].address+segments[s].size;
        install_game_callbacks(segments, ns, image_end);
        install_game_frame_start(image_end);
        runtime_mouselook_install_patches(near_image_memory);
        install_ndgi_hooks(image_end);
        install_job_idle_yield(image_end);
        patch_eop_tick_wait(image_end);
        patch_collection_skip(image_end);
        patch_u2_title_level(image_end);
        patch_u3_title_level(image_end);
        patch_unlock_chapters(image_end);
        patch_u1_sticky(image_end);
        patch_u1_frame_time(image_end);
        patch_job_sleep(image_end);
        install_job_resume_wake(image_end);
        install_counter_free(image_end,segments,ns);
        patch_job_lock_wait(image_end);
        patch_null_binding_handler(image_end);
        patch_dev_menu_camera(image_end);
        patch_rdtsc(image_end);
        /* Ultrawide and field of view (runtime_ultrawide.c): the code segment at address 0. */
        for (uint64_t s=0;s<ns;++s)
            if ((segments[s].flags&1) && segments[s].address==0) { runtime_patch_ultrawide(image, segments[s].size, image_end); runtime_patch_resolution(image, segments[s].size, image_end); runtime_patch_projection_jitter(image, segments[s].size); break; }
        /* The movie manager's Start (the ultrawide switch to 16:9 before a movie, when frames fill the window; the
         * fast boot's logo skip, BB_SKIP_INTRO=1). */
        if (runtime_ultrawide_fill || skip_intro_on()) patch_movie_start(image_end);
        patch_u2_convoy_ticks(image_end);
        patch_u2_convoy_sink(image_end);
        patch_package_load_slice(image_end);
    }
    /* Before the red-zone patch (red_zone.c moves code into thunks; the table holds the original
     * places). The stubs step 256 bytes below rsp before saving anything, past the red zone. */
    if (isa_table) {
        unsigned char *stubs = image + round_page(size);
        IsaReport r = isa_rewrite_apply(isa_table, image, stubs, isa_sets);
        if (r.unsupported_needed) {
            fprintf(stderr, "STOP: this CPU lacks %s and %u instructions of the game cannot be rewritten\n", isa_names, r.unsupported_needed);
            exit(24);
        }
        printf("ISA: CPU lacks %s: %u sites rewritten (%u jmp, %u relocated, %u int3), %u skipped\n", isa_names,
               r.rewritten, r.jmp, r.relocated, r.int3, r.skipped);
        protect(stubs, isa_area, 5);
#ifdef _WIN32
        if (getenv("BB_ISA_STATS")) CloseHandle(CreateThread(NULL, 0, isa_stats_thread, NULL, 0, NULL));
#endif
    }
#ifdef _WIN32
    printf("Guest TCB loads redirected to the TEB TLS slot: %" PRIu64 "\n", patch_tcb_loads(segments, ns));
#endif
    /* The cheats' code sites get their stubs (runtime_cheats.c): after every pass above, which read the game's code
     * by its bytes, and only where a site still holds the instructions the table has. */
    {
        RedZoneSegment *loaded=calloc(ns ? ns : 1,sizeof(*loaded));
        if (!loaded) fail("allocation failed");
        for (uint64_t s=0;s<ns;++s) loaded[s]=(RedZoneSegment){segments[s].address,segments[s].size,segments[s].flags};
        const int table=red_zone_code_open(image,size,loaded,ns);
        free(loaded);
        runtime_cheats_install(table ? red_zone_code_keeps_red : NULL);
        red_zone_code_close();
    }
#ifdef _WIN32
    /* Last code patch: Windows exception frames and the red zone of leaf functions (red_zone.c). It keeps an
     * instruction boundary where the cheats' stubs jump back into the code. */
    {
        uint64_t stub_targets[128];
        const unsigned stub_target_count=runtime_cheats_targets(stub_targets,128);
        for (unsigned t=0;t<stub_target_count;++t) red_zone_keep_target(stub_targets[t]);
        RedZoneSegment *loaded=calloc(ns ? ns : 1,sizeof(*loaded));
        if (!loaded) fail("allocation failed");
        for (uint64_t s=0;s<ns;++s) loaded[s]=(RedZoneSegment){segments[s].address,segments[s].size,segments[s].flags};
        red_zone_patch(image, size, loaded, ns);
        free(loaded);
    }
#endif
    /* The cheats' sites as the passes left them (a cheat missing a part stays off, all of it), before the image is
     * protected. */
    runtime_cheats_check();
    protect(traps, round_page((import_count + 1) * 32), 5);
    protect(image, round_page(size), 0);
    int executable_entry = 0;
    for (uint64_t i = 0; i < ns; ++i) {
        protect(image + segments[i].address, round_page(segments[i].size), (unsigned)segments[i].flags);
        if ((segments[i].flags & 1) && entry >= segments[i].address && entry - segments[i].address < segments[i].size)
            executable_entry = 1;
    }
    if (!executable_entry) fail("entry is not executable");
    __atomic_store_n(&image_ready, 1, __ATOMIC_RELEASE);
    printf("Mapped %" PRIu64 " bytes, %" PRIu64 " segments; applied %" PRIu64 " relocations\n", size, ns, nr);
    printf("Guest image at %p\n", (void *)image);
    if (native_libc) {
        for (uint64_t m=0;m<module_count;++m) {
            int init_executable=0;
            for (uint64_t i=0;i<ns;++i)
                if ((segments[i].flags&1) && modules[m].init>=segments[i].address && modules[m].init-segments[i].address<segments[i].size) init_executable=1;
            if (!init_executable) fail("module init is not executable");
            if (modules[m].tls_module)
                runtime_set_module_tls(modules[m].tls_module,image+modules[m].tls_address,modules[m].tls_filesz,modules[m].tls_memsz);
        }
        runtime_set_main_tls(image+main_tls[0],main_tls[1],main_tls[2],main_tls[3]);
        runtime_thread_attach_main();
        runtime_set_procparam(image+procparam);
        runtime_set_guest_fpu();
        /* Dependencies start in link order (libc first), as the PS4 dynamic linker does. */
        for (uint64_t m=0;m<module_count;++m) {
            printf("Starting linked module %" PRIu64 " at image offset 0x%" PRIx64 "; native bindings=%" PRIu64 "\n",m,modules[m].init,nb);
            typedef int (ABI *ModuleInit)(uint64_t,void *,void *);
            int result=((ModuleInit)(image+modules[m].init))(0,NULL,NULL);
            printf("Module %" PRIu64 " initializer returned %d\n",m,result);
            if (result) fail("module initializer failed");
        }
    }
    printf("Entering original x86-64 code at guest offset 0x%" PRIx64 "\n", entry);
    entered_game=1;
#ifdef _WIN32
    SetThreadDescription(GetCurrentThread(),L"bb:GuestMain");   /* found by name by the sampler (BB_HITCH_MS) */
    if (getenv("BB_WATCH")) CloseHandle(CreateThread(NULL,0,watch_thread,getenv("BB_WATCH"),0,NULL));
#endif
    /* The cheats (runtime_cheats.c): which ones can be switched while the game runs, now that its code is as it will
     * run; the thread that keeps the debug switches set. */
    runtime_cheats_start(game_frame_hooked);
    /* argv: the executable and, after sceSystemServiceLoadExec, the arguments it was given
     * as its argv (--guest-argv: one per line, argv[0] first). */
    struct { uint64_t argc; const char *argv[34]; } params = {1, {"/app0/eboot.bin", NULL}};
    if (guest_argv_file) {
        FILE *list=fopen(guest_argv_file,"rb");
        static char lines[33][1024];
        uint64_t n=0;
        while (list && n<33 && fgets(lines[n],sizeof(lines[n]),list)) {
            lines[n][strcspn(lines[n],"\r\n")]=0;
            params.argv[n]=lines[n]; ++n;
        }
        if (list) fclose(list);
        if (n) { params.argc=n; params.argv[n]=NULL; }
        printf("Guest argv: %s (+%" PRIu64 " arguments)\n",params.argv[0],params.argc-1);
    }
#ifdef _WIN32
    typedef void (ABI *Entry)(void *, void (ABI *)(void));
    ((Entry)(image + entry))(&params, guest_exit);
#else
    /* The guest main thread runs on a stack below 1 TiB like PS4 stacks. */
    enum { MAIN_STACK=8*1024*1024 };
    unsigned char *stack=runtime_low_map(MAIN_STACK,PROT_READ|PROT_WRITE);
    if (!stack) fail("cannot allocate guest main stack");
    enter_on_stack(image+entry,&params,(void *)guest_exit,stack+MAIN_STACK-64);
#endif
    fail("entry unexpectedly returned");
}

