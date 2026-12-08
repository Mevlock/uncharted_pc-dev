// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_overlay.h"
#include "bbport_perfhud.h"
#include "bbport_benchmark.h"
#include "bbport_start.h"
#include "bbport_live.h"
#include "bbport_perfmon.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <fmt/format.h>

#include <SDL3/SDL.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include "bbport_gamefont.h"
#include "bbport_golden_cursor.h"
#include "bbport_hdr.h"
#include "bbport_i18n.h"
#include "bbport_menu_rows.h"
#include "bbport_menusound.h"
#include "bbport_ndpak.h"
#include "bbport_options.h"
#include "bbport_saves.h"
#include "bbport_settings.h"
#include <miniz.h>
#include "imgui.h"

// runtime_thread.c: the game's threads wait while the preparation page shows (BB_PREP_FREEZE=0: they run).
extern "C" void runtime_freeze_guest(int on);
#include "imgui_internal.h"
#include "imgui_impl_vulkan.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

// A file embedded in the program's read-only data: its bytes are `name` up to `name`_end.
#ifdef _WIN32
#define BB_EMBED(name, path)                                                                                           \
    asm(".section .rdata,\"dr\"\n"                                                                                     \
        ".balign 16\n"                                                                                                 \
        ".global " #name "\n"                                                                                          \
        #name ":\n"                                                                                                    \
        ".incbin \"" path "\"\n"                                                                                       \
        ".global " #name "_end\n"                                                                                      \
        #name "_end:\n"                                                                                                \
        ".text\n");                                                                                                    \
    extern "C" const unsigned char name[];                                                                             \
    extern "C" const unsigned char name##_end[]
#else
#define BB_EMBED(name, path)                                                                                           \
    asm(".section .rodata\n"                                                                                           \
        ".balign 16\n"                                                                                                 \
        ".hidden " #name "\n"                                                                                          \
        ".global " #name "\n"                                                                                          \
        #name ":\n"                                                                                                    \
        ".incbin \"" path "\"\n"                                                                                       \
        ".hidden " #name "_end\n"                                                                                      \
        ".global " #name "_end\n"                                                                                      \
        #name "_end:\n"                                                                                                \
        ".previous\n");                                                                                                \
    extern "C" const unsigned char name[];                                                                             \
    extern "C" const unsigned char name##_end[]
#endif

// DejaVu Sans (Cyrillic), embedded (third_party/fonts, Bitstream Vera license).
BB_EMBED(bb_font_ttf, BB_FONT_PATH);
// Noto Sans JP, cut down to the menu's Japanese text (third_party/fonts, SIL OFL 1.1; tools/make_overlay_font_ja.py):
// merged into the font when the menu speaks Japanese.
BB_EMBED(bb_font_ja_ttf, BB_FONT_JA_PATH);
// The menu's text fonts (the menu's Text font), cut down to Latin and Cyrillic text (third_party/fonts, SIL OFL 1.1;
// tools/make_menu_body_fonts.py): Source Sans 3, Fira Sans, EB Garamond, Crimson Pro.
BB_EMBED(bb_font_source_sans_ttf, BB_FONT_SOURCE_SANS_PATH);
BB_EMBED(bb_font_fira_sans_ttf, BB_FONT_FIRA_SANS_PATH);
BB_EMBED(bb_font_eb_garamond_ttf, BB_FONT_EB_GARAMOND_PATH);
BB_EMBED(bb_font_crimson_pro_ttf, BB_FONT_CRIMSON_PRO_PATH);

extern "C" void runtime_restart(void); // bb-probe (probe.c)
extern "C" [[noreturn]] void runtime_quit(int code); // probe.c: the game ends (the menu's Quit game)
extern "C" void runtime_mouse_get(float* look, float* aim, float* vertical); // runtime_pad.c
extern "C" void runtime_mouse_set(float look, float aim, float vertical);
extern "C" float runtime_mouse_camera_vertical(void);
extern "C" void runtime_mouse_camera_vertical_set(float v);

// window.cpp: the picture's output size and the screen's; false while they are the same.
bool BbWindowPicture(int& out_w, int& out_h, int& screen_w, int& screen_h);

// bbport: the crash report's recent events (shim/bbport_crash_events.cpp)
extern "C" void bb_crash_event(const char* what, unsigned long long a, unsigned long long b);

namespace BbOverlay {

namespace {

using BbI18n::T;

// A translated label that keeps the English text as its ImGui ID ("Laden###Load"): two texts that translate alike
// stay two widgets.
const char* TI(const char* english) {
    const char* text = T(english);
    if (text == english) {
        return english;
    }
    static std::unordered_map<const char*, std::string> labels;  // the overlay's thread (imgui_mutex)
    auto [it, added] = labels.try_emplace(english);
    if (added) {
        it->second = std::string(text) + "###" + english;
    }
    return it->second.c_str();
}

std::mutex imgui_mutex; // the ImGui context: window thread (input) and present thread
bool initialized = false;
std::atomic<bool> menu_open{false};
std::atomic<bool> choice_active{false}; // the save list (ChoiceBox) is open
bool l3_down = false, r3_down = false;
// The left stick moves the menu's cursor as the D-pad does (ImGui's own stick handling only scrolls): the D-pad key it
// holds (ImGuiKey_None: none), from its two axes.
float stick_x = 0.0f, stick_y = 0.0f;
ImGuiKey stick_key = ImGuiKey_None;
bool dirty = false; // settings changed while open: saved on close
// The game's text dialog (SetTextEntry), guarded by imgui_mutex.
bool text_entry_active = false;
std::string text_entry_prompt, text_entry_text;
float base_scale = 1.0f;
ImGuiStyle unscaled_style; // the style at scale 1, as Init set it up (Render scales a copy)
// The games' own menu font (bbport_gamefont.h), for the menu styles that use it (BbMenuStyle::PageList): read from
// the game files the first time the menu opens in such a style (TakeMenuStyle); null: not found, those styles keep
// the bundled font.
ImFont* game_font = nullptr;
bool game_font_tried = false;

// The menu's text fonts (the menu's Text font; BbMenuStyle::TextSourceSans to TextCrimsonPro, in this order): each
// goes into the atlas the first time the open menu shows running text in it (TakeBodyFont). A face is drawn larger
// than DejaVu Sans at the same nominal size (`glyph`) so that the two look the same size, and its lines stand further
// apart (`line`) so that its lower case letters fill the same share of a line. Measured by
// tools/make_menu_body_fonts.py as shares of the line height ImGui gives a font (hhea ascent - descent): the
// x-height, the capital height and the reach of the lower case letters (from the top of d to the bottom of p).
// `glyph` is the mean of the x-height's and the capital height's ratio to DejaVu's (the x-height alone would oversize
// an old-style face's capitals); `line` is the reach times `glyph` over DejaVu's reach.
//   DejaVu Sans    x-height 1120/2384 = 0.4698          capitals 0.6263          reach 0.8314
//   Source Sans 3  x-height  486/1326 = 0.3665 (1.282)  capitals 0.4947 (1.266)  reach 0.6916  glyph 1.274  line 1.060
//   Fira Sans      x-height  527/1200 = 0.4392 (1.070)  capitals 0.5742 (1.091)  reach 0.8025  glyph 1.080  line 1.043
//   EB Garamond    x-height  405/1305 = 0.3103 (1.514)  capitals 0.5004 (1.252)  reach 0.7579  glyph 1.376  line 1.255
//   Crimson Pro    x-height  430/1138 = 0.3779 (1.243)  capitals 0.5158 (1.214)  reach 0.8032  glyph 1.229  line 1.187
struct BodyFace {
    const char* name;
    const unsigned char* data;
    const unsigned char* end;
    float glyph, line;
    ImFont* font = nullptr; // in the atlas; null: not added yet, or (tried) not readable
    bool tried = false;
};
BodyFace body_faces[] = {
    {"Source Sans 3", bb_font_source_sans_ttf, bb_font_source_sans_ttf_end, 1.274f, 1.060f},
    {"Fira Sans", bb_font_fira_sans_ttf, bb_font_fira_sans_ttf_end, 1.080f, 1.043f},
    {"EB Garamond", bb_font_eb_garamond_ttf, bb_font_eb_garamond_ttf_end, 1.376f, 1.255f},
    {"Crimson Pro", bb_font_crimson_pro_ttf, bb_font_crimson_pro_ttf_end, 1.229f, 1.187f},
};
// The size the atlas's fonts are added at: the reference for the size of a font merged into another.
constexpr float FontReferenceSize = 18.0f;

// The last present's interval (ImGui's frame time, BB_FPS_LOG).
std::chrono::steady_clock::time_point last_present{};
float last_present_ms = 0.0f;

// The game's own frames (present thread, like Render): their intervals, newest last, for the
// counter's game frame rate, 1% low, slowest frame and graph over the last few seconds.
constexpr int GameFrameHistory = 1024;
constexpr float GameStatsWindowMs = 5000.0f;
float game_frame_ms[GameFrameHistory]{};
int game_frame_next = 0, game_frame_count = 0;
std::chrono::steady_clock::time_point last_game_frame{}, game_stats_at{};
float game_fps = 0.0f, game_low_fps = 0.0f, game_worst_ms = 0.0f;

/// The game frame `back` frames ago (0 = newest).
float GameFrameMs(int back) {
    return game_frame_ms[(game_frame_next - 1 - back + GameFrameHistory) % GameFrameHistory];
}

/// Twice a second: the rate, the average of the slowest 1% and the slowest frame of the last
/// five seconds.
void UpdateGameStats() {
    const auto now = std::chrono::steady_clock::now();
    if (now - game_stats_at < std::chrono::milliseconds(500)) {
        return;
    }
    game_stats_at = now;
    static float sorted[GameFrameHistory];
    int n = 0;
    float total = 0.0f;
    while (n < game_frame_count && total < GameStatsWindowMs) {
        sorted[n] = GameFrameMs(n);
        total += sorted[n++];
    }
    if (n == 0 || total <= 0.0f) {
        game_fps = game_low_fps = game_worst_ms = 0.0f;
        return;
    }
    std::sort(sorted, sorted + n, std::greater<float>());
    const int slowest = std::max(1, n / 100);
    float slow_total = 0.0f;
    for (int i = 0; i < slowest; ++i) {
        slow_total += sorted[i];
    }
    game_fps = 1000.0f * float(n) / total;
    game_low_fps = 1000.0f * float(slowest) / slow_total;
    game_worst_ms = sorted[0];
}

/// The size the scene is drawn at. With BB_SCALED_BEFORE_POST=1 (probe.c) the game itself runs at
/// the output size (BB_RENDER_RES = BB_OUTPUT_RES) and BB_SCENE_SIZE holds the render size.
static const char* SceneRenderRes() {
    const char* scene = std::getenv("BB_SCENE_SIZE");
    return scene && scene[0] ? scene : std::getenv("BB_RENDER_RES");
}
static bool ScaledBeforePost() {
    const char* scene = std::getenv("BB_SCENE_SIZE");
    return scene && scene[0];
}

/// What the game renders and shows, from the launcher's start settings: "2288x960 -> 3440x1440
/// (Quality)", "3440x1440 (native)" or the game's own 1920x1080; "... (Performance) before post"
/// when the scaled mode upscales before the game's post effects.
const char* RenderSizeText() {
    static const std::string text = [] {
        const char* render = SceneRenderRes();
        const char* output = std::getenv("BB_OUTPUT_RES");
        if (!render || !render[0]) {
            return std::string("1920x1080 ") + T("(the game's own)");
        }
        if (!output || !output[0] || std::strcmp(render, output) == 0) {
            return std::string(render) + " " + T("(native)");
        }
        std::string text = std::string(render) + " -> " + output;
        // The launcher's scales (RENDER_SCALES): output width over render width.
        const float render_w = float(std::atoi(render)), output_w = float(std::atoi(output));
        if (render_w > 0.0f) {
            const float scale = output_w / render_w;
            text += std::string(" ") +
                    (scale < 1.6f ? T("(Quality)") : scale < 1.85f ? T("(Balanced)") : T("(Performance)"));
        }
        if (ScaledBeforePost()) {
            text += " before post";
        }
        return text;
    }();
    return text.c_str();
}

extern bool menu_focus_first; // (the menu, below)
void ControlsFlush();         // (the Controls page, below)
void ControlsCancelCapture(); // (the Controls page, below)

/// Every keyboard and gamepad key let go in ImGui at once, with the key events still queued (imgui_mutex held).
void ReleaseImGuiKeys() {
    ImGuiIO& io = ImGui::GetIO();
    io.ClearEventsQueue();
    io.ClearInputKeys();
}

void SetOpen(bool value) {
    if (menu_open.exchange(value) == value) {
        return;
    }
    // (ImGui draws its own cursor while the menu is open: Render sets that from the state, every frame.)
    // No key held in ImGui across the change, either way: while the menu is closed its key and button events go to
    // the game, so a key that closed the menu (Esc, Circle, Enter on Continue) or one held as it closed (an arrow, the
    // D-pad) would stay down in ImGui. Its next press would then be dropped as a duplicate, or its key repeat would run
    // the cursor down the page. Key events still queued for the next frame go too (they would set the key again).
    ReleaseImGuiKeys();
    if (value) {
        BbMenuSound::Play(BbMenuSound::Open); // (played at the end of the menu's first frame)
        BbRows::Opened();
        menu_focus_first = true; // the page's first row takes the cursor
        // The mouse as it is now: while the menu was closed its events went to the game, so ImGui's cursor would
        // stand where the last menu left it until the mouse moves, and a button released meanwhile would still count
        // as held (the next click would then not be one).
        ImGuiIO& io = ImGui::GetIO();
        float x = 0.0f, y = 0.0f;
        SDL_GetMouseState(&x, &y);
        if (SDL_Window* window = SDL_GetMouseFocus()) {
            const float density = SDL_GetWindowPixelDensity(window);
            io.AddMousePosEvent(x * (density > 0.0f ? density : 1.0f), y * (density > 0.0f ? density : 1.0f));
        }
        for (int button = 0; button < 3; ++button) {
            io.AddMouseButtonEvent(button, false);
        }
        return;
    }
    stick_key = ImGuiKey_None; // (the stick held as the menu closes: its key was let go above)
    // A binding still waiting for its key (the menu closed while it waits: L3+R3, the menu key) is
    // cancelled: it would otherwise take the first key or click after the menu opens again and save it to input.ini.
    ControlsCancelCapture();
    if (dirty) {
        dirty = false;
        BbOptions::Touch();
    }
    BbOptions::SaveTick(true);
    ControlsFlush();
    BbMenuSound::Play(BbMenuSound::Close);
    BbMenuSound::EndFrame(); // (no frame of the menu follows)
}

ImGuiKey KeyFromSdl(SDL_Keycode key) {
    switch (key) {
    case SDLK_TAB: return ImGuiKey_Tab;
    case SDLK_LEFT: return ImGuiKey_LeftArrow;
    case SDLK_RIGHT: return ImGuiKey_RightArrow;
    case SDLK_UP: return ImGuiKey_UpArrow;
    case SDLK_DOWN: return ImGuiKey_DownArrow;
    case SDLK_PAGEUP: return ImGuiKey_PageUp;
    case SDLK_PAGEDOWN: return ImGuiKey_PageDown;
    case SDLK_HOME: return ImGuiKey_Home;
    case SDLK_END: return ImGuiKey_End;
    case SDLK_DELETE: return ImGuiKey_Delete;
    case SDLK_BACKSPACE: return ImGuiKey_Backspace;
    case SDLK_SPACE: return ImGuiKey_Space;
    case SDLK_RETURN: return ImGuiKey_Enter;
    case SDLK_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDLK_ESCAPE: return ImGuiKey_Escape;
    case SDLK_LCTRL: return ImGuiKey_LeftCtrl;
    case SDLK_RCTRL: return ImGuiKey_RightCtrl;
    case SDLK_LSHIFT: return ImGuiKey_LeftShift;
    case SDLK_RSHIFT: return ImGuiKey_RightShift;
    case SDLK_LALT: return ImGuiKey_LeftAlt;
    case SDLK_RALT: return ImGuiKey_RightAlt;
    case SDLK_Q: return ImGuiKey_Q; // the menu's previous / next page
    case SDLK_E: return ImGuiKey_E;
    default: return ImGuiKey_None;
    }
}

ImGuiKey KeyFromGamepad(u8 button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return ImGuiKey_GamepadFaceDown;
    case SDL_GAMEPAD_BUTTON_EAST: return ImGuiKey_GamepadFaceRight;
    case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
    case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

float PixelDensity(SDL_WindowID id) {
    SDL_Window* window = SDL_GetWindowFromID(id);
    const float density = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
    return density > 0.0f ? density : 1.0f;
}

// Marks the settings dirty when a widget changed them.
template <typename T>
void Store(std::atomic<T>& target, T value, bool changed) {
    if (changed) {
        target = value;
        dirty = true;
    }
}

// The widget runs before Store: as one call's arguments, `v` could be copied (clang: is)
// before the widget changes it, and a click stored the old value.
void Checkbox(const char* label, std::atomic<bool>& value) {
    bool v = value;
    const bool changed = ImGui::Checkbox(label, &v);
    Store(value, v, changed);
}

bool Slider(const char* label, std::atomic<float>& value, float lo, float hi) {
    float v = value;
    const bool changed = ImGui::SliderFloat(label, &v, lo, hi, "%.2f");
    Store(value, v, changed);
    return changed;
}

// A slider kept in its range when a value is typed (Ctrl+click).
void SliderIn(const char* label, std::atomic<float>& value, float lo, float hi, const char* format,
              ImGuiSliderFlags flags = 0) {
    float v = value;
    const bool changed =
        ImGui::SliderFloat(label, &v, lo, hi, format, flags | ImGuiSliderFlags_AlwaysClamp);
    Store(value, v, changed);
}

void Hint(const char* text);
void TextGrey(const char* text);

// HDR10 output (BbHdr): the picture settings, live (BbHdr::Current, read each frame by the
// presenter and the tone pass replacement), kept in bbport.ini.
void HdrSection(BbSettings::Values& s) {
    if (!BbHdr::Output()) {
        return;
    }
    // (Paper white, peak brightness and the tone mapping are rows of the options table, above this section.)
    ImGui::Dummy(ImVec2(0.0f, 6.0f * base_scale));
    ImGui::SeparatorText(T("HDR"));
    if (BbHdr::Scene()) {
        ImGui::TextUnformatted(T("Scene HDR (the game's own highlights)"));
        {
            const int mode = s.hdr_scene_mode.load();
            if (mode == 2) {
                SliderIn(TI("Knee"), s.hdr_knee, 0.2f, 0.9f, "%.2f");
                SliderIn(TI("Highlight strength"), s.hdr_strength, 0.0f, 1.0f, "%.2f");
            }
            SliderIn(TI("SDR|HDR compare"), s.hdr_split, 0.0f, 1.0f, "%.2f");
            Hint(T("RenoDX: the earlier mapping (the sliders below). Game curve extended: the game's "
                   "own filmic curve exactly up to its turning point, then straight on into HDR (as "
                   "RenoDX's The Last of Us Part II mod). SDR + highlights: the game's SDR picture "
                   "exactly below the knee, the scene's own brightness above it. Compare: the left "
                   "part of the screen shows the SDR picture (0 = off)."));
            Checkbox(TI("Vivid HUD"), s.hdr_hud_vivid);
            Hint(T("The HUD in wider colours, as a wide-gamut monitor shows SDR. Off: the HUD's exact colours."));
        }
        SliderIn(TI("Exposure"), s.hdr_exposure, 0.25f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
        SliderIn(TI("Highlights start"), s.hdr_highlight_start, 0.1f, 0.95f, "%.2f");
        Hint(T("Where HDR brightness begins: higher keeps sunlit surfaces at paper white; only "
               "bright highlights go brighter."));
        SliderIn(TI("Saturation"), s.hdr_saturation, 0.0f, 2.0f, "%.2f");
        SliderIn(TI("Highlight saturation"), s.hdr_highlight_saturation, 0.0f, 2.0f, "%.2f");
        SliderIn(TI("Contrast"), s.hdr_contrast, 0.5f, 2.0f, "%.2f");
        SliderIn(TI("Colour restoration"), s.hdr_chrominance, 0.0f, 1.0f, "%.2f");
        SliderIn(TI("Blowout restoration"), s.hdr_blowout, 0.0f, 1.0f, "%.2f");
        SliderIn(TI("Hue correction"), s.hdr_hue_correction, 0.0f, 1.0f, "%.2f");
        Checkbox(TI("Per-channel tone mapping"), s.hdr_per_channel);
        Hint(T("The tone mapping of the game's scene into HDR (RenoDX). Colour restoration brings "
               "back the colour strength of the game's own grading (per-channel chrominance "
               "correction); blowout restoration keeps colour in highlights that would turn white; "
               "hue correction keeps the game's hues. Per-channel tone mapping: each colour channel "
               "on its own, as the game's curve does (richer colours, bright ones shift towards "
               "white); off: by brightness."));
    }
    ImGui::TextUnformatted(T("The game's picture in HDR (menus, videos, no scene HDR)"));
    SliderIn(TI("Gamma"), s.hdr_sdr_gamma, 1.8f, 2.8f, "%.2f");
    SliderIn(TI("Picture saturation"), s.hdr_sdr_saturation, 0.0f, 2.0f, "%.2f");
    Hint(T("Gamma: 2.2 is the display the games were made for; 2.4 gives deeper shadows. "
           "Saturation: 1.00 is the game's own colour; above it colours get stronger, using the "
           "wider colour range of HDR."));
    // Both outputs (the last step before the HDR10 signal), so outside the two groups.
    SliderIn(TI("Gamut expansion"), s.hdr_gamut_expansion, 0.0f, 2.0f, "%.2f");
    Hint(T("Spreads colours into the HDR colour range, like wide-gamut monitors show SDR; 0 = "
           "accurate colours, 1 = as a P3 monitor, 2 = the full HDR range. Brightness stays the "
           "same."));
    if (ImGui::Button(TI("Reset HDR settings"))) {
        BbSettings::ResetHdr();
        // (paper white and peak brightness are options of the table: its store follows)
        BbOptions::Follow("hdr_paper_white", BbOptions::Number(std::round(s.hdr_paper_white.load())));
        BbOptions::Follow("hdr_peak_nits", BbOptions::Number(std::round(s.hdr_peak_nits.load())));
        dirty = true;
    }
    const BbHdr::Tuning t = BbHdr::Current();
    const std::string values = fmt::format(
        "paper {:.0f}, peak {:.0f} | exposure {:.2f}, start {:.2f}, saturation {:.2f}, highlights "
        "{:.2f}, contrast {:.2f}, colour {:.2f}, blowout {:.2f}, hue {:.2f}, per-channel {} | "
        "gamma {:.2f}, picture saturation {:.2f} | gamut expansion {:.2f}",
        t.paper_white, t.peak_nits, t.exposure, t.highlight_start, t.saturation,
        t.highlight_saturation, t.contrast, t.chrominance, t.blowout, t.hue_correction,
        t.per_channel != 0.0f ? "on" : "off", t.sdr_gamma, t.sdr_saturation, t.gamut_expansion);
    TextGrey(values.c_str());
}

// A grey note that wraps at the window's edge (TextDisabled does not wrap: translated notes ran off the window).
void TextGrey(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

void Hint(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// ---- Rows of the pages that are not the options table's (Controls, Checkpoints, Saves): the same two-pane rows
// (bbport_menu_rows.h), their values held by the page.

void OptionRow(int index);  // (below, with the menu)
void OptionPane(int index); // (the same)

/// On / Off. True when it was switched.
bool ToggleRow(const char* id, const char* label, const char* desc, bool& value) {
    BbRows::View view;
    view.value = value ? T("On") : T("Off");
    if (BbRows::Row(id, label, desc, view, nullptr, nullptr) == 0) {
        return false;
    }
    value = !value;
    return true;
}

/// A number in steps: left and right (five steps at a time while held), Cross or a click one step up and round to
/// the lowest. True when it changed.
bool SliderRow(const char* id, const char* label, const char* desc, float& value, float lo, float hi, float step,
               const char* format) {
    char shown[32];
    std::snprintf(shown, sizeof(shown), format, double(value));
    BbRows::View view;
    view.value = shown;
    view.arrows = true;
    const int pressed = BbRows::Row(id, label, desc, view, nullptr, nullptr);
    if (pressed == 0) {
        return false;
    }
    float next = std::round(value / step) * step +
                 (pressed == 2 ? step : float(pressed) * step * (BbRows::Held() ? 5.0f : 1.0f));
    if (pressed == 2 && next > hi + step * 0.01f) {
        next = lo;
    }
    next = std::clamp(next, lo, hi);
    if (next == value) {
        return false;
    }
    value = next;
    return true;
}

/// Something to do: true when Cross, Enter or a click chose it. `value`: a short text at the right ("" none).
bool ActionRow(const char* id, const char* label, const char* desc, const char* value = "", bool marked = false) {
    BbRows::View view;
    view.value = value;
    view.marked = marked;
    return BbRows::Row(id, label, desc, view, nullptr, nullptr) == 2;
}

// ---- A row's choices in the description pane (every page): the menu has no list and no question over it. The row
// described has its buttons (the Checkpoints and Saves pages) or the list of its values (an option's, the chapters,
// a controller button's) under its description, and a button that asks first shows its question in the buttons'
// place, with Cancel under the cursor. Cross, Enter or a click on the row moves the controller's cursor to its first
// button, in a list to the value in use; Circle or Esc goes from the question back to the buttons, from the buttons
// or the list back to the row (and only then closes the menu); a value chosen puts the cursor back on the row. The
// mouse clicks the buttons and values of the row described directly.
//
//   static PaneActions actions;
//   actions.Begin();                                   // before the rows
//   actions.Row(tag); BbRows::NextPicture(with tag); if (ActionRow(...)) actions.Chosen(tag);
//   actions.Tagged(tag); if (BbRows::Row(...) == 2) actions.Chosen(tag);      // a row without a picture
//   actions.EndRows();
//   BbRows::End([&] { ... actions.Buttons(actions.Shown(), list, count, disabled) ... actions.List(...) ... });

// The frame the menu last kept Circle, Esc and the page keys for itself: a row's buttons or list had the
// controller's cursor, or a row's text was being typed (Menu).
int page_keys_frame = -10;
// The frame the menu itself last put the cursor somewhere (into the pane, back on the row, on a button of the
// footer): that is no cursor moved by the player, so it has no sound of its own (Menu).
int cursor_placed_frame = -10;

/// The next item takes the controller's cursor.
void CursorHere() {
    ImGui::SetKeyboardFocusHere();
    ImGui::SetNavCursorVisible(true);
    cursor_placed_frame = ImGui::GetFrameCount();
}

struct PaneActions {
    struct Action {
        const char* label;    ///< the button (a TI label)
        const char* yes;      ///< the question's other button
        std::string question; ///< asked first; empty: the button acts at once
    };
    int target = -1; ///< the row (its tag) whose actions have the cursor; -1 none
    int asked = -1;  ///< the action whose question stands in the buttons' place
    bool to_buttons = false, to_cancel = false, to_row = false; ///< the cursor moves there on the next draw
    bool seen = false;                                          ///< the target's row was drawn this frame
    int last_frame = -10;

    void Leave() {
        target = asked = -1;
        to_buttons = to_cancel = to_row = false;
    }
    void Begin() {
        if (ImGui::GetFrameCount() - last_frame > 1) { // the page was away (another page, the menu closed)
            Leave();
        }
        last_frame = ImGui::GetFrameCount();
        seen = false;
        if (target < 0) {
            return;
        }
        page_keys_frame = ImGui::GetFrameCount();
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
            if (asked >= 0) {
                asked = -1;
                to_buttons = true;
            } else {
                to_row = true;
            }
            BbMenuSound::Play(BbMenuSound::Back); // (back without a choice)
        }
    }
    /// Before the row with this tag is drawn.
    void Row(int tag) {
        if (target != tag) {
            return;
        }
        seen = true;
        BbRows::PinNext(); // (it stays the row described while its buttons or list have the cursor)
        if (to_row) {      // back from the pane
            Leave();
            BbRows::FocusNext();
            cursor_placed_frame = ImGui::GetFrameCount();
        }
    }
    /// Before a row without a picture: Row, and the tag as the row's (BbRows::ShownTag).
    void Tagged(int tag) {
        Row(tag);
        BbRows::Picture none;
        none.tag = tag;
        BbRows::NextPicture(none);
    }
    /// The row was pressed: the cursor goes to its buttons.
    void Chosen(int tag) {
        target = tag;
        asked = -1;
        to_buttons = true;
        // (its row is the one just drawn: without this EndRows took the new target for one whose row has gone, let
        // it go at once and gave the pane to the page's first row)
        seen = true;
    }
    /// After the rows: a target whose row is gone (another chapter, a deleted save) is let go.
    void EndRows() {
        if (target >= 0 && !seen) {
            Leave();
            BbRows::FocusFirst();
        }
    }
    /// The row the pane's buttons are for: the one whose actions have the cursor, else the one described.
    int Shown() const {
        return target >= 0 ? target : BbRows::ShownTag();
    }
    /// In the pane: the buttons of the row `tag`, or the question of the one pressed. The action confirmed this
    /// frame (its index), else -1; the cursor is then on the buttons again (Leave() when the row has gone).
    int Buttons(int tag, const Action* actions, int count, bool disabled) {
        int confirmed = -1;
        ImGui::Dummy(ImVec2(0.0f, 8.0f * base_scale));
        ImGui::PushID(tag);
        if (asked < 0 || asked >= count || target != tag) {
            ImGui::BeginDisabled(disabled);
            if (to_buttons && target == tag) {
                to_buttons = false;
                CursorHere();
            }
            for (int k = 0; k < count; ++k) {
                if (k) {
                    ImGui::SameLine();
                }
                ImGui::PushID(k);
                if (ImGui::Button(actions[k].label)) {
                    target = tag;
                    if (actions[k].question.empty()) {
                        confirmed = k;
                    } else {
                        asked = k;
                        to_cancel = true;
                    }
                }
                ImGui::PopID();
            }
            ImGui::EndDisabled();
        } else {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(BbMenuStyle::Warn, "%s", actions[asked].question.c_str());
            ImGui::PopTextWrapPos();
            if (to_cancel) {
                to_cancel = false;
                CursorHere();
            }
            if (ImGui::Button(TI("Cancel"))) {
                asked = -1;
                to_buttons = true;
            }
            ImGui::SameLine();
            if (ImGui::Button(actions[asked].yes)) {
                confirmed = asked;
                asked = -1;
                to_buttons = true;
            }
        }
        ImGui::PopID();
        return confirmed;
    }

    /// One entry of a list: its name, a note under it (null none), and whether it cannot be chosen.
    struct Entry {
        std::string name;
        const char* note = nullptr;
        bool off = false;
    };
    /// In the pane: the list of the row `tag`, every entry a line (the pane scrolls when they are many), the one in
    /// use (`current`, -1 none) marked; the cursor comes to that one, else to the first that can be chosen. The
    /// entry chosen this frame (Cross, Enter, a click), else -1; the cursor then goes back to the row.
    int List(int tag, int count, int current, const std::function<Entry(int)>& entry) {
        std::vector<Entry> entries;
        entries.reserve(size_t(std::max(count, 0)));
        int start = -1; // the entry the cursor comes to
        for (int i = 0; i < count; ++i) {
            entries.push_back(entry(i));
            if (!entries.back().off && (start < 0 || i == current)) {
                start = i;
            }
        }
        const bool arriving = to_buttons && target == tag;
        if (arriving) {
            to_buttons = false;
            to_row = start < 0; // (nothing to choose: back to the row)
        }
        int picked = -1;
        const float scale = base_scale;
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));
        ImGui::PushID(tag);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 5.0f * scale));
        ImGui::Indent(10.0f * scale);
        for (int i = 0; i < count; ++i) {
            const Entry& e = entries[size_t(i)];
            ImGui::PushID(i);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::BeginDisabled(e.off);
            if (arriving && i == start) {
                CursorHere();
            }
            // The entry's name wraps at the pane's edge (a long value is several lines, none cut): the entry is as
            // high as its wrapped name, which is drawn over it.
            const float wrap = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
            const ImVec2 text_size = ImGui::CalcTextSize(e.name.c_str(), nullptr, false, wrap);
            if (ImGui::Selectable("##entry", i == current, ImGuiSelectableFlags_None, ImVec2(0.0f, text_size.y))) {
                picked = i;
            }
            ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImGui::GetItemRectMin(),
                                                ImGui::GetColorU32(e.off ? ImGuiCol_TextDisabled : ImGuiCol_Text),
                                                e.name.c_str(), nullptr, wrap);
            // (a cursor that came here by itself, from a plain widget beside the pane, is this row's too)
            if (target != tag && g.NavCursorVisible && ImGui::IsItemFocused()) {
                target = tag;
                asked = -1;
            }
            ImGui::EndDisabled();
            if (i == current) { // the value in use: the accent bar of a marked row
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImVec2(at.x - 10.0f * scale, at.y + 2.0f * scale),
                    ImVec2(at.x - 6.0f * scale, ImGui::GetItemRectMax().y - 2.0f * scale),
                    BbMenuStyle::U32(BbMenuStyle::Accent), 2.0f * scale);
            }
            if (e.note) {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(e.off ? BbMenuStyle::Dim : BbMenuStyle::Warn, "%s", e.note);
                ImGui::PopTextWrapPos();
            }
            ImGui::PopID();
        }
        ImGui::Unindent(10.0f * scale);
        ImGui::PopStyleVar();
        ImGui::PopID();
        if (picked >= 0 && target == tag) {
            to_row = true;
        }
        return picked;
    }
};

