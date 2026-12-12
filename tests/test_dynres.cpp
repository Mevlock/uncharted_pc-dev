// SPDX-License-Identifier: GPL-2.0-or-later
// Dynamic resolution's governor (vk_dynres_governor.h): the ladder, effects first, the votes.
#include <cassert>
#include <cstdio>
#include "gpu/shadps4/video_core/renderer_vulkan/vk_dynres_governor.h"

using Vulkan::DynRes::Governor;
using Vulkan::DynRes::Level;
using Vulkan::DynRes::Window;

static double now_s = 1000.0;

// A 1.5 s window at `fps` with the GPU busy `busy_ms` a frame (target 60 FPS: a 16.67 ms budget).
static Window At(double fps, double busy_ms, bool votes = true) {
    now_s += 1.5;
    Window w;
    w.now_s = now_s;
    w.elapsed_s = 1.5;
    w.frames = unsigned(fps * 1.5);
    w.busy_ms = busy_ms * w.frames;
    w.target_fps = 60.0;
    w.votes = votes;
    return w;
}

static bool Is(const Governor& g, double scale, double effects) {
    return g.Current().scale == scale && g.Current().effects == effects;
}

int main() {
    // The ladder: effects 100 -> 75 -> 50% at the full size, then the scene's steps with the effects at 50%.
    Governor g;
    g.Build(0.5, 0.5, 3, true);
    assert(g.count == 5); // 1/fx100, 1/fx75, 1/fx50, 0.875/fx50, 0.75/fx50 (0.625 of a half share: under a third)
    assert(g.levels[0].scale == 1.0 && g.levels[0].effects == 1.0);
    assert(g.levels[1].scale == 1.0 && g.levels[1].effects == 0.75);
    assert(g.levels[2].scale == 1.0 && g.levels[2].effects == 0.5);
    assert(g.levels[3].scale == 0.875 && g.levels[3].effects == 0.5);
    assert(g.levels[4].scale == 0.75 && g.levels[4].effects == 0.5);
    Governor plain;
    plain.Build(0.5, 0.5, 3, false); // BB_DYN_RES_FX=0: the scales only, the effects at 100%
    assert(plain.count == 3 && plain.levels[2].scale == 0.75 && plain.levels[2].effects == 1.0);

    // Going down: two GPU-bound windows below the target a step, the effects first.
    assert(!g.Vote(At(50, 20)) && Is(g, 1.0, 1.0));
    assert(g.Vote(At(50, 20)) && Is(g, 1.0, 0.75));
    assert(!g.Vote(At(50, 20)));
    assert(!g.Vote(At(50, 20, false))); // a load: the votes start over
    assert(!g.Vote(At(50, 20)) && Is(g, 1.0, 0.75));
    assert(g.Vote(At(50, 20)) && Is(g, 1.0, 0.5));
    g.Vote(At(50, 20));
    assert(g.Vote(At(50, 20)) && Is(g, 0.875, 0.5));
    // Not GPU-bound (busy under 85% of the frame) or at the target: no step down.
    for (int i = 0; i < 4; ++i) assert(!g.Vote(At(50, 15)));
    for (int i = 0; i < 4; ++i) assert(!g.Vote(At(60, 16.2)));
    assert(Is(g, 0.875, 0.5));

    // Going up: the scene recovers first (its step predicted by the pixels: 11.5 ms x (1 / 0.875)^2 = 15.0 ms, not
    // under 90% of the budget), the effects last (a step predicted at +15%: 11.5 -> 13.2 ms).
    now_s += 100.0; // calm: up_need back to 3
    for (int i = 0; i < 5; ++i) assert(!g.Vote(At(60, 11.5)));
    assert(Is(g, 0.875, 0.5));
    assert(!g.Vote(At(60, 8)) && !g.Vote(At(60, 8)));
    assert(g.Vote(At(60, 8)) && Is(g, 1.0, 0.5));
    assert(!g.Vote(At(60, 11.5)) && !g.Vote(At(60, 11.5)));
    assert(g.Vote(At(60, 11.5)) && Is(g, 1.0, 0.75));
    // A step up undone within 15 s: twice the windows of room before the next one.
    assert(g.up_need == 3);
    g.Vote(At(50, 20));
    assert(g.Vote(At(50, 20)) && Is(g, 1.0, 0.5) && g.up_need == 6);
    for (int i = 0; i < 5; ++i) assert(!g.Vote(At(60, 8)));
    assert(g.Vote(At(60, 8)) && Is(g, 1.0, 0.75));
    // The upscaler cannot take a smaller frame: the first level.
    g.Reset(now_s);
    assert(Is(g, 1.0, 1.0) && !g.Vote(At(60, 8)));

    // Nothing below the full size (a floor of 0.95 and no effects stage): never a step.
    Governor single;
    single.Build(0.95, 0.5, 3, false);
    assert(single.count == 1);
    for (int i = 0; i < 4; ++i) assert(!single.Vote(At(30, 33)));
    std::puts("Dynamic resolution governor: PASS (ladder, effects first, recovery order, undone steps)");
}
