// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// bbport: the numbers of the performance display (bbport_perfhud.h draws them): the game's frame rate, frame times
// and lows, the engine's own timings (GPU time, the draw threads, compiles, the frame limiter's wait) and the
// machine's CPU, memory and GPU load, temperature, power and clock. A value the machine does not give is negative.
//
// Modes (BbSettings::PerfDisplayMode): off costs a few atomic loads per present; fps keeps the frame times; full
// measures what the panel's parts shown need (Config::needs, from BbSettings::perf_show) and nothing else: the
// machine sampling thread (twice a second) runs only while a machine number is shown and asks only for those (the
// system's counters per kind, the GPU vendor's library only for the card's sensors or memory), the engine's timings
// (g_engine_timing: GPU timestamps, the frame limiter's wait) are on only with the Engine part.
//
// The display's settings are taken once per present, as one set (Config, Present()): the numbers are kept and the
// panel is drawn for the same set.
//
// The frame ring with its one-second summary, the lows' histogram and the layout of Stats are adapted from the
// Tears of the Kingdom PC recompilation's runtime/perfmon.h (MIT, Copyright (c) 2026 Valiantsin Dzerakh), itself
// adapted from SavageWindRecomp's runtime/perfmon.h (https://github.com/Revivedx/SavageWindRecomp @
// 575ad88e02f9a89a9a885d90039d48af33c982f4, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp
// contributors, Copyright (c) 2026 Peiikai). The MIT notice is in bbport_perfmon.cpp.

#pragma once

#include <atomic>

#include "bbport_settings.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace BbPerfMon {

enum Mode : int { Off = 0, Fps = 1, Full = 2 };

inline constexpr int GraphFrames = BbSettings::PerfGraphFramesMax; ///< frame times kept for the longest graph

/// What is measured (Config::needs).
enum Need : u32 {
    NeedLows = 1u << 0,       ///< the lows' percentiles (twice a second)
    NeedCpu = 1u << 1,        ///< the processor's load
    NeedCpuTemp = 1u << 2,    ///< ... and its temperature (the thermal zone counters)
    NeedRam = 1u << 3,        ///< memory
    NeedGpuLoad = 1u << 4,    ///< the graphics card's load (the GPU engine counters)
    NeedVram = 1u << 5,       ///< video memory (the adapter memory counters, Vulkan's budget, the vendor's library)
    NeedGpuSensors = 1u << 6, ///< the card's temperature, power and clock (NVML / ADL)
    NeedEngine = 1u << 7,     ///< the engine's timings (g_engine_timing)
    NeedNames = 1u << 8,      ///< the device names
    NeedMachine = NeedCpu | NeedCpuTemp | NeedRam | NeedGpuLoad | NeedVram | NeedGpuSensors, ///< the sampler thread
};

/// The display's settings of one present (BbSettings: perf_display, perf_corner, perf_show, perf_size,
/// perf_opacity, perf_graph_height, perf_graph_frames), and what they need measured.
struct Config {
    Mode mode = Off;
    int corner = BbSettings::PerfTopRight;
    u32 show = 0;              ///< BbSettings::PerfShow bits (full mode)
    float size = 1.0f;         ///< times the overlay's scale
    float opacity = 0.8f;      ///< of the background (the Classic look's card)
    int look = BbSettings::PerfLookClassic; ///< BbSettings::PerfLook
    bool sepia = false;        ///< the Uncharted look's numbers in sepia
    float graph_height = 1.0f; ///< times the normal height
    int graph_frames = 120;    ///< frames the graph shows (up to GraphFrames)
    u32 needs = 0;             ///< Need bits
};

struct Stats {
    // The game's own frames (not generated, not shown again) over the last second, and the pictures shown a
    // second (with frame generation more than fps).
    float fps, frame_ms_avg, frame_ms_max, shown_fps;
    // The frame rate of the slowest 1% and 0.1% of the frames of the last ten seconds (-1: too few frames yet).
    float low1_fps, low01_fps;
    float frame_ms[GraphFrames]; ///< the last Config::graph_frames frames, oldest first; 0 where there is none yet
    // CPU: the whole machine and this process, percent of all logical processors.
    char cpu_name[64];
    float cpu_total_pct, cpu_game_pct, cpu_temp_c;
    // Memory, MB: the machine's in use and installed, the game's working set.
    float ram_used_mb, ram_total_mb, ram_game_mb;
    // GPU: load and dedicated memory in use from the system's counters (every vendor), the game's share of the
    // memory from the driver's budget, temperature, power and clock from NVML (NVIDIA) or ADL (AMD).
    char gpu_name[96];
    float gpu_pct, gpu_temp_c, gpu_power_w, gpu_clock_mhz, vram_used_mb, vram_total_mb, vram_game_mb;
    // feature/low-vram: the texture cache's evictions, images made again after an eviction, and creates or uploads of
    // 2 ms or more, per second over the last sample (-1: not measured); vram_simulated: BB_VRAM_SIMULATE_MIB is on
    // (the numbers above leave its ballast out, the total is the simulated size).
    float tex_evicted_s, tex_remade_s, tex_stalls_s;
    bool vram_simulated;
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
    u32 output_width, output_height; ///< the game's output (the window, or the fullscreen resolution); 0 before the first picture
    u32 screen_width, screen_height; ///< the swapchain's (the window, or the screen in fullscreen); 0 before the first picture
};

// ---- the engine's side ------------------------------------------------------------------------------------------
/// The full panel shows its Engine part: the engine keeps the timings below (GPU timestamps, vk_gpu_timer.h; the
/// frame start's wait, vk_low_latency.cpp). Off: one relaxed load at each site.
inline std::atomic<bool> g_engine_timing{false};
/// The game's wait at its frame start, summed (only while g_engine_timing).
inline std::atomic<u64> g_frame_start_wait_ns{0};

/// The device the game renders on (the presenter, once): its name, vendor, LUID and device-local memory; with
/// VK_EXT_memory_budget also the game's video memory.
void SetGpu(vk::PhysicalDevice gpu, bool memory_budget);
/// The swapchain's presentation mode ("Mailbox"; a string that lives for the session).
void SetPresentMode(const char* name);
/// The size actually presented (the presenter, every picture: follows a resize or Alt+Enter).
void SetOutputSize(u32 width, u32 height, u32 screen_width, u32 screen_height);
/// The draw pipe's counters (the rasterizer, once): TSC cycles stage A waited in drains and stage B ran packets.
void SetPipeCounters(const std::atomic<u64>* stage_a_wait_cycles, const std::atomic<u64>* stage_b_busy_cycles);
/// The shader preparation finished (any thread): the compiles after this are compiles in play.
void PlayStarts();

// ---- the present thread ------------------------------------------------------------------------------------------
/// Every present: takes the settings (Current()), starts and stops what they need measured, counts the pictures
/// shown.
void Present();
/// A new frame of the game's own is shown at `at_ns` (steady clock).
void GameFrame(s64 at_ns);
/// The settings Present() last took: what the numbers are kept for and the display is drawn with.
const Config& Current();
/// The latest numbers (the display, while it is drawn).
void Snapshot(Stats& out);

} // namespace BbPerfMon
