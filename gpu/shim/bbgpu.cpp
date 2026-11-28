#include "bbport_write_log.h"
// bbport: glue between the C loader and the vendored shadPS4 video core.
#include "bbport_overlay.h"
#include "bbport_thumbnail.h"
#include "bbport_options.h"
#include "bbport_settings.h"
#include "bbport_copy.h"
#ifndef _WIN32
#include <sys/resource.h>
#endif
#include "bbport_toggles.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <condition_variable>
#include <boost/asio/io_context.hpp>
#include "common/polyfill_thread.h"
#include "video_core/renderdoc.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include <cstring>
#include <mutex>
#include <map>
#include <unordered_map>
#include <fmt/format.h>
#include <string>
#include <chrono>
#include <thread>
#include <vector>
#include <SDL3/SDL.h>
#include "../bbgpu.h"
#include "common/elf_info.h"
#include "common/logging/log.h"
#include "common/rdtsc.h"
#include "core/libraries/kernel/orbis_error.h"
#include "core/libraries/videoout/game_frame.h"
#include "core/libraries/libs.h"
#include "core/memory.h"
#include "core/signals.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/texture_cache/button_prompts.h"
#include "video_core/renderer_vulkan/vk_low_latency.h"
#include "video_core/cache_storage.h"
#include "bbport_i18n.h"

// bbport: the window title while the exit saves the shader files still queued (FlushPipelineCacheForExit).
static std::string ExitSavingTitle(unsigned left) {
    return fmt::format(fmt::runtime(BbI18n::T("Uncharted: saving the prepared shaders, {} left")), left);
}

extern "C" {
// runtime_memory.c
int runtime_memory_is_mapped(uintptr_t address, uint64_t size);
int runtime_memory_write_backing(uintptr_t address, const void* data, uint64_t size);
int runtime_memory_merge_backing(uintptr_t address, const void* expected, const void* data,
                                 uint64_t size);
uint64_t runtime_memory_clamp(uintptr_t address, uint64_t size);
int runtime_memory_region(uintptr_t address, uintptr_t* start, uintptr_t* end, int* mapped);
void runtime_memory_gpu_protect(uintptr_t address, uint64_t size, int read, int write);
typedef void (*RuntimeGpuRange)(uintptr_t address, uint64_t size);
// runtime_kernel.c: one clock for guest and GPU timestamps
uint64_t runtime_process_time_us(void);
uint64_t runtime_process_time_counter(void);
uint64_t runtime_tsc_frequency(void);
uint64_t runtime_guest_tsc(void);
int32_t* runtime_errno(void);
void runtime_memory_set_gpu_hooks(RuntimeGpuRange map, RuntimeGpuRange unmap, RuntimeGpuRange invalidate);
}

Frontend::WindowSDL* g_window = nullptr;

