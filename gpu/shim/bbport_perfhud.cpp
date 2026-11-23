// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the performance display (bbport_perfhud.h).

#include "bbport_perfhud.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <imgui.h>

#include "bbport_hdr.h"
#include "bbport_menu_rows.h"
#include "bbport_perfmon.h"
#include "bbport_settings.h"
#include "video_core/renderer_vulkan/vk_low_latency.h"

extern "C" int runtime_dev_text_shown(void); // runtime_pad.c: developer text 1 shown, 0 hidden, -1 no developer mode

namespace BbPerfHud {

namespace {

// ---- the look ------------------------------------------------------------------------------------------------------
// One place for the colours and sizes (1080p base, scaled by the display height). The colours are the in-game
// menu's palette (BbMenuStyle, bbport_menu_rows.h): its window brown, more translucent over the game, warm white
// for the numbers, sand for the labels, the logo's orange-red as the one accent. Colours are sRGB as the overlay
// draws them (in HDR the presenter composes the overlay at paper white).
struct Style {
    ImU32 panel = BbMenuStyle::U32(BbMenuStyle::Window, 0.82f);   ///< dark, translucent
    ImU32 border = BbMenuStyle::U32(BbMenuStyle::Sand, 0.35f);    ///< the menu's border
    ImU32 text = BbMenuStyle::U32(BbMenuStyle::TextColor);        ///< warm white
    ImU32 dim = BbMenuStyle::U32(BbMenuStyle::Sand);              ///< labels
    ImU32 accent = BbMenuStyle::U32(BbMenuStyle::Accent);         ///< the menu's accent
    ImU32 alert = BbMenuStyle::U32(BbMenuStyle::Warn);            ///< a fresh compile
    ImU32 dev = IM_COL32(89, 255, 89, 255);      ///< "DEV MODE", green like the game's own developer text
    ImU32 graph_fill = BbMenuStyle::U32(BbMenuStyle::Accent, 0.20f);
    ImU32 guide = BbMenuStyle::U32(BbMenuStyle::TextColor, 0.16f);
    float font = 14.0f;      ///< text size
    float font_big = 28.0f;  ///< the frame rate of the full panel
    float font_small = 12.0f;
    float row = 18.0f;       ///< line height
    float pad = 10.0f;       ///< inside the panel
    float margin = 12.0f;    ///< from the picture's edges
    float rounding = 5.0f;
    float full_width = 312.0f;
    float graph_height = 40.0f;
};

const Style& Theme() {
    static const Style style;
    return style;
}

// ---- the lines -------------------------------------------------------------------------------------------------------
struct Cell {
    char text[72] = "";
    ImU32 color = 0; // 0: the kind's own

    IM_FMTARGS(3) void Set(ImU32 color_, const char* format, ...) {
        color = color_;
        va_list args;
        va_start(args, format);
        std::vsnprintf(text, sizeof(text), format, args);
        va_end(args);
    }
    /// One number, or a dash when the machine gives none (negative).
    void Number(const char* format, float value) {
        if (value < 0.0f) {
            std::snprintf(text, sizeof(text), "\xE2\x80\x94"); // em dash
            color = Theme().dim;
        } else {
            std::snprintf(text, sizeof(text), format, double(value));
        }
    }
};

struct Line {
    enum Kind {
        Head,    ///< the frame rate, large; right: the frame time, under it a marker
        Table,   ///< a label and three right-aligned numbers
        Pair,    ///< a label, its value at the right edge
        Section, ///< a heading in the accent colour with a rule
        Graph,   ///< the frame times
        Note,    ///< one dim line (a device name)
        Text,    ///< one plain line (the compact counter)
    } kind = Text;
    Cell cells[4];
};

struct Panel {
    Line lines[32];
    int count = 0;

