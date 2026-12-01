// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the performance display (bbport_perfhud.h).

#include "bbport_perfhud.h"
#include "bbport_benchmark.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <imgui.h>

#include "bbport_hdr.h"
#include "bbport_i18n.h"
#include "bbport_live.h"
#include "bbport_menu_rows.h"
#include "bbport_perfmon.h"
#include "bbport_settings.h"
#include "video_core/renderer_vulkan/vk_low_latency.h"

extern "C" int runtime_dev_text_shown(void); // runtime_pad.c: developer text 1 shown, 0 hidden, -1 no developer mode

namespace BbPerfHud {

namespace {

using BbI18n::T;

// ---- the look ------------------------------------------------------------------------------------------------------
// One place for the colours and sizes (1080p base, scaled by the display height). The colours are always those of
// the menu's Classic style (BbMenuStyle::ClassicPalette: the save list's colours), whatever Menu style the menu
// itself has: its dark window, more translucent over the game, white for the numbers, grey for the labels, gold as
// the one accent. Colours are sRGB as the overlay draws them (in HDR the presenter composes the overlay at its own
// white).
struct Style {
    BbMenuStyle::ClassicColours classic = BbMenuStyle::ClassicPalette();
    ImU32 border = BbMenuStyle::U32(classic.sand, 0.35f);    ///< the menu's border
    ImU32 text = BbMenuStyle::U32(classic.text);             ///< white
    ImU32 dim = BbMenuStyle::U32(classic.sand);              ///< labels
    ImU32 accent = BbMenuStyle::U32(classic.accent);         ///< the menu's accent
    ImU32 alert = BbMenuStyle::U32(classic.warn);            ///< a fresh compile
    ImU32 dev = IM_COL32(89, 255, 89, 255);      ///< "DEV MODE", green like the game's own developer text
    ImU32 graph_fill = BbMenuStyle::U32(classic.accent, 0.28f);
    ImU32 guide = BbMenuStyle::U32(classic.sand, 0.75f);     ///< the target frame time
    float font = 15.0f;      ///< text size
    float font_big = 30.0f;  ///< the frame rate of the full panel
    float font_small = 12.5f;
    float row = 19.0f;       ///< line height
    float pad = 10.0f;       ///< inside the panel
    float margin = 12.0f;    ///< from the picture's edges
    float rounding = 5.0f;
    float full_width = 336.0f;
    float graph_height = 54.0f;
};

/// The look of this draw (Draw sets it first; the present thread's).
Style g_style;

const Style& Theme() {
    return g_style;
}

/// The look's colours and sizes (BbSettings::PerfLook). Classic: the card, as the struct has it. Uncharted and
/// Minimal: nothing behind the numbers, which are white (or a warm sepia, as ink on parchment seen against the
/// picture), the labels the same colour, dimmer; no fill under the graph's line.
Style MakeStyle(const BbPerfMon::Config& config) {
    Style style;
    if (config.look == BbSettings::PerfLookClassic) {
        return style;
    }
    const ImVec4 ink = config.look == BbSettings::PerfLookUncharted && config.sepia ? ImVec4(0.98f, 0.90f, 0.74f, 1.0f)
                                                                                    : ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    style.text = BbMenuStyle::U32(ink);
    style.dim = BbMenuStyle::U32(ink, 0.90f);
    style.accent = BbMenuStyle::U32(ink);
    style.border = BbMenuStyle::U32(ink, 0.40f);
    style.guide = BbMenuStyle::U32(ink, 0.60f);
    style.graph_fill = 0;
    if (config.look == BbSettings::PerfLookMinimal) {
        style.font = 13.0f;
        style.row = 16.0f;
        style.pad = 4.0f;
    }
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
        Bar,     ///< a progress bar (`value` 0..1; the benchmark)
    } kind = Text;
    Cell cells[4];
    float value = 0.0f;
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
    const char* mode = N_("native"); ///< Quality, Balanced, Performance (English; translated when shown)
    bool before_post = false;       ///< the scaled mode upscales before the game's post effects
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
                p.mode = scale < 1.6f ? N_("Quality") : scale < 1.85f ? N_("Balanced") : N_("Performance");
            }
        }
        return p;
    }();
    return picture;
}

/// The game's output (the window, or the fullscreen resolution) and, after an arrow, the screen it is scaled to when
/// that is larger (a fullscreen resolution below the screen's): "2560x1080 -> 3440x1440". Live after a resize or
/// Alt+Enter; the launcher's output size until the first picture.
/// Supersampled (the launcher's Supersampled render resolutions): the upscaler's output is larger than the game's
/// window, which then shows it scaled down. The output size alone (the window) hid the upscaled size.
bool Supersampled(const BbPerfMon::Stats& s) {
    const Picture& p = ThePicture();
    return !p.output.empty() && s.output_width && std::atoi(p.output.c_str()) > int(s.output_width);
}

