// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the golden arrow of the menus, by antikmewzik (his window.cpp BuildMenuCursors / UpdateMenuCursor, branch
// u2-mkb-qol; the master pictures are bbport_cursor_data.inc). One source of its pixels for both cursors that show
// it: the system cursor of the game's own menus (window.cpp, SDL colour cursors) and the cursor the overlay draws
// over its menu (bbport_overlay.cpp, an ImGui texture).

#pragma once

#include <vector>

namespace BbGoldenCursor {

/// The cursor's looks: one picture each.
enum State { Normal = 0, Hover = 1, Pressed = 2, States = 3 }; // Hover: over something that answers a click

constexpr int MinSize = 16, MaxSize = 128; ///< the cursor's picture is a square of MinSize..MaxSize px

/// The golden cursor is in use (BB_MENU_CURSOR=0: it is not, the system's and ImGui's arrows show instead).
bool On();

/// The picture's size in px for a window `window_height` px high: 26 px at 1080 lines, MinSize..MaxSize.
int SizeFor(int window_height);

struct Point {
    int x, y;
};
/// Where the arrow's tip is in the picture of `size` px.
Point Hotspot(int size);

/// The picture of `state` at `size` px (MinSize..MaxSize): size * size pixels of straight-alpha RGBA bytes, rows from
/// the top.
std::vector<unsigned char> Pixels(State state, int size);

} // namespace BbGoldenCursor