    Line& Add(Line::Kind kind) {
        Line& line = lines[std::min(count, int(std::size(lines)) - 1)];
        count = std::min(count + 1, int(std::size(lines)));
        line = {};
        line.kind = kind;
        return line;
    }
};

// ---- the picture's lines: what the game renders, from the launcher's start settings ----------------------------------
/// The size the scene is drawn at. With BB_SCALED_BEFORE_POST=1 the game itself runs at the output size
/// (BB_RENDER_RES = BB_OUTPUT_RES) and BB_SCENE_SIZE holds the render size.
struct Picture {
    std::string render = "1920x1080", output;
    char mode_letter = 0;           ///< Q, B, P; 0: native
    const char* mode = "native";    ///< Quality, Balanced, Performance
    bool before_post = false;       ///< the scaled mode upscales before the game's post effects
    std::string dlss_model = "auto"; ///< the letter BB_DLSS_PRESET asks for, or "auto" (the driver chooses)
};

const Picture& ThePicture() {
    static const Picture picture = [] {
        Picture p;
        const char* scene = std::getenv("BB_SCENE_SIZE");
        p.before_post = scene && scene[0];
        const char* render = p.before_post ? scene : std::getenv("BB_RENDER_RES");
        const char* output = std::getenv("BB_OUTPUT_RES");
        if (render && render[0]) {
            p.render = render;
            if (output && output[0] && std::strcmp(render, output) != 0) {
                p.output = output;
                // The launcher's scales (RENDER_SCALES): output width over render width.
                const float render_w = float(std::atoi(render)), output_w = float(std::atoi(output));
                const float scale = render_w > 0.0f ? output_w / render_w : 1.0f;
                p.mode_letter = scale < 1.6f ? 'Q' : scale < 1.85f ? 'B' : 'P';
                p.mode = scale < 1.6f ? "Quality" : scale < 1.85f ? "Balanced" : "Performance";
            }
        }
        const char* model = std::getenv("BB_DLSS_PRESET");
        if (model && model[0]) {
            p.dlss_model = std::string(1, char(std::toupper(static_cast<unsigned char>(model[0]))));
        }
        return p;
    }();
    return picture;
}

/// The anti-aliasing's name: "DLAA K" (DLSS at the output size), "DLSS auto", "FSR4", "NoAA".
void UpscalerName(char* out, size_t size, int upscaler) {
    const Picture& p = ThePicture();
    const char* name = upscaler == BbSettings::UpscalerFsr3     ? "FSR3"
                       : upscaler == BbSettings::UpscalerFsr4   ? "FSR4"
                       : upscaler == BbSettings::UpscalerFsr411 ? "FSR4.1"
                       : upscaler == BbSettings::UpscalerTaa    ? "TAA"
                       : upscaler == BbSettings::UpscalerXess   ? "XeSS"
                       : upscaler == BbSettings::UpscalerDlss   ? (p.mode_letter ? "DLSS" : "DLAA")
                                                                : "NoAA";
    if (upscaler == BbSettings::UpscalerDlss) {
        std::snprintf(out, size, "%s %s", name, p.dlss_model.c_str());
    } else {
        std::snprintf(out, size, "%s", name);
    }
}

/// Frame generation adds frames right now (none in menus and movies): the pictures shown outnumber the game's.
bool Generating(const BbPerfMon::Stats& s) {
    return BbSettings::Get().frame_gen != BbSettings::FrameGenOff && s.shown_fps > s.fps * 1.2f;
}
int Multiplier() {
    const auto& v = BbSettings::Get();
    return v.frame_gen == BbSettings::FrameGenDlss ? v.frame_gen_multiplier.load() : 2;
}

// ---- what each mode shows -------------------------------------------------------------------------------------------
/// The compact counter: "144 FPS  6.9 ms  DEV MODE" and "DLSS K 2288x960 Q  FG 2x 240  Reflex".
void BuildFps(Panel& panel, const BbPerfMon::Stats& s) {
    const Style& style = Theme();
    const auto& v = BbSettings::Get();
    Line& top = panel.Add(Line::Text);
    top.cells[0].Set(style.text, "%.0f FPS  %.1f ms", double(s.fps), double(s.frame_ms_avg));
    if (runtime_dev_text_shown() == 0) {
        top.cells[1].Set(style.dev, "DEV MODE");
    }
    const Picture& p = ThePicture();
    char upscaler[24];
    UpscalerName(upscaler, sizeof(upscaler), v.upscaler);
    char text[72];
    int n = std::snprintf(text, sizeof(text), "%s %s", upscaler, p.render.c_str());
    if (p.mode_letter) {
        n += std::snprintf(text + n, sizeof(text) - n, " %c%s", p.mode_letter, p.before_post ? " pre" : "");
    }
    if (Generating(s)) {
        n += std::snprintf(text + n, sizeof(text) - n, "  FG %dx %.0f", Multiplier(), double(s.shown_fps));
    }
    if (const char* latency = Vulkan::LowLatency::Name()) {
        std::snprintf(text + n, sizeof(text) - n, "  %s", latency);
    }
    panel.Add(Line::Text).cells[0].Set(style.dim, "%s", text);
}

void BuildFull(Panel& panel, const BbPerfMon::Stats& s) {
    const Style& style = Theme();
    const auto& v = BbSettings::Get();
    const auto gb = [](float mb) { return mb < 0.0f ? -1.0f : mb / 1024.0f; };

    // the frames: the rate over the last second, the lows over the last ten, the frame times
    Line& head = panel.Add(Line::Head);
    head.cells[0].Set(style.text, "%.0f", double(s.fps));
    head.cells[1].Set(style.accent, "FPS");
    head.cells[2].Set(style.text, "%.1f ms", double(s.frame_ms_avg));
    if (runtime_dev_text_shown() == 0) {
        head.cells[3].Set(style.dev, "DEV MODE");
    }
    Line& lows = panel.Add(Line::Table);
    lows.cells[0].Set(style.dim, "Lows");
    lows.cells[1].Number("1%%  %.0f", s.low1_fps);
    lows.cells[2].Number("0.1%%  %.0f", s.low01_fps);
    lows.cells[3].Set(style.text, "max %.1f ms", double(s.frame_ms_max));
    panel.Add(Line::Graph);

    // the machine
    Line& gpu = panel.Add(Line::Table);
    gpu.cells[0].Set(style.accent, "GPU");
    gpu.cells[1].Number("%.0f %%", s.gpu_pct);
    gpu.cells[2].Number("%.0f \xC2\xB0""C", s.gpu_temp_c);
    gpu.cells[3].Number("%.0f W", s.gpu_power_w);
    Line& vram = panel.Add(Line::Table);
    vram.cells[0].Set(style.accent, "VRAM");
    vram.cells[1].Number("%.1f GB", gb(s.vram_used_mb));
    vram.cells[2].Number("of %.1f GB", gb(s.vram_total_mb));
    vram.cells[3].Number("game %.1f GB", gb(s.vram_game_mb));
    Line& cpu = panel.Add(Line::Table);
    cpu.cells[0].Set(style.accent, "CPU");
    cpu.cells[1].Number("%.0f %%", s.cpu_total_pct);
    cpu.cells[2].Number("%.0f \xC2\xB0""C", s.cpu_temp_c);
    cpu.cells[3].Number("game %.0f %%", s.cpu_game_pct);
    Line& ram = panel.Add(Line::Table);
    ram.cells[0].Set(style.accent, "RAM");
    ram.cells[1].Number("%.1f GB", gb(s.ram_used_mb));
    ram.cells[2].Number("of %.1f GB", gb(s.ram_total_mb));
    ram.cells[3].Number("game %.1f GB", gb(s.ram_game_mb));

    // the engine, per game frame and as shares of the time (the last half second)
    panel.Add(Line::Section).cells[0].Set(style.accent, "ENGINE");
    Line& gpu_time = panel.Add(Line::Pair);
    gpu_time.cells[0].Set(style.dim, "GPU time");
    if (s.gpu_ms < 0.0f) {
        gpu_time.cells[1].Number("", -1.0f);
    } else {
        gpu_time.cells[1].Set(style.text, "%.2f ms  \xC2\xB7  busy %.0f %%", double(s.gpu_ms), double(s.gpu_busy_pct));
    }
    Line& stages = panel.Add(Line::Pair);
    stages.cells[0].Set(style.dim, "Draw threads");
    if (s.stage_a_wait_pct < 0.0f) {
        stages.cells[1].Number("", -1.0f);
    } else {
        stages.cells[1].Set(style.text, "A waits %.0f %%  \xC2\xB7  B busy %.0f %%", double(s.stage_a_wait_pct),
                            double(s.stage_b_busy_pct));
    }
    Line& compiles = panel.Add(Line::Pair);
    compiles.cells[0].Set(style.dim, "Compiles in play");
    compiles.cells[1].Set(s.compile_fresh ? style.alert : style.text, "%u (%.0f ms)  \xC2\xB7  10 s: %u", s.compiles_play,
                          double(s.compiles_play_ms), s.compiles_10s);
    Line& workers = panel.Add(Line::Pair);
    workers.cells[0].Set(style.dim, "Background compiles");
    workers.cells[1].Set(style.text, "%u", s.compiles_workers);
    Line& pipeline = panel.Add(Line::Pair);
    pipeline.cells[0].Set(style.dim, "Pipeline wait");
    pipeline.cells[1].Number("%.2f ms", s.compile_ms);
    if (s.compile_ms >= 0.05f) {
        pipeline.cells[1].color = style.alert;
    }
    Line& limiter = panel.Add(Line::Pair);
    limiter.cells[0].Set(style.dim, "Limiter wait");
    limiter.cells[1].Number("%.2f ms", s.limiter_ms);

    // the picture
    panel.Add(Line::Section).cells[0].Set(style.accent, "PICTURE");
    const Picture& p = ThePicture();
    char upscaler[24];
    UpscalerName(upscaler, sizeof(upscaler), v.upscaler);
    Line& aa = panel.Add(Line::Pair);
    aa.cells[0].Set(style.dim, "Upscaler");
    aa.cells[1].Set(style.text, "%s  \xC2\xB7  %s%s", upscaler, p.mode, p.before_post ? " (before post)" : "");
    Line& render = panel.Add(Line::Pair);
    render.cells[0].Set(style.dim, "Render size");
    if (p.output.empty()) {
        render.cells[1].Set(style.text, "%s", p.render.c_str());
    } else {
        render.cells[1].Set(style.text, "%s \xE2\x86\x92 %s", p.render.c_str(), p.output.c_str());
    }
    Line& frame_gen = panel.Add(Line::Pair);
    frame_gen.cells[0].Set(style.dim, "Frame generation");
    if (v.frame_gen == BbSettings::FrameGenOff) {
        frame_gen.cells[1].Set(style.dim, "off");
    } else if (Generating(s)) {
        frame_gen.cells[1].Set(style.text, "%s %dx  \xC2\xB7  %.0f shown", BbSettings::FrameGenName(v.frame_gen),
                               Multiplier(), double(s.shown_fps));
    } else {
        // none in menus and movies, or the provider cannot run
        frame_gen.cells[1].Set(style.dim, "%s %dx  \xC2\xB7  idle", BbSettings::FrameGenName(v.frame_gen), Multiplier());
    }
    Line& present = panel.Add(Line::Pair);
    present.cells[0].Set(style.dim, "Present");
    const char* latency = Vulkan::LowLatency::Name();
    if (!s.present_mode) {
        present.cells[1].Number("", -1.0f);
    } else if (latency) {
        present.cells[1].Set(style.text, "%s  \xC2\xB7  %s", s.present_mode, latency);
    } else {
        present.cells[1].Set(style.text, "%s", s.present_mode);
    }
    Line& hdr = panel.Add(Line::Pair);
    hdr.cells[0].Set(style.dim, "HDR");
    if (BbHdr::Output()) {
        hdr.cells[1].Set(style.text, "on%s  \xC2\xB7  %.0f / %.0f nits", BbHdr::Scene() ? " (scene)" : "",
                         double(BbHdr::PaperWhite()), double(BbHdr::PeakNits()));
    } else {
        hdr.cells[1].Set(style.dim, "off");
    }

    // the devices
    if (s.gpu_name[0]) {
        Line& name = panel.Add(Line::Note);
        if (s.gpu_clock_mhz >= 0.0f) {
            name.cells[0].Set(style.dim, "%.50s  \xC2\xB7  %.0f MHz", s.gpu_name, double(s.gpu_clock_mhz));
        } else {
            name.cells[0].Set(style.dim, "%.64s", s.gpu_name);
        }
    }
    if (s.cpu_name[0]) {
        panel.Add(Line::Note).cells[0].Set(style.dim, "%.64s", s.cpu_name);
    }
}

// ---- drawing ---------------------------------------------------------------------------------------------------------
struct Canvas {
    ImDrawList* list;
    ImFont* font;
    float scale;

