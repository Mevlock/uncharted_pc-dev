// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_options.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

#include "bbport_i18n.h" // N_()
#include "bbport_settings.h"

extern "C" void runtime_restart(void); // bb-probe (probe.c)

namespace {
#include "bbport_options_table.inc"
} // namespace

namespace BbOptions {

namespace {

constexpr int kCount = int(sizeof(kOptions) / sizeof(kOptions[0]));

struct State {
    std::string value;   // the store's
    std::string applied; // what the running game uses
    std::string fixed;   // "NAME=value" of the environment variable that fixes it, else empty
};
State states[kCount];
bool loaded = false;
bool save_pending = false;
std::chrono::steady_clock::time_point save_at;

int IndexOf(const Option& option) {
    return int(&option - kOptions);
}

/// The value as the store keeps it, or false when it is not one of the option's.
bool Normal(const Option& option, const std::string& in, std::string& out) {
    switch (option.type) {
    case Toggle:
        if (in != "0" && in != "1") {
            return false;
        }
        out = in;
        return true;
    case Choice:
        for (int i = 0; i < option.count; ++i) {
            if (in == option.values[i]) {
                out = in;
                return true;
            }
        }
        // (a list that also takes any number: the launcher's Peak brightness)
        if (option.hi > option.lo) {
            char* end = nullptr;
            const double number = std::strtod(in.c_str(), &end);
            if (end != in.c_str() && *end == 0 && number >= option.lo && number <= option.hi) {
                out = Number(number);
                return true;
            }
        }
        return false;
    case Slider: {
        char* end = nullptr;
        const double number = std::strtod(in.c_str(), &end);
        if (end == in.c_str()) {
            return false;
        }
        out = Number(std::fmin(std::fmax(number, option.lo), option.hi));
        return true;
    }
    case Text:
        out = in;
        return true;
    }
    return false;
}

/// A live option's value reaches the renderer's settings. False when it has to wait for a restart.
bool ApplyLive(const Option& option, const std::string& value) {
    if (std::strcmp(option.key, "upscaler") == 0) {
        int to = -1;
        for (int u = 0; u < BbSettings::UpscalerCount; ++u) {
            if (value == BbSettings::UpscalerName(u)) {
                to = u;
            }
        }
        // In use from the next frame, or (the game was patched at start for the other order, bbport_upscaler_order.h)
        // kept for the next start: the row then waits for a restart like a restart option.
        return to >= 0 && BbSettings::SelectUpscaler(to);
    }
    return BbSettings::Apply(option.key, value);
}

} // namespace

int Count() {
    return kCount;
}

const Option& At(int index) {
    return kOptions[index];
}

const Option* Find(const char* key) {
    for (const Option& option : kOptions) {
        if (std::strcmp(option.key, key) == 0) {
            return &option;
        }
    }
    return nullptr;
}

int PageCount() {
    return int(sizeof(kPageNames) / sizeof(kPageNames[0]));
}

const char* PageName(int page) {
    return kPageNames[page];
}

std::string Number(double value) {
    char text[48];
    std::snprintf(text, sizeof(text), "%.4f", value);
    std::string out{text};
    out.erase(out.find_last_not_of('0') + 1);
    if (!out.empty() && out.back() == '.') {
        out.pop_back();
    }
    return out.empty() || out == "-0" ? "0" : out;
}

void Load() {
    for (int i = 0; i < kCount; ++i) {
        states[i].value = kOptions[i].def;
    }
    bool has_perf_display = false;
    for (const auto& [key, value] : BbSettings::ReadFile()) {
        if (const Option* option = Find(key.c_str())) {
            std::string normal;
            if (Normal(*option, value, normal)) {
                states[IndexOf(*option)].value = normal;
                has_perf_display = has_perf_display || key == "perf_display";
            }
        }
    }
    // A file from before the performance display: its FPS counter keys (show_fps, show_fps_graph) say what it was.
    if (!has_perf_display) {
        const auto& s = BbSettings::Get();
        states[IndexOf(*Find("perf_display"))].value = !s.show_fps ? "off" : s.show_fps_graph ? "full" : "fps";
    }
    // What run.py found set from outside when it started the game: those options keep the environment's value.
    const char* fixed = std::getenv("BB_OPTIONS_FIXED");
    std::string_view rest{fixed ? fixed : ""};
    while (!rest.empty()) {
        const size_t comma = rest.find(',');
        const std::string key{rest.substr(0, comma)};
        rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
        const Option* option = Find(key.c_str());
        if (!option) {
            continue;
        }
        std::string_view names{option->env};
        std::string note;
        while (!names.empty() && note.empty()) {
            const size_t next = names.find(',');
            const std::string name{names.substr(0, next)};
            names = next == std::string_view::npos ? std::string_view{} : names.substr(next + 1);
            if (const char* value = std::getenv(name.c_str())) {
                note = name + "=" + value;
            }
        }
        states[IndexOf(*option)].fixed = note.empty() ? std::string(option->env) : note;
    }
    for (int i = 0; i < kCount; ++i) {
        State& state = states[i];
        // The store's value is the renderer's (the file may hold older keys for the same setting); an option the
        // environment fixes keeps what BbSettings::Load() took from the environment.
        if (kOptions[i].live && state.fixed.empty()) {
            BbSettings::Apply(kOptions[i].key, state.value);
        }
        state.applied = state.value;
    }
    loaded = true;
    std::printf("Options: %d in the table, %s\n", kCount, fixed && fixed[0] ? fixed : "none fixed by the environment");
}

const std::string& Value(const Option& option) {
    return states[IndexOf(option)].value;
}

bool Set(const Option& option, const std::string& value) {
    State& state = states[IndexOf(option)];
    std::string normal;
    if (!state.fixed.empty() || !Normal(option, value, normal) || normal == state.value) {
        return false;
    }
    state.value = normal;
    if (option.live && ApplyLive(option, normal)) {
        state.applied = normal;
    }
    save_pending = true;
    save_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
    return true;
}

void Follow(const char* key, const std::string& value) {
    if (const Option* option = Find(key)) {
        State& state = states[IndexOf(*option)];
        std::string normal;
        if (Normal(*option, value, normal) && normal != state.value) {
            state.value = state.applied = normal;
            save_pending = true;
            save_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
        }
    }
}

void Touch() {
    save_pending = true;
    save_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
}

const char* FixedBy(const Option& option) {
    const State& state = states[IndexOf(option)];
    return state.fixed.empty() ? nullptr : state.fixed.c_str();
}

bool Pending(const Option& option) {
    const State& state = states[IndexOf(option)];
    return state.fixed.empty() && state.value != state.applied;
}

int PendingCount() {
    int count = 0;
    for (const Option& option : kOptions) {
        count += Pending(option);
    }
    return count;
}

bool IsDefault(const Option& option) {
    return states[IndexOf(option)].value == option.def;
}

bool SaveTick(bool force) {
    static bool ok = true;
    if (!loaded || !save_pending || (!force && std::chrono::steady_clock::now() < save_at)) {
        return ok;
    }
    save_pending = false;
    // The renderer's own keys (the HDR section, the developer options), then the table's: its values are the
    // store's, also where the renderer runs with another (an upscaler the graphics card cannot run falls back).
    std::vector<std::pair<std::string, std::string>> pairs = BbSettings::Snapshot();
    for (int i = 0; i < kCount; ++i) {
        // (a fixed option's line stays as the file has it)
        if (!states[i].fixed.empty()) {
            std::erase_if(pairs, [&](const auto& pair) { return pair.first == kOptions[i].key; });
            continue;
        }
        bool found = false;
        for (auto& pair : pairs) {
            if (pair.first == kOptions[i].key) {
                pair.second = states[i].value;
                found = true;
            }
        }
        if (!found) {
            pairs.emplace_back(kOptions[i].key, states[i].value);
        }
    }
    ok = BbSettings::WriteFile(pairs);
    return ok;
}

void Restart() {
    save_pending = true;
    SaveTick(true);
    runtime_restart();
    std::abort(); // (runtime_restart ends the process)
}

} // namespace BbOptions