// The lists of the options pages' and the Controls page's rows (OptionRow, OptionPane, ControlsPage): an option of
// the table is its index there, a controller button of the Controls page PadListTag + its action.
PaneActions option_lists;
constexpr int PadListTag = 100000;

// Checkpoints page: the chapter, then its checkpoints as rows; choosing one asks "Go to ...?" with Go there under the
// cursor, so Cross twice on a checkpoint goes there (the game's own task jump, bbport_saves.cpp and
// runtime_checkpoint.c). The first jump turns practice mode on: the game saves to a practice copy until it restarts.
void CheckpointsPage(float bottom) {
    static std::vector<BbSaves::Checkpoint> list;
    static int chapter = -1;
    static PaneActions actions;  // a checkpoint's Go there, practice mode's Keep this progress, the chapters' list
    constexpr int KeepTag = 1000000, ChapterTag = 1000001; // (the checkpoints are their places in the list)
    static std::string message;
    if (list.empty()) {
        list = BbSaves::Checkpoints();
    }
    const BbSaves::Checkpoint now = BbSaves::Current();
    // The current checkpoint in the list: the entry of its task, or (a cutscene or setup step, which the list leaves
    // out) the last playable checkpoint before it in game order.
    int current = -1;
    if (now.known) {
        for (int i = 0; i < static_cast<int>(list.size()); ++i) {
            if (list[i].task == now.task) {
                current = i;
                break;
            }
            if (now.row >= 0 && list[i].row >= 0 && list[i].row <= now.row &&
                (current < 0 || list[i].row > list[current].row)) {
                current = i;
            }
        }
    }
    // The page follows the player: opening it, or a new current checkpoint, shows the current chapter with the
    // cursor on the current checkpoint. A chapter picked by hand stays until one of those happens.
    static int last_frame = -10;
    static uint32_t last_task = 0;
    const bool opened = ImGui::GetFrameCount() - last_frame > 1;
    last_frame = ImGui::GetFrameCount();
    bool to_current = false;
    if (opened || chapter < 0 || (now.known && now.task != last_task)) {
        if (current >= 0) {
            chapter = list[current].chapter;
            to_current = true;
        } else if (chapter < 0) {
            chapter = now.known ? now.chapter : (list.empty() ? 1 : list.front().chapter);
        }
        last_task = now.task;
    }
    switch (BbSaves::JumpResult()) {
    case 1: message = T("Done."); break;
    case -1: message = T("This checkpoint is not in this release of the game."); break;
    case -2: message = T("Checkpoint jumps do not work with this release of the game."); break;
    default: break;
    }

    static int checkpoint_cursor_moves = 0, first_moves = 0; // (the double action on a row, below)
    for (const ImGuiKey key : {ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown}) {
        checkpoint_cursor_moves += ImGui::IsKeyPressed(key);
    }
    actions.Begin();
    BbRows::Begin("##checkpoints", base_scale, bottom);
    char now_text[256];
    std::snprintf(now_text, sizeof(now_text), T("Now: %s"), BbSaves::Describe(now).c_str());
    BbRows::Text(now_text);
    if (!message.empty()) {
        BbRows::Text(message.c_str(), true);
    }
    if (!BbSaves::JumpsAvailable()) {
        BbRows::Text(T("Checkpoint jumps are not available for this release of the game."));
        BbRows::End();
        return;
    }
    const char* practice_note = T("Jumping turns on practice mode: until the game restarts, it saves to a "
                                  "practice copy, not to your own save.");
    const auto tagged = [&](int tag) { // the row's buttons or list are in the pane (PaneActions)
        actions.Tagged(tag);
    };
    const bool practising = BbSaves::Practising();
    if (practising) {
        BbRows::Text(T("Practice mode: the game saves to a practice copy until you restart it. Your "
                       "own games are not touched."),
                     true);
        tagged(KeepTag);
        if (ActionRow("keep", T("Keep this progress"),
                      T("To carry on from here for real (for example past a place that does not work): the "
                        "practice save becomes a new game of its own, next to your other games, and the game "
                        "restarts with Continue there. Your other games stay as they are."))) {
            actions.Chosen(KeepTag);
        }
    }

    // The chapters, each once, in the list's (the game's) order: a few checkpoints sit out of order (U3: two of
    // chapter 12 come after chapter 13).
    std::vector<int> chapters; // the first entry of each
    int chapter_at = 0;
    for (int i = 0; i < static_cast<int>(list.size()); ++i) {
        bool seen = false;
        for (const int first : chapters) {
            seen = seen || list[first].chapter == list[i].chapter;
        }
        if (!seen) {
            if (list[i].chapter == chapter) {
                chapter_at = int(chapters.size());
            }
            chapters.push_back(i);
        }
    }
    const auto chapter_name = [&](int k) {
        return std::to_string(list[chapters[k]].chapter) + "  " + list[chapters[k]].chapter_title;
    };
    BbRows::Group(T("Chapter"));
    if (!chapters.empty()) {
        const std::string shown = chapter_name(chapter_at);
        BbRows::View view;
        view.value = shown.c_str();
        view.arrows = true;
        tagged(ChapterTag);
        const int pressed = BbRows::Row("chapter", T("Chapter"), practice_note, view, nullptr, nullptr);
        if (pressed == 2) {
            actions.Chosen(ChapterTag); // the chapters as a list in the pane
        } else if (pressed != 0 && chapter_at + pressed >= 0 && chapter_at + pressed < int(chapters.size())) {
            chapter = list[chapters[chapter_at + pressed]].chapter;
        }
    }
    BbRows::Group(T("Checkpoints"));
    for (int i = 0; i < static_cast<int>(list.size()); ++i) {
        const BbSaves::Checkpoint& c = list[i];
        if (c.chapter != chapter) {
            continue;
        }
        const bool is_current = i == current;
        if (is_current && to_current) {
            BbRows::FocusNext();
        }
        const std::string id = "c" + std::to_string(i);
        const std::string label = std::to_string(c.number) + "  " + c.name;
        tagged(i);
        // A checkpoint's row. Only a double action on it goes there at once (and closes the menu, without the
        // question): a double click, or Cross (A) or Enter pressed twice, both within the system's double-click
        // time on the same row, each a press of its own (not a held button's repeats), the cursor not moved in
        // between. A single click selects the row, a single press leaves the cursor on it; either way its pane has
        // Go there, which asks; right moves the cursor to it. The checkpoint the player is at is never gone to.
        BbRows::View view;
        view.value = is_current ? T("(now)") : "";
        view.marked = is_current;
        const int pressed = BbRows::Row(id.c_str(), label.c_str(), practice_note, view, nullptr, nullptr);
        const bool here = now.known && c.task == now.task;
        if (pressed == 2) {
            static int first_row = -1;        // the row of the first action of a pair, how it was made, when, where
            static bool first_by_mouse = false;
            static std::chrono::steady_clock::time_point first_at{};
            static ImVec2 first_pos{};
            const ImGuiIO& io = ImGui::GetIO();
            const bool by_mouse = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
            const bool by_key = !by_mouse && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                                              ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
                                              ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false));
#ifdef _WIN32
            const auto window = std::chrono::milliseconds(GetDoubleClickTime());
#else
            const auto window = std::chrono::milliseconds(500);
#endif
            const auto at = std::chrono::steady_clock::now();
            const bool second = (by_mouse || by_key) && first_row == i && first_by_mouse == by_mouse &&
                                at - first_at <= window && checkpoint_cursor_moves == first_moves &&
                                (!by_mouse || (std::abs(io.MousePos.x - first_pos.x) <= io.MouseDoubleClickMaxDist &&
                                               std::abs(io.MousePos.y - first_pos.y) <= io.MouseDoubleClickMaxDist));
            if (second && !here) {
                first_row = -1;
                std::printf("Checkpoints page: go to checkpoint %d of chapter %d chosen (%s)\n", c.number, c.chapter,
                            by_mouse ? "double click" : "pressed twice");
                std::fflush(stdout);
                // A jump that starts closes the menu, so the game is in view at once; a refused one keeps it open
                // with its message.
                if (BbSaves::Jump(c, message)) {
                    actions.Leave();
                    SetOpen(false);
                }
            } else {
                first_row = by_mouse || by_key ? i : -1;
                first_by_mouse = by_mouse;
                first_at = at;
                first_pos = io.MousePos;
                first_moves = checkpoint_cursor_moves;
                if (by_mouse) {
                    actions.Chosen(i); // a click selects the row: its pane stays
                }
            }
        } else if (pressed == 1) {
            actions.Chosen(i); // right: the cursor goes to the pane's Go there
        }
    }
    actions.EndRows();

    // The pane: the chapters as a list for the Chapter row; the buttons Go there for a checkpoint (never for the one
    // the player is at: from El Dorado, michelle, the game's task reset there leaves the scene without its
    // characters) and Keep this progress in practice mode, each asking first, in the buttons' place.
    BbRows::End([&] {
        const int tag = actions.Shown();
        if (tag == ChapterTag && !chapters.empty()) {
            const int picked = actions.List(tag, int(chapters.size()), chapter_at, [&](int k) {
                PaneActions::Entry entry;
                entry.name = chapter_name(k);
                return entry;
            });
            if (picked >= 0) {
                chapter = list[chapters[picked]].chapter;
            }
        } else if (tag == KeepTag && practising) {
            const PaneActions::Action keep[] = {
                {TI("Keep this progress"), TI("Yes, keep it"),
                 T("Keep the practice save as a new game? The game restarts and Continue starts there. Your other "
                   "games stay as they are.")}};
            if (actions.Buttons(tag, keep, 1, false) == 0) {
                std::printf("Checkpoints page: keep the practice save chosen\n");
                std::fflush(stdout);
                BbSaves::KeepPractice(message); // restarts the game when it works
            }
        } else if (tag >= 0 && tag < static_cast<int>(list.size())) {
            if (now.known && list[tag].task == now.task) {
                ImGui::Dummy(ImVec2(0.0f, 8.0f * base_scale));
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(BbMenuStyle::Warn, "%s", T("You are at this checkpoint."));
                ImGui::PopTextWrapPos();
                return;
            }
            const PaneActions::Action go[] = {
                {TI("Go there"), TI("Go there"),
                 fmt::format(fmt::runtime(T("Go to {}?")), list[tag].name) + "\n\n" + practice_note}};
            if (actions.Buttons(tag, go, 1, false) == 0) {
                std::printf("Checkpoints page: go to checkpoint %d of chapter %d chosen\n", list[tag].number,
                            list[tag].chapter);
                std::fflush(stdout);
                // A jump that starts closes the menu, so the game is in view at once; a refused one keeps it open
                // with its message.
                if (BbSaves::Jump(list[tag], message)) {
                    actions.Leave();
                    SetOpen(false);
                }
            }
        }
    });
}

// Saves page: your games and the Undo copy as rows, as in the game's own Save and Load lists (bbport_saves.cpp);
// each row where it is and when it was saved. Choosing one offers Load and Delete; each asks first (Cancel under the
// cursor). What is chosen and what comes of it goes to the log.
// The pictures of the Saves page's rows, for the description pane (BbRows::NextPicture): the same files the game's
// save list shows (BbSaves::Picture), decoded when a save's date changes, one texture each (kept for the session).
struct SavePicture {
    ImTextureData* texture = nullptr;
    int width = 0, height = 0; // 0: no picture
    std::string stamp;         // the save's date the picture was read for
    bool read = false;
};
SavePicture save_pictures[11]; // your games 0-9, the Undo copy

bool DecodePng(const std::vector<unsigned char>& png, std::vector<unsigned char>& rgba, int& width, int& height,
               int max_width, int max_height);
extern const int SavePictureW, SavePictureH; // (the save list's picture size, below)

BbRows::Picture SavePictureOf(int digit, bool undo, const std::string& stamp) {
    SavePicture& p = save_pictures[undo ? 10 : std::clamp(digit, 0, 9)];
    if (!p.read || p.stamp != stamp) {
        p.read = true;
        p.stamp = stamp;
        p.width = p.height = 0;
        std::vector<unsigned char> rgba;
        int w = 0, h = 0;
        if (const std::vector<unsigned char> png = BbSaves::Picture(digit, undo);
            !png.empty() && DecodePng(png, rgba, w, h, SavePictureW, SavePictureH)) {
            const bool created = p.texture == nullptr;
            if (created) {
                p.texture = IM_NEW(ImTextureData)();
                p.texture->Create(ImTextureFormat_RGBA32, SavePictureW, SavePictureH);
                p.texture->UseColors = true;
            }
            std::memset(p.texture->Pixels, 0, size_t(SavePictureW) * SavePictureH * 4);
            for (int y = 0; y < h; ++y) {
                std::memcpy(p.texture->GetPixelsAt(0, y), &rgba[size_t(y) * w * 4], size_t(w) * 4);
            }
            if (created) {
                ImGui::RegisterUserTexture(p.texture);
            } else {
                p.texture->UpdateRect = {0, 0, u16(SavePictureW), u16(SavePictureH)};
                p.texture->Updates.push_back(p.texture->UpdateRect);
                p.texture->Status = ImTextureStatus_WantUpdates;
            }
            p.width = w;
            p.height = h;
        }
    }
    BbRows::Picture picture;
    picture.frame = true;
    picture.frame_aspect = float(SavePictureW) / float(SavePictureH);
    picture.empty = T("No picture");
    if (p.texture && p.width > 0) {
        picture.texture = p.texture->GetTexRef();
        picture.width = p.width;
        picture.height = p.height;
        picture.texture_width = SavePictureW;
        picture.texture_height = SavePictureH;
    }
    return picture;
}