namespace Libraries::GnmDriver { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::AvPlayer { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Videodec2 { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::VideoOut { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Kernel { void RegisterEventQueue(Core::Loader::SymbolsResolver* sym); }

namespace {
struct Symbol {
    std::string nid, library, module;
    u64 address;
};
std::vector<Symbol> g_symbols;
u32 g_sdk_version;
} // namespace

namespace Core::Loader {
void SymbolsResolver::AddSymbol(const char* nid, const char* library, const char* module, SymbolType,
                                u64 address) {
    g_symbols.push_back({nid, library, module, address});
}
} // namespace Core::Loader

// ElfInfo's fields are private to Core::Emulator; the port fills them here.
namespace Core {
class Emulator {
public:
    static void FillElfInfo(const BbGpuConfig& config) {
        auto& info = Common::ElfInfo::Instance();
        info.initialized = true;
        info.game_serial = config.serial ? config.serial : "UNKNOWN";
        info.title = config.title ? config.title : "";
        info.sdk_ver = config.sdk_version;
        info.psf_attributes.raw = config.psf_attributes;
    }
};

void MemoryManager::SetRasterizer(Vulkan::Rasterizer* rasterizer_) {
    rasterizer = rasterizer_;
    // Existing guest mappings are replayed by the runtime when hooks are installed.
    runtime_memory_set_gpu_hooks(
        [](uintptr_t address, uint64_t size) {
            auto* r = Memory::Instance()->GetRasterizer();
            r->RegisterMemory(address, size);
            r->MapMemory(address, size);
        },
        [](uintptr_t address, uint64_t size) { Memory::Instance()->GetRasterizer()->UnmapMemory(address, size); },
        [](uintptr_t address, uint64_t size) {
            Memory::Instance()->GetRasterizer()->InvalidateMemory(address, size);
        });
}
void MemoryManager::InvalidateMemory(VAddr address, u64 size) {
    if (rasterizer) rasterizer->InvalidateMemory(address, size);
}
u64 MemoryManager::ClampRangeSize(VAddr virtual_addr, u64 size) {
    return runtime_memory_clamp(virtual_addr, size);
}
extern "C" bool BbEopTraceOn();
extern "C" void BbEopTraceRead(u64 address, u64 size, const char* path);
extern "C" void BbHleReadCheck(u64 address, u64 size, const char* what); // diagnosis, vk_rasterizer.cpp
extern "C" bool BbHleReadWatchOn();
static void CopySparseSerial(VAddr source, u8* dest, u64 size) {
    // perf11: both diagnoses are normally off but cost two calls into other files per copy (~8% of the ring
    // collector's time in U3's crowd, which makes many small copies); their switches are read once here.
    static const bool hle_check = BbHleReadWatchOn();
    static const bool eop_trace = BbEopTraceOn();
    if (hle_check) {
        BbHleReadCheck(source, size, "a guest memory copy");
    }
    if (eop_trace) {
        BbEopTraceRead(source, size, "guest copy");
    }
    while (size) {
        uintptr_t start = 0, end = 0;
        int mapped = 0;
        if (!runtime_memory_region(source, &start, &end, &mapped)) {
            end = source + size;
        }
        const u64 n = std::min<u64>(size, end - source);
        if (mapped) std::memcpy(dest, reinterpret_cast<const void*>(source), n);
        else std::memset(dest, 0, n);
        source += n; dest += n; size -= n;
    }
}
void MemoryManager::CopySparseMemory(VAddr source, u8* dest, u64 size) {
    // bbport: large uploads (streaming) are split across the copy threads.
    constexpr u64 Chunk = 512 * 1024;
    if (size < 4 * Chunk || !BbCopy::Enabled()) {
        return CopySparseSerial(source, dest, size);
    }
    BbCopy::ParallelFor((size + Chunk - 1) / Chunk, [&](std::size_t i) {
        const u64 offset = i * Chunk;
        CopySparseSerial(source + offset, dest + offset, std::min(Chunk, size - offset));
    });
}
bool MemoryManager::TryWriteBacking(void* address, const void* data, u64 size) {
    BbWriteLog::Note(reinterpret_cast<uintptr_t>(address), data, size, BbWriteLog::Backing);
    return runtime_memory_write_backing(reinterpret_cast<uintptr_t>(address), data, size) != 0;
}
bool MemoryManager::TryMergeBacking(void* address, const void* expected, const void* data, u64 size) {
    BbWriteLog::Note(reinterpret_cast<uintptr_t>(address), data, size, BbWriteLog::Backing);
    return runtime_memory_merge_backing(reinterpret_cast<uintptr_t>(address), expected, data, size) != 0;
}
void AddressSpace::Protect(VAddr virtual_addr, u64 size, MemoryPermission perms) {
    BbStats::Timer timer{BbStats::t_protect};
    const u64 pages = (size + 4095) / 4096;
    BbStats::protect_calls.fetch_add(1, std::memory_order_relaxed);
    BbStats::protect_pages.fetch_add(pages, std::memory_order_relaxed);
    if (!True(perms & MemoryPermission::Write)) {
        BbStats::protect_revoke_calls.fetch_add(1, std::memory_order_relaxed);
        BbStats::protect_revoke_pages.fetch_add(pages, std::memory_order_relaxed);
    }
    runtime_memory_gpu_protect(virtual_addr, size, True(perms & MemoryPermission::Read),
                               True(perms & MemoryPermission::Write));
}
boost::icl::interval_set<VAddr> AddressSpace::GetUsableRegions() {
    boost::icl::interval_set<VAddr> set;
    set += boost::icl::interval<VAddr>::right_open(0x10'0000'0000ULL, 0xfc'0000'0000ULL);
    return set;
}
} // namespace Core

// Kernel services the vendored libraries call directly.
namespace Libraries::Kernel {
u64 PS4_SYSV_ABI sceKernelGetTscFrequency() { return runtime_tsc_frequency(); }
// The flip and vblank timestamps: the guest's TSC, scaled under BB_TIME_SCALE.
u64 PS4_SYSV_ABI sceKernelReadTsc() { return runtime_guest_tsc(); }
u64 PS4_SYSV_ABI sceKernelGetProcessTime() { return runtime_process_time_us(); }
u64 PS4_SYSV_ABI sceKernelGetProcessTimeCounter() { return runtime_process_time_counter(); }
u64 PS4_SYSV_ABI sceKernelGetProcessTimeCounterFrequency() { return 1'000'000'000; }
s32 PS4_SYSV_ABI sceKernelIsNeoMode() { return 0; } // base PS4
s32 PS4_SYSV_ABI sceKernelGetCompiledSdkVersion(s32* ver) {
    if (!ver) return ORBIS_KERNEL_ERROR_EINVAL;
    *ver = s32(g_sdk_version);
    return ORBIS_OK;
}
s32 PS4_SYSV_ABI sceKernelUsleep(u32 microseconds) {
    std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
    return ORBIS_OK;
}
} // namespace Libraries::Kernel

namespace {
// SDL video must be driven from one thread: the window lives on its own host thread.
std::thread g_window_thread;
std::mutex g_window_mutex;
std::condition_variable g_window_cv;
bool g_window_ready;
} // namespace

u32 BbDisplayRefreshHz() {
    static const u32 hz = [] {
        const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
        const u32 rate = mode && mode->refresh_rate > 0 ? u32(mode->refresh_rate + 0.5f) : 60;
        std::printf("GPU: vblank follows the display refresh rate, %u Hz\n", rate);
        return std::max<u32>(rate, 60);
    }();
    return hz;
}

#if defined(BB_PGO_GENERATE) && defined(BB_PGO_CLANG)
extern "C" int __llvm_profile_write_file(void);
// Instrumented clang build (perf7, BB_PGO=generate): the counters only grow, so each write replaces the file
// (LLVM_PROFILE_FILE, a fixed name) with the totals so far; the game often ends without the exit-time write.
static void StartProfileWriter() {
    std::thread([] {
        Common::SetCurrentThreadName("bb:pgo");
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(30));
            const int result = __llvm_profile_write_file();
            std::printf("PGO: profile written (%d)\n", result);
            std::fflush(stdout);
        }
    }).detach();
}
#elif defined(BB_PGO_GENERATE)
extern "C" void __gcov_dump(void);
extern "C" void __gcov_reset(void);
// Instrumented build (BB_PGO=generate): the game often ends through _exit (watchdog, guest
// exit), which skips the profile write at exit. Write every 30 s and reset: the files sum the
// intervals.
static void StartProfileWriter() {
    std::thread([] {
        Common::SetCurrentThreadName("bb:pgo");
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(30));
            __gcov_dump();
            __gcov_reset();
            std::printf("PGO: profile written\n");
        }
    }).detach();
}
#endif

void BbSamplerStart(); // bbport_sampler.cpp (BB_SAMPLE_THREADS)

extern "C" void runtime_freeze_reason(unsigned reason, int on, const char* why); // runtime_thread.c
extern "C" void runtime_output_flush(void); // src/probe.c: the console output written before an exit
extern "C" void runtime_savedata_finish_for_exit(void); // runtime_savedata.c

extern "C" int bbgpu_init(const BbGpuConfig* config) {
    BbSettings::Load();
    BbOptions::Load();
    BbSamplerStart();
#ifdef BB_PGO_GENERATE
    StartProfileWriter();
#endif
    g_sdk_version = config->sdk_version;
#ifdef _WIN32
    if (config->user_dir && !std::getenv("BB_GPU_USER_DIR")) _putenv_s("BB_GPU_USER_DIR", config->user_dir);
#else
    if (config->user_dir) setenv("BB_GPU_USER_DIR", config->user_dir, 0);
#endif
    Core::Emulator::FillElfInfo(*config);
    // bbport: BB_PREPARE_ONLY=1 (the launcher's Prepare shaders button): the shaders are prepared with no window and
    // the game never starts; the process ends as the window's quit path ends it.
    if (const char* only = std::getenv("BB_PREPARE_ONLY"); only && only[0] == '1') {
        Vulkan::PrepareShadersWithoutWindow(new AmdGpu::Liverpool());
        std::printf("Preparation only: done\n");
        std::fflush(stdout);
#ifdef _WIN32
        runtime_output_flush();
        TerminateProcess(GetCurrentProcess(), 0);
#endif
        std::_Exit(0);
    }
    const std::string title = config->title ? config->title : "Bloodborne";
    s32 width = config->width, height = config->height;
    // bbport: BB_WINDOW_SIZE=WxH: the window's size (the game's frame is scaled to it, with
    // FSR 1 when BB_FSR1=1). Fullscreen uses the desktop's size.
    if (const char* size = std::getenv("BB_WINDOW_SIZE")) {
        int w = 0, h = 0;
        if (std::sscanf(size, "%dx%d", &w, &h) == 2 && w >= 640 && h >= 360 && w <= 7680 && h <= 4320) {
            width = w;
            height = h;
        }
    }
    g_window_thread = std::thread([title, width, height] {
        Common::SetCurrentThreadName("bb:window");
        auto* window = new Frontend::WindowSDL(width, height, title.c_str());
        {
            std::scoped_lock lock{g_window_mutex};
            g_window = window;
            g_window_ready = true;
        }
        g_window_cv.notify_all();
        // A window thread that stops pumping holds up presenting (the controller off/on hitch, 0.3.6.44: 190-260 ms):
        // slow passes are logged, with the time, to find what blocks.
        for (;;) {
            const auto poll_start = std::chrono::steady_clock::now();
            const bool open = window->PollEvents();
            const double poll_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - poll_start).count();
            if (poll_ms > 20.0) {
                static int noted = 0;
                if (noted++ < 30) {
                    std::printf("Window: event pump took %.0f ms\n", poll_ms);
                }
            }
            if (!open) {
                break;
            }
            SDL_Delay(2);
        }
        std::printf("Window closed (close button, Alt+F4 or system quit request)\n");
        std::fflush(stdout);
        // bbport: gone from the screen at once; the shader cache's last writes (FlushPipelineCacheForExit, for as long
        // as saving goes on) happen behind it, so a slow disk never shows a window that does not respond. With files
        // still to save the window is minimized, not hidden: its title (taskbar) says how many are left, and closing
        // it again ends the game at once (what is left is prepared at the next start).
        SDL_Window* sdl_window = window->GetSDLWindow();
        const bool pending = Storage::DataBase::Instance().PendingWrites() != 0;
        if (!pending) {
            SDL_HideWindow(sdl_window);
        } else {
            SDL_MinimizeWindow(sdl_window);
        }
        SDL_PumpEvents();
        // A save the game is writing finishes first (at most 5 s, the game running again if it was frozen: the port's
        // menu, the background; runtime_savedata.c), else the process ended with it half-written.
        runtime_savedata_finish_for_exit();
        if (pending) {
            // The game stops where it is while its shader files are saved (its sound and its writes with it), as on
            // the preparation page; the process ends after the wait.
            runtime_freeze_reason(4, 1, "saving shader files at the exit");
        }
        Vulkan::FlushPipelineCacheForExit([sdl_window](u32 left) {
            SDL_SetWindowTitle(sdl_window, ExitSavingTitle(left).c_str());
            bool closed_again = false;
            for (SDL_Event event; SDL_PollEvent(&event);) {
                closed_again = closed_again || event.type == SDL_EVENT_QUIT ||
                               event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED;
            }
            return !closed_again;
        });
        // bbport even presents: no present may be left waiting for a host release (vk_present_release.h)
        Vulkan::PresentRelease::ReleaseAllForExit();
#ifdef _WIN32
        // bbport: _Exit is ExitProcess on Windows, which still runs every DLL's detach code with
        // the other threads already gone: libsrt's (through FFmpeg) joined a thread through a
        // winpthread lock one of them held, and the process never ended (exit hang, lldb).
        runtime_output_flush();
        TerminateProcess(GetCurrentProcess(), 0);
#endif
        std::_Exit(0);
    });
    g_window_thread.detach();
    {
        std::unique_lock lock{g_window_mutex};
        g_window_cv.wait(lock, [] { return g_window_ready; });
    }
    Core::Loader::SymbolsResolver resolver;
    // GnmDriver creates the presenter that the VideoOut present thread uses.
    Libraries::GnmDriver::RegisterLib(&resolver);
    Libraries::VideoOut::RegisterLib(&resolver);
    return 0;
}

