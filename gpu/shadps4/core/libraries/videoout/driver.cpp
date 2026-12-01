// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <algorithm>
#include <cmath>
#include <vector>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <time.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif
#include "common/assert.h"
#include "bbport_live.h"
#include "bbport_overlay.h"
#include "bbport_start.h"
#include "bbport_threads.h"
#include "bbport_toggles.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"
#include "common/debug.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/time.h"
#include <array>
#include "core/libraries/videoout/driver.h"
#include "video_core/renderer_vulkan/vk_low_latency.h"
#include "core/libraries/videoout/game_frame.h"
#include "core/libraries/videoout/videoout_error.h"
#include "imgui/renderer/imgui_core.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_vram.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "shader_recompiler/specialization.h"
#include "shader_recompiler/ir/passes/srt.h"

extern std::unique_ptr<Vulkan::Presenter> presenter;
extern std::unique_ptr<AmdGpu::Liverpool> liverpool;
void BbHitchFlip(); // gpu/shim/bbport_sampler.cpp

namespace Vulkan {
extern std::atomic<u64> g_bb_compile_ns;
extern std::atomic<u32> g_bb_compiles;
extern std::atomic<u32> g_bb_compiles_total, g_bb_worker_compiles_total;
extern std::atomic<u64> g_bb_compile_ns_total;
extern std::atomic<u64> g_bb_translate_ns, g_bb_emit_ns, g_bb_module_ns, g_bb_cs_pipeline_ns,
    g_bb_gfx_pipeline_ns;
extern std::atomic<u32> g_bb_translations, g_bb_cs_pipelines, g_bb_gfx_pipelines;
} // namespace Vulkan

// fix/vram-hitches (BB_HITCH_MS=<ms>): each guest frame (flip to flip) longer than <ms> prints one
// "Hitch frame:" line with what the port's always-kept counters did in that frame: texture uploads,
// new images, evictions and images made again, VMA's vkAllocateMemory/vkFreeMemory, vkQueueSubmit,
// the arenas' sparse binds, the texture collector, the waits for the upload copy threads, the
// recorder and GPU ticks, and the shader/pipeline compiles. Some 40 relaxed loads per flip.
static void HitchFrameCounters() {
    static const double hitch_ms = [] {
        const char* env = std::getenv("BB_HITCH_MS");
        return env ? std::atof(env) : 0.0;
    }();
    if (hitch_ms <= 0.0) {
        return;
    }
    namespace V = Vulkan::Vram;
    enum : int {
        Uploads, UploadBytes, UploadNs, Creates, CreateNs, Evictions, EvictedBytes, Recreated,
        Allocs, AllocNs, AllocBytes, AllocHostBytes, Frees, FreeNs, Submits, SubmitNs, Binds, BindNs, Gc, GcNs, CopyWaitNs,
        RecorderNs, TickNs, StagingNew, StagingNewBytes, StagingReused, Compiles, CompileNs, WorkerCompiles, Draws, Dispatches, Count
    };
    std::array<u64, Count> now{
        V::uploads.load(std::memory_order_relaxed), V::upload_bytes.load(std::memory_order_relaxed),
        V::upload_ns.load(std::memory_order_relaxed), V::creates.load(std::memory_order_relaxed),
        V::create_ns.load(std::memory_order_relaxed), V::evictions.load(std::memory_order_relaxed),
        V::evicted_bytes.load(std::memory_order_relaxed), V::recreated.load(std::memory_order_relaxed),
        V::mem_allocs.load(std::memory_order_relaxed), V::mem_alloc_ns.load(std::memory_order_relaxed),
        V::mem_alloc_bytes.load(std::memory_order_relaxed),
        V::mem_alloc_host_bytes.load(std::memory_order_relaxed), V::mem_frees.load(std::memory_order_relaxed), V::mem_free_ns.load(std::memory_order_relaxed),
        V::queue_submits.load(std::memory_order_relaxed), V::queue_submit_ns.load(std::memory_order_relaxed),
        V::sparse_binds.load(std::memory_order_relaxed), V::sparse_bind_ns.load(std::memory_order_relaxed),
        V::gc_passes.load(std::memory_order_relaxed), V::gc_ns.load(std::memory_order_relaxed),
        BbStats::host_copies_wait_ns.load(std::memory_order_relaxed) +
            BbStats::copy_threads_wait_ns.load(std::memory_order_relaxed),
        BbStats::sync_recording_ns.load(std::memory_order_relaxed),
        BbStats::tick_wait_ns.load(std::memory_order_relaxed),
        V::staging_large_new.load(std::memory_order_relaxed),
        V::staging_large_new_bytes.load(std::memory_order_relaxed),
        V::staging_large_reused.load(std::memory_order_relaxed),
        Vulkan::g_bb_compiles_total.load(std::memory_order_relaxed),
        Vulkan::g_bb_compile_ns_total.load(std::memory_order_relaxed),
        Vulkan::g_bb_worker_compiles_total.load(std::memory_order_relaxed),
        BbStats::draws.load(std::memory_order_relaxed), BbStats::dispatches.load(std::memory_order_relaxed)};
    using Clock = std::chrono::steady_clock;
    static Clock::time_point last{};
    static std::array<u64, Count> prev{};
    const auto t = Clock::now();
    const double frame_ms = std::chrono::duration<double, std::milli>(t - last).count();
    if (last != Clock::time_point{} && frame_ms > hitch_ms) {
        // the BB_FRAME_STATS line exchanges sync_recording_ns and tick_wait_ns to 0 every 5 s
        std::array<u64, Count> d{};
        for (int i = 0; i < Count; ++i) {
            d[i] = now[i] >= prev[i] ? now[i] - prev[i] : 0;
        }
        const auto ms = [](u64 ns) { return double(ns) / 1e6; };
        const u64 alloc_max = V::mem_alloc_max_ns.load(std::memory_order_relaxed);
        const u64 free_max = V::mem_free_max_ns.load(std::memory_order_relaxed);
        const u64 submit_max = V::queue_submit_max_ns.load(std::memory_order_relaxed);
        const u64 gc_max = V::gc_max_ns.load(std::memory_order_relaxed);
        std::printf("Hitch frame: %.1f ms; uploads %llu (%.1f MiB, %.1f ms), new images %llu (%.1f ms), "
                    "evicted %llu (%.1f MiB), made again %llu; vkAllocateMemory %llu (%.0f MiB, of it %.0f MiB host, %.1f ms, longest %.1f), "
                    "vkFreeMemory %llu (%.1f ms, longest %.1f); vkQueueSubmit %llu (%.1f ms, longest %.1f), "
                    "sparse binds %llu (%.1f ms); collector %llu (%.1f ms, longest %.1f); waits: upload copies "
                    "%.1f ms, recorder %.1f ms, GPU ticks %.1f ms; large host staging new %llu (%.0f MiB), reused %llu; compiles %llu (%.1f ms) + %llu by workers; "
                    "%llu draws, %llu dispatches\n",
                    frame_ms, (unsigned long long)d[Uploads], d[UploadBytes] / 1048576.0, ms(d[UploadNs]),
                    (unsigned long long)d[Creates], ms(d[CreateNs]), (unsigned long long)d[Evictions],
                    d[EvictedBytes] / 1048576.0, (unsigned long long)d[Recreated],
                    (unsigned long long)d[Allocs], d[AllocBytes] / 1048576.0, d[AllocHostBytes] / 1048576.0, ms(d[AllocNs]), ms(alloc_max), (unsigned long long)d[Frees],
                    ms(d[FreeNs]), ms(free_max), (unsigned long long)d[Submits], ms(d[SubmitNs]),
                    ms(submit_max), (unsigned long long)d[Binds], ms(d[BindNs]), (unsigned long long)d[Gc],
                    ms(d[GcNs]), ms(gc_max), ms(d[CopyWaitNs]), ms(d[RecorderNs]), ms(d[TickNs]),
                    (unsigned long long)d[StagingNew], d[StagingNewBytes] / 1048576.0,
                    (unsigned long long)d[StagingReused],
                    (unsigned long long)d[Compiles], ms(d[CompileNs]), (unsigned long long)d[WorkerCompiles],
                    (unsigned long long)d[Draws], (unsigned long long)d[Dispatches]);
    }
    // the longest calls are per frame: reset them each flip
    V::mem_alloc_max_ns.store(0, std::memory_order_relaxed);
    V::mem_free_max_ns.store(0, std::memory_order_relaxed);
    V::queue_submit_max_ns.store(0, std::memory_order_relaxed);
    V::gc_max_ns.store(0, std::memory_order_relaxed);
    prev = now;
    last = t;
}

extern "C" double runtime_time_scale_now(void);
extern "C" volatile int runtime_freeze_flag; // runtime_thread.c: the game's threads are held (preparation page/hold)
extern "C" unsigned runtime_freeze_reasons(void); // runtime_thread.c: why (bit 1: the preparation's page or hold)
extern "C" volatile int runtime_title_shown; // runtime_menumouse.c: a game menu showed (the title, after the boot)