void SavesPage(float bottom) {
    constexpr int UndoTag = 10; // (your games are their digits, 0-9)
    constexpr int Slots = 10;   // the games the port keeps: Game 1 to Game 10, each always in its place
    static PaneActions actions; // a save's Load and Delete, an empty one's Save here
    static std::string message;
    static std::vector<BbSaves::GameSave> games;
    static BbSaves::GameSave undo;
    static bool has_undo = false;
    static double refreshed = -10.0;
    // (re-read every 2 s; while a save copy holds the saves, the last reading stays and the next frame tries again)
    if (ImGui::GetTime() - refreshed > 2.0 && BbSaves::ReadSaves(games, undo, has_undo)) {
        refreshed = ImGui::GetTime();
    }
    const bool practice = BbSaves::Practising();
    const char* about = T("Your games, as in the game's own Save and Load lists. Treasures, unlocks and trophies are "
                          "not changed.");
    const char* practice_note = T("Practice mode: load or delete your games once the game has restarted.");

    actions.Begin();
    BbRows::Begin("##saves", base_scale, bottom);
    char now_text[256];
    std::snprintf(now_text, sizeof(now_text), T("Now: %s"), BbSaves::Describe(BbSaves::Current()).c_str());
    BbRows::Text(now_text);
    if (!message.empty()) {
        BbRows::Text(message.c_str(), true);
    }
    if (practice) {
        BbRows::Text(practice_note, true);
    }
    // One row per save: the pane beside it shows its picture, where it is, and its buttons (PaneActions).
    const auto row = [&](int tag, const char* id, const std::string& name, const BbSaves::GameSave& save,
                         const std::string& value, bool playing) {
        const std::string desc = BbSaves::Describe(save.checkpoint) + "\n\n" + about;
        BbRows::Picture picture = SavePictureOf(save.digit, tag == UndoTag, save.date);
        picture.tag = tag;
        actions.Row(tag);
        BbRows::NextPicture(picture);
        if (ActionRow(id, name.c_str(), desc.c_str(), value.c_str(), playing)) {
            actions.Chosen(tag);
        }
    };
    // Your games as fixed places, as on the console's save screen: Game 1 to Game 10 each stay where they are, and
    // one that is not there (never used, deleted) reads Empty: its pane offers Save here, which makes where you
    // are now a game in exactly that place (BbSaves::NewSave).
    BbRows::Group(T("Your games"));
    for (int digit = 0; digit < Slots; ++digit) {
        const BbSaves::GameSave* save = nullptr;
        for (const BbSaves::GameSave& g : games) {
            if (g.digit == digit) {
                save = &g;
            }
        }
        const std::string id = "g" + std::to_string(digit);
        if (save) {
            row(digit, id.c_str(),
                fmt::format(fmt::runtime(save->playing ? T("Game {} - the one you are playing") : T("Game {}")),
                            digit + 1),
                *save, save->date, save->playing);
            continue;
        }
        BbRows::Picture frame; // the save list's frame in its empty state
        frame.frame = true;
        frame.frame_aspect = float(SavePictureW) / float(SavePictureH);
        frame.empty = T("Empty");
        frame.tag = digit;
        actions.Row(digit);
        BbRows::NextPicture(frame);
        if (ActionRow(id.c_str(), fmt::format(fmt::runtime(T("Game {}")), digit + 1).c_str(),
                      T("A new game from where you are now: your last checkpoint, as the game last saved it. The game "
                        "you are playing stays the one in play; the new one is a copy you can load later."),
                      T("Empty"))) {
            actions.Chosen(digit);
        }
    }
    if (has_undo) {
        BbRows::Group(T("Undo"));
        row(UndoTag, "undo",
            fmt::format(fmt::runtime(T("Undo - Game {} as it was before it was saved over")), undo.digit + 1), undo,
            undo.date.empty() ? std::string() : fmt::format(fmt::runtime(T("Kept {}")), undo.date), false);
    }
    actions.EndRows();

    // The pane's buttons: Load, Delete (not the game being played); each asks first, in the buttons' place. What is
    // chosen and what comes of it goes to the log.
    BbRows::End([&] {
        const int tag = actions.Shown();
        const bool empty = tag >= 0 && tag < Slots &&
                           std::none_of(games.begin(), games.end(),
                                        [&](const BbSaves::GameSave& g) { return g.digit == tag; });
        if (empty) {
            // Save here, or why not now (asked twice a second, not every frame: it looks at the save folders)
            static std::string problem;
            static double asked_at = -10.0;
            static int asked_for = -1;
            if (ImGui::GetTime() - asked_at > 0.5 || asked_for != tag) {
                asked_at = ImGui::GetTime();
                asked_for = tag;
                problem = BbSaves::NewSaveProblem(tag);
            }
            if (!problem.empty()) {
                ImGui::Dummy(ImVec2(0.0f, 8.0f * base_scale));
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(BbMenuStyle::Warn, "%s", problem.c_str());
                ImGui::PopTextWrapPos();
                return;
            }
            const PaneActions::Action here[] = {{TI("Save here"), TI("Save here"), std::string()}};
            if (actions.Buttons(tag, here, 1, false) == 0) {
                std::printf("Saves page: save here, game %d, chosen\n", tag + 1);
                message.clear();
                const bool done = BbSaves::NewSave(message, tag);
                std::printf("Saves page: %s: %s\n", done ? "done" : "not done", message.c_str());
                std::fflush(stdout);
                refreshed = asked_at = -10.0;
            }
            return;
        }
        const BbSaves::GameSave* save = tag == UndoTag && has_undo ? &undo : nullptr;
        for (const BbSaves::GameSave& g : games) {
            if (g.digit == tag) {
                save = &g;
            }
        }
        if (!save) {
            return;
        }
        const bool is_undo = tag == UndoTag;
        const int number = save->digit + 1;
        const PaneActions::Action list[] = {
            {TI("Load"), TI("Load"),
             is_undo ? fmt::format(fmt::runtime(T("Put game {} back as it was before it was saved over? The game "
                                                  "restarts and Continue starts there. The save it replaces becomes "
                                                  "the next Undo.")),
                                   number)
                     : fmt::format(fmt::runtime(T("Load game {}? The game restarts and Continue starts there.")),
                                   number)},
            {TI("Delete"), TI("Delete"),
             is_undo ? std::string(T("Delete the Undo copy? It moves to the deleted folder (not erased)."))
                     : fmt::format(fmt::runtime(T("Delete game {}? It moves to the savedata-deleted folder (not "
                                                  "erased).")),
                                   number)}};
        const int confirmed = actions.Buttons(tag, list, is_undo || !save->playing ? 2 : 1, practice);
        if (confirmed < 0) {
            return;
        }
        const bool load = confirmed == 0;
        std::printf("Saves page: %s %d chosen\n",
                    is_undo ? (load ? "load the Undo copy" : "delete the Undo copy") : (load ? "load game" : "delete game"),
                    number);
        std::fflush(stdout);
        message.clear();
        const int digit = save->digit; // (the lists are read again below)
        const bool done = is_undo ? (load ? BbSaves::LoadUndo(message) : BbSaves::DeleteUndo(message))
                                  : (load ? BbSaves::LoadGame(digit, message) // (restarts the game when it works)
                                          : BbSaves::DeleteGame(digit, message));
        std::printf("Saves page: %s: %s\n", done ? "done" : "not done", message.c_str());
        std::fflush(stdout);
        refreshed = -10.0;
        if (done && !load) { // the save is gone: the cursor goes back to its row (now Empty; the Undo row: gone)
            actions.to_row = true;
        }
    });
}

// ---- Controls page: the keyboard and mouse bindings and the mouse settings of the launcher's Controls page
// (launcher/uncharted_launcher.py build_controls), in the same input.ini (BB_INPUT_CONFIG, read by src/runtime_pad.c
// load_input). A change is written at once and the game takes the file in again before its next pad read
// (runtime_input_reload): it works straight away. The file's first line says the in-game menu wrote it, and the launcher
// takes those settings over at its next start (import_game_controls). Opened also by the "Keyboard / Mouse" row of the
// games' Options > Controls (antikmewzik's, runtime_exit_menu.c). Guarded by imgui_mutex (the capture: the window thread).

// The actions in the launcher's order (BUTTON_ACTIONS, STICK_ACTIONS, MENU_ACTION) with their default keys ("A|B":
// two) and, the PS4 buttons (the first PadActionCount), their default controller button (SDL's name). The last one
// is this menu's own key (key.menu in input.ini, which the game's own reader passes over): HandleEvent opens and
// closes the menu with it.
struct KeyAction {
    const char* name;
    const char* title;
    const char* keys;
    const char* pad;
};
constexpr KeyAction KeyActions[] = {
    {"cross", N_("Cross ✕"), "Space", "a"},
    {"circle", N_("Circle ○"), "C", "b"},
    {"square", N_("Square □"), "F", "x"},
    {"triangle", N_("Triangle △"), "E", "y"},
    {"l1", "L1", "Q", "leftshoulder"},
    {"r1", "R1", "G", "rightshoulder"},
    {"l2", N_("L2 (aim)"), "Mouse Right", "lefttrigger"},
    {"r2", N_("R2 (fire)"), "Mouse Left", "righttrigger"},
    {"l3", "L3", "Left Shift", "leftstick"},
    {"r3", "R3", "V", "rightstick"},
    {"options", N_("Options"), "Escape|Return", "start"},
    {"touchpad", N_("Touchpad"), "Tab", "back"},
    {"up", N_("D-pad up"), "Up", "dpup"},
    {"down", N_("D-pad down"), "Down", "dpdown"},
    {"left", N_("D-pad left"), "Left|Wheel Up", "dpleft"},
    {"right", N_("D-pad right"), "Right|Wheel Down", "dpright"},
    {"ls_up", N_("Move forward"), "W", nullptr},
    {"ls_down", N_("Move back"), "S", nullptr},
    {"ls_left", N_("Move left"), "A", nullptr},
    {"ls_right", N_("Move right"), "D", nullptr},
    {"rs_up", N_("Look up"), "I", nullptr},
    {"rs_down", N_("Look down"), "K", nullptr},
    {"rs_left", N_("Look left"), "J", nullptr},
    {"rs_right", N_("Look right"), "L", nullptr},
    {"rotate_ccw", N_("Turn valve / wheel counter-clockwise (hold)"), "R", nullptr},
    {"rotate_cw", N_("Turn valve / wheel clockwise (hold)"), "T", nullptr},
    {"walk", N_("Walk (hold with the movement keys)"), "Left Ctrl", nullptr},
    {"menu", N_("In-game menu"), "F1|Insert", nullptr},
};
constexpr int KeyActionCount = int(sizeof(KeyActions) / sizeof(KeyActions[0]));
constexpr int PadActionCount = 16;
constexpr int MenuAction = KeyActionCount - 1;
// The controller's buttons a PS4 button can be given (the launcher's PAD_BUTTONS; input.ini's pad.<action>).
struct PadButton {
    const char* name;
    const char* title;
};
constexpr PadButton PadButtons[] = {
    {"a", N_("A / Cross")},
    {"b", N_("B / Circle")},
    {"x", N_("X / Square")},
    {"y", N_("Y / Triangle")},
    {"leftshoulder", N_("LB / L1")},
    {"rightshoulder", N_("RB / R1")},
    {"lefttrigger", N_("LT / L2")},
    {"righttrigger", N_("RT / R2")},
    {"leftstick", N_("Left stick click / L3")},
    {"rightstick", N_("Right stick click / R3")},
    {"start", N_("Start / Options")},
    {"back", N_("Back / Share")},
    {"touchpad", N_("Touchpad click")},
    {"dpup", N_("D-pad up")},
    {"dpdown", N_("D-pad down")},
    {"dpleft", N_("D-pad left")},
    {"dpright", N_("D-pad right")},
    {"misc1", N_("Share / Mic (misc)")},
    {"paddle1", N_("Paddle 1")},
    {"paddle2", N_("Paddle 2")},
    {"paddle3", N_("Paddle 3")},
    {"paddle4", N_("Paddle 4")},
    {"none", N_("Not assigned")},
};
constexpr int PadButtonCount = int(sizeof(PadButtons) / sizeof(PadButtons[0]));
constexpr const char* GameControlsHeader = "# Uncharted controls (written by the game's in-game menu, Controls page)";

extern "C" void runtime_input_reload(void); // runtime_pad.c

struct ControlsState {
    bool loaded = false;
    std::string path;                         // BB_INPUT_CONFIG ("": the game was not started by the launcher)
    std::vector<std::string> lines;           // the file as read (other settings, the controller's, kept as they are)
    std::string keys[KeyActionCount][2];
    std::string pad[PadActionCount];          // the controller button of each PS4 button ("none": not assigned)
    bool mouse_look = true, invert_y = false;
    float sensitivity = 2.8f, aim = 0.6f, vertical = 1.0f, camera_vertical = 2.0f;
    int walk_speed = 65;
    bool pad_invert_y = false, pad_vibration = true;
    int pad_vibration_strength = 100;
    bool unsaved = false;                     // a change waits to be written (ControlsFlush)
    double changed_at = 0.0;
    int capture_action = -1, capture_slot = 0; // a binding waits for a key (the window thread takes it)
    u64 capture_since_ms = 0;
    std::string message;                      // the last change, or why it was not saved
};
ControlsState controls;

void ControlsCancelCapture() {
    if (controls.capture_action >= 0) {
        controls.capture_action = -1;
        controls.message.clear();
    }
}
std::atomic<bool> controls_tab_request{false}; // the next frame selects the Controls tab (OpenControls)
void ControlsLoad();

/// The key opens and closes the menu (the Controls page's "In-game menu": F1 and Insert unless changed).
bool IsMenuKey(const SDL_KeyboardEvent& key);

void SplitKeys(const std::string& value, std::string out[2]) {
    out[0].clear();
    out[1].clear();
    const size_t bar = value.find('|');
    out[0] = value.substr(0, bar);
    if (bar != std::string::npos) {
        out[1] = value.substr(bar + 1);
    }
    for (int i = 0; i < 2; ++i) {
        while (!out[i].empty() && out[i].back() == ' ') out[i].pop_back();
        while (!out[i].empty() && out[i].front() == ' ') out[i].erase(0, 1);
    }
}

void ControlsDefaults() {
    for (int a = 0; a < KeyActionCount; ++a) {
        SplitKeys(KeyActions[a].keys, controls.keys[a]);
    }
}

/// One key, one binding: a key of this menu is taken from every other action (the menu would take it first anyway).
void ControlsReleaseMenuKeys() {
    for (const std::string& key : controls.keys[MenuAction]) {
        for (int a = 0; a < MenuAction && !key.empty(); ++a) {
            for (std::string& other : controls.keys[a]) {
                if (other == key) {
                    other.clear();
                }
            }
            if (controls.keys[a][0].empty() && !controls.keys[a][1].empty()) {
                controls.keys[a][0].swap(controls.keys[a][1]);
            }
        }
    }
}

// The file (or the defaults the game uses without one, as load_input).
void ControlsLoad() {
    controls = ControlsState{};
    controls.loaded = true;
    ControlsDefaults();
    for (int a = 0; a < PadActionCount; ++a) {
        controls.pad[a] = KeyActions[a].pad;
    }
    bool menu_key_set = false;
    const char* path = std::getenv("BB_INPUT_CONFIG");
    controls.path = path && path[0] ? path : "";
    if (controls.path.empty()) {
        return;
    }
    FILE* f = std::fopen(controls.path.c_str(), "rb");
    if (!f) {
        return;
    }
    char buffer[512];
    while (std::fgets(buffer, sizeof(buffer), f)) {
        std::string line(buffer);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        controls.lines.push_back(line);
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) {
            continue;
        }
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "mouse_look") controls.mouse_look = std::atoi(value.c_str()) != 0;
        else if (key == "mouse_invert_y") controls.invert_y = std::atoi(value.c_str()) != 0;
        else if (key == "mouse_sensitivity") controls.sensitivity = float(std::atof(value.c_str()));
        else if (key == "mouse_aim_sensitivity") controls.aim = float(std::atof(value.c_str()));
        else if (key == "mouse_vertical") controls.vertical = float(std::atof(value.c_str()));
        else if (key == "mouse_camera_vertical") controls.camera_vertical = float(std::atof(value.c_str()));
        else if (key == "walk_speed") controls.walk_speed = std::clamp(std::atoi(value.c_str()), 50, 100);
        else if (key == "pad_invert_y") controls.pad_invert_y = std::atoi(value.c_str()) != 0;
        else if (key == "pad_vibration") controls.pad_vibration = std::atoi(value.c_str()) != 0;
        else if (key == "pad_vibration_strength") {
            controls.pad_vibration_strength = std::clamp(std::atoi(value.c_str()), 0, 100);
        } else if (key.rfind("key.", 0) == 0) {
            for (int a = 0; a < KeyActionCount; ++a) {
                if (key.compare(4, std::string::npos, KeyActions[a].name) == 0) {
                    SplitKeys(value, controls.keys[a]);
                    menu_key_set = menu_key_set || a == MenuAction;
                }
            }
        } else if (key.rfind("pad.", 0) == 0) {
            for (int a = 0; a < PadActionCount; ++a) {
                if (key.compare(4, std::string::npos, KeyActions[a].name) == 0) {
                    controls.pad[a] = value;
                }
            }
        }
    }
    std::fclose(f);
    // A file from before the menu had a key of its own: a default key of the menu (F1, Insert) the player has given
    // to something else stays theirs.
    if (!menu_key_set) {
        for (std::string& key : controls.keys[MenuAction]) {
            for (int a = 0; a < MenuAction; ++a) {
                if (!key.empty() && (controls.keys[a][0] == key || controls.keys[a][1] == key)) {
                    key.clear();
                }
            }
        }
        if (controls.keys[MenuAction][0].empty()) {
            controls.keys[MenuAction][0].swap(controls.keys[MenuAction][1]);
        }
    }
    // as the launcher writes them (its slider ranges)
    controls.sensitivity = std::clamp(controls.sensitivity > 0.0f ? controls.sensitivity : 2.8f, 0.1f, 10.0f);
    controls.aim = std::clamp(controls.aim > 0.0f ? controls.aim : 0.6f, 0.25f, 4.0f);
    controls.vertical = std::clamp(controls.vertical > 0.0f ? controls.vertical : 1.0f, 0.25f, 4.0f);
    controls.camera_vertical = std::clamp(controls.camera_vertical > 0.0f ? controls.camera_vertical : 2.0f, 0.25f, 8.0f);
}

// Writes the file (the lines it had, ours changed or added) and has the game read it again.
void ControlsSave() {
    controls.unsaved = false;
    if (controls.path.empty()) {
        controls.message = T("The game was not started from the launcher (no input.ini): changes are not saved.");
        return;
    }
    std::vector<std::pair<std::string, std::string>> values = {
        {"mouse_look", controls.mouse_look ? "1" : "0"},
        {"mouse_sensitivity", fmt::format("{:.2f}", controls.sensitivity)},
        {"mouse_aim_sensitivity", fmt::format("{:.2f}", controls.aim)},
        {"mouse_vertical", fmt::format("{:.2f}", controls.vertical)},
        {"mouse_camera_vertical", fmt::format("{:.2f}", controls.camera_vertical)},
        {"mouse_invert_y", controls.invert_y ? "1" : "0"},
        {"walk_speed", std::to_string(controls.walk_speed)},
        {"pad_invert_y", controls.pad_invert_y ? "1" : "0"},
        {"pad_vibration", controls.pad_vibration ? "1" : "0"},
        {"pad_vibration_strength", std::to_string(controls.pad_vibration_strength)},
    };
    for (int a = 0; a < PadActionCount; ++a) {
        values.emplace_back(std::string("pad.") + KeyActions[a].name, controls.pad[a]);
    }
    for (int a = 0; a < KeyActionCount; ++a) {
        const std::string& k0 = controls.keys[a][0];
        const std::string& k1 = controls.keys[a][1];
        values.emplace_back(std::string("key.") + KeyActions[a].name,
                            k0.empty() ? k1 : k1.empty() ? k0 : k0 + "|" + k1);
    }
    std::vector<bool> written(values.size(), false);
    std::string text = std::string(GameControlsHeader) + "\n";
    for (const std::string& line : controls.lines) {
        if (line.rfind("# Uncharted controls (written by ", 0) == 0) {
            continue; // (the header, ours or the launcher's: ours goes first; the player's comments stay)
        }
        const size_t eq = line.find('=');
        std::string out = line;
        if (eq != std::string::npos) {
            for (size_t i = 0; i < values.size(); ++i) {
                if (line.compare(0, eq, values[i].first) == 0 && eq == values[i].first.size()) {
                    out = values[i].first + "=" + values[i].second;
                    written[i] = true;
                }
            }
        }
        text += out + "\n";
    }
    for (size_t i = 0; i < values.size(); ++i) {
        if (!written[i]) {
            text += values[i].first + "=" + values[i].second + "\n";
        }
    }
    // tmp + rename, flushed to the disk first: the game and the launcher never read half a file, a power cut leaves
    // the old file or the new one
    if (!BbSettings::WriteWhole(controls.path, text)) {
        controls.message = T("Could not write input.ini.");
        return;
    }
    // the lines as now written, for the next change
    controls.lines.clear();
    size_t start = 0;
    for (size_t end; (end = text.find('\n', start)) != std::string::npos; start = end + 1) {
        controls.lines.push_back(text.substr(start, end - start));
    }
    runtime_input_reload();
    std::printf("Overlay: controls saved to %s\n", controls.path.c_str());
}

// One key for one binding: the key `name` given to `action`'s `slot` is taken from any other action that had it (the
// launcher's rule), and a lone second binding moves to the first place.
void ControlsSetKey(int action, int slot, const std::string& name) {
    if (!name.empty()) {
        for (int a = 0; a < KeyActionCount; ++a) {
            for (int i = 0; i < 2; ++i) {
                if ((a != action || i != slot) && controls.keys[a][i] == name) {
                    controls.keys[a][i].clear();
                }
            }
            if (controls.keys[a][0].empty() && !controls.keys[a][1].empty()) {
                controls.keys[a][0].swap(controls.keys[a][1]);
            }
        }
    }
    controls.keys[action][slot] = name;
    if (controls.keys[action][0].empty() && !controls.keys[action][1].empty()) {
        controls.keys[action][0].swap(controls.keys[action][1]);
    }
    controls.capture_action = -1;
    controls.message = std::string(T(KeyActions[action].title)) + ": " + (name.empty() ? T("binding removed") : name);
    ControlsSave();
}

// The name of a pressed key as input.ini has it (the launcher's names, which runtime_pad.c parse_bind reads): a character
// key by the character the keyboard layout gives it ("Z" on the key labelled Z), any other key by its SDL name ("Left
// Shift", "Keypad 8", "F5"); "" for keys that cannot be bound here.
std::string KeyName(const SDL_KeyboardEvent& key) {
    const char* layout = SDL_GetKeyName(key.key);
    if (layout && layout[0] && !layout[1] && static_cast<unsigned char>(layout[0]) > ' ' &&
        static_cast<unsigned char>(layout[0]) < 127) {
        return std::string(1, char(std::toupper(static_cast<unsigned char>(layout[0]))));
    }
    const char* name = SDL_GetScancodeName(key.scancode);
    return name && name[0] ? name : "";
}

bool IsMenuKey(const SDL_KeyboardEvent& key) {
    if (!controls.loaded) {
        ControlsLoad();
    }
    const std::string name = KeyName(key);
    return !name.empty() && (name == controls.keys[MenuAction][0] || name == controls.keys[MenuAction][1]);
}

// Window thread, while a binding waits for a key: the event is taken (true) as the binding, or as Esc to cancel.
bool ControlsCaptureEvent(const SDL_Event& event) {
    if (controls.capture_action < 0) {
        return false;
    }
    const int action = controls.capture_action, slot = controls.capture_slot;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
        if (event.key.repeat) {
            return true;
        }
        if (event.key.key == SDLK_ESCAPE) {
            controls.capture_action = -1;
            controls.message = T("Cancelled.");
        } else if (event.key.scancode == SDL_SCANCODE_LALT) {
            controls.message = T("Left Alt frees the mouse cursor while held.");
        } else if (const std::string name = KeyName(event.key); !name.empty()) {
            ControlsSetKey(action, slot, name);
        }
        return true;
    case SDL_EVENT_KEY_UP:
        // releases reach ImGui: a capture started from the keyboard (Enter/Space on a box) would leave that key held there,
        // and the next press of it would do nothing. A release does nothing in ImGui on its own.
        return false;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        // (the click that started the capture is over by then: ImGui buttons act on the release; a short grace anyway)
        if (SDL_GetTicks() - controls.capture_since_ms < 150) {
            return true;
        }
        if (action == MenuAction) {
            controls.message = T("The menu opens with a key of the keyboard.");
            return true;
        }
        const char* name = event.button.button == SDL_BUTTON_LEFT     ? "Mouse Left"
                           : event.button.button == SDL_BUTTON_RIGHT  ? "Mouse Right"
                           : event.button.button == SDL_BUTTON_MIDDLE ? "Mouse Middle"
                           : event.button.button == SDL_BUTTON_X1     ? "Mouse 4"
                           : event.button.button == SDL_BUTTON_X2     ? "Mouse 5"
                                                                      : nullptr;
        if (name) {
            ControlsSetKey(action, slot, name);
        }
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_UP:
        // the release of the press just bound (or of the click that started the capture) must not reach ImGui as a click
        return true;
    case SDL_EVENT_MOUSE_WHEEL:
        if (event.wheel.y != 0.0f && action != MenuAction) {
            ControlsSetKey(action, slot, event.wheel.y > 0.0f ? "Wheel Up" : "Wheel Down");
        }
        return true;
    default:
        return false;
    }
}

/// The table's rows of one section of the Controls page (button pictures, the controller in the background).
void ControlsTableRows(const char* section) {
    static const int page = BbOptions::Find("button_prompts")->page;
    const int game = BbSaves::Game();
    for (int i = 0; i < BbOptions::Count(); ++i) {
        const BbOptions::Option& o = BbOptions::At(i);
        if (o.page == page && std::strcmp(o.section, section) == 0 && (!game || (o.games & (1 << (game - 1))))) {
            OptionRow(i);
        }
    }
}