namespace Libraries::Kernel { void StartKernelService(); }
extern "C" void bbnet_register(void); // bbnet/bbnet_glue.cpp: network and PSN (co-op)
extern "C" void bbgpu_register_kernel(void) {
    Libraries::Kernel::StartKernelService();
    Core::Loader::SymbolsResolver resolver;
    Libraries::Kernel::RegisterEventQueue(&resolver);
    Libraries::AvPlayer::RegisterLib(&resolver);
    Libraries::Videodec2::RegisterLib(&resolver);
    bbnet_register();
}

extern "C" uintptr_t bbgpu_resolve(const char* scoped_nid) {
    const char* hash = std::strchr(scoped_nid, '#');
    const size_t length = hash ? size_t(hash - scoped_nid) : std::strlen(scoped_nid);
    for (const auto& symbol : g_symbols) {
        if (symbol.nid.size() == length && !std::memcmp(symbol.nid.data(), scoped_nid, length)) {
            return uintptr_t(symbol.address);
        }
    }
    return 0;
}

#ifdef _WIN32
extern "C" uintptr_t runtime_image_base(void); // probe.c
// bbport diagnosis (perf12): BB_FAULT_RIPS=1 — the guest code that causes handled write faults: every 5 s the 25 image
// offsets with the most fault time, each with the 1 MiB region it wrote most, its faults per second and the time they
// stopped it.
static void NoteFaultRip(void* ucontext, void* address, s64 us) {
    struct Site {
        u64 count = 0, us = 0;
        std::map<u64, u64> regions;
    };
    static std::mutex mutex;
    static std::unordered_map<u64, Site> sites;
    static auto window = std::chrono::steady_clock::now();
    const auto* context = static_cast<EXCEPTION_POINTERS*>(ucontext)->ContextRecord;
    const uintptr_t base = runtime_image_base();
    const u64 rip = context->Rip;
    const u64 offset = base && rip >= base && rip - base < (1ull << 32) ? rip - base : rip | (1ull << 63);
    std::scoped_lock lock{mutex};
    Site& site = sites[offset];
    ++site.count;
    site.us += u64(std::max<s64>(us, 0));
    ++site.regions[reinterpret_cast<uintptr_t>(address) >> 20];
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5)) {
        return;
    }
    window = now;
    std::vector<std::pair<u64, const Site*>> order;
    for (const auto& [where, s] : sites) {
        order.emplace_back(where, &s);
    }
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second->us > b.second->us; });
    std::string line;
    for (size_t i = 0; i < order.size() && i < 25; ++i) {
        const Site& s = *order[i].second;
        const auto top = std::max_element(s.regions.begin(), s.regions.end(),
                                          [](const auto& a, const auto& b) { return a.second < b.second; });
        line += fmt::format(" {}{:#x}:{:.0f}/s,{:.1f}ms/s@{:#x}", order[i].first >> 63 ? "host:" : "",
                            order[i].first & ~(1ull << 63), s.count / 5.0, s.us / 5000.0, top->first << 20);
    }
    std::printf("Fault sites (5 s, by time):%s\n", line.c_str());
    sites.clear();
}
#endif

