// Call stacks and thread names for the port's diagnostics on every host.
// BbModuleBase: the load address of the module holding the GPU library's code (Windows: the exe it is linked into,
// __ImageBase; Linux: libbbgpu.so's ELF header, __ehdr_start), for printing module offsets (llvm-symbolizer).
// The rest: Linux counterparts of the Win32 calls (CaptureStackBackTrace, GetCurrentThreadId,
// GetThreadDescription); the Windows code keeps its own calls, these are for its #else branches.
#pragma once
#include <cstddef>
#include <cstdint>
#ifdef _WIN32
extern "C" char __ImageBase;
inline uintptr_t BbModuleBase() {
    return reinterpret_cast<uintptr_t>(&__ImageBase);
}
#else
#include <execinfo.h>
#include <pthread.h>
#include <unistd.h>
extern "C" char __ehdr_start;
inline uintptr_t BbModuleBase() {
    return reinterpret_cast<uintptr_t>(&__ehdr_start);
}
inline uintptr_t BbStackBase() {
    return BbModuleBase();
}

// Up to `max` return addresses of the caller's stack, the first `skip` frames left out (as
// CaptureStackBackTrace(skip, ...): 1 starts at the caller's caller). Inlined, so this function is no frame.
__attribute__((always_inline)) inline unsigned BbStackCapture(unsigned skip, unsigned max, void** frames) {
    void* all[64];
    const int want = int(skip + max) < 64 ? int(skip + max) : 64;
    const int got = backtrace(all, want);
    unsigned n = 0;
    for (int i = int(skip); i < got && n < max; ++i) {
        frames[n++] = all[i];
    }
    return n;
}
inline unsigned BbThreadId() {
    return unsigned(gettid());
}
inline void BbThreadName(char* out, size_t size) {
    if (pthread_getname_np(pthread_self(), out, size) != 0 && size) {
        out[0] = '?';
        if (size > 1) {
            out[1] = 0;
        }
    }
}
#endif