/// The anti-aliasing line's mode: Quality / Balanced / Performance / native, or supersampled.
const char* ModeText(const BbPerfMon::Stats& s) {
    return Supersampled(s) ? T("supersampled") : T(ThePicture().mode);
}

std::string OutputSize(const BbPerfMon::Stats& s) {
    const Picture& p = ThePicture();
    if (!s.output_width || !s.output_height) {
        return p.output.empty() ? p.render : p.output;
    }
    if (Supersampled(s)) {
        return p.output + " \xE2\x86\x92 " + std::to_string(s.output_width) + "x" + std::to_string(s.output_height);
    }
    std::string out = std::to_string(s.output_width) + "x" + std::to_string(s.output_height);
    if (s.screen_width && s.screen_height && (s.screen_width != s.output_width || s.screen_height != s.output_height)) {
        out += " → " + std::to_string(s.screen_width) + "x" + std::to_string(s.screen_height);
    }
    return out;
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
        // the model in use (the menu's DLSS model, live): NGX's render preset number as its letter (11 = K)
        const unsigned model = BbLive::Render().dlss_model;
        const char letter[2] = {model >= 1 && model <= 26 ? char('A' + model - 1) : '\0', '\0'};
        std::snprintf(out, size, "%s %s", name, letter[0] ? letter : "auto");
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
    // (a string: the render size is any text BB_RENDER_RES gives, a fixed buffer would overflow on a long one)
    std::string text = std::string(upscaler) + " " + p.render;
    if (p.mode_letter) {
        text += std::string(" ") + p.mode_letter + (p.before_post ? " pre" : "");
    }
    if (Generating(s)) {
        char fg[48];
        std::snprintf(fg, sizeof(fg), "  FG %dx %.0f", Multiplier(), double(s.shown_fps));
        text += fg;
    }
    if (const char* latency = Vulkan::LowLatency::Name()) {
        text += std::string("  ") + latency;
    }
    panel.Add(Line::Text).cells[0].Set(style.dim, "%s", text.c_str());
}