extern "C" int bbgpu_handle_fault(void* ucontext, void* address) {
#ifdef _WIN32
    static const bool fault_rips = [] {
        const char* env = std::getenv("BB_FAULT_RIPS");
        return env && env[0] == '1';
    }();
    if (fault_rips) {
        const auto start = std::chrono::steady_clock::now();
        const bool handled = Core::Signals::Instance()->DispatchAccessViolation(ucontext, address);
        if (handled) {
            NoteFaultRip(ucontext, address,
                         std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                                               start)
                             .count());
        }
        return handled ? 1 : 0;
    }
#endif
    // bbport diagnosis: BB_FAULT_TIMES=1 — how long handled faults stop the faulting thread,
    // as a histogram every 5 s.
    static const bool fault_times = [] {
        const char* env = std::getenv("BB_FAULT_TIMES");
        return env && env[0] == '1';
    }();
    if (!fault_times) {
        return Core::Signals::Instance()->DispatchAccessViolation(ucontext, address) ? 1 : 0;
    }
    const auto start = std::chrono::steady_clock::now();
    const bool handled = Core::Signals::Instance()->DispatchAccessViolation(ucontext, address);
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count();
    static std::array<std::atomic<u32>, 6> buckets{};
    static std::atomic<s64> longest{0};
    static std::atomic<s64> window{start.time_since_epoch().count()};
    if (handled) {
        buckets[us < 10 ? 0 : us < 100 ? 1 : us < 1000 ? 2 : us < 5000 ? 3 : us < 20000 ? 4 : 5]
            .fetch_add(1, std::memory_order_relaxed);
        static std::atomic<u32> slow_reports{0};
        if (us >= 1000 && slow_reports.fetch_add(1, std::memory_order_relaxed) < 300) {
            std::printf("Slow fault: %lld us at %p\n", static_cast<long long>(us), address);
        }
        s64 seen = longest.load(std::memory_order_relaxed);
        while (us > seen && !longest.compare_exchange_weak(seen, us)) {
        }
    }
    const s64 now = std::chrono::steady_clock::now().time_since_epoch().count();
    s64 last = window.load(std::memory_order_relaxed);
    if (now - last >= 5'000'000'000 && window.compare_exchange_strong(last, now)) {
        std::printf("Fault times: <10 us %u, <100 us %u, <1 ms %u, <5 ms %u, <20 ms %u, 20+ ms %u; "
                    "longest %lld us\n",
                    buckets[0].exchange(0), buckets[1].exchange(0), buckets[2].exchange(0),
                    buckets[3].exchange(0), buckets[4].exchange(0), buckets[5].exchange(0),
                    static_cast<long long>(longest.exchange(0)));
    }
    return handled ? 1 : 0;
}

