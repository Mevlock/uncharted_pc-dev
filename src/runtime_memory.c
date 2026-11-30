/* PS4 virtual memory: direct (physical) pool, flexible memory, reservations,
 * protection changes and queries. One sparse memfd backs the whole direct
 * pool, so any mapping of any physical range aliases the same storage.
 * Windows: a pagefile-backed section plays the memfd's part, and the PS4 user range is
 * reserved as one placeholder that views of the section replace (VirtualAlloc2/MapViewOfFile3,
 * as shadPS4 does); see the "host mappings" section below.
 * Guest addresses are placed below 1 TiB (PS4 user range): GPU descriptors
 * encode 40-bit addresses, so host-default 0x7f... addresses would not fit. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <time.h>
#include <errno.h>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif
/* sceKernelGetDirectMemorySize on retail PS4: 5056 MiB. BB_DMEM_MB raises it (the resolution
 * patches above 1080p need about 4 GiB more; run.sh sets it). */
static uint64_t pool_size_bytes(void) {
    static uint64_t size;
    if (!size) {
        const char *env = getenv("BB_DMEM_MB");
        uint64_t mb = env ? strtoull(env, NULL, 10) : 0;
        if (mb < 5056 || mb > 16384) mb = 5056;
        size = mb * 1024 * 1024;
        printf("Direct memory: %llu MiB\n", (unsigned long long)mb);
    }
    return size;
}
#define POOL_SIZE pool_size_bytes()
#define FLEXIBLE_SIZE (UINT64_C(448) * 1024 * 1024)
#define PAGE UINT64_C(16384)
#define USER_MIN UINT64_C(0x1000000000)
#define USER_MAX UINT64_C(0xfc00000000)
#define LIMIT 4096
#define INVALID ((int32_t)UINT32_C(0x80020016))
#define NO_MEMORY ((int32_t)UINT32_C(0x8002000c))
#define ACCESS ((int32_t)UINT32_C(0x8002000d))
#define NO_SPACE ((int32_t)UINT32_C(0x80020023))
#define MAP_FIXED_FLAG 0x10
#define MAP_NO_OVERWRITE 0x80
enum { KIND_RESERVED=1, KIND_DIRECT, KIND_FLEXIBLE };
typedef struct { uint64_t start, size; int type, used; } Block;
typedef struct { uintptr_t start, end; int kind, prot, type; uint64_t phys; } Vma;
typedef struct {
    uintptr_t start, end; uint64_t offset; int32_t protection, memory_type;
    uint32_t flags; char name[32];
} VirtualQueryInfo; /* flags: flexible, direct, stack, pooled, committed */
typedef struct { void *start; uint64_t offset, length; int8_t prot, type; int16_t reserved; int32_t operation; } BatchEntry;
_Static_assert(sizeof(VirtualQueryInfo)==72,"PS4 virtual query info layout");
_Static_assert(sizeof(BatchEntry)==32,"PS4 batch map entry layout");

/* Region table lock. Lookups (GPU per-draw queries, VirtualQuery, GPU page
 * protection) share it; map/unmap/protect take it exclusively. A thread holding it
 * exclusively skips relocking. bbport: results for the guest are written to guest memory
 * after unlocking (code review 2026-11-01): a write to a GPU-tracked page faults, and the
 * fault handler waits for page-manager locks the GPU thread may hold while it waits for this
 * lock, or takes this lock again as a reader, which winpthreads' rwlock (a waiting writer
 * blocks new readers) does not allow on the same thread either. */
static pthread_rwlock_t lock=PTHREAD_RWLOCK_INITIALIZER;
static __thread unsigned exclusive_depth;
/* Odd while a writer holds the lock; readers' region caches are valid for one even value. */
static uint64_t table_generation;
/* BB_WLOCK_LOG=1 (diagnosis, U2 train flicker 2026-11-02): each outermost write lock is printed with the code that
 * took it and how long it was held (first 4000). */
static int wlock_log(void) {
    static int value=-1;
    if (value<0) { const char *v=getenv("BB_WLOCK_LOG"); value=v && v[0]=='1'; }
    return value;
}
static __thread void *wlock_caller;
static __thread uint64_t wlock_since;
static uint64_t wlock_now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000u+(uint64_t)t.tv_nsec/1000u; }
static __attribute__((noinline)) void write_lock(void) {
    if (!exclusive_depth++) {
        pthread_rwlock_wrlock(&lock); __atomic_add_fetch(&table_generation,1,__ATOMIC_ACQ_REL);
        if (wlock_log()) { wlock_caller=__builtin_return_address(0); wlock_since=wlock_now_us(); }
    }
}
static __attribute__((noinline)) void write_unlock(void) {
    if (!--exclusive_depth) {
        if (wlock_log()) {
            static long printed;
            const uint64_t held=wlock_now_us()-wlock_since;
            if (__atomic_add_fetch(&printed,1,__ATOMIC_RELAXED)<=4000)
                printf("Write lock: %p held %" PRIu64 " us (at %" PRIu64 " ms)\n",wlock_caller,held,wlock_since/1000u);
        }
        __atomic_add_fetch(&table_generation,1,__ATOMIC_RELEASE); pthread_rwlock_unlock(&lock);
    }
}
static void read_lock(void) { if (!exclusive_depth) pthread_rwlock_rdlock(&lock); }
static void read_unlock(void) { if (!exclusive_depth) pthread_rwlock_unlock(&lock); }
static Block blocks[LIMIT];
static Vma *vmas; static size_t vma_count, vma_capacity;
#ifndef _WIN32
static int pool_fd=-1;
#endif
static unsigned char *backing_base; /* second view of the pool: host writes bypass guest/GPU page protection */
#define FLEX_SPAN (UINT64_C(1024) * 1024 * 1024)
static uint64_t flex_bitmap[FLEX_SPAN/PAGE/64];
/* GPU hooks (bbgpu): notified outside the lock, in order, after each operation. */
typedef void (*GpuRange)(uintptr_t address, uint64_t size);
static GpuRange hook_map, hook_unmap, hook_invalidate;
enum { HOOK_MAP, HOOK_UNMAP, HOOK_INVALIDATE };
typedef struct { int kind; uintptr_t address; uint64_t size; } PendingHook;
static PendingHook *pending; static size_t pending_count, pending_capacity;
static size_t allocations, maps, flexible_maps, protects, queries;
static uint64_t live_bytes, flexible_bytes;

static int valid_alignment(uint64_t a) { return a >= PAGE && a <= POOL_SIZE && !(a & (a-1)); }
static uint64_t align_up(uint64_t n, uint64_t a) { return (n+a-1) & ~(a-1); }
static int host_prot(int prot) {
    /* GPU read/write bits (0x10/0x20) need host access for the future GPU backend. */
    return ((prot & 0x11) ? PROT_READ : 0) | ((prot & 0x22) ? PROT_WRITE|PROT_READ : 0) | ((prot & 4) ? PROT_EXEC|PROT_READ : 0);
}
#ifdef _WIN32
/* ---- host mappings (Windows) ----
 * [USER_MIN,USER_MAX) is covered by regions, each one placeholder or one view of the
 * section. Mapping a range carves it out as a single placeholder first: views overlapping
 * it are unmapped, placeholders coalesced and split, and the parts of views outside the
 * range mapped again with the page protections they had (GPU page tracking included). */
typedef struct { uintptr_t start, end; uint64_t phys; int mapped; } HostRegion;
typedef struct { uintptr_t start, end; DWORD protect; } ProtRun;
static HostRegion *regions; static size_t region_count, region_capacity;
static HANDLE section;
static DWORD win_prot(int prot) {
    if (prot & PROT_EXEC) return (prot & PROT_WRITE) ? PAGE_EXECUTE_READWRITE : (prot & PROT_READ) ? PAGE_EXECUTE_READ : PAGE_EXECUTE;
    if (prot & PROT_WRITE) return PAGE_READWRITE;
    return (prot & PROT_READ) ? PAGE_READONLY : PAGE_NOACCESS;
}
static void win_fail(const char *what, uintptr_t address, uint64_t size) {
    fprintf(stderr,"STOP: %s failed at %p (+0x%" PRIx64 "), error %lu\n",what,(void *)address,size,GetLastError());
    runtime_quit(21);
}
static size_t region_index(uintptr_t a) { /* first region with end > a */
    size_t lo=0, hi=region_count;
    while (lo<hi) { size_t mid=(lo+hi)/2; if (regions[mid].end<=a) lo=mid+1; else hi=mid; }
    return lo;
}
static void region_insert(size_t at, HostRegion r) {
    if (region_count==region_capacity) {
        size_t capacity=region_capacity ? region_capacity*2 : 256;
        HostRegion *next=realloc(regions,capacity*sizeof(*regions));
        if (!next) { fputs("Out of memory (host regions)\n",stderr); exit(1); }
        regions=next; region_capacity=capacity;
    }
    memmove(regions+at+1,regions+at,(region_count-at)*sizeof(*regions));
    regions[at]=r; ++region_count;
}
static void region_erase(size_t at, size_t n) {
    memmove(regions+at,regions+at+n,(region_count-at-n)*sizeof(*regions)); region_count-=n;
}
/* Something else lives in the range (a DLL an overlay or an antivirus injects, a heap): the reservation
 * fails with error 487, and what it is differs from launch to launch ("only sometimes after pressing
 * play countless times", issue #334). Say what sits there and start the game again, up to 8 times, as
 * a child process of this one: its exit code is ours. BB_TEST_OCCUPY=1 puts a block in the range on
 * the first try, to test this. */