void ControlsPage(float bottom) {
    if (!controls.loaded) {
        ControlsLoad();
    }
    bool changed = false;
    option_lists.Begin();
    BbRows::Begin("##controls", base_scale, bottom);
    if (controls.path.empty()) {
        BbRows::Text(T("The game was not started from the launcher (no input.ini): changes are not saved."), true);
    }
    if (!controls.message.empty()) {
        BbRows::Text(controls.message.c_str());
    }

    BbRows::Group(T("Mouse"));
    changed |= ToggleRow("mouse_look", T("Look around with the mouse"),
                         T("The cursor stays in the game window; hold Left Alt (or switch windows) to free it."),
                         controls.mouse_look);
    // The sliders turn the camera at once (runtime_mouse_set); the file is written a moment after the last change.
    if (SliderRow("mouse_sensitivity", T("Mouse sensitivity"), T("How far the camera turns for a mouse movement."),
                  controls.sensitivity, 0.1f, 10.0f, 0.05f, "%.2f")) {
        runtime_mouse_set(controls.sensitivity, 0.0f, 0.0f);
        changed = true;
    }
    if (SliderRow("mouse_aim", T("Aiming sensitivity"),
                  T("Times the mouse sensitivity while aiming (right mouse button or L2): 1.00 turns as fast as "
                    "looking around, 0.50 half as fast for finer aim."),
                  controls.aim, 0.25f, 4.0f, 0.05f, "%.2f")) {
        runtime_mouse_set(0.0f, controls.aim, 0.0f);
        changed = true;
    }
    if (SliderRow("mouse_vertical", T("Vertical sensitivity"),
                  T("Times the sensitivity for moving the mouse up and down, looking and aiming: 1.00 is the "
                    "same as sideways."),
                  controls.vertical, 0.25f, 4.0f, 0.05f, "%.2f")) {
        runtime_mouse_set(0.0f, 0.0f, controls.vertical);
        changed = true;
    }
    if (SliderRow("mouse_camera", T("Camera up and down"),
                  T("Times the up and down speed of the normal camera only (not while aiming). That camera moves "
                    "up and down along the game’s own arc, as with the right stick, which is slower than turning "
                    "sideways; 2 to 4 brings it close."),
                  controls.camera_vertical, 0.25f, 8.0f, 0.05f, "%.2f")) {
        runtime_mouse_camera_vertical_set(controls.camera_vertical);
        changed = true;
    }
    changed |= ToggleRow("mouse_invert", T("Invert the mouse vertically"), "", controls.invert_y);

    // The bindings: a row per action with its two keys. Cross, Enter or a click on a box, then the key.
    const char* binding_help = T("Cross (A), Enter or a click, then press a key or a mouse button (the wheel counts "
                                 "too); Esc cancels. Left and right choose the first or the second binding; Square "
                                 "(X), Delete or a click on the small x removes it.");
    const auto binding_row = [&](int a, const char* help) {
        const int waiting = controls.capture_action == a ? controls.capture_slot : -1;
        const char* slots[2] = {controls.keys[a][0].c_str(), controls.keys[a][1].c_str()};
        if (waiting >= 0) {
            slots[waiting] = T("Press a key…");
        }
        int slot = 0;
        const int pressed = BbRows::SlotRow(KeyActions[a].name, T(KeyActions[a].title), help, slots, waiting, &slot);
        if (pressed == 2 && controls.capture_action < 0) {
            controls.capture_action = a;
            controls.capture_slot = slot;
            controls.capture_since_ms = SDL_GetTicks();
            controls.message.clear();
        } else if (pressed == 3 && !controls.keys[a][slot].empty()) {
            ControlsSetKey(a, slot, "");
        }
    };
    BbRows::Group(T("Keyboard and mouse buttons"));
    for (int a = 0; a < MenuAction; ++a) {
        binding_row(a, binding_help);
    }
    if (ActionRow("default_keys", T("Default keys"), "")) {
        // (the menu's own key stays: it has its row below)
        std::string menu_keys[2] = {controls.keys[MenuAction][0], controls.keys[MenuAction][1]};
        ControlsDefaults();
        controls.keys[MenuAction][0] = menu_keys[0];
        controls.keys[MenuAction][1] = menu_keys[1];
        ControlsReleaseMenuKeys();
        controls.capture_action = -1;
        controls.message = T("Default keys");
        changed = true;
    }
    float walk = float(controls.walk_speed);
    if (SliderRow("walk_speed", T("Walk speed"),
                  T("How far the walk key pushes the stick. Default is 65%; below about 55% the games do not move the "
                    "character."),
                  walk, 50.0f, 100.0f, 5.0f, "%.0f%%")) {
        controls.walk_speed = int(walk);
        changed = true;
    }

    BbRows::Group(T("Controller"));
    const char* pad_help = T("Which controller button gives each PS4 button (Xbox / PlayStation names).");
    const auto pad_button = [&](int a) { // the controller button of the action, as its place in PadButtons
        int current = PadButtonCount - 1; // "none"
        for (int b = 0; b < PadButtonCount; ++b) {
            if (controls.pad[a] == PadButtons[b].name) {
                current = b;
            }
        }
        return current;
    };
    for (int a = 0; a < PadActionCount; ++a) {
        const int current = pad_button(a);
        BbRows::View view;
        view.value = T(PadButtons[current].title);
        view.arrows = true;
        view.is_default = controls.pad[a] == KeyActions[a].pad;
        const std::string id = std::string("pad.") + KeyActions[a].name;
        option_lists.Tagged(PadListTag + a);
        const int pressed = BbRows::Row(id.c_str(), T(KeyActions[a].title), pad_help, view, nullptr, nullptr);
        if (pressed == 2) {
            option_lists.Chosen(PadListTag + a); // the buttons as a list in the pane
        }
        const int next = pressed == 1 || pressed == -1 ? current + pressed : -1;
        if (next >= 0 && next < PadButtonCount && next != current) {
            controls.pad[a] = PadButtons[next].name;
            changed = true;
        }
    }
    if (ActionRow("default_pad", T("Default controller buttons"), "")) {
        for (int a = 0; a < PadActionCount; ++a) {
            controls.pad[a] = KeyActions[a].pad;
        }
        controls.message = T("Default controller buttons");
        changed = true;
    }
    changed |= ToggleRow("pad_invert", T("Invert the right stick vertically"), "", controls.pad_invert_y);
    ControlsTableRows("Controller");

    BbRows::Group(T("Vibration"));
    changed |= ToggleRow("pad_vibration", T("Controller vibration"), "", controls.pad_vibration);
    float strength = float(controls.pad_vibration_strength);
    if (SliderRow("pad_vibration_strength", T("Vibration intensity"), "", strength, 0.0f, 100.0f, 5.0f, "%.0f%%")) {
        controls.pad_vibration_strength = int(strength);
        changed = true;
    }

    BbRows::Group(T("Button pictures"));
    ControlsTableRows("Button pictures");

    BbRows::Group(T("Menu"));
    binding_row(MenuAction, T("The key that opens and closes this menu; L3 + R3 on the controller does too, unless "
                              "that is turned off in the Controller group. Cross (A), Enter or a click, then press the key; Esc "
                              "cancels."));
    option_lists.EndRows();
    // The pane: the controller buttons as a list for a controller row, else what a row of the table has there.
    BbRows::End([&] {
        const int tag = option_lists.Shown();
        if (tag < PadListTag || tag >= PadListTag + PadActionCount) {
            OptionPane(tag);
            return;
        }
        const int a = tag - PadListTag, current = pad_button(a);
        const int picked = option_lists.List(tag, PadButtonCount, current, [](int b) {
            PaneActions::Entry entry;
            entry.name = T(PadButtons[b].title);
            return entry;
        });
        if (picked >= 0 && picked != current) {
            controls.pad[a] = PadButtons[picked].name;
            changed = true;
        }
    });

    // A binding that waits for its key: Circle (B) cancels as Esc does (the keyboard's keys go to the binding).
    if (controls.capture_action >= 0 && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
        controls.capture_action = -1;
        controls.message = T("Cancelled.");
    }
    if (changed) {
        controls.unsaved = true;
        controls.changed_at = ImGui::GetTime();
    }
    // The file is written a moment after the last change (a held slider would write it at every step), and when the
    // menu closes (ControlsFlush).
    if (controls.unsaved && ImGui::GetTime() - controls.changed_at > 0.4) {
        ControlsFlush();
    }
}

void ControlsFlush() {
    if (controls.unsaved) {
        controls.unsaved = false;
        ControlsSave();
    }
}

// Diagnosis and tuning of the anti-aliasing, kept out of the way: the defaults are right for the three games.
void DeveloperOptions(BbSettings::Values& s) {
    const bool upscaler_on = s.upscaler != BbSettings::UpscalerOff;
    ImGui::Dummy(ImVec2(0.0f, 6.0f * base_scale));
    if (!ImGui::CollapsingHeader(TI("Developer options"))) {
        return;
    }
    Checkbox(TI("Sub-pixel jitter"), s.jitter);
    Hint(T("Each frame the scene shifts by a fraction of a pixel and the anti-aliasing gathers "
           "detail from several frames. Off: smoothing from the history only."));
    Checkbox(TI("Sharpening pass"), s.sharpen);
    if (BbSettings::IsFsr4(s.upscaler)) {
        Checkbox(TI("FSR 4: auto exposure"), s.fsr4_auto_exposure);
        Checkbox(TI("FSR 4: inverted jitter sign"), s.fsr4_invert_jitter);
    }
    const bool taa = s.upscaler == BbSettings::UpscalerTaa;
    ImGui::BeginDisabled(taa || !upscaler_on);
    Checkbox(TI("Reactive mask"), s.reactive);
    Hint(T("Marks transparent effects (particles, haze) so the upscaler relies less on past "
           "frames: fewer trails behind effects, more shimmer under them."));
    ImGui::BeginDisabled(!s.reactive);
    Slider(TI("Mask scale"), s.reactive_scale, 0.0f, 4.0f);
    Slider(TI("Mask threshold"), s.reactive_threshold, 0.0f, 1.0f);
    Slider(TI("Mask maximum"), s.reactive_max, 0.0f, 1.0f);
    bool show_mask = s.debug_view == BbSettings::DebugReactive;
    if (ImGui::Checkbox(TI("Show the mask"), &show_mask)) {
        s.debug_view = show_mask ? BbSettings::DebugReactive : BbSettings::DebugNone;
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    bool show_motion = s.debug_view == BbSettings::DebugMotion;
    if (ImGui::Checkbox(TI("Show the motion vectors"), &show_motion)) {
        s.debug_view = show_motion ? BbSettings::DebugMotion : BbSettings::DebugNone;
    }
    Hint(T("Red/green: horizontal/vertical motion (8 pixels = full brightness); blue: an exact "
           "object vector."));
}

// ---- The menu: one window over the dimmed game, its pages as tabs. The options pages are rows of the options table
// (bbport_options.h) in two panes (bbport_menu_rows.h); Controls, Checkpoints and Saves are the pages above.
// The layout (the centred window, the title line, the tab bar with L1 / R1 and Q / E, the bottom row, the first row
// taking the cursor on a new page) follows the TOTK PC recomp's runtime/ui/menu.cpp layout_menu
// (https://github.com/valentderah/totk-pc-recomp @ 3c5ae12, MIT, Copyright (c) 2026 Valiantsin Dzerakh; its look
// after SavageWindRecomp's menu.mm, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors,
// Copyright (c) 2026 Peiikai). See bbport_menu_rows.cpp for the licence text.

int menu_tab = 0;           // the page shown
int page_list_click_frame = -10; // the frame a page's name (the list, Classic's tabs) was clicked: no sound for it
int menu_tab_request = -1;  // a page to switch to on the next frame
bool menu_focus_first = false; // the page's first row takes the cursor (the menu opened, the page changed)
bool save_failed = false;
// The footer's question, standing in the footer line instead of its buttons: 1 Restart now?, 2 Quit?; 0 none.
int footer_ask = 0;
// The footer's item the cursor goes to when it is next drawn: 1 Apply and restart the game, 2 Quit game, 3 the
// question's Cancel; 0 none. footer_cursor_shown: the cursor shows there (false: the mouse is in use, it stays
// hidden).
int footer_cursor = 0;
bool footer_cursor_shown = true;

/// Why a value of a list cannot be chosen on this PC (null: it can): BbOptions::Unavailable's answer, translated.
const char* ValueProblem(const BbOptions::Option& o, int index) {
    const char* reason = BbOptions::Unavailable(o, index);
    return reason ? T(reason) : nullptr;
}

/// A value of a list that can be chosen but waits for a restart of the game (null: it applies at once, or the option
/// is a restart option anyway): an upscaler that takes the picture in the other order than this session was started
/// for (BbSettings::UpscalerSwitchLive).
const char* ValueWaits(const BbOptions::Option& o, int index) {
    if (std::strcmp(o.key, "upscaler") != 0) {
        return nullptr;
    }
    for (int u = 0; u < BbSettings::UpscalerCount; ++u) {
        if (std::strcmp(o.values[index], BbSettings::UpscalerName(u)) == 0 && !BbSettings::UpscalerSwitchLive(u)) {
            return T("— after restarting the game");
        }
    }
    return nullptr;
}

// The text row being typed in (OptionRow): its option's index in the table (-1 none), the text, the frame it was
// last drawn, and whether its text box has started.
int text_row = -1, text_row_frame = -10;
bool text_row_started = false;
char text_row_text[64];

/// One option of the table (its index there) as a row. A list's values are in the description pane (OptionPane):
/// left and right step through them, Cross, Enter or a click moves the cursor there. A text is typed in the row
/// itself, where its value stands (BbRows::EditValue): Cross, Enter or a click starts, Enter saves, Esc or Circle
/// keeps the old text.
void OptionRow(int index) {
    const BbOptions::Option& o = BbOptions::At(index);
    const int frame = ImGui::GetFrameCount();
    if (text_row >= 0 && frame - text_row_frame > 1) { // (its page was left meanwhile)
        text_row = -1;
    }
    const bool typing = text_row == index;
    const std::string value = BbOptions::Value(o);
    const char* fixed = BbOptions::FixedBy(o);
    const std::string fixed_note =
        fixed ? fmt::format(fmt::runtime(T("Set by the environment: {}")), fixed) : std::string();
    // A restart option carries a small round arrow; the words only once its value differs from the running one (and
    // in the description).
    const bool pending = BbOptions::Pending(o);
    const char* left = pending ? T("Applies after restarting the game") : nullptr;
    std::string desc = T(o.desc);
    if (!o.live || pending) {
        desc += desc.empty() ? "" : "\n\n";
        desc += T("Applies after restarting the game");
    }
    BbRows::View view;
    view.restart = !o.live || pending;
    view.pending = pending;
    view.is_default = BbOptions::IsDefault(o);
    char shown[64];
    int current = -1;
    switch (o.type) {
    case BbOptions::Toggle:
        view.value = value == "1" ? T("On") : T("Off");
        break;
    case BbOptions::Choice:
        for (int i = 0; i < o.count; ++i) {
            if (value == o.values[i]) {
                current = i;
            }
        }
        view.value = current >= 0 ? T(o.names[current]) : value.c_str();
        view.arrows = true;
        if (current >= 0) {
            view.note = ValueProblem(o, current);
        }
        break;
    case BbOptions::Slider:
        std::snprintf(shown, sizeof(shown), o.format, std::atof(value.c_str()));
        view.value = shown;
        view.arrows = true;
        break;
    case BbOptions::Text:
        view.value = typing ? "" : value.empty() ? "-" : value.c_str(); // (typed: the text box stands there)
        break;
    }
    option_lists.Tagged(index);
    // An option that cannot be used now (BbOptions::Unavailable) is greyed like one the environment fixes: it can
    // still be selected, so the pane says why, and takes no change.
    const char* unavailable = fixed ? nullptr : BbOptions::Unavailable(o);
    const int step = BbRows::Row(o.key, T(o.label), desc.c_str(), view, left,
                                 fixed ? fixed_note.c_str() : unavailable ? T(unavailable) : nullptr);
    if (typing) {
        text_row_frame = page_keys_frame = frame; // (Esc, Circle and the letters are the text's)
        const int ended = BbRows::EditValue(text_row_text, sizeof(text_row_text), !text_row_started);
        text_row_started = true;
        if (ended != 0) {
            text_row = -1;
            if (ended > 0) {
                BbOptions::Set(o, text_row_text);
            }
            BbMenuSound::Play(ended > 0 ? BbMenuSound::Select : BbMenuSound::Back);
        }
        return;
    }
    if (step) {
        switch (o.type) {
        case BbOptions::Toggle:
            BbOptions::Set(o, value == "1" ? "0" : "1");
            break;
        case BbOptions::Choice:
            if (step == 2 && o.count == 2) {
                // Two values: Cross, Enter or a click takes the other one at once, like a switch (no list).
                const int other = current == 0 ? 1 : 0;
                if (!ValueProblem(o, other)) {
                    BbOptions::Set(o, o.values[other]);
                }
            } else if (step == 2) {
                option_lists.Chosen(index); // three or more: the cursor goes to the values in the pane
            } else if (o.count > 0) {
                // Left and right: the next value that way, stopping at the ends. Values this PC cannot use are
                // passed over.
                int next = current;
                for (int tries = 0; tries < o.count; ++tries) {
                    next += step;
                    if (next < 0 || next >= o.count) {
                        next = current;
                        break;
                    }
                    if (!ValueProblem(o, next)) {
                        break;
                    }
                }
                if (next >= 0 && next != current && !ValueProblem(o, next)) {
                    BbOptions::Set(o, o.values[next]);
                }
            }
            break;
        case BbOptions::Slider: {
            const double now = std::atof(value.c_str()), unit = o.step;
            // held: ten steps at a time over a long range
            const int steps = BbRows::Held() && (o.hi - o.lo) > 40.0f * o.step ? 10 : 1;
            double next = std::round(now / unit) * unit + (step == 2 ? unit : step * unit * steps);
            if (step == 2 && next > o.hi + unit * 0.01) {
                next = o.lo; // Cross / a click past the top goes round
            }
            BbOptions::Set(o, BbOptions::Number(std::clamp(next, double(o.lo), double(o.hi))));
            break;
        }
        case BbOptions::Text:
            if (step == 2) { // typed in the row from the next frame on
                text_row = index;
                text_row_frame = frame;
                text_row_started = false;
                std::snprintf(text_row_text, sizeof(text_row_text), "%s", value.c_str());
                option_lists.Leave();
            }
            break;
        }
    }
}

/// The description pane of the options table's row `index` (PaneActions::Shown of option_lists; -1 or another
/// page's tag: nothing): a list's values, each with what holds for it on this PC (ValueProblem: it cannot be chosen;
/// ValueWaits), the one in use marked; for a text how it is typed.
void OptionPane(int index) {
    if (index < 0 || index >= BbOptions::Count()) {
        return;
    }
    const BbOptions::Option& o = BbOptions::At(index);
    if (o.type == BbOptions::Text) {
        ImGui::Dummy(ImVec2(0.0f, 8.0f * base_scale));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(BbMenuStyle::Dim, "%s", T("Type on the keyboard: Enter saves, Esc cancels."));
        ImGui::PopTextWrapPos();
        return;
    }
    const bool toggle = o.type == BbOptions::Toggle;
    if ((!toggle && (o.type != BbOptions::Choice || o.count <= 0)) || BbOptions::FixedBy(o) ||
        BbOptions::Unavailable(o)) {
        return;
    }
    const std::string& value = BbOptions::Value(o);
    int current = -1;
    for (int i = 0; i < o.count; ++i) {
        if (value == o.values[i]) {
            current = i;
        }
    }
    if (toggle || o.count == 2) {
        // A switch (On / Off, or two values): the row itself changes it, so the pane only shows both values, the
        // one in use marked as in a list; the controller's cursor has nothing to stop at here.
        const float scale = base_scale;
        ImGui::Dummy(ImVec2(0.0f, 8.0f * scale));
        ImGui::Indent(10.0f * scale);
        for (int i = 0; i < 2; ++i) {
            // (a toggle's lines: On, then Off)
            const bool in_use = toggle ? (value == "1") == (i == 0) : i == current;
            const char* name = toggle ? (i == 0 ? T("On") : T("Off")) : T(o.names[i]);
            const char* problem = toggle ? nullptr : ValueProblem(o, i);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::PushTextWrapPos(0.0f); // (a long value wraps at the pane's edge)
            ImGui::TextColored(in_use ? BbMenuStyle::TextColor : problem ? BbMenuStyle::Dim : BbMenuStyle::Sand, "%s", name);
            ImGui::PopTextWrapPos();
            if (in_use) {
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImVec2(at.x - 10.0f * scale, at.y + 2.0f * scale),
                    ImVec2(at.x - 6.0f * scale, ImGui::GetItemRectMax().y - 2.0f * scale),
                    BbMenuStyle::U32(BbMenuStyle::Accent), 2.0f * scale);
            }
            if (const char* note = problem ? problem : toggle ? nullptr : ValueWaits(o, i)) {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(problem ? BbMenuStyle::Dim : BbMenuStyle::Warn, "%s", note);
                ImGui::PopTextWrapPos();
            }
        }
        ImGui::Unindent(10.0f * scale);
        return;
    }
    const int picked = option_lists.List(index, o.count, current, [&](int i) {
        PaneActions::Entry entry;
        entry.name = T(o.names[i]);
        const char* problem = ValueProblem(o, i);
        entry.off = problem != nullptr;
        entry.note = problem ? problem : ValueWaits(o, i);
        return entry;
    });
    if (picked >= 0) {
        BbOptions::Set(o, o.values[picked]);
    }
}

/// One page of the options table: its sections and rows for the running game, then what the page has besides.
void OptionsPage(int page, float bottom) {
    auto& s = BbSettings::Get();
    static const int antialiasing_page = BbOptions::Find("upscaler")->page;
    static const int hdr_page = BbOptions::Find("hdr")->page;
    static const int graphics_page = BbOptions::Find("render_resolution")->page;
    ImGui::PushID(page);
    option_lists.Begin();
    BbRows::Begin("##options", base_scale, bottom);
    if (page == graphics_page) {
        std::string rendering = fmt::format(fmt::runtime(T("Rendering {}")), RenderSizeText());
        // A fullscreen picture below the screen's size (Fullscreen resolution): its size and the screen it is scaled to.
        if (int ow, oh, sw, sh; BbWindowPicture(ow, oh, sw, sh)) {
            rendering += fmt::format(" -> {}x{} -> {}x{}", ow, oh, sw, sh);
        }
        BbRows::Text(rendering.c_str());
    }
    const int game = BbSaves::Game(); // 1, 2, 3; 0: the collection's menu (every game's rows)
    const char* section = nullptr;
    for (int i = 0; i < BbOptions::Count(); ++i) {
        const BbOptions::Option& o = BbOptions::At(i);
        if (o.page != page || (game && !(o.games & (1 << (game - 1)))) || !BbOptions::Shown(o)) {
            continue;
        }
        if (!section || std::strcmp(section, o.section) != 0) {
            section = o.section;
            BbRows::Group(T(section));
        }
        OptionRow(i);
    }
    option_lists.EndRows();
    if (page == antialiasing_page) {
        if (const char* problem = s.dlss_problem.load(); problem && s.upscaler == BbSettings::UpscalerDlss) {
            ImGui::TextColored(BbMenuStyle::Bad, "DLSS: %s", T(problem));
        }
        if (const char* problem = s.xess_problem.load(); problem && s.upscaler == BbSettings::UpscalerXess) {
            ImGui::TextColored(BbMenuStyle::Bad, "XeSS: %s", T(problem));
        }
        if (const char* problem = s.fsr4_problem.load()) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(BbMenuStyle::Bad, T("FSR 4 unavailable: %s"), T(problem));
            ImGui::PopTextWrapPos();
        }
        if (const char* problem = s.frame_gen_problem.load()) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(BbMenuStyle::Bad, "%s", T(problem));
            ImGui::PopTextWrapPos();
        }
        DeveloperOptions(s);
    }
    if (page == hdr_page) {
        HdrSection(s);
    }
    BbRows::End([] { OptionPane(option_lists.Shown()); });
    ImGui::PopID();
}

