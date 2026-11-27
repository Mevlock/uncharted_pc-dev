// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the in-game menu's look and its two-pane option rows (bbport_menu_rows.h).
//
// The rows (their look, the two panes, the left / right stepping, the hold speed-up, the first row taking the cursor)
// are ported from the TOTK PC recomp's runtime/ui/option_rows.cpp (https://github.com/valentderah/totk-pc-recomp @ 3c5ae12, MIT),
// which adapted them from SavageWindRecomp's runtime/ui/option_rows.mm (MIT). Changed here: the rows take their text
// and state from the caller (bbport_options.h) instead of a settings table, the colours are this port's
// (BbMenuStyle), a row is one line high (two with a note), the default is a dot and a restart option a round arrow;
// the Classic style keeps that look, the Uncharted and Journal styles (their palettes, the plain and the ruled rows,
// the page list, the paper) are this port's own. The notices of that code:
//
//   MIT License
//   Copyright (c) 2026 Valiantsin Dzerakh
//   Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors
//   Copyright (c) 2026 Peiikai
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
//   documentation files (the "Software"), to deal in the Software without restriction, including without limitation
//   the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and
//   to permit persons to whom the Software is furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all copies or substantial portions of
//   the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO
//   THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
//   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
//   CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
//   IN THE SOFTWARE.
#include "bbport_menu_rows.h"

#include <algorithm>
#include <cfloat>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>

#include "bbport_menusound.h"
#include "imgui_internal.h" // SetKeyOwner, SetFocusID, NavCursorVisible

