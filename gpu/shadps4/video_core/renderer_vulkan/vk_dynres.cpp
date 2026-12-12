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
#include "video_core/renderer_vulkan/vk_dynres_governor.h"
#include "video_core/renderer_vulkan/vk_gpu_timer.h"

namespace Vulkan::DynRes {

namespace {

using Clock = std::chrono::steady_clock;

constexpr double WindowSeconds = 1.5;
constexpr double GapSeconds = 0.25;
constexpr u32 MinFrames = 10;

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
    bool effects_first = true;
};

const Config& Settings() {
    static const Config config = [] {
        Config c;
        c.floor = std::clamp(EnvNumber("BB_DYN_RES_FLOOR", 0.75), 0.25, 0.95);
        c.up_base = std::clamp(int(EnvNumber("BB_DYN_RES_UP", 3.0)), 1, Governor::UpNeedMax);
        const char* fx = std::getenv("BB_DYN_RES_FX");
        c.effects_first = !(fx && fx[0] == '0');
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
    Governor governor;
    Clock::time_point epoch{};
    Clock::time_point window_start{};
    Clock::time_point last_frame{};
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

void Start(double share, bool effects_room, Clock::time_point now) {
    const Config& c = Settings();
    state.started = true;
    state.epoch = now;
    const bool effects = c.effects_first && effects_room;
    state.governor.Build(c.floor, share, c.up_base, effects);
    GpuTimer::g_dynres_timing.store(true, std::memory_order_relaxed);
    const Governor& g = state.governor;
    std::printf("[dynres] on: render share %.3f of the output, levels", share);
    for (int i = 0; i < g.count; ++i) {
        std::printf(" %.1f%%", g.levels[i].scale * 100.0);
        if (g.levels[i].effects < 1.0) {
            std::printf("/fx%.0f", g.levels[i].effects * 100.0);
        }
    }
    std::printf(" (floor %.2f, %d windows of room before a step up, target %.0f FPS, at most %.0f; /fxN: the half- "
                "and quarter-size effect targets at N%%, effects first %s)%s\n",
                c.floor, c.up_base, TargetFps(), c.max_fps,
                effects ? "on"
                : !c.effects_first ? "off (BB_DYN_RES_FX=0)"
                                   : "off (no effect target would get smaller at this render size)",
                g.count < 2 ? ": nothing below the full size, dynamic resolution stays at 100%" : "");
    std::fflush(stdout);
    StartWindow(now);
}

void LogChange(const Level& from, const Level& to, double busy_ms, double wall_ms, double target, double fps,
               int up_need) {
    if (from.effects != to.effects) {
        std::printf("[dynres] effects %.0f%% -> %.0f%%", from.effects * 100.0, to.effects * 100.0);
    } else {
        std::printf("[dynres] %.1f%% -> %.1f%%", from.scale * 100.0, to.scale * 100.0);
    }
    std::printf(": GPU %.2f ms a frame of %.2f (budget %.2f, %.0f FPS target), %.1f FPS; %d windows of room before a "
                "step up\n",
                busy_ms, wall_ms, 1000.0 / target, target, fps, up_need);
    std::fflush(stdout);
}

} // namespace

bool Enabled() {
    static const bool on = [] {
        const char* env = std::getenv("BB_DYN_RES");
        return env && env[0] == '1';
    }();
    return on;
}

Level Tick(bool eligible, bool capable, double share, bool effects_room) {
    if (!Enabled()) {
        return {};
    }
    const auto now = Clock::now();
    if (!state.started) {
        Start(share, effects_room, now);
    }
    Governor& g = state.governor;
    const double now_s = Seconds(now - state.epoch);
    if (!capable) {
        if (!state.held) {
            state.held = true;
            std::printf("[dynres] held at 100%%: the upscaler in use (FSR 4, XeSS, TAA) takes the full size only\n");
            std::fflush(stdout);
        }
        g.Reset(now_s);
        StartWindow(now);
        return {};
    }
    if (state.held) {
        state.held = false;
        std::printf("[dynres] the upscaler in use takes a smaller frame again\n");
        std::fflush(stdout);
        StartWindow(now);
        return g.Current();
    }
    if (Seconds(now - state.last_frame) > GapSeconds) {
        state.gap = true;
    }
    state.last_frame = now;
    ++state.frames;
    state.eligible_frames += eligible ? 1 : 0;
    const double elapsed = Seconds(now - state.window_start);
    if (elapsed < WindowSeconds) {
        return g.Current();
    }
    const u64 busy_now = GpuTimer::TotalBusyNs();
    const u64 busy_ns = busy_now >= state.busy_start ? busy_now - state.busy_start : 0;
    Window w;
    w.now_s = now_s;
    w.elapsed_s = elapsed;
    w.frames = state.frames;
    w.busy_ms = double(busy_ns) / 1e6;
    w.target_fps = TargetFps();
    w.votes = !state.gap && state.frames >= MinFrames && u64(state.eligible_frames) * 10 >= u64(state.frames) * 9;
    StartWindow(now);
    const Level before = g.Current();
    if (g.Vote(w)) {
        LogChange(before, g.Current(), w.busy_ms / w.frames, elapsed * 1000.0 / w.frames, w.target_fps,
                  w.frames / elapsed, g.up_need);
    }
    return g.Current();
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
