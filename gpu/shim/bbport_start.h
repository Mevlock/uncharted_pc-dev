// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: starting straight into play (docs/START.md).
//
//   BB_START_CHECKPOINT=<id>   the game starts at that checkpoint: as soon as its title is up (and the shaders are
//                              ready) it jumps there the way the in-game Checkpoints page does, in practice mode (the
//                              campaign saves are never written). <id>: the task id in hex (c2d12bf8, 0xc2d12bf8), the
//                              checkpoint number as the page shows it (#6) or the games' own task name
//                              (amazon-intro). Any checkpoint the page offers.
//   BB_START_CONTINUE=1        the game starts in the save that is in play (what the title's Continue loads): the
//                              game's own Continue, run at the title (runtime_start.c).
//
// A black cover hides the title from the start until play begins. A start that cannot be made (an unknown checkpoint,
// a release without jumps, no play within two minutes) logs why and leaves the game at its title: the cover goes,
// the controls are the player's again. The benchmark (bbport_benchmark.h) starts its scene through here.
#pragma once

#include <cstdint>

struct ImFont;

namespace BbStart {

enum class Phase : int {
    Off,     ///< no start asked for
    Waiting, ///< for the title (and the shader preparation)
    Loading, ///< the jump or the Continue was made: for play
    Playing, ///< play began (two seconds of gameplay frames in a row)
    Failed,  ///< left at the title (FailText says why)
};
Phase Current();
const char* FailText();
/// What was asked for, for the log and the cover ("checkpoint #6 amazon-intro", "Continue").
const char* Target();

/// The benchmark's start: its scene's checkpoint (before the game's first frame hook; wins over the variables).
void RequestCheckpoint(uint32_t task);

/// The present thread, once per presented game picture: the frame was gameplay (Rasterizer::TakeSceneFrame).
void SceneFrame(bool gameplay);
/// Gameplay frames in a row for that long (seconds; 0: not in play).
double GameplaySeconds();

/// The cover is up (the overlay draws it: Draw).
bool Covering();
/// The controls are held (nothing pressed) until play is counted as begun.
bool HoldsInput();
void Draw(float scale, ImFont* game_font);

} // namespace BbStart