namespace BbMenuStyle {

namespace {
int pushed_colors = 0, pushed_vars = 0;
int current = Classic; // the palette's initial values above are Classic's
ImFont* body_font = nullptr;
float body_font_scale = 1.0f;
ImTextureRef paper;         // the Journal style's paper (SetPaper)
float paper_aspect = 0.0f;  // its width over its height; 0: none, the paper is drawn
bool paper_light = false;   // the paper is already a light sheet (the games' own parchment): look C keeps it as it is
// The Journal style's contrast, for comparison (BB_JOURNAL_VARIANT=a|b|c at start, SetJournalVariant): 0 = A, dark
// ink on the paper as it is; 1 = B, the same with a light wash behind the text columns; 2 = C, stronger ink on a
// sheet lightened as a whole: the default.
int journal_variant = [] {
    const char* env = std::getenv("BB_JOURNAL_VARIANT");
    return env && (env[0] == 'a' || env[0] == 'A') ? 0 : env && (env[0] == 'b' || env[0] == 'B') ? 1 : 2;
}();

/// A style's colours and the sizes that differ between the styles.
struct Look {
    ImVec4 accent, accent_dim, text, sand, dim, warn, bad, window, panel, panel_hover, panel_active, bar;
    ImVec4 popup, tab, tab_selected;
    float window_rounding, frame_rounding; ///< at 1080 lines
    float window_border;
    float dimming;                         ///< of what is behind a question (ModalWindowDimBg)
};

constexpr Look Looks[StyleCount] = {
    // Classic: the colours of the port's save list (ChoiceBox, bbport_overlay.cpp), value for value: its window
    // (0.09, 0.08, 0.07), its cards as the panels (38 34 30, lit 50 45 38, chosen 74 60 34), the gold of the chosen
    // card's outline (255 214 120) as the accent and the bar, the window border's gold (0.55, 0.45, 0.28) as the
    // dimmer accent, white for what is selected, the unselected cards' grey (0.72) for the rest, the picture frame's
    // grey (110 104 96) for what is faint, its hint and warning colours. (The window stays a little translucent
    // over the game, where the list is opaque.)
    {{1.00f, 0.839f, 0.471f, 1.0f}, {0.55f, 0.45f, 0.28f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, {0.72f, 0.72f, 0.72f, 1.0f},
     {0.431f, 0.408f, 0.376f, 1.0f}, {0.95f, 0.75f, 0.45f, 1.0f}, {1.0f, 0.45f, 0.35f, 1.0f},
     {0.09f, 0.08f, 0.07f, 0.96f}, {0.149f, 0.133f, 0.118f, 1.0f}, {0.196f, 0.176f, 0.149f, 1.0f},
     {0.290f, 0.235f, 0.133f, 1.0f}, {1.00f, 0.839f, 0.471f, 1.0f},
     {0.09f, 0.08f, 0.07f, 0.98f}, {0.071f, 0.063f, 0.055f, 1.0f}, {0.290f, 0.235f, 0.133f, 1.0f},
     12.0f, 7.0f, 1.0f, 0.55f},
    // Uncharted: the games' own menus. A nearly black sheet, white for what is selected, a warm light grey for the
    // rest, old gold for the headings, a soft light bar on what is chosen.
    {{0.90f, 0.74f, 0.42f, 1.0f}, {0.62f, 0.50f, 0.30f, 1.0f}, {0.99f, 0.98f, 0.95f, 1.0f}, {0.76f, 0.74f, 0.69f, 1.0f},
     {0.52f, 0.50f, 0.46f, 1.0f}, {0.98f, 0.72f, 0.36f, 1.0f}, {0.97f, 0.46f, 0.36f, 1.0f},
     {0.018f, 0.018f, 0.022f, 0.90f}, {0.115f, 0.112f, 0.108f, 1.0f}, {0.225f, 0.220f, 0.210f, 1.0f},
     {0.330f, 0.320f, 0.300f, 1.0f}, {1.00f, 0.97f, 0.90f, 1.0f},
     {0.045f, 0.045f, 0.050f, 0.98f}, {0.080f, 0.080f, 0.085f, 1.0f}, {0.225f, 0.220f, 0.210f, 1.0f},
     0.0f, 2.0f, 0.0f, 0.60f},
    // Journal: paper, dark ink for all text (what is selected the darkest; the rest a little lighter, still far
    // above 4.5 : 1 against the paper's darkest parts), a dark red-brown ink as the accent.
    {{0.42f, 0.10f, 0.06f, 1.0f}, {0.40f, 0.20f, 0.13f, 1.0f}, {0.085f, 0.050f, 0.028f, 1.0f},
     {0.165f, 0.105f, 0.063f, 1.0f},
     {0.27f, 0.19f, 0.12f, 1.0f}, {0.50f, 0.22f, 0.02f, 1.0f}, {0.58f, 0.06f, 0.05f, 1.0f},
     {0.788f, 0.651f, 0.459f, 1.0f}, {0.810f, 0.730f, 0.580f, 1.0f}, {0.745f, 0.655f, 0.495f, 1.0f},
     {0.670f, 0.570f, 0.410f, 1.0f}, {0.42f, 0.27f, 0.13f, 1.0f},
     {0.905f, 0.845f, 0.715f, 0.99f}, {0.800f, 0.720f, 0.570f, 1.0f}, {0.700f, 0.610f, 0.450f, 1.0f},
     3.0f, 3.0f, 1.0f, 0.35f},
};

/// A number in [0, 1) from a counter: the same paper every frame.
float Grain(uint32_t n) {
    n = (n ^ 61u) ^ (n >> 16);
    n *= 9u;
    n ^= n >> 4;
    n *= 0x27d4eb2du;
    n ^= n >> 15;
    return float(n & 0xffffu) / 65536.0f;
}
} // namespace

void Select(int style) {
    current = style >= 0 && style < StyleCount ? style : Journal;
    const Look& look = Looks[current];
    Accent = look.accent;
    AccentDim = look.accent_dim;
    TextColor = look.text;
    Sand = look.sand;
    Dim = look.dim;
    Warn = look.warn;
    Bad = look.bad;
    Window = look.window;
    Panel = look.panel;
    PanelHover = look.panel_hover;
    PanelActive = look.panel_active;
    Bar = look.bar;
    if (current == Journal && journal_variant == 2) { // C: the strongest ink (on a lightened sheet, Ground)
        TextColor = ImVec4(0.035f, 0.022f, 0.012f, 1.0f);
        Sand = ImVec4(0.095f, 0.058f, 0.035f, 1.0f);
        Dim = ImVec4(0.20f, 0.135f, 0.085f, 1.0f);
        Accent = ImVec4(0.36f, 0.07f, 0.04f, 1.0f);
    }
}

ClassicColours ClassicPalette() {
    const Look& look = Looks[Classic];
    return {look.accent, look.text, look.sand, look.warn, look.window};
}

void SetJournalVariant(int variant) {
    journal_variant = variant >= 0 && variant <= 2 ? variant : 2;
}

int Current() {
    return current;
}

bool PageList() {
    return current != Classic;
}

void SetBodyFont(ImFont* font, float line_scale) {
    body_font = font;
    body_font_scale = line_scale;
}

ImFont* BodyFont() {
    return body_font;
}

float BodyFontScale() {
    return body_font_scale;
}

void PushBodyFont() {
    // (a null font: the font in use; FontSizeBase: the size in use before ImGui's own scales, as PushFont takes it)
    ImGui::PushFont(body_font, ImGui::GetStyle().FontSizeBase * body_font_scale);
}

void SetPaper(ImTextureRef texture, float aspect, bool light) {
    paper = texture;
    paper_aspect = aspect;
    paper_light = light;
}

void LitBar(ImDrawList* list, ImVec2 min, ImVec2 max, float strength, float scale) {
    if (current == Journal) {
        // a wash of ink that thins out to the right, and a line under it as drawn with a pen
        const ImU32 left = U32(Bar, 0.20f * strength), right = U32(Bar, 0.0f);
        list->AddRectFilledMultiColor(min, max, left, right, right, left);
        list->AddLine(ImVec2(min.x, max.y - 1.0f), ImVec2(min.x + (max.x - min.x) * 0.92f, max.y - 1.0f),
                      U32(Accent, 0.75f * strength), std::max(1.0f, 1.5f * scale));
        return;
    }
    // the games' soft light bar: brightest at the left edge, gone before the right one
    const ImU32 left = U32(Bar, 0.30f * strength), right = U32(Bar, 0.0f);
    const float mid = min.x + (max.x - min.x) * 0.75f;
    list->AddRectFilledMultiColor(min, ImVec2(mid, max.y), left, right, right, left);
    list->AddRectFilled(min, ImVec2(min.x + std::max(2.0f, 3.0f * scale), max.y), U32(Bar, 0.85f * strength));
}

void Ground(float scale) {
    if (current == Classic) {
        return;
    }
    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImVec2 min = ImGui::GetWindowPos(), size = ImGui::GetWindowSize(), max(min.x + size.x, min.y + size.y);
    if (current == Uncharted) {
        // the sheet's upper and lower edge: a thin light line each, fading towards the right
        const ImU32 line = U32(Bar, 0.55f), none = U32(Bar, 0.0f);
        const float thick = std::max(1.0f, 2.0f * scale);
        list->AddRectFilledMultiColor(min, ImVec2(max.x, min.y + thick), line, none, none, line);
        list->AddRectFilledMultiColor(ImVec2(min.x, max.y - thick), max, line, none, none, line);
        return;
    }
    // Journal: the paper. The port's picture of an aged sheet when the overlay has it (SetPaper): laid over the
    // whole sheet, its shape kept, what overflows cut away evenly on both sides.
    if (paper_aspect > 0.0f && size.x > 2.0f && size.y > 2.0f) {
        const float pad = 1.0f; // (inside the window's border)
        const ImVec2 from(min.x + pad, min.y + pad), to(max.x - pad, max.y - pad);
        const float sheet = (to.x - from.x) / (to.y - from.y);
        ImVec2 uv0(0.0f, 0.0f), uv1(1.0f, 1.0f);
        if (sheet > paper_aspect) { // the sheet is wider than the picture: its top and bottom are cut
            const float shown = paper_aspect / sheet;
            uv0.y = (1.0f - shown) * 0.5f;
            uv1.y = 1.0f - uv0.y;
        } else {
            const float shown = sheet / paper_aspect;
            uv0.x = (1.0f - shown) * 0.5f;
            uv1.x = 1.0f - uv0.x;
        }
        list->AddImageRounded(paper, from, to, uv0, uv1, IM_COL32_WHITE, ImGui::GetStyle().WindowRounding);
    } else {
    // Without the picture: smooth parchment, drawn. An even warm tan (the window's own colour), lighter in the
    // middle and darkening gently towards the edges, the corners darkest; no stains, no shapes.
    {
        // the light and the shade as one mesh over the sheet: each corner of a cell takes its colour from how far
        // it is from the middle (0) towards the corners (1)
        constexpr int Columns = 28, Rows = 18;
        const auto shade = [](float d) -> ImU32 {
            if (d < 0.38f) { // the middle: a lighter tan, strongest at the centre
                const float t = 1.0f - d / 0.38f;
                return IM_COL32(226, 204, 160, int(150.0f * t * t * (3.0f - 2.0f * t)));
            }
            const float t = std::min((d - 0.38f) / 0.62f, 1.0f); // towards the edges: a darker brown
            return IM_COL32(112, 80, 44, int(205.0f * t * t * (0.55f + 0.45f * t)));
        };
        const float pad = 1.0f; // (inside the window's border)
        const ImVec2 from(min.x + pad, min.y + pad), span(size.x - 2.0f * pad, size.y - 2.0f * pad);
        const ImVec2 uv = list->_Data->TexUvWhitePixel;
        list->PrimReserve(Columns * Rows * 6, (Columns + 1) * (Rows + 1));
        const ImDrawIdx base = ImDrawIdx(list->_VtxCurrentIdx);
        for (int y = 0; y <= Rows; ++y) {
            for (int x = 0; x <= Columns; ++x) {
                const float u = float(x) / float(Columns), v = float(y) / float(Rows);
                // (the distance on the sheet's own shape, so the shade follows its edges, not a circle)
                const float dx = std::abs(u - 0.5f) * 2.0f, dy = std::abs(v - 0.5f) * 2.0f;
                const float d = std::min(1.0f, std::sqrt(dx * dx * dx * dx + dy * dy * dy * dy) * 0.5f +
                                                   std::max(dx, dy) * 0.5f);
                list->PrimWriteVtx(ImVec2(from.x + span.x * u, from.y + span.y * v), uv, shade(d));
            }
        }
        for (int y = 0; y < Rows; ++y) {
            for (int x = 0; x < Columns; ++x) {
                const ImDrawIdx i = ImDrawIdx(base + y * (Columns + 1) + x);
                list->PrimWriteIdx(i);
                list->PrimWriteIdx(ImDrawIdx(i + 1));
                list->PrimWriteIdx(ImDrawIdx(i + Columns + 2));
                list->PrimWriteIdx(i);
                list->PrimWriteIdx(ImDrawIdx(i + Columns + 2));
                list->PrimWriteIdx(ImDrawIdx(i + Columns + 1));
            }
        }
    }
    }
    const bool picture = paper_aspect > 0.0f;
    if (journal_variant == 2 && !(picture && paper_light)) { // C: the whole sheet a little lighter (a light paper:
                                                               // as it is, the stronger ink alone)
        list->AddRectFilled(ImVec2(min.x + 1.0f, min.y + 1.0f), ImVec2(max.x - 1.0f, max.y - 1.0f),
                            IM_COL32(244, 230, 198, 78), ImGui::GetStyle().WindowRounding);
    } else if (journal_variant == 1) { // B: a light wash behind the text, fading out towards the sheet's edges
        const float mx = size.x * 0.045f, my = size.y * 0.075f, fade = 60.0f * scale;
        const ImVec2 a(min.x + mx, min.y + my), b(max.x - mx, max.y - my);
        const ImU32 wash = IM_COL32(244, 230, 198, 84), none = IM_COL32(244, 230, 198, 0);
        list->AddRectFilled(ImVec2(a.x + fade, a.y + fade), ImVec2(b.x - fade, b.y - fade), wash);
        list->AddRectFilledMultiColor(ImVec2(a.x + fade, a.y), ImVec2(b.x - fade, a.y + fade), none, none, wash, wash);
        list->AddRectFilledMultiColor(ImVec2(a.x + fade, b.y - fade), ImVec2(b.x - fade, b.y), wash, wash, none, none);
        list->AddRectFilledMultiColor(ImVec2(a.x, a.y + fade), ImVec2(a.x + fade, b.y - fade), none, wash, wash, none);
        list->AddRectFilledMultiColor(ImVec2(b.x - fade, a.y + fade), ImVec2(b.x, b.y - fade), wash, none, none, wash);
        list->AddRectFilledMultiColor(ImVec2(a.x, a.y), ImVec2(a.x + fade, a.y + fade), none, none, wash, none);
        list->AddRectFilledMultiColor(ImVec2(b.x - fade, a.y), ImVec2(b.x, a.y + fade), none, none, none, wash);
        list->AddRectFilledMultiColor(ImVec2(a.x, b.y - fade), ImVec2(a.x + fade, b.y), none, wash, none, none);
        list->AddRectFilledMultiColor(ImVec2(b.x - fade, b.y - fade), ImVec2(b.x, b.y), wash, none, none, none);
    }
    // the grain: very small, faint specks, darker and lighter than the paper (the picture is enlarged several
    // times on a large screen: the grain keeps it from looking smooth); the same every frame (Grain)
    uint32_t n = 1;
    const float speck = std::max(1.0f, scale);
    for (int grain = 0; grain < 900; ++grain) {
        const ImVec2 at(min.x + size.x * Grain(n++), min.y + size.y * Grain(n++));
        const int alpha = 7 + int(13.0f * Grain(n++));
        list->AddRectFilled(at, ImVec2(at.x + speck * (1.0f + Grain(n++)), at.y + speck),
                            Grain(n++) < 0.6f ? IM_COL32(86, 60, 32, alpha) : IM_COL32(244, 228, 190, alpha));
    }
    const float inset = 7.0f * scale;
    list->AddRect(ImVec2(min.x + inset, min.y + inset), ImVec2(max.x - inset, max.y - inset), U32(Sand, 0.45f),
                  2.0f * scale, ImDrawFlags_None, std::max(1.0f, scale));
}

bool Page(const char* id, const char* label, bool selected, float scale) {
    const float fs = ImGui::GetFontSize(), w = ImGui::GetContentRegionAvail().x, h = std::floor(fs * 1.8f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    ImGui::PopItemFlag();
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* list = ImGui::GetWindowDrawList();
    if (selected || hovered) {
        LitBar(list, p, ImVec2(p.x + w, p.y + h), selected ? 1.0f : 0.4f, scale);
    }
    const ImVec4 clip(p.x, p.y, p.x + w, p.y + h);
    list->AddText(ImGui::GetFont(), fs, ImVec2(p.x + 16.0f * scale, p.y + (h - fs) * 0.5f),
                  selected ? U32(TextColor) : hovered ? U32(TextColor, 0.9f) : U32(Sand), label, nullptr, 0.0f, &clip);
    return clicked;
}

void Push(float scale) {
    const Look& look = Looks[current];
    const auto color = [](ImGuiCol index, const ImVec4& value) {
        ImGui::PushStyleColor(index, value);
        ++pushed_colors;
    };
    const auto var = [](ImGuiStyleVar index, float value) {
        ImGui::PushStyleVar(index, value);
        ++pushed_vars;
    };
    const auto var2 = [](ImGuiStyleVar index, ImVec2 value) {
        ImGui::PushStyleVar(index, value);
        ++pushed_vars;
    };
    color(ImGuiCol_WindowBg, Window);
    color(ImGuiCol_PopupBg, look.popup);
    color(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    color(ImGuiCol_Border, ImVec4(Sand.x, Sand.y, Sand.z, 0.35f));
    color(ImGuiCol_Text, TextColor);
    color(ImGuiCol_TextDisabled, Dim);
    color(ImGuiCol_Button, Panel);
    color(ImGuiCol_ButtonHovered, PanelHover);
    color(ImGuiCol_ButtonActive, PanelActive);
    color(ImGuiCol_FrameBg, Panel);
    color(ImGuiCol_FrameBgHovered, PanelHover);
    color(ImGuiCol_FrameBgActive, PanelActive);
    color(ImGuiCol_Header, PanelHover);
    color(ImGuiCol_HeaderHovered, PanelHover);
    color(ImGuiCol_HeaderActive, PanelActive);
    color(ImGuiCol_Tab, look.tab);
    color(ImGuiCol_TabHovered, PanelHover);
    color(ImGuiCol_TabSelected, look.tab_selected);
    color(ImGuiCol_TabSelectedOverline, Accent);
    color(ImGuiCol_NavCursor, Accent);
    color(ImGuiCol_CheckMark, Accent);
    color(ImGuiCol_SliderGrab, AccentDim);
    color(ImGuiCol_SliderGrabActive, Accent);
    color(ImGuiCol_Separator, ImVec4(Sand.x, Sand.y, Sand.z, 0.30f));
    color(ImGuiCol_ScrollbarBg, ImVec4(0.0f, 0.0f, 0.0f, current == Journal ? 0.08f : 0.20f));
    color(ImGuiCol_ScrollbarGrab, ImVec4(Sand.x, Sand.y, Sand.z, 0.35f));
    color(ImGuiCol_ScrollbarGrabHovered, ImVec4(Sand.x, Sand.y, Sand.z, 0.55f));
    color(ImGuiCol_ScrollbarGrabActive, AccentDim);
    color(ImGuiCol_ModalWindowDimBg, ImVec4(0.0f, 0.0f, 0.0f, look.dimming));
    // Every other colour ImGui has, from the palette too: none of its own scheme (blue) shows in a plain widget
    // the menu uses (a ticked check box's ground was one), in any style.
    const ImVec4 clear(0.0f, 0.0f, 0.0f, 0.0f);
    const auto faint = [](const ImVec4& c, float alpha) { return ImVec4(c.x, c.y, c.z, c.w * alpha); };
    color(ImGuiCol_BorderShadow, clear);
    color(ImGuiCol_TitleBg, Panel);
    color(ImGuiCol_TitleBgActive, PanelHover);
    color(ImGuiCol_TitleBgCollapsed, Panel);
    color(ImGuiCol_MenuBarBg, Panel);
    color(ImGuiCol_CheckboxSelectedBg, Panel); // (the tick says it is on, not another ground)
    color(ImGuiCol_SeparatorHovered, AccentDim);
    color(ImGuiCol_SeparatorActive, Accent);
    color(ImGuiCol_ResizeGrip, clear);
    color(ImGuiCol_ResizeGripHovered, AccentDim);
    color(ImGuiCol_ResizeGripActive, Accent);
    color(ImGuiCol_InputTextCursor, TextColor);
    color(ImGuiCol_TabDimmed, look.tab);
    color(ImGuiCol_TabDimmedSelected, look.tab_selected);
    color(ImGuiCol_TabDimmedSelectedOverline, AccentDim);
    color(ImGuiCol_PlotLines, Sand);
    color(ImGuiCol_PlotLinesHovered, Accent);
    color(ImGuiCol_PlotHistogram, AccentDim);
    color(ImGuiCol_PlotHistogramHovered, Accent);
    color(ImGuiCol_TableHeaderBg, Panel);
    color(ImGuiCol_TableBorderStrong, faint(Sand, 0.45f));
    color(ImGuiCol_TableBorderLight, faint(Sand, 0.25f));
    color(ImGuiCol_TableRowBg, clear);
    color(ImGuiCol_TableRowBgAlt, faint(Panel, 0.35f));
    color(ImGuiCol_TextLink, Accent);
    color(ImGuiCol_TextSelectedBg, faint(Accent, 0.35f));
    color(ImGuiCol_TreeLines, faint(Sand, 0.35f));
    color(ImGuiCol_DragDropTarget, Accent);
    color(ImGuiCol_DragDropTargetBg, faint(Accent, 0.15f));
    color(ImGuiCol_UnsavedMarker, TextColor);
    color(ImGuiCol_NavWindowingHighlight, Accent);
    color(ImGuiCol_NavWindowingDimBg, ImVec4(0.0f, 0.0f, 0.0f, 0.20f));
    if (static bool told = false; !told && pushed_colors != ImGuiCol_COUNT) {
        // (a colour ImGui gained since: name it above)
        told = true;
        std::printf("Overlay: the menu's palette names %d of ImGui's %d colours\n", pushed_colors, int(ImGuiCol_COUNT));
    }
    var(ImGuiStyleVar_WindowRounding, look.window_rounding * scale);
    var(ImGuiStyleVar_ChildRounding, std::min(8.0f, look.window_rounding) * scale);
    var(ImGuiStyleVar_PopupRounding, std::min(10.0f, look.window_rounding + look.frame_rounding) * scale);
    var(ImGuiStyleVar_FrameRounding, look.frame_rounding * scale);
    var(ImGuiStyleVar_GrabRounding, look.frame_rounding * scale);
    var(ImGuiStyleVar_TabRounding, look.frame_rounding * scale);
    var(ImGuiStyleVar_WindowBorderSize, look.window_border);
    var(ImGuiStyleVar_PopupBorderSize, 1.0f);
    var(ImGuiStyleVar_ScrollbarSize, 16.0f * scale);
    var2(ImGuiStyleVar_WindowPadding, ImVec2(26.0f * scale, 20.0f * scale));
    var2(ImGuiStyleVar_FramePadding, ImVec2(12.0f * scale, 7.0f * scale));
    var2(ImGuiStyleVar_ItemSpacing, ImVec2(12.0f * scale, 10.0f * scale));
}

void Pop() {
    ImGui::PopStyleVar(pushed_vars);
    ImGui::PopStyleColor(pushed_colors);
    pushed_vars = pushed_colors = 0;
}

} // namespace BbMenuStyle

namespace BbRows {

namespace {

using namespace BbMenuStyle;

float g_scale = 1.0f;
bool g_focus_req = false, g_take_first = false; // FocusFirst: requested / this page's first row takes it
bool g_take_next = false;                       // FocusNext: the next row takes it

/// The row just made takes the cursor when the page's first row (FocusFirst) or this one (FocusNext) was asked to.
void TakeFocus() {
    if (g_take_next) {
        ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
        ImGui::SetNavCursorVisible(true);
        ImGui::SetScrollHereY(0.35f);
        g_take_next = g_take_first = false;
    } else if (g_take_first) {
        ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
        ImGui::SetNavCursorVisible(true);
        ImGui::SetScrollY(0.0f); // the page's top: a heading above the first row shows
        g_take_first = false;
    }
}
bool g_held = false;   // the last row's left / right has been held a while
// The last Row: its box and its ImGui id (EditValue puts the text box there and gives the row the cursor back).
ImVec2 g_row_min, g_row_max;
ImGuiID g_row_id = 0;
int g_edit_frames = 0; // EditValue: the frames since the edit started
float g_bottom = 0.0f; // kept free under the panes
bool g_stacked = false; // the description under the rows (a narrow page), not beside them

// The description pane: this frame's hovered and selected rows, the page's first row, and the last one shown.
std::string g_hover, g_focus, g_first, g_shown;
// ... and their pictures (NextPicture), with the one the next row takes.
Picture g_hover_picture, g_focus_picture, g_first_picture, g_shown_picture, g_next_picture;
// PinNext: asked for / the pinned row's description and picture of this frame.
bool g_pin_next = false, g_pinned = false;
std::string g_pin;
Picture g_pin_picture;

// A page's rows and those of them whose label or value does not fit (FitText), for the log (End).
int g_rows = 0, g_clipped = 0, g_opened = 0;
// When each lit row with text that does not fit became lit (its text then runs through).
std::unordered_map<ImGuiID, double> g_lit_since;

/// The alpha of the text drawn since vertex `from` fades to nothing across `band` at the edges asked for.
void FadeEdges(ImDrawList* dl, int from, float left, float right, float band, bool fade_left, bool fade_right) {
    for (int i = from; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        float keep = 1.0f;
        if (fade_right) {
            keep = std::min(keep, std::clamp((right - v.pos.x) / band, 0.0f, 1.0f));
        }
        if (fade_left) {
            keep = std::min(keep, std::clamp((v.pos.x - left) / band, 0.0f, 1.0f));
        }
        if (keep < 1.0f) {
            const ImU32 alpha = ImU32(float((v.col >> IM_COL32_A_SHIFT) & 0xFF) * keep);
            v.col = (v.col & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
        }
    }
}

/// One line of a row in `room` pixels from `at` (ends at at.x + room with `to_right`). Text that fits is drawn as it
/// is. Text that does not: on a row that is not lit it ends in an ellipsis, fading a little before it; on the lit
/// row (selected or under the mouse) it runs through for as long as the row is lit: it waits a second, then moves
/// left at 40 pixels a second (at 1080 lines) in a loop without a stop. True when it did not fit.
bool FitText(ImDrawList* dl, ImFont* font, float fs, ImVec2 at, float room, bool to_right, ImU32 colour,
             const char* text, bool lit, ImGuiID id) {
    const float width = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, text).x;
    if (width <= room + 0.5f) {
        dl->AddText(font, fs, ImVec2(to_right ? at.x + room - width : at.x, at.y), colour, text);
        return false;
    }
    if (room <= 1.0f) {
        return true;
    }
    const int first = dl->VtxBuffer.Size;
    const float band = fs * 0.9f;
    if (!lit) {
        // the longest beginning (whole characters) that fits with the ellipsis after it
        static const char dots[] = "\xE2\x80\xA6";
        const float dots_width = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, dots).x;
        const char* end = text;
        for (const char* next = text; *next;) {
            ++next;
            while ((static_cast<unsigned char>(*next) & 0xC0) == 0x80) {
                ++next; // (the rest of a UTF-8 character)
            }
            if (font->CalcTextSizeA(fs, FLT_MAX, 0.0f, text, next).x + dots_width > room) {
                break;
            }
            end = next;
        }
        const float shown = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, text, end).x;
        dl->AddText(font, fs, at, colour, text, end);
        FadeEdges(dl, first, at.x, at.x + shown + band * 0.35f, band, false, true); // (thinner towards the cut)
        dl->AddText(font, fs, ImVec2(at.x + shown, at.y), colour, dots);
        return true;
    }
    const double now = ImGui::GetTime();
    const double since = g_lit_since.try_emplace(id, now).first->second;
    // After a second's wait it runs on without an end: the text, a gap of three ems, the text again, so the second
    // copy arrives where the first began and the loop has no seam.
    const float speed = 40.0f * g_scale, period = width + fs * 3.0f;
    const float run = std::max(0.0f, float(now - since) - 1.0f) * speed;
    const float offset = std::fmod(run, period);
    const ImVec4 clip(at.x, at.y - fs, at.x + room, at.y + fs * 2.0f);
    dl->AddText(font, fs, ImVec2(at.x - offset, at.y), colour, text, nullptr, 0.0f, &clip);
    if (at.x - offset + period < at.x + room) { // the next copy has come into the room
        dl->AddText(font, fs, ImVec2(at.x - offset + period, at.y), colour, text, nullptr, 0.0f, &clip);
    }
    FadeEdges(dl, first, at.x, at.x + room, band, run > 0.5f, true);
    return true;
}

// The row's name stands before its description in what the pane is given, parted by this character (End shows it
// as the pane's heading).
constexpr char TitleEnd = '\x1f';

std::string Describe(const char* label, const char* desc, const char* left_note, const char* disabled_note) {
    std::string text = std::string(label ? label : "") + TitleEnd + (desc ? desc : "");
    if (const char* note = disabled_note ? disabled_note : left_note) {
        text += text.back() == TitleEnd ? "" : "\n\n";
        text += note;
    }
    return text;
}

} // namespace

void FocusFirst() {
    g_focus_req = true;
}

void FocusNext() {
    g_take_next = true;
}

bool Held() {
    return g_held;
}

void NextPicture(const Picture& picture) {
    g_next_picture = picture;
}

int ShownTag() {
    return g_shown_picture.tag;
}

void PinNext() {
    g_pin_next = true;
}

void Opened() {
    ++g_opened;
}

void Begin(const char* id, float scale, float bottom) {
    g_rows = g_clipped = 0;
    g_scale = scale;
    g_bottom = bottom;
    g_take_first = g_focus_req;
    g_focus_req = false;
    if (g_take_first) {
        ImGui::NavMoveRequestCancel(); // this frame's move goes to the first row instead
    }
    g_hover.clear();
    g_focus.clear();
    g_first.clear();
    ImVec2 avail = ImGui::GetContentRegionAvail();
    avail.y -= g_bottom;
    ImGui::PushID(id);
    // Beside the page list (BbMenuStyle::PageList) a small window leaves too little for two panes: the description
    // then goes under the rows, in the lower third.
    g_stacked = PageList() && avail.x < 760.0f * scale;
    const ImVec2 size = g_stacked ? ImVec2(avail.x, std::floor(avail.y * 0.66f))
                                  : ImVec2(std::floor(avail.x * 0.58f), avail.y);
    // The rows are a NavFlattened child of the menu window itself: ImGui clips the items of a direct child only.
    ImGui::BeginChild("##rows", size, ImGuiChildFlags_NavFlattened);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 5.0f * scale));
}