static void reserve_failed(void) {
    const DWORD error=GetLastError();
    int listed=0;
    for (uintptr_t at=USER_MIN; at<USER_MAX && listed<8;) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((void *)at,&m,sizeof(m))) break;
        if (m.State!=MEM_FREE) {
            char name[MAX_PATH]="";
            K32GetMappedFileNameA(GetCurrentProcess(),m.BaseAddress,name,sizeof(name));
            printf("Runtime: the PS4 address range is not free: %p +0x%zx (%s)\n",m.BaseAddress,(size_t)m.RegionSize,name[0] ? name : "no file");
            ++listed;
        }
        at=(uintptr_t)m.BaseAddress+m.RegionSize;
    }
    const char *text=getenv("BB_RESERVE_TRY");
    const int tries=text ? atoi(text) : 0;
    if (tries<8) {
        char number[16];
        snprintf(number,sizeof(number),"%d",tries+1);
        SetEnvironmentVariableA("BB_RESERVE_TRY",number);
        STARTUPINFOA startup={.cb=sizeof(startup)};
        PROCESS_INFORMATION process;
        char *line=_strdup(GetCommandLineA());
        printf("Runtime: starting again (try %d of 8)\n",tries+1);
        fflush(NULL);
        if (line && CreateProcessA(NULL,line,NULL,NULL,TRUE,0,NULL,NULL,&startup,&process)) {
            DWORD code=21;
            WaitForSingleObject(process.hProcess,INFINITE);
            GetExitCodeProcess(process.hProcess,&code);
            exit((int)code);
        }
    }
    SetLastError(error);
    win_fail("reserving the PS4 address range (link with --disable-high-entropy-va)",USER_MIN,USER_MAX-USER_MIN);
}
/* The guest range is reserved before anything else can be placed there (runtime_start). */
void runtime_memory_reserve(void) {
    if (region_count) return;
    if (getenv("BB_TEST_OCCUPY") && !getenv("BB_RESERVE_TRY")) VirtualAlloc((void *)0x1400000000ull,0x10000,MEM_RESERVE,PAGE_NOACCESS);
    if (!VirtualAlloc2(NULL,(void *)USER_MIN,USER_MAX-USER_MIN,MEM_RESERVE|MEM_RESERVE_PLACEHOLDER,PAGE_NOACCESS,NULL,0))
        reserve_failed();
    region_insert(0,(HostRegion){USER_MIN,USER_MAX,0,0});
}
static void view_map(const HostRegion *r, DWORD protect) {
    DWORD initial=protect==PAGE_NOACCESS ? PAGE_READWRITE : protect, old;
    if (!MapViewOfFile3(section,GetCurrentProcess(),(void *)r->start,r->phys,r->end-r->start,MEM_REPLACE_PLACEHOLDER,initial,NULL,0))
        win_fail("MapViewOfFile3",r->start,r->end-r->start);
    if (initial!=protect && !VirtualProtect((void *)r->start,r->end-r->start,protect,&old))
        win_fail("VirtualProtect",r->start,r->end-r->start);
}
static size_t save_protections(uintptr_t start, uintptr_t end, ProtRun **runs, size_t count, size_t *capacity) {
    for (uintptr_t at=start; at<end;) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((void *)at,&m,sizeof(m))) win_fail("VirtualQuery",at,0);
        uintptr_t next=(uintptr_t)m.BaseAddress+m.RegionSize;
        if (next>end) next=end;
        if (count==*capacity) { *capacity=*capacity ? *capacity*2 : 16; *runs=realloc(*runs,*capacity*sizeof(**runs)); }
        (*runs)[count++]=(ProtRun){at,next,m.Protect};
        at=next;
    }
    return count;
}
/* A partial map/unmap of a view (below) unmaps the whole view and maps the untouched pages back:
 * for that moment other threads (guest threads, GPU copy threads, draw preparation) found pages
 * missing that were never unmapped (a fatal fault). Faults inside the window wait for the carve
 * to end and retry (runtime_memory_carve_retry, from the fault handler). The pages come back
 * writable (a view can't be raised above the protection it was mapped with: read-only first
 * stopped the game at the first partial unmap) and get their saved protections, GPU write
 * tracking included, right after each side is mapped: a write in that short gap is still not
 * tracked. Carves run under the write lock, so one at a time. */
static volatile uintptr_t carve_lo, carve_hi;
static volatile DWORD carve_thread;
/* Odd while a carve runs (bumped after carve_lo/hi are set, and again at the end). A fault raised
 * inside a carve can reach the handler just after the carve ended (exception dispatch takes
 * microseconds); it must be retried too, not reported as fatal (code review 2026-11-04), so the
 * last finished carve's range is kept in done_lo/hi (written only while carve_seq is odd). */
static volatile LONG carve_seq;
static volatile uintptr_t done_lo, done_hi;
static __thread uintptr_t retried_page; static __thread LONG retried_seq;
static int page_allows(uintptr_t address, int access) {
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery((void *)address,&m,sizeof(m)) || m.State!=MEM_COMMIT || (m.Protect & (PAGE_GUARD|PAGE_NOACCESS))) return 0;
    const DWORD p=m.Protect&0xff;
    if (access==1) return p==PAGE_READWRITE || p==PAGE_WRITECOPY || p==PAGE_EXECUTE_READWRITE || p==PAGE_EXECUTE_WRITECOPY;
    if (access==8) return p==PAGE_EXECUTE || p==PAGE_EXECUTE_READ || p==PAGE_EXECUTE_READWRITE || p==PAGE_EXECUTE_WRITECOPY;
    return 1;
}
/* access: the access violation's kind (ExceptionInformation[0]: 0 read, 1 write, 8 execute).
 * Returns 1 when the faulting access should simply run again. */
int runtime_memory_carve_retry(uintptr_t address, int access) {
    const LONG seq=InterlockedCompareExchange(&carve_seq,0,0);
    if (seq&1) {
        if (address<carve_lo || address>=carve_hi || GetCurrentThreadId()==carve_thread) return 0;
        /* Spin briefly, then give the CPU away: the carver makes several Win32 calls, and
         * higher-priority guest/GPU threads spinning on every core could starve it. */
        for (unsigned n=0; InterlockedCompareExchange(&carve_seq,0,0)==seq; ++n) {
            if (n<128) YieldProcessor();
            else if (n<4096) { if (!SwitchToThread()) YieldProcessor(); }
            else Sleep(1);
        }
        return 1;
    }
    /* No carve now: retry once if the page lies in the last carve's range (read consistently:
     * no carve ended meanwhile) and allows this access now. Once per page and carve, so a fault
     * the page really causes (a GPU-tracked write) still goes on to the other handlers. */
    if (!seq) return 0;
    const uintptr_t lo=done_lo, hi=done_hi;
    if (InterlockedCompareExchange(&carve_seq,0,0)!=seq || address<lo || address>=hi) return 0;
    const uintptr_t page=address&~(uintptr_t)(PAGE-1);
    if ((retried_page==page && retried_seq==seq) || !page_allows(address,access)) return 0;
    retried_page=page; retried_seq=seq;
    return 1;
}
int runtime_memory_wait_carve(uintptr_t address) { return runtime_memory_carve_retry(address,0); }
static void restore_protections(const ProtRun *runs, size_t from, size_t to) {
    for (size_t i=from;i<to;++i) {
        DWORD old;
        if (runs[i].protect!=PAGE_READWRITE && !VirtualProtect((void *)runs[i].start,runs[i].end-runs[i].start,runs[i].protect,&old))
            win_fail("restoring page protection",runs[i].start,runs[i].end-runs[i].start);
    }
}
/* A carve that keeps a mapped view around the hole unmaps the whole view and maps both sides back:
 * with one large view per mapping that costs ~16 ms per partial unmap (a fork's U3 cutscene-start
 * report: 244 MiB freed in 1 MiB pieces from a 2.9 GB mapping, 3.8 s of stalls). Slow ones are
 * logged (diagnostics, always on: only carves over 4 ms print, the first 40 then every 50th). */
static void carve_note(LARGE_INTEGER t0, uintptr_t lo, uintptr_t hi, uintptr_t a, uintptr_t b) {
    static LARGE_INTEGER freq; static long slow; static double total;
    LARGE_INTEGER t1; QueryPerformanceCounter(&t1);
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    const double ms=(double)(t1.QuadPart-t0.QuadPart)*1000.0/(double)freq.QuadPart;
    if (ms<4.0) return;
    ++slow; total+=ms;
    if (slow<=40 || slow%50==0)
        printf("Memory: slow carve %.1f ms: a %" PRIu64 " KiB hole in a %" PRIu64 " MiB view (%ld slow, %.0f ms in all)\n",
               ms,(uint64_t)((b-a)>>10),(uint64_t)((hi-lo)>>20),slow,total);
}
/* Leaves [a,b) as exactly one unmapped placeholder; returns its region index. */
static size_t carve_host(uintptr_t a, uintptr_t b) {
    size_t first=region_index(a), last=first;
    if (first==region_count || regions[first].start>a) win_fail("guest range outside the reservation",a,b-a);
    while (last<region_count && regions[last].start<b) ++last;
    if (regions[last-1].end<b) win_fail("guest range outside the reservation",a,b-a);
    uintptr_t lo=regions[first].start, hi=regions[last-1].end;
    HostRegion left=regions[first], right=regions[last-1];
    int keep_left=left.mapped && lo<a, keep_right=right.mapped && b<hi;
    if (first==last-1 && !left.mapped && lo==a && hi==b) return first;
    ProtRun *runs=NULL; size_t nruns=0, capacity=0, left_runs=0;
    if (keep_left) left_runs=nruns=save_protections(lo,a,&runs,nruns,&capacity);
    if (keep_right) nruns=save_protections(b,hi,&runs,nruns,&capacity);
    LARGE_INTEGER carve_t0={0};
    if (keep_left || keep_right) QueryPerformanceCounter(&carve_t0);
    if (keep_left || keep_right) {
        carve_lo=lo; carve_hi=hi; carve_thread=GetCurrentThreadId();
        InterlockedIncrement(&carve_seq);
    }
    for (size_t i=first;i<last;++i) if (regions[i].mapped) {
        if (!UnmapViewOfFile2(GetCurrentProcess(),(void *)regions[i].start,MEM_PRESERVE_PLACEHOLDER))
            win_fail("UnmapViewOfFile2",regions[i].start,regions[i].end-regions[i].start);
    }
    if (last-first>1 && !VirtualFree((void *)lo,hi-lo,MEM_RELEASE|MEM_COALESCE_PLACEHOLDERS))
        win_fail("coalescing placeholders",lo,hi-lo);
    region_erase(first,last-first);
    region_insert(first,(HostRegion){lo,hi,0,0});
    size_t at=first;
    if (lo<a) {
        if (!VirtualFree((void *)lo,a-lo,MEM_RELEASE|MEM_PRESERVE_PLACEHOLDER)) win_fail("splitting a placeholder",lo,a-lo);
        regions[at].end=a;
        region_insert(at+1,(HostRegion){a,hi,0,0});
        if (keep_left) {
            regions[at].phys=left.phys; regions[at].mapped=1;
            view_map(&regions[at],PAGE_READWRITE);
            restore_protections(runs,0,left_runs);
        }
        ++at;
    }
    if (b<hi) {
        if (!VirtualFree((void *)a,b-a,MEM_RELEASE|MEM_PRESERVE_PLACEHOLDER)) win_fail("splitting a placeholder",a,b-a);
        regions[at].end=b;
        region_insert(at+1,(HostRegion){b,hi,0,0});
        if (keep_right) {
            regions[at+1].phys=right.phys+(b-right.start); regions[at+1].mapped=1;
            view_map(&regions[at+1],PAGE_READWRITE);
            restore_protections(runs,left_runs,nruns);
        }
    }
    if (keep_left || keep_right) { done_lo=lo; done_hi=hi; InterlockedIncrement(&carve_seq); }
    if (keep_left || keep_right) carve_note(carve_t0,lo,hi,a,b);
    free(runs);
    return at;
}
/* Large mappings become one view per 16 MiB (address-aligned), from Alex's fork (ec638b52): a partial
 * unmap remaps the rest of its view (carve_host), and the games free video memory in 1 MiB pieces from
 * the start of a 3-4 GB mapping (U3 loads and cutscene starts: 5-33 ms each here, ~16 ms on his PC,
 * seconds in all on a slow one). host_protect already works view by view. BB_VIEW_CHUNKS=0: one view. */
