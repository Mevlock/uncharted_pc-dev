// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the in-game menu's look (per menu style one palette, one set of sizes and its decorations, for every page)
// and its option rows in two panes: rows on the left, the selected (controller, keys) or hovered (mouse) row's
// description on the right (under the rows where the page is narrow).
//
//   BbRows::Begin("##display", scale, bottom);
//   BbRows::Group(T("Window"));
//   if (int step = BbRows::Row("fullscreen", label, desc, view, note, nullptr)) { ... }
//   BbRows::End();
//
// A row returns what was done to it: 2 for Cross (A), Enter or a click, -1 / +1 for left / right (the drawn arrows
// click too), 0 for nothing. The caller holds the setting (bbport_options.h) and changes it.
//
// The rows are ported from the TOTK PC recomp (see bbport_menu_rows.cpp for the notices). ImGui only: the overlay's
// thread.
#pragma once

#include <cstddef>
#include <functional>

#include "imgui.h"

namespace BbMenuStyle {

/// The menu styles (the menu's Menu style, BbSettings menu_style), the same pages and rows in each:
///   Classic    the first layout (a rounded window, the pages as tabs along the top, boxed rows) in the colours of
///              the port's save list: dark panels, gold accent, white and grey text.
///   Uncharted  as the games' own menus: a dark sheet, the pages as a list on the left with a soft light bar on the
///              chosen one, plain rows with the same bar, the game's own font (bbport_gamefont.h).
///   Journal    Drake's journal: a sheet of aged paper (the port's picture, else drawn), ink for the text, ruled rows.
enum Style : int { Classic = 0, Uncharted = 1, Journal = 2, StyleCount };
/// The Journal style's contrast variant (0 A, 1 B, 2 C: bbport_menu_rows.cpp), for comparing them; in use from the
/// next Select.
void SetJournalVariant(int variant);

// The palette of the style in use, set by Select once per frame (the overlay's thread): what is selected
// (TextColor), the rest (Sand), what is faint (Dim), the one accent, the window's ground and the panels on it.
// Everything that draws the menu takes its colours from here.
inline ImVec4 Accent{0.89f, 0.40f, 0.20f, 1.0f};
inline ImVec4 AccentDim{0.62f, 0.29f, 0.16f, 1.0f};
inline ImVec4 TextColor{0.97f, 0.94f, 0.88f, 1.0f};
inline ImVec4 Sand{0.78f, 0.66f, 0.50f, 1.0f};
inline ImVec4 Dim{0.60f, 0.53f, 0.44f, 1.0f};
inline ImVec4 Warn{0.98f, 0.72f, 0.36f, 1.0f};
inline ImVec4 Bad{0.97f, 0.46f, 0.36f, 1.0f};
inline ImVec4 Window{0.070f, 0.052f, 0.038f, 0.94f};
inline ImVec4 Panel{0.165f, 0.110f, 0.070f, 1.0f};
inline ImVec4 PanelHover{0.285f, 0.180f, 0.105f, 1.0f};
inline ImVec4 PanelActive{0.400f, 0.235f, 0.125f, 1.0f};
/// The soft bar on the chosen page and row (Uncharted), the wash under them (Journal).
inline ImVec4 Bar{0.89f, 0.40f, 0.20f, 1.0f};

inline ImU32 U32(const ImVec4& colour, float alpha = 1.0f) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(colour.x, colour.y, colour.z, colour.w * alpha));
}

/// The Classic style's colours, whatever style is in use: the performance display keeps them (bbport_perfhud.cpp);
/// only the menu follows the Menu style.
struct ClassicColours {
    ImVec4 accent, text, sand, warn, window;
};
ClassicColours ClassicPalette();

/// The style from here on (a Style; anything else: Journal, the default): its palette. Once per frame, before anything draws.
void Select(int style);
/// The style in use.
int Current();
/// The pages are a list on the left (Uncharted, Journal), not tabs along the top (Classic).
bool PageList();
/// The fonts of running text (the menu's Text font, BbSettings body_font): TextAuto is Source Sans 3 in the Uncharted
/// and Classic styles and EB Garamond in the Journal style; TextBundled is the bundled DejaVu Sans. The overlay holds
/// the fonts (bbport_overlay.cpp).
enum TextFont : int {
    TextAuto = 0,
    TextSourceSans,
    TextFiraSans,
    TextEbGaramond,
    TextCrimsonPro,
    TextBundled,
    TextFontCount
};
/// The font of running text (the description pane; null: the font in use) and the height of its lines over the
/// height of the menu font's (1: the same; a face with long ascenders and descenders needs more).
void SetBodyFont(ImFont* font, float line_scale);
ImFont* BodyFont();
float BodyFontScale();
/// Running text from here to ImGui::PopFont(): the body font at the size in use times BodyFontScale.
void PushBodyFont();

/// The menu's colours and sizes at `scale` (1 at 1080 lines) for everything drawn until Pop(): windows, popups,
/// buttons, tabs, sliders, check boxes. Every menu window of the overlay goes between Push and Pop.
void Push(float scale);
void Pop();

