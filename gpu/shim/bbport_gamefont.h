// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the games' own menu font in the in-game menu, read from the player's game files when the menu first opens
// (never shipped with the port).
//
// The Collection keeps its fonts as bitmap fonts in each game's data.psarc: a BMFont text file (.fnt: per character
// its rectangle in the atlas, offsets, advance and the colour channel that holds it) and a 32-bit TGA atlas with one
// glyph set per colour channel. The menu font is "Adelon-Serial DB" bold, 42 pixels: data/fonts/ps4/main.fnt in
// Uncharted 2 and 3, art/general/textures/font/ps4/game3.fnt in Uncharted 1 (Latin-1 and a few more). Russian text
// has its own face there (russian.fnt: Latin and Cyrillic), used when the menu speaks Russian.
//
// The font goes into Dear ImGui's atlas through a font loader of its own (ImFontLoader, imgui_internal.h): each glyph
// is scaled from the 42 pixel bitmap to the size asked for (averaged when smaller, interpolated when larger: above
// about 42 pixels it gets soft). Characters the game's font lacks come from the fonts merged after it (the caller's:
// the bundled DejaVu Sans).
#pragma once

struct ImFont;
struct ImFontAtlas;

namespace BbGameFont {

/// Adds the game's menu font to the atlas as a font of its own (the caller merges its fallback fonts into it next).
/// `game`: 1, 2, 3, or 0 (not known: any game's). `language`: the menu's (BbI18n::Language). `size_pixels`: the
/// reference size of the fonts merged with it. Null when the files are not there or not as expected (one log line):
/// the caller keeps its own font. Outside an ImGui frame (the atlas is locked inside one).
ImFont* Add(ImFontAtlas* atlas, int game, const char* language, float size_pixels);

} // namespace BbGameFont