/// The full panel: the frame rate, then the parts the settings show (BbSettings::PerfShow), in a fixed order.
void BuildFull(Panel& panel, const BbPerfMon::Stats& s, const BbPerfMon::Config& config) {
    const Style& style = Theme();
    const auto& v = BbSettings::Get();
    const auto gb = [](float mb) { return mb < 0.0f ? -1.0f : mb / 1024.0f; };
    const auto shown = [&](unsigned part) { return (config.show & part) != 0; };
    const bool sensors = shown(BbSettings::PerfShowSensors);

    // the frames: the rate over the last second, the lows over the last ten, the frame times
    Line& head = panel.Add(Line::Head);
    head.cells[0].Set(style.text, "%.0f", double(s.fps));
    head.cells[1].Set(style.accent, "FPS");
    head.cells[2].Set(style.text, "%.1f ms", double(s.frame_ms_avg));
    if (runtime_dev_text_shown() == 0) {
        head.cells[3].Set(style.dev, "DEV MODE");
    }
    if (shown(BbSettings::PerfShowLows)) {
        Line& lows = panel.Add(Line::Table);
        lows.cells[0].Set(style.dim, "%s", T("Lows"));
        lows.cells[1].Number("1%%  %.0f", s.low1_fps);
        lows.cells[2].Number("0.1%%  %.0f", s.low01_fps);
        lows.cells[3].Set(style.text, T("max %.1f ms"), double(s.frame_ms_max));
    }
    if (shown(BbSettings::PerfShowGraph)) {
        panel.Add(Line::Graph);
    }

    // the machine (a number that is not shown stays empty: nothing measures it)
    if (shown(BbSettings::PerfShowGpu)) {
        Line& gpu = panel.Add(Line::Table);
        gpu.cells[0].Set(style.accent, "GPU");
        gpu.cells[1].Number("%.0f %%", s.gpu_pct);
        if (sensors) {
            gpu.cells[2].Number("%.0f \xC2\xB0""C", s.gpu_temp_c);
            gpu.cells[3].Number("%.0f W", s.gpu_power_w);
        }
    }
    if (shown(BbSettings::PerfShowVram)) {
        Line& vram = panel.Add(Line::Table);
        vram.cells[0].Set(style.accent, "VRAM");
        vram.cells[1].Number("%.1f GB", gb(s.vram_used_mb));
        vram.cells[2].Number(T("of %.1f GB"), gb(s.vram_total_mb));
        vram.cells[3].Number(T("game %.1f GB"), gb(s.vram_game_mb));
        if (s.vram_simulated) {
            vram.cells[0].Set(style.accent, "VRAM (sim)");
        }
        // feature/low-vram: the texture cache's evictions, images made again after one, and stalls (a create or
        // upload of 2 ms or more), per second
        Line& textures = panel.Add(Line::Table);
        textures.cells[0].Set(style.dim, "%s", T("Textures"));
        textures.cells[1].Number(T("evict %.0f/s"), s.tex_evicted_s);
        textures.cells[2].Number(T("again %.0f/s"), s.tex_remade_s);
        textures.cells[3].Number(T("stalls %.1f/s"), s.tex_stalls_s);
        if (s.tex_stalls_s > 0.0f) {
            textures.cells[3].color = style.alert;
        }
    }
    if (shown(BbSettings::PerfShowCpu)) {
        Line& cpu = panel.Add(Line::Table);
        cpu.cells[0].Set(style.accent, "CPU");
        cpu.cells[1].Number("%.0f %%", s.cpu_total_pct);
        if (sensors) {
            cpu.cells[2].Number("%.0f \xC2\xB0""C", s.cpu_temp_c);
        }
        cpu.cells[3].Number(T("game %.0f %%"), s.cpu_game_pct);
    }
    if (shown(BbSettings::PerfShowRam)) {
        Line& ram = panel.Add(Line::Table);
        ram.cells[0].Set(style.accent, "RAM");
        ram.cells[1].Number("%.1f GB", gb(s.ram_used_mb));
        ram.cells[2].Number(T("of %.1f GB"), gb(s.ram_total_mb));
        ram.cells[3].Number(T("game %.1f GB"), gb(s.ram_game_mb));
    }

    // the engine, per game frame and as shares of the time (the last half second): plain names for players (in the
    // menu's language), the engine's own in developer mode
    if (shown(BbSettings::PerfShowEngine)) {
        const bool dev = runtime_dev_text_shown() >= 0;
        panel.Add(Line::Section).cells[0].Set(style.accent, "%s", T("ENGINE"));
        Line& gpu_time = panel.Add(Line::Pair);
        gpu_time.cells[0].Set(style.dim, "%s", dev ? "GPU time" : T("GPU work per frame"));
        if (s.gpu_ms < 0.0f) {
            gpu_time.cells[1].Number("", -1.0f);
        } else {
            gpu_time.cells[1].Set(style.text, T("%.2f ms  \xC2\xB7  busy %.0f %%"), double(s.gpu_ms),
                                  double(s.gpu_busy_pct));
        }
        Line& stages = panel.Add(Line::Pair);
        stages.cells[0].Set(style.dim, "%s", dev ? "Draw threads" : T("GPU feed busy"));
        if (s.stage_a_wait_pct < 0.0f) {
            stages.cells[1].Number("", -1.0f);
        } else if (dev) {
            stages.cells[1].Set(style.text, "A waits %.0f %%  \xC2\xB7  B busy %.0f %%", double(s.stage_a_wait_pct),
                                double(s.stage_b_busy_pct));
        } else {
            // (the thread that hands the draws to the graphics card: near 100 % it is what limits the frame rate)
            stages.cells[1].Set(style.text, "%.0f %%", double(s.stage_b_busy_pct));
        }
        Line& compiles = panel.Add(Line::Pair);
        compiles.cells[0].Set(style.dim, "%s", dev ? "Compiles in play" : T("Shaders built while playing"));
        compiles.cells[1].Set(s.compile_fresh ? style.alert : style.text, "%u (%.0f ms)  \xC2\xB7  10 s: %u",
                              s.compiles_play, double(s.compiles_play_ms), s.compiles_10s);
        Line& workers = panel.Add(Line::Pair);
        workers.cells[0].Set(style.dim, "%s", dev ? "Background compiles" : T("Shaders built in the background"));
        workers.cells[1].Set(style.text, "%u", s.compiles_workers);
        Line& pipeline = panel.Add(Line::Pair);
        pipeline.cells[0].Set(style.dim, "%s", dev ? "Pipeline wait" : T("Waiting for shaders"));
        pipeline.cells[1].Number("%.2f ms", s.compile_ms);
        if (s.compile_ms >= 0.05f) {
            pipeline.cells[1].color = style.alert;
        }
        Line& limiter = panel.Add(Line::Pair);
        limiter.cells[0].Set(style.dim, "%s", dev ? "Limiter wait" : T("Frame limit wait"));
        limiter.cells[1].Number("%.2f ms", s.limiter_ms);
    }

    // the picture
    if (shown(BbSettings::PerfShowPicture)) {
        const bool dev = runtime_dev_text_shown() >= 0;
        panel.Add(Line::Section).cells[0].Set(style.accent, "%s", T("PICTURE"));
        const Picture& p = ThePicture();
        char upscaler[24];
        UpscalerName(upscaler, sizeof(upscaler), v.upscaler);
        Line& aa = panel.Add(Line::Pair);
        aa.cells[0].Set(style.dim, "%s", dev ? "Upscaler" : T("Anti-aliasing"));
        aa.cells[1].Set(style.text, "%s  \xC2\xB7  %s%s", upscaler, ModeText(s), p.before_post ? " (before post)" : "");
        Line& render = panel.Add(Line::Pair);
        render.cells[0].Set(style.dim, "%s", T("Render size"));
        render.cells[1].Set(style.text, "%s", p.render.c_str());
        Line& output = panel.Add(Line::Pair);
        output.cells[0].Set(style.dim, "%s", T("Output size"));
        output.cells[1].Set(style.text, "%s", OutputSize(s).c_str());
        Line& frame_gen = panel.Add(Line::Pair);
        frame_gen.cells[0].Set(style.dim, "%s", T("Frame generation"));
        if (v.frame_gen == BbSettings::FrameGenOff) {
            frame_gen.cells[1].Set(style.dim, "%s", T("off"));
        } else if (Generating(s)) {
            frame_gen.cells[1].Set(style.text, T("%s %dx  \xC2\xB7  %.0f shown"), BbSettings::FrameGenName(v.frame_gen),
                                   Multiplier(), double(s.shown_fps));
        } else {
            // none in menus and movies, or the provider cannot run
            frame_gen.cells[1].Set(style.dim, T("%s %dx  \xC2\xB7  idle"), BbSettings::FrameGenName(v.frame_gen),
                                   Multiplier());
        }
        Line& present = panel.Add(Line::Pair);
        present.cells[0].Set(style.dim, "%s", dev ? "Present" : T("Presentation"));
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
            hdr.cells[1].Set(style.text, "%s%s  \xC2\xB7  %.0f / %.0f nits", T("on"), BbHdr::Scene() ? " (scene)" : "",
                             double(BbHdr::PaperWhite()), double(BbHdr::PeakNits()));
        } else {
            hdr.cells[1].Set(style.dim, "%s", T("off"));
        }
    }

    // the devices (the card's clock beside its name, with the sensors)
    if (shown(BbSettings::PerfShowHardware)) {
        if (s.gpu_name[0]) {
            Line& name = panel.Add(Line::Note);
            if (sensors && s.gpu_clock_mhz >= 0.0f) {
                name.cells[0].Set(style.dim, "%.50s  \xC2\xB7  %.0f MHz", s.gpu_name, double(s.gpu_clock_mhz));
            } else {
                name.cells[0].Set(style.dim, "%.64s", s.gpu_name);
            }
        }
        if (s.cpu_name[0]) {
            panel.Add(Line::Note).cells[0].Set(style.dim, "%.64s", s.cpu_name);
        }
    }
}

