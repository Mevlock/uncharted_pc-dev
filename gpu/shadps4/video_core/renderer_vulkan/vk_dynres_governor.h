// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: dynamic resolution's decisions (vk_dynres.h), without the clock, the GPU timer or the environment:
// tests/test_dynres.cpp drives it with made-up windows.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>

namespace Vulkan::DynRes {

/// One step of the ladder: the share of the configured render size and the effects' share of their own size
/// (the half- and quarter-size stand-ins, SceneTargets::SetSize).
struct Level {
    double scale = 1.0;
    double effects = 1.0;
};

/// What a ~1.5 s window measured.
struct Window {
    double now_s = 0.0;     ///< the window's end (any steady clock, seconds)
    double elapsed_s = 0.0; ///< its length
    std::uint32_t frames = 0;
    double busy_ms = 0.0;   ///< the GPU's busy time over the window (all frames)
    double target_fps = 60.0;
    bool votes = true;      ///< false: a load, too few frames, menus (the votes start over)
};

class Governor {
public:
    static constexpr double Scales[] = {1.0, 0.875, 0.75, 0.625, 0.5, 0.375, 0.25};
    static constexpr int MaxLevels = 3 + int(std::size(Scales));
    static constexpr int DownNeed = 2;
    static constexpr int UpNeedMax = 32;
    static constexpr double UndoneSeconds = 15.0;
    static constexpr double CalmSeconds = 60.0;
    /// A step that changes the effects only is predicted to cost this much more GPU time (the Resistance ports').
    static constexpr double EffectsStepCost = 1.15;

    /// The ladder: the scales from 100% down to `floor` (and not below a third of the output: `share` is the
    /// configured size over the output size). `effects_first`: the effects go to 75% then 50% at the full scale
    /// first and stay at 50% below it (R2/R3: RSX_DYN_RES_FX).
    void Build(double floor, double share, int up_base, bool effects_first) {
        count = 0;
        if (effects_first) {
            levels[count++] = {1.0, 1.0};
            levels[count++] = {1.0, 0.75};
        }
        const double effects = effects_first ? 0.5 : 1.0;
        for (const double scale : Scales) {
            if (scale >= floor - 1e-6 && scale * share >= 0.33 - 1e-6) {
                levels[count++] = {scale, effects};
            }
        }
        if (count == 0) {
            levels[count++] = {1.0, 1.0};
        }
        level = 0;
        down_votes = up_votes = 0;
        this->up_base = std::clamp(up_base, 1, UpNeedMax);
        up_need = this->up_base;
        last_up_s = last_change_s = -1e9;
    }

    const Level& Current() const {
        return levels[level];
    }

    /// Back to the first level (the upscaler in use cannot take a smaller frame).
    void Reset(double now_s) {
        if (level != 0) {
            level = 0;
            last_change_s = now_s;
        }
        down_votes = up_votes = 0;
    }

    /// Clears the votes (a window that does not vote).
    void Skip() {
        down_votes = up_votes = 0;
    }

    /// One window's vote: true when the level changed.
    bool Vote(const Window& w) {
        if (!w.votes || count < 2 || w.frames == 0 || w.elapsed_s <= 0.0 || w.busy_ms <= 0.0) {
            Skip();
            return false;
        }
        if (w.now_s - last_change_s > CalmSeconds) {
            up_need = up_base;
        }
        const double wall_ms = w.elapsed_s * 1000.0 / w.frames;
        const double busy_ms = w.busy_ms / w.frames;
        const double fps = w.frames / w.elapsed_s;
        const double budget_ms = 1000.0 / w.target_fps;
        // The scene's share of the GPU's time is not measured: all of it is taken to scale with the pixels (a step up
        // is then predicted the dearest it can be).
        const double scene_ms = busy_ms;
        const int before = level;
        if (busy_ms >= 0.85 * wall_ms && busy_ms > 0.9 * budget_ms && fps < 0.95 * w.target_fps &&
            level + 1 < count) {
            up_votes = 0;
            if (++down_votes >= DownNeed) {
                down_votes = 0;
                ++level;
                if (w.now_s - last_up_s < UndoneSeconds) {
                    up_need = std::min(up_need * 2, UpNeedMax); // the step up did not hold
                }
            }
        } else if (level > 0 && busy_ms < 0.7 * budget_ms) {
            down_votes = 0;
            const double r = levels[level - 1].scale / levels[level].scale;
            const double cost = levels[level - 1].scale == levels[level].scale ? EffectsStepCost : r * r;
            const double predicted = busy_ms - scene_ms + scene_ms * cost;
            if (predicted < 0.9 * budget_ms) {
                if (++up_votes >= up_need) {
                    up_votes = 0;
                    --level;
                    last_up_s = w.now_s;
                }
            } else {
                up_votes = 0;
            }
        } else {
            down_votes = up_votes = 0;
        }
        if (level != before) {
            last_change_s = w.now_s;
            return true;
        }
        return false;
    }

    Level levels[MaxLevels]{};
    int count = 0;
    int level = 0;
    int down_votes = 0;
    int up_votes = 0;
    int up_base = 3;
    int up_need = 3;
    double last_up_s = -1e9;
    double last_change_s = -1e9;
};

} // namespace Vulkan::DynRes