#define VIEW_CHUNK (UINT64_C(16)<<20)
static int view_chunks(void) {
    static int value=-1;
    if (value<0) { const char *v=getenv("BB_VIEW_CHUNKS"); value=!(v && v[0]=='0'); }
    return value;
}
static int host_map(uintptr_t address, uint64_t size, int prot, int reserved, uint64_t phys) {
    size_t i=carve_host(address,address+size);
    if (reserved) return 0;
    const uintptr_t end=address+size;
    const int chunks=view_chunks();
    for (uintptr_t at=address; at<end; ++i) {
        uintptr_t next=chunks ? (at+VIEW_CHUNK)&~(uintptr_t)(VIEW_CHUNK-1) : end;
        if (next>=end) next=end;
        else {
            if (!VirtualFree((void *)at,next-at,MEM_RELEASE|MEM_PRESERVE_PLACEHOLDER)) win_fail("splitting a placeholder",at,next-at);
            regions[i].end=next;
            region_insert(i+1,(HostRegion){next,end,0,0});
        }
        regions[i].phys=phys+(at-address); regions[i].mapped=1;
        view_map(&regions[i],win_prot(prot));
        at=next;
    }
    return 0;
}
static int host_unmap(uintptr_t address, uint64_t size) { carve_host(address,address+size); return 0; }
static int host_protect(uintptr_t address, uint64_t size, int prot) {
    DWORD protect=win_prot(prot), old;
    uintptr_t end=address+size;
    for (size_t i=region_index(address); i<region_count && regions[i].start<end; ++i) {
        if (!regions[i].mapped) continue;
        uintptr_t a=regions[i].start>address ? regions[i].start : address, b=regions[i].end<end ? regions[i].end : end;
        if (!VirtualProtect((void *)a,b-a,protect,&old)) return -1;
    }
    return 0;
}
/* Released pages read as zero when reused, like the memfd's punched holes. */
static void host_discard(uint64_t phys, uint64_t size) { memset(backing_base+phys,0,size); }
/* bbport (from BilalReloaded's Uncharted port, GPL v2): the section is only reserved; pages are
 * committed when the game allocates them (direct allocations, flexible maps), so Windows charges
 * the commit limit for the ~4.8 GB a game uses, not the whole 6+ GB pool at start. A full commit
 * made PCs with 16 GB and a small page file fail at start (error 1450) whenever other programs
 * were open. When the commit limit is reached, Windows grows a system-managed page file a moment
 * later: retry for up to 10 s. Committed pages stay committed (a section's cannot be decommitted). */
static int host_commit(uint64_t phys, uint64_t size) {
    for (int attempt=0;;++attempt) {
        if (VirtualAlloc(backing_base+phys,size,MEM_COMMIT,PAGE_READWRITE)) {
            if (attempt) printf("Runtime: committed %" PRIu64 " MiB of guest memory after %d retries (page file grew)\n",size>>20,attempt);
            return 0;
        }
        DWORD error=GetLastError();
        if (attempt==40 || (error!=ERROR_COMMITMENT_LIMIT && error!=ERROR_NOT_ENOUGH_MEMORY && error!=ERROR_NO_SYSTEM_RESOURCES && error!=ERROR_COMMITMENT_MINIMUM)) {
            fprintf(stderr,"Runtime: cannot commit %" PRIu64 " MiB of guest memory (error %lu); is the page file large enough?\n",size>>20,error);
            return -1;
        }
        if (!attempt) printf("Runtime: commit limit reached (%" PRIu64 " MiB of guest memory, error %lu): waiting for the page file to grow\n",size>>20,error);
        /* Not while holding the region table: every GPU upload and tracked-page fault waits on
         * it. The caller's range is claimed already (block or flexible bits). */
        int held=exclusive_depth==1;
        if (held) write_unlock();
        Sleep(250);
        if (held) write_lock();
    }
}
/* Direct memory occupies [0,POOL_SIZE) of the section, flexible memory [POOL_SIZE,+FLEX_SPAN). */
static int pool(void) {
    if (backing_base) return 0;
    runtime_memory_reserve();
    uint64_t bytes=POOL_SIZE+FLEX_SPAN;
    section=CreateFileMapping2(INVALID_HANDLE_VALUE,NULL,FILE_MAP_ALL_ACCESS,PAGE_EXECUTE_READWRITE,SEC_RESERVE,bytes,NULL,NULL,0);
    if (!section) { fprintf(stderr,"Runtime: cannot create %" PRIu64 " MiB of guest memory (error %lu); is the page file large enough?\n",bytes>>20,GetLastError()); return -1; }
    backing_base=MapViewOfFile3(section,GetCurrentProcess(),NULL,0,bytes,0,PAGE_READWRITE,NULL,0);
    return backing_base ? 0 : -1;
}
#else
/* Direct memory occupies [0,POOL_SIZE) of the memfd, flexible memory [POOL_SIZE,+FLEX_SPAN). */
static int pool(void) {
    if (pool_fd>=0) return 0;
    pool_fd=memfd_create("bb-guest-memory", MFD_CLOEXEC);
    if (pool_fd<0 || ftruncate(pool_fd,(off_t)(POOL_SIZE+FLEX_SPAN))) return -1;
    void *view=mmap(NULL,POOL_SIZE+FLEX_SPAN,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_NORESERVE,pool_fd,0);
    if (view==MAP_FAILED) return -1;
    backing_base=view;
    return 0;
}
/* Linux (2026-11-30): the PS4 user range is reserved as on Windows (runtime_memory_reserve above), before the GPU
 * driver and the other libraries load (probe.c): inaccessible address space, nothing committed. Guest mappings
 * replace parts of it with MAP_FIXED and guest unmaps put the reservation back, so no host allocation can land in
 * the range: before this the range was only "usually free" and a guest MAP_FIXED would silently have replaced any
 * host mapping there (the driver's, CUDA's, a heap's). A range already taken is reported and left as before. */
static int user_range_reserved;
static void describe_user_range_owner(void) {
    FILE *maps=fopen("/proc/self/maps","r");
    if (!maps) return;
    char line[512];
    unsigned shown=0;
    while (fgets(line,sizeof(line),maps) && shown<8) {
        unsigned long long from=0, to=0;
        if (sscanf(line,"%llx-%llx",&from,&to)!=2 || to<=USER_MIN || from>=USER_MAX) continue;
        fprintf(stderr,"Runtime:   taken in the PS4 range: %s",line);
        ++shown;
    }
    fclose(maps);
}
void runtime_memory_reserve(void) {
    if (user_range_reserved) return;
    void *p=mmap((void *)USER_MIN,USER_MAX-USER_MIN,PROT_NONE,
                 MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE|MAP_FIXED_NOREPLACE,-1,0);
    if (p==(void *)USER_MIN) { user_range_reserved=1; return; }
    if (p!=MAP_FAILED) munmap(p,USER_MAX-USER_MIN); /* a kernel without MAP_FIXED_NOREPLACE placed it elsewhere */
    fprintf(stderr,"Runtime: the PS4 address range %#llx-%#llx could not be reserved (%s): guest memory is mapped "
            "over whatever is free there, as before\n",(unsigned long long)USER_MIN,(unsigned long long)USER_MAX,
            p==MAP_FAILED ? strerror(errno) : "placed elsewhere");
    describe_user_range_owner();
}
int runtime_memory_wait_carve(uintptr_t address) { (void)address; return 0; } /* mmap replaces in place */
static int host_commit(uint64_t phys, uint64_t size) { (void)phys; (void)size; return 0; }
static int host_map(uintptr_t address, uint64_t size, int prot, int reserved, uint64_t phys) {
    void *mapped = !reserved
        ? mmap((void *)address,size,prot,MAP_SHARED|MAP_FIXED,pool_fd,(off_t)phys)
        : mmap((void *)address,size,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE|MAP_FIXED,-1,0);
    return mapped==MAP_FAILED ? -1 : 0;
}
static int host_unmap(uintptr_t address, uint64_t size) {
    if (!user_range_reserved) return munmap((void *)address,size);
    /* back to the reservation (runtime_memory_reserve), not a hole a host allocation could take */
    void *p=mmap((void *)address,size,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE|MAP_FIXED,-1,0);
    return p==MAP_FAILED ? -1 : 0;
}
static int host_protect(uintptr_t address, uint64_t size, int prot) { return mprotect((void *)address,size,prot); }
static void host_discard(uint64_t phys, uint64_t size) {
    fallocate(pool_fd,FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE,(off_t)phys,(off_t)size);
}
#endif
static void queue_hook(int kind, uintptr_t address, uint64_t size) {
    GpuRange hook = kind==HOOK_MAP ? hook_map : kind==HOOK_UNMAP ? hook_unmap : hook_invalidate;
    if (!hook) return;
    /* One unmap can cover many mappings (games map video memory in 1 MiB pieces). */
    if (pending_count==pending_capacity) {
        size_t capacity=pending_capacity ? pending_capacity*2 : 256;
        PendingHook *grown=realloc(pending,capacity*sizeof(*pending));
        if (!grown) { fputs("STOP: out of memory for GPU memory notifications\n",stderr); runtime_quit(21); }
        pending=grown; pending_capacity=capacity;
    }
    pending[pending_count++]=(PendingHook){kind,address,size};
}
/* bbport: the GPU hooks run one at a time, in the order they were queued. Several threads drain
 * the queue, and each popped one hook and ran it outside the lock: an UNMAP and the MAP of the
 * same range that followed it could run in the opposite order, and the GPU side then took live
 * memory for unmapped (code review 2026-11-01). Taken without the region lock held; nests on
 * one thread (a hook that maps memory). */
static pthread_mutex_t hook_mutex=PTHREAD_MUTEX_INITIALIZER;
static __thread unsigned hook_depth;
static void hooks_lock(void) { if (!hook_depth++) pthread_mutex_lock(&hook_mutex); }
static void hooks_unlock(void) { if (!--hook_depth) pthread_mutex_unlock(&hook_mutex); }
/* Runs queued GPU notifications; callers invoke it after dropping the lock. */
static void flush_hooks(void) {
    hooks_lock();
    for (;;) {
        write_lock();
        if (!pending_count) { write_unlock(); break; }
        PendingHook h=pending[0];
        memmove(pending,pending+1,--pending_count*sizeof(*pending));
        GpuRange hook = h.kind==HOOK_MAP ? hook_map : h.kind==HOOK_UNMAP ? hook_unmap : hook_invalidate;
        write_unlock();
        if (hook) hook(h.address,h.size);
    }
    hooks_unlock();
}
/* bbport (BB_UNMAP_V2=0: as before): memory leaves only after the GPU side forgot it. Only
 * sceKernelMunmap did that; releasing direct memory, batch unmaps and fixed maps over live
 * mappings told the GPU afterwards (release: after the pages were zeroed) or never (a fixed map
 * replacing a mapping), so GPU and copy threads could still read the range, and the GPU kept
 * caching the old contents (code review 2026-11-01). */
static size_t vma_index(uintptr_t a);
static int unmap_v2(void) {
    static int value=-1;
    if (value<0) { const char *v=getenv("BB_UNMAP_V2"); value=!(v && v[0]=='0'); }
    return value;
}
/* Tells the GPU side about every live mapping in [start,end) before the caller removes or
 * replaces it; called without the region lock (the hook waits for the GPU command thread). */
