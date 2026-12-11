// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: dynamic resolution's governor (vk_dynres.h).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "bbport_live.h"
#include "bbport_settings.h"
#include "video_core/renderer_vulkan/vk_dynres.h"
#include "video_core/renderer_vulkan/vk_gpu_timer.h"

namespace Vulkan::DynRes {

namespace {

using Clock = std::chrono::steady_clock;

constexpr double Levels[] = {1.0, 0.875, 0.75, 0.625, 0.5, 0.375, 0.25};
constexpr double WindowSeconds = 1.5;
constexpr double GapSeconds = 0.25;
constexpr u32 MinFrames = 10;
constexpr int DownNeed = 2;
constexpr int UpNeedMax = 32;
constexpr double UndoneSeconds = 15.0;
constexpr double CalmSeconds = 60.0;

double EnvNumber(const char* name, double fallback) {
    const char* env = std::getenv(name);
    if (!env || !env[0]) {
        return fallback;
    }
    char* end = nullptr;
    const double v = std::strtod(env, &end);
    return end != env && std::isfinite(v) ? v : fallback;
}

struct Config {
    double floor = 0.75;
    int up_base = 3;
    double max_fps = 72.0;
    unsigned vblank_hz = 60;
};

const Config& Settings() {
    static const Config config = [] {
        Config c;
        c.floor = std::clamp(EnvNumber("BB_DYN_RES_FLOOR", 0.75), 0.25, 0.95);
        c.up_base = std::clamp(int(EnvNumber("BB_DYN_RES_UP", 3.0)), 1, UpNeedMax);
        c.max_fps = std::max(0.0, EnvNumber("BB_DYN_RES_MAX_FPS", 72.0));
        const char* hz = std::getenv("BB_VBLANK_HZ");
        c.vblank_hz = hz && hz[0] ? unsigned(std::max(0, std::atoi(hz))) : 60u;
        return c;
    }();
    return config;
}

// The game's frames a second aimed at: the Frame rate, or the Frame rate limit below it (the frames shown: with
// frame generation divided by its multiplier, as BbLive::GameFrameLimit, from the render thread's view), at most
// BB_DYN_RES_MAX_FPS.
double TargetFps() {
    const Config& c = Settings();
    double target = c.vblank_hz;
    if (const int shown = BbLive::Render().fps_limit_shown; shown > 0) {
        const auto& settings = BbSettings::Get();
        const int multiplier =
            settings.frame_gen.load(std::memory_order_relaxed) != BbSettings::FrameGenOff
                ? std::max(1, settings.frame_gen_multiplier.load(std::memory_order_relaxed))
                : 1;
        const double cap = std::max(1.0, std::nearbyint(double(shown) / double(multiplier)));
        if (target == 0.0 || cap < target) {
            target = cap;
        }
    }
    if (target == 0.0) {
        target = c.max_fps > 0.0 ? c.max_fps : 60.0;
    }
    return c.max_fps > 0.0 ? std::min(target, c.max_fps) : target;
}

struct State {
    bool started = false;
    double levels[std::size(Levels)]{};
    int count = 0; // the levels in use (the first: the full size)
    int level = 0;
    int down_votes = 0;
    int up_votes = 0;
    int up_need = 3;
    Clock::time_point window_start{};
    Clock::time_point last_frame{};
    Clock::time_point last_up{};
    Clock::time_point last_change{};
    u64 busy_start = 0;
    u32 frames = 0;
    u32 eligible_frames = 0;
    bool gap = false;
    bool held = false; // the upscaler in use cannot take a smaller frame: the full size
};

State state;

double Seconds(Clock::duration d) {
    return std::chrono::duration<double>(d).count();
}

void StartWindow(Clock::time_point now) {
    state.window_start = now;
    state.last_frame = now;
    state.busy_start = GpuTimer::TotalBusyNs();
    state.frames = 0;
    state.eligible_frames = 0;
    state.gap = false;
}

void Start(double share, Clock::time_point now) {
    const Config& c = Settings();
    state.started = true;
    state.count = 0;
    for (const double level : Levels) {
        // (not below the floor, nor below a third of the output size: Ultra Performance's share)
        if (level >= c.floor - 1e-6 && level * share >= 0.33 - 1e-6) {
            state.levels[state.count++] = level;
        }
    }
    if (state.count == 0) {
        state.levels[state.count++] = 1.0;
    }
    state.up_need = c.up_base;
    state.last_up = state.last_change = now - std::chrono::seconds(3600);
    GpuTimer::g_dynres_timing.store(true, std::memory_order_relaxed);
    std::printf("[dynres] on: render share %.3f of the output, levels", share);
    for (int i = 0; i < state.count; ++i) {
        std::printf(" %.1f%%", state.levels[i] * 100.0);
    }
    std::printf(" (floor %.2f, %d windows of room before a step up, target %.0f FPS, at most %.0f)%s\n", c.floor,
                c.up_base, TargetFps(), c.max_fps,
                state.count < 2 ? ": nothing below the full size, dynamic resolution stays at 100%" : "");
    std::fflush(stdout);
    StartWindow(now);
}

} // namespace

bool Enabled() {
    static const bool on = [] {
        const char* env = std::getenv("BB_DYN_RES");
        return env && env[0] == '1';
    }();
    return on;
}

double Tick(bool eligible, bool capable, double share) {
    if (!Enabled()) {
        return 1.0;
    }
    const auto now = Clock::now();
    if (!state.started) {
        Start(share, now);
    }
    if (!capable) {
        if (!state.held) {
            state.held = true;
            std::printf("[dynres] held at 100%%: the upscaler in use (FSR 4, XeSS, TAA) takes the full size only\n");
            std::fflush(stdout);
        }
        if (state.level != 0) {
            state.level = 0;
            state.last_change = now;
        }
        state.down_votes = state.up_votes = 0;
        StartWindow(now);
        return 1.0;
    }
    if (state.held) {
        state.held = false;
        std::printf("[dynres] the upscaler in use takes a smaller frame again\n");
        std::fflush(stdout);
        StartWindow(now);
        return state.levels[state.level];
    }
    if (Seconds(now - state.last_frame) > GapSeconds) {
        state.gap = true;
    }
    state.last_frame = now;
    ++state.frames;
    state.eligible_frames += eligible ? 1 : 0;
    const double elapsed = Seconds(now - state.window_start);
    if (elapsed < WindowSeconds) {
        return state.levels[state.level];
    }
    const u64 busy_now = GpuTimer::TotalBusyNs();
    const u64 busy_ns = busy_now >= state.busy_start ? busy_now - state.busy_start : 0;
    const u32 frames = state.frames;
    const bool vote = state.count > 1 && !state.gap && frames >= MinFrames && busy_ns > 0 &&
                      u64(state.eligible_frames) * 10 >= u64(frames) * 9;
    StartWindow(now);
    if (!vote) {
        state.down_votes = state.up_votes = 0;
        return state.levels[state.level];
    }
    if (Seconds(now - state.last_change) > CalmSeconds) {
        state.up_need = Settings().up_base;
    }
    const double wall_ms = elapsed * 1000.0 / frames;
    const double busy_ms = double(busy_ns) / 1e6 / frames;
    const double fps = frames / elapsed;
    const double target = TargetFps();
    const double budget_ms = 1000.0 / target;
    // The scene's share of the GPU's time is not measured: all of it is taken to scale with the pixels (a step up
    // is then predicted the dearest it can be).
    const double scene_ms = busy_ms;
    const int before = state.level;
    if (busy_ms >= 0.85 * wall_ms && busy_ms > 0.9 * budget_ms && fps < 0.95 * target &&
        state.level + 1 < state.count) {
        state.up_votes = 0;
        if (++state.down_votes >= DownNeed) {
            state.down_votes = 0;
            ++state.level;
            if (Seconds(now - state.last_up) < UndoneSeconds) {
                state.up_need = std::min(state.up_need * 2, UpNeedMax); // the step up did not hold
            }
        }
    } else if (state.level > 0 && busy_ms < 0.7 * budget_ms) {
        state.down_votes = 0;
        const double r = state.levels[state.level - 1] / state.levels[state.level];
        const double predicted = busy_ms - scene_ms + scene_ms * r * r;
        if (predicted < 0.9 * budget_ms) {
            if (++state.up_votes >= state.up_need) {
                state.up_votes = 0;
                --state.level;
                state.last_up = now;
            }
        } else {
            state.up_votes = 0;
        }
    } else {
        state.down_votes = state.up_votes = 0;
    }
    if (state.level != before) {
        state.last_change = now;
        std::printf("[dynres] %.1f%% -> %.1f%%: GPU %.2f ms a frame of %.2f (budget %.2f, %.0f FPS target), "
                    "%.1f FPS; %d windows of room before a step up\n",
                    state.levels[before] * 100.0, state.levels[state.level] * 100.0, busy_ms, wall_ms, budget_ms,
                    target, fps, state.up_need);
        std::fflush(stdout);
    }
    return state.levels[state.level];
}

void ScaledSize(double scale, u32 w, u32 h, u32& out_w, u32& out_h) {
    if (scale >= 1.0) {
        out_w = w;
        out_h = h;
        return;
    }
    const auto side = [scale](u32 full) {
        const u32 v = u32(std::lround(double(full) * scale / 8.0)) * 8;
        return std::clamp(v, std::min(full, 64u), full);
    };
    out_w = side(w);
    out_h = side(h);
    // (an odd full size, clamped to it: one even below)
    if (out_w % 2 && out_w > 1) --out_w;
    if (out_h % 2 && out_h > 1) --out_h;
}

} // namespace Vulkan::DynRes