void End(const std::function<void()>& below) {
    ImGui::PopStyleVar();
    ImGui::EndChild();
    {
        // For the screenshot checks (BB_MENU_SCRIPT or BB_MENU_DEBUG set): once per page and opening of the menu,
        // how many of the page's rows have text that does not fit.
        static const bool debug = std::getenv("BB_MENU_SCRIPT") || std::getenv("BB_MENU_DEBUG");
        static std::unordered_map<ImGuiID, int> logged; // the page -> the opening it was logged for
        if (debug && g_rows > 0) {
            int& opening = logged.try_emplace(ImGui::GetID("##page"), -1).first->second;
            if (opening != g_opened) {
                opening = g_opened;
                std::printf("Menu rows: page %08x: %d of %d rows have text that does not fit\n", ImGui::GetID("##page"),
                            g_clipped, g_rows);
                std::fflush(stdout);
            }
        }
    }
    const bool pinned = g_pinned;
    g_pinned = false;
    g_pin_next = false;
    // The pane is the selected row's: the one chosen (pinned), else the one under the controller's cursor. Only
    // while there is neither does the row under the mouse show (a preview), else the last one shown stays.
    if (pinned) {
        g_shown = g_pin;
        g_shown_picture = g_pin_picture;
    } else if (!g_focus.empty()) {
        g_shown = g_focus;
        g_shown_picture = g_focus_picture;
    } else if (!g_hover.empty()) {
        g_shown = g_hover;
        g_shown_picture = g_hover_picture;
    } else if (g_shown.empty() || g_take_first) {
        g_shown = g_first;
        g_shown_picture = g_first_picture;
    }
    g_next_picture = {};
    const float gap = 24.0f * g_scale;
    ImVec2 avail;
    if (g_stacked) { // under the rows: a line across, then the description
        const ImVec2 p = ImGui::GetCursorScreenPos();
        avail = ImGui::GetContentRegionAvail();
        avail.y -= g_bottom + gap * 0.5f;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y + gap * 0.25f), ImVec2(p.x + avail.x, p.y + gap * 0.25f),
                                            U32(Accent, 0.45f), 1.0f);
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + gap * 0.5f));
    } else {
        ImGui::SameLine(0.0f, 0.0f);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        avail = ImGui::GetContentRegionAvail();
        avail.y -= g_bottom;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x + gap * 0.5f, p.y), ImVec2(p.x + gap * 0.5f, p.y + avail.y),
                                            U32(Accent, 0.45f), 1.0f);
        ImGui::SetCursorScreenPos(ImVec2(p.x + gap, p.y));
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * g_scale, 6.0f * g_scale));
    ImGui::BeginChild("##desc", ImVec2(0.0f, avail.y), ImGuiChildFlags_AlwaysUseWindowPadding,
                      below ? ImGuiWindowFlags_None : ImGuiWindowFlags_NoNav);
    ImGui::PopStyleVar();
    BbMenuStyle::PushBodyFont();
    if (const Picture& picture = g_shown_picture; picture.frame) {
        // The described row's picture, in the save list's frame (ChoiceBox, bbport_overlay.cpp: its colours in every
        // style): as wide as the pane, at most 45 % of its height, the picture fitted inside with its shape kept.
        const float mount = Current() == Journal ? 7.0f * g_scale : 0.0f; // (Journal: a light mount, as a photograph)
        const float room = ImGui::GetContentRegionAvail().x - 2.0f * mount;
        float width = room, height = width / std::max(picture.frame_aspect, 0.1f);
        if (const float most = avail.y * 0.45f; height > most) {
            height = most;
            width = height * picture.frame_aspect;
        }
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 at(origin.x + mount, origin.y + mount), box_max(at.x + width, at.y + height);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float round = 4.0f * g_scale;
        if (mount > 0.0f) {
            const ImVec2 edge_min(at.x - mount, at.y - mount), edge_max(box_max.x + mount, box_max.y + mount);
            draw->AddRectFilled(ImVec2(edge_min.x + 3.0f * g_scale, edge_min.y + 4.0f * g_scale),
                                ImVec2(edge_max.x + 3.0f * g_scale, edge_max.y + 4.0f * g_scale), IM_COL32(40, 26, 12, 60),
                                2.0f * g_scale);
            draw->AddRectFilled(edge_min, edge_max, IM_COL32(244, 236, 214, 255), 2.0f * g_scale);
        }
        draw->AddRectFilled(at, box_max, IM_COL32(18, 16, 14, 255), round);
        if (picture.width > 0 && picture.height > 0) {
            const float fit = std::min(width / float(picture.width), height / float(picture.height));
            const ImVec2 size(float(picture.width) * fit, float(picture.height) * fit);
            const ImVec2 min(at.x + (width - size.x) * 0.5f, at.y + (height - size.y) * 0.5f);
            draw->AddImageRounded(picture.texture, min, ImVec2(min.x + size.x, min.y + size.y), ImVec2(0.0f, 0.0f),
                                  ImVec2(float(picture.width) / float(picture.texture_width),
                                         float(picture.height) / float(picture.texture_height)),
                                  IM_COL32_WHITE, round);
        } else {
            const ImVec2 text = ImGui::CalcTextSize(picture.empty);
            draw->AddText(ImVec2(at.x + (width - text.x) * 0.5f, at.y + (height - text.y) * 0.5f),
                          IM_COL32(110, 104, 96, 255), picture.empty);
        }
        draw->AddRect(at, box_max, IM_COL32(70, 62, 50, 255), round, 0, 1.0f * g_scale);
        ImGui::Dummy(ImVec2(width + 2.0f * mount, height + 2.0f * mount + 10.0f * g_scale));
    }
    ImGui::PushTextWrapPos(0.0f);
    // the row's name as the pane's heading (wrapped: the whole of a name its row may have had to cut), then its
    // description
    const size_t title_end = g_shown.find(TitleEnd);
    const std::string title = title_end == std::string::npos ? std::string() : g_shown.substr(0, title_end);
    const char* body = title_end == std::string::npos ? g_shown.c_str() : g_shown.c_str() + title_end + 1;
    if (!title.empty()) {
        ImGui::PopFont(); // (the heading in the menu's own font, the text below in the body font)
        ImGui::TextColored(TextColor, "%s", title.c_str());
        ImGui::Dummy(ImVec2(0.0f, 4.0f * g_scale));
        BbMenuStyle::PushBodyFont();
    }
    ImGui::TextColored(Current() == Classic ? TextColor : Sand, "%s", body);
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    if (below) {
        below();
    }
    ImGui::EndChild();
    ImGui::PopID();
}