static int pre_unmap(uintptr_t start, uintptr_t end) {
    if (!hook_unmap || !unmap_v2() || start>=end) return 0;
    hooks_lock();
    for (uintptr_t at=start; at<end;) {
        uintptr_t found[32][2]; size_t n=0;
        read_lock();
        for (size_t i=vma_index(at); i<vma_count && vmas[i].start<end && n<32; ++i) {
            if (vmas[i].kind==KIND_RESERVED) continue;
            found[n][0]=vmas[i].start>at ? vmas[i].start : at;
            found[n][1]=vmas[i].end<end ? vmas[i].end : end;
            ++n;
        }
        read_unlock();
        if (!n) break;
        for (size_t i=0;i<n;++i) hook_unmap(found[i][0],found[i][1]-found[i][0]);
        at=found[n-1][1];
    }
    hooks_unlock();
    return 1;
}
/* An operation announced with pre_unmap failed (unallocated physical memory, the flexible
 * budget, a release that lost a race, a bad alignment): what is still
 * mapped in [start,end) is announced again, or the GPU side would take live memory for unmapped
 * and miss its CPU writes (code review 2026-11-04). Called with the region lock held, before
 * write_unlock, so the MAP is queued ahead of anything a later operation queues. */
static void reannounce_locked(uintptr_t start, uintptr_t end) {
    for (size_t i=vma_index(start); i<vma_count && vmas[i].start<end; ++i) {
        if (vmas[i].kind==KIND_RESERVED) continue;
        uintptr_t a=vmas[i].start>start ? vmas[i].start : start, b=vmas[i].end<end ? vmas[i].end : end;
        queue_hook(HOOK_MAP,a,b-a);
    }
}
static int flex_test(uint64_t page) { return (int)((flex_bitmap[page/64]>>(page%64))&1); }
static void flex_set(uint64_t first, uint64_t count, int used) {
    for (uint64_t p=first;p<first+count;++p) {
        if (used) flex_bitmap[p/64]|=UINT64_C(1)<<(p%64); else flex_bitmap[p/64]&=~(UINT64_C(1)<<(p%64));
    }
}
static uint64_t flex_alloc(uint64_t size) {
    uint64_t pages=size/PAGE, total=FLEX_SPAN/PAGE, run=0;
    for (uint64_t p=0;p<total;++p) {
        run = flex_test(p) ? 0 : run+1;
        if (run==pages) { flex_set(p+1-pages,pages,1); return POOL_SIZE+(p+1-pages)*PAGE; }
    }
    return UINT64_MAX;
}
static void flex_free(uint64_t phys, uint64_t size) {
    flex_set((phys-POOL_SIZE)/PAGE,size/PAGE,0);
    host_discard(phys,size);
}
static size_t vma_index(uintptr_t a) { /* first VMA with end > a */
    size_t lo=0, hi=vma_count;
    while (lo<hi) { size_t mid=(lo+hi)/2; if (vmas[mid].end<=a) lo=mid+1; else hi=mid; }
    return lo;
}
static int vma_insert(size_t at, Vma v) {
    if (vma_count==vma_capacity) {
        size_t capacity=vma_capacity ? vma_capacity*2 : 256;
        Vma *next=realloc(vmas,capacity*sizeof(*vmas));
        if (!next) return -1;
        vmas=next; vma_capacity=capacity;
    }
    memmove(vmas+at+1,vmas+at,(vma_count-at)*sizeof(*vmas));
    vmas[at]=v; ++vma_count; return 0;
}
static void vma_erase(size_t at, size_t n) {
    memmove(vmas+at,vmas+at+n,(vma_count-at-n)*sizeof(*vmas)); vma_count-=n;
}
static int split_at(uintptr_t a) {
    size_t i=vma_index(a);
    if (i==vma_count || vmas[i].start>=a) return 0;
    Vma right=vmas[i];
    right.start=a;
    /* Flexible mappings have a backing offset in the pool too (upstream issue #497, iannitram):
     * left alone, the right half wrote to and freed the left half's pages. */
    if (right.kind==KIND_DIRECT || right.kind==KIND_FLEXIBLE) right.phys+=a-vmas[i].start;
    vmas[i].end=a;
    return vma_insert(i+1,right);
}
/* Range [start,end) split on its edges; returns the first index inside it. */
static size_t carve(uintptr_t start, uintptr_t end, int *error) {
    *error = split_at(start) || split_at(end);
    return vma_index(start);
}
static int covered(uintptr_t start, uintptr_t end, int allow_reserved) {
    size_t i=vma_index(start); uintptr_t at=start;
    for (; at<end; ++i) {
        if (i==vma_count || vmas[i].start>at || (!allow_reserved && vmas[i].kind==KIND_RESERVED)) return 0;
        at=vmas[i].end;
    }
    return 1;
}
static int overlaps(uintptr_t start, uintptr_t end, int ignore_reserved) {
    for (size_t i=vma_index(start); i<vma_count && vmas[i].start<end; ++i)
        if (!ignore_reserved || vmas[i].kind!=KIND_RESERVED) return 1;
    return 0;
}
/* First-fit search in the PS4 user range, starting from the hint. */
static uintptr_t find_free(uintptr_t hint, uint64_t size, uint64_t alignment) {
    uintptr_t at=align_up(hint<USER_MIN ? USER_MIN : hint, alignment);
    for (size_t i=vma_index(at); at+size<=USER_MAX; ++i) {
        if (i==vma_count || vmas[i].start>=at+size) return at;
        at=align_up(vmas[i].end,alignment);
    }
    return 0;
}
static void drop_range(uintptr_t start, uintptr_t end) {
    int error; size_t i=carve(start,end,&error), n=0;
    while (i+n<vma_count && vmas[i+n].end<=end && vmas[i+n].start>=start) {
        if (vmas[i+n].kind==KIND_FLEXIBLE) {
            flexible_bytes-=vmas[i+n].end-vmas[i+n].start;
            flex_free(vmas[i+n].phys,vmas[i+n].end-vmas[i+n].start);
        }
        ++n;
    }
    vma_erase(i,n);
}
/* Places a host mapping; with MAP_FIXED it replaces what the guest had there. */
static int32_t place(void **inout, uint64_t size, int prot, int flags, uint64_t alignment,
                     int kind, int type, uint64_t phys) {
    uintptr_t address=(uintptr_t)*inout;
    if (flags & MAP_FIXED_FLAG) {
        if (!address || address%PAGE) return INVALID;
        if ((flags & MAP_NO_OVERWRITE) && overlaps(address,address+size,1)) return NO_MEMORY;
    } else {
        address=find_free(address,size,alignment);
        if (!address) return NO_MEMORY;
    }
    if (host_map(address,size,host_prot(prot),kind==KIND_RESERVED,phys)) return NO_MEMORY;
    void *mapped=(void *)address;
    drop_range(address,address+size);
    if (vma_insert(vma_index(address),(Vma){address,address+size,kind,prot,type,phys})) return NO_MEMORY;
    if (kind==KIND_FLEXIBLE) flexible_bytes+=size;
    if (kind!=KIND_RESERVED) queue_hook(HOOK_MAP,address,size);
    *inout=mapped;
    return 0;
}
static int block_type(uint64_t phys) {
    for (int i=0;i<LIMIT;++i)
        if (blocks[i].used && phys>=blocks[i].start && phys-blocks[i].start<blocks[i].size) return blocks[i].type;
    return -1;
}
static int direct_range_allocated(uint64_t phys, uint64_t size) {
    for (uint64_t at=phys; at<phys+size;) {
        int found=0;
        for (int i=0;i<LIMIT;++i) if (blocks[i].used && at>=blocks[i].start && at-blocks[i].start<blocks[i].size) {
            at=blocks[i].start+blocks[i].size; found=1; break;
        }
        if (!found) return 0;
    }
    return 1;
}

