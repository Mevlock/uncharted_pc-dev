// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the in-game menu's look and its two-pane option rows (bbport_menu_rows.h).
//
// The rows (their look, the two panes, the left / right stepping, the hold speed-up, the first row taking the cursor)
// are ported from the TOTK PC recomp's runtime/ui/option_rows.cpp (https://github.com/valentderah/totk-pc-recomp @ 3c5ae12, MIT),
// which adapted them from SavageWindRecomp's runtime/ui/option_rows.mm (MIT). Changed here: the rows take their text
// and state from the caller (bbport_options.h) instead of a settings table, the colours are this port's
// (BbMenuStyle), a row is one line high (two with a note), the default is a dot and a restart option a round arrow.
// The notices of that code:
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

#include <cfloat>
#include <cmath>
#include <cstdio>
#include <string>

#include "imgui_internal.h" // SetKeyOwner, SetFocusID, NavCursorVisible

namespace BbMenuStyle {

namespace {
int pushed_colors = 0, pushed_vars = 0;
}

void Push(float scale) {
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
    color(ImGuiCol_PopupBg, ImVec4(0.085f, 0.062f, 0.045f, 0.98f));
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
    color(ImGuiCol_Tab, ImVec4(0.120f, 0.082f, 0.055f, 1.0f));
    color(ImGuiCol_TabHovered, PanelHover);
    color(ImGuiCol_TabSelected, ImVec4(0.330f, 0.200f, 0.110f, 1.0f));
    color(ImGuiCol_TabSelectedOverline, Accent);
    color(ImGuiCol_NavCursor, Accent);
    color(ImGuiCol_CheckMark, Accent);
    color(ImGuiCol_SliderGrab, AccentDim);
    color(ImGuiCol_SliderGrabActive, Accent);
    color(ImGuiCol_Separator, ImVec4(Sand.x, Sand.y, Sand.z, 0.30f));
    color(ImGuiCol_ScrollbarBg, ImVec4(0.0f, 0.0f, 0.0f, 0.20f));
    color(ImGuiCol_ScrollbarGrab, ImVec4(Sand.x, Sand.y, Sand.z, 0.35f));
    color(ImGuiCol_ScrollbarGrabHovered, ImVec4(Sand.x, Sand.y, Sand.z, 0.55f));
    color(ImGuiCol_ScrollbarGrabActive, AccentDim);
    color(ImGuiCol_ModalWindowDimBg, ImVec4(0.0f, 0.0f, 0.0f, 0.55f));
    var(ImGuiStyleVar_WindowRounding, 12.0f * scale);
    var(ImGuiStyleVar_ChildRounding, 8.0f * scale);
    var(ImGuiStyleVar_PopupRounding, 10.0f * scale);
    var(ImGuiStyleVar_FrameRounding, 7.0f * scale);
    var(ImGuiStyleVar_GrabRounding, 7.0f * scale);
    var(ImGuiStyleVar_TabRounding, 7.0f * scale);
    var(ImGuiStyleVar_WindowBorderSize, 1.0f);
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
float g_bottom = 0.0f; // kept free under the panes

// The description pane: this frame's hovered and selected rows, the page's first row, and the last one shown.
std::string g_hover, g_focus, g_first, g_shown;

std::string Describe(const char* desc, const char* left_note, const char* disabled_note) {
    std::string text = desc ? desc : "";
    if (const char* note = disabled_note ? disabled_note : left_note) {
        text += text.empty() ? "" : "\n\n";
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

void Begin(const char* id, float scale, float bottom) {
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
    // The rows are a NavFlattened child of the menu window itself: ImGui clips the items of a direct child only.
    ImGui::BeginChild("##rows", ImVec2(std::floor(avail.x * 0.58f), avail.y), ImGuiChildFlags_NavFlattened);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 5.0f * scale));
}

void End() {
    ImGui::PopStyleVar();
    ImGui::EndChild();
    // the hovered row (mouse) wins, else the selected one (controller), else the last shown, else the first row
    if (!g_hover.empty()) {
        g_shown = g_hover;
    } else if (!g_focus.empty()) {
        g_shown = g_focus;
    } else if (g_shown.empty() || g_take_first) {
        g_shown = g_first;
    }
    ImGui::SameLine(0.0f, 0.0f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 avail = ImGui::GetContentRegionAvail();
    avail.y -= g_bottom;
    const float gap = 24.0f * g_scale;
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x + gap * 0.5f, p.y), ImVec2(p.x + gap * 0.5f, p.y + avail.y),
                                        U32(Accent, 0.45f), 1.0f);
    ImGui::SetCursorScreenPos(ImVec2(p.x + gap, p.y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * g_scale, 6.0f * g_scale));
    ImGui::BeginChild("##desc", ImVec2(0.0f, avail.y), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoNav);
    ImGui::PopStyleVar();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(g_shown.c_str());
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::PopID();
}

void Group(const char* title) {
    ImGui::Dummy(ImVec2(0.0f, 6.0f * g_scale));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(Accent, "%s", title);
    ImGui::PopTextWrapPos();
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
    if (foc) {
        g_focus = Describe(desc, left_note, disabled_note);
    }
    if (hov) {
        g_hover = Describe(desc, left_note, disabled_note);
    }
    if (g_first.empty()) {
        g_first = Describe(desc, left_note, disabled_note);
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const float r = 8.0f * g_scale, pad = 16.0f * g_scale, small = fs * 0.72f;
    const bool lit = hov || foc;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), lit ? U32(PanelHover, 0.85f) : U32(Panel, 0.55f), r);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), lit ? U32(off ? AccentDim : Accent) : U32(Sand, off ? 0.10f : 0.22f), r, 0,
                lit ? 2.0f * g_scale : 1.0f);
    if (v.marked) {
        dl->AddRectFilled(ImVec2(p.x + 3.0f * g_scale, p.y + h * 0.2f), ImVec2(p.x + 7.0f * g_scale, p.y + h * 0.8f),
                          U32(Accent), 2.0f * g_scale);
    }
    const float ty = p.y + fs * (two_lines ? 0.25f : 0.35f), ny = p.y + fs * 1.3f; // the label line, the note line
    float right = p.x + w - pad;                             // the value's right edge
    float value_left = right;
    const char* value = v.value ? v.value : "";
    if (v.arrows && value[0]) { // < value >, drawn; a click on one steps
        const float aw = fs * 0.42f, gap = fs * 0.55f, cy = ty + fs * 0.52f;
        const float rx = right - aw, lx = rx - gap - ImGui::CalcTextSize(value).x - gap - aw;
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
        const float vx = right - ImGui::CalcTextSize(value).x;
        dl->AddText(ImVec2(vx, ty), off ? U32(Dim, 0.8f) : v.is_default ? U32(Sand) : U32(TextColor), value);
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
    // the label, clipped before the value (and before its restart mark), and its note
    const float mark = v.restart ? fs * 1.2f : 0.0f;
    const ImVec4 clip(p.x, p.y, value_left - fs * 0.6f - mark, p.y + h);
    dl->AddText(font, fs, ImVec2(p.x + pad, ty), off ? U32(Dim, 0.8f) : lit || v.marked ? U32(TextColor) : U32(Sand),
                label, nullptr, 0.0f, &clip);
    if (v.restart) {
        // a round arrow after the label: three quarters of a circle, clockwise, with its head
        const float label_end = p.x + pad + font->CalcTextSizeA(fs, FLT_MAX, 0.0f, label).x;
        const float r = fs * 0.24f;
        const ImVec2 c(std::min(label_end, clip.z) + fs * 0.55f, ty + fs * 0.54f);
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
    return off ? 0 : step;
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
        g_focus = Describe(desc, nullptr, nullptr);
    }
    if (hov) {
        g_hover = Describe(desc, nullptr, nullptr);
    }
    if (g_first.empty()) {
        g_first = Describe(desc, nullptr, nullptr);
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const float r = 8.0f * g_scale, pad = 16.0f * g_scale;
    const bool lit = hov || foc;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), lit ? U32(PanelHover, 0.85f) : U32(Panel, 0.55f), r);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), lit ? U32(Accent) : U32(Sand, 0.22f), r, 0, lit ? 2.0f * g_scale : 1.0f);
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
