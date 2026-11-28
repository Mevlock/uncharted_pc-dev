// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_options.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string_view>
#include <utility>
#include <vector>

#include "bbport_hdr.h"
#include "bbport_i18n.h" // N_()
#include "bbport_settings.h"

extern "C" void runtime_restart(void); // bb-probe (probe.c)
extern "C" int runtime_cheat_set(const char* name, int on); // bb-probe (src/runtime_cheats.h)
extern "C" int runtime_uncharted_game;                      // 1, 2, 3; 0 before the game is known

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
    // The cheats (src/runtime_cheats.c): switched at the game's next frame start; 0: not in this session (the row
    // then waits for a restart). Another game's cheat is only kept: it is that game's start that reads it.
    static constexpr struct {
        const char* suffix;
        const char* cheat;
    } cheats[] = {{"_infinite_health", "health"}, {"_infinite_ammo", "ammo"}, {"_noreload", "noreload"},
                  {"_onehit", "onehit"},          {"_grenades", "grenades"},  {"_devmode_text", "devmode_text"}};
    const std::string_view key{option.key};
    if (key == "unlock_rewards") {
        return runtime_cheat_set("unlock_rewards", value == "1") != 0;
    }
    // The engine's own render switches (Uncharted 2 and 3), kept by the same code.
    if (key == "full_res_textures") {
        return runtime_cheat_set("fullres", value == "1") != 0;
    }
    if (key == "hires_shadows") {
        return runtime_cheat_set("hiresshadow", value == "1") != 0;
    }
    if (key.size() > 3 && key[0] == 'u' && key[2] == '_' && key[1] >= '1' && key[1] <= '3') {
        for (const auto& cheat : cheats) {
            if (key.substr(2) == cheat.suffix) {
                return key[1] - '0' != runtime_uncharted_game || runtime_cheat_set(cheat.cheat, value == "1") != 0;
            }
        }
    }
    return BbSettings::Apply(option.key, value);
}

/// Calls `each(key, value)` for the "key=value" (or "key!=value": the key ends in '!') parts of a comma separated
/// list, until one returns false. True when none did.
template <typename Each>
bool Pairs(const char* list, Each each) {
    std::string_view rest{list ? list : ""};
    while (!rest.empty()) {
        const size_t comma = rest.find(',');
        const std::string_view part = rest.substr(0, comma);
        rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
        const size_t eq = part.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        if (!each(std::string(part.substr(0, eq)), std::string(part.substr(eq + 1)))) {
            return false;
        }
    }
    return true;
}

/// The members a preset's value sets ("" none: the value without a set, or not a preset).
const char* SetOf(const Option& preset, const std::string& value) {
    for (int i = 0; preset.sets && i < preset.count; ++i) {
        if (value == preset.values[i]) {
            return preset.sets[i];
        }
    }
    return "";
}