// ---- drawing ---------------------------------------------------------------------------------------------------------
struct Canvas {
    ImDrawList* list;
    ImFont* font;
    float scale;
    ImU32 shadow; ///< under every text (0: none): the numbers stay readable over the picture with a faint background
    /// How the shadow is drawn: one copy down and right; Soft (the Uncharted look, as the game's HUD), a faint
    /// outline of one pixel and a blurred shadow two pixels down and right; Outline (the Minimal look), a dark
    /// outline two pixels thick at 1440 lines, growing with the display's size. Both stay readable on a bright scene.
    enum Effect { Drop, Soft, Outline } effect = Drop;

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
        if (shadow) {
            const float offset = std::max(1.0f, scale);
            static constexpr float Around[8][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1},
                                                   {-0.7f, -0.7f}, {0.7f, -0.7f}, {-0.7f, 0.7f}, {0.7f, 0.7f}};
            const auto faded = [&](int divisor) {
                return (shadow & ~IM_COL32_A_MASK) | (((shadow >> IM_COL32_A_SHIFT) & 0xFF) / divisor) << IM_COL32_A_SHIFT;
            };
            if (effect == Outline) {
                const float thick = std::max(1.0f, 1.5f * scale); // (2 px at 1440 lines and size 100 %)
                for (const float radius : {thick, thick * 0.5f}) {
                    for (const auto& d : Around) {
                        list->AddText(font, size * scale, ImVec2(x + d[0] * radius, y + d[1] * radius), shadow, text);
                    }
                }
            } else if (effect == Soft) {
                for (const auto& d : Around) { // the faint outline
                    list->AddText(font, size * scale, ImVec2(x + d[0], y + d[1]), faded(3), text);
                }
                const float far = 2.0f * offset; // the shadow, blurred: five copies around its place
                list->AddText(font, size * scale, ImVec2(x + far, y + far), faded(2), text);
                for (int k = 0; k < 4; ++k) {
                    list->AddText(font, size * scale, ImVec2(x + far + Around[k][0] * offset, y + far + Around[k][1] * offset),
                                  faded(5), text);
                }
            } else {
                list->AddText(font, size * scale, ImVec2(x + offset, y + offset), shadow, text);
            }
        }
        list->AddText(font, size * scale, ImVec2(x, y), color, text);
    }
};

float LineHeight(const Line& line, const Style& style, const BbPerfMon::Config& config) {
    switch (line.kind) {
    case Line::Head:
        return style.font_big + 6.0f;
    case Line::Graph:
        return style.graph_height * config.graph_height + 8.0f;
    case Line::Section:
        return style.row + 6.0f;
    case Line::Bar:
        return style.row * 0.6f;
    default:
        return style.row;
    }
}