void Menu() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float scale = base_scale;
    const ImVec2 screen = viewport->WorkSize;
    ImGui::GetBackgroundDrawList()->AddRectFilled(viewport->WorkPos,
                                                  ImVec2(viewport->WorkPos.x + screen.x, viewport->WorkPos.y + screen.y),
                                                  IM_COL32(0, 0, 0, 185));
    // One window in the middle: most of a 16:9 screen, the same size in the middle of a wider one.
    const float width = std::min(screen.x * 0.88f, 1400.0f * scale), height = std::min(screen.y * 0.86f, 820.0f * scale);
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + screen.x * 0.5f, viewport->WorkPos.y + screen.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
    ImGui::Begin("##menu", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    BbMenuStyle::Ground(scale);
    // The styles with the page list are in the game's own font where the game files gave it (TakeMenuStyle).
    const bool page_list = BbMenuStyle::PageList();
    ImGui::PushFont(page_list ? game_font : nullptr, 22.0f);
    // Circle, Esc and the page keys are not the menu's while something of it has them: a text is typed, a key
    // binding waits for its key, a row's buttons or list have the cursor (page_keys_frame), the footer asks.
    const int frame = ImGui::GetFrameCount();
    const bool typing = ImGui::GetIO().WantTextInput || controls.capture_action >= 0 ||
                        frame - page_keys_frame <= 1 || footer_ask != 0;

    // The sheet's edges (the title line, the footer) are the paper's darkest parts in the Journal style: what stands
    // there is written in the rows' dark ink, not in the accent or the faded colour of the dark styles.
    const bool paper = BbMenuStyle::Current() == BbMenuStyle::Journal;
    const ImVec4 title_colour = paper ? BbMenuStyle::TextColor : BbMenuStyle::Accent;
    const ImVec4 edge_colour = paper ? BbMenuStyle::Sand : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    ImGui::PushFont(nullptr, 28.0f);
    ImGui::TextColored(title_colour, "%s", T("Uncharted — settings"));
    ImGui::PopFont();
    UpdateGameStats();
    char stats[96];
    std::snprintf(stats, sizeof(stats), T("%.0f FPS  (%.1f ms)   1%% low %.0f"), game_fps,
                  game_fps > 0.0f ? 1000.0f / game_fps : 0.0f, game_low_fps);
    ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - ImGui::CalcTextSize(stats).x);
    ImGui::TextColored(edge_colour, "%s", stats);

    // The pages: the options table's, then Controls, and with a game running Checkpoints and Saves.
    struct Tab {
        const char* name;
        int options_page; // -1: not a page of the table
        void (*draw)(float bottom);
    };
    std::vector<Tab> tabs;
    // (Controls: the table's page of that name, whose rows ControlsPage shows among its own)
    static const int controls_page = BbOptions::Find("button_prompts")->page;
    int controls_tab = 0;
    for (int page = 0; page < BbOptions::PageCount(); ++page) {
        if (page == controls_page) {
            controls_tab = int(tabs.size());
            tabs.push_back({BbOptions::PageName(page), -1, ControlsPage});
        } else {
            tabs.push_back({BbOptions::PageName(page), page, nullptr});
        }
    }
    if (BbSaves::Game()) {
        // Checkpoints and Saves: Uncharted 1, 2 and 3 (the collection's menu has no campaign save).
        tabs.push_back({N_("Checkpoints"), -1, CheckpointsPage});
        tabs.push_back({N_("Saves"), -1, SavesPage});
    }
    const int count = int(tabs.size());
    if (controls_tab_request.exchange(false)) {
        menu_tab_request = controls_tab; // (the games' Options > Controls > Keyboard / Mouse)
    }
    if (!typing) {
        const int step = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false)   ? 1
                         : ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false) ? -1
                                                                                                                     : 0;
        if (step) {
            menu_tab_request = (std::min(menu_tab, count - 1) + step + count) % count;
        }
    }
    if (menu_tab_request >= count) {
        menu_tab_request = -1;
    }
    if (menu_tab_request >= 0) {
        menu_focus_first = true;
    }

    const ImGuiStyle& style = ImGui::GetStyle();
    const float bottom = ImGui::GetFrameHeight() + style.ItemSpacing.y * 2.0f;
    const auto page = [&](int k) {
        if (menu_focus_first && menu_tab_request < 0) {
            BbRows::FocusFirst();
            menu_focus_first = false;
        }
        if (tabs[k].options_page >= 0) {
            OptionsPage(tabs[k].options_page, bottom);
        } else {
            tabs[k].draw(bottom);
        }
    };
    if (page_list) {
        // Uncharted, Journal: the pages as a list on the left (as the games' own menus), the page beside it: its rows
        // and their description (three columns; in a narrow window the description goes under the rows,
        // BbRows::Begin). The list is no stop of the controller's cursor: L1 / R1 and Q / E change the page, a click
        // too (taken over on the next frame, like a request from the keys).
        if (menu_tab_request >= 0) {
            menu_tab = menu_tab_request;
            menu_tab_request = -1;
        }
        menu_tab = std::min(menu_tab, count - 1);
        ImVec2 room = ImGui::GetContentRegionAvail();
        room.y -= bottom;
        const float list_width = std::floor(std::clamp(room.x * 0.22f, 150.0f * scale, 290.0f * scale));
        ImGui::BeginChild("##pagelist", ImVec2(list_width, room.y), ImGuiChildFlags_None, ImGuiWindowFlags_NoNav);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 2.0f * scale));
        ImGui::PushFont(nullptr, 24.0f);
        for (int k = 0; k < count; ++k) {
            const std::string id = fmt::format("##page{}", k);
            if (BbMenuStyle::Page(id.c_str(), T(tabs[k].name), k == menu_tab, scale)) {
                page_list_click_frame = ImGui::GetFrameCount(); // (the list of pages is silent: the sounds, below)
                if (k != menu_tab) {
                    menu_tab_request = k;
                }
            }
        }
        ImGui::PopFont();
        ImGui::PopStyleVar();
        ImGui::EndChild();
        ImGui::SameLine(0.0f, 22.0f * scale);
        ImGui::BeginGroup();
        ImGui::PushID(menu_tab);
        page(menu_tab);
        ImGui::PopID();
        ImGui::EndGroup();
    } else if (const ImVec2 tabs_at = ImGui::GetCursorScreenPos();
               ImGui::BeginTabBar("##pages", ImGuiTabBarFlags_NoTabListScrollingButtons)) {
        // Classic: the pages as tabs along the top. (A click on them is silent, as on the list of pages.)
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            ImGui::IsMouseHoveringRect(tabs_at, ImVec2(tabs_at.x + ImGui::GetContentRegionAvail().x,
                                                       tabs_at.y + ImGui::GetFrameHeight()))) {
            page_list_click_frame = ImGui::GetFrameCount();
        }
        for (int k = 0; k < count; ++k) {
            const std::string label = fmt::format("  {}  ###tab{}", T(tabs[k].name), k);
            if (!ImGui::BeginTabItem(label.c_str(), nullptr,
                                     menu_tab_request == k ? ImGuiTabItemFlags_SetSelected : 0)) {
                continue;
            }
            if (menu_tab != k) {
                menu_tab = k;
                menu_focus_first = true; // (a tab clicked)
            }
            ImGui::Spacing();
            page(k);
            ImGui::EndTabItem();
        }
        menu_tab_request = -1;
        ImGui::EndTabBar();
    }
    if (tabs[std::min(menu_tab, count - 1)].draw != ControlsPage && controls.capture_action >= 0) {
        controls.capture_action = -1; // (the Controls page was left while a binding waited for its key)
    }

    // The bottom row: what waits for a restart on the left, Continue and Quit on the right. Apply and restart the
    // game and Quit game ask first, in this line: the question with Cancel (under the cursor) and the other button
    // stands in the pressed button's place, Restart's from the left edge, Quit's up to the right edge, and the rest
    // of the line is away meanwhile. Cancel, Circle or Esc bring the line back, the cursor on the button pressed.
    ImGui::Spacing();
    const float y = ImGui::GetCursorPosY();
    const int pending = BbOptions::PendingCount();
    static int footer_frame = -10;
    if (frame - footer_frame > 1 || (footer_ask == 1 && (save_failed || !pending))) {
        footer_ask = 0; // (the menu was closed meanwhile; nothing waits for a restart any more)
    }
    footer_frame = frame;
    const auto cursor_here = [&](int item) { // the next item is the footer's `item`: the cursor goes there if asked
        if (footer_cursor != item) {
            return;
        }
        if (footer_cursor_shown) {
            CursorHere();
        } else {
            ImGui::SetKeyboardFocusHere();
            cursor_placed_frame = frame;
        }
    };
    bool close = false;
    int ask = 0;    // the button pressed that asks first: 1 Apply and restart the game, 2 Quit game
    int answer = 0; // the question's: 1 its other button, -1 Cancel
    if (footer_ask) {
        const bool quitting = footer_ask == 2;
        const char* question = quitting ? T("Quit the game? Progress since the last checkpoint is lost.")
                                        : T("Restart now? Continue goes on from your last checkpoint.");
        const char* cancel = TI("Cancel");
        const char* yes = quitting ? TI("Quit game") : TI("Restart");
        const float buttons = ImGui::CalcTextSize(cancel, nullptr, true).x + ImGui::CalcTextSize(yes, nullptr, true).x +
                              style.FramePadding.x * 4.0f + style.ItemSpacing.x * 2.0f;
        const float left = style.WindowPadding.x, right = ImGui::GetWindowWidth() - style.WindowPadding.x;
        // (a question longer than the line is cut at its end, the buttons stay)
        const float text_width = std::max(0.0f, std::min(ImGui::CalcTextSize(question).x, right - left - buttons));
        ImGui::SetCursorPos(ImVec2(quitting ? right - buttons - text_width : left, y));
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(text_width, ImGui::GetFrameHeight()));
        const ImVec4 clip(at.x, at.y, at.x + text_width, at.y + ImGui::GetFrameHeight());
        ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                                            ImVec2(at.x, at.y + style.FramePadding.y),
                                            BbMenuStyle::U32(BbMenuStyle::Warn), question, nullptr, 0.0f, &clip);
        ImGui::SameLine();
        ImGui::PushID("##ask"); // (Quit game is the footer's button and the question's: two widgets)
        cursor_here(3);
        if (ImGui::Button(cancel)) {
            answer = -1;
        }
        ImGui::SameLine();
        if (ImGui::Button(yes)) {
            answer = 1;
        }
        ImGui::PopID();
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
            answer = -1;
            BbMenuSound::Play(BbMenuSound::Back); // (back without a choice)
        }
    } else {
        if (save_failed) {
            ImGui::SetCursorPosY(y + style.FramePadding.y);
            ImGui::TextColored(BbMenuStyle::Bad, "%s",
                               T("The settings file could not be written: changes hold until the game ends."));
        } else if (pending) {
            cursor_here(1);
            if (ImGui::Button(TI("Apply and restart the game"))) {
                ask = 1;
            }
            ImGui::SameLine();
            const std::string waiting =
                fmt::format(fmt::runtime(pending == 1 ? T("{} change applies after restarting the game")
                                                      : T("{} changes apply after restarting the game")),
                            pending);
            ImGui::TextColored(BbMenuStyle::Warn, "%s", waiting.c_str());
        } else {
            ImGui::SetCursorPosY(y + style.FramePadding.y);
            // (the Checkpoints page: its rows act at once, right leads to a row's buttons)
            const bool checkpoints = tabs[std::min(menu_tab, count - 1)].draw == CheckpointsPage;
            ImGui::TextColored(edge_colour, "%s",
                               checkpoints
                                   ? T("L1 / R1 or Q / E: page    Cross (A) ×2 or double-click: go there    Right: more    Circle (B) or Esc: close")
                                   : T("L1 / R1 or Q / E: page    Left / Right: change    Circle (B) or Esc: close"));
        }
        const char* resume = TI("Continue");
        const char* quit = TI("Quit game");
        const float button =
            std::max(ImGui::CalcTextSize(resume, nullptr, true).x, ImGui::CalcTextSize(quit, nullptr, true).x) +
            style.FramePadding.x * 4.0f;
        ImGui::SetCursorPos(
            ImVec2(ImGui::GetWindowWidth() - style.WindowPadding.x - button * 2.0f - style.ItemSpacing.x, y));
        close = ImGui::Button(resume, ImVec2(button, 0.0f));
        ImGui::SameLine();
        cursor_here(2);
        if (ImGui::Button(quit, ImVec2(button, 0.0f))) {
            ask = 2;
        }
    }
    footer_cursor = 0; // (taken, or its item is not in the line)
    if (ask) {
        footer_ask = ask;
        footer_cursor = 3;
        footer_cursor_shown = true;
    } else if (answer < 0) {
        footer_cursor = footer_ask;
        footer_cursor_shown = ImGui::GetCurrentContext()->NavCursorVisible;
        footer_ask = 0;
    } else if (answer > 0 && footer_ask == 1) {
        BbOptions::Restart();
    } else if (answer > 0) {
        // On a thread of its own, like the games' own Quit: it first saves the shader files still waiting, while
        // this thread goes on showing frames (the window's title says how many are left).
        footer_ask = 0;
        BbOptions::SaveTick(true);
        std::thread([] { runtime_quit(0); }).detach();
        close = true;
    }
    if (!typing &&
        (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))) {
        close = true;
    }
    ImGui::PopFont();
    ImGui::End();
    if (dirty) { // a setting outside the table changed (the HDR section, the developer options)
        dirty = false;
        BbOptions::Touch();
    }
    save_failed = !BbOptions::SaveTick(false);
    // The menu's sounds (bbport_menusound.h), from what ImGui itself knows, so every row, button and list entry of
    // every page has them: the cursor moved to another item by the player (not put there by the menu: into the
    // pane, back on the row), an item activated (Cross, Enter, a click: a row, a button, a value chosen), another
    // page. Back is asked for where it happens: Circle or Esc from a row's buttons, list or question, from the
    // footer's question, from a text typed (PaneActions, the footer, OptionRow). A stepped value is BbRows' (it
    // knows the step); opening and closing are SetOpen's. One sound per frame: BbMenuSound prefers the more telling
    // one. The list of pages is silent: no sound for a click on a page's name, none for the page changing (by a
    // click, L1 / R1 or Q / E): the games' "l2-button" sound (BbMenuSound::Page) is not played by the menu.
    {
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        static ImGuiID focus = 0;
        if (g.NavCursorVisible && g.NavId != 0 && focus != 0 && g.NavId != focus && frame - cursor_placed_frame > 1) {
            BbMenuSound::Play(BbMenuSound::Move);
        }
        focus = g.NavId;
        if (g.NavActivateId != 0 || (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && g.HoveredId != 0 &&
                                     page_list_click_frame != ImGui::GetFrameCount())) {
            BbMenuSound::Play(BbMenuSound::Select);
        }
    }
    if (close) {
        SetOpen(false);
    }
    BbMenuSound::EndFrame();
}

// The game's text dialog: what is typed, and how to finish (keyboard or controller).
void TextEntryBox() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.42f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(viewport->WorkSize.x * 0.32f, 0.0f),
                                        ImVec2(viewport->WorkSize.x * 0.8f, FLT_MAX));
    ImGui::SetNextWindowBgAlpha(0.92f);
    ImGui::Begin("##text_entry", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextColored(ImVec4(0.85f, 0.72f, 0.45f, 1.0f), "%s", text_entry_prompt.c_str());
    ImGui::Separator();
    ImGui::SetWindowFontScale(1.4f);
    ImGui::Text("%s_", text_entry_text.c_str());
    ImGui::SetWindowFontScale(1.0f);
    ImGui::Separator();
    TextGrey(T("Keyboard: type, Backspace to erase, Enter = OK, Esc = cancel"));
    TextGrey(T("Controller: Cross (A) = OK, Circle (B) = cancel"));
    ImGui::End();
}

// ---- Trophy notices (NotifyTrophy): the console's "trophy earned" box, one at a time ----------
struct Toast {
    int grade = 4;
    std::string game, name;
    std::vector<unsigned char> png;
};
std::mutex toast_mutex;
std::deque<Toast> toast_queue;       // guarded by toast_mutex
std::atomic<bool> toast_busy{false}; // something is queued or on screen
bool toast_on = false;
Toast toast_now;
std::chrono::steady_clock::time_point toast_start;
ImTextureData* toast_icon = nullptr; // one 256x256 texture, rewritten for every notice
ImVec2 toast_icon_uv{1.0f, 1.0f};
constexpr float ToastSeconds = 6.0f;
constexpr int ToastIconSize = 256;

// 8-bit RGB/RGBA PNG without interlacing (what the trophy packs hold) to RGBA.
bool DecodePng(const std::vector<unsigned char>& png, std::vector<unsigned char>& rgba, int& width,
               int& height, int max_width = ToastIconSize, int max_height = ToastIconSize) {
    static const unsigned char signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (png.size() < 33 || std::memcmp(png.data(), signature, 8) != 0) {
        return false;
    }
    const auto be32 = [](const unsigned char* p) {
        return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]);
    };
    std::vector<unsigned char> idat;
    int color_type = -1;
    for (size_t at = 8; at + 12 <= png.size();) {
        const u32 length = be32(&png[at]);
        const unsigned char* type = &png[at + 4];
        if (length > png.size() || at + 12 + length > png.size()) {
            return false;
        }
        const unsigned char* body = &png[at + 8];
        if (std::memcmp(type, "IHDR", 4) == 0 && length >= 13) {
            width = int(be32(body));
            height = int(be32(body + 4));
            color_type = body[9];
            if (body[8] != 8 || (color_type != 2 && color_type != 6) || body[12] != 0) {
                return false;
            }
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            idat.insert(idat.end(), body, body + length);
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            break;
        }
        at += 12 + length;
    }
    if (color_type < 0 || width <= 0 || height <= 0 || width > max_width ||
        height > max_height || idat.empty()) {
        return false;
    }
    const int bpp = color_type == 6 ? 4 : 3;
    const size_t stride = size_t(width) * bpp;
    std::vector<unsigned char> raw((stride + 1) * height);
    mz_ulong raw_size = mz_ulong(raw.size());
    if (mz_uncompress(raw.data(), &raw_size, idat.data(), mz_ulong(idat.size())) != MZ_OK ||
        raw_size != raw.size()) {
        return false;
    }
    std::vector<unsigned char> pixels(stride * height);
    for (int y = 0; y < height; ++y) {
        const unsigned char* in = &raw[y * (stride + 1)];
        const int filter = *in++;
        unsigned char* row = &pixels[y * stride];
        const unsigned char* up = y ? row - stride : nullptr;
        for (size_t x = 0; x < stride; ++x) {
            const int a = x >= size_t(bpp) ? row[x - bpp] : 0;
            const int b = up ? up[x] : 0;
            const int c = (up && x >= size_t(bpp)) ? up[x - bpp] : 0;
            int predictor = 0;
            switch (filter) {
            case 0: break;
            case 1: predictor = a; break;
            case 2: predictor = b; break;
            case 3: predictor = (a + b) / 2; break;
            case 4: {
                const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b),
                          pc = std::abs(p - c);
                predictor = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                break;
            }
            default: return false;
            }
            row[x] = static_cast<unsigned char>(in[x] + predictor);
        }
    }
    rgba.assign(size_t(width) * height * 4, 255);
    for (size_t i = 0; i < size_t(width) * height; ++i) {
        std::memcpy(&rgba[i * 4], &pixels[i * bpp], bpp);
    }
    return true;
}

// Puts the notice's icon into the shared texture (the first notice creates it).
void SetToastIcon(const std::vector<unsigned char>& png) {
    std::vector<unsigned char> rgba;
    int w = 0, h = 0;
    const bool ok = !png.empty() && DecodePng(png, rgba, w, h);
    if (!ok && !toast_icon) {
        return;
    }
    const bool created = toast_icon == nullptr;
    if (created) {
        toast_icon = IM_NEW(ImTextureData)();
        toast_icon->Create(ImTextureFormat_RGBA32, ToastIconSize, ToastIconSize);
        toast_icon->UseColors = true;
    }
    std::memset(toast_icon->Pixels, 0, size_t(ToastIconSize) * ToastIconSize * 4);
    if (ok) {
        for (int y = 0; y < h; ++y) {
            std::memcpy(toast_icon->GetPixelsAt(0, y), &rgba[size_t(y) * w * 4], size_t(w) * 4);
        }
        toast_icon_uv = ImVec2(float(w) / ToastIconSize, float(h) / ToastIconSize);
    } else {
        toast_icon_uv = ImVec2(0.0f, 0.0f); // nothing to show: an empty square
    }
    if (created) {
        ImGui::RegisterUserTexture(toast_icon);
    } else {
        toast_icon->UpdateRect = {0, 0, ToastIconSize, ToastIconSize};
        toast_icon->Updates.push_back(toast_icon->UpdateRect);
        toast_icon->Status = ImTextureStatus_WantUpdates;
    }
}

void TrophyToast() {
    const auto now = std::chrono::steady_clock::now();
    if (!toast_on) {
        std::scoped_lock lock{toast_mutex};
        if (toast_queue.empty()) {
            toast_busy = false;
            return;
        }
        toast_now = std::move(toast_queue.front());
        toast_queue.pop_front();
        toast_on = true;
        toast_start = now;
        SetToastIcon(toast_now.png);
        toast_now.png = {};
    }
    const float t = std::chrono::duration<float>(now - toast_start).count();
    if (t >= ToastSeconds) {
        toast_on = false;
        return;
    }
    const float s = base_scale;
    const float slide = std::min(t / 0.35f, 1.0f);
    const float eased = 1.0f - (1.0f - slide) * (1.0f - slide);
    const float alpha = std::min(1.0f, (ToastSeconds - t) / 0.5f);
    static const ImVec4 colors[] = {ImVec4(0.62f, 0.82f, 0.96f, 1.0f), ImVec4(0.96f, 0.78f, 0.28f, 1.0f),
                                    ImVec4(0.80f, 0.83f, 0.88f, 1.0f), ImVec4(0.82f, 0.52f, 0.24f, 1.0f),
                                    ImVec4(0.95f, 0.36f, 0.32f, 1.0f)};
    static const char* const names[] = {N_("Platinum trophy earned"), N_("Gold trophy earned"),
                                        N_("Silver trophy earned"), N_("Bronze trophy earned"), N_("Not saved")};
    // (grade 0: a save that did not reach the disk, NotifySaveFailed)
    const int grade = toast_now.grade == 0 ? 4 : std::clamp(toast_now.grade, 1, 4) - 1;

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
               viewport->WorkPos.y + (18.0f - (1.0f - eased) * 110.0f) * s),
        ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(340.0f * s, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * s, 12.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.5f * s);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.05f, 0.06f, 0.08f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_Border, colors[grade]);
    ImGui::Begin("##trophy_toast", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    if (toast_icon) {
        ImGui::Image(toast_icon->GetTexRef(), ImVec2(64.0f * s, 64.0f * s), ImVec2(0.0f, 0.0f),
                     toast_icon_uv);
        ImGui::SameLine(0.0f, 12.0f * s);
    }
    ImGui::BeginGroup();
    ImGui::TextColored(colors[grade], "%s", T(names[grade]));
    ImGui::SetWindowFontScale(1.2f);
    ImGui::TextUnformatted(toast_now.name.c_str());
    ImGui::SetWindowFontScale(1.0f);
    if (!toast_now.game.empty()) {
        ImGui::TextDisabled("%s", toast_now.game.c_str());
    }
    ImGui::EndGroup();
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
}


// ---- The game's save list (sceSaveDataDialog list mode, runtime_services.c) -----------------------------------
// Ported from BilalReloaded's port (gow3_overlay.cpp ChoiceBox / HandleChoiceEvent, PR #349 by the-best-is-best;
// GPL-2.0-or-later), with the mouse added: hover highlights an entry, a click picks it, the wheel scrolls, the right
// button cancels; OK / Cancel / Delete buttons below. Keyboard: Up/Down (W/S), Enter or Space, Esc or Backspace,
// Delete. Controller: D-pad, Cross (A), Circle (B), Triangle (Y). A delete takes a second press (Delete, Triangle or
// the button) on the same entry. Guarded by imgui_mutex.
constexpr int ChoicePictureW = 456, ChoicePictureH = 256; // a save picture (bbport_thumbnail.h); icon0.png is smaller
extern const int SavePictureW = ChoicePictureW, SavePictureH = ChoicePictureH; // (the Saves page, above)
std::string choice_title;
std::vector<std::string> choice_items;
std::vector<std::string> choice_sections; // a heading above an entry (empty = none)
int choice_index = 0;
std::atomic<int> choice_result{-1}; // -1 open, -2 cancelled, <= -3 delete -3 - index, else the chosen index
int choice_deletable = -1, choice_delete_armed = -1; // entries from choice_deletable on can be deleted
bool choice_scroll = false;                           // the selection moved by key: scroll it into view
struct ChoicePicture {
    std::vector<unsigned char> rgba; // decoded, waiting for the present thread to upload
    int w = 0, h = 0;
    bool shown = false; // the entry has a picture
};
std::vector<ChoicePicture> choice_pictures;
std::vector<ImTextureData*> choice_textures; // kept and rewritten for later lists (never destroyed while running)
bool choice_uploads = false;
// The cursor moved since the list opened: until then ImGui's mouse position is an old one (or none) and a click
// does not pick (it would take whatever entry was under the cursor of an earlier menu).
bool choice_mouse_seen = false;