extern "C" void (*bbgpu_thread_stack_dump)(const char* reason) = nullptr;

extern "C" unsigned bbgpu_symbol_count(void) {
    return unsigned(g_symbols.size());
}

// Kernel service thread: runs boost::asio timers for equeue timer events.
namespace Libraries::Kernel {
boost::asio::io_context io_context;
static std::mutex m_asio_req;
static std::condition_variable_any cv_asio_req;
static std::atomic<u32> asio_requests;
static std::jthread service_thread;

void KernelSignalRequest() {
    std::unique_lock lock{m_asio_req};
    ++asio_requests;
    cv_asio_req.notify_one();
}

static void KernelServiceThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("bb:kernel_service");
    while (!stoken.stop_requested()) {
        {
            std::unique_lock lock{m_asio_req};
            cv_asio_req.wait(lock, stoken, [] { return asio_requests != 0; });
            // bbport (from iannitram/Uncharted-Universal #35, 6c42c4d6): the requests are taken here, before the
            // timers run. Cleared after run() as before, a request (a timer armed) landing between run() returning
            // and the clear was lost: its timer waited for the next request (U3's Load Game hung on a handheld).
            // One that lands while run() works keeps the count above 0, and the loop runs again.
            asio_requests = 0;
        }
        if (stoken.stop_requested()) break;
        io_context.run();
        io_context.restart();
    }
}