extern "C" const volatile uint64_t* runtime_game_frame_count; // runtime_ultrawide.c: g_frameState.m_frameCount
extern "C" volatile int runtime_movie_starts; // src/probe.c patch_movie_start: the game asked for a movie

// bbport: faster boot (on for everyone; BB_FAST_BOOT=0: off). From the end of the shader preparation (the stored
// pipelines are in, the game's threads run again) to the title's first menu the games load the title's packages one
// after another, a few frames each: that time follows the frame rate (U3 EU 1.02, resumed -> title: 2.6 s at 60 Hz,
// 1.2 s at 144, 0.8 s at 240, 0.5 s at 480). Nothing is shown meanwhile but black (and the logo movie), so the vblank
// runs at 480 Hz (as the uncapped presets' vblank, BB_VBLANK_HZ=0) and without the frame limit until a game menu is on
// screen, at most 10 s of it; then the configured rate. Not while the preparation page shows (its frames would take
// time from the build), and not while a movie plays (the intro logos when they are not skipped): the games time
// their movies by the vblank (the 60 Hz movie display below), so from the movie manager's Start until 300 ms after its
// last picture the configured rate runs, then the boost goes on until the title. BB_BOOT_VBLANK_HZ=<hz>: another rate.
static u32 BootVblankHz() {
    static const u32 hz = [] {
        const char* fast = std::getenv("BB_FAST_BOOT");
        if (fast && fast[0] == '0') {
            return 0u;
        }
        const char* env = std::getenv("BB_BOOT_VBLANK_HZ");
        const long value = env && *env ? std::strtol(env, nullptr, 10) : 480;
        return value > long(EmulatorSettings.GetVblankFrequency()) && value <= 2000 ? u32(value) : 0u;
    }();
    return hz;
}
static bool BootVblankBoost(bool port_open, bool movie_playing) {
    using Clock = std::chrono::steady_clock;
    static int state = 0; // 0 before the preparation's end, 1 boosted, 2 done (PresentThread only)
    static Clock::time_point since, paused_since;
    static bool paused = false;
    static int seen_starts = 0;
    static Clock::time_point start_at{}; // the last movie Start whose first picture has not come yet
    if (state == 2 || !BootVblankHz()) {
        return false;
    }
    // A start straight into play (bbport_start.h) ends the boost at once: it is made at the boot, with no title to end
    // the boost, and at 480 Hz the boot's loading stalled until the boost's 10 s were over (2026-11-27 runs s7, s9:
    // nothing presented, the save reads held; BB_FAST_BOOT=0, s10: in play 4.6 s after the jump at 0.7 s).
    const BbStart::Phase start = BbStart::Current();
    const bool title = runtime_title_shown || start == BbStart::Phase::Waiting || start == BbStart::Phase::Loading ||
                       start == BbStart::Phase::Playing;
    const auto now = Clock::now();
    const int starts = __atomic_load_n(&runtime_movie_starts, __ATOMIC_ACQUIRE);
    if (starts != seen_starts) {
        seen_starts = starts;
        start_at = now;
    }
    if (movie_playing) {
        start_at = {};
    }
    // a movie asked for and its first picture not decoded yet (at most 3 s), or its pictures coming
    const bool movie = movie_playing || (start_at != Clock::time_point{} && now - start_at < std::chrono::seconds(3));
    if (state == 0) {
        if (title) {
            state = 2;
            return false;
        }
        // from the end of the preparation hold (the game's threads were held and run again), or without a hold once the
        // preparation finished. Another freeze (the port's menu, the window in the background) is no such end: it
        // only waits (with the preparation going on behind it, the boost took time from the build).
        static bool held = false;
        if ((runtime_freeze_reasons() & 1u) != 0 || BbOverlay::PreparationScreenActive()) {
            held = true;
            return false;
        }
        if (runtime_freeze_flag != 0) {
            return false;
        }
        if (!port_open || !(held || BbOverlay::PreparationFinished())) {
            return false;
        }
        state = 1;
        since = now;
        std::printf("VideoOut: boot vblank %u Hz until the title (BB_FAST_BOOT)\n", BootVblankHz());
    }
    // (also while the game is frozen: the port's menu or the background pause; the boot timer drove the menu's
    // paused frames at 480 Hz with no frame limit, and the 10 s went by on the host's time)
    const bool frozen = runtime_freeze_flag != 0;
    const bool hold = movie || frozen;
    if (hold != paused && !title) {
        paused = hold;
        if (paused) {
            paused_since = now;
        } else {
            since += now - paused_since; // the 10 s count only the boosted time
        }
        std::printf("VideoOut: boot vblank %s\n",
                    paused ? (frozen ? "paused while the game is frozen" : "paused while a movie plays")
                           : "on again");
    }
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>((paused ? paused_since : now) - since).count();
    if (title || ms > 10000) {
        state = 2;
        std::printf("VideoOut: %s after %lld ms of boot vblank: vblank %u Hz\n",
                    runtime_title_shown ? "title on screen" : title ? "a start straight into play" : "no title", (long long)ms,
                    EmulatorSettings.GetVblankFrequency());
        return false;
    }
    return !paused;
}

// A start straight into play (bbport_start.h): its load, from the jump or the Continue until the level shows, runs at the
// boot boost's rate too. The games advance a level load a step per frame (U2 Continue 12.4 s at 60 Hz, 7.0 s at 480;
// a player's 60 Hz laptop took 14.3 s from the jump to the level, 2026-11-30), and nothing of it is seen: the start's
// black cover is up. Not before the jump: at 480 Hz the boot's save reads stalled (runs s7, s9 above), so the Waiting
// phase keeps the configured rate; not while a movie plays (movies are timed by the vblank) or the game is frozen.
// BB_START_LOAD_BOOST=0: off.
static bool StartLoadBoost(bool movie_playing) {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_START_LOAD_BOOST");
        return !(env && env[0] == '0') && BootVblankHz() != 0;
    }();
    if (!enabled) {
        return false;
    }
    const bool on = BbStart::Current() == BbStart::Phase::Loading && BbStart::Covering() && !movie_playing &&
                    runtime_freeze_flag == 0;
    static bool was = false;
    if (on != was) {
        was = on;
        std::printf("VideoOut: start load %s\n", on ? "at the boot rate behind the cover (BB_START_LOAD_BOOST)"
                                                     : "boost over: the configured rate");
        std::fflush(stdout);
    }
    return on;
}

namespace Vulkan {
extern std::atomic<u64> g_flips;
}
extern "C" void (*bbgpu_thread_stack_dump)(const char* reason); // bbgpu.cpp