/// `member` got `value`: a preset whose present value sets it to another moves to its value without a set.
void LeavePresets(const Option& member, const std::string& value) {
    for (const Option& preset : kOptions) {
        if (!preset.sets) {
            continue;
        }
        const bool kept = Pairs(SetOf(preset, states[IndexOf(preset)].value),
                                [&](const std::string& key, const std::string& set) {
                                    return key != member.key || set == value;
                                });
        for (int i = 0; !kept && i < preset.count; ++i) {
            if (!preset.sets[i][0]) {
                Set(preset, preset.values[i]);
                break;
            }
        }
    }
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

namespace {
std::vector<std::pair<std::string, std::string>> StorePairs();
} // namespace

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
    // A preset's members are the preset's (a file edited by hand, or written before a preset changed).
    for (const Option& preset : kOptions) {
        Pairs(SetOf(preset, states[IndexOf(preset)].value), [](const std::string& key, const std::string& value) {
            if (const Option* member = Find(key.c_str())) {
                states[IndexOf(*member)].value = value;
            }
            return true;
        });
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
    // The values the game starts with: what it writes unchanged later is not put over the launcher's changes meanwhile.
    BbSettings::Remember(StorePairs());
    std::printf("Options: %d in the table, %s\n", kCount, fixed && fixed[0] ? fixed : "none fixed by the environment");
}

const std::string& Value(const Option& option) {
    return states[IndexOf(option)].value;
}

/// The FSR 4 files are there (the folder the renderer reads them from, vk_fsr4.cpp: BB_FSR4_DIR, else fsr4_shaders
/// beside the game; the launcher's Display page downloads them, they are not part of the port). Looked at every
/// two seconds at most: the menu asks every frame.
bool Fsr4FilesThere() {
    static bool there = false;
    static std::chrono::steady_clock::time_point looked{};
    const auto now = std::chrono::steady_clock::now();
    if (looked.time_since_epoch().count() == 0 || now - looked > std::chrono::seconds(2)) {
        looked = now;
        const char* dir = std::getenv("BB_FSR4_DIR");
        std::error_code ec;
        const std::filesystem::path folder{dir && dir[0] ? dir : "fsr4_shaders"};
        there = std::filesystem::is_directory(folder, ec) && !std::filesystem::is_empty(folder, ec);
    }
    return there;
}

const char* Unavailable(const Option& option, int value) {
    const auto& s = BbSettings::Get();
    const std::string_view key{option.key};
    const auto is = [&](const char* other, const char* wanted) {
        const Option* o = Find(other);
        return o && states[IndexOf(*o)].value == wanted;
    };
    if (value >= 0) {
        // a list's value the graphics card cannot run
        if (value >= option.count) {
            return nullptr;
        }
        const std::string_view v{option.values[value]};
        bool ok = true;
        if (key == "upscaler" && v == "fsr4" && s.fsr4_supported.load() && !Fsr4FilesThere()) {
            // (the graphics card could run it: what is missing can be fetched; the menu itself has no download)
            return N_("— needs the FSR 4 files: in the launcher, Display > AMD FSR 4 files > Download FSR 4 files");
        }
        if (key == "upscaler") {
            ok = v == "fsr4"     ? s.fsr4_supported.load()
                 : v == "fsr411" ? s.fsr411_supported.load()
                 : v == "dlss"   ? s.dlss_supported.load()
                 : v == "xess"   ? s.xess_supported.load()
                                 : true;
        } else if (key == "frame_gen") {
            ok = v != "dlss" || s.dlssg_max_multiplier > 1;
        } else if (key == "frame_gen_multiplier") {
            // By the frame generation chosen: FSR 3 makes one frame (2x) on any card; DLSS as many as this card
            // can (2x on a GeForce RTX 40, up to 4x on an RTX 50). With frame generation off no value is marked:
            // the whole row is greyed (below).
            const int wanted = std::atoi(option.values[value]);
            if (is("frame_gen", "fsr3") && wanted > 2) {
                return N_("— only with DLSS frame generation");
            }
            ok = !is("frame_gen", "dlss") || wanted <= std::max(s.dlssg_max_multiplier.load(), 2);
        }
        return ok ? nullptr : N_("— not supported by this graphics card");
    }
    // an option of a mode that is not on
    if ((key == "hdr_scene_mode" || key == "hdr_peak_nits" || key == "hdr_paper_white" || key == "hdr_ui_nits") &&
        !BbHdr::Output()) {
        return N_("Only with HDR, which is off in this session.");
    }
    if (key == "dlss_model" && !is("upscaler", "dlss")) {
        return N_("Only with NVIDIA DLSS as the anti-aliasing.");
    }
    if (key == "sharpness" && is("upscaler", "off")) {
        return N_("Only with an anti-aliasing other than Off.");
    }
    if (key == "frame_gen_multiplier" && is("frame_gen", "off")) {
        return N_("Only with frame generation on.");
    }
    if (key == "journal_look" && !is("menu_style", "journal")) {
        return N_("Only with the Drake's journal menu style.");
    }
    if (key == "perf_tint" && !is("perf_look", "uncharted")) {
        return N_("Only with the Uncharted look of the performance display.");
    }
    if (key == "perf_opacity" && !is("perf_look", "classic")) {
        return N_("Only with the Classic look of the performance display.");
    }
    return nullptr;
}

bool Set(const Option& option, const std::string& value) {
    State& state = states[IndexOf(option)];
    std::string normal;
    if (!state.fixed.empty() || !Normal(option, value, normal) || normal == state.value) {
        return false;
    }
    // (what the menu shows greyed changes nothing here either)
    if (Unavailable(option)) {
        return false;
    }
    for (int i = 0; i < option.count; ++i) {
        if (normal == option.values[i] && Unavailable(option, i)) {
            return false;
        }
    }
    state.value = normal;
    if (option.live && ApplyLive(option, normal)) {
        state.applied = normal;
    }
    save_pending = true;
    save_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
    // A preset: its members follow. A member: a preset that says otherwise becomes "custom".
    Pairs(SetOf(option, normal), [](const std::string& key, const std::string& member_value) {
        if (const Option* member = Find(key.c_str())) {
            Set(*member, member_value);
        }
        return true;
    });
    LeavePresets(option, normal);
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

bool Shown(const Option& option) {
    return Pairs(option.when, [](std::string key, const std::string& value) {
        const bool wanted = key.empty() || key.back() != '!';
        if (!wanted) {
            key.pop_back();
        }
        const Option* other = Find(key.c_str());
        return !other || (states[IndexOf(*other)].value == value) == wanted;
    });
}

namespace {
// What the game writes to the store: the renderer's own keys (the HDR section, the developer options), then the
// table's: its values are the store's, also where the renderer runs with another (an upscaler the graphics card
// cannot run falls back).
std::vector<std::pair<std::string, std::string>> StorePairs() {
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
    return pairs;
}
} // namespace

bool SaveTick(bool force) {
    static bool ok = true;
    static int failed = 0;
    if (!loaded || !save_pending || (!force && std::chrono::steady_clock::now() < save_at)) {
        return ok;
    }
    save_pending = false;
    ok = BbSettings::WriteFile(StorePairs());
    // Not written (the file held or unreadable for longer than WriteFile waits): tried again in two seconds, for a
    // minute, so the change is not kept only for this session.
    failed = ok ? 0 : failed + 1;
    if (!ok && failed < 30) {
        save_pending = true;
        save_at = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    }
    return ok;
}

void Restart() {
    save_pending = true;
    SaveTick(true);
    runtime_restart();
    std::abort(); // (runtime_restart ends the process)
}

} // namespace BbOptions