void Group(const char* title) {
    ImGui::Dummy(ImVec2(0.0f, 6.0f * g_scale));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(Accent, "%s", title);
    ImGui::PopTextWrapPos();
    if (Current() != Classic) { // a rule from the heading to the pane's edge (Journal: as underlined with a pen)
        const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        ImDrawList* list = ImGui::GetWindowDrawList();
        if (Current() == Journal) {
            list->AddLine(ImVec2(min.x, max.y + 1.0f), ImVec2(max.x + 10.0f * g_scale, max.y), U32(Accent, 0.8f),
                          std::max(1.0f, 1.5f * g_scale));
        } else {
            const float y = std::floor((min.y + max.y) * 0.5f) + 0.5f;
            list->AddLine(ImVec2(max.x + 10.0f * g_scale, y), ImVec2(right, y), U32(Accent, 0.30f), 1.0f);
        }
    }
}

void Text(const char* text, bool warn) {
    ImGui::PushTextWrapPos(0.0f);
    if (warn) {
        ImGui::TextColored(Warn, "%s", text);
    } else {
        ImGui::TextColored(Sand, "%s", text);
    }
    ImGui::PopTextWrapPos();
}

int Row(const char* id, const char* label, const char* desc, const View& v, const char* left_note,
        const char* disabled_note) {
    const bool off = disabled_note != nullptr;
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    // h whole pixels: ImGui truncates cursor positions, which rounds a fractional height the other way above the
    // window's top (negative y), so the page grew a pixel per row scrolled out
    const bool two_lines = left_note || disabled_note || v.note;
    const float fs = ImGui::GetFontSize(), w = ImGui::GetContentRegionAvail().x,
                h = std::floor(fs * (two_lines ? 2.3f : 1.7f));
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0)); // the row's own border shows the selection
    const bool clicked = ImGui::InvisibleButton("##row", ImVec2(w, h), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    TakeFocus();
    g_row_min = p;
    g_row_max = ImVec2(p.x + w, p.y + h);
    g_row_id = ImGui::GetItemID();
    const bool hov = ImGui::IsItemHovered();
    const bool foc = ImGui::IsItemFocused() && ImGui::GetCurrentContext()->NavCursorVisible;
    int step = clicked && !off ? 2 : 0;
    g_held = false;
    if (foc && !off) {
        // the left stick arrives as the D-pad (the overlay's event handler)
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            step = -1;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            step = 1;
        }
    }
    if (foc) {
        // left and right belong to the row (navigation would otherwise move sideways into the description pane)
        static const ImGuiKey steps[] = {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_LeftArrow,
                                         ImGuiKey_RightArrow};
        for (const ImGuiKey key : steps) {
            if (ImGui::GetKeyData(key)->DownDuration > 1.0f) {
                g_held = true;
            }
            ImGui::SetKeyOwner(key, ImGui::GetItemID());
        }
    }
    // The selected row: the one under the controller's cursor, or the one chosen whose buttons or list stand in
    // the pane (PinNext). It keeps the full highlight whatever the mouse does; a row the mouse is merely over gets
    // a faint tint and never takes the selection.
    const bool pinned = g_pin_next;
    if (g_pin_next) {
        g_pin_next = false;
        g_pinned = true;
        g_pin = Describe(label, desc, left_note, disabled_note);
        g_pin_picture = g_next_picture;
    }
    if (foc) {
        g_focus = Describe(label, desc, left_note, disabled_note);
        g_focus_picture = g_next_picture;
    }
    if (hov) {
        g_hover = Describe(label, desc, left_note, disabled_note);
        g_hover_picture = g_next_picture;
    }
    if (g_first.empty()) {
        g_first = Describe(label, desc, left_note, disabled_note);
        g_first_picture = g_next_picture;
    }
    g_next_picture = {};

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const float r = 8.0f * g_scale, pad = 16.0f * g_scale, small = fs * 0.72f;
    const bool selected = foc || pinned;
    const bool lit = selected || hov;
    if (Current() == Classic) { // a box: lighter with its border in the accent when selected, a faint tint under the mouse
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h),
                          selected ? U32(PanelHover, 0.85f) : hov ? U32(Panel, 0.85f) : U32(Panel, 0.55f), r);
        dl->AddRect(p, ImVec2(p.x + w, p.y + h),
                    selected ? U32(off ? AccentDim : Accent) : U32(Sand, off ? 0.10f : hov ? 0.45f : 0.22f), r, 0,
                    selected ? 2.0f * g_scale : 1.0f);
    } else { // a plain line of text (Journal: on a ruled line), the style's bar under the selected one
        if (lit) {
            LitBar(dl, p, ImVec2(p.x + w, p.y + h), off ? 0.5f : selected ? 1.0f : 0.28f, g_scale);
        }
        if (Current() == Journal) {
            dl->AddLine(ImVec2(p.x, p.y + h - 0.5f), ImVec2(p.x + w, p.y + h - 0.5f), U32(Sand, 0.28f), 1.0f);
        }
    }
    if (v.marked) {
        dl->AddRectFilled(ImVec2(p.x + 3.0f * g_scale, p.y + h * 0.2f), ImVec2(p.x + 7.0f * g_scale, p.y + h * 0.8f),
                          U32(Accent), 2.0f * g_scale);
    }
    const float ty = p.y + fs * (two_lines ? 0.25f : 0.35f), ny = p.y + fs * 1.3f; // the label line, the note line
    float right = p.x + w - pad;                             // the value's right edge
    float value_left = right;
    const char* value = v.value ? v.value : "";
    // The room the name and the value share (what else stands in the row taken off). Both fit: as they are. Else
    // the name keeps at least 55 % of it (all it needs when the value is short), the value has the rest; what
    // does not fit ends in an ellipsis, and runs through on the lit row (FitText).
    const float mark = v.restart ? fs * 1.2f : 0.0f;
    const float label_width = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, label).x;
    const float value_width = value[0] ? font->CalcTextSizeA(fs, FLT_MAX, 0.0f, value).x : 0.0f;
    const float shared = std::max(0.0f, w - 2.0f * pad - mark - (value[0] ? fs * 0.6f : 0.0f) -
                                            (v.arrows && value[0] ? 2.0f * (fs * 0.42f + fs * 0.55f) : 0.0f) -
                                            (v.is_default && value[0] && !off ? fs * 0.5f : 0.0f));
    float label_room = label_width, value_room = value_width;
    if (label_width + value_width > shared) {
        label_room = std::min(label_width, std::max(shared * 0.55f, shared - value_width));
        value_room = std::min(value_width, shared - label_room);
    }
    bool cut = false;
    if (v.arrows && value[0]) { // < value >, drawn; a click on one steps
        const float aw = fs * 0.42f, gap = fs * 0.55f, cy = ty + fs * 0.52f;
        const float rx = right - aw, lx = rx - gap - value_room - gap - aw;
        const ImU32 ac = off ? U32(Dim, 0.6f) : lit ? U32(Accent) : U32(Sand);
        dl->AddTriangleFilled(ImVec2(lx, cy), ImVec2(lx + aw, cy - aw * 0.75f), ImVec2(lx + aw, cy + aw * 0.75f), ac);
        dl->AddTriangleFilled(ImVec2(rx + aw, cy), ImVec2(rx, cy - aw * 0.75f), ImVec2(rx, cy + aw * 0.75f), ac);
        if (clicked && !off) {
            const float mx = ImGui::GetIO().MousePos.x;
            if (mx >= lx - gap && mx <= lx + aw + gap) {
                step = -1;
            } else if (mx >= rx - gap && mx <= rx + aw + gap) {
                step = 1;
            }
        }
        right = rx - gap;
        value_left = lx;
    }
    if (value[0]) {
        const float vx = right - value_room;
        cut = FitText(dl, font, fs, ImVec2(vx, ty), value_room, true,
                      off ? U32(Dim, 0.8f) : v.is_default ? U32(Sand) : U32(TextColor), value, lit,
                      ImGui::GetID("##value"));
        if (!v.arrows) {
            value_left = vx;
        }
    }
    if (v.is_default && value[0] && !off) { // the default: a small dot before the value
        value_left -= fs * 0.5f;
        dl->AddCircleFilled(ImVec2(value_left, ty + fs * 0.55f), std::max(1.5f, fs * 0.09f), U32(Dim, 0.9f));
    }
    if (v.note) { // under the value, right-aligned with it
        const float tw = font->CalcTextSizeA(small, FLT_MAX, 0.0f, v.note).x;
        dl->AddText(font, small, ImVec2(right - tw, ny), U32(Warn), v.note);
    }
    // the name in its room (before the value and the restart mark), and its note
    cut = FitText(dl, font, fs, ImVec2(p.x + pad, ty), label_room, false,
                  off ? U32(Dim, 0.8f) : lit || v.marked ? U32(TextColor) : U32(Sand), label, lit,
                  ImGui::GetID("##name")) ||
          cut;
    ++g_rows;
    g_clipped += cut;
    if (!lit) { // (lit again later: its text starts from its beginning)
        g_lit_since.erase(ImGui::GetID("##name"));
        g_lit_since.erase(ImGui::GetID("##value"));
    }
    if (v.restart) {
        // a round arrow after the label: three quarters of a circle, clockwise, with its head
        const float r = fs * 0.24f;
        const ImVec2 c(p.x + pad + label_room + fs * 0.55f, ty + fs * 0.54f);
        const ImU32 colour = v.pending ? U32(Warn) : U32(Dim, off ? 0.5f : 0.9f);
        dl->PathArcTo(c, r, IM_PI * 0.5f, IM_PI * 2.0f, 14);
        dl->PathStroke(colour, ImDrawFlags_None, std::max(1.0f, fs * 0.075f));
        const float head = r * 0.72f; // at the arc's end (the right), pointing down
        dl->AddTriangleFilled(ImVec2(c.x + r - head, c.y - head * 0.15f), ImVec2(c.x + r + head, c.y - head * 0.15f),
                              ImVec2(c.x + r, c.y + head), colour);
    }
    if (const char* note = off ? disabled_note : left_note) {
        const ImVec4 note_clip(p.x, p.y, p.x + w - pad, p.y + h);
        dl->AddText(font, small, ImVec2(p.x + pad, ny), off || v.pending ? U32(Warn, off ? 0.75f : 1.0f) : U32(Dim),
                    note, nullptr, 0.0f, &note_clip);
    }
    ImGui::PopID();
    if (!off && (step == 1 || step == -1)) {
        BbMenuSound::Play(BbMenuSound::Change); // (an activation's sound is the menu's own: every item's)
    }
    return off ? 0 : step;
}