namespace Libraries::VideoOut {

// bbport diagnosis: BB_FLIP_TIMING=1 — presented flips that come less than one vblank or less
// than 8 ms after the previous one (a guest timing its frames by vblank or flip timestamps then
// sees a zero step), with the VS check's flip number, and every 600 flips a histogram and how
// often the guest read the flip and vblank status.
std::atomic<u64> flip_status_reads{0}, vblank_status_reads{0};
static void NoteFlipTiming(u64 process_time, u64 vblank_count) {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_FLIP_TIMING");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    static u64 prev_time = 0, prev_vblank = 0, flips = 0, reports = 0;
    static std::array<u64, 4> hist{};
    const u64 dv = vblank_count - prev_vblank;
    const u64 dt = process_time - prev_time;
    ++flips;
    if (flips > 1) {
        ++hist[std::min<u64>(dv, 3)];
        if ((dv == 0 || dt < 8000) && reports++ < 2000) {
            std::printf("Flip timing: VS flip %llu presented %llu vblanks / %llu us after the last\n",
                        static_cast<unsigned long long>(Vulkan::g_flips.load()),
                        static_cast<unsigned long long>(dv), static_cast<unsigned long long>(dt));
        }
    }
    prev_time = process_time;
    prev_vblank = vblank_count;
    if (flips % 600 == 0) {
        std::printf("Flip timing: %llu flips; vblanks between flips 0:%llu 1:%llu 2:%llu 3+:%llu; "
                    "guest read flip status %llu, vblank status %llu times\n",
                    static_cast<unsigned long long>(flips), static_cast<unsigned long long>(hist[0]),
                    static_cast<unsigned long long>(hist[1]), static_cast<unsigned long long>(hist[2]),
                    static_cast<unsigned long long>(hist[3]),
                    static_cast<unsigned long long>(flip_status_reads.load()),
                    static_cast<unsigned long long>(vblank_status_reads.load()));
    }
}

constexpr static bool Is32BppPixelFormat(PixelFormat format) {
    switch (format) {
    case PixelFormat::A8R8G8B8Srgb:
    case PixelFormat::A8B8G8R8Srgb:
    case PixelFormat::A2R10G10B10:
    case PixelFormat::A2R10G10B10Srgb:
    case PixelFormat::A2R10G10B10Bt2020Pq:
        return true;
    default:
        return false;
    }
}

constexpr u32 PixelFormatBpp(PixelFormat pixel_format) {
    switch (pixel_format) {
    case PixelFormat::A16R16G16B16Float:
        return 8;
    default:
        return 4;
    }
}

VideoOutDriver::VideoOutDriver(u32 width, u32 height) {
    main_port.resolution.full_width = width;
    main_port.resolution.full_height = height;
    main_port.resolution.pane_width = width;
    main_port.resolution.pane_height = height;
    const char* separate = std::getenv("BB_PRESENT_THREAD");
    separate_swap = !(separate && separate[0] == '0');
    if (separate_swap) {
        swap_thread = std::jthread([&](std::stop_token token) { SwapThread(token); });
    }
    present_thread = std::jthread([&](std::stop_token token) { PresentThread(token); });
    // bbport: a freeze where no GPU wait is stuck (a player's "not responding" in U2 chapter 10)
    // left nothing in the log. When the game has shown no new frame for BB_FREEZE_DUMP_SECONDS
    // (20; 0: off) after its first, every thread's stack goes into the log, once a session.
    static const unsigned freeze_seconds = [] {
        const char* env = std::getenv("BB_FREEZE_DUMP_SECONDS");
        return env ? static_cast<unsigned>(std::strtoul(env, nullptr, 10)) : 20u;
    }();
    if (freeze_seconds) {
        watchdog_thread = std::jthread([](std::stop_token token) {
            Common::SetCurrentThreadName("bb:FreezeWatch");
            u64 last = 0;
            auto since = std::chrono::steady_clock::now();
            while (!token.stop_requested()) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                const u64 flips = Vulkan::g_flips.load(std::memory_order_relaxed);
                const auto now = std::chrono::steady_clock::now();
                // The preparation page or hold stops the game's flips on purpose (20-35 s with a cold driver
                // cache): not a freeze, and it must not spend the one dump. The count restarts when it ends.
                const bool held = runtime_freeze_flag != 0 || BbOverlay::PreparationScreenActive();
                if (held || flips != last || flips == 0) {
                    last = flips;
                    since = now;
                    continue;
                }
                if (now - since >= std::chrono::seconds(freeze_seconds)) {
                    std::printf("Freeze: no new frame for %u s (game flip %llu)\n", freeze_seconds,
                                static_cast<unsigned long long>(flips));
                    std::fflush(stdout);
                    if (bbgpu_thread_stack_dump) {
                        bbgpu_thread_stack_dump("no new frame");
                    }
                    // bbport (BB_FREEZE_EXIT=1, unattended test runs): the game ends after the dump. A GPU
                    // hang on Linux NVIDIA (Xid 13/109) never reports the device lost, so nothing else ends it.
                    if (const char* exit_env = std::getenv("BB_FREEZE_EXIT"); exit_env && exit_env[0] == '1') {
                        std::printf("Freeze: ending the game (BB_FREEZE_EXIT=1)\n");
                        std::fflush(stdout);
                        std::_Exit(6);
                    }
                    return;
                }
            }
        });
    }
}

void VideoOutDriver::RunPresenter(std::function<void()> work, bool if_idle) {
    if (!separate_swap) {
        work();
        return;
    }
    {
        std::scoped_lock lock{swap_mutex};
        if (if_idle && (swap_busy || !swap_queue.empty())) {
            return; // a redraw of the last frame is pointless while frames are queued
        }
        swap_queue.push_back(std::move(work));
    }
    swap_cv.notify_one();
}

void VideoOutDriver::SwapThread(std::stop_token token) {
    Common::SetCurrentThreadName("bb:Present");
    BbThreads::PreferPerformanceCores(); // bbport: hybrid CPUs
    while (true) {
        BbThreads::SampleCore(BbThreads::CorePresent);
        std::function<void()> work;
        {
            std::unique_lock lock{swap_mutex};
            swap_busy = false;
            if (!swap_cv.wait(lock, token, [this] { return !swap_queue.empty(); })) {
                return;
            }
            work = std::move(swap_queue.front());
            swap_queue.pop_front();
            swap_busy = true;
        }
        work();
    }
}

VideoOutDriver::~VideoOutDriver() = default;

int VideoOutDriver::Open(const ServiceThreadParams* params) {
    if (main_port.is_open) {
        return ORBIS_VIDEO_OUT_ERROR_RESOURCE_BUSY;
    }
    main_port.is_open = true;
    liverpool->SetVoPort(&main_port);
    return 1;
}

void VideoOutDriver::Close(s32 handle) {
    std::scoped_lock lock{mutex};

    // Mark as closed
    main_port.is_open = false;
    main_port.flip_rate = 0;
    main_port.prev_index = -1;

    // Clear port information
    std::memset(main_port.buffer_labels.data(), 0, sizeof(main_port.buffer_labels));
    std::memset(main_port.groups.data(), 0, sizeof(main_port.groups));
    std::memset(&main_port.vblank_status, 0, sizeof(main_port.vblank_status));
    main_port.flip_status = FlipStatus{};

    // Re-initialize buffers
    std::memset(main_port.buffer_slots.data(), 0, sizeof(main_port.buffer_slots));
    for (auto& buffer : main_port.buffer_slots) {
        buffer.group_index = -1;
    }

    // Clear events
    for (auto event : main_port.flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.flip_events.clear();
    for (auto event : main_port.vblank_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.vblank_events.clear();
}

VideoOutPort* VideoOutDriver::GetPort(int handle) {
    if (handle != 1) [[unlikely]] {
        return nullptr;
    }
    return &main_port;
}

int VideoOutDriver::RegisterBuffers(VideoOutPort* port, s32 startIndex, void* const* addresses,
                                    s32 bufferNum, const BufferAttribute* attribute) {
    // bbport: the display buffers the game registers (their size follows the game's own render
    // resolution, not necessarily the one VideoOut reports).
    std::printf("VideoOut: the game registered %d display buffers of %ux%u (pitch %u, format %#x)\n",
                bufferNum, attribute->width, attribute->height, attribute->pitch_in_pixel,
                static_cast<u32>(attribute->pixel_format));
    const s32 group_index = port->FindFreeGroup();
    if (group_index >= MaxDisplayBufferGroups) {
        return ORBIS_VIDEO_OUT_ERROR_NO_EMPTY_SLOT;
    }

    if (startIndex + bufferNum > MaxDisplayBuffers || startIndex > MaxDisplayBuffers ||
        bufferNum > MaxDisplayBuffers) {
        LOG_ERROR(Lib_VideoOut,
                  "Attempted to register too many buffers startIndex = {}, bufferNum = {}",
                  startIndex, bufferNum);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    const s32 end_index = startIndex + bufferNum;
    if (bufferNum > 0 &&
        std::any_of(port->buffer_slots.begin() + startIndex, port->buffer_slots.begin() + end_index,
                    [](auto& buffer) { return buffer.group_index != -1; })) {
        return ORBIS_VIDEO_OUT_ERROR_SLOT_OCCUPIED;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "startIndex = {}, bufferNum = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             startIndex, bufferNum, GetPixelFormatString(attribute->pixel_format),
             attribute->aspect_ratio, static_cast<u32>(attribute->tiling_mode), attribute->width,
             attribute->height, attribute->pitch_in_pixel, attribute->option);

    auto& group = port->groups[group_index];
    std::memcpy(&group.attrib, attribute, sizeof(BufferAttribute));
    group.is_occupied = true;

    for (u32 i = 0; i < bufferNum; i++) {
        const uintptr_t address = reinterpret_cast<uintptr_t>(addresses[i]);
        port->buffer_slots[startIndex + i] = VideoOutBuffer{
            .group_index = group_index,
            .address_left = address,
            .address_right = 0,
        };
        Vulkan::FrameCapture::AddDisplayBuffer(address);

        // Reset flip label also when registering buffer
        port->buffer_labels[startIndex + i] = 0;
        port->SignalVoLabel();

        presenter->RegisterVideoOutSurface(group, address);
        LOG_INFO(Lib_VideoOut, "buffers[{}] = {:#x}", i + startIndex, address);
    }

    return group_index;
}

int VideoOutDriver::UnregisterBuffers(VideoOutPort* port, s32 attributeIndex) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    auto& group = port->groups[attributeIndex];
    group.is_occupied = false;

    for (auto& buffer : port->buffer_slots) {
        if (buffer.group_index != attributeIndex) {
            continue;
        }
        buffer.group_index = -1;
    }

    return ORBIS_OK;
}

int VideoOutDriver::ChangeBufferAttribute(VideoOutPort* port, s32 attributeIndex,
                                          const BufferAttribute* attribute) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "attributeIndex = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             attributeIndex, GetPixelFormatString(attribute->pixel_format), attribute->aspect_ratio,
             static_cast<u32>(attribute->tiling_mode), attribute->width, attribute->height,
             attribute->pitch_in_pixel, attribute->option);

    std::unique_lock lock{port->port_mutex};
    std::memcpy(&port->groups[attributeIndex].attrib, attribute, sizeof(BufferAttribute));
    return 0;
}

// bbport: the flip argument (the game's frame number) of the last game flip whose present finished (game_frame.h).
std::atomic<s64> g_presented_flip_arg{-1};