void ChoiceClose(int result) {
    choice_result = result;
    choice_active = false;
    choice_delete_armed = -1;
}

// Present thread: the decoded pictures into their textures (one per entry, made on first use).
void ChoiceUploadPictures() {
    if (!choice_uploads) {
        return;
    }
    choice_uploads = false;
    if (choice_textures.size() < choice_pictures.size()) {
        choice_textures.resize(choice_pictures.size(), nullptr);
    }
    for (size_t i = 0; i < choice_pictures.size(); ++i) {
        ChoicePicture& p = choice_pictures[i];
        if (p.rgba.empty()) {
            continue;
        }
        ImTextureData*& tex = choice_textures[i];
        const bool created = tex == nullptr;
        if (created) {
            tex = IM_NEW(ImTextureData)();
            tex->Create(ImTextureFormat_RGBA32, ChoicePictureW, ChoicePictureH);
            tex->UseColors = true;
        }
        std::memset(tex->Pixels, 0, size_t(ChoicePictureW) * ChoicePictureH * 4);
        for (int y = 0; y < p.h; ++y) {
            std::memcpy(tex->GetPixelsAt(0, y), &p.rgba[size_t(y) * p.w * 4], size_t(p.w) * 4);
        }
        if (created) {
            ImGui::RegisterUserTexture(tex);
        } else {
            tex->UpdateRect = {0, 0, u16(ChoicePictureW), u16(ChoicePictureH)};
            tex->Updates.push_back(tex->UpdateRect);
            tex->Status = ImTextureStatus_WantUpdates;
        }
        p.rgba.clear();
        p.rgba.shrink_to_fit();
    }
}

// The entry's label (translated when the list opens, ChoiceTranslate).
const char* ChoiceLabel(const std::string& item) {
    return item.c_str();
}
// The runtime's texts in the list (runtime_services.c, in English there): the headings, translated where shown (T
// leaves any other text, the game's own, as it is).
[[maybe_unused]] static const char* const ChoiceRuntimeTexts[] = {N_("Load game"), N_("Save game"),
                                                                  N_("Where to save"), N_("Undo"),
                                                                  N_("Save over this game?")};
// An entry's name line from the runtime (its first line): "New save", "Game 2", "Game 2 - the one you are playing";
// the game's own lines after it stay as they are.
std::string ChoiceTranslate(const std::string& item) {
    const size_t end = item.find('\n');
    const std::string first = item.substr(0, end), rest = end == std::string::npos ? std::string() : item.substr(end);
    static const std::string playing = " - the one you are playing";
    if (first == "New save") {
        return T("New save") + rest;
    }
    // (the overwrite question's answers)
    for (const char* answer : {N_("Yes, save over it"), N_("No")}) {
        if (first == answer) {
            return T(answer) + rest;
        }
    }
    if (first.rfind("Game ", 0) == 0) {
        const bool in_play = first.size() > playing.size() &&
                             first.compare(first.size() - playing.size(), playing.size(), playing) == 0;
        const std::string number = first.substr(5, first.size() - 5 - (in_play ? playing.size() : 0));
        if (!number.empty() && number.find_first_not_of("0123456789") == std::string::npos) {
            return fmt::format(fmt::runtime(in_play ? T("Game {} - the one you are playing") : T("Game {}")),
                               number) +
                   rest;
        }
    }
    return item;
}

void ChoiceDeletePress() {
    const int count = int(choice_items.size());
    if (choice_deletable < 0 || choice_index < choice_deletable || choice_index >= count) {
        return;
    }
    if (choice_delete_armed != choice_index) {
        choice_delete_armed = choice_index;
        return;
    }
    ChoiceClose(-3 - choice_index);
}

void ChoiceBox() {
    ChoiceUploadPictures();
    ImGuiIO& io = ImGui::GetIO();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float s = base_scale;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    // As wide as its cards and help lines (UI scale: the same look at every resolution and on an ultrawide; a share of
    // the screen's width left room to the right of the cards there).
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(560.0f * s, viewport->WorkSize.x * 0.9f), 0.0f),
                                        ImVec2(viewport->WorkSize.x * 0.8f, viewport->WorkSize.y * 0.8f));
    ImGui::SetNextWindowBgAlpha(0.96f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * s, 14.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f * s);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.55f, 0.45f, 0.28f, 0.9f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.09f, 0.08f, 0.07f, 1.0f));
    ImGui::Begin("##save_list", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::SetWindowFontScale(1.3f);
    ImGui::TextColored(ImVec4(0.95f, 0.80f, 0.50f, 1.0f), "%s", T(choice_title.c_str()));
    ImGui::SetWindowFontScale(1.0f);
    ImGui::Dummy(ImVec2(0.0f, 2.0f * s));
    const int count = int(choice_items.size());
    bool pictures = false;
    for (int i = 0; i < count && i < int(choice_pictures.size()); ++i) {
        pictures = pictures || (choice_pictures[i].shown && i < int(choice_textures.size()) && choice_textures[i]);
    }
    const ImVec2 picture_size(228.0f * s, 128.0f * s);
    // The entries scroll in a child of their own height (up to what fits): the help below stays on screen.
    const ImGuiStyle& style = ImGui::GetStyle();
    float rows_height = 0.0f;
    for (size_t i = 0; i < choice_items.size(); ++i) {
        const std::string& item = choice_items[i];
        const float lines = float(1 + std::count(item.begin(), item.end(), '\n'));
        rows_height += std::max(pictures ? picture_size.y : 0.0f, lines * ImGui::GetTextLineHeight()) +
                       style.ItemSpacing.y;
        if (i < choice_sections.size() && !choice_sections[i].empty()) {
            rows_height += ImGui::GetTextLineHeightWithSpacing() + style.ItemSpacing.y;
        }
    }
    const float footer_height = ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() * 3.0f +
                                style.ItemSpacing.y * 3.0f;
    const float title_height = ImGui::GetCursorPosY();
    const float room = viewport->WorkSize.y * 0.8f - title_height - footer_height - style.WindowPadding.y * 2.0f;
    // The rows' own padding keeps every card's frame inside the scrolled area (drawn outside an entry, the selected
    // frame was cut off at the edges and on the first and last rows).
    const float card_pad = 8.0f * s, card_round = 6.0f * s;
    rows_height += count * (card_pad * 2.0f + 4.0f * s) + card_pad * 2.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(card_pad, card_pad));
    ImGui::BeginChild("##save_list_rows",
                      ImVec2(0.0f, std::max(pictures ? picture_size.y : ImGui::GetTextLineHeight(),
                                            std::min(rows_height, room))),
                      ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav);
    ImGui::PopStyleVar();
    const bool mouse_moved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
    int clicked = -1;
    // Every entry is a card of the same width: the widest entry's, found on the frame before (cards that grow with
    // their text looked ragged).
    static float card_width = 0.0f;
    float widest = 0.0f;
    // ...and as wide as the help lines below (or the window's least width) when they are wider: the cards' right edge
    // meets the window's. From the texts, not the window: cards sized by the window would hold it at that width.
    {
        float help = std::min(560.0f * s, viewport->WorkSize.x * 0.9f) - 2.0f * 18.0f * s;
        for (const char* line : {"Up/Down or D-pad: choose   Enter or Cross (A): OK   Esc or Circle (B): cancel",
                                 "Mouse: point to choose, click = OK, right button = cancel"}) {
            help = std::max(help, ImGui::CalcTextSize(T(line)).x);
        }
        card_width = std::max(card_width, help - 2.0f * card_pad);
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    for (int i = 0; i < count; ++i) {
        const bool selected = i == choice_index;
        if (i < int(choice_sections.size()) && !choice_sections[i].empty()) {
            if (i) {
                ImGui::Dummy(ImVec2(0.0f, 4.0f * s));
            }
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.85f, 0.72f, 0.45f, 1.0f));
            ImGui::SeparatorText(T(choice_sections[i].c_str()));
            ImGui::PopStyleColor();
        }
        ImGui::PushID(i);
        // The card's background goes behind its contents (channel 0), drawn once its size is known.
        draw->ChannelsSplit(2);
        draw->ChannelsSetCurrent(1);
        const ImVec2 card_min = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(card_min.x + card_pad, card_min.y + card_pad));
        ImGui::BeginGroup();
        ImTextureData* tex = i < int(choice_textures.size()) && i < int(choice_pictures.size()) &&
                                     choice_pictures[i].shown
                                 ? choice_textures[i]
                                 : nullptr;
        if (pictures) {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::Dummy(picture_size);
            const ImVec2 box_max(at.x + picture_size.x, at.y + picture_size.y);
            // a dark box behind every picture (a smaller icon sits centred in it; no picture: the box says so)
            draw->AddRectFilled(at, box_max, IM_COL32(18, 16, 14, 255), 4.0f * s);
            if (tex) {
                const ChoicePicture& p = choice_pictures[i];
                const float fit = std::min(picture_size.x / float(p.w), picture_size.y / float(p.h));
                const ImVec2 size(float(p.w) * fit, float(p.h) * fit);
                const ImVec2 min(at.x + (picture_size.x - size.x) * 0.5f, at.y + (picture_size.y - size.y) * 0.5f);
                draw->AddImageRounded(tex->GetTexRef(), min, ImVec2(min.x + size.x, min.y + size.y), ImVec2(0.0f, 0.0f),
                                      ImVec2(float(p.w) / ChoicePictureW, float(p.h) / ChoicePictureH),
                                      IM_COL32_WHITE, 4.0f * s);
            } else {
                const char* none = T("No picture");
                const ImVec2 text = ImGui::CalcTextSize(none);
                draw->AddText(ImVec2(at.x + (picture_size.x - text.x) * 0.5f, at.y + (picture_size.y - text.y) * 0.5f),
                              IM_COL32(110, 104, 96, 255), none);
            }
            draw->AddRect(at, box_max, IM_COL32(70, 62, 50, 255), 4.0f * s, 0, 1.0f * s);
            ImGui::SameLine(0.0f, 12.0f * s);
        }
        // The first line is the entry's name (bright, gold when selected), the lines after it its details (dimmer).
        {
            const std::string label = ChoiceLabel(choice_items[i]);
            const size_t cut = label.find('\n');
            ImGui::BeginGroup();
            ImGui::TextColored(selected ? ImVec4(1.0f, 0.9f, 0.55f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "%s %s",
                               selected ? ">" : " ", T(label.substr(0, cut).c_str()));
            if (cut != std::string::npos) {
                // in line with the name (the group starts beside the picture, so no Indent)
                std::string details = "  " + label.substr(cut + 1);
                for (size_t at = details.find('\n'); at != std::string::npos; at = details.find('\n', at + 3)) {
                    details.insert(at + 1, "  ");
                }
                ImGui::TextColored(selected ? ImVec4(0.92f, 0.85f, 0.65f, 1.0f) : ImVec4(0.72f, 0.72f, 0.72f, 1.0f),
                                   "%s", details.c_str());
            }
            ImGui::EndGroup();
        }
        ImGui::EndGroup();
        // The card: the contents plus its padding, as wide as the widest card; the hover and click below use it.
        const ImVec2 content_max = ImGui::GetItemRectMax();
        widest = std::max(widest, content_max.x - card_min.x + card_pad);
        const ImVec2 card_max(card_min.x + std::max(card_width, content_max.x - card_min.x + card_pad),
                              content_max.y + card_pad);
        ImGui::SetCursorScreenPos(card_min);
        ImGui::InvisibleButton("##card", ImVec2(card_max.x - card_min.x, card_max.y - card_min.y));
        const bool card_hovered = ImGui::IsItemHovered();
        draw->ChannelsSetCurrent(0);
        const bool lit = selected || (choice_mouse_seen && card_hovered);
        draw->AddRectFilled(card_min, card_max,
                            selected ? IM_COL32(74, 60, 34, 235) : lit ? IM_COL32(50, 45, 38, 220)
                                                                      : IM_COL32(38, 34, 30, 200),
                            card_round);
        if (selected) {
            draw->AddRect(card_min, card_max, IM_COL32(255, 214, 120, 255), card_round, 0, 2.0f * s);
        } else {
            draw->AddRect(card_min, card_max, IM_COL32(64, 58, 50, 255), card_round, 0, 1.0f * s);
        }
        draw->ChannelsMerge();
        ImGui::Dummy(ImVec2(0.0f, 4.0f * s)); // the gap to the next card
        // The mouse: resting on an entry selects it (0.15 s: passing over entries on the way to the OK or Delete
        // button below leaves the selection alone), a click picks it at once.
        if (choice_mouse_seen && card_hovered) {
            // (once per arrival: keys that move the selection while the mouse rests keep it)
            static int hover_entry = -1;
            static double hover_since = 0.0;
            static bool hover_taken = false;
            const double now = ImGui::GetTime();
            if (hover_entry != i && mouse_moved) {
                hover_entry = i;
                hover_since = now;
                hover_taken = false;
            }
            if (hover_entry == i && !hover_taken && now - hover_since >= 0.15) {
                hover_taken = true;
                if (choice_index != i) {
                    choice_index = i;
                    choice_delete_armed = -1;
                }
            }
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                clicked = i;
            }
        }
        if (selected && choice_scroll) {
            // the selected card into view (its middle)
            ImGui::SetScrollFromPosY(0.5f * (card_min.y + card_max.y) - ImGui::GetWindowPos().y, 0.5f);
            choice_scroll = false;
        }
        ImGui::PopID();
    }
    card_width = widest;
    ImGui::EndChild();
    ImGui::Dummy(ImVec2(0.0f, 2.0f * s));
    const bool can_delete = choice_deletable >= 0 && choice_index >= choice_deletable && choice_index < count;
    const ImVec2 button(110.0f * s, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f * s, 5.0f * s));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.42f, 0.18f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.68f, 0.53f, 0.24f, 1.0f));
    bool ok = ImGui::Button(T("OK"), button);
    ImGui::PopStyleColor(2);
    ImGui::SameLine();
    const bool cancel = ImGui::Button(T("Cancel"), button);
    bool erase = false;
    if (can_delete) {
        ImGui::SameLine();
        const bool armed = choice_delete_armed == choice_index;
        if (armed) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.18f, 0.14f, 1.0f));
        }
        erase = ImGui::Button(armed ? T("Delete: press again") : T("Delete"), ImVec2(armed ? 0.0f : button.x, 0.0f));
        if (armed) {
            ImGui::PopStyleColor();
        }
    }
    ImGui::PopStyleVar(2);
    ImGui::Dummy(ImVec2(0.0f, 2.0f * s));
    TextGrey(T("Up/Down or D-pad: choose   Enter or Cross (A): OK   Esc or Circle (B): cancel"));
    TextGrey(T("Mouse: point to choose, click = OK, right button = cancel"));
    if (choice_delete_armed >= 0 && choice_delete_armed == choice_index) {
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s",
                           T("Press Delete or Triangle (Y) AGAIN to delete this save (it goes to savedata-deleted)"));
    } else if (can_delete) {
        ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.45f, 1.0f), "%s", T("Delete or Triangle (Y): delete this save"));
    } else if (choice_deletable >= 0) {
        TextGrey(T("Select a save, then Delete or Triangle (Y) to delete it"));
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    if (clicked >= 0) {
        choice_index = clicked;
        ok = true;
    }
    if (erase) {
        ChoiceDeletePress();
    } else if (ok && count) {
        ChoiceClose(choice_index);
    } else if (cancel || ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        ChoiceClose(-2);
    }
}

// Window thread: keys and buttons move and confirm; the mouse goes to ImGui (ChoiceBox reads it). The rest stays
// away from the game (held neutral by CapturesInput).
bool HandleChoiceEvent(const SDL_Event& event) {
    ImGuiIO& io = ImGui::GetIO();
    int move = 0, finish = 0; // finish: 1 accept, 2 cancel
    bool erase = false;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN: {
        const SDL_Keycode key = event.key.key;
        move = key == SDLK_UP || key == SDLK_W ? -1 : key == SDLK_DOWN || key == SDLK_S ? 1 : 0;
        finish = key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE ? 1
                 : key == SDLK_ESCAPE || key == SDLK_BACKSPACE                   ? 2
                                                                                 : 0;
        erase = key == SDLK_DELETE && !event.key.repeat;
        if (event.key.repeat && finish) {
            finish = 0; // a held Enter from the game's own menu does not answer the list
        }
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
        const u8 button = event.gbutton.button;
        move = button == SDL_GAMEPAD_BUTTON_DPAD_UP ? -1 : button == SDL_GAMEPAD_BUTTON_DPAD_DOWN ? 1 : 0;
        finish = button == SDL_GAMEPAD_BUTTON_SOUTH ? 1 : button == SDL_GAMEPAD_BUTTON_EAST ? 2 : 0;
        erase = button == SDL_GAMEPAD_BUTTON_NORTH;
        break;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        const float density = PixelDensity(event.motion.windowID);
        io.AddMousePosEvent(event.motion.x * density, event.motion.y * density);
        choice_mouse_seen = true;
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        const int button = event.button.button == SDL_BUTTON_LEFT    ? 0
                           : event.button.button == SDL_BUTTON_RIGHT  ? 1
                           : event.button.button == SDL_BUTTON_MIDDLE ? 2
                                                                      : -1;
        if (button >= 0) {
            io.AddMouseButtonEvent(button, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        }
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        io.AddMouseWheelEvent(event.wheel.x, event.wheel.y);
        return true;
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
    case SDL_EVENT_TEXT_INPUT:
        return true;
    default:
        return false;
    }
    const int count = int(choice_items.size());
    if (move || finish) {
        choice_delete_armed = -1;
    }
    if (move && count) {
        choice_index = (choice_index + move + count) % count;
        choice_scroll = true;
    }
    if (erase) {
        ChoiceDeletePress();
        return true;
    }
    if (finish) {
        ChoiceClose(finish == 1 && count ? choice_index : -2);
    }
    return true;
}

} // namespace

/// The bundled fonts: DejaVu Sans, and for Japanese the Noto Sans JP subset merged into it (the kana and kanji
/// DejaVu lacks; ImGui 1.92 renders glyphs as they are first drawn, so the atlas holds only what the menu shows).
/// `merge`: into the font added last (the game's font, a text font: what it lacks comes from these), else as a font
/// of their own. `size`: FontReferenceSize, or less for a merge: the bundled fonts are then drawn that much smaller
/// than the font they are merged into.
static void AddBundledFonts(ImFontAtlas* atlas, bool merge, float size = FontReferenceSize) {
    ImFontConfig font_config;
    font_config.FontDataOwnedByAtlas = false;
    font_config.MergeMode = merge;
    atlas->AddFontFromMemoryTTF(const_cast<unsigned char*>(bb_font_ttf), int(bb_font_ttf_end - bb_font_ttf), size,
                                &font_config);
    if (std::strcmp(BbI18n::Language(), "ja") == 0) {
        ImFontConfig ja_config;
        ja_config.FontDataOwnedByAtlas = false;
        ja_config.MergeMode = true;
        atlas->AddFontFromMemoryTTF(const_cast<unsigned char*>(bb_font_ja_ttf),
                                    int(bb_font_ja_ttf_end - bb_font_ja_ttf), size, &ja_config);
    }
}

/// The font of the menu's running text (the description pane), by the menu's Text font; Auto: Source Sans 3, in the
/// Journal style EB Garamond. A text font goes into the atlas the first time the open menu asks for it: its letters at
/// `glyph` / `line` times the size pushed (the pane pushes `line` times the menu's size, BbMenuStyle::PushBodyFont),
/// and merged behind it the bundled fonts at 1 / `line`, which is their own size in the menu: what the text font lacks
/// (arrows and button signs, Japanese, Cyrillic in Crimson Pro) looks as in the rest of the menu. Bundled, or a text
/// font the atlas did not take: DejaVu Sans where the menu's own font is the game's display face, else the font in
/// use.
static void TakeBodyFont() {
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    int choice = BbSettings::Get().body_font.load(std::memory_order_relaxed);
    if (choice == BbMenuStyle::TextAuto) {
        choice = BbMenuStyle::Current() == BbMenuStyle::Journal ? BbMenuStyle::TextEbGaramond
                                                                 : BbMenuStyle::TextSourceSans;
    }
    if (choice >= BbMenuStyle::TextSourceSans && choice <= BbMenuStyle::TextCrimsonPro) {
        BodyFace& face = body_faces[choice - BbMenuStyle::TextSourceSans];
        if (!face.tried && menu_open) {
            face.tried = true;
            ImFontConfig config;
            config.FontDataOwnedByAtlas = false;
            config.ExtraSizeScale = face.glyph / face.line;
            std::snprintf(config.Name, sizeof(config.Name), "%s", face.name);
            face.font = atlas->AddFontFromMemoryTTF(const_cast<unsigned char*>(face.data), int(face.end - face.data),
                                                    FontReferenceSize, &config);
            if (face.font) {
                AddBundledFonts(atlas, true, FontReferenceSize / face.line);
            }
            std::printf("Overlay: text font %s %s\n", face.name,
                        face.font ? "added" : "not readable: the bundled font instead");
        }
        if (face.font) {
            BbMenuStyle::SetBodyFont(face.font, face.line);
            return;
        }
    }
    // (the atlas's first font is DejaVu Sans: Init)
    BbMenuStyle::SetBodyFont(BbMenuStyle::PageList() && game_font ? atlas->Fonts[0] : nullptr, 1.0f);
}

/// The games' own parchment: the Collection front end's background ("screen-background-color", 2048 x 1024 BC1)
/// out of the player's menu.pak (u1data/build/main/pak19/ps4: the same file in every release), decoded as the game
/// reads it (bbport_ndpak.h). Never in the port's files: read from the game folder each session (about 10 ms).
/// False with `why` when it cannot be had.
static bool GamePaper(std::vector<unsigned char>& rgba, int& width, int& height, std::string& path, std::string& why) {
    const char* force = std::getenv("BB_JOURNAL_PAPER"); // "port": the port's own paper, for comparisons
    if (force && std::strcmp(force, "port") == 0) {
        why = "BB_JOURNAL_PAPER=port";
        return false;
    }
    // The Uncharted 1 folder when it was dumped on its own, else the Collection's (BB_GAME_DIR_U1, BB_GAME_DIR), as
    // the menu's font is found (bbport_gamefont.cpp).
    why = "no game folder (BB_GAME_DIR)";
    for (const char* variable : {"BB_GAME_DIR_U1", "BB_GAME_DIR"}) {
        const char* base = std::getenv(variable);
        if (!base || !base[0]) {
            continue;
        }
        for (const char* tail : {"/u1data/build/main/pak19/ps4/menu.pak", "/build/main/pak19/ps4/menu.pak"}) {
            const std::string pak = std::string(base) + tail;
            BbNdPak::Texture texture;
            std::string reason;
            if (!BbNdPak::ReadTexture(pak, "screen-background-color.tga", texture, reason)) {
                if (reason != "not found" || why.rfind("no game folder", 0) == 0) {
                    why = pak + ": " + reason;
                }
                continue;
            }
            if (texture.format == 0x50 || !BbNdPak::Decode(texture, rgba)) {
                why = pak + ": screen-background-color is not a BC1 picture (format 0x" + fmt::format("{:x}", texture.format) + ")";
                continue;
            }
            for (size_t i = 3; i < rgba.size(); i += 4) {
                rgba[i] = 255; // (an opaque sheet)
            }
            width = texture.width;
            height = texture.height;
            path = pak;
            return true;
        }
    }
    return false;
}