int EditValue(char* text, std::size_t size, bool start) {
    if (start) {
        g_edit_frames = 0;
    }
    ++g_edit_frames;
    // The box: at the row's right edge where the value stands, at most half the row wide, as high as fits the row.
    const float fs = ImGui::GetFontSize(), pad = 16.0f * g_scale;
    const float w = g_row_max.x - g_row_min.x, h = g_row_max.y - g_row_min.y;
    const float box_w = std::floor(std::min(w * 0.5f, fs * 14.0f));
    const float pad_y = std::max(1.0f, std::floor((h - fs) * 0.5f - 2.0f * g_scale));
    ImGui::PushID(g_row_id);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f * g_scale, pad_y));
    ImGui::SetCursorScreenPos(ImVec2(g_row_max.x - pad * 0.5f - box_w, g_row_min.y + (h - fs - 2.0f * pad_y) * 0.5f));
    if (start) {
        ImGui::SetKeyboardFocusHere(); // (a text box takes the keyboard with the cursor)
    }
    ImGui::SetNextItemWidth(box_w);
    const bool entered = ImGui::InputText("##edit", text, size,
                                          ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    const bool active = ImGui::IsItemActive(), ended = ImGui::IsItemDeactivated();
    ImGui::PopStyleVar();
    ImGui::PopID();
    // The layout goes on under the row, as after the row alone.
    ImGui::SetCursorScreenPos(ImVec2(g_row_min.x, g_row_max.y));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    // Over when Enter was pressed, when the box was let go, or when it never took the keyboard (a row scrolled out
    // of view is not laid out). Let go by Esc or Circle: cancelled (ImGui has put the text back); by a click
    // elsewhere: what was typed is kept, as Enter keeps it.
    const bool cancel =
        ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
    const int result = entered ? 1 : ended ? (cancel ? -1 : 1) : !active && g_edit_frames > 3 ? -1 : 0;
    if (result != 0 && !ImGui::IsMouseClicked(ImGuiMouseButton_Left)) { // (a click elsewhere keeps what it chose)
        ImGui::SetFocusID(g_row_id, ImGui::GetCurrentWindow());
        ImGui::SetNavCursorVisible(true);
    }
    return result;
}