/// The frame time the game aims at, in ms (0: none, the frame rate is not limited): the Frame rate, or the Frame rate
/// limit below it (frame generation counted, BbLive::GameFrameLimit).
float TargetFrameMs() {
    static const unsigned hz = [] {
        const char* env = std::getenv("BB_VBLANK_HZ");
        return env && env[0] ? unsigned(std::max(0, std::atoi(env))) : 60u;
    }();
    const unsigned limit = BbLive::GameFrameLimit(hz ? hz : ~0u, hz);
    return limit ? 1000.0f / float(limit) : 0.0f;
}

/// The game's last `frames` frame times (Config::graph_frames), oldest left, on a scale that follows them: the top is a little above the slowest frame
/// shown and above the target frame time, never under 4 ms; it rises at once and comes down slowly, so the line does
/// not jump. A dashed guide with its number at the target frame time; the top's number in the corner.
void DrawGraph(const Canvas& c, const Style& style, const BbPerfMon::Stats& s, int frames, float backing, ImVec2 min,
               ImVec2 max) {
    frames = std::clamp(frames, 2, BbPerfMon::GraphFrames);
    int first = 0;
    while (first < frames && s.frame_ms[first] <= 0.0f) {
        ++first;
    }
    float slowest = 0.0f;
    for (int i = first; i < frames; ++i) {
        slowest = std::max(slowest, s.frame_ms[i]);
    }
    const float target = TargetFrameMs();
    const float wanted = std::max({slowest * 1.15f, target * 1.4f, 4.0f});
    static float top = 0.0f; // the present thread's
    top = wanted > top || top <= 0.0f ? wanted : top + (wanted - top) * 0.03f;
    const float width = max.x - min.x, height = max.y - min.y;
    c.list->AddRectFilled(min, max, IM_COL32(0, 0, 0, int(90.0f * backing + 0.5f)), 2.0f * c.scale);
    const int n = frames - first;
    if (n >= 2) {
        ImVec2 points[BbPerfMon::GraphFrames];
        for (int i = 0; i < n; ++i) {
            const float x = min.x + width * float(first + i) / float(frames - 1);
            const float y = max.y - (height - 2.0f) * std::min(s.frame_ms[first + i] / top, 1.0f) - 1.0f;
            points[i] = ImVec2(x, y);
            if (i) { // the area under the line, one quad per step
                c.list->AddQuadFilled(points[i - 1], points[i], ImVec2(points[i].x, max.y),
                                      ImVec2(points[i - 1].x, max.y), style.graph_fill);
            }
        }
        // (the looks without a card: a thin line with its shadow, nothing under it)
        const bool bare = (style.graph_fill & IM_COL32_A_MASK) == 0;
        const float line = bare ? std::max(1.2f, 1.3f * c.scale) : std::max(1.5f, 1.6f * c.scale);
        if (bare && c.shadow) { // (a dark outline: the line stays readable on a bright scene)
            c.list->AddPolyline(points, n, c.shadow, ImDrawFlags_None, line + 2.0f * std::max(1.0f, c.scale));
        }
        c.list->AddPolyline(points, n, style.text, ImDrawFlags_None, line);
    }
    const float small = style.font_small * 0.9f;
    char label[24];
    if (target > 0.0f && target < top) {
        const float y = max.y - (height - 2.0f) * (target / top) - 1.0f;
        const float dash = 5.0f * c.scale;
        for (float x = min.x; x < max.x; x += dash * 2.0f) {
            c.list->AddLine(ImVec2(x, y), ImVec2(std::min(x + dash, max.x), y), style.guide, std::max(1.0f, c.scale));
        }
        std::snprintf(label, sizeof(label), "%.1f", double(target));
        // (under the guide when it runs along the top, else above it)
        const float above = y - (small + 1.0f) * c.scale;
        c.Text(min.x + 3.0f * c.scale, above < min.y ? y + 1.0f * c.scale : above, 0, style.guide, label, small);
    }
    std::snprintf(label, sizeof(label), "%.1f ms", double(top));
    c.Text(max.x - 3.0f * c.scale, min.y + 1.0f * c.scale, 1, style.dim, label, small);
}