static ABI uint64_t direct_size(void) { return POOL_SIZE; }
static ABI int32_t direct_allocate(int64_t low, int64_t high, uint64_t size,
                                  uint64_t alignment, int type, int64_t *out) {
    if (!alignment) alignment = PAGE;
    if (!out || low < 0 || high < 0 || !size || size % PAGE || !valid_alignment(alignment) || type < 0 || type > 10)
        return INVALID;
    uint64_t end = (uint64_t)high < POOL_SIZE ? (uint64_t)high : POOL_SIZE;
    if ((uint64_t)low >= end || size > end - (uint64_t)low) return NO_SPACE;
    write_lock();
    if (pool()) { write_unlock(); return NO_MEMORY; }
    uint64_t start = align_up((uint64_t)low, alignment);
    int slot = -1;
    for (int i=0; i<LIMIT; ++i) if (!blocks[i].used) { slot=i; break; }
    for (;;) {
        if (slot<0 || start > end || size > end-start) { write_unlock(); return NO_SPACE; }
        int overlap = 0;
        for (int i=0; i<LIMIT; ++i) {
            Block b = blocks[i];
            if (b.used && start < b.start+b.size && b.start < start+size) {
                start = align_up(b.start+b.size, alignment); overlap = 1; break;
            }
        }
        if (!overlap) break;
    }
    /* Claimed before the commit: host_commit may drop the lock while the page file grows. */
    blocks[slot] = (Block){start, size, type, 1};
    if (host_commit(start, size)) { blocks[slot].used = 0; write_unlock(); return NO_MEMORY; }
    ++allocations; live_bytes += size;
    write_unlock();
    *out = (int64_t)start; /* guest memory: after unlocking (a GPU-tracked page faults; see the lock above) */
    printf("Runtime: direct allocation offset=0x%" PRIx64 ", size=%" PRIu64 " bytes, type=%d\n", start, size, type);
    return 0;
}
static int32_t map_direct_locked(void **out, uint64_t size, int prot, int flags, int64_t physical, uint64_t alignment) {
    if (!alignment) alignment=PAGE;
    if (!out || physical < 0 || (uint64_t)physical % PAGE || !size || size % PAGE || !valid_alignment(alignment) ||
        (prot & ~0x37)) return INVALID;
    if (!direct_range_allocated((uint64_t)physical,size)) return INVALID;
    int32_t result=place(out,size,prot,flags,alignment,KIND_DIRECT,block_type((uint64_t)physical),(uint64_t)physical);
    if (!result) ++maps;
    return result;
}
/* BB_MEMORY_LOG=1: every mapping call with its arguments and result (diagnostics). */
static int memory_log(void) {
    static int value=-1;
    if (value<0) { const char *v=getenv("BB_MEMORY_LOG"); value=v && v[0]=='1'; }
    return value;
}
static ABI int32_t direct_map(void **out, uint64_t size, int prot, int flags, int64_t physical, uint64_t alignment) {
    void *requested=out ? *out : NULL;
    /* Only a map that can replace a live mapping announces it: MAP_NO_OVERWRITE fails instead,
     * and the argument checks of map_direct_locked are made first (a failed map keeps it). */
    int announced=0;
    if ((flags & MAP_FIXED_FLAG) && !(flags & MAP_NO_OVERWRITE) && requested && size && !(size%PAGE) &&
        !((uintptr_t)requested%PAGE) && physical>=0 && !((uint64_t)physical%PAGE) && !(prot & ~0x37) &&
        (!alignment || valid_alignment(alignment)))
        announced=pre_unmap((uintptr_t)requested,(uintptr_t)requested+size);
    void *where=requested;
    write_lock();
    int32_t result=map_direct_locked(out ? &where : NULL,size,prot,flags,physical,alignment);
    if (result && announced) reannounce_locked((uintptr_t)requested,(uintptr_t)requested+size);
    write_unlock();
    if (out && !result) *out=where;
    flush_hooks();
    if (memory_log())
        printf("Memory: map direct want=%p size=0x%" PRIx64 " prot=0x%x flags=0x%x phys=0x%" PRIx64 " align=0x%" PRIx64 " -> %p result=0x%x\n",
               requested,size,prot,flags,(uint64_t)physical,alignment,out ? *out : NULL,(unsigned)result);
    else if (!result) printf("Runtime: mapped direct memory %p, size=%" PRIu64 ", prot=0x%x\n", *out, size, prot);
    return result;
}
static ABI int32_t direct_map_named(void **out, uint64_t size, int prot, int flags, int64_t physical,
                                    uint64_t alignment, const char *name) {
    (void)name; return direct_map(out,size,prot,flags,physical,alignment);
}
static int32_t unmap_locked(uintptr_t start, uint64_t size) {
    if (start%PAGE || !size) return INVALID;
    uint64_t end=start+align_up(size,PAGE);
    for (size_t i=vma_index(start); i<vma_count && vmas[i].start<end && !unmap_v2(); ++i)
        if (vmas[i].kind!=KIND_RESERVED) {
            uintptr_t a=vmas[i].start>start ? vmas[i].start : start, b=vmas[i].end<end ? vmas[i].end : end;
            queue_hook(HOOK_UNMAP,a,b-a);
        }
    for (size_t i=vma_index(start); i<vma_count && vmas[i].start<end; ++i) {
        uintptr_t a=vmas[i].start>start ? vmas[i].start : start, b=vmas[i].end<end ? vmas[i].end : end;
        if (host_unmap(a,b-a)) return INVALID;
    }
    drop_range(start,end);
    return 0;
}
static ABI int32_t direct_unmap(void *address, uint64_t size) {
    /* The GPU forgets the range before it disappears (as shadPS4's early GPU unmap). */
    int announced=0;
    if (unmap_v2()) {
        if (!((uintptr_t)address%PAGE) && size) announced=pre_unmap((uintptr_t)address,(uintptr_t)address+align_up(size,PAGE));
    } else if (hook_unmap && !((uintptr_t)address%PAGE) && size) {
        hook_unmap((uintptr_t)address,align_up(size,PAGE));
    }
    write_lock();
    size_t before=pending_count;
    int32_t result=unmap_locked((uintptr_t)address,size);
    pending_count=before; /* already notified above */
    if (result && announced) reannounce_locked((uintptr_t)address,(uintptr_t)address+align_up(size,PAGE));
    write_unlock();
    if (result && announced) flush_hooks();
    if (memory_log()) printf("Memory: unmap %p size=0x%" PRIx64 " result=0x%x\n",address,size,(unsigned)result);
    return result;
}
static ABI int32_t direct_release(uint64_t start, uint64_t size) {
    if (start % PAGE || size % PAGE) return INVALID;
    if (!size) return 0;
    uintptr_t (*ranges)[2]=NULL; size_t n=0;
    if (unmap_v2() && hook_unmap) {
        /* The guest ranges mapping the released pages, before the pages go (and are zeroed).
         * An invalid release is refused first: it must not make the GPU forget live ranges. */
        size_t capacity=0;
        read_lock();
        if (!direct_range_allocated(start,size)) { read_unlock(); return INVALID; }
        for (size_t i=0; i<vma_count; ++i) {
            const Vma *v=&vmas[i];
            uint64_t length=v->end-v->start;
            if (v->kind!=KIND_DIRECT || v->phys>=start+size || start>=v->phys+length) continue;
            uint64_t a=v->phys>start ? v->phys : start, b=v->phys+length<start+size ? v->phys+length : start+size;
            if (n==capacity) {
                capacity=capacity ? capacity*2 : 16;
                uintptr_t (*grown)[2]=realloc(ranges,capacity*sizeof(*ranges));
                if (!grown) { fputs("STOP: out of memory for GPU memory notifications\n",stderr); runtime_quit(21); }
                ranges=grown;
            }
            ranges[n][0]=v->start+(a-v->phys); ranges[n][1]=v->start+(b-v->phys); ++n;
        }
        read_unlock();
        for (size_t i=0;i<n;++i) pre_unmap(ranges[i][0],ranges[i][1]);
    }
    write_lock();
    if (!direct_range_allocated(start,size)) {
        /* Released by another thread between the check and here: what is still mapped stays known. */
        for (size_t i=0;i<n;++i) reannounce_locked(ranges[i][0],ranges[i][1]);
        write_unlock(); free(ranges);
        if (n) flush_hooks();
        return INVALID;
    }
    free(ranges);
    /* Mappings of released physical pages disappear with them. */
    for (size_t i=0; i<vma_count;) {
        Vma v=vmas[i];
        uint64_t length=v.end-v.start;
        if (v.kind==KIND_DIRECT && v.phys<start+size && start<v.phys+length) {
            uint64_t a=v.phys>start ? v.phys : start, b=v.phys+length<start+size ? v.phys+length : start+size;
            unmap_locked(v.start+(a-v.phys),b-a);
            i=vma_index(v.start);
            continue;
        }
        ++i;
    }
    for (int i=0; i<LIMIT; ++i) {
        Block *b=&blocks[i];
        if (!b->used || b->start>=start+size || start>=b->start+b->size) continue;
        uint64_t a=b->start>start ? b->start : start, e=b->start+b->size<start+size ? b->start+b->size : start+size;
        Block left=*b, right=*b;
        left.size=a-b->start; right.start=e; right.size=b->start+b->size-e;
        b->used=0;
        if (left.size) *b=left;
        if (right.size) for (int j=0;j<LIMIT;++j) if (!blocks[j].used) { blocks[j]=right; break; }
        live_bytes-=e-a;
    }
    host_discard(start,size); /* zero on reuse */
    write_unlock();
    flush_hooks();
    if (memory_log()) printf("Memory: release direct phys=0x%" PRIx64 " size=0x%" PRIx64 "\n",start,size);
    return 0;
}
static int32_t map_flexible_locked(void **inout, uint64_t size, int prot, int flags) {
    if (!inout || !size || size%PAGE || (prot & ~0x37)) return INVALID;
    if (flexible_bytes+size>FLEXIBLE_SIZE || pool()) return NO_MEMORY;
    uint64_t phys=flex_alloc(size);
    if (phys==UINT64_MAX) return NO_MEMORY;
    if (host_commit(phys,size)) { flex_set((phys-POOL_SIZE)/PAGE,size/PAGE,0); return NO_MEMORY; }
    int32_t result=place(inout,size,prot,flags,PAGE,KIND_FLEXIBLE,0,phys);
    if (result) flex_free(phys,size); else ++flexible_maps;
    return result;
}
static ABI int32_t map_flexible(void **inout, uint64_t size, int prot, int flags) {
    if (memory_log()) printf("Memory: map flexible want=%p size=0x%" PRIx64 " prot=0x%x flags=0x%x\n",inout ? *inout : NULL,size,prot,flags);
    /* As direct_map: announced only when the map can replace a live mapping, and re-announced
     * when it then fails (the flexible budget is checked under the lock). */
    void *requested=inout ? *inout : NULL;
    int announced=0;
    if ((flags & MAP_FIXED_FLAG) && !(flags & MAP_NO_OVERWRITE) && requested && size && !(size%PAGE) &&
        !((uintptr_t)requested%PAGE) && !(prot & ~0x37))
        announced=pre_unmap((uintptr_t)requested,(uintptr_t)requested+size);
    void *where=requested;
    write_lock();
    int32_t result=map_flexible_locked(inout ? &where : NULL,size,prot,flags);
    if (result && announced) reannounce_locked((uintptr_t)requested,(uintptr_t)requested+size);
    write_unlock();
    if (inout && !result) *inout=where;
    flush_hooks();
    if (!result) printf("Runtime: mapped flexible memory %p, size=%" PRIu64 ", prot=0x%x\n", *inout, size, prot);
    else fprintf(stderr,"Runtime: flexible map of %" PRIu64 " bytes failed (0x%x), in use=%" PRIu64 "\n",
                 size, (unsigned)result, flexible_bytes);
    return result;
}
static ABI int32_t map_flexible_named(void **inout, uint64_t size, int prot, int flags, const char *name) {
    (void)name; return map_flexible(inout,size,prot,flags);
}
static ABI int32_t release_flexible(void *address, uint64_t size) { return direct_unmap(address,size); }
static ABI int32_t reserve_range(void **inout, uint64_t size, int flags, uint64_t alignment) {
    if (!alignment) alignment=PAGE;
    if (!inout || !size || size%PAGE || !valid_alignment(alignment)) return INVALID;
    /* The guest's address in and out around the lock (as direct_map). */
    void *where=*inout;
    if (memory_log()) printf("Memory: reserve want=%p size=0x%" PRIx64 " flags=0x%x align=0x%" PRIx64 "\n",where,size,flags,alignment);
    write_lock();
    if ((flags & MAP_FIXED_FLAG) && overlaps((uintptr_t)where,(uintptr_t)where+size,0)) {
        write_unlock(); return NO_MEMORY;
    }
    int32_t result=place(&where,size,0,flags,alignment,KIND_RESERVED,0,0);
    write_unlock();
    if (!result) { *inout=where; printf("Runtime: reserved virtual range %p, size=%" PRIu64 "\n", where, size); }
    return result;
}
static int32_t protect_locked(uintptr_t start, uint64_t size, int prot, int type) {
    uintptr_t end=start+align_up(size,PAGE);
    start&=~(uintptr_t)(PAGE-1);
    if ((prot & ~0x37) || !covered(start,end,0)) return INVALID;
    if (host_protect(start,end-start,host_prot(prot))) return INVALID;
    int error; size_t i=carve(start,end,&error);
    if (error) return NO_MEMORY;
    for (; i<vma_count && vmas[i].start<end; ++i) { vmas[i].prot=prot; if (type>=0) vmas[i].type=type; }
    queue_hook(HOOK_INVALIDATE,start,end-start);
    ++protects;
    return 0;
}
static ABI int32_t kernel_mprotect(const void *address, uint64_t size, int prot) {
    write_lock();
    int32_t result=protect_locked((uintptr_t)address,size,prot,-1);
    write_unlock();
    flush_hooks();
    if (memory_log()) printf("Memory: mprotect %p size=0x%" PRIx64 " prot=0x%x result=0x%x\n",address,size,prot,(unsigned)result);
    return result;
}
static ABI int32_t query_protection(void *address, void **start, void **end, uint32_t *prot) {
    read_lock();
    size_t i=vma_index((uintptr_t)address);
    if (i==vma_count || vmas[i].start>(uintptr_t)address || vmas[i].kind==KIND_RESERVED) {
        read_unlock(); return ACCESS;
    }
    /* Report the whole contiguous run with identical protection. */
    size_t first=i, last=i;
    while (first && vmas[first-1].end==vmas[first].start && vmas[first-1].kind!=KIND_RESERVED && vmas[first-1].prot==vmas[i].prot) --first;
    while (last+1<vma_count && vmas[last+1].start==vmas[last].end && vmas[last+1].kind!=KIND_RESERVED && vmas[last+1].prot==vmas[i].prot) ++last;
    const uintptr_t run_start=vmas[first].start, run_end=vmas[last].end;
    const uint32_t run_prot=(uint32_t)vmas[i].prot;
    __atomic_add_fetch(&queries,1,__ATOMIC_RELAXED);
    read_unlock();
    if (start) *start=(void *)run_start;
    if (end) *end=(void *)run_end;
    if (prot) *prot=run_prot;
    return 0;
}
static ABI int32_t virtual_query(const void *address, int flags, VirtualQueryInfo *info, uint64_t info_size) {
    if (!info || info_size!=sizeof(*info)) return INVALID;
    read_lock();
    size_t i=vma_index((uintptr_t)address);
    if (i==vma_count || (vmas[i].start>(uintptr_t)address && !(flags & 1))) { read_unlock(); return ACCESS; }
    Vma v=vmas[i];
    __atomic_add_fetch(&queries,1,__ATOMIC_RELAXED);
    read_unlock();
    VirtualQueryInfo result;
    memset(&result,0,sizeof(result));
    result.start=v.start; result.end=v.end;
    result.offset=v.kind==KIND_DIRECT ? v.phys : 0;
    result.protection=v.prot; result.memory_type=v.type;
    result.flags=(v.kind==KIND_FLEXIBLE ? 1u : 0) | (v.kind==KIND_DIRECT ? 2u : 0) | (v.kind!=KIND_RESERVED ? 16u : 0);
    strcpy(result.name, v.kind==KIND_RESERVED ? "reserved" : v.kind==KIND_DIRECT ? "direct" : "flexible");
    memcpy(info,&result,sizeof(result));
    return 0;
}
static ABI int32_t direct_memory_type(uint64_t phys, int *type, void **start, void **end) {
    read_lock();
    for (int i=0;i<LIMIT;++i) if (blocks[i].used && phys>=blocks[i].start && phys-blocks[i].start<blocks[i].size) {
        const Block b=blocks[i];
        read_unlock();
        if (type) *type=b.type;
        if (start) *start=(void *)(uintptr_t)b.start;
        if (end) *end=(void *)(uintptr_t)(b.start+b.size);
        return 0;
    }
    read_unlock();
    return ACCESS;
}
static ABI int32_t batch_map2(BatchEntry *entries, int count, int *processed, int flags) {
    if (!entries || count<0) return INVALID;
    /* The entries are guest memory: read before the lock, their results written after it (as direct_map). */
    BatchEntry *copy=count ? malloc((size_t)count*sizeof(*copy)) : NULL;
    if (count && !copy) return NO_MEMORY;
    if (count) memcpy(copy,entries,(size_t)count*sizeof(*copy));
    int32_t result=0; int done=0;
    const int per_entry=unmap_v2();
    if (!per_entry) write_lock();
    for (; done<count; ++done) {
        BatchEntry *e=&copy[done];
        const uintptr_t first=(uintptr_t)e->start, last=first+align_up(e->length,PAGE);
        int announced=0;
        if (per_entry) {
            /* Maps are fixed here (or MAP_FIXED): what they replace is announced like an unmap
             * (not for MAP_NO_OVERWRITE or a size the map refuses anyway; see direct_map). */
            const int map=(e->operation==0 || e->operation==3) && (flags & MAP_FIXED_FLAG) &&
                          !(flags & MAP_NO_OVERWRITE) && !(e->length%PAGE);
            if ((e->operation==1 || map) && e->length && !(first%PAGE))
                announced=pre_unmap(first,last);
            write_lock();
        }
        if (memory_log())
            printf("Memory: batch op=%d start=%p length=0x%" PRIx64 " offset=0x%" PRIx64 " prot=0x%x type=%d flags=0x%x\n",
                   (int)e->operation,e->start,(uint64_t)e->length,(uint64_t)e->offset,(unsigned)(uint8_t)e->prot,(int)e->type,flags);
        void *where=e->start;
        switch (e->operation) {
        case 0: result=map_direct_locked(&where,e->length,(uint8_t)e->prot,flags,(int64_t)e->offset,0); break;
        case 1: result=unmap_locked((uintptr_t)where,e->length); break;
        case 2: result=protect_locked((uintptr_t)where,e->length,(uint8_t)e->prot,-1); break;
        case 3: result=map_flexible_locked(&where,e->length,(uint8_t)e->prot,flags); break;
        case 4: result=protect_locked((uintptr_t)where,e->length,(uint8_t)e->prot,e->type); break;
        default: result=INVALID;
        }
        if (result && announced) reannounce_locked(first,last);
        if (per_entry) write_unlock();
        if (!result) e->start=where;
        if (result) break;
    }
    if (!per_entry) write_unlock();
    for (int i=0;i<done;++i) entries[i].start=copy[i].start;
    free(copy);
    flush_hooks();
    if (processed) *processed=done;
    return result;
}
static ABI int32_t batch_map(BatchEntry *entries, int count, int *processed) {
    return batch_map2(entries,count,processed,MAP_FIXED_FLAG);
}
static const RuntimeExport exports[]={
    {"sceKernelGetDirectMemorySize",direct_size}, {"sceKernelAllocateDirectMemory",direct_allocate},
    {"sceKernelMapDirectMemory",direct_map}, {"sceKernelMapNamedDirectMemory",direct_map_named},
    {"sceKernelReleaseDirectMemory",direct_release}, {"sceKernelMunmap",direct_unmap}, {"munmap",direct_unmap},
    {"sceKernelMapFlexibleMemory",map_flexible}, {"sceKernelMapNamedFlexibleMemory",map_flexible_named},
    {"sceKernelReleaseFlexibleMemory",release_flexible}, {"sceKernelReserveVirtualRange",reserve_range},
    {"sceKernelMprotect",kernel_mprotect}, {"sceKernelQueryMemoryProtection",query_protection},
    {"sceKernelVirtualQuery",virtual_query}, {"sceKernelGetDirectMemoryType",direct_memory_type},
    {"sceKernelBatchMap",batch_map}, {"sceKernelBatchMap2",batch_map2},
};
uintptr_t runtime_memory_resolve(const char *name) {
    /* Direct-memory NIDs are exercised by test_runtime.c before names are loaded. */
    if (!strcmp(name, "pO96TwzOm5E#p#J")) return (uintptr_t)direct_size;
    if (!strcmp(name, "rTXw65xmLIA#p#J")) return (uintptr_t)direct_allocate;
    if (!strcmp(name, "L-Q3LEjIbgA#p#J")) return (uintptr_t)direct_map;
    if (!strcmp(name, "MBuItvba6z8#p#J")) return (uintptr_t)direct_release;
    if (!strcmp(name, "cQke9UuBQOk#p#J")) return (uintptr_t)direct_unmap;
    return RUNTIME_LOOKUP(exports,name);
}
/* Host-owned memory the guest can see (image, stacks, trampolines) lives in
 * [LOW_MIN, USER_MIN): PS4 code packs pointers into 40-bit fields. */
