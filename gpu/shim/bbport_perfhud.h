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

/// The benchmark's panel (bbport_benchmark.h): the display's own panel, look, corner and size (the menu's Performance
/// display rows), with the run's numbers in place of the last second's. Drawn whatever the Performance display is
/// set to (off too: then in the look and corner stored for it).
struct BenchView {
    bool results = false;     ///< the end: the run's averages; else the live numbers
    float fps = 0, frame_ms = 0, low1 = -1, low01 = -1, worst_ms = 0;
    unsigned over33 = 0;
    const char* game = "";     ///< "Uncharted 3: Drake's Deception"
    const char* scene = "";    ///< "Market street"
    const char* status = "";   ///< "Measuring", "Loading the scene", ...
    const char* status_value = ""; ///< "38 s left"
    float progress = -1.0f;    ///< 0..1 (negative: no bar)
    const char* compare = "";  ///< "+3.2 % average ... vs last run"
    bool compare_worse = false;
    const char* closing = "";  ///< "The game closes in 6 s"
    const char* failure = "";  ///< why the run stopped (results only)
    const char* gpu = "";      ///< the graphics card and its driver (results)
    const float* frames = nullptr; ///< the graph's frame times, oldest first
    int frame_count = 0;
};
void DrawBenchmark(const BenchView& view, float scale, ::ImFont* game_font);

} // namespace BbPerfHud