/// The menu window's ground, right after its Begin: the sheet's edge lines (Uncharted), the paper (Journal: the
/// picture given by SetPaper, else a drawn parchment, with a fine grain on top); nothing for Classic.
void Ground(float scale);
/// The Journal style's paper as a picture (the overlay reads the games' own parchment from the player's menu.pak,
/// else the port's journal_paper.png): its texture and its width over its height. Ground lays it over the sheet so
/// that it covers it, its shape kept (what overflows is cut). `light`: a paper already as light as look C's sheet
/// (the games' own), which look C then does not lighten further.
void SetPaper(ImTextureRef texture, float aspect, bool light = false);
/// One page of the page list (PageList), as wide as the room: its name with the style's mark on the chosen one.
/// True when clicked. Not a stop of the controller's cursor (the pages change with L1 / R1 and Q / E).
bool Page(const char* id, const char* label, bool selected, float scale);
/// The bar of a lit row or page: from `min` to `max`, strongest on the left. `strength`: 1 selected, less hovered.
void LitBar(ImDrawList* list, ImVec2 min, ImVec2 max, float strength, float scale);

} // namespace BbMenuStyle

namespace BbRows {

/// What a row shows besides its label.
struct View {
    const char* value = "";   ///< on the right; "" none
    bool is_default = false;  ///< the value is the default: sand with a small dot before it; else warm white
    bool arrows = false;      ///< a stepper: < value >, the arrows click too
    const char* note = nullptr; ///< under the value, in the warning colour (the row is then two lines high)
    bool restart = false;     ///< a small round arrow after the label: a change applies after a restart
    bool pending = false;     ///< ... and one waits: the arrow and the left note in the warning colour
    bool marked = false;      ///< an accent bar at the row's left edge and a bright label (where the player is now)
};

/// The rows pane of a page; `bottom`: the height kept free under the panes (the menu's bottom row).
void Begin(const char* id, float scale, float bottom);
/// Closes the rows pane and draws the description pane.
/// `below`: drawn in the description pane under the text (the described row's own buttons, the list of its
/// values); the pane then takes the controller's cursor like a window of its own (the caller moves the cursor there
/// and back).
void End(const std::function<void()>& below = {});
/// The next page's first row takes the cursor (opening the menu, switching tabs).
void FocusFirst();
/// The next row drawn takes the cursor and is scrolled into view (a list that follows the player: the current
/// checkpoint). A FocusFirst of the same frame is dropped.
void FocusNext();
/// A group heading in the accent colour; a wrapped paragraph (warn: the warning colour).
void Group(const char* title);
void Text(const char* text, bool warn = false);
/// One row: one line high, two with a note. id: unique on the page. left_note: a short line under the label (null
/// none). disabled_note: the row is greyed out with this note, takes no change (returns 0) but can still be selected
/// so its description shows.
int Row(const char* id, const char* label, const char* desc, const View& view, const char* left_note,
        const char* disabled_note);
/// The last row's left / right has been held a while (sliders go faster).
bool Held();
/// The menu was opened: a page's count of rows whose text does not fit is logged once again (BB_MENU_SCRIPT or
/// BB_MENU_DEBUG set: "Menu rows: ...", for the screenshot checks).
void Opened();
/// The last Row's value is typed in place: a text box where the value stands (the caller gives the row an empty
/// value while it is edited). Call it right after that Row on every frame of the edit; start: the first of them
/// (the box takes the keyboard, its text selected). Returns 1 when Enter saved (`text` is the new value), -1 when
/// the edit ended without (Esc, Circle, a click elsewhere), 0 while it goes on. Ended from the keys, the row has
/// the cursor again.
int EditValue(char* text, std::size_t size, bool start);

/// A picture for the description pane, shown above the text while its row is the one described (a save's picture on
/// the Saves page): in the frame of the port's save list (a dark box with a thin border, in every menu style; in the
/// Journal style on a light mount, like a photograph laid on the page), as wide as the pane, its shape kept.
struct Picture {
    bool frame = false;            ///< the row has a picture frame (false: none, the text alone)
    ImTextureRef texture;          ///< the picture; with width 0: none, the frame says `empty`
    int width = 0, height = 0;     ///< the picture's size in the texture, from its top left corner
    int texture_width = 1, texture_height = 1;
    float frame_aspect = 1.0f;     ///< the frame's width over its height
    const char* empty = "";        ///< the frame's text without a picture
    int tag = -1;                  ///< the caller's number for the row (ShownTag); also without a frame
};
/// The next Row's (or SlotRow's) picture; taken by that row only.
void NextPicture(const Picture& picture);
/// The tag the described row was given (NextPicture) at the last End, -1 for a row without one: which row the
/// description pane shows.
int ShownTag();
/// The next Row is the one described this frame, whatever is hovered or selected (a row whose actions are being
/// chosen in the pane).
void PinNext();
/// A row with two value boxes at the right (a binding's first and second key; "" or null: an empty box). Left and
/// right choose a box (the choice is kept from row to row). Returns 2 when a box is to be set (Cross, Enter, a click
/// on it), 3 when it is to be emptied (Square, Delete, Backspace, a click on its small x), else 0; `*slot` is the
/// box. waiting: the box that waits for its new value (drawn lit, the row then takes no other change), -1 none.
int SlotRow(const char* id, const char* label, const char* desc, const char* const slots[2], int waiting, int* slot);

} // namespace BbRows
