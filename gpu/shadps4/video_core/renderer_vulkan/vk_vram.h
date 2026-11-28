// bbport: video memory accounting shared by the allocators, and the test knob that makes a big
// card behave like a small one.
//   BB_TEST_VRAM_MB=N    the card has N MiB of device-local memory: the budget the port computes
//                        from, and a hard limit (an allocation over it fails with
//                        VK_ERROR_OUT_OF_DEVICE_MEMORY as on drivers that do not page to system
//                        memory).
//   BB_TEST_VRAM_SOFT=1  with it: report N but do not fail allocations (drivers that page).
//   BB_VRAM_LOG=1        a line with the memory split every 5 s.
//   BB_VRAM_STATS=1      diagnostics: a "VRAM stats:" line every 30 s (where the video memory is,
//                        what a give-back could free) and a "VRAM load:" line around each level or
//                        area load (Rasterizer::VramStats).
#pragma once

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "common/types.h"

namespace Vulkan::Vram {

inline u64 EnvMiB(const char* name) {
    const char* env = std::getenv(name);
    return env ? std::strtoull(env, nullptr, 10) : 0;
}

/// The simulated device-local size in bytes, 0 when not simulating.
inline u64 TestLimit() {
    static const u64 limit = EnvMiB("BB_TEST_VRAM_MB") << 20;
    return limit;
}

inline bool TestHard() {
    static const bool hard = [] {
        const char* env = std::getenv("BB_TEST_VRAM_SOFT");
        return !(env && env[0] == '1');
    }();
    return hard;
}

/// BB_VRAM_LEGACY=1: the behaviour before the low-memory work (A/B tests).
inline bool Legacy() {
    static const bool legacy = [] {
        const char* env = std::getenv("BB_VRAM_LEGACY");
        return env && env[0] == '1';
    }();
    return legacy;
}

/// BB_TEST_VRAM_STRICT=1: an image allocation that does not fit the simulated card fails for
/// good (a driver that cannot page); otherwise the over-budget fallback is let through (the
/// usual Windows behaviour: the driver pages other memory out).
inline bool Strict() {
    static const bool strict = [] {
        const char* env = std::getenv("BB_TEST_VRAM_STRICT");
        return env && env[0] == '1';
    }();
    return strict;
}

inline bool Log() {
    static const bool log = [] {
        const char* env = std::getenv("BB_VRAM_LOG");
        return env && env[0] == '1';
    }();
    return log;
}

/// BB_VRAM_STATS=1 (diagnostics, off by default).
inline bool Stats() {
    static const bool stats = [] {
        const char* env = std::getenv("BB_VRAM_STATS");
        return env && env[0] == '1';
    }();
    return stats;
}

// BB_VRAM_STATS: guest memory mapped and unmapped for the GPU (a burst is a level or area load),
// and the checkpoint test jumps (BB_TEST_JUMP_EVERY, bbport_saves.cpp): each one starts a load.
inline std::atomic<u64> guest_mapped_bytes{0}, guest_unmapped_bytes{0};
inline std::atomic<u64> guest_map_calls{0}, guest_unmap_calls{0};
inline std::atomic<u32> test_jump_seq{0};

// Bytes by owner (device-local memory the port allocated).
inline std::atomic<u64> image_bytes{0}, image_count{0};
inline std::atomic<u64> arena_bytes{0}, arena_count{0}, arena_host_bytes{0};
inline std::atomic<u64> buffer_bytes{0}; ///< device-local VMA buffers
/// BB_VRAM_STATS: buffer_bytes by VideoCore::MemoryType (DeviceLocal, HostUncached, HostCached,
/// Stream, Sparse), with their counts.
inline std::atomic<u64> buffer_kind_bytes[5]{}, buffer_kind_count[5]{};
// Set by the instance: whether `bytes` more device-local memory fit the (simulated) card.
inline bool (*allows)(u64 bytes) = nullptr;
inline bool Allows(u64 bytes) {
    return !allows || allows(bytes);
}

inline std::atomic<bool> urgent{false}; ///< an allocation went over the budget: collect hard
/// fix/review-vram: an image allocation that failed even over the budget frees memory at once. The
/// texture cache sets this on the thread inside FindImage (its lock held, the draw's recording owned
/// by this thread): it evicts images the request does not use, waits for the GPU so their memory is
/// destroyed, and returns the bytes freed (0: nothing could go). Null elsewhere.
struct Reclaimer {
    virtual u64 Reclaim(u64 bytes) = 0;
};
inline thread_local Reclaimer* reclaimer = nullptr;
inline std::atomic<u64> reclaims{0}, reclaimed_bytes{0}; ///< those emergency evictions
inline std::atomic<u64> failed_allocs{0}, recovered_allocs{0}, host_fallbacks{0};

/// The game's share of a discrete card's video memory at start (the driver's budget less the
/// system reserve; the simulated size with BB_VRAM_SIMULATE_MIB). 0: integrated GPU or not known.
inline std::atomic<u64> startup_budget{0};

// feature/low-vram: counters that are always kept (relaxed atomics, a few per texture event), for
// the "VRAM:" log line (TextureCache::ReportVram, every 5 s while something happens, else every
// 30 s) and the performance display's Textures row (bbport_perfhud.cpp).
//   evictions / evicted_bytes:    images the texture cache's collector evicted (FreeImage)
//   recreated / recreated_bytes:  new images with the key of one evicted in the last minutes (the
//                                 eviction was undone: it cost an upload and gained nothing)
//   uploads / upload_bytes / upload_ns / upload_max_ns: texture uploads (RefreshImage) and the
//                                 recording thread's time in them
//   creates / create_ns / create_max_ns: Vulkan images made (Image::Image), and their time
//   stalls:                       creates and uploads that took 2 ms or more each
//   load_cleanups / load_cleanup_bytes: collections at a level or area load (BB_GC_LOAD_CLEAN)
//   demoted / promoted:           memory priority changes (BB_VRAM_PRIORITY)
inline std::atomic<u64> evictions{0}, evicted_bytes{0}, recreated{0}, recreated_bytes{0};
inline std::atomic<u64> uploads{0}, upload_bytes{0}, upload_ns{0}, upload_max_ns{0};
inline std::atomic<u64> creates{0}, create_ns{0}, create_max_ns{0}, stalls{0};
inline std::atomic<u64> load_cleanups{0}, load_cleanup_bytes{0}, demoted{0}, promoted{0};
/// BB_VRAM_SIMULATE_MIB: the ballast and the simulated size (set by the instance; 0: not simulating),
/// so the performance display can leave the ballast out.
inline std::atomic<u64> sim_ballast_bytes{0}, sim_size_bytes{0};

/// A stall threshold for the counters above: one create or upload of 2 ms or more.
inline constexpr u64 StallNs = 2'000'000;

inline void NoteMax(std::atomic<u64>& max, u64 value) {
    u64 seen = max.load(std::memory_order_relaxed);
    while (value > seen && !max.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
    }
}

/// Times one create or upload into the counters above (steady clock, two reads).
struct EventTimer {
    std::atomic<u64>& count;
    std::atomic<u64>& total_ns;
    std::atomic<u64>& max_ns;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ~EventTimer() {
        const u64 ns = u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now() - start)
                               .count());
        count.fetch_add(1, std::memory_order_relaxed);
        total_ns.fetch_add(ns, std::memory_order_relaxed);
        NoteMax(max_ns, ns);
        if (ns >= StallNs) {
            stalls.fetch_add(1, std::memory_order_relaxed);
        }
    }
};