/// The Journal style's paper, read once, the first time the menu is open in that style: the games' own parchment
/// (GamePaper), else journal_paper.png next to the game's program (the package's bin folder; made by
/// tools/make_journal_paper.py from a photo under the Pexels licence, licenses/journal-paper-LICENSE.txt). Without
/// either the style draws its own parchment.
static void TakeJournalPaper() {
    static bool tried = false;
    if (tried) {
        return;
    }
    tried = true;
    {
        const auto start = std::chrono::steady_clock::now();
        std::vector<unsigned char> rgba;
        int width = 0, height = 0;
        std::string pak, why;
        if (GamePaper(rgba, width, height, pak, why)) {
            ImTextureData* texture = IM_NEW(ImTextureData)(); // kept for the session
            texture->Create(ImTextureFormat_RGBA32, width, height);
            texture->UseColors = true;
            for (int y = 0; y < height; ++y) {
                std::memcpy(texture->GetPixelsAt(0, y), &rgba[size_t(y) * width * 4], size_t(width) * 4);
            }
            ImGui::RegisterUserTexture(texture);
            BbMenuStyle::SetPaper(texture->GetTexRef(), float(width) / float(height), true);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            std::printf("Overlay: journal paper: the game's own parchment from %s (%d x %d, %.0f ms)\n", pak.c_str(),
                        width, height, ms);
            return;
        }
        std::printf("Overlay: journal paper: the game's parchment not used (%s): the port's paper instead\n", why.c_str());
    }
    constexpr int MaxSize = 4096;
    const char* base = SDL_GetBasePath(); // (SDL's own string: not freed)
    const std::string path = std::string(base ? base : "") + "journal_paper.png";
    std::vector<unsigned char> png, rgba;
    size_t size = 0;
    if (void* data = SDL_LoadFile(path.c_str(), &size)) {
        png.assign(static_cast<unsigned char*>(data), static_cast<unsigned char*>(data) + size);
        SDL_free(data);
    }
    int width = 0, height = 0;
    if (png.empty() || !DecodePng(png, rgba, width, height, MaxSize, MaxSize)) {
        std::printf("Overlay: journal paper %s %s, drawn instead\n", path.c_str(),
                    png.empty() ? "not found" : "is not a PNG this reader takes (8-bit RGB or RGBA, not interlaced)");
        return;
    }
    ImTextureData* texture = IM_NEW(ImTextureData)(); // kept for the session
    texture->Create(ImTextureFormat_RGBA32, width, height);
    texture->UseColors = true;
    for (int y = 0; y < height; ++y) {
        std::memcpy(texture->GetPixelsAt(0, y), &rgba[size_t(y) * width * 4], size_t(width) * 4);
    }
    ImGui::RegisterUserTexture(texture);
    BbMenuStyle::SetPaper(texture->GetTexRef(), float(width) / float(height));
    std::printf("Overlay: journal paper %s loaded (%d x %d)\n", path.c_str(), width, height);
}

/// Before the ImGui frame (the atlas takes no new font inside one): the menu style's palette, its font and paper.
static void TakeMenuStyle() {
    // (BB_JOURNAL_VARIANT, for comparisons from outside, wins over the menu's Journal look)
    static const bool variant_fixed = [] {
        const char* env = std::getenv("BB_JOURNAL_VARIANT");
        return env && env[0];
    }();
    if (!variant_fixed) {
        BbMenuStyle::SetJournalVariant(BbSettings::Get().journal_look.load(std::memory_order_relaxed));
    }
    BbMenuStyle::Select(BbSettings::Get().menu_style.load(std::memory_order_relaxed));
    if (menu_open && BbMenuStyle::Current() == BbMenuStyle::Journal) {
        TakeJournalPaper();
    }
    if (((menu_open && BbMenuStyle::PageList()) || BbPerfHud::WantsGameFont()) && !game_font_tried) {
        game_font_tried = true;
        ImFontAtlas* atlas = ImGui::GetIO().Fonts;
        game_font = BbGameFont::Add(atlas, BbSaves::Game(), BbI18n::Language(), FontReferenceSize);
        if (game_font) {
            AddBundledFonts(atlas, true);
        }
    }
    TakeBodyFont();
}

void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count) {
    std::scoped_lock lock{imgui_mutex};
    if (initialized) {
        return;
    }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // window positions are not kept
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.BackendPlatformName = "bbport";

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.Colors[ImGuiCol_WindowBg].w = 0.92f;
    unscaled_style = style;

    AddBundledFonts(io.Fonts, false);

    const vk::Instance vk_instance = instance.GetInstance();
    ImGui_ImplVulkan_LoadFunctions(
        instance.ApiVersion(),
        [](const char* name, void* user) {
            return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr(
                *static_cast<const vk::Instance*>(user), name);
        },
        const_cast<vk::Instance*>(&vk_instance));

    const VkFormat color_format = static_cast<VkFormat>(format);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = instance.ApiVersion();
    info.Instance = vk_instance;
    info.PhysicalDevice = instance.GetPhysicalDevice();
    info.Device = instance.GetDevice();
    info.QueueFamily = instance.GetGraphicsQueueFamilyIndex();
    info.Queue = instance.GetGraphicsQueue();
    info.DescriptorPoolSize = 16;
    info.MinImageCount = std::max(image_count, 2u);
    info.ImageCount = std::max(image_count, 2u);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &color_format,
    };
    if (!ImGui_ImplVulkan_Init(&info)) {
        std::printf("Overlay: ImGui Vulkan backend init failed\n");
        ImGui::DestroyContext();
        return;
    }
    initialized = true;
    std::printf("Overlay: menu ready (Insert, F1, L3+R3 unless menu_pad_combo is off)\n");
}

void UpdateTextInput(SDL_Window* window) {
    bool want = false;
    {
        std::scoped_lock lock{imgui_mutex};
        want = initialized && menu_open && ImGui::GetIO().WantTextInput;
    }
    if (want != SDL_TextInputActive(window)) {
        if (want) {
            SDL_StartTextInput(window);
        } else {
            SDL_StopTextInput(window);
        }
    }
}

/// OpenControls' event: the menu opens on the window thread (SetOpen reads SDL's mouse state, which is that thread's).
Uint32 OpenControlsEvent() {
    static const Uint32 type = SDL_RegisterEvents(1);
    return type;
}

bool HandleEvent(const SDL_Event& event) {
    std::scoped_lock lock{imgui_mutex};
    if (!initialized) {
        return false;
    }
    if (event.type == OpenControlsEvent() && event.type != 0) {
        controls_tab_request = true;
        SetOpen(true);
        return true;
    }
    // L3 and R3 held (L3+R3 opens and closes the menu): kept up to date before any branch below takes the event (the
    // save list takes every button). Let go when the window loses the focus or a controller goes: a release then may
    // never arrive as an event.
    const bool pad_button = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP;
    if (pad_button && event.gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_STICK) {
        l3_down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    } else if (pad_button && event.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {
        r3_down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    } else if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || event.type == SDL_EVENT_GAMEPAD_REMOVED) {
        l3_down = r3_down = false;
    }
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || event.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
        // ImGui lets go of every key and button on a focus loss: their releases go to the other window.
        ImGui::GetIO().AddFocusEvent(event.type == SDL_EVENT_WINDOW_FOCUS_GAINED);
        return false; // (window.cpp has its own work for these)
    }
    if (choice_active && !menu_open) {
        return HandleChoiceEvent(event);
    }
    if (menu_open && ControlsCaptureEvent(event)) {
        return true;
    }
    ImGuiIO& io = ImGui::GetIO();
    const bool is_open = menu_open;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        const bool down = event.type == SDL_EVENT_KEY_DOWN;
        // The menu's key (F1 and Insert unless the Controls page gave it another) opens and closes the menu (Esc
        // closes it from inside: a list or question first). Not while a text is typed in the menu.
        if (down && !event.key.repeat && !(is_open && io.WantTextInput) && IsMenuKey(event.key)) {
            SetOpen(!is_open);
            return true;
        }
        if (!is_open) {
            return false;
        }
        io.AddKeyEvent(ImGuiMod_Ctrl, (event.key.mod & SDL_KMOD_CTRL) != 0);
        io.AddKeyEvent(ImGuiMod_Shift, (event.key.mod & SDL_KMOD_SHIFT) != 0);
        io.AddKeyEvent(ImGuiMod_Alt, (event.key.mod & SDL_KMOD_ALT) != 0);
        if (const ImGuiKey key = KeyFromSdl(event.key.key); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const u8 button = event.gbutton.button;
        // (the window thread's view: this runs on that thread, as its event poll takes the event; off, L3+R3 does
        // nothing: Circle (B) and Esc close the menu and cancel a key capture, so no one is stuck in it)
        if (down && l3_down && r3_down && BbLive::Window().menu_pad_combo &&
            (button == SDL_GAMEPAD_BUTTON_LEFT_STICK || button == SDL_GAMEPAD_BUTTON_RIGHT_STICK)) {
            SetOpen(!is_open);
            return true;
        }
        if (!is_open) {
            return false;
        }
        if (const ImGuiKey key = KeyFromGamepad(button); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        // The left stick as the D-pad: past half way it holds the direction of its larger axis, kept until that axis
        // falls under 0.35 (ImGui repeats a held key). After the TOTK PC recomp's stick_to_dpad (menu.cpp).
        // (never taken from the window: its own stick state stays current for when the menu closes)
        if (event.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTX && event.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTY) {
            return false;
        }
        (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX ? stick_x : stick_y) = float(event.gaxis.value) / 32767.0f;
        if (!is_open) {
            return false;
        }
        const float x = stick_x, y = -stick_y; // y up
        const float along = stick_key == ImGuiKey_GamepadDpadLeft    ? -x
                            : stick_key == ImGuiKey_GamepadDpadRight ? x
                            : stick_key == ImGuiKey_GamepadDpadUp    ? y
                            : stick_key == ImGuiKey_GamepadDpadDown  ? -y
                                                                     : 0.0f;
        ImGuiKey key = stick_key;
        if (stick_key == ImGuiKey_None || along <= 0.35f) {
            key = std::max(std::abs(x), std::abs(y)) < 0.5f ? ImGuiKey_None
                  : std::abs(x) > std::abs(y) ? (x < 0.0f ? ImGuiKey_GamepadDpadLeft : ImGuiKey_GamepadDpadRight)
                                              : (y > 0.0f ? ImGuiKey_GamepadDpadUp : ImGuiKey_GamepadDpadDown);
        }
        if (key != stick_key) {
            if (stick_key != ImGuiKey_None) {
                io.AddKeyEvent(stick_key, false);
            }
            if (key != ImGuiKey_None) {
                io.AddKeyEvent(key, true);
            }
            stick_key = key;
        }
        return false;
    }
    case SDL_EVENT_TEXT_INPUT: {
        // Typed characters (Ctrl+click on a slider, a text field): key events alone erase but
        // do not type. SDL sends them while text input is on (UpdateTextInput).
        if (!is_open) {
            return false;
        }
        io.AddInputCharactersUTF8(event.text.text);
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        if (!is_open) {
            return false;
        }
        const float density = PixelDensity(event.motion.windowID);
        io.AddMousePosEvent(event.motion.x * density, event.motion.y * density);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (!is_open) {
            return false;
        }
        const int button = event.button.button == SDL_BUTTON_LEFT    ? 0
                           : event.button.button == SDL_BUTTON_RIGHT  ? 1
                           : event.button.button == SDL_BUTTON_MIDDLE ? 2
                                                                      : -1;
        if (button >= 0) {
            io.AddMouseButtonEvent(button, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        }
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (!is_open) {
            return false;
        }
        io.AddMouseWheelEvent(event.wheel.x, event.wheel.y);
        return true;
    default:
        return false;
    }
}

std::atomic<int> prep_phase{0};
std::atomic<u32> prep_done{0};
std::atomic<u32> prep_total{0};

std::atomic<s64> prep_phase_start_ms{0};
std::atomic<bool> prep_screen{false};

s64 NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Step 1 has two parts on a full preparation: loading what the cache holds (phase 3), then building the listed
// shaders from the game files (phase 1). The bar gives them 0-5 % and 5-15 % (PreparationFraction).
static std::atomic<bool> prep_built{false};
// Between compiling and saving the phase is 0 for a moment: that is not the end (the bar would show 100 % and, as it
// never goes back, stay there while saving).
static std::atomic<bool> prep_saving_seen{false};

void SetShaderPreparation(int phase, u32 done, u32 total) {
    if (prep_phase.load(std::memory_order_relaxed) != phase) {
        prep_phase_start_ms.store(NowMs(), std::memory_order_relaxed);
    }
    if (phase == 1) {
        prep_built.store(true, std::memory_order_relaxed);
    }
    if (phase == 4) {
        prep_saving_seen.store(true, std::memory_order_relaxed);
    }
    prep_done.store(done, std::memory_order_relaxed);
    prep_total.store(total, std::memory_order_relaxed);
    prep_phase.store(phase, std::memory_order_release);
}

static std::atomic<u32> scan_done{0}, scan_total{0};
static std::atomic<s64> scan_start_ms{0};
// What the one-time step counts: 0 = the scan of the game files (MiB), 1 = the move of an earlier build's shader cache
// files into one file (files). Shown the same way: the page's bar, the corner box, the launcher's PREP lines.
static std::atomic<int> scan_kind{0};

static void SetOneTimeProgress(int kind, u32 done, u32 total) {
    if (total && !scan_total.load(std::memory_order_relaxed)) {
        scan_start_ms.store(NowMs(), std::memory_order_relaxed);
        scan_kind.store(kind, std::memory_order_relaxed);
    }
    scan_done.store(done, std::memory_order_relaxed);
    scan_total.store(total, std::memory_order_release);
}

void SetScanProgress(u32 done_mib, u32 total_mib) {
    SetOneTimeProgress(0, done_mib, total_mib);
}

void SetMoveProgress(u32 done_files, u32 total_files) {
    SetOneTimeProgress(1, done_files, total_files);
}

static bool MovingCache() {
    return scan_kind.load(std::memory_order_relaxed) == 1;
}

/// "  about 3 min left" for the scan: its average rate so far (reading is steady, unlike pipeline builds).
static std::string ScanEta(u32 done, u32 total) {
    const s64 elapsed = NowMs() - scan_start_ms.load(std::memory_order_relaxed);
    if (done < 64 || total <= done || elapsed < 3000) {
        return {};
    }
    const double left_s = double(total - done) * double(elapsed) / double(done) / 1000.0;
    return "  " + (left_s >= 90.0 ? fmt::format(fmt::runtime(T("about {:.0f} min left")), left_s / 60.0)
                                  : fmt::format(fmt::runtime(T("about {:.0f} s left")), std::max(1.0, left_s)));
}

static const char* const ScanStep = N_("Step 1 of 2: finding the shaders in your game files (only this once)");
static const char* const ScanStep3 = N_("Step 1 of 3: finding the shaders in your game files (only this once)");
static const char* const MoveStep = N_("Moving the shader cache into one file (only this once)");

/// "1.2 / 60.3 GB  about 3 min left" (the scan) or "1240 / 31986 files  about 40 s left" (the move).
static std::string OneTimeCount(u32 at, u32 of) {
    return (MovingCache() ? fmt::format(fmt::runtime(T("{} / {} files")), at, of)
                          : fmt::format("{:.1f} / {:.1f} GB", at / 1024.0, of / 1024.0)) +
           ScanEta(at, of);
}

static std::atomic<bool> prep_rebuild{false};

void SetPreparationRebuild(bool on) {
    prep_rebuild.store(on, std::memory_order_release);
}

static std::atomic<float> prep_shown_fraction{0.0f}; // the bar's highest point on this page (PreparationFraction)

void SetPreparationScreen(bool on) {
    if (on) {
        prep_shown_fraction.store(0.0f, std::memory_order_relaxed); // a new page starts its bar empty
    }
    prep_screen.store(on, std::memory_order_release);
    runtime_freeze_guest(on ? 1 : 0); // the game's threads wait for the page (runtime.h; BB_PREP_FREEZE=0: they run)
}

bool PreparationScreenActive() {
    return prep_screen.load(std::memory_order_acquire);
}

static std::atomic<bool> prep_finished{false};

void SetPreparationFinished() {
    prep_finished.store(true, std::memory_order_release);
    BbPerfMon::PlayStarts(); // the performance display counts "compiles in play" from here
}

bool PreparationFinished() {
    return prep_finished.load(std::memory_order_acquire);
}

// One bar for the whole preparation: step 1 (loading or building shaders) fills the first 15 %, step 2 (the driver
// compiling pipelines, most of the time) the rest; between the steps it holds at 15 %.
// Without a window (BB_PREPARE_ONLY) the cache is written before the process ends: saving (phase 4) is the last 15 %.
// The page saves too on a full preparation in play (SetPreparationSaves): the same last 15 %.
static std::atomic<bool> page_saves{false};

void SetPreparationSaves(bool on) {
    page_saves.store(on, std::memory_order_relaxed);
}

/// Preparation in 3 steps (the third saves what was prepared): without a window, or a full preparation on the page.
/// The driver-rebuild page of a later launch saves nothing: 2 steps.
static bool PreparationSavesStep() {
    static const bool prepare_only = [] {
        const char* env = std::getenv("BB_PREPARE_ONLY");
        return env && env[0] == '1';
    }();
    return prepare_only || page_saves.load(std::memory_order_relaxed);
}

// The bar never goes back while the page is up (a phase starting over would empty it: on an empty cache, step 1's
// loading part filled 0-15 % in a moment and its building part began again at 0). prep_shown_fraction (declared
// above SetPreparationScreen) is reset when the page opens.

static float PreparationFraction(int phase, u32 done, u32 total, bool finishing, bool between) {
    const float step_part = total ? float(done) / float(total) : 0.0f;
    const bool full = PreparationSavesStep();
    const float compiled = full ? 0.85f : 1.0f;
    const float loaded = full ? 0.05f : 0.15f; // a full preparation builds after loading: 5-15 % for that
    const bool saving_ahead = full && !prep_saving_seen.load(std::memory_order_relaxed);
    const float fraction = phase == 4   ? 0.85f + 0.15f * step_part
                           : finishing  ? (saving_ahead ? compiled : 1.0f)
                           : phase == 2 ? 0.15f + (compiled - 0.15f) * step_part
                           : phase == 3 ? loaded * step_part
                           : phase == 1 ? (full ? 0.05f + 0.10f * step_part : 0.15f * step_part)
                           : between    ? (full && !prep_built.load(std::memory_order_relaxed) ? loaded : 0.15f)
                                        : 0.0f;
    float shown = prep_shown_fraction.load(std::memory_order_relaxed);
    while (fraction > shown && !prep_shown_fraction.compare_exchange_weak(shown, fraction)) {
    }
    return std::max(fraction, shown);
}

// "about 25 s left". Pipelines differ a lot in cost and finish in bursts on several threads, so the rate is taken over
// the last ~10 s (half weight) and the whole phase (half weight); the shown value is recomputed once a second, eases
// toward the estimate, counts down between updates and only rises slowly, so the countdown does not jump around.
// Called from the overlay's draw (one thread).
std::string PreparationEta(u32 done, u32 total) {
    static s64 phase_start = -1, last_update = 0;
    static double shown_s = -1.0;
    static std::array<std::pair<s64, u32>, 24> samples{};  // (ms, done) every 0.5 s
    static size_t next_sample = 0, num_samples = 0;
    const s64 now = NowMs();
    const s64 start = prep_phase_start_ms.load(std::memory_order_relaxed);
    if (start != phase_start) {  // a new phase: start over
        phase_start = start;
        shown_s = -1.0;
        num_samples = next_sample = 0;
        last_update = 0;
    }
    const s64 elapsed = now - start;
    if (done < 8 || total <= done || elapsed < 1500) {
        return {};
    }
    const auto& newest = samples[(next_sample + samples.size() - 1) % samples.size()];
    if (num_samples == 0 || now - newest.first >= 500) {
        samples[next_sample] = {now, done};
        next_sample = (next_sample + 1) % samples.size();
        num_samples = std::min(num_samples + 1, samples.size());
    }
    if (now - last_update >= 1000 || shown_s < 0.0) {
        const double overall = double(done) / double(elapsed);  // per ms
        const auto& oldest = samples[num_samples < samples.size() ? 0 : next_sample];
        const double recent = now > oldest.first && done > oldest.second
                                  ? double(done - oldest.second) / double(now - oldest.first)
                                  : overall;
        const double estimate_s = double(total - done) / (0.5 * overall + 0.5 * recent) / 1000.0;
        if (shown_s < 0.0) {
            shown_s = estimate_s;
        } else {
            const double counted = std::max(0.0, shown_s - double(now - last_update) / 1000.0);
            // ease toward the estimate; going up only a little per update
            shown_s = estimate_s < counted ? counted + 0.3 * (estimate_s - counted)
                                           : counted + std::min(1.0, 0.3 * (estimate_s - counted));
        }
        last_update = now;
    }
    const s64 left_s = s64(shown_s + 0.5);
    if (left_s < 5) {
        return std::string("  ") + T("a few seconds left");
    }
    if (left_s >= 60) {
        const s64 rounded = (left_s + 4) / 5 * 5;
        return "  " + fmt::format(fmt::runtime(T("about {} min {} s left")), rounded / 60, rounded % 60);
    }
    return "  " + fmt::format(fmt::runtime(T("about {} s left")), left_s);
}

// The full-screen page shown before the game starts (SetPreparationScreen): what is happening, that it happens once,
// a progress bar with the step, the count and the countdown. Centred on a dark background.
void FullScreenPreparation() {
    // The launcher's bar follows the page: PREP lines 4 times a second while it is up (BB_PREPARE_ONLY prints its own).
    static s64 last_prep_line = 0;
    if (const s64 now = NowMs(); now - last_prep_line >= 250) {
        last_prep_line = now;
        PrintPreparationProgress();
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.055f, 0.06f, 0.07f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.85f, 0.62f, 0.25f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.16f, 0.17f, 0.19f, 1.0f));
    ImGui::Begin("##prep_screen", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    const float w = viewport->Size.x;
    const float h = viewport->Size.y;
    const auto centered = [&](const char* text, float scale, ImVec4 color) {
        ImGui::SetWindowFontScale(scale);
        const float tw = ImGui::CalcTextSize(text).x;
        ImGui::SetCursorPosX((w - tw) * 0.5f);
        ImGui::TextColored(color, "%s", text);
    };
    const ImVec4 white{0.95f, 0.95f, 0.95f, 1.0f};
    const ImVec4 grey{0.62f, 0.64f, 0.67f, 1.0f};
    const int phase = prep_phase.load(std::memory_order_acquire);
    const u32 done = prep_done.load(std::memory_order_relaxed);
    const u32 total = prep_total.load(std::memory_order_relaxed);
    // After the last step the phase goes back to 0 while the page is still up: show it finished, not "Starting".
    static bool had_step = false, seen_step2 = false;
    had_step = had_step || phase != 0;
    seen_step2 = seen_step2 || phase == 2;
    const bool finishing = phase == 0 && seen_step2;
    const bool between = phase == 0 && had_step && !seen_step2;  // step 1 done, step 2 not started yet

    ImGui::SetCursorPosY(h * 0.36f);
    centered(T("Preparing shaders"), 2.4f, white);
    ImGui::Dummy(ImVec2(0.0f, 8.0f * base_scale));
    centered(prep_rebuild.load(std::memory_order_acquire)
                 ? T("Your graphics driver is compiling the shaders again (after a driver update or when its "
                     "cache was cleared). The game continues when this is done.")
                 : T("This happens once, before your first launch. Later launches start straight away."),
             1.15f, grey);
    ImGui::Dummy(ImVec2(0.0f, 28.0f * base_scale));

    const bool three = PreparationSavesStep();
    const char* step = phase == 4 ? T("Step 3 of 3: saving the prepared shaders")
                       : phase == 3 ? (three ? T("Step 1 of 3: loading shaders") : T("Step 1 of 2: loading shaders"))
                       : phase == 1 ? (three ? T("Step 1 of 3: building shaders from your game files")
                                             : T("Step 1 of 2: building shaders from your game files"))
                       : phase == 2 || between ? (three ? T("Step 2 of 3: compiling them for your graphics card")
                                                        : T("Step 2 of 2: compiling them for your graphics card"))
                       : finishing ? T("Finishing...")
                                   : T("Starting...");
    const u32 scan_of = scan_total.load(std::memory_order_acquire);
    const u32 scan_at = std::min(scan_done.load(std::memory_order_relaxed), scan_of);
    centered(scan_of ? (MovingCache() ? T(MoveStep) : three ? T(ScanStep3) : T(ScanStep)) : step, 1.2f, white);
    ImGui::Dummy(ImVec2(0.0f, 10.0f * base_scale));
    const float bar_w = std::min(w * 0.55f, 900.0f * base_scale);
    ImGui::SetCursorPosX((w - bar_w) * 0.5f);
    const float fraction = scan_of ? float(scan_at) / float(scan_of)  // the scan fills the bar on its own
                                   : PreparationFraction(phase, done, total, finishing, between);
    ImGui::SetWindowFontScale(1.0f);
    ImGui::ProgressBar(fraction, ImVec2(bar_w, 22.0f * base_scale), "");
    ImGui::Dummy(ImVec2(0.0f, 8.0f * base_scale));
    // the countdown only in step 2: before it the remaining time cannot be told
    const std::string count =
        scan_of ? OneTimeCount(scan_at, scan_of)
        : !finishing && total
            ? fmt::format("{} / {}{}", done, total,
                          phase == 2 || phase == 4 ? PreparationEta(done, total) : std::string{})
            : std::string{};
    centered(count.c_str(), 1.1f, grey);
    // Where it is switched off (the launcher's Advanced page). For now also the way out if a large shader cache
    // causes trouble (temporary, while shader preparation is being polished).
    ImGui::SetCursorPosY(h * 0.86f);
    centered(T("If a large shader cache causes problems: in the launcher, clear the shader cache and turn off"),
             1.0f, grey);
    centered(T("Advanced > Shader preparation."), 1.0f, grey);
    ImGui::End();
    ImGui::PopStyleColor(3);
}

// "PREP 37 1240 4496 2|  about 25 s left": the launcher's bar while preparing without a window (one thread, the
// page's PreparationEta is not drawn then).
void PrintPreparationProgress() {
    if (const u32 total = scan_total.load(std::memory_order_acquire)) {
        const u32 done = std::min(scan_done.load(std::memory_order_relaxed), total);
        // The 6th number: how many steps this preparation has (3 when it saves at the end, 2 when not).
        // Step 5: the scan (MiB), step 6: the move of an earlier build's cache files (files).
        std::printf("PREP %d %u %u %d %d|%s\n", int(100.0f * float(done) / float(total)), done, total,
                    MovingCache() ? 6 : 5, PreparationSavesStep() ? 3 : 2, ScanEta(done, total).c_str());
        std::fflush(stdout);
        return;
    }
    const int phase = prep_phase.load(std::memory_order_acquire);
    const u32 done = prep_done.load(std::memory_order_relaxed);
    const u32 total = prep_total.load(std::memory_order_relaxed);
    static bool had_step = false, seen_step2 = false;
    had_step = had_step || phase != 0;
    seen_step2 = seen_step2 || phase == 2;
    const bool finishing = PreparationFinished() || (phase == 0 && seen_step2);
    const bool between = phase == 0 && had_step && !seen_step2;
    const int step = phase == 4 ? 4 : finishing ? 3 : phase == 2 || between ? 2 : had_step ? 1 : 0;
    const std::string eta = (phase == 2 || phase == 4) && total ? PreparationEta(done, total) : std::string{};
    std::printf("PREP %d %u %u %d %d|%s\n",
                int(100.0f * PreparationFraction(phase, done, total, finishing, between)), done, total, step,
                PreparationSavesStep() ? 3 : 2, eta.c_str());
    std::fflush(stdout);
}

// "Preparing shaders 1240 / 4496": bottom left while the variant list is built behind the game.
void ShaderPreparation() {
    if (prep_screen.load(std::memory_order_acquire)) {
        FullScreenPreparation();
        return;
    }
    const int phase = prep_phase.load(std::memory_order_acquire);
    const u32 scan_of = scan_total.load(std::memory_order_acquire);
    // A start with a warm cache prepares for a second or so while the game waits: no box for that. It shows when the
    // work lasts longer (the one-time file scan shows at once).
    static s64 busy_since_ms = 0;
    if (phase == 0 && scan_of == 0) {
        busy_since_ms = 0;
        return;
    }
    if (busy_since_ms == 0) {
        busy_since_ms = NowMs();
    }
    if (scan_of == 0 && NowMs() - busy_since_ms < 1500) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 24.0f * base_scale;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + pad,
                                   viewport->WorkPos.y + viewport->WorkSize.y - pad),
                            ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.65f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * base_scale, 10.0f * base_scale));
    ImGui::Begin("##prep", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::SetWindowFontScale(1.25f);
    const u32 done = prep_done.load(std::memory_order_relaxed);
    const u32 total = prep_total.load(std::memory_order_relaxed);
    if (scan_of) {
        const u32 scan_at = std::min(scan_done.load(std::memory_order_relaxed), scan_of);
        if (MovingCache()) {
            ImGui::Text(T("Moving the shader cache into one file (only this once) %u / %u files%s"), scan_at, scan_of,
                        ScanEta(scan_at, scan_of).c_str());
        } else {
            ImGui::Text(T("Finding the shaders in your game files (only this once) %.1f / %.1f GB%s"),
                        scan_at / 1024.0, scan_of / 1024.0, ScanEta(scan_at, scan_of).c_str());
        }
    } else if (total == 0) {
        ImGui::TextUnformatted(phase == 1 ? T("Preparing shaders") : T("Preparing pipelines"));
    } else {
        ImGui::Text(phase == 1 ? T("Preparing shaders %u / %u%s") : T("Preparing pipelines %u / %u%s"), done, total,
                    PreparationEta(done, total).c_str());
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

bool Visible() {
    return initialized && (menu_open || text_entry_active || choice_active || BbPerfHud::Shown() ||
                           BbBench::Shown() || BbStart::Covering() ||
                           toast_busy || prep_phase.load(std::memory_order_relaxed) != 0 ||
                           scan_total.load(std::memory_order_relaxed) != 0 ||
                           prep_screen.load(std::memory_order_relaxed));
}

void NotifyTrophy(int grade, std::string game, std::string name, std::vector<unsigned char> png) {
    std::scoped_lock lock{toast_mutex};
    if (toast_queue.size() < 32) {
        toast_queue.push_back({grade, std::move(game), std::move(name), std::move(png)});
        toast_busy = true;
    }
}

void NotifySaveFailed(std::string file, std::string why) {
    NotifyTrophy(0, why + " (" + file + ")",
                 T("The game could not write its save. The save from before is kept."), {});
}

void SaveTunedSettings(const std::vector<std::string>& applied) {
    std::scoped_lock lock{imgui_mutex}; // (the store: the overlay's)
    for (const std::string& change : applied) {
        const auto eq = change.find('=');
        if (eq != std::string::npos) {
            // (the table's HDR keys: the tune file's value is the player's choice; Follow ignores the others)
            BbOptions::Follow(change.substr(0, eq).c_str(), change.substr(eq + 1));
        }
    }
    BbOptions::Touch();
    BbOptions::SaveTick(true);
}

void OpenControls() {
    // (a game thread: the window thread opens the menu when it takes the event, HandleEvent)
    SDL_Event event{};
    event.type = OpenControlsEvent();
    if (event.type == 0 || !SDL_PushEvent(&event)) {
        std::printf("Overlay: the menu's Controls page could not be opened (%s)\n", SDL_GetError());
    }
}

bool DrawsCursor() {
    return initialized && (menu_open || choice_active);
}

bool MenuOpen() {
    return menu_open.load(std::memory_order_relaxed);
}

bool CapturesInput() {
    // the preparation page covers the game: its input is held so the title screen cannot be passed unseen
    return menu_open || text_entry_active || choice_active || prep_screen.load(std::memory_order_relaxed);
}

bool BeginChoice(const std::string& title, std::vector<std::string> items,
                 std::vector<std::vector<unsigned char>> pngs, std::vector<std::string> sections, int focus,
                 int deletable_from) {
    sections.resize(items.size());
    // The pictures are decoded on the caller's thread; the present thread uploads them.
    std::vector<ChoicePicture> pictures(items.size());
    for (size_t i = 0; i < items.size() && i < pngs.size(); ++i) {
        ChoicePicture& p = pictures[i];
        if (!pngs[i].empty() && DecodePng(pngs[i], p.rgba, p.w, p.h, ChoicePictureW, ChoicePictureH)) {
            p.shown = true;
        } else {
            p.rgba.clear();
        }
    }
    std::scoped_lock lock{imgui_mutex};
    if (!initialized || items.empty()) {
        return false;
    }
    choice_pictures = std::move(pictures);
    choice_uploads = true;
    choice_title = title;
    choice_items = std::move(items);
    for (std::string& item : choice_items) {
        item = ChoiceTranslate(item);
    }
    choice_sections = std::move(sections);
    const int count = int(choice_items.size());
    choice_index = focus >= 0 && focus < count ? focus : 0;
    choice_deletable = deletable_from >= 0 && deletable_from < count ? deletable_from : -1;
    choice_delete_armed = -1;
    choice_scroll = true;
    choice_result = -1;
    // A new list waits for the cursor to move before the mouse picks (ImGui's position is an old one).
    if (!choice_active) {
        choice_mouse_seen = false;
        ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        // ...and with no button held: a release that went to the game (the right button whose press closed the
        // last list) would leave ImGui's button down, and the next click would not count as one.
        for (int button = 0; button < 3; ++button) {
            ImGui::GetIO().AddMouseButtonEvent(button, false);
        }
    }
    choice_active = true;
    return true;
}

int PollChoice() {
    return choice_result.load();
}

void CancelChoice() {
    std::scoped_lock lock{imgui_mutex};
    if (choice_active) {
        ChoiceClose(-2);
    }
}

void SetTextEntry(bool active, const std::string& prompt, const std::string& text) {
    std::scoped_lock lock{imgui_mutex};
    text_entry_active = active;
    text_entry_prompt = prompt;
    text_entry_text = text;
}

void NoteGameFrame() {
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last_game_frame).count();
    last_game_frame = now;
    // Pauses longer than a second (loading, the window in the background) are not frames.
    if (ms <= 0.0f || ms >= 1000.0f) {
        return;
    }
    game_frame_ms[game_frame_next] = ms;
    game_frame_next = (game_frame_next + 1) % GameFrameHistory;
    game_frame_count = std::min(game_frame_count + 1, GameFrameHistory);
}

// Called for every presented frame: the interval for the FPS readout and BB_FPS_LOG.
void NotePresent() {
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last_present).count();
    last_present = now;
    last_present_ms = ms;
    // BB_FPS_LOG=1: presents per second and the slowest frame, every 5 seconds (test runs).
    static const bool fps_log = [] {
        const char* env = std::getenv("BB_FPS_LOG");
        return env && env[0] == '1';
    }();
    if (fps_log) {
        static auto window_start = now;
        static int frames = 0;
        static float worst = 0.0f;
        ++frames;
        worst = std::max(worst, ms < 1000.0f ? ms : 0.0f);
        const float elapsed = std::chrono::duration<float>(now - window_start).count();
        if (elapsed >= 5.0f) {
            std::printf("Frame rate: %.1f FPS, slowest frame %.1f ms\n", frames / elapsed, worst);
            window_start = now;
            frames = 0;
            worst = 0.0f;
        }
    }
}