#define LOW_MIN UINT64_C(0x0800000000)
static uintptr_t low_next=LOW_MIN;
void *runtime_low_map(size_t size, int prot) {
    size=align_up(size,PAGE);
    write_lock();
#ifdef _WIN32
    void *p=NULL;
    while (!p && low_next+size<=USER_MIN) {
        p=VirtualAlloc((void *)low_next,size,MEM_RESERVE|MEM_COMMIT,win_prot(prot));
        low_next+=size+UINT64_C(65536); /* unmapped gap catches overruns; allocation granularity */
    }
    write_unlock();
    return p;
#else
    void *p=MAP_FAILED;
    while (low_next+size<=USER_MIN) {
        p=mmap((void *)low_next,size,prot,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE,-1,0);
        low_next+=size+PAGE; /* unmapped gap catches overruns */
        if (p!=MAP_FAILED) break;
    }
    write_unlock();
    return p==MAP_FAILED ? NULL : p;
#endif
}
/* The main executable where the PS4 loads it (0x400000), else as low as possible below 2 GiB:
 * Uncharted's TGenericOffsetPtr tables cover pointers into the executable as [0, 2 GiB) and
 * assert (save games, level loads) for an image at 0x800000000. NULL if nothing is free. */
#define IMAGE_MIN UINT64_C(0x400000)
#define IMAGE_LIMIT UINT64_C(0x80000000)
void *runtime_image_map(size_t size, int prot) {
    size=align_up(size,UINT64_C(65536));
    write_lock();
    void *p=NULL;
    for (uintptr_t at=IMAGE_MIN; !p && at+size<=IMAGE_LIMIT; at+=UINT64_C(0x100000)) {
#ifdef _WIN32
        p=VirtualAlloc((void *)at,size,MEM_RESERVE|MEM_COMMIT,win_prot(prot));
#else
        p=mmap((void *)at,size,prot,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE,-1,0);
        if (p==MAP_FAILED) p=NULL;
#endif
    }
    write_unlock();
    return p;
}
/* ---- Thunk memory near the image ----
 * Hooks jump between the game's code and their thunks or stubs with rel32 jumps, and stubs reach
 * their data RIP-relative, so all of it must lie within 2 GiB of the whole image. One pool is
 * reserved right after the image is mapped, before the GPU starts, and every hook takes its
 * pages from it. bbport: each hook used to look for its own 64 KiB block when it was installed,
 * after the GPU had started; the Radeon driver takes the free space between the image and 2 GiB
 * when it starts (how much differs from start to start), so on a Radeon 0 to all of the hooks
 * were silently left out (AMD test PC 2026-11-17: callbacks, mouse look, job wait, shader
 * bindings, movie). */
