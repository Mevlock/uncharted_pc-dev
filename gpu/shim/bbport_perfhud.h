// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the performance display in a corner of the picture (BbSettings::PerfDisplayMode: off, the compact FPS
// counter, the full panel; BbSettings::perf_corner). It draws the numbers bbport_perfmon.h keeps into the overlay's
// ImGui frame, so it is composed like the rest of the overlay (in HDR at the UI's white, not the display's peak).
//
// The menu's Performance display rows set it up (BbPerfMon::Config, one set per present): the full panel's parts
// (BbSettings::PerfShow; a part that is off is neither drawn nor measured), its size on top of the overlay's scale,
// the strength of its background (0: the numbers alone, with a shadow), the graph's height and length. Its words
// are the menu's language (BbI18n); units and the developer mode's engine names stay as they are.
//
// The full panel's arrangement (machine table, frame-time graph, per-frame engine lines, picture lines, device
// names) follows the performance overlay of the Tears of the Kingdom PC recompilation (runtime/ui/menu.cpp, MIT,
// Copyright (c) 2026 Valiantsin Dzerakh); the drawing code is this port's own.

#pragma once

struct ImFont;

namespace BbPerfHud {

/// The display is on (BbSettings): something is drawn this frame.
bool Shown();

/// The present thread, inside the overlay's ImGui frame (between NewFrame and Render), when Shown(): draws the
/// display into the background draw list (under the overlay's own windows). `scale`: display height / 1080.
/// `game_font`: the games' own font when the overlay has it (null: none), for the Uncharted look's numbers.
void Draw(float scale, ::ImFont* game_font);
/// The display is on in the look that uses the games' own font: the overlay reads the font (bbport_gamefont.h).
bool WantsGameFont();

} // namespace BbPerfHud