// fix/vram-hitches: always-kept counters for the per-frame hitch line (BB_HITCH_MS, videoout
// driver.cpp): the kernel calls a long frame can wait in, each with its count, time and longest.
//   mem_allocs / mem_frees:   VMA's vkAllocateMemory / vkFreeMemory (blocks and dedicated memory)
//   queue_submits:            vkQueueSubmit on the graphics queue (the scheduler's submissions)
//   sparse_binds:             vkQueueBindSparse (the buffer arenas)
//   gc_passes:                the texture cache's collector (GarbageCollectImages)
inline std::atomic<u64> mem_allocs{0}, mem_alloc_ns{0}, mem_alloc_max_ns{0}, mem_alloc_bytes{0};
inline std::atomic<u64> mem_alloc_host_bytes{0}; ///< of mem_alloc_bytes: memory types that are not device-local
inline std::atomic<u64> mem_frees{0}, mem_free_ns{0}, mem_free_max_ns{0};
inline std::atomic<u64> queue_submits{0}, queue_submit_ns{0}, queue_submit_max_ns{0};
inline std::atomic<u64> sparse_binds{0}, sparse_bind_ns{0}, sparse_bind_max_ns{0};
inline std::atomic<u64> gc_passes{0}, gc_ns{0}, gc_max_ns{0};
/// Staging buffers for uploads over one ring block (16 MiB): made new (memory the copy threads
/// touch for the first time) or reused.
inline std::atomic<u64> staging_large_new{0}, staging_large_new_bytes{0}, staging_large_reused{0};

/// Times one call into the counters above (no stall count).
struct SpanTimer {
    std::atomic<u64>& count;
    std::atomic<u64>& total_ns;
    std::atomic<u64>& max_ns;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ~SpanTimer() {
        const u64 ns = u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now() - start)
                               .count());
        count.fetch_add(1, std::memory_order_relaxed);
        total_ns.fetch_add(ns, std::memory_order_relaxed);
        NoteMax(max_ns, ns);
    }
};

/// A switch that is on unless set to 0 (feature/low-vram: every new behaviour has one).
inline bool OnUnlessZero(const char* name) {
    const char* env = std::getenv(name);
    return !(env && env[0] == '0');
}

/// A discrete card whose budget at start is under the texture cache's small-card line (5.5 GB):
/// memory placements that save video memory are chosen. BB_VRAM_LEGACY=1: never.
inline bool SmallCard() {
    const u64 budget = startup_budget.load(std::memory_order_relaxed);
    return !Legacy() && budget != 0 && budget < (5632ull << 20);
}

/// The game draws above its own 1920x1080 (BB_RENDER_RES, set by the launcher).
inline bool RendersAbove1080p() {
    static const bool above = [] {
        unsigned width = 1920, height = 1080;
        if (const char* res = std::getenv("BB_RENDER_RES")) {
            std::sscanf(res, "%ux%u", &width, &height);
        }
        return u64(width) * height > 1920ull * 1080;
    }();
    return above;
}

} // namespace Vulkan::Vram