#define NEAR_POOL_SIZE ((size_t)1 << 20)    /* the hooks take about 30 pages */
#define NEAR_REACH UINT64_C(0x7ff00000)     /* rel32 reach with room to spare */
static unsigned char *near_pool;
static size_t near_pool_used;
void runtime_near_image_reserve(const unsigned char *image, uint64_t size) {
#ifdef _WIN32
    if (near_pool) return;
    const uintptr_t start=(uintptr_t)image, end=start+size;
    MEMORY_BASIC_INFORMATION mbi;
    uint64_t free_bytes=0, largest=0;
    /* The nearest free block from 32 MiB above the image (where the hooks' blocks were before; the
     * space right after the image stays for the stubs reserved after this), else the nearest below
     * it: every free region in reach is looked at. */
    for (uintptr_t at=(end+(UINT64_C(32)<<20)+0xffff)&~(uintptr_t)0xffff;
         !near_pool && at+NEAR_POOL_SIZE-start<=NEAR_REACH && VirtualQuery((void *)at,&mbi,sizeof(mbi))==sizeof(mbi);) {
        const uintptr_t region_end=(uintptr_t)mbi.BaseAddress+mbi.RegionSize;
        if (mbi.State==MEM_FREE) {
            free_bytes+=region_end-at; if (region_end-at>largest) largest=region_end-at;
            if (region_end-at>=NEAR_POOL_SIZE)
                near_pool=VirtualAlloc((void *)at,NEAR_POOL_SIZE,MEM_RESERVE|MEM_COMMIT,PAGE_EXECUTE_READWRITE);
        }
        if (region_end<=at) break;
        at=(region_end+0xffff)&~(uintptr_t)0xffff;
    }
    if (!near_pool) {
        uintptr_t best=0;
        const uintptr_t low=end>NEAR_REACH+0x10000 ? ((end-NEAR_REACH+0xffff)&~(uintptr_t)0xffff) : 0x10000;
        for (uintptr_t at=low; at+NEAR_POOL_SIZE<=start && VirtualQuery((void *)at,&mbi,sizeof(mbi))==sizeof(mbi);) {
            uintptr_t region_end=(uintptr_t)mbi.BaseAddress+mbi.RegionSize;
            if (region_end>start) region_end=start;
            if (mbi.State==MEM_FREE && region_end>at) {
                free_bytes+=region_end-at; if (region_end-at>largest) largest=region_end-at;
                if (region_end-at>=NEAR_POOL_SIZE) best=(region_end-NEAR_POOL_SIZE)&~(uintptr_t)0xffff;
            }
            if (region_end<=at) break;
            at=(region_end+0xffff)&~(uintptr_t)0xffff;
        }
        if (best)
            near_pool=VirtualAlloc((void *)best,NEAR_POOL_SIZE,MEM_RESERVE|MEM_COMMIT,PAGE_EXECUTE_READWRITE);
    }
    if (near_pool) {
        const int64_t offset=(int64_t)((uintptr_t)near_pool-start);
        printf("Thunk memory: %zu KiB %s the image (%s%" PRId64 " MiB), reserved before the GPU started\n",
               NEAR_POOL_SIZE>>10,offset<0 ? "below" : "above",offset<0 ? "-" : "+",(offset<0 ? -offset : offset)>>20);
    } else {
        printf("WARNING: no memory free within 2 GiB of the game's code (%" PRIu64 " MiB free in pieces, largest %"
               PRIu64 " KiB): the port's hooks into the game (mouse look, job wait, shader bindings, movies and "
               "more) are left out\n",free_bytes>>20,largest>>10);
        fprintf(stderr,"WARNING: no memory free within 2 GiB of the game's code: the port's hooks are left out\n");
    }
#else
    /* Linux: the same places, taken with MAP_FIXED_NOREPLACE (it fails where anything is mapped): the first free
     * 64 KiB-aligned block from 32 MiB above the image, else the nearest one below it. */
    if (near_pool) return;
    const uintptr_t start=(uintptr_t)image, end=start+size;
    for (uintptr_t at=(end+(UINT64_C(32)<<20)+0xffff)&~(uintptr_t)0xffff;
         !near_pool && at+NEAR_POOL_SIZE-start<=NEAR_REACH; at+=0x10000) {
        void *p=mmap((void *)at,NEAR_POOL_SIZE,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE,-1,0);
        if (p!=MAP_FAILED) near_pool=p;
    }
    const uintptr_t low=end>NEAR_REACH+0x10000 ? ((end-NEAR_REACH+0xffff)&~(uintptr_t)0xffff) : 0x10000;
    for (uintptr_t at=start>=NEAR_POOL_SIZE ? ((start-NEAR_POOL_SIZE)&~(uintptr_t)0xffff) : 0;
         !near_pool && at>=low; at-=0x10000) {
        void *p=mmap((void *)at,NEAR_POOL_SIZE,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE,-1,0);
        if (p!=MAP_FAILED) near_pool=p;
    }
    if (near_pool) {
        const int64_t offset=(int64_t)((uintptr_t)near_pool-start);
        printf("Thunk memory: %zu KiB %s the image (%s%" PRId64 " MiB), reserved before the GPU started\n",
               NEAR_POOL_SIZE>>10,offset<0 ? "below" : "above",offset<0 ? "-" : "+",(offset<0 ? -offset : offset)>>20);
    } else {
        printf("WARNING: no memory free within 2 GiB of the game's code: the port's hooks into the game (mouse look, "
               "job wait, shader bindings, movies and more) are left out\n");
        fprintf(stderr,"WARNING: no memory free within 2 GiB of the game's code: the port's hooks are left out\n");
    }
#endif
}
/* The hooks' thunk pool holds `address` (for the reports: probe.c describe_address). */
int runtime_near_image_owns(uintptr_t address) {
    return near_pool && address-(uintptr_t)near_pool<NEAR_POOL_SIZE;
}
void *runtime_near_image_alloc(size_t size) {
    size=size ? (size+4095)&~(size_t)4095 : 4096;   /* whole pages: a hook may change its page's protection */
    size_t used=__atomic_load_n(&near_pool_used,__ATOMIC_RELAXED);
    do {
        if (!near_pool || size>NEAR_POOL_SIZE-used) {
            if (near_pool) printf("WARNING: thunk memory used up (%zu of %zu KiB; %zu KiB more wanted)\n",
                                  used>>10,NEAR_POOL_SIZE>>10,size>>10);
            return NULL;
        }
    } while (!__atomic_compare_exchange_n(&near_pool_used,&used,used+size,1,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED));
    return near_pool+used;
}
/* ---- GPU library interface (gpu/shim/bbgpu.cpp) ---- */
/* Optimizations switched off at run time (diagnostics): the number in the file named by
 * BB_TOGGLE_FILE, re-read every 250 ms. Bits: 1 region cache, 2 fetch shader cache,
 * 4 page tracking early exit, 8 pending-op poll limit, 16 threaded Vulkan recording,
 * 32 texture descriptor cache, 64 lock-free upload check, 128 image lookup cache,
 * 256 buffer uploads on the recording thread, 512 barrier tracker insert memo,
 * 1024 texture binding memo, 2048 page-granular read tracking for barriers,
 * 4096 resource sharps read by the draw-preparation workers,
 * 8192 prepared draws from the draw-preparation workers,
 * 16384 small read-only buffer copies on the recording thread,
 * 32768 hot pages (opt-in with BB_HOT_PAGES=1),
 * 65536 unprotect the 256 KiB window around a guest write fault (BB_FAULT_WINDOW KiB),
 * 131072 large guest memory copies split across copy threads (BB_COPY_THREADS),
 * 262144 with BB_ASYNC_FENCES=1: wait for guest copies at fences again,
 * 524288 small guest copies batched for the copy threads instead of the recording thread,
 * 1073741824 the lock-free UpdateImage path for clean, tracked images. */
/* Bits 32 and up: the draw pipeline and related GPU thread work (gpu/shim/bbport_toggles.h). */
uint64_t runtime_disabled_optimizations;
/* A second number in the file: more toggles (gpu/shim/bbport_toggles.h, BbToggle::Disabled2). */
uint64_t runtime_disabled_optimizations2;
/* Speculative readers of guest memory (GPU draw-preparation workers) register a recovery
 * point: a fault on that thread jumps back to it instead of terminating (probe.c). */
__thread sigjmp_buf *runtime_fault_recover;
static void *toggle_watcher(void *path) {
    for (unsigned long long last=ULLONG_MAX,last2=ULLONG_MAX;;) {
        FILE *f=fopen(path,"r");
        unsigned long long value=0,value2=0;
        if (f) {
            const int n=fscanf(f,"%llu %llu",&value,&value2);
            if (n<1) value=0;
            if (n<2) value2=0;
            fclose(f);
        }
        if (value!=last || value2!=last2) {
            __atomic_store_n(&runtime_disabled_optimizations,(uint64_t)value,__ATOMIC_RELEASE);
            __atomic_store_n(&runtime_disabled_optimizations2,(uint64_t)value2,__ATOMIC_RELEASE);
            printf("Runtime: disabled optimizations mask=%llu %llu\n",value,value2);
            last=value;
            last2=value2;
        }
#ifdef _WIN32
        compat_sleep_ns(250000000);
#else
        struct timespec t={0,250000000}; nanosleep(&t,NULL);
#endif
    }
    return NULL;
}
void runtime_memory_set_gpu_hooks(GpuRange map, GpuRange unmap, GpuRange invalidate) {
    const char *toggles=getenv("BB_TOGGLE_FILE");
    static pthread_t watcher;
    if (toggles && !watcher) pthread_create(&watcher,NULL,toggle_watcher,(void *)toggles);
    write_lock();
    hook_map=map; hook_unmap=unmap; hook_invalidate=invalidate;
    for (size_t i=0;i<vma_count;++i) if (vmas[i].kind!=KIND_RESERVED) queue_hook(HOOK_MAP,vmas[i].start,vmas[i].end-vmas[i].start);
    write_unlock();
    flush_hooks();
}
/* Writes through the backing view; 0 when part of the range has no backing. */
/* Reads guest memory through the backing mapping: pages protected for GPU tracking do not fault
 * (the GPU threads snapshot guest data there, BufferCache baselines). 0 outside mapped memory. */
int runtime_memory_read_backing(uintptr_t address, void *out, uint64_t size) {
    read_lock();
    int ok=1;
    for (uintptr_t at=address, end=address+size; at<end && ok;) {
        size_t i=vma_index(at);
        if (i==vma_count || vmas[i].start>at || vmas[i].kind==KIND_RESERVED) { ok=0; break; }
        uint64_t n=(vmas[i].end<end ? vmas[i].end : end)-at;
        memcpy((unsigned char *)out+(at-address),backing_base+vmas[i].phys+(at-vmas[i].start),n);
        at+=n;
    }
    read_unlock();
    return ok;
}
int runtime_memory_write_backing(uintptr_t address, const void *data, uint64_t size) {
    read_lock();
    int ok=1;
    for (uintptr_t at=address, end=address+size; at<end && ok;) {
        size_t i=vma_index(at);
        if (i==vma_count || vmas[i].start>at || vmas[i].kind==KIND_RESERVED) { ok=0; break; }
        uint64_t n=(vmas[i].end<end ? vmas[i].end : end)-at;
        memcpy(backing_base+vmas[i].phys+(at-vmas[i].start),(const unsigned char *)data+(at-address),n);
        at+=n;
    }
    read_unlock();
    return ok;
}
/* Writes `data` only where guest memory still holds `expected`, per aligned 8-byte word (byte by
 * byte at unaligned edges), each with a compare-exchange: a guest write that lands while the
 * merge runs is kept, not overwritten (the GPU's landing of a shared page, buffer_cache.cpp). */