/// A soft dark ground without an edge (the looks without a card, over a bright scene): black at `alpha` inside,
/// fading to nothing across `feather` on every side, the corners fading both ways.
void Scrim(ImDrawList* list, ImVec2 min, ImVec2 max, float feather, int alpha) {
    const ImU32 dark = IM_COL32(0, 0, 0, alpha), none = IM_COL32(0, 0, 0, 0);
    const ImVec2 a(min.x - feather * 0.5f, min.y - feather * 0.5f), b(max.x + feather * 0.5f, max.y + feather * 0.5f);
    const ImVec2 ia(a.x + feather, a.y + feather), ib(b.x - feather, b.y - feather);
    if (ib.x <= ia.x || ib.y <= ia.y) {
        return;
    }
    list->AddRectFilled(ia, ib, dark);
    list->AddRectFilledMultiColor(ImVec2(ia.x, a.y), ImVec2(ib.x, ia.y), none, none, dark, dark);   // top
    list->AddRectFilledMultiColor(ImVec2(ia.x, ib.y), ImVec2(ib.x, b.y), dark, dark, none, none);   // bottom
    list->AddRectFilledMultiColor(ImVec2(a.x, ia.y), ImVec2(ia.x, ib.y), none, dark, dark, none);   // left
    list->AddRectFilledMultiColor(ImVec2(ib.x, ia.y), ImVec2(b.x, ib.y), dark, none, none, dark);   // right
    list->AddRectFilledMultiColor(a, ia, none, none, dark, none);                                   // corners
    list->AddRectFilledMultiColor(ImVec2(ib.x, a.y), ImVec2(b.x, ia.y), none, none, none, dark);
    list->AddRectFilledMultiColor(ImVec2(a.x, ib.y), ImVec2(ia.x, b.y), none, dark, none, none);
    list->AddRectFilledMultiColor(ib, b, dark, none, none, none);
}

void DrawPanel(const Panel& panel, const BbPerfMon::Stats& s, const BbPerfMon::Config& config, float scale,
               ImFont* game_font) {
    const Style& style = Theme();
    const bool classic = config.look == BbSettings::PerfLookClassic;
    const bool full = config.mode == BbPerfMon::Full && config.look != BbSettings::PerfLookMinimal;
    // The background's strength (the Classic look's card; the other looks have none): the panel's colour at that
    // opacity, its border fading with it; under half, a shadow under the text that grows as the background goes.
    const float opacity = classic ? std::clamp(config.opacity, 0.0f, 1.0f) : 0.0f;
    const float backing = std::min(opacity / 0.8f, 1.0f); // 1 at the normal background and above
    const ImU32 shadow = !classic        ? IM_COL32(0, 0, 0, config.look == BbSettings::PerfLookMinimal ? 225 : 235)
                         : opacity < 0.5f ? IM_COL32(0, 0, 0, int(200.0f * (1.0f - opacity * 2.0f) + 0.5f))
                                          : 0;
    // (the Uncharted look: the game's own font where the overlay has it, else the overlay's)
    ImFont* font = config.look == BbSettings::PerfLookUncharted && game_font ? game_font : ImGui::GetFont();
    Canvas c{ImGui::GetBackgroundDrawList(), font, scale, shadow,
             config.look == BbSettings::PerfLookUncharted ? Canvas::Soft
             : config.look == BbSettings::PerfLookMinimal ? Canvas::Outline
                                                          : Canvas::Drop};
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
        inner = std::max(inner, config.look == BbSettings::PerfLookMinimal ? 0.0f : 150.0f * scale);
    }
    for (int i = 0; i < panel.count; ++i) {
        height += LineHeight(panel.lines[i], style, config) * scale;
    }
    const ImVec2 size(inner + 2.0f * pad, height + 2.0f * pad - 2.0f * scale);

    // the corner of the whole picture (any aspect ratio: ultrawide keeps it at the screen's edge)
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const int corner = config.corner;
    const float margin = style.margin * scale;
    const bool right = corner == BbSettings::PerfTopRight || corner == BbSettings::PerfBottomRight;
    const bool bottom = corner == BbSettings::PerfBottomLeft || corner == BbSettings::PerfBottomRight;
    // (corner -1: the middle of the picture, the benchmark's results)
    const ImVec2 min = corner < 0 ? ImVec2(std::floor(viewport->WorkPos.x + (viewport->WorkSize.x - size.x) * 0.5f),
                                           std::floor(viewport->WorkPos.y + (viewport->WorkSize.y - size.y) * 0.5f))
                       : ImVec2(right ? viewport->WorkPos.x + viewport->WorkSize.x - margin - size.x
                                      : viewport->WorkPos.x + margin,
                                bottom ? viewport->WorkPos.y + viewport->WorkSize.y - margin - size.y
                                       : viewport->WorkPos.y + margin);
    const ImVec2 max(min.x + size.x, min.y + size.y);
    if (config.look == BbSettings::PerfLookUncharted) {
        Scrim(c.list, min, max, 44.0f * scale, 104); // (about 40 % in the middle; still no card)
    } else if (config.look == BbSettings::PerfLookMinimal) {
        Scrim(c.list, min, max, 22.0f * scale, 46);  // (very faint, behind the number alone)
    }
    if (opacity > 0.0f) {
        const ImVec4& window = style.classic.window; // the Classic menu's window
        c.list->AddRectFilled(min, max, ImGui::ColorConvertFloat4ToU32(ImVec4(window.x, window.y, window.z, opacity)),
                              style.rounding * scale);
        c.list->AddRect(min, max, BbMenuStyle::U32(style.classic.sand, 0.35f * backing), style.rounding * scale,
                        ImDrawFlags_None, 1.0f);
    }
    c.list->PushClipRect(ImVec2(min.x + pad * 0.5f, min.y), ImVec2(max.x - pad * 0.5f, max.y), true);

    const float left = min.x + pad, right_edge = max.x - pad;
    const float text_top = (style.row - style.font) * 0.5f * scale; // the text inside its line
    float y = min.y + pad - 1.0f * scale;
    for (int i = 0; i < panel.count; ++i) {
        const Line& line = panel.lines[i];
        const Cell* cell = line.cells;
        const float line_height = LineHeight(line, style, config) * scale;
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
            DrawGraph(c, style, s, config.graph_frames, backing, ImVec2(left, y + 4.0f * scale),
                      ImVec2(right_edge, y + line_height - 4.0f * scale));
            break;
        case Line::Note:
            c.Text(left, y + text_top, 0, cell[0].color, cell[0].text, style.font_small);
            break;
        case Line::Bar: {
            const float h = std::max(3.0f, 4.0f * scale), top = y + (line_height - h) * 0.5f;
            c.list->AddRectFilled(ImVec2(left, top), ImVec2(right_edge, top + h),
                                  IM_COL32(0, 0, 0, int(90.0f * backing + 0.5f)), h * 0.5f);
            c.list->AddRectFilled(ImVec2(left, top),
                                  ImVec2(left + (right_edge - left) * std::clamp(line.value, 0.0f, 1.0f), top + h),
                                  style.accent, h * 0.5f);
            break;
        }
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
    // (a benchmark run shows its own window instead: bbport_benchmark.h)
    return BbSettings::PerfDisplayMode() != BbSettings::PerfOff && !BbBench::Shown();
}