// Scripted checks of the menu (tests, the screenshots of the styles): BB_MENU_SCRIPT=<file>. When the file exists
// its lines are carried out, one per presented frame, and the file is removed; each is logged ("Menu script: ...").
//   open | close            the menu
//   page <n>                the n-th page (0 the first), as L1 / R1 do
//   set <key> <value>       an option of the table, as its row does (BbOptions::Set)
//   key <name>              one press of up, down, left, right, enter, escape, q, e, cross, circle: through ImGui's
//                           own input, so the rows, lists and questions answer as to a player
//   restart | quit          the cursor on the footer's Apply and restart the game (only there while a change waits
//                           for a restart) or Quit game; then `key enter` asks, the cursor on Cancel, and
//                           `key right`, `key enter` answer Restart / Quit game (`key escape`: Cancel)
// A value from a row's list: `key enter` on the row (the cursor goes to the value in use, in the pane), `key up` /
// `key down`, `key enter` (chooses; the cursor is on the row again) or `key escape` (back, nothing changed).
//   journal <a|b|c>         the Journal style's contrast (the option journal_look)
//   bodyfont <name>         the font of the running text: auto, source, fira, garamond, crimson, bundled
//   wait <frames>           nothing for that many frames
void MenuScript() {
    static const char* path = std::getenv("BB_MENU_SCRIPT");
    if (!path || !path[0] || !initialized) {
        return;
    }
    static std::deque<std::string> lines;
    static int wait = 0, poll = 0;
    static ImGuiKey release = ImGuiKey_None;
    std::scoped_lock lock{imgui_mutex};
    if (release != ImGuiKey_None) { // (the press of the frame before)
        ImGui::GetIO().AddKeyEvent(release, false);
        release = ImGuiKey_None;
        return;
    }
    if (wait > 0) {
        --wait;
        return;
    }
    if (lines.empty()) {
        if (++poll % 20 != 0) {
            return;
        }
        FILE* f = std::fopen(path, "rb");
        if (!f) {
            return;
        }
        char buffer[256];
        while (std::fgets(buffer, sizeof(buffer), f)) {
            std::string line(buffer);
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ')) {
                line.pop_back();
            }
            if (!line.empty() && line[0] != '#') {
                lines.push_back(line);
            }
        }
        std::fclose(f);
        std::remove(path);
        return;
    }
    const std::string line = lines.front();
    lines.pop_front();
    const size_t space = line.find(' ');
    const std::string command = line.substr(0, space), rest = space == std::string::npos ? "" : line.substr(space + 1);
    bool ok = true;
    if (command == "open" || command == "close") {
        SetOpen(command == "open");
    } else if (command == "page") {
        menu_tab_request = std::atoi(rest.c_str());
    } else if (command == "set") {
        const size_t cut = rest.find(' ');
        const BbOptions::Option* option = BbOptions::Find(rest.substr(0, cut).c_str());
        ok = option && cut != std::string::npos && BbOptions::Set(*option, rest.substr(cut + 1));
        if (ok) {
            std::printf("Menu script: %s is now '%s'%s\n", option->key, BbOptions::Value(*option).c_str(),
                        BbOptions::Pending(*option) ? " (waits for a restart)" : "");
        }
    } else if (command == "key") {
        static constexpr struct {
            const char* name;
            ImGuiKey key;
        } keys[] = {{"up", ImGuiKey_UpArrow},     {"down", ImGuiKey_DownArrow},      {"left", ImGuiKey_LeftArrow},
                    {"right", ImGuiKey_RightArrow}, {"enter", ImGuiKey_Enter},        {"escape", ImGuiKey_Escape},
                    {"q", ImGuiKey_Q},             {"e", ImGuiKey_E},                 {"cross", ImGuiKey_GamepadFaceDown},
                    {"circle", ImGuiKey_GamepadFaceRight}};
        ok = false;
        for (const auto& k : keys) {
            if (rest == k.name) {
                ImGui::GetIO().AddKeyEvent(k.key, true);
                release = k.key;
                ok = true;
            }
        }
    } else if (command == "restart" || command == "quit") {
        const bool quit = command == "quit";
        ok = menu_open && footer_ask == 0 && (quit || (BbOptions::PendingCount() > 0 && !save_failed));
        if (ok) {
            footer_cursor = quit ? 2 : 1;
            footer_cursor_shown = true;
        }
    } else if (command == "bodyfont") { // (the text font: no option of the menu, BbSettings body_font)
        ok = BbSettings::Apply("body_font", rest);
    } else if (command == "journal") { // (the menu's Journal look, as its row sets it)
        const BbOptions::Option* option = BbOptions::Find("journal_look");
        ok = option != nullptr;
        if (ok) {
            BbOptions::Set(*option, rest);
        }
    } else if (command == "wait") {
        wait = std::max(0, std::atoi(rest.c_str()));
    } else {
        ok = false;
    }
    std::printf("Menu script: %s%s\n", line.c_str(), ok ? "" : " (NOT done)");
    std::fflush(stdout);
}

namespace {
// The cursor the overlay draws while its menu or the save list is open (Render chooses it every frame).
enum class OverlayCursor { None, Golden, ImGuiArrow };
OverlayCursor overlay_cursor = OverlayCursor::None;

// The golden cursor's three pictures (bbport_golden_cursor.h) side by side in one texture, each in a cell of the
// largest size, at the size they are drawn (golden_cursor_size px: one pixel of the texture is one of the screen).
ImTextureData* golden_cursor_texture = nullptr;
int golden_cursor_size = 0;

/// Draws the golden cursor at the mouse's place, over everything else. Called inside the frame after its last item
/// (the present thread: the texture is made and rewritten here). Its size follows the window's height alone (26 px at
/// 1080 lines, as the system cursor of the game's menus), not the menu's Menu size. Pressed while a mouse button is
/// down; the hover picture over an item that answers a click (not a disabled one); else the plain arrow.
void DrawGoldenCursor() {
    const ImGuiIO& io = ImGui::GetIO();
    if (!ImGui::IsMousePosValid(&io.MousePos)) {
        return; // (no mouse position yet: ImGui's own cursor is not drawn then either)
    }
    constexpr int cell = BbGoldenCursor::MaxSize;
    constexpr int width = cell * BbGoldenCursor::States;
    const int size = BbGoldenCursor::SizeFor(static_cast<int>(io.DisplaySize.y));
    if (size != golden_cursor_size) {
        const bool created = golden_cursor_texture == nullptr;
        if (created) {
            golden_cursor_texture = IM_NEW(ImTextureData)(); // kept for the session
            golden_cursor_texture->Create(ImTextureFormat_RGBA32, width, cell);
            golden_cursor_texture->UseColors = true;
        }
        std::memset(golden_cursor_texture->Pixels, 0, size_t(width) * cell * 4);
        for (int s = 0; s < BbGoldenCursor::States; ++s) {
            const std::vector<unsigned char> rgba = BbGoldenCursor::Pixels(static_cast<BbGoldenCursor::State>(s), size);
            for (int y = 0; y < size; ++y) {
                std::memcpy(golden_cursor_texture->GetPixelsAt(s * cell, y), &rgba[size_t(y) * size * 4],
                            size_t(size) * 4);
            }
        }
        if (created) {
            ImGui::RegisterUserTexture(golden_cursor_texture);
        } else {
            golden_cursor_texture->UpdateRect = {0, 0, u16(width), u16(cell)};
            golden_cursor_texture->Updates.push_back(golden_cursor_texture->UpdateRect);
            golden_cursor_texture->Status = ImTextureStatus_WantUpdates;
        }
        golden_cursor_size = size;
        std::printf("Overlay: golden cursor at %d px\n", size);
    }
    const BbGoldenCursor::State state =
        ImGui::IsAnyMouseDown() ? BbGoldenCursor::Pressed
        : ImGui::IsAnyItemHovered() && !ImGui::GetCurrentContext()->HoveredIdIsDisabled ? BbGoldenCursor::Hover
                                                                                         : BbGoldenCursor::Normal;
    const BbGoldenCursor::Point hot = BbGoldenCursor::Hotspot(size);
    // (whole pixels: the picture is not filtered a second time)
    const ImVec2 min(std::floor(io.MousePos.x) - float(hot.x), std::floor(io.MousePos.y) - float(hot.y));
    const float u = float(state * cell) / float(width);
    ImGui::GetForegroundDrawList()->AddImage(golden_cursor_texture->GetTexRef(), min,
                                             ImVec2(min.x + float(size), min.y + float(size)), ImVec2(u, 0.0f),
                                             ImVec2(u + float(size) / float(width), float(size) / float(cell)));
}
} // namespace

void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent) {
    MenuScript();
    const float ms = last_present_ms;
    if (!Visible()) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(extent.width), float(extent.height));
    io.DeltaTime = ms > 0.0f && ms < 1000.0f ? ms / 1000.0f : 1.0f / 60.0f;
    // The UI's scale follows the picture's height (1080 lines = 1, never below 0.85: a small window keeps readable
    // text), times the menu's Menu size.
    const float scale = std::max(float(extent.height) / 1080.0f, 0.85f) *
                        BbSettings::Get().menu_size.load(std::memory_order_relaxed);
    if (std::abs(scale - base_scale) > 0.01f) {
        // From the unscaled style each time. ScaleAllSizes cuts every size to whole pixels, the cursor's scale too:
        // scaled from the last scale, a step down (Menu size 105 % -> 100 %: times 0.95) made the cursor's scale 0,
        // and it stayed 0, the cursor gone for the session; the other sizes drifted a pixel per change.
        ImGuiStyle scaled = unscaled_style;
        scaled.ScaleAllSizes(scale);
        scaled.FontScaleMain = scale;
        scaled.MouseCursorScale = std::max(1.0f, scale);
        ImGui::GetStyle() = scaled;
        base_scale = scale;
    }
    // The overlay draws its own cursor while the menu or the save list is open (antikmewzik's SetOpen): it shows in
    // exclusive fullscreen too, where the system cursor may not; window.cpp hides the system one meanwhile
    // (DrawsCursor). It is the golden arrow of the game's menus (DrawGoldenCursor, at the end of the frame), or
    // ImGui's arrow when the golden one is off (BB_MENU_CURSOR=0). Chosen from the state every frame, not where the
    // state changes.
    const OverlayCursor cursor = !(menu_open || choice_active) ? OverlayCursor::None
                                 : BbGoldenCursor::On()        ? OverlayCursor::Golden
                                                               : OverlayCursor::ImGuiArrow;
    io.MouseDrawCursor = cursor == OverlayCursor::ImGuiArrow;
    if (cursor != overlay_cursor) {
        overlay_cursor = cursor;
        std::printf("Overlay: cursor %s (%s)\n",
                    cursor == OverlayCursor::Golden       ? "shown, the golden one"
                    : cursor == OverlayCursor::ImGuiArrow ? "shown, ImGui's"
                                                          : "hidden",
                    menu_open ? "the menu is open" : choice_active ? "the save list is open" : "menu and save list closed");
    }

    TakeMenuStyle();
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    if (menu_open) {
        BbMenuStyle::Push(base_scale);
        Menu();
        BbMenuStyle::Pop();
    }
    // A start straight into play: its cover over the game's picture until the level shows (the background draw list,
    // drawn first: the performance display stays over it, shown steadily from the first frame).
    BbStart::Draw(base_scale, game_font);
    if (BbPerfHud::Shown()) {
        // The performance display (bbport_perfhud.h), also behind the open menu (the background draw list: over the
        // menu's dimming, under its window), so the menu's Performance display and Corner rows show at once.
        BbPerfHud::Draw(base_scale, game_font);
    }
    if (BbBench::Shown()) {
        BbBench::Draw(base_scale, game_font);
    }
    if (text_entry_active) {
        TextEntryBox();
    }
    if (choice_active && !menu_open) {
        ChoiceBox();
    }
    TrophyToast();
    ShaderPreparation();
    if (cursor == OverlayCursor::Golden) {
        DrawGoldenCursor(); // (last: over everything, and every item of the frame is known)
    }
    ImGui::Render();

    const vk::RenderingAttachmentInfo attachment{
        .imageView = view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    });
    {
        // Texture uploads (new font glyphs, save pictures, trophy icons) submit to the graphics queue themselves and
        // wait for it: the queue's own lock too, as the async submits and sparse binds take only that one
        // (vk_scheduler.cpp). Without it an upload could run at the same moment as one of them and be lost: glyphs
        // of the font, once drawn, stayed blank for the session (letters missing in the save list), a picture
        // black. Same order as Scheduler::SubmitExecution (submit lock, then queue lock).
        ImDrawData* draw_data = ImGui::GetDrawData();
        bool uploads = false;
        if (draw_data && draw_data->Textures) {
            for (const ImTextureData* tex : *draw_data->Textures) {
                uploads = uploads || tex->Status != ImTextureStatus_OK;
            }
        }
        // Without uploads it only records into the presenter's command buffer (and grows its own vertex buffers):
        // neither lock (review 2026-11-27b hotpath B3: the submit lock was held for every draw of the overlay, the FPS
        // counter's each present, and the GPU thread's submissions waited meanwhile).
        std::unique_lock<std::mutex> submit_lock, queue_lock;
        if (uploads) {
            bb_crash_event("overlay textures uploaded%.0llu%.0llu", 0, 0);
            submit_lock = std::unique_lock{Vulkan::Scheduler::submit_mutex};
            queue_lock = std::unique_lock{Vulkan::g_graphics_queue_mutex};
        }
        ImGui_ImplVulkan_RenderDrawData(draw_data, cmdbuf);
    }
    cmdbuf.endRendering();
}

} // namespace BbOverlay