void VideoOutDriver::Flip(const Request& req) {
    if (req.index >= 0) {
        Vulkan::LowLatency::TraceFlip(Vulkan::LowLatency::FlipStage::Taken, req.flip_arg);
    }
    // Update HDR status before presenting, then present the frame (bbport: on the swap thread).
    // bbport: the flip argument (the game's frame number) goes with the frame for the low latency
    // mode's present marker; -1: a blank frame.
    RunPresenter([this, frame = req.frame, hdr = req.port->is_hdr,
                  flip_arg = req.index >= 0 ? req.flip_arg : s64{-1}] {
        presenter->SetHDR(hdr);
        presenter->Present(frame, false, true, flip_arg);
        if (flip_arg >= 0) {
            g_presented_flip_arg.store(flip_arg, std::memory_order_relaxed);
        }
    });
    Vulkan::FrameCapture::OnFlip(req.index >= 0 ? req.port->buffer_slots[req.index].address_left
                                                : 0);
    BbHitchFlip(); // gpu/shim/bbport_sampler.cpp (BB_HITCH_MS): a long frame gets a report
    HitchFrameCounters(); // fix/vram-hitches: and its counters line

    // bbport: BB_FRAME_STATS=1 prints flip rate and frame time spread every 5 seconds.
    static const bool frame_stats = EmulatorSettingsImpl::Flag("BB_FRAME_STATS", false);
    if (frame_stats) {
        using Clock = std::chrono::steady_clock;
        static Clock::time_point window_start = Clock::now(), last = window_start;
        static u32 frames;
        static double worst_ms;
        const auto now = Clock::now();
        const double frame_ms = std::chrono::duration<double, std::milli>(now - last).count();
        // BB_STALL_MS=<ms> (diagnosis): the per-frame stall lines for frames over it (default 40)
        static const double stall_ms = [] {
            const char* env = std::getenv("BB_STALL_MS");
            return env ? std::atof(env) : 40.0;
        }();
        static bool stall_primed = false; // the counters' last values are set (a frame seen)
        worst_ms = std::max(worst_ms, frame_ms);
        static std::vector<double> intervals;
        intervals.push_back(frame_ms);
        last = now;
        // Stall diagnostics: what happened during a long frame.
        static u64 last_gpu_ns, last_images, last_image_bytes, last_buffer_bytes;
        static u64 last_t[6], last_minflt, last_sigf, last_pc, last_pp, last_rc, last_rp;
        const u64 pc = BbStats::protect_calls.load(), pp = BbStats::protect_pages.load(),
                  rc = BbStats::protect_revoke_calls.load(), rp = BbStats::protect_revoke_pages.load();
        const u64 minflt = BbStats::gpu_minor_faults.load(), sigf = BbStats::gpu_signal_faults.load();
        static u64 last_copy_cpu, last_copy_sys, last_copy_flt;
        const u64 copy_cpu = BbStats::t_copy_cpu.load(), copy_sys = BbStats::copy_sys_us.load(),
                  copy_flt = BbStats::copy_minflt.load();
        static u64 last_proc_flt, last_copy_ns, last_copy_bytes, last_rf, last_trf, last_twf;
        const u64 rf = BbStats::read_faults.load(), trf = BbStats::t_read_faults.load(),
                  twf = BbStats::t_write_faults.load();
        if (frame_ms > stall_ms && stall_primed) {
            std::printf("       fault handlers: %llu read faults %.1f ms, write faults %.1f ms\n",
                        static_cast<unsigned long long>(rf - last_rf), (trf - last_trf) / 1e6,
                        (twf - last_twf) / 1e6);
        }
        last_rf = rf;
        last_trf = trf;
        last_twf = twf;
        const u64 copy_ns = BbStats::t_copy.load(), copy_bytes = BbStats::copy_bytes.load();
        u64 proc_flt = 0;
#ifndef _WIN32
        if (rusage usage{}; getrusage(RUSAGE_SELF, &usage) == 0) {
            proc_flt = usage.ru_minflt;
        }
#endif
        const u64 t_now[6] = {BbStats::t_resident.load(), BbStats::t_protect.load(),
                              BbStats::t_image_create.load(), BbStats::t_refresh.load(),
                              BbStats::t_staging.load(), BbStats::t_host_wait.load()};
        static u64 last_draws, last_dispatches, last_subs, last_sys, last_user, last_invol, last_vol;
        const u64 draws = BbStats::draws.load(), dispatches = BbStats::dispatches.load(),
                  subs = BbStats::submissions.load(), sys_us = BbStats::gpu_sys_us.load(),
                  user_us = BbStats::gpu_user_us.load(), invol = BbStats::gpu_invol_switches.load(),
                  vol = BbStats::gpu_vol_switches.load();
        u64 gpu_ns = 0;
        if (const int clock = BbStats::gpu_thread_clock.load(); clock != -1) {
            timespec ts{};
            clock_gettime(static_cast<clockid_t>(clock), &ts);
            gpu_ns = u64(ts.tv_sec) * 1000000000ull + u64(ts.tv_nsec);
        }
        const u64 images = BbStats::images_registered.load();
        const u64 image_bytes = BbStats::image_upload_bytes.load();
        const u64 buffer_bytes = BbStats::buffer_upload_bytes.load();
        if (frame_ms > stall_ms && stall_primed) {
            char game_frame[96];
            std::printf("Stall: %.1f ms frame (%s); GPU thread on CPU %.1f ms; %llu images registered, "
                        "%.1f MB image uploads, %.1f MB buffer uploads\n",
                        frame_ms, GameFrameText(game_frame, sizeof(game_frame), true),
                        (gpu_ns - last_gpu_ns) / 1e6,
                        static_cast<unsigned long long>(images - last_images),
                        (image_bytes - last_image_bytes) / 1e6,
                        (buffer_bytes - last_buffer_bytes) / 1e6);
            std::printf("       %llu draws, %llu dispatches, %llu submissions; GPU thread user %.1f ms, "
                        "kernel %.1f ms, %llu preempted, %llu waits\n",
                        static_cast<unsigned long long>(draws - last_draws),
                        static_cast<unsigned long long>(dispatches - last_dispatches),
                        static_cast<unsigned long long>(subs - last_subs), (user_us - last_user) / 1e3,
                        (sys_us - last_sys) / 1e3, static_cast<unsigned long long>(invol - last_invol),
                        static_cast<unsigned long long>(vol - last_vol));
        }
        if (frame_ms > stall_ms && stall_primed) {
            std::printf("       ms in: resident %.1f, protect %.1f, image create %.1f, "
                        "image refresh %.1f, staging %.1f, waiting for host copies %.1f\n",
                        (t_now[0] - last_t[0]) / 1e6, (t_now[1] - last_t[1]) / 1e6,
                        (t_now[2] - last_t[2]) / 1e6, (t_now[3] - last_t[3]) / 1e6,
                        (t_now[4] - last_t[4]) / 1e6, (t_now[5] - last_t[5]) / 1e6);
            std::printf("       GPU thread page faults %llu (process %llu), protection faults %llu; "
                        "protect calls %llu (%llu pages), of which write-revoking %llu (%llu pages)\n",
                        static_cast<unsigned long long>(minflt - last_minflt),
                        static_cast<unsigned long long>(proc_flt - last_proc_flt),
                        static_cast<unsigned long long>(sigf - last_sigf),
                        static_cast<unsigned long long>(pc - last_pc),
                        static_cast<unsigned long long>(pp - last_pp),
                        static_cast<unsigned long long>(rc - last_rc),
                        static_cast<unsigned long long>(rp - last_rp));
        }
        static u64 last_wfc, last_wfi, last_wfu;
        const u64 wfc = BbStats::write_fault_count.load(), wfi = BbStats::write_fault_image_pages.load(),
                  wfu = BbStats::write_fault_images_untracked.load();
        if (frame_ms > stall_ms && stall_primed) {
            std::printf("       write faults %llu, on image pages %llu (whole image unwatched %llu)\n",
                        static_cast<unsigned long long>(wfc - last_wfc),
                        static_cast<unsigned long long>(wfi - last_wfi),
                        static_cast<unsigned long long>(wfu - last_wfu));
        }
        last_wfc = wfc;
        last_wfi = wfi;
        last_wfu = wfu;
        static u64 last_sb, last_sbr, last_sbb, last_sbns, last_rb, last_sd;
        const u64 sb = BbStats::sparse_binds.load(), sbr = BbStats::sparse_bind_ranges.load(),
                  sbb = BbStats::sparse_bind_bytes.load(), sbns = BbStats::sparse_bind_ns.load(),
                  rb = BbStats::gpu_read_backs.load(), sd = BbStats::gpu_side_downloads.load();
        if (frame_ms > stall_ms && stall_primed) {
            std::printf("       sparse binds %llu (%llu ranges, %.1f MB, %.2f ms in the call); GPU read backs %llu, "
                        "side downloads %llu\n",
                        static_cast<unsigned long long>(sb - last_sb),
                        static_cast<unsigned long long>(sbr - last_sbr), (sbb - last_sbb) / 1e6,
                        (sbns - last_sbns) / 1e6,
                        // (the frame stats line below resets these two every 5 s: since then, if so)
                        static_cast<unsigned long long>(rb >= last_rb ? rb - last_rb : rb),
                        static_cast<unsigned long long>(sd >= last_sd ? sd - last_sd : sd));
        }
        last_sb = sb;
        last_sbr = sbr;
        last_sbb = sbb;
        last_sbns = sbns;
        last_rb = rb;
        last_sd = sd;
        last_pc = pc;
        last_pp = pp;
        last_rc = rc;
        last_rp = rp;
        last_minflt = minflt;
        if (frame_ms > stall_ms && stall_primed && copy_ns > last_copy_ns) {
            std::printf("       guest copies %.1f MB in %.1f thread-ms, %.1f ms on CPU (kernel %.1f ms, "
                        "%llu page faults in large copies) (%.2f GB/s per thread)\n",
                        (copy_bytes - last_copy_bytes) / 1e6, (copy_ns - last_copy_ns) / 1e6,
                        (copy_cpu - last_copy_cpu) / 1e6, (copy_sys - last_copy_sys) / 1e3,
                        static_cast<unsigned long long>(copy_flt - last_copy_flt),
                        double(copy_bytes - last_copy_bytes) / double(copy_ns - last_copy_ns));
        }
        last_copy_ns = copy_ns;
        last_copy_cpu = copy_cpu;
        last_copy_sys = copy_sys;
        last_copy_flt = copy_flt;
        last_copy_bytes = copy_bytes;
        last_proc_flt = proc_flt;
        last_sigf = sigf;
        std::copy(std::begin(t_now), std::end(t_now), std::begin(last_t));
        last_draws = draws;
        last_dispatches = dispatches;
        last_subs = subs;
        last_sys = sys_us;
        last_user = user_us;
        last_invol = invol;
        last_vol = vol;
        last_gpu_ns = gpu_ns;
        stall_primed = true;
        last_images = images;
        last_image_bytes = image_bytes;
        last_buffer_bytes = buffer_bytes;
        ++frames;
        const double window = std::chrono::duration<double>(now - window_start).count();
        if (window >= 5.0) {
            const u32 compiles = Vulkan::g_bb_compiles.exchange(0);
            const u64 compile_ns = Vulkan::g_bb_compile_ns.exchange(0);
            if (const u32 mismatches = Shader::g_spec_count_mismatches.exchange(0)) {
                std::printf("Specializations: %u comparisons of permutations with another number of resources "
                            "(kept apart)\n",
                            mismatches);
            }
            const u64 direct = Vulkan::Scheduler::direct_recordings.exchange(0);
            const u64 faults = BbStats::tracker_faults.exchange(0);
            // GPU command thread CPU time per draw: comparable between builds even when the scene
            // (and so the frame rate) differs a little.
            static u64 window_draws = 0, window_gpu_us = 0;
            const u64 all_draws = BbStats::draws.load();
            const u64 gpu_us = BbStats::gpu_user_us.load() + BbStats::gpu_sys_us.load();
            const double us_per_draw = all_draws > window_draws
                                           ? double(gpu_us - window_gpu_us) / (all_draws - window_draws)
                                           : 0.0;
            const double draws_per_frame = frames ? double(all_draws - window_draws) / frames : 0.0;
            window_draws = all_draws;
            window_gpu_us = gpu_us;
            const u64 side_downloads = BbStats::gpu_side_downloads.exchange(0);
            char game_frame[96];
            std::printf("Frame stats: %.1f FPS, worst frame %.1f ms (vblank %u Hz); "
                        "%u shader/pipeline compiles, %.1f ms; %llu recorder syncs; "
                        "%.0f write faults/s (%.0f/s over dead GPU data, "
                        "%.0f/s read back, %.0f/s on the side queue (%.0f/s on the faulting "
                        "thread), %.0f us each), "
                        "%lld hot pages; GPU thread %.2f us/draw, "
                        "%.0f draws/frame, idle %.1f%%; blocked: recorder %.1f%%, host copies "
                        "%.1f%% (%.0f/frame), copy threads %.1f%%, GPU ticks %.1f%%; "
                        "reduced-size draws %.0f/frame of %.0f in the scene; %s\n",
                        frames / window, worst_ms, EmulatorSettings.GetVblankFrequency(), compiles,
                        compile_ns / 1e6, static_cast<unsigned long long>(direct),
                        faults / window, BbStats::dead_gpu_drops.exchange(0) / window,
                        BbStats::gpu_read_backs.exchange(0) / window,
                        side_downloads / window,
                        BbStats::fault_thread_read_backs.exchange(0) / window,
                        side_downloads ? BbStats::gpu_side_download_ns.exchange(0) / 1e3 /
                                             side_downloads
                                       : 0.0,
                        static_cast<long long>(BbStats::hot_pages.load()),
                        us_per_draw, draws_per_frame,
                        BbStats::gpu_idle_ns.exchange(0) / (window * 1e7),
                        BbStats::sync_recording_ns.exchange(0) / (window * 1e7),
                        [] { // monotonic: the VRAM: line (texture_cache.cpp) takes its own differences of it
                            static std::uint64_t seen = 0;
                            const std::uint64_t now = BbStats::host_copies_wait_ns.load();
                            const std::uint64_t d = now - seen;
                            seen = now;
                            return double(d);
                        }() / (window * 1e7),
                        frames ? double(BbStats::host_copy_waits.exchange(0)) / frames : 0.0,
                        [] { // monotonic, as above
                            static std::uint64_t seen = 0;
                            const std::uint64_t now = BbStats::copy_threads_wait_ns.load();
                            const std::uint64_t d = now - seen;
                            seen = now;
                            return double(d);
                        }() / (window * 1e7),
                        BbStats::tick_wait_ns.exchange(0) / (window * 1e7),
                        frames ? double(BbStats::reduced_draws.exchange(0)) / frames : 0.0,
                        frames ? double(BbStats::scene_draws.exchange(0)) / frames : 0.0,
                        GameFrameText(game_frame, sizeof(game_frame)));
            // bbport diagnosis: the shaders' resource table walks (flat buffers with their
            // per-lane read windows, srt.h): what the copies amount to per frame.
            if (const u64 walks = Shader::g_flatbuf_walks.exchange(0)) {
                const u64 dwords = Shader::g_flatbuf_dwords.exchange(0);
                std::printf("Constant tables: %.0f walks/frame, %.1f KiB/frame (%.0f bytes each)\n",
                            frames ? double(walks) / frames : 0.0,
                            frames ? dwords * 4.0 / 1024.0 / frames : 0.0, dwords * 4.0 / walks);
            }
            // bbport diagnosis: the guest's wait in sceGnmSubmitDone for GPU idle per frame, and
            // the done markers run mid-queue (BB_SUBMIT_MARKERS) or at the dry point.
            if (const u64 n = BbStats::submit_dones.exchange(0)) {
                std::printf("Submit done: %.0f/s, guest waits %.2f ms each; markers %llu mid, "
                            "%llu dry\n",
                            n / window, BbStats::submit_done_wait_ns.exchange(0) / 1e6 / n,
                            static_cast<unsigned long long>(BbStats::markers_mid.exchange(0)),
                            static_cast<unsigned long long>(BbStats::markers_dry.exchange(0)));
                const char* names[4] = {"doorbell", "submit", "submit+flip", "submit done"};
                std::string line;
                for (u32 site = 0; site < 4; ++site) {
                    const u64 waits = BbStats::gpu_idle_waits[site].exchange(0);
                    const u64 ns = BbStats::gpu_idle_wait_ns[site].exchange(0);
                    if (waits) {
                        line += fmt::format(" {} {:.0f}/s {:.2f} ms/frame;", names[site],
                                            waits / window, ns / 1e6 / std::max<u64>(n, 1));
                    }
                }
                std::printf("GPU idle waits:%s\n", line.c_str());
            }
            // bbport diagnosis: guest write faults resolved in order with the draws, and where the
            // faulting game thread's wait went.
            if (const u64 n = BbStats::ordered_faults.exchange(0)) {
                std::printf("Fault waits: %.0f/s; per fault %.0f us until the command thread took "
                            "it, %.0f us behind queued draws, %.0f us running\n",
                            n / window, BbStats::ordered_pickup_ns.exchange(0) / 1e3 / n,
                            BbStats::ordered_behind_ns.exchange(0) / 1e3 / n,
                            BbStats::ordered_run_ns.exchange(0) / 1e3 / n);
            }
            // bbport diagnosis: image view lookups (a view list that keeps growing slows every
            // draw that binds the image), and on hybrid CPUs the core kind of each render thread.
            {
                const u64 searches = BbStats::view_searches.exchange(0);
                const u64 searched = BbStats::view_entries_searched.exchange(0);
                std::printf("Image views: %.0f searches/s over %.0f entries/s (%.1f each), %llu "
                            "created; longest list %u views (image 0x%llx)\n",
                            searches / window, searched / window,
                            searches ? double(searched) / searches : 0.0,
                            static_cast<unsigned long long>(BbStats::views_created.exchange(0)),
                            BbStats::view_list_max.load(),
                            static_cast<unsigned long long>(BbStats::view_list_max_address.load()));
#ifdef _WIN32
                if (!BbThreads::PerformanceProcessors().empty()) {
                    static constexpr const char* names[BbThreads::CoreRoles] = {
                        "GPU command", "draw recording", "Vulkan recording", "present"};
                    std::string line;
                    for (int r = 0; r < BbThreads::CoreRoles; ++r) {
                        const unsigned e = BbThreads::core_samples[r][0].exchange(0);
                        const unsigned p = BbThreads::core_samples[r][1].exchange(0);
                        char part[96];
                        std::snprintf(part, sizeof(part), "%s%s %.0f%%", r ? ", " : "", names[r],
                                      e + p ? 100.0 * p / (e + p) : 0.0);
                        line += part;
                    }
                    std::printf("Render threads on performance cores: %s\n", line.c_str());
                }
#endif
            }
            // Where the compile time went (shader translation, SPIR-V, modules, pipelines).
            if (compiles) {
                std::printf("Compile time: %u shaders translated %.1f ms, SPIR-V %.1f ms, modules "
                            "%.1f ms; %u compute pipelines %.1f ms; %u graphics pipelines on the "
                            "GPU thread %.1f ms\n",
                            Vulkan::g_bb_translations.exchange(0),
                            Vulkan::g_bb_translate_ns.exchange(0) / 1e6,
                            Vulkan::g_bb_emit_ns.exchange(0) / 1e6,
                            Vulkan::g_bb_module_ns.exchange(0) / 1e6,
                            Vulkan::g_bb_cs_pipelines.exchange(0),
                            Vulkan::g_bb_cs_pipeline_ns.exchange(0) / 1e6,
                            Vulkan::g_bb_gfx_pipelines.exchange(0),
                            Vulkan::g_bb_gfx_pipeline_ns.exchange(0) / 1e6);
            }
            // Frame pacing: spread of the guest flip intervals (judder that the mean hides).
            if (intervals.size() > 2) {
                std::vector<double> sorted = intervals;
                std::sort(sorted.begin(), sorted.end());
                const double median = sorted[sorted.size() / 2];
                double sum = 0, sq = 0;
                u32 spikes = 0, over25 = 0, over33 = 0, over50 = 0;
                for (const double ms : intervals) {
                    sum += ms;
                    sq += ms * ms;
                    spikes += ms > 1.5 * median;
                    // Hitches by absolute length (comparable between runs at any frame rate).
                    over25 += ms > 25.0;
                    over33 += ms > 33.3;
                    over50 += ms > 50.0;
                }
                const double mean = sum / intervals.size();
                std::printf("Frame pacing: median %.2f ms, stddev %.2f ms, p99 %.2f ms, "
                            "%u frames over 1.5x median; frames over 25/33/50 ms: %u/%u/%u\n",
                            median, std::sqrt(std::max(0.0, sq / intervals.size() - mean * mean)),
                            sorted[std::min(sorted.size() - 1, sorted.size() * 99 / 100)], spikes,
                            over25, over33, over50);
            }
            intervals.clear();
            window_start = now;
            frames = 0;
            worst_ms = 0;
        }
    }

    // Update flip status.
    auto* port = req.port;
    {
        std::unique_lock lock{port->port_mutex};
        auto& flip_status = port->flip_status;
        flip_status.count++;
        flip_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
        flip_status.tsc = Libraries::Kernel::sceKernelReadTsc();
        flip_status.flip_arg = req.flip_arg;
        flip_status.current_buffer = req.index;
        if (req.eop) {
            --flip_status.gc_queue_num;
        }
        --flip_status.flip_pending_num;
        NoteFlipTiming(flip_status.process_time, main_port.vblank_status.count);
    }

    // Trigger flip events for the port.
    for (auto event : port->flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->TriggerEvent(
                static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                Kernel::OrbisKernelEvent::Filter::VideoOut,
                reinterpret_cast<void*>(static_cast<u64>(OrbisVideoOutInternalEventId::Flip) |
                                        (req.flip_arg << 16)));
        }
    }

    // Reset prev flip label
    if (port->prev_index != -1) {
        port->buffer_labels[port->prev_index] = 0;
        port->SignalVoLabel();
    }
    // save to prev buf index
    port->prev_index = req.index;
}

