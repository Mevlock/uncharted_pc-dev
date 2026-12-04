// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the built-in benchmark (BB_BENCHMARK=1 or a scene id, docs/BENCHMARK.md). The game starts, the port jumps
// to a fixed checkpoint of the started game (the Checkpoints page's jump, in practice mode: the player's saves are not
// written), waits until play has settled, turns the camera once round on the spot with a synthetic right stick for a
// fixed time while it measures every frame the game presents, shows the results in its own overlay window, writes
// them to <saves folder>/benchmarks/<time>_<game>.json and ends the game.
//
// The threads: the game's (its menu manager's frame hook, runtime_checkpoint.c: the jump and the end), the present
// thread (the frames, the window), the pad thread (the stick), the shader warm-up (the refusal of a cache that is
// not prepared).
#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

struct ImFont;

namespace BbBench {

/// BB_BENCHMARK is set (read once): a benchmark run.
bool Enabled();
/// The run holds the screen: the normal performance display stays hidden, the window shows.
bool Shown();

/// The present thread: a new frame of the game's own is shown at `at_ns` (steady clock), as BbPerfMon::GameFrame.
void GameFrame(s64 at_ns);
/// The present thread, once per presented game picture: the frame was gameplay (Rasterizer::TakeSceneFrame).
void SceneFrame(bool gameplay);
/// The device and the swapchain's presentation mode (for the results' settings).
void SetGpu(vk::PhysicalDevice device);
void SetPresentMode(const char* name);

/// The shader warm-up decided the cache is not prepared for this game (`why`): a benchmark run ends here with
/// ExitShadersNotPrepared. Returns only when this is not a benchmark run.
void CheckShadersPrepared(bool prepared, const char* why);

/// The overlay's ImGui frame (present thread), when Shown(). `scale`: the overlay's scale (display height / 1080
/// times the menu size); `game_font`: the games' own font or null.
void Draw(float scale, ImFont* game_font);

/// Exit codes of a benchmark run (also in docs/BENCHMARK.md).
enum ExitCode : int {
    ExitDone = 0,
    ExitShadersNotPrepared = 60,
    ExitSceneNotReached = 61,
    ExitUnknownScene = 62,
    ExitNotSupported = 63,
    ExitStopped = 64, ///< the player held Esc / Options to stop the run (nothing measured, no results file)
};

} // namespace BbBench