bool WantsGameFont() {
    return Shown() && BbSettings::Get().perf_look.load(std::memory_order_relaxed) == BbSettings::PerfLookUncharted;
}

void Draw(float scale, ImFont* game_font) {
    // The settings the numbers are kept for (BbPerfMon::Present takes them on this thread, before the draw): one set
    // for what is measured and what is drawn.
    const BbPerfMon::Config config = BbPerfMon::Current();
    if (config.mode == BbPerfMon::Off) {
        return;
    }
    static BbPerfMon::Stats stats; // the present thread's
    BbPerfMon::Snapshot(stats);
    g_style = MakeStyle(config);
    Panel panel;
    if (config.look == BbSettings::PerfLookMinimal) {
        // the frame rate alone; with the full panel chosen the frame time beside it
        Cell& cell = panel.Add(Line::Text).cells[0];
        if (config.mode == BbPerfMon::Full) {
            cell.Set(g_style.text, "%.0f FPS  %.1f ms", double(stats.fps), double(stats.frame_ms_avg));
        } else {
            cell.Set(g_style.text, "%.0f FPS", double(stats.fps));
        }
    } else if (config.mode == BbPerfMon::Full) {
        BuildFull(panel, stats, config);
    } else {
        BuildFps(panel, stats);
    }
    DrawPanel(panel, stats, config, scale * config.size, game_font);
}