    float Width(const char* text, float size) const {
        return font->CalcTextSizeA(size * scale, FLT_MAX, 0.0f, text).x;
    }
    /// `align`: 0 the text starts at x, 1 it ends there.
    void Text(float x, float y, int align, ImU32 color, const char* text, float size) const {
        if (!text[0]) {
            return;
        }
        if (align) {
            x -= Width(text, size);
        }
        list->AddText(font, size * scale, ImVec2(x, y), color, text);
    }
};

float LineHeight(const Line& line, const Style& style) {
    switch (line.kind) {
    case Line::Head:
        return style.font_big + 6.0f;
    case Line::Graph:
        return style.graph_height + 8.0f;
    case Line::Section:
        return style.row + 6.0f;
    default:
        return style.row;
    }
}

/// The game's frame times, oldest left: at least 33 ms high, so a steady 60 or 120 sits low and a hitch stands
/// out; a guide at 16.7 ms.
void DrawGraph(const Canvas& c, const Style& style, const BbPerfMon::Stats& s, ImVec2 min, ImVec2 max) {
    float top = 33.3f;
    int first = 0;
    while (first < BbPerfMon::GraphFrames && s.frame_ms[first] <= 0.0f) {
        ++first;
    }
    for (int i = first; i < BbPerfMon::GraphFrames; ++i) {
        top = std::max(top, s.frame_ms[i]);
    }
    const float width = max.x - min.x, height = max.y - min.y;
    c.list->AddRectFilled(min, max, IM_COL32(0, 0, 0, 70), 2.0f * c.scale);
    const float guide = max.y - height * (16.7f / top);
    c.list->AddLine(ImVec2(min.x, guide), ImVec2(max.x, guide), style.guide, 1.0f);
    const int n = BbPerfMon::GraphFrames - first;
    if (n < 2) {
        return;
    }
    ImVec2 points[BbPerfMon::GraphFrames];
    for (int i = 0; i < n; ++i) {
        const float x = min.x + width * float(first + i) / float(BbPerfMon::GraphFrames - 1);
        const float y = max.y - (height - 2.0f) * std::min(s.frame_ms[first + i] / top, 1.0f) - 1.0f;
        points[i] = ImVec2(x, y);
        if (i) { // the area under the line, one quad per step
            c.list->AddQuadFilled(points[i - 1], points[i], ImVec2(points[i].x, max.y),
                                  ImVec2(points[i - 1].x, max.y), style.graph_fill);
        }
    }
    c.list->AddPolyline(points, n, style.accent, ImDrawFlags_None, std::max(1.0f, c.scale));
    char label[16];
    std::snprintf(label, sizeof(label), "%.0f ms", double(top));
    c.Text(max.x - 3.0f * c.scale, min.y + 1.0f * c.scale, 1, style.dim, label, style.font_small * 0.9f);
}

void DrawPanel(const Panel& panel, const BbPerfMon::Stats& s, bool full, float scale) {
    const Style& style = Theme();
    Canvas c{ImGui::GetBackgroundDrawList(), ImGui::GetFont(), scale};
    const float pad = style.pad * scale;

    // the size: the full panel's width is fixed (the numbers do not move it), the counter's follows its text
    float inner = style.full_width * scale, height = 0.0f;
    if (!full) {
        inner = 0.0f;
        for (int i = 0; i < panel.count; ++i) {
            const Line& line = panel.lines[i];
            float width = c.Width(line.cells[0].text, style.font);
            if (line.cells[1].text[0]) {
                width += c.Width("  ", style.font) + c.Width(line.cells[1].text, style.font);
            }
            inner = std::max(inner, width);
        }
        inner = std::max(inner, 150.0f * scale);
    }
    for (int i = 0; i < panel.count; ++i) {
        height += LineHeight(panel.lines[i], style) * scale;
    }
    const ImVec2 size(inner + 2.0f * pad, height + 2.0f * pad - 2.0f * scale);

    // the corner of the whole picture (any aspect ratio: ultrawide keeps it at the screen's edge)
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const int corner = BbSettings::Get().perf_corner.load(std::memory_order_relaxed);
    const float margin = style.margin * scale;
    const bool right = corner == BbSettings::PerfTopRight || corner == BbSettings::PerfBottomRight;
    const bool bottom = corner == BbSettings::PerfBottomLeft || corner == BbSettings::PerfBottomRight;
    const ImVec2 min(right ? viewport->WorkPos.x + viewport->WorkSize.x - margin - size.x : viewport->WorkPos.x + margin,
                     bottom ? viewport->WorkPos.y + viewport->WorkSize.y - margin - size.y
                            : viewport->WorkPos.y + margin);
    const ImVec2 max(min.x + size.x, min.y + size.y);
    c.list->AddRectFilled(min, max, style.panel, style.rounding * scale);
    c.list->AddRect(min, max, style.border, style.rounding * scale, ImDrawFlags_None, 1.0f);
    c.list->PushClipRect(ImVec2(min.x + pad * 0.5f, min.y), ImVec2(max.x - pad * 0.5f, max.y), true);

    const float left = min.x + pad, right_edge = max.x - pad;
    const float text_top = (style.row - style.font) * 0.5f * scale; // the text inside its line
    float y = min.y + pad - 1.0f * scale;
    for (int i = 0; i < panel.count; ++i) {
        const Line& line = panel.lines[i];
        const Cell* cell = line.cells;
        const float line_height = LineHeight(line, style) * scale;
        switch (line.kind) {
        case Line::Head: {
            c.Text(left, y - 3.0f * scale, 0, cell[0].color, cell[0].text, style.font_big);
            const float number = c.Width(cell[0].text, style.font_big);
            c.Text(left + number + 5.0f * scale, y + (style.font_big - style.font) * scale - 5.0f * scale, 0,
                   cell[1].color, cell[1].text, style.font);
            c.Text(right_edge, y, 1, cell[2].color, cell[2].text, style.font);
            c.Text(right_edge, y + style.font * scale + 1.0f * scale, 1, cell[3].color, cell[3].text,
                   style.font_small);
            break;
        }
        case Line::Table: {
            // the label, then three columns that end at 40%, 68% and 100% of the width
            static constexpr float Ends[3] = {0.40f, 0.68f, 1.0f};
            c.Text(left, y + text_top, 0, cell[0].color, cell[0].text, style.font);
            for (int k = 0; k < 3; ++k) {
                c.Text(left + inner * Ends[k], y + text_top, 1, cell[k + 1].color ? cell[k + 1].color : style.text,
                       cell[k + 1].text, style.font);
            }
            break;
        }
        case Line::Pair:
            c.Text(left, y + text_top, 0, cell[0].color, cell[0].text, style.font);
            c.Text(right_edge, y + text_top, 1, cell[1].color ? cell[1].color : style.text, cell[1].text, style.font);
            break;
        case Line::Section: {
            const float text_y = y + 7.0f * scale;
            c.Text(left, text_y, 0, cell[0].color, cell[0].text, style.font_small);
            const float rule_y = text_y + style.font_small * scale * 0.55f;
            c.list->AddLine(ImVec2(left + c.Width(cell[0].text, style.font_small) + 6.0f * scale, rule_y),
                            ImVec2(right_edge, rule_y), style.border, 1.0f);
            break;
        }
        case Line::Graph:
            DrawGraph(c, style, s, ImVec2(left, y + 4.0f * scale), ImVec2(right_edge, y + line_height - 4.0f * scale));
            break;
        case Line::Note:
            c.Text(left, y + text_top, 0, cell[0].color, cell[0].text, style.font_small);
            break;
        case Line::Text: {
            c.Text(left, y + text_top, 0, cell[0].color, cell[0].text, style.font);
            if (cell[1].text[0]) {
                c.Text(left + c.Width(cell[0].text, style.font) + c.Width("  ", style.font), y + text_top, 0,
                       cell[1].color, cell[1].text, style.font);
            }
            break;
        }
        }
        y += line_height;
    }
    c.list->PopClipRect();
}

} // namespace

bool Shown() {
    return BbSettings::PerfDisplayMode() != BbSettings::PerfOff;
}

void Draw(float scale) {
    // The mode the numbers are kept for (BbPerfMon::Present applies the setting on this thread, before the draw).
    const BbPerfMon::Mode mode = BbPerfMon::Current();
    if (mode == BbPerfMon::Off) {
        return;
    }
    static BbPerfMon::Stats stats; // the present thread's
    BbPerfMon::Snapshot(stats);
    Panel panel;
    if (mode == BbPerfMon::Full) {
        BuildFull(panel, stats);
    } else {
        BuildFps(panel, stats);
    }
    DrawPanel(panel, stats, mode == BbPerfMon::Full, scale);
}

} // namespace BbPerfHud