void StartKernelService() {
    service_thread = std::jthread{KernelServiceThread};
}

int* PS4_SYSV_ABI __Error() {
    return runtime_errno();
}
} // namespace Libraries::Kernel

// RenderDoc capture hooks: not used by the port.
namespace VideoCore {
void LoadRenderDoc() {}
void StartCapture() {}
void EndCapture() {}
void TriggerCapture() {}
void SetOutputDir(const std::filesystem::path&, const std::string&) {}
bool IsRenderDocLoaded() { return false; }
void RequestScreenshot(ScreenshotRequest) {}
u32 ConsumeGameOnlyScreenshotRequests() { return 0; }
u32 ConsumeWithOverlaysScreenshotRequests() { return 0; }
ScreenshotRequests ConsumeScreenshotRequests() { return {}; }
} // namespace VideoCore

extern "C" void bbgpu_prompts_controller(int device) {
    VideoCore::ButtonPrompts::SetDevice(device);
}

extern "C" void bbgpu_trophy_notify(int grade, const char* game, const char* name, const void* png,
                                    uint64_t png_size) {
    const auto* bytes = static_cast<const unsigned char*>(png);
    BbOverlay::NotifyTrophy(grade, game ? game : "", name ? name : "",
                            bytes && png_size ? std::vector<unsigned char>(bytes, bytes + png_size)
                                              : std::vector<unsigned char>());
}

extern "C" void bbgpu_save_failed_notice(const char* file, const char* why) {
    BbOverlay::NotifySaveFailed(file ? file : "", why ? why : "");
}