void DrawBenchmark(const BenchView& view, float scale, ImFont* game_font) {
    // The display's settings as the menu has them, as the full panel (the compact counter and the Minimal look have
    // no room for the run's lines: those take the Classic card).
    BbPerfMon::Config config = BbPerfMon::Current();
    const auto& settings = BbSettings::Get();
    if (config.mode == BbPerfMon::Off) {
        // (the display is off: the corner, size and look stored for it)
        config.corner = settings.perf_corner.load(std::memory_order_relaxed);
        config.size = settings.perf_size.load(std::memory_order_relaxed);
        config.opacity = settings.perf_opacity.load(std::memory_order_relaxed);
        config.look = settings.perf_look.load(std::memory_order_relaxed);
        config.sepia = settings.perf_sepia.load(std::memory_order_relaxed);
        config.graph_height = settings.perf_graph_height.load(std::memory_order_relaxed);
    }
    config.mode = BbPerfMon::Full;
    if (config.look == BbSettings::PerfLookMinimal) {
        config.look = BbSettings::PerfLookClassic;
    }
    g_style = MakeStyle(config);
    const Style& style = g_style;
    static BbPerfMon::Stats stats; // the present thread's: the graph's frames
    BbPerfMon::Snapshot(stats);
    std::memset(stats.frame_ms, 0, sizeof(stats.frame_ms));
    const int frames = std::clamp(view.frame_count, 0, BbPerfMon::GraphFrames);
    config.graph_frames = std::max(2, frames);
    for (int i = 0; i < frames; ++i) {
        stats.frame_ms[i] = view.frames[i];
    }
    Panel panel;
    Line& head = panel.Add(Line::Head);
    head.cells[0].Set(style.text, view.results ? "%.1f" : "%.0f", double(view.fps));
    head.cells[1].Set(style.accent, "FPS");
    if (view.results) {
        head.cells[2].Set(style.text, "%s", T("average"));
    } else {
        head.cells[2].Set(style.text, "%.1f ms", double(view.frame_ms));
    }
    head.cells[3].Set(style.accent, "%s", T("BENCHMARK"));
    if (!view.failure[0]) {
        Line& lows = panel.Add(Line::Table);
        lows.cells[0].Set(style.dim, "%s", T("Lows"));
        lows.cells[1].Number("1%%  %.0f", view.low1);
        lows.cells[2].Number("0.1%%  %.0f", view.low01);
        lows.cells[3].Set(style.text, T("max %.1f ms"), double(view.worst_ms));
    }
    if (frames >= 2) {
        panel.Add(Line::Graph);
    }
    panel.Add(Line::Section).cells[0].Set(style.accent, "%s", T("BENCHMARK"));
    panel.Add(Line::Note).cells[0].Set(style.dim, "%.64s", view.game);
    Line& scene = panel.Add(Line::Pair);
    scene.cells[0].Set(style.dim, "%s", T("Scene"));
    scene.cells[1].Set(style.text, "%s", view.scene);
    if (view.status[0]) {
        Line& status = panel.Add(Line::Pair);
        status.cells[0].Set(style.dim, "%s", view.status);
        status.cells[1].Set(style.text, "%s", view.status_value);
    }
    if (view.progress >= 0.0f) {
        panel.Add(Line::Bar).value = view.progress;
    }
    if (view.failure[0]) {
        panel.Add(Line::Note).cells[0].Set(style.alert, "%.70s", view.failure);
    }
    if (view.results && !view.failure[0]) {
        Line& over = panel.Add(Line::Pair);
        over.cells[0].Set(style.dim, "%s", T("Frames over 33 ms"));
        over.cells[1].Set(style.text, "%u", view.over33);
        if (view.compare[0]) {
            panel.Add(Line::Note).cells[0].Set(view.compare_worse ? style.alert : style.text, "%.70s", view.compare);
        }
        // the picture's settings, as the full panel's PICTURE lines
        panel.Add(Line::Section).cells[0].Set(style.accent, "%s", T("PICTURE"));
        const Picture& p = ThePicture();
        char upscaler[24];
        UpscalerName(upscaler, sizeof(upscaler), settings.upscaler);
        Line& aa = panel.Add(Line::Pair);
        aa.cells[0].Set(style.dim, "%s", T("Anti-aliasing"));
        aa.cells[1].Set(style.text, "%s  \xC2\xB7  %s%s", upscaler, ModeText(stats), p.before_post ? " (before post)" : "");
        Line& render = panel.Add(Line::Pair);
        render.cells[0].Set(style.dim, "%s", T("Render size"));
        render.cells[1].Set(style.text, "%s", p.render.c_str());
        Line& output = panel.Add(Line::Pair);
        output.cells[0].Set(style.dim, "%s", T("Output size"));
        output.cells[1].Set(style.text, "%s", OutputSize(stats).c_str());
        Line& frame_gen = panel.Add(Line::Pair);
        frame_gen.cells[0].Set(style.dim, "%s", T("Frame generation"));
        if (settings.frame_gen == BbSettings::FrameGenOff) {
            frame_gen.cells[1].Set(style.dim, "%s", T("off"));
        } else {
            frame_gen.cells[1].Set(style.text, "%s %dx", BbSettings::FrameGenName(settings.frame_gen), Multiplier());
        }
        Line& present = panel.Add(Line::Pair);
        present.cells[0].Set(style.dim, "%s", T("Presentation"));
        const char* latency = Vulkan::LowLatency::Name();
        static const char* const hz = std::getenv("BB_VBLANK_HZ");
        const char* mode = stats.present_mode ? stats.present_mode : "";
        if (latency) {
            present.cells[1].Set(style.text, "%s Hz  \xC2\xB7  %s  \xC2\xB7  %s", hz ? hz : "60", mode, latency);
        } else {
            present.cells[1].Set(style.text, "%s Hz  \xC2\xB7  %s", hz ? hz : "60", mode);
        }
        if (view.gpu[0]) {
            panel.Add(Line::Note).cells[0].Set(style.dim, "%.70s", view.gpu);
        }
    }
    if (view.closing[0]) {
        panel.Add(Line::Note).cells[0].Set(style.dim, "%s", view.closing);
    }
    config.corner = BbSettings::PerfTopLeft; // during the run: top left (the normal display's corner stays free)
    if (view.results) {
        // the results: in the middle of the picture, larger (a benchmark's end, set apart from the corner display)
        config.corner = -1;
        config.size = std::max(config.size, 1.0f) * 1.6f;
        config.opacity = std::max(config.opacity, 0.85f);
    }
    DrawPanel(panel, stats, config, scale * config.size, game_font);
}

} // namespace BbPerfHud