static void merge_bytes(unsigned char *dst, const unsigned char *expected, const unsigned char *data,
                        uint64_t n) {
    uint64_t i=0;
    for (; i<n && ((uintptr_t)(dst+i)&7); ++i) {
        unsigned char want=expected[i];
        __atomic_compare_exchange_n(dst+i,&want,data[i],0,__ATOMIC_SEQ_CST,__ATOMIC_RELAXED);
    }
    for (; i+8<=n; i+=8) {
        uint64_t want, value;
        memcpy(&want,expected+i,8);
        memcpy(&value,data+i,8);
        if (want!=value)
            __atomic_compare_exchange_n((uint64_t *)(dst+i),&want,value,0,__ATOMIC_SEQ_CST,__ATOMIC_RELAXED);
    }
    for (; i<n; ++i) {
        unsigned char want=expected[i];
        __atomic_compare_exchange_n(dst+i,&want,data[i],0,__ATOMIC_SEQ_CST,__ATOMIC_RELAXED);
    }
}
int runtime_memory_merge_backing(uintptr_t address, const void *expected, const void *data, uint64_t size) {
    read_lock();
    int ok=1;
    for (uintptr_t at=address, end=address+size; at<end && ok;) {
        size_t i=vma_index(at);
        if (i==vma_count || vmas[i].start>at || vmas[i].kind==KIND_RESERVED) { ok=0; break; }
        uint64_t n=(vmas[i].end<end ? vmas[i].end : end)-at;
        merge_bytes(backing_base+vmas[i].phys+(at-vmas[i].start),
                    (const unsigned char *)expected+(at-address),(const unsigned char *)data+(at-address),n);
        at+=n;
    }
    read_unlock();
    return ok;
}
/* Per-thread cache of recently found regions for the GPU's per-draw queries:
 * entries hold for as long as the table generation they were read at. */
typedef struct { uint64_t generation; uintptr_t start, end; int kind; } CachedRegion;
static __thread CachedRegion region_cache[8];
static __thread unsigned region_cache_next;
/* BB_REGION_CACHE=0 turns it off. */
static int region_cache_enabled(void) {
    static int value=-1;
    if (value<0) { const char *v=getenv("BB_REGION_CACHE"); value=!(v && v[0]=='0'); }
    return value;
}
/* BB_REGION_CACHE_CHECK=1 (diagnosis, U2 train flicker 2026-11-02): every hit is looked up again under the lock and
 * compared; a different region at the same table generation is a wrong answer, a changed generation a hit used while
 * the table changed. */
static int region_cache_check(void) {
    static int value=-1;
    if (value<0) { const char *v=getenv("BB_REGION_CACHE_CHECK"); value=v && v[0]=='1'; }
    return value;
}
static void check_cached_region(const CachedRegion *c, uintptr_t address) {
    static long hits, wrong, raced;
    read_lock();
    const uint64_t now=__atomic_load_n(&table_generation,__ATOMIC_ACQUIRE);
    const size_t i=vma_index(address);
    const int found=i<vma_count && vmas[i].start<=address;
    const uintptr_t s=found ? vmas[i].start : 0, e=found ? vmas[i].end : 0;
    const int kind=found ? vmas[i].kind : -1;
    read_unlock();
    const long n=__atomic_add_fetch(&hits,1,__ATOMIC_RELAXED);
    if (now!=c->generation) {
        const long r=__atomic_add_fetch(&raced,1,__ATOMIC_RELAXED);
        if (r<=20 || !(r & (r-1)))
            printf("Region cache check: hit used while the table changed (#%ld of %ld hits): %#" PRIxPTR " cached [%#" PRIxPTR ",%#" PRIxPTR ") kind %d gen %" PRIu64 ", now [%#" PRIxPTR ",%#" PRIxPTR ") kind %d gen %" PRIu64 "\n",
                   r,n,address,c->start,c->end,c->kind,c->generation,s,e,kind,now);
    } else if (!found || s!=c->start || e!=c->end || kind!=c->kind) {
        const long w=__atomic_add_fetch(&wrong,1,__ATOMIC_RELAXED);
        if (w<=50 || !(w & (w-1)))
            printf("Region cache check: WRONG (#%ld of %ld hits): %#" PRIxPTR " cached [%#" PRIxPTR ",%#" PRIxPTR ") kind %d, table [%#" PRIxPTR ",%#" PRIxPTR ") kind %d, gen %" PRIu64 "\n",
                   w,n,address,c->start,c->end,c->kind,s,e,kind,now);
    }
    if (!(n & ((1L<<24)-1))) printf("Region cache check: %ld hits, %ld wrong, %ld used while the table changed\n",n,wrong,raced);
}
static const CachedRegion *cached_region(uintptr_t address) {
    if (!region_cache_enabled()) return NULL;
    uint64_t generation=__atomic_load_n(&table_generation,__ATOMIC_ACQUIRE);
    if (generation & 1) return NULL;
    for (unsigned i=0;i<8;++i) {
        const CachedRegion *c=&region_cache[i];
        if (c->generation==generation && c->end && c->start<=address && address<c->end) {
            if (region_cache_check()) check_cached_region(c,address);
            return c;
        }
    }
    return NULL;
}
/* Called under the read lock after a lookup of address. */
static void cache_region(size_t i) {
    uint64_t generation=__atomic_load_n(&table_generation,__ATOMIC_ACQUIRE);
    if (i==vma_count || (generation & 1)) return;
    region_cache[region_cache_next++ % 8]=(CachedRegion){generation,vmas[i].start,vmas[i].end,vmas[i].kind};
}
/* Mapped length from address, up to size, across adjacent mappings. */
/* BB_TOGGLE_FILE second number: 128 / 256 / 512 = no region cache for runtime_memory_clamp / _region / _is_mapped
 * alone (diagnosis, U2 train flicker 2026-11-02). */
uint64_t runtime_memory_clamp(uintptr_t address, uint64_t size) {
    const CachedRegion *c=(runtime_disabled_optimizations & 1) || (runtime_disabled_optimizations2 & 128) ? NULL : cached_region(address);
    if (c && c->kind!=KIND_RESERVED && size<=c->end-address) return size;
    read_lock();
    { size_t i=vma_index(address); if (i<vma_count && vmas[i].start<=address) cache_region(i); }
    uint64_t length=0;
    for (size_t i=vma_index(address); i<vma_count && length<size; ++i) {
        if (vmas[i].start>address+length || vmas[i].kind==KIND_RESERVED) break;
        length=vmas[i].end-address;
    }
    read_unlock();
    return length<size ? length : size;
}
/* Region around address: [start,end) mapped or a gap; 0 past the last mapping. */
int runtime_memory_region(uintptr_t address, uintptr_t *start, uintptr_t *end, int *mapped) {
    const CachedRegion *c=(runtime_disabled_optimizations & 1) || (runtime_disabled_optimizations2 & 256) ? NULL : cached_region(address);
    if (c) {
        /* BB_REGION_FENCE (diagnosis, U2 train flicker 2026-11-02): 1 = a full fence on a hit, 2 = the read lock
         * taken and dropped on a hit (the answer still from the cache). */
        static int fence=-1;
        if (fence<0) { const char *v=getenv("BB_REGION_FENCE"); fence=v ? atoi(v) : 0; }
        if (fence==1) __atomic_thread_fence(__ATOMIC_SEQ_CST);
        else if (fence==2) { read_lock(); read_unlock(); }
        *start=c->start; *end=c->end; *mapped=c->kind!=KIND_RESERVED; return 1;
    }
    read_lock();
    size_t i=vma_index(address);
    int found=i<vma_count;
    if (found && vmas[i].start<=address) {
        cache_region(i);
        *start=vmas[i].start; *end=vmas[i].end; *mapped=vmas[i].kind!=KIND_RESERVED;
    } else if (found) {
        *start=i ? vmas[i-1].end : 0; *end=vmas[i].start; *mapped=0;
    }
    read_unlock();
    return found;
}
/* GPU page tracking: restrict host access, never beyond the guest's own protection. */
void runtime_memory_gpu_protect(uintptr_t address, uint64_t size, int read, int write) {
    read_lock();
    for (size_t i=vma_index(address); i<vma_count && vmas[i].start<address+size; ++i) {
        if (vmas[i].kind==KIND_RESERVED) continue;
        uintptr_t a=vmas[i].start>address ? vmas[i].start : address;
        uintptr_t b=vmas[i].end<address+size ? vmas[i].end : address+size;
        int guest=host_prot(vmas[i].prot);
        int want=(read ? PROT_READ : 0)|(write ? PROT_WRITE|PROT_READ : 0)|(guest & PROT_EXEC);
        host_protect(a,b-a,guest & want);
    }
    read_unlock();
}
/* Host view of a guest range, for the GPU backend: the range must be mapped. */
int runtime_memory_is_mapped(uintptr_t address, uint64_t size) {
    const CachedRegion *c=(runtime_disabled_optimizations & 1) || (runtime_disabled_optimizations2 & 512) ? NULL : cached_region(address);
    if (c && c->kind!=KIND_RESERVED && size<=c->end-address) return 1;
    read_lock();
    int result=covered(address,address+size,0);
    read_unlock();
    return result;
}
void runtime_memory_report(void) {
    printf("Runtime: direct memory allocations=%zu, maps=%zu, live=%" PRIu64 ", budget=%" PRIu64 "\n",
           allocations, maps, live_bytes, POOL_SIZE);
    printf("Runtime: flexible maps=%zu, in use=%" PRIu64 ", protects=%zu, queries=%zu, regions=%zu\n",
           flexible_maps, flexible_bytes, protects, queries, vma_count);
}

/* Two bytes of the game's code swapped while it runs (developer text switch, runtime_pad.c): from `expect` to
 * `value` in one locked write (the game's thread runs the old or the new form, never half of each). 0 done.
 * The two bytes may sit at an odd address (4 of the 6 developer switches do): a locked cmpxchg is one atomic write
 * on x86-64 as long as it stays within one cache line, so a pair across a 64-byte line is refused. */
int runtime_code_swap16(void *at, uint16_t expect, uint16_t value) {
    if (((uintptr_t)at&63)==63) return -1;
#ifdef _WIN32
    DWORD old;
    if (!VirtualProtect(at,2,PAGE_EXECUTE_READWRITE,&old)) return -1;
    const SHORT was=InterlockedCompareExchange16((volatile SHORT *)at,(SHORT)value,(SHORT)expect);
    VirtualProtect(at,2,old,&old);
    FlushInstructionCache(GetCurrentProcess(),at,2);
    return was==(SHORT)expect ? 0 : -1;
#else
    /* The image's code pages are read + execute: writable for the swap, then as they were. */
    const long page=sysconf(_SC_PAGESIZE);
    void *start=(void *)((uintptr_t)at&~(uintptr_t)(page-1));
    if (mprotect(start,(size_t)page,PROT_READ|PROT_WRITE|PROT_EXEC)) return -1;
    uint16_t e=expect;
    const int ok=__atomic_compare_exchange_n((uint16_t *)at,&e,value,0,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);
    mprotect(start,(size_t)page,PROT_READ|PROT_EXEC);
    return ok ? 0 : -1;
#endif
}