void VideoOutDriver::DrawBlankFrame() {
    RunPresenter([this] {
        // (none while the menu's paused frame is held and every other one is the GPU thread's: the next tick)
        if (const auto empty_frame = presenter->PrepareBlankFrame(true)) {
            presenter->Present(empty_frame, false, false);
        }
    }, true);
}

// bbport: the menu's pause (window.cpp MenuPause): the last frame shown again as it is, the menu drawn over it
// (Presenter::PreparePausedFrame keeps it from the GPU thread meanwhile). Released when the pause ends.
void VideoOutDriver::DrawPausedFrame() {
    paused_frame_shown = true;
    RunPresenter([this] {
        if (Vulkan::Frame* frame = presenter->PreparePausedFrame()) {
            presenter->Present(frame, true);
        } else if (!presenter->HasLastGameFrame()) {
            // no game frame to show again (none yet, or a blank frame was drawn into it): the menu over a blank one
            if (const auto empty_frame = presenter->PrepareBlankFrame(true)) {
                presenter->Present(empty_frame, false, false);
            }
        }
    }, true);
}

void VideoOutDriver::DrawLastFrame() {
    RunPresenter([this] {
        const auto frame = presenter->PrepareLastFrame();
        if (frame != nullptr) {
            presenter->Present(frame, true);
        }
    }, true);
}

