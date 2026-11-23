// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_live.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

extern "C" int runtime_fov_live(void); // runtime_ultrawide.c

namespace BbLive {

namespace {

/// One consumer's view: the snapshot it reads and the version of the requested values that snapshot holds.
struct View {
    std::atomic<const Values*> values{nullptr};
    unsigned version = 0; // (its own thread only)
};

// (constant-initialised: a view is read on hot paths with one load; null until the first use makes the start values)
View render_view, present_view;

struct State {
    std::mutex mutex;              // `requested`
    Values requested;
    std::atomic<unsigned> version{1};
    /// The engine's own depth of field switch is kept off for the session (run.py: BB_DOF=0 without
    /// BB_DOF_ENGINE=0; scripts/cheats.py nodof), or not used at all (BB_DOF_ENGINE=0).
    bool dof_engine_off = false, dof_engine_used = true;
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
        if (v.dlss_model) {
            std::printf("DLSS: model preset %u (BB_DLSS_PRESET)\n", v.dlss_model);
        }
        const Values* first = new Values(v);
        render_view.version = present_view.version = state.version.load();
        render_view.values.store(first, std::memory_order_release);
        present_view.values.store(first, std::memory_order_release);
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
    static constexpr std::string_view keys[] = {"fov", "depth_of_field", "bloom", "dlss_model", "scaler", "sharpening"};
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
        // "Off everywhere" is the engine's own switch too, kept by bb-probe from the start (BB_KEEP_BYTES): without
        // it the composite still mixes in the half-size picture (soft, shimmering distance); with it kept off the
        // game has no depth of field to turn on.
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

} // namespace BbLive