extern "C" int bbgpu_overlay_captures_input(void) {
    return BbOverlay::CapturesInput() ? 1 : 0;
}

extern "C" void bbgpu_open_controls(void) {
    BbOverlay::OpenControls();
}

extern "C" int bbgpu_preparation_screen(void) {
    return BbOverlay::PreparationScreenActive() ? 1 : 0;
}

extern "C" void bbgpu_input_sample(void) {
    Vulkan::LowLatency::InputSample();
}

extern "C" void bbgpu_game_frame_source(int found) {
    Vulkan::LowLatency::SetFrameSource(found != 0);
}

extern "C" void bbgpu_game_frame_start(uint64_t frame, uint64_t kicked) {
    Vulkan::LowLatency::GameFrameStart(frame, kicked);
}

extern "C" int64_t bbgpu_present_lead_ns(void) {
    return Vulkan::LowLatency::PresentLeadNs();
}

extern "C" void bbgpu_release_presents(void) {
    Vulkan::PresentRelease::ReleaseAllForExit();
}

extern "C" const char* bbgpu_game_frame_text(char* out, size_t size, int full) {
    return Libraries::VideoOut::GameFrameText(out, size, full != 0);
}

extern "C" void bbgpu_prepare_exit(void) {
    // The menu's Quit (or a switch to another game of the collection): the window still shows the game; its title
    // says how many shader files are left (the window thread keeps pumping: closing it then minimizes it, and a
    // second close ends the game at once). The game stops where it is meanwhile, as when the window is closed (its
    // sound, its input and its writes with it; runtime_quit let a save being written finish first).
    runtime_freeze_reason(4, 1, "saving shader files at the exit");
    Vulkan::FlushPipelineCacheForExit([](u32 left) {
        if (g_window) {
            SDL_SetWindowTitle(g_window->GetSDLWindow(), ExitSavingTitle(left).c_str());
        }
        return true;
    });
}

extern "C" int bbgpu_text_input_begin(const char* initial, const char* prompt) {
    if (!g_window) return 0;
    g_window->BeginTextInput(initial ? initial : "", prompt ? prompt : "Text");
    return 1;
}

// The game's save list (sceSaveDataDialog, runtime_services.c), shown by the overlay. Ported from BilalReloaded's
// port (gow3gpu_choice_begin/poll, PR #349 by the-best-is-best; GPL-2.0-or-later). The pictures are read here, on
// the game's thread, before the list is shown.
extern "C" int bbgpu_choice_begin(const char* title, const char* const* labels, const char* const* pictures,
                                  const char* const* sections, int count, int focus, int deletable_from) {
    if (!g_window || count <= 0 || !labels) return 0;
    std::vector<std::string> items(static_cast<size_t>(count)), headings(static_cast<size_t>(count));
    std::vector<std::vector<unsigned char>> pngs(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        items[i] = labels[i] ? labels[i] : "";
        headings[i] = sections && sections[i] ? sections[i] : "";
        if (!pictures || !pictures[i]) continue;
        if (FILE* f = std::fopen(pictures[i], "rb")) {
            std::fseek(f, 0, SEEK_END);
            const long size = std::ftell(f);
            std::fseek(f, 0, SEEK_SET);
            if (size > 0 && size < (8l << 20)) {
                pngs[i].resize(size_t(size));
                if (std::fread(pngs[i].data(), 1, pngs[i].size(), f) != pngs[i].size()) pngs[i].clear();
            }
            std::fclose(f);
        }
    }
    if (title && std::strcmp(title, "Save game") == 0) {
        BbThumbnail::NoteSaveList();
    }
    return BbOverlay::BeginChoice(title ? title : "", std::move(items), std::move(pngs), std::move(headings), focus,
                                  deletable_from)
               ? 1
               : 0;
}

extern "C" int bbgpu_choice_poll(void) {
    return BbOverlay::PollChoice();
}

extern "C" void bbgpu_choice_cancel(void) {
    BbOverlay::CancelChoice();
}

extern "C" int bbgpu_text_input_poll(char* out, uint64_t size) {
    if (!g_window) return 2;
    std::string text;
    const int state = g_window->PollTextInput(text);
    if (size) {
        const size_t n = std::min<size_t>(text.size(), size - 1);
        std::memcpy(out, text.data(), n);
        out[n] = 0;
    }
    return state;
}