namespace {
/// bbport diagnosis: when the guest submitted its last flip, and the gap before it.
std::atomic<s64> last_flip_submit_ns{0}, last_flip_interval_ns{0};
} // namespace

namespace {
std::atomic<u64> eop_flips_reached{0};
std::mutex eop_flip_mutex;
std::condition_variable eop_flip_cv;
} // namespace

bool VideoOutDriver::SubmitFlip(VideoOutPort* port, s32 index, s64 flip_arg,
                                bool is_eop /*= false*/) {
    if (index != -1) {
        const s64 now = std::chrono::steady_clock::now().time_since_epoch().count();
        const s64 last = last_flip_submit_ns.exchange(now, std::memory_order_relaxed);
        const s64 gap = last ? now - last : 0;
        last_flip_interval_ns.store(gap, std::memory_order_relaxed);
        // BB_FLIP_LOG=1: the gaps between the guest's flips (its frame times), every 5 s.
        static const bool flip_log = [] {
            const char* env = std::getenv("BB_FLIP_LOG");
            return env && env[0] == '1';
        }();
        if (flip_log && gap) {
            static std::array<u32, 6> buckets{};
            static s64 window = now;
            const s64 ms = gap / 1'000'000;
            ++buckets[ms < 4 ? 0 : ms < 10 ? 1 : ms < 15 ? 2 : ms < 20 ? 3 : ms < 40 ? 4 : 5];
            // Frames well off the 60 Hz cadence, with the VS check's flip number.
            static u32 odd_reports = 0;
            if ((gap < 10'000'000 || gap > 25'000'000) && odd_reports++ < 3000) {
                std::printf("Flip gap: VS flip %llu after %.1f ms\n",
                            static_cast<unsigned long long>(Vulkan::g_flips.load()),
                            static_cast<double>(gap) / 1e6);
            }
            if (now - window >= 5'000'000'000) {
                std::printf("Flip gaps: <4 ms %u, 4-10 %u, 10-15 %u, 15-20 %u, 20-40 %u, 40+ %u\n",
                            buckets[0], buckets[1], buckets[2], buckets[3], buckets[4],
                            buckets[5]);
                buckets.fill(0);
                window = now;
            }
        }
    }
    {
        std::unique_lock lock{port->port_mutex};
        if (index != -1 && port->flip_status.flip_pending_num > 16) {
            LOG_ERROR(Lib_VideoOut, "Flip queue is full");
            return false;
        }

        if (is_eop) {
            ++port->flip_status.gc_queue_num;
        }
        ++port->flip_status.flip_pending_num; // integral GPU and CPU pending flips counter
        port->flip_status.submit_tsc = Libraries::Kernel::sceKernelReadTsc();
    }

    if (!is_eop) {
        // Non EOP flips can arrive from any thread so ask GPU thread to perform them
        liverpool->SendCommand([=, this]() { SubmitFlipInternal(port, index, flip_arg, is_eop); });
    } else {
        SubmitFlipInternal(port, index, flip_arg, is_eop);
        {
            std::scoped_lock lock{eop_flip_mutex};
            eop_flips_reached.fetch_add(1, std::memory_order_relaxed);
        }
        eop_flip_cv.notify_all();
    }

    return true;
}

u64 EopFlipsReached() {
    return eop_flips_reached.load(std::memory_order_relaxed);
}

