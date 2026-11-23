// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// bbport: the numbers of the performance display (bbport_perfhud.h draws them): the game's frame rate, frame times
// and lows, the engine's own timings (GPU time, the draw threads, compiles, the frame limiter's wait) and the
// machine's CPU, memory and GPU load, temperature, power and clock. A value the machine does not give is negative.
//
// Modes (BbSettings::PerfDisplayMode): off costs two atomic loads per present; fps keeps the frame times; full also
// starts the machine sampling thread (twice a second) and switches the engine's timings on (g_engine_timing: GPU
// timestamps, the frame limiter's wait). Leaving full stops both.
//
// The frame ring with its one-second summary, the lows' histogram and the layout of Stats are adapted from the
// Tears of the Kingdom PC recompilation's runtime/perfmon.h (MIT, Copyright (c) 2026 Valiantsin Dzerakh), itself
// adapted from SavageWindRecomp's runtime/perfmon.h (https://github.com/Revivedx/SavageWindRecomp @
// 575ad88e02f9a89a9a885d90039d48af33c982f4, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp
// contributors, Copyright (c) 2026 Peiikai). The MIT notice is in bbport_perfmon.cpp.

#pragma once

#include <atomic>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace BbPerfMon {

enum Mode : int { Off = 0, Fps = 1, Full = 2 };

inline constexpr int GraphFrames = 120; ///< frame times kept for the graph

struct Stats {
    // The game's own frames (not generated, not shown again) over the last second, and the pictures shown a
    // second (with frame generation more than fps).
    float fps, frame_ms_avg, frame_ms_max, shown_fps;
    // The frame rate of the slowest 1% and 0.1% of the frames of the last ten seconds (-1: too few frames yet).
    float low1_fps, low01_fps;
    float frame_ms[GraphFrames]; ///< oldest first; 0 where there is no frame yet
    // CPU: the whole machine and this process, percent of all logical processors.
    char cpu_name[64];
    float cpu_total_pct, cpu_game_pct, cpu_temp_c;
    // Memory, MB: the machine's in use and installed, the game's working set.
    float ram_used_mb, ram_total_mb, ram_game_mb;
    // GPU: load and dedicated memory in use from the system's counters (every vendor), the game's share of the
    // memory from the driver's budget, temperature, power and clock from NVML (NVIDIA) or ADL (AMD).
    char gpu_name[96];
    float gpu_pct, gpu_temp_c, gpu_power_w, gpu_clock_mhz, vram_used_mb, vram_total_mb, vram_game_mb;
    // The engine, averaged over the last half second. Per game frame: the GPU's busy time (timestamps around
    // every command buffer; -1 without them), the GPU thread's shader and pipeline compiles, the game's wait at
    // its frame start (frame rate cap, latency limiter, Reflex sleep). Of the time: the GPU's busy share, the
    // share the GPU command thread (stage A) waited for the recording thread, the share the recording thread
    // (stage B) worked (-1: no draw pipe).
    float gpu_ms, gpu_busy_pct, compile_ms, limiter_ms, stage_a_wait_pct, stage_b_busy_pct;
    // Shader and pipeline compiles since the shader preparation finished: on the GPU thread (each can hitch a
    // frame) with their time, those of the last ten seconds, and the ones the workers did off it.
    u32 compiles_play, compiles_10s, compiles_workers;
    float compiles_play_ms;
    bool compile_fresh; ///< a GPU-thread compile in the last two seconds
    const char* present_mode; ///< "Mailbox", ...; nullptr before the swapchain exists
};

// ---- the engine's side ------------------------------------------------------------------------------------------
/// Full mode is on: the engine keeps the timings below (GPU timestamps, vk_gpu_timer.h; the frame start's wait,
/// vk_low_latency.cpp). Off: one relaxed load at each site.
inline std::atomic<bool> g_engine_timing{false};
/// The game's wait at its frame start, summed (only while g_engine_timing).
inline std::atomic<u64> g_frame_start_wait_ns{0};

/// The device the game renders on (the presenter, once): its name, vendor, LUID and device-local memory; with
/// VK_EXT_memory_budget also the game's video memory.
void SetGpu(vk::PhysicalDevice gpu, bool memory_budget);
/// The swapchain's presentation mode ("Mailbox"; a string that lives for the session).
void SetPresentMode(const char* name);
/// The draw pipe's counters (the rasterizer, once): TSC cycles stage A waited in drains and stage B ran packets.
void SetPipeCounters(const std::atomic<u64>* stage_a_wait_cycles, const std::atomic<u64>* stage_b_busy_cycles);
/// The shader preparation finished (any thread): the compiles after this are compiles in play.
void PlayStarts();

// ---- the present thread ------------------------------------------------------------------------------------------
/// Every present: follows the setting (starts and stops what a mode needs) and counts the pictures shown.
void Present();
/// A new frame of the game's own is shown at `at_ns` (steady clock).
void GameFrame(s64 at_ns);
/// The mode Present() last applied.
Mode Current();
/// The latest numbers (the display, while it is drawn).
void Snapshot(Stats& out);

} // namespace BbPerfMon
