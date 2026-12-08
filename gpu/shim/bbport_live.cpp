// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_live.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include <algorithm>
#include <cmath>

#include "bbport_settings.h"

extern "C" int runtime_fov_live(void); // runtime_ultrawide.c
extern "C" int runtime_cheat_set(const char* name, int on); // src/runtime_cheats.h: the engine's kept switches too
/// window.cpp: the window can go to fullscreen / back to a window (the shape the game was set up for at start).
bool BbWindowCanSwitchFullscreen(bool to_fullscreen);

namespace BbLive {

namespace {

/// One consumer's view: the snapshot it reads and the version of the requested values that snapshot holds.
struct View {
    std::atomic<const Values*> values{nullptr};
    unsigned version = 0; // (its own thread only)
};

// (constant-initialised: a view is read on hot paths with one load; null until the first use makes the start values)
View render_view, present_view, window_view;

struct State {
    std::mutex mutex;              // `requested`
    Values requested;
    std::atomic<unsigned> version{1};
    /// The engine's own depth of field switch is kept off for the session (run.py: BB_DOF=0 without
    /// BB_DOF_ENGINE=0; scripts/cheats.py nodof), or not used at all (BB_DOF_ENGINE=0).
    bool dof_engine_off = false, dof_engine_used = true;
    /// The game's own button pictures from the start (BB_BUTTON_PROMPTS=0): the texture cache did not note where the
    /// games' button pictures are, so another style cannot be drawn over them in this session.
    bool prompts_started_off = false;
};

bool Number(std::string_view text, long& out) {
    const std::string copy{text};
    char* end = nullptr;
    out = std::strtol(copy.c_str(), &end, 10);
    return end != copy.c_str() && *end == 0;
}

/// A value in the store's form into `v`. False: not one of the option's values.
bool Parse(Values& v, std::string_view key, std::string_view value) {
    long n = 0;
    if (key == "fov") {
        if (!Number(value, n) || n < 60 || n > 150) {
            return false;
        }
        v.fov_percent = int(n);
    } else if (key == "depth_of_field") {
        if (value != "1" && value != "0" && value != "aim") {
            return false;
        }
        v.depth_of_field = value == "0" ? DofOff : value == "aim" ? DofOffAiming : DofGame;
    } else if (key == "bloom") {
        if (value != "0" && value != "1") {
            return false;
        }
        v.bloom = value == "1";
    } else if (key == "dlss_model") {
        // default: the automatic choice; a letter J..M (NVSDK_NGX_DLSS_Hint_Render_Preset 10..13) or its number
        if (value.empty() || value == "default" || value == "0") {
            v.dlss_model = 0;
        } else if (value.size() == 1 && (value[0] & ~0x20) >= 'J' && (value[0] & ~0x20) <= 'M') {
            v.dlss_model = unsigned((value[0] & ~0x20) - 'J' + 10);
        } else if (Number(value, n) && n > 0 && n < 64) {
            v.dlss_model = unsigned(n);
        } else {
            return false;
        }
    } else if (key == "scaler") {
        if (value != "fsr1" && value != "bilinear") {
            return false;
        }
        v.fsr1 = value == "fsr1";
    } else if (key == "sharpening") {
        if (value == "off") {
            v.rcas = false;
        } else if (Number(value, n) && n >= 0 && n <= 2000) {
            v.rcas = true;
            v.rcas_attenuation = int(n);
        } else {
            return false;
        }
    } else if (key == "anisotropy") {
        if (!Number(value, n) || n < 0 || n > 16) {
            return false;
        }
        v.anisotropy = int(n);
    } else if (key == "fps_limit") {
        if (!Number(value, n) || n < 0 || n > 1000) {
            return false;
        }
        v.fps_limit_shown = int(n);
    } else if (key == "present_mode") {
        static constexpr std::string_view modes[] = {"Mailbox", "Fifo", "FifoRelaxed", "Immediate"};
        int mode = -1;
        for (int m = 0; m < 4; ++m) {
            if (value == modes[m]) {
                mode = m;
            }
        }
        if (mode < 0) {
            return false;
        }
        v.present_mode = mode;
    } else if (key == "fullscreen" || key == "pause_in_background" || key == "pause_in_menu" ||
               key == "menu_pad_combo" || key == "pad_background" || key == "skip_friends_notice") {
        if (value != "0" && value != "1") {
            return false;
        }
        (key == "fullscreen"            ? v.fullscreen
         : key == "pause_in_background" ? v.pause_in_background
         : key == "pause_in_menu"       ? v.pause_in_menu
         : key == "menu_pad_combo"      ? v.menu_pad_combo
         : key == "pad_background"      ? v.pad_background
                                        : v.offline_npid) = value == "1";
    } else if (key == "button_prompts") {
        if (value == "auto") {
            v.button_prompts = PromptsAuto;
        } else if (value == "0") {
            v.button_prompts = PromptsOff;
        } else if (value == "keyboard") {
            v.button_prompts = PromptsKeyboard;
        } else if (value == "xbox") {
            v.button_prompts = PromptsXbox;
        } else if (value == "nintendo") {
            v.button_prompts = PromptsNintendo;
        } else {
            return false;
        }
    } else {
        return false;
    }
    return true;
}

/// The values the game was started with: the BB_* variables (run.py, from bbport.ini; a test's own) in the
/// store's form through Parse, the variables' own defaults where one is not set.
State& Get() {
    static State state;
    static std::once_flag once;
    std::call_once(once, [] {
        Values& v = state.requested;
        const auto env = [](const char* name) {
            const char* value = std::getenv(name);
            return value && value[0] ? value : nullptr;
        };
        const auto start = [&](const char* key, const char* name, const char* value) {
            if (value && !Parse(v, key, value)) {
                std::printf("Options: %s=%s is not a value of '%s': its default stays\n", name, value, key);
            }
        };
        start("fov", "BB_FOV", env("BB_FOV"));
        // (any other BB_DOF value is the game's own, as it always was)
        const char* dof = env("BB_DOF");
        start("depth_of_field", "BB_DOF", dof && (dof[0] == '0' || std::strcmp(dof, "aim") == 0) ? dof : nullptr);
        const char* dof_engine = env("BB_DOF_ENGINE");
        state.dof_engine_used = !(dof_engine && dof_engine[0] == '0');
        state.dof_engine_off = state.dof_engine_used && v.depth_of_field == DofOff;
        const char* bloom = env("BB_BLOOM");
        start("bloom", "BB_BLOOM", bloom && bloom[0] == '0' ? "0" : nullptr);
        start("dlss_model", "BB_DLSS_PRESET", env("BB_DLSS_PRESET"));
        // BB_FSR1 (default off), BB_RCAS (default on) with BB_RCAS_ATTENUATION (default 250): EmulatorSettings' flags
        const char* fsr1 = env("BB_FSR1");
        start("scaler", "BB_FSR1", fsr1 && (fsr1[0] == '1' || fsr1[0] == 'y' || fsr1[0] == 't') ? "fsr1" : "bilinear");
        const char* rcas = env("BB_RCAS");
        const bool rcas_on = !rcas || rcas[0] == '1' || rcas[0] == 'y' || rcas[0] == 't';
        const char* attenuation = env("BB_RCAS_ATTENUATION");
        start("sharpening", "BB_RCAS_ATTENUATION", attenuation ? attenuation : "250");
        v.rcas = rcas_on;
        // BB_ANISO: 16 when it is not set (the renderer's own default; run.py sets it from the store)
        start("anisotropy", "BB_ANISO", env("BB_ANISO"));
        start("fps_limit", "BB_FPS_LIMIT_SHOWN", env("BB_FPS_LIMIT_SHOWN"));
        start("present_mode", "BB_PRESENT_MODE", env("BB_PRESENT_MODE"));
        const auto flag = [&](const char* key, const char* name) {
            const char* value = env(name);
            start(key, name, value && value[0] == '1' ? "1" : "0");
        };
        flag("fullscreen", "BB_FULLSCREEN");
        flag("pause_in_background", "BB_PAUSE_ON_FOCUS_LOST");
        // (on unless BB_PAUSE_IN_MENU=0)
        const char* menu_pause = env("BB_PAUSE_IN_MENU");
        start("pause_in_menu", "BB_PAUSE_IN_MENU", menu_pause && menu_pause[0] == '0' ? "0" : "1");
        // (on unless BB_MENU_PAD_COMBO=0)
        const char* menu_combo = env("BB_MENU_PAD_COMBO");
        start("menu_pad_combo", "BB_MENU_PAD_COMBO", menu_combo && menu_combo[0] == '0' ? "0" : "1");
        flag("pad_background", "BB_PAD_BACKGROUND");
        flag("skip_friends_notice", "BB_OFFLINE_NPID");
        // BB_BUTTON_PROMPTS: unset or auto follows the device used last; 0 (or off, playstation) keeps the game's own
        // pictures; keyboard, xbox or nintendo shows that style always; anything else is auto.
        const char* prompts = env("BB_BUTTON_PROMPTS");
        const bool prompts_off = prompts && (!std::strcmp(prompts, "0") || !std::strcmp(prompts, "off") ||
                                             !std::strcmp(prompts, "playstation"));
        const bool prompts_style = prompts && (!std::strcmp(prompts, "keyboard") || !std::strcmp(prompts, "xbox") ||
                                               !std::strcmp(prompts, "nintendo"));
        start("button_prompts", "BB_BUTTON_PROMPTS", prompts_off ? "0" : prompts_style ? prompts : "auto");
        state.prompts_started_off = prompts_off;
        if (v.dlss_model) {
            std::printf("DLSS: model preset %u (BB_DLSS_PRESET)\n", v.dlss_model);
        }
        const Values* first = new Values(v);
        render_view.version = present_view.version = window_view.version = state.version.load();
        render_view.values.store(first, std::memory_order_release);
        present_view.values.store(first, std::memory_order_release);
        window_view.values.store(first, std::memory_order_release);
    });
    return state;
}

void Take(State& state, View& view) {
    const unsigned version = state.version.load(std::memory_order_acquire);
    if (version == view.version) {
        return;
    }
    const Values* next;
    {
        std::scoped_lock lock{state.mutex};
        next = new Values(state.requested); // never freed: a reader may still hold the one before
        view.version = state.version.load(std::memory_order_relaxed);
    }
    view.values.store(next, std::memory_order_release);
}

} // namespace

bool Handles(std::string_view key) {
    static constexpr std::string_view keys[] = {"fov", "depth_of_field", "bloom", "dlss_model", "scaler", "sharpening",
                                              "anisotropy", "fps_limit", "present_mode", "fullscreen",
                                              "pause_in_background", "pause_in_menu", "menu_pad_combo", "pad_background", "button_prompts",
                                              "skip_friends_notice"};
    for (const std::string_view known : keys) {
        if (key == known) {
            return true;
        }
    }
    return false;
}

bool Request(std::string_view key, std::string_view value) {
    State& state = Get();
    std::scoped_lock lock{state.mutex};
    Values next = state.requested;
    if (!Parse(next, key, value)) {
        return false;
    }
    if (next == state.requested) {
        return true; // as it is (the start: the store's value is what run.py made the variables from)
    }
    // What this session cannot take over.
    if (key == "fov" && !runtime_fov_live()) {
        // (the camera code was not found in this build, or its constants are not in a block that can be rewritten)
        return false;
    }
    if (key == "depth_of_field" && state.dof_engine_used &&
        (next.depth_of_field == DofOff) != state.dof_engine_off) {
        // "Off everywhere" is the engine's own switch too (the kept switch "nodof", src/runtime_cheats.c): without
        // it the composite still mixes in the half-size picture (soft, shimmering distance); with it kept off the
        // game has no depth of field to turn on. Switched at the game's next frame start; a session whose game
        // code has no such switch waits for a restart.
        if (!runtime_cheat_set("nodof", next.depth_of_field == DofOff)) {
            return false;
        }
        state.dof_engine_off = next.depth_of_field == DofOff;
    }
    if (key == "button_prompts" && state.prompts_started_off) {
        return false;
    }
    if (key == "fullscreen" && !BbWindowCanSwitchFullscreen(next.fullscreen)) {
        // The screen and the window have different shapes: the game's view and render size were set up for one of
        // them at start (as Alt+Enter, window.cpp).
        return false;
    }
    state.requested = next;
    state.version.fetch_add(1, std::memory_order_release);
    std::printf("Options: %.*s=%.*s from the next frame\n", int(key.size()), key.data(), int(value.size()),
                value.data());
    std::fflush(stdout);
    return true;
}

namespace {

const Values& Read(View& view) {
    const Values* values = view.values.load(std::memory_order_acquire);
    if (!values) [[unlikely]] {
        Get();
        values = view.values.load(std::memory_order_acquire);
    }
    return *values;
}

} // namespace

const Values& Render() {
    return Read(render_view);
}

void TakeRender() {
    Take(Get(), render_view);
}

const Values& Present() {
    return Read(present_view);
}

void TakePresent() {
    Take(Get(), present_view);
}

const Values& Window() {
    return Read(window_view);
}

void TakeWindow() {
    Take(Get(), window_view);
}

unsigned GameFrameLimit(unsigned vblank_hz, unsigned without) {
    const int shown = Present().fps_limit_shown;
    if (shown <= 0) {
        return without;
    }
    const auto& settings = BbSettings::Get();
    const int multiplier = settings.frame_gen.load(std::memory_order_relaxed) != BbSettings::FrameGenOff
                               ? std::max(1, settings.frame_gen_multiplier.load(std::memory_order_relaxed))
                               : 1;
    // (nearbyint: to even, as Python's round in scripts/port_options.py frame_cap)
    const unsigned cap = unsigned(std::max(1.0, std::nearbyint(double(shown) / double(multiplier))));
    return cap < vblank_hz ? cap : without;
}

// runtime_pad.c: the game takes the controller also while another window is in front.
extern "C" int bbgpu_pad_background(void) {
    return Window().pad_background ? 1 : 0;
}

// runtime_services.c: the game is given a local player id when it asks (Skip the friends' stats notice).
extern "C" int bbgpu_offline_npid(void) {
    return Window().offline_npid ? 1 : 0;
}

} // namespace BbLive