void WaitEopFlipsReached(u64 count, u32 timeout_ms) {
    std::unique_lock lock{eop_flip_mutex};
    eop_flip_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [count] {
        return eop_flips_reached.load(std::memory_order_relaxed) >= count;
    });
}

// bbport: the flip argument of the last flip the GPU command thread reached (in order after its frame's commands): the
// games pass their frame number (the projection jitter's game side, CameraMotion).
std::atomic<s64> g_gpu_flip_arg{-1};

GameFrames CurrentGameFrames() {
    const volatile u64* count = runtime_game_frame_count;
    return {count ? static_cast<s64>(*count) : s64{-1}, g_gpu_flip_arg.load(std::memory_order_relaxed),
            g_presented_flip_arg.load(std::memory_order_relaxed)};
}

const char* GameFrameText(char* out, std::size_t size, bool full) {
    const GameFrames f = CurrentGameFrames();
    if (f.started < 0) {
        std::snprintf(out, size, "game frame unknown");
        return out;
    }
    if (!full) {
        std::snprintf(out, size, "game frame %lld", static_cast<long long>(f.started));
        return out;
    }
    char submitted[24] = "none", presented[24] = "none";
    if (f.submitted >= 0) {
        std::snprintf(submitted, sizeof(submitted), "%lld", static_cast<long long>(f.submitted));
    }
    if (f.presented >= 0) {
        std::snprintf(presented, sizeof(presented), "%lld", static_cast<long long>(f.presented));
    }
    std::snprintf(out, size, "game frame %lld started, %s submitted, %s presented",
                  static_cast<long long>(f.started), submitted, presented);
    return out;
}

void VideoOutDriver::SubmitFlipInternal(VideoOutPort* port, s32 index, s64 flip_arg, bool is_eop) {
    if (index != -1) {
        g_gpu_flip_arg.store(flip_arg, std::memory_order_relaxed);
    }
    Vulkan::Frame* frame;
    if (index == -1) {
        frame = presenter->PrepareBlankFrame(false);
    } else {
        const auto& buffer = port->buffer_slots[index];
        ASSERT_MSG(buffer.group_index >= 0, "Trying to flip an unregistered buffer!");
        const auto& group = port->groups[buffer.group_index];
        frame = presenter->PrepareFrame(group, buffer.address_left);
    }

    {
        std::scoped_lock lock{mutex};
        requests.push({
            .frame = frame,
            .port = port,
            .flip_arg = flip_arg,
            .index = index,
            .eop = is_eop,
        });
    }
    if (index != -1) {
        Vulkan::LowLatency::TraceFlip(Vulkan::LowLatency::FlipStage::GpuReached, flip_arg);
    }
    request_cv.notify_one();
    if (index != -1) {
        // bbport even presents: the next frame's GPU work waits for this one's post work
        Vulkan::LowLatency::GateAfterFlip(flip_arg, frame->ready_tick);
    }
}

namespace {
std::atomic<s64> movie_frame_ns{0};

bool MovieActive(std::chrono::steady_clock::time_point now) {
    const s64 last = movie_frame_ns.load(std::memory_order_relaxed);
    return last && now.time_since_epoch().count() - last < 300'000'000;
}
} // namespace

void NoteMovieFrame() {
    movie_frame_ns.store(std::chrono::steady_clock::now().time_since_epoch().count(),
                         std::memory_order_relaxed);
}

// bbport: the last movie pictures decoded (a game cycles a few output buffers): address and end.
// Written by the decode thread, read by the draw threads; an entry is replaced whole only after
// pictures stopped for 300 ms, so a torn read is at worst one frame's wrong answer.
namespace {
constexpr u32 MoviePictureSlots = 16;
std::array<std::atomic<u64>, MoviePictureSlots> movie_picture_start{};
std::array<std::atomic<u64>, MoviePictureSlots> movie_picture_end{};
std::atomic<u32> movie_picture_next{0};
} // namespace

std::atomic<bool> g_movie_pictures_live{false};

void NoteMoviePicture(const void* address, u64 size) {
    const u64 start = reinterpret_cast<u64>(address);
    if (!start || !size) {
        return;
    }
    bool known = false;
    for (u32 i = 0; i < MoviePictureSlots && !known; ++i) {
        known = movie_picture_start[i].load(std::memory_order_relaxed) == start &&
                movie_picture_end[i].load(std::memory_order_relaxed) == start + size;
    }
    if (!known) {
        const u32 slot = movie_picture_next.fetch_add(1, std::memory_order_relaxed) %
                         MoviePictureSlots;
        movie_picture_start[slot].store(start, std::memory_order_relaxed);
        movie_picture_end[slot].store(start + size, std::memory_order_relaxed);
    }
    g_movie_pictures_live.store(true, std::memory_order_release);
}

bool ReadsMoviePicture(u64 address, u64 size) {
    for (u32 i = 0; i < MoviePictureSlots; ++i) {
        const u64 start = movie_picture_start[i].load(std::memory_order_relaxed);
        if (start && address < movie_picture_end[i].load(std::memory_order_relaxed) &&
            address + size > start) {
            return true;
        }
    }
    return false;
}

void MoviePicturesExpire() {
    if (!g_movie_pictures_live.load(std::memory_order_relaxed) ||
        MovieActive(std::chrono::steady_clock::now())) {
        return;
    }
    g_movie_pictures_live.store(false, std::memory_order_relaxed);
    for (u32 i = 0; i < MoviePictureSlots; ++i) {
        movie_picture_start[i].store(0, std::memory_order_relaxed);
        movie_picture_end[i].store(0, std::memory_order_relaxed);
    }
}

s64 LastFlipIntervalNs() {
    return last_flip_interval_ns.load(std::memory_order_relaxed);
}

void PaceGuestFlip() {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_FRAME_PACE");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    // the frame limit's period, else the vblank's (a game at the display rate)
    static const auto period = std::chrono::nanoseconds(
        1000000000 / (EmulatorSettings.GetFrameLimit() ? EmulatorSettings.GetFrameLimit()
                                                       : EmulatorSettings.GetVblankFrequency()));
    static const bool logged = [] {
        std::printf("VideoOut: guest flips paced (BB_FRAME_PACE)\n");
        return true;
    }();
    (void)logged;
    static std::mutex pace_mutex;
    static std::chrono::steady_clock::time_point next{};
    std::chrono::steady_clock::time_point slot;
    {
        std::scoped_lock lock{pace_mutex};
        const auto now = std::chrono::steady_clock::now();
        // one period after the last slot; a frame later than that starts the cadence again from now
        next = next.time_since_epoch().count() == 0 || next + period < now ? now : next;
        slot = next;
        next += period;
    }
    // sleep to within 1 ms of the slot (Windows sleeps are ~1 ms coarse), then spin
    const auto coarse = slot - std::chrono::milliseconds(1);
    if (std::chrono::steady_clock::now() < coarse) {
        std::this_thread::sleep_until(coarse);
    }
    while (std::chrono::steady_clock::now() < slot) {
        std::this_thread::yield();
    }
}

namespace {
// bbport latency pacing (vk_low_latency.cpp): the frame rate cap the frame start keeps, and
// whether it does (then the present thread's slot hold stands aside).
std::atomic<s64> cap_period_ns{0};
std::atomic<bool> start_paced{false};
} // namespace

s64 FrameCapPeriodNs() {
    return cap_period_ns.load(std::memory_order_relaxed);
}

void SetStartPaced(bool paced) {
    start_paced.store(paced, std::memory_order_relaxed);
}