// ---- A row with two value boxes (this port's own, for the Controls page's bindings) ----------------------------------

namespace {
int g_slot = 0; // the box left / right last chose: kept from row to row, so going down a column stays in it
}

int SlotRow(const char* id, const char* label, const char* desc, const char* const slots[2], int waiting, int* slot) {
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float fs = ImGui::GetFontSize(), w = ImGui::GetContentRegionAvail().x, h = std::floor(fs * 1.7f);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0)); // the row's own border shows the selection
    const bool clicked = ImGui::InvisibleButton("##row", ImVec2(w, h), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    TakeFocus();
    const bool hov = ImGui::IsItemHovered();
    const bool foc = ImGui::IsItemFocused() && ImGui::GetCurrentContext()->NavCursorVisible;
    int result = 0;
    g_held = false;
    if (foc && waiting < 0) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft, false) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false)) {
            g_slot = 0;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight, false) || ImGui::IsKeyPressed(ImGuiKey_RightArrow, false)) {
            g_slot = 1;
        }
        // Square (X on an Xbox controller), Delete or Backspace empties the chosen box
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false) || ImGui::IsKeyPressed(ImGuiKey_Delete, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) {
            result = 3;
            *slot = g_slot;
        }
    }
    if (foc) {
        static const ImGuiKey steps[] = {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_LeftArrow,
                                         ImGuiKey_RightArrow};
        for (const ImGuiKey key : steps) {
            ImGui::SetKeyOwner(key, ImGui::GetItemID());
        }
        g_focus = Describe(label, desc, nullptr, nullptr);
        g_focus_picture = g_next_picture;
    }
    if (hov) {
        g_hover = Describe(label, desc, nullptr, nullptr);
        g_hover_picture = g_next_picture;
    }
    if (g_first.empty()) {
        g_first = Describe(label, desc, nullptr, nullptr);
        g_first_picture = g_next_picture;
    }
    g_next_picture = {};

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const float r = 8.0f * g_scale, pad = 16.0f * g_scale;
    // The row's ground as Row's: the full highlight for the selected row (under the controller's cursor, or
    // waiting for its key), a faint tint under the mouse.
    const bool selected = foc || waiting >= 0;
    const bool lit = selected || hov;
    if (Current() == Classic) {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h),
                          selected ? U32(PanelHover, 0.85f) : hov ? U32(Panel, 0.85f) : U32(Panel, 0.55f), r);
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), selected ? U32(Accent) : U32(Sand, hov ? 0.45f : 0.22f), r, 0,
                    selected ? 2.0f * g_scale : 1.0f);
    } else {
        if (lit) {
            LitBar(dl, p, ImVec2(p.x + w, p.y + h), selected ? 1.0f : 0.28f, g_scale);
        }
        if (Current() == Journal) {
            dl->AddLine(ImVec2(p.x, p.y + h - 0.5f), ImVec2(p.x + w, p.y + h - 0.5f), U32(Sand, 0.28f), 1.0f);
        }
    }
    const float ty = p.y + fs * 0.35f;
    // the two boxes at the right, each with a small x that empties it (the mouse)
    const float box_w = std::floor(std::min(w * 0.27f, fs * 8.5f)), gap = fs * 0.4f, inset = fs * 0.2f;
    const float x_w = fs * 0.9f;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    for (int i = 0; i < 2; ++i) {
        const float x1 = p.x + w - pad * 0.5f - float(1 - i) * (box_w + gap), x0 = x1 - box_w;
        const ImVec2 b0(x0, p.y + inset), b1(x1, p.y + h - inset);
        const bool over = hov && mouse.x >= x0 && mouse.x <= x1;
        const bool chosen = waiting == i || (waiting < 0 && (over || (foc && !hov && g_slot == i)));
        const char* text = slots[i] ? slots[i] : "";
        const bool filled = text[0] != 0;
        dl->AddRectFilled(b0, b1, waiting == i ? U32(Warn, 0.9f) : U32(chosen ? PanelActive : Panel), r * 0.7f);
        dl->AddRect(b0, b1, chosen ? U32(Accent) : U32(Sand, 0.25f), r * 0.7f, 0, 1.0f);
        const bool x_over = over && filled && waiting < 0 && mouse.x >= x1 - x_w;
        const ImVec4 clip(x0 + fs * 0.3f, b0.y, x1 - (filled && waiting < 0 ? x_w : fs * 0.3f), b1.y);
        const float tw = std::min(font->CalcTextSizeA(fs, FLT_MAX, 0.0f, filled ? text : "\xE2\x80\x94").x, clip.z - clip.x);
        dl->AddText(font, fs, ImVec2((clip.x + clip.z - tw) * 0.5f, ty),
                    waiting == i ? IM_COL32(20, 15, 8, 255) : filled ? U32(TextColor) : U32(Dim), filled ? text : "\xE2\x80\x94",
                    nullptr, 0.0f, &clip);
        if (filled && waiting < 0 && hov) { // the x
            const float cx = x1 - x_w * 0.5f, cy = (b0.y + b1.y) * 0.5f, a = fs * 0.16f;
            const ImU32 colour = x_over ? U32(TextColor) : U32(Dim, 0.8f);
            dl->AddLine(ImVec2(cx - a, cy - a), ImVec2(cx + a, cy + a), colour, std::max(1.0f, fs * 0.08f));
            dl->AddLine(ImVec2(cx - a, cy + a), ImVec2(cx + a, cy - a), colour, std::max(1.0f, fs * 0.08f));
        }
        if (clicked && over) {
            g_slot = i;
            result = x_over ? 3 : 2;
            *slot = i;
        }
    }
    if (clicked && result == 0) { // Cross, Enter, or a click beside the boxes: the chosen box
        result = 2;
        *slot = g_slot;
    }
    const ImVec4 clip(p.x, p.y, p.x + w - pad * 0.5f - 2.0f * box_w - gap - fs * 0.6f, p.y + h);
    dl->AddText(font, fs, ImVec2(p.x + pad, ty), lit ? U32(TextColor) : U32(Sand), label, nullptr, 0.0f, &clip);
    ImGui::PopID();
    return waiting >= 0 ? 0 : result;
}

} // namespace BbRows