void VideoOutDriver::PresentThread(std::stop_token token) {
    const std::chrono::nanoseconds vblank_period(1000000000 /
                                                 EmulatorSettings.GetVblankFrequency());

    Common::SetCurrentThreadName("shadPS4:PresentThread");
    BbThreads::PreferPerformanceCores(); // bbport: hybrid CPUs
    Common::SetCurrentThreadRealtime(vblank_period);
    // bbport test switch: BB_DEBUG_PRESENT_CPU=<n> pins this thread to logical CPU n (a slow core)
    if (const char* cpu = std::getenv("BB_DEBUG_PRESENT_CPU"); cpu && cpu[0]) {
#ifdef _WIN32
        SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR(1) << std::strtol(cpu, nullptr, 10));
#endif
        std::printf("VideoOut: present thread pinned to CPU %s (BB_DEBUG_PRESENT_CPU)\n", cpu);
    }

    Common::AccurateTimer timer{vblank_period};

    // bbport: frame limit (see EmulatorSettings::GetFrameLimit). A request waits in the queue
    // until its slot; slots advance by one period (no drift) but never lag behind by more.
    // bbport latency pacing (vk_low_latency.cpp, with the low latency mode on): the Frame rate is
    // also the frame limit, kept at the game's frame start (before its input) instead of by
    // holding finished frames for a vblank tick: a frame is shown as soon as it is done. The game
    // still gets its vblanks at the Frame rate.
    // The limit can change while the game runs (the in-game menu's Frame rate limit; frame generation switched on
    // or off changes what it means for the game's frames): taken at the top of each tick (take_frame_limit), never
    // within one.
    u32 frame_limit = 0;
    std::chrono::nanoseconds frame_period{0};
    auto next_flip = std::chrono::steady_clock::now();
    // with a frame limit (uncapped presets) a queued flip is presented as soon as it
    // arrives and its slot allows, between vblanks, instead of on the next vblank tick.
    bool immediate_flips = false;
    u32 limit_setting = ~0u;
    const auto take_frame_limit = [&] {
        const u32 setting = EmulatorSettings.GetFrameLimit();
        if (setting == limit_setting) {
            return;
        }
        const bool first = limit_setting == ~0u;
        limit_setting = setting;
        frame_limit = setting ? setting
                              : (Vulkan::LowLatency::StartPacingRequested() ? EmulatorSettings.GetVblankFrequency()
                                                                            : 0u);
        frame_period = frame_limit ? std::chrono::nanoseconds(1000000000 / frame_limit) : std::chrono::nanoseconds(0);
        immediate_flips = frame_limit != 0;
        next_flip = std::chrono::steady_clock::now(); // the slots start again at the new period
        std::printf("VideoOut: vblank %u Hz, frame limit %u FPS%s\n", EmulatorSettings.GetVblankFrequency(),
                    frame_limit, first ? "" : " (changed in the menu)");
    };
    BbLive::TakePresent();
    take_frame_limit();

    const auto receive_request = [this] -> Request {
        std::scoped_lock lk{mutex};
        if (!requests.empty()) {
            const auto request = requests.front();
            requests.pop();
            return request;
        }
        return {};
    };

    // bbport: prerecorded movies (Uncharted's cutscenes) show one video frame per vblank of
    // a 60 Hz display and played too fast at 120 Hz. While a movie is being decoded the guest
    // gets vblanks and flips at 60 Hz; gameplay keeps the configured rate.
    const bool fast_vblank = EmulatorSettings.GetVblankFrequency() > 60;
    constexpr std::chrono::nanoseconds movie_period{1000000000 / 60};
    auto next_movie_vblank = std::chrono::steady_clock::now();

    // bbport: fast boot (BootVblankBoost): the boosted ticks run on a timer of their own
    const std::chrono::nanoseconds boot_period(1000000000 / std::max<u32>(BootVblankHz(), 1));
    Common::AccurateTimer boot_timer{boot_period};
    Common::AccurateTimer& vblank_timer = timer;

    while (!token.stop_requested()) {
        BbThreads::SampleCore(BbThreads::CorePresent);
        // bbport: this thread's boundary for the options that change while the game runs (bbport_live.h).
        BbLive::TakePresent();
        take_frame_limit();
        const bool movie_now = MovieActive(std::chrono::steady_clock::now());
        const bool boot_boost = BootVblankBoost(main_port.is_open, movie_now) || StartLoadBoost(movie_now);
        Common::AccurateTimer& timer = boot_boost ? boot_timer : vblank_timer;
        timer.Start();
        const auto tick_deadline = std::chrono::steady_clock::now() + (boot_boost ? boot_period : vblank_period);

        if (DebugState.IsGuestThreadsPaused()) {
            DrawLastFrame();
            timer.End();
            continue;
        }
        // bbport diagnosis (BB_TIME_SCALE, runtime_kernel.c): at a scale below 1 only that share
        // of the vblank ticks reach the guest, matching its slowed clocks.
        {
            static double share = 0.0;
            const double scale = runtime_time_scale_now();
            if (scale < 1.0) {
                share += scale;
                if (share < 1.0) {
                    timer.End();
                    continue;
                }
                share -= 1.0;
            }
        }

        // Check if it's time to take a request.
        auto& vblank_status = main_port.vblank_status;
        const auto now = std::chrono::steady_clock::now();
        const bool movie = fast_vblank && MovieActive(now);
        if (movie) {
            if (now + vblank_period / 2 < next_movie_vblank) {
                timer.End();
                continue;
            }
            next_movie_vblank = std::max(next_movie_vblank + movie_period, now - movie_period);
        }
        // bbport latency pacing: while the frame start keeps the cap, the slot hold stands aside
        // (one limiter); the cap the frame start keeps (0: none now: a movie, the boot's fast
        // vblank, a freeze or a flip rate change the cadence)
        if (frame_limit && start_paced.load(std::memory_order_relaxed) && next_flip > now) {
            next_flip = now;
        }
        cap_period_ns.store(frame_limit && !movie && !boot_boost && runtime_freeze_flag == 0 &&
                                    main_port.flip_rate == 0
                                ? frame_period.count()
                                : 0,
                            std::memory_order_relaxed);
        const bool flip_slot = movie || !frame_limit || boot_boost || now >= next_flip;
        // bbport: while the game's threads are frozen (preparation page/hold) its clocks stand still
        // (runtime_kernel.c) and so do its vblanks: no count step and no events, so it resumes without a jump. A
        // host tick count paces the frames here meanwhile (the frozen vblank count would stall them).
        static u64 frozen_ticks = 0;
        const bool guest_frozen = runtime_freeze_flag != 0;
        // bbport: the game frozen with the port's menu open (its pause; or another freeze while it is open): no
        // flips come, the presenter shows the last frame again. Its frame goes back to the GPU thread's free list
        // once that ends (else at the next frame shown).
        const bool menu_paused = guest_frozen && BbOverlay::MenuOpen();
        if (!menu_paused && paused_frame_shown) {
            paused_frame_shown = false;
            RunPresenter([this] { presenter->ReleasePausedFrame(); }, false);
        }
        const u64 tick = guest_frozen ? frozen_ticks++ : vblank_status.count;
        // bbport: the full-screen preparation page is drawn opaque over whatever is presented; before the game opens
        // its video port, blank frames carry it at half the vblank rate (holding the game's flips instead upset its
        // frame rotation: the title flickered afterwards).
        if (BbOverlay::PreparationScreenActive() && !main_port.is_open) {
            if (tick % 2 == 0) {
                DrawBlankFrame();
            }
        } else if (flip_slot && tick % (main_port.flip_rate + 1) == 0) {
            const auto request = receive_request();
            if (request && frame_limit) {
                next_flip = std::max(next_flip + frame_period, now - frame_period);
            }
            if (!request) {
                if (timer.GetTotalWait().count() < 0) { // Dont draw too fast
                    // bbport: the page over a later launch's wait (the game held after it opened its video port,
                    // vk_pipeline_serialization.cpp): no flips come, so blank frames carry the page (opaque).
                    if (!main_port.is_open || BbOverlay::PreparationScreenActive()) {
                        DrawBlankFrame();
                    } else if (ImGui::Core::MustKeepDrawing()) {
                        DrawLastFrame();
                    } else if (menu_paused) {
                        // bbport: the game stands still behind the port's menu (window.cpp MenuPause): its last
                        // frame is shown again with the menu drawn over it, at the vblank rate (the frame rate
                        // limit kept), so the menu goes on answering and animating.
                        DrawPausedFrame();
                        if (frame_limit) {
                            next_flip = std::max(next_flip + frame_period, now - frame_period);
                        }
                    }
                }
            } else {
                Flip(request);
                FRAME_END;
            }
        }

        if (!guest_frozen) {
            // Needs lock here as can be concurrently read by `sceVideoOutGetVblankStatus`
            std::scoped_lock lock{main_port.vo_mutex};

            // Trigger flip events for the port
            for (auto event : main_port.vblank_events) {
                auto equeue = Kernel::GetEqueue(event);
                if (equeue != nullptr) {
                    equeue->TriggerEvent(
                        static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                        Kernel::OrbisKernelEvent::Filter::VideoOut,
                        reinterpret_cast<void*>(
                            static_cast<u64>(OrbisVideoOutInternalEventId::Vblank) |
                            (vblank_status.count << 16)));
                }
            }

            // Update vblank status
            vblank_status.count++;
            vblank_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
            vblank_status.tsc = Libraries::Kernel::sceKernelReadTsc();
            main_port.vblank_cv.notify_all();
        }

        if (!immediate_flips || main_port.flip_rate != 0 || movie) {
            timer.End();
            continue;
        }
        while (!token.stop_requested()) {
            {
                std::unique_lock lk{mutex};
                if (!request_cv.wait_until(lk, tick_deadline,
                                           [&] { return !requests.empty(); })) {
                    break; // next vblank
                }
            }
            if (start_paced.load(std::memory_order_relaxed)) {
                next_flip = std::min(next_flip, std::chrono::steady_clock::now());
            }
            if (std::chrono::steady_clock::now() < next_flip) {
                if (next_flip >= tick_deadline) {
                    break;
                }
                std::this_thread::sleep_until(next_flip);
            }
            const auto now = std::chrono::steady_clock::now();
            const auto request = receive_request();
            if (request) {
                next_flip = std::max(next_flip + frame_period, now - frame_period);
                Flip(request);
                FRAME_END;
            }
        }
        std::this_thread::sleep_until(tick_deadline);
    }
}

} // namespace Libraries::VideoOut
