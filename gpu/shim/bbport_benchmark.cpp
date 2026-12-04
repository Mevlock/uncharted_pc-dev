// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the built-in benchmark (bbport_benchmark.h, docs/BENCHMARK.md).

#include "bbport_benchmark.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <imgui.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include <cpuid.h>

#include "bbport_i18n.h"
#include "bbport_menu_rows.h"
#include "bbport_overlay.h"
#include "bbport_perfhud.h"
#include "bbport_perfmon.h"
#include "bbport_settings.h"
#include "bbport_start.h"
#include "common/elf_info.h"
#include "video_core/renderer_vulkan/vk_low_latency.h"

extern "C" {
int runtime_savedata_mounted(void);         // runtime_savedata.c
void runtime_mouselook_pause(int paused);   // runtime_mouselook.c: the mouse turns no camera
unsigned runtime_mouselook_heading(float* degrees); // runtime_mouselook.c: the follow camera's heading, its count
void bbgpu_release_presents(void);          // bbgpu.cpp
void runtime_output_flush(void);            // probe.c: console output written before the end
[[noreturn]] void runtime_quit(int code);   // probe.c: the game ends (the main menu's Quit)
}
namespace Vulkan {
extern std::atomic<u32> g_bb_compiles_total, g_bb_worker_compiles_total; // vk_pipeline_cache.cpp
}

namespace BbBench {
namespace {

using BbI18n::T;
namespace fs = std::filesystem;

// ---- the scenes ------------------------------------------------------------------------------------------------
// One per game, at the port's usual test spots (the saves in the test notes are at these checkpoints). `stick`: the
// right stick's first deflection for the turn (the turn is steered to its schedule, Pan); `pan_s`: the measured part.
struct Scene {
    const char* id;
    int game;
    u32 task;
    const char* name;    ///< English, shown through T()
    const char* where;   ///< the checkpoint (the games' own task name) and chapter
    float stick;
};
constexpr Scene Scenes[] = {
    {"u1-jungle", 1, 0xc2d12bf8u, N_("Jungle"), "amazon-intro, chapter 2", 0.45f},
    {"u2-museum", 2, 0xc1b6cb9eu, N_("Museum courtyard"), "museum-courtyard-1-gate, chapter 2", 0.45f},
    {"u3-market", 3, 0x14d77ec3u, N_("Market"), "market, chapter 2", 0.26f},
};
constexpr const char* GameNames[] = {"", "Uncharted: Drake's Fortune", "Uncharted 2: Among Thieves",
                                     "Uncharted 3: Drake's Deception"};

// The timings (seconds).
constexpr double PanSeconds = 60.0;      ///< one measured turn (a pass)
/// BB_BENCHMARK_PASSES=<1-5> (default 1): that many turns in a row, measured as one run; the JSON has each pass's
/// average too (repeatability within a run vs between runs).
int Passes() {
    static const int n = [] {
        const char* v = std::getenv("BB_BENCHMARK_PASSES");
        const int p = v ? std::atoi(v) : 1;
        return std::clamp(p, 1, 5);
    }();
    return n;
}
double MeasureSeconds() {
    return PanSeconds * Passes();
}
constexpr double SettleSeconds = 10.0;   ///< steady play before it (the streaming and the crowd settle)
constexpr double SettleMaxSeconds = 40.0;
constexpr double ResultsSeconds = 10.0;
constexpr double FailSeconds = 8.0;
constexpr double StopHoldSeconds = 1.0;  ///< Esc / Options held this long stops the run (the pad's own input is held)

enum class State : int { Off, Boot, Settling, Measuring, Results, Failed, Quitting };

s64 NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
double Seconds(s64 ns) {
    return double(ns) * 1e-9;
}

struct Result {
    u32 frames = 0;
    double seconds = 0, avg_fps = 0, low1 = 0, low01 = 0, worst_ms = 0, p50 = 0, p95 = 0, p99 = 0;
    u32 over25 = 0, over33 = 0, over50 = 0;
};

Result Compute(const std::vector<float>& ms) {
    Result r;
    r.frames = u32(ms.size());
    if (ms.empty()) {
        return r;
    }
    double total = 0;
    for (float m : ms) {
        total += m;
        r.over25 += m > 25.0f;
        r.over33 += m > 33.3f;
        r.over50 += m > 50.0f;
    }
    r.seconds = total / 1000.0;
    r.avg_fps = total > 0 ? 1000.0 * double(ms.size()) / total : 0;
    std::vector<float> sorted = ms;
    std::sort(sorted.begin(), sorted.end(), std::greater<float>());
    const auto worst_mean = [&](double share) {
        const size_t n = std::max<size_t>(1, size_t(std::ceil(double(sorted.size()) * share)));
        double sum = 0;
        for (size_t i = 0; i < n; ++i) {
            sum += sorted[i];
        }
        return sum > 0 ? 1000.0 * double(n) / sum : 0.0;
    };
    // The lows as the port's test scripts give them: 1000 / the mean of the slowest 1 % (0.1 %) of the frame times.
    r.low1 = worst_mean(0.01);
    r.low01 = worst_mean(0.001);
    r.worst_ms = sorted.front();
    const auto pct = [&](double p) { // the frame time that `p` of the frames are faster than
        return double(sorted[std::min(sorted.size() - 1, size_t(double(sorted.size()) * (1.0 - p)))]);
    };
    r.p50 = pct(0.50);
    r.p95 = pct(0.95);
    r.p99 = pct(0.99);
    return r;
}

struct Machine {
    std::string gpu, driver, cpu, present_mode;
    u32 vendor = 0;
};

struct Run {
    std::mutex mutex;
    std::atomic<State> state{State::Off};
    const Scene* scene = nullptr;
    int game = 0, code = 0;
    s64 state_ns = 0;      ///< when the state began
    s64 first_hook_ns = 0; ///< the game's first frame hook
    s64 last_frame_ns = 0;
    s64 settle_ns = 0;     ///< steady play since
    s64 pan_ns = 0;        ///< the measured turn began
    std::vector<float> ms; ///< the measured frames
    std::vector<float> recent; ///< the frame times of the last frames (the window's graph), a ring
    size_t recent_next = 0;
    u32 compiles_at_start = 0, worker_compiles_at_start = 0;
    u32 compiles = 0, worker_compiles = 0;
    u32 gameplay_lost = 0;     ///< measured frames that were not gameplay (a menu, a cutscene)
    bool settle_timeout = false;
    // The live numbers (twice a second while measuring).
    s64 live_ns = 0;
    float live_fps = 0, live_low1 = 0;
    // The turn (pad thread): the heading turned through, the stick.
    std::atomic<float> pan_degrees{0}, pan_stick{0};
    std::atomic<bool> pan_closed{false};
    // The stop (pad thread): Esc / Options held since (0: not held), and the request once held StopHoldSeconds.
    std::atomic<s64> stop_held_ns{0};
    std::atomic<bool> stop_request{false};
    Result result;
    std::string fail_text;
    int exit_code = 0;
    std::string json_path, compare_text;
    bool compare_better = true;
    Machine machine;
    std::string settings_key;
};
Run g;

const char* Env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

// Frame pacing as it ran: the setting can ask for it while this card has it off (DecideForDevice:
// RTX 50-series desktop cards only) or a fault turned it off. "1" on, "0" off.
const char* PacingAsRun() {
    return Vulkan::LowLatency::EvenPresents() ? "1" : "0";
}

void Enter(State s, s64 now) {
    g.state_ns = now;
    g.state.store(s, std::memory_order_release);
}

void Fail(int code, std::string text) {
    std::printf("Benchmark: FAILED (exit %d): %s\n", code, text.c_str());
    std::fflush(stdout);
    std::scoped_lock lock{g.mutex};
    g.fail_text = std::move(text);
    g.exit_code = code;
    Enter(State::Failed, NowNs());
}

// ---- the results' settings -----------------------------------------------------------------------------------------
const char* UpscalerName(int u) {
    switch (u) {
    case BbSettings::UpscalerFsr3:
        return "FSR3";
    case BbSettings::UpscalerFsr4:
        return "FSR4";
    case BbSettings::UpscalerFsr411:
        return "FSR4.1";
    case BbSettings::UpscalerTaa:
        return "TAA";
    case BbSettings::UpscalerDlss:
        return "DLSS";
    case BbSettings::UpscalerXess:
        return "XeSS";
    default:
        return "off";
    }
}
const char* FrameGenName(int f) {
    return f == BbSettings::FrameGenFsr3 ? "FSR3" : f == BbSettings::FrameGenDlss ? "DLSS" : "off";
}

std::string CpuName() {
    unsigned regs[12] = {};
    unsigned max = 0, b = 0, c = 0, d = 0;
    __get_cpuid(0x80000000u, &max, &b, &c, &d);
    if (max < 0x80000004u) {
        return "unknown";
    }
    for (unsigned i = 0; i < 3; ++i) {
        __get_cpuid(0x80000002u + i, &regs[i * 4], &regs[i * 4 + 1], &regs[i * 4 + 2], &regs[i * 4 + 3]);
    }
    char name[49] = {};
    std::memcpy(name, regs, 48);
    std::string s = name;
    s.erase(0, s.find_first_not_of(' '));
    while (!s.empty() && s.back() == ' ') {
        s.pop_back();
    }
    return s;
}

std::string JsonText(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += char(c);
        } else if (c < 0x20) {
            char esc[8];
            std::snprintf(esc, sizeof(esc), "\\u%04x", c);
            out += esc;
        } else {
            out += char(c);
        }
    }
    return out + "\"";
}

std::string ReadFirstLine(const fs::path& path) {
    std::ifstream f(path);
    std::string line;
    std::getline(f, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
        line.pop_back();
    }
    return line;
}

fs::path UserDir() {
    const char* dir = std::getenv("BB_GPU_USER_DIR");
    return fs::path(dir && dir[0] ? dir : "user");
}

/// The port's version: the package's commit.txt and the launcher's VERSION line, next to the saves folder by default.
void PortVersion(std::string& version, std::string& commit) {
    const fs::path port = fs::absolute(UserDir()).parent_path();
    commit = ReadFirstLine(port / "commit.txt");
    std::ifstream f(port / "launcher" / "uncharted_launcher.py");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("VERSION = '", 0) == 0) {
            const size_t end = line.find('\'', 11);
            version = line.substr(11, end == std::string::npos ? std::string::npos : end - 11);
            break;
        }
    }
}

/// The settings that make two runs comparable (the previous run is looked up by this, with the scene).
std::string SettingsKey(const Machine& m) {
    const auto& v = BbSettings::Get();
    char key[512];
    std::snprintf(key, sizeof(key), "%s|%s|%s|%s|%s|dlss %s|fg %s x%d|vblank %s|limit %s%s|%s|latency %s|pacing %s%s|"
                                    "hdr %s|bloom %s|motion %s|%s",
                  Env("BB_RENDER_RES"), Env("BB_OUTPUT_RES"), Env("BB_SCENE_SIZE"),
                  UpscalerName(v.upscaler.load()), Env("BB_FULLSCREEN"), Env("BB_DLSS_PRESET"),
                  FrameGenName(v.frame_gen.load()), v.frame_gen_multiplier.load(), Env("BB_VBLANK_HZ"),
                  Env("BB_FPS_LIMIT_SHOWN"), Env("BB_FPS_LIMIT"), m.present_mode.c_str(), Env("BB_LOW_LATENCY"),
                  PacingAsRun(), Env("BB_EVEN_RELEASE"), Env("BB_HDR"), Env("BB_BLOOM"),
                  Env("BB_CHARACTER_MOTION"), m.gpu.c_str());
    return key;
}

/// A number after "key": in a JSON text (the files this writes), or NaN.
double JsonNumber(const std::string& text, const char* key) {
    const std::string k = std::string("\"") + key + "\":";
    const size_t at = text.find(k);
    if (at == std::string::npos) {
        return NAN;
    }
    return std::strtod(text.c_str() + at + k.size(), nullptr);
}
std::string JsonString(const std::string& text, const char* key) {
    const std::string k = std::string("\"") + key + "\": \"";
    const size_t at = text.find(k);
    if (at == std::string::npos) {
        return {};
    }
    std::string out;
    for (size_t i = at + k.size(); i < text.size() && text[i] != '"'; ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            ++i;
        }
        out += text[i];
    }
    return out;
}

/// The newest earlier run of this scene with these settings: "+3.2 % vs last run (date)".
void CompareWithLast(const fs::path& dir, const std::string& own_name) {
    std::error_code ec;
    std::string best_name, best_text;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const std::string name = entry.path().filename().string();
        if (entry.path().extension() != ".json" || name == own_name || name <= best_name) {
            continue;
        }
        std::ifstream f(entry.path());
        std::stringstream text;
        text << f.rdbuf();
        const std::string t = text.str();
        char task[16];
        std::snprintf(task, sizeof(task), "%08x", g.scene->task);
        if (JsonString(t, "scene") == g.scene->id && JsonString(t, "task_id") == task &&
            JsonString(t, "settings_key") == g.settings_key &&
            JsonString(t, "result") == "done") {
            best_name = name;
            best_text = t;
        }
    }
    if (best_name.empty()) {
        g.compare_text = T("First run with these settings");
        return;
    }
    const double avg = JsonNumber(best_text, "avg_fps"), low = JsonNumber(best_text, "low1_fps");
    if (!(avg > 0) || !(low > 0)) {
        return;
    }
    const double d_avg = (g.result.avg_fps / avg - 1.0) * 100.0, d_low = (g.result.low1 / low - 1.0) * 100.0;
    char text[160];
    std::snprintf(text, sizeof(text), T("%+.1f %% avg, %+.1f %% 1%% low vs last run"), d_avg, d_low);
    g.compare_text = text;
    g.compare_better = d_avg >= -1.0;
    std::printf("Benchmark: vs %s: average %.1f -> %.1f fps (%+.1f %%), 1%% low %.1f -> %.1f (%+.1f %%)\n",
                best_name.c_str(), avg, g.result.avg_fps, d_avg, low, g.result.low1, d_low);
}

void WriteJson() {
    const Result& r = g.result;
    const auto& v = BbSettings::Get();
    const auto& info = Common::ElfInfo::Instance();
    std::string version, commit;
    PortVersion(version, commit);
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char stamp[32], iso[40];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H%M%S", &local);
    std::strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%S", &local);
    const fs::path dir = UserDir() / "benchmarks";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string name = std::string(stamp) + "_u" + std::to_string(g.game) + ".json";
    std::ostringstream j;
    j.setf(std::ios::fixed);
    j.precision(2);
    j << "{\n  \"format\": 1,\n";
    j << "  \"result\": \"done\",\n";
    j << "  \"time\": " << JsonText(iso) << ",\n";
    j << "  \"scene\": " << JsonText(g.scene->id) << ",\n";
    j << "  \"scene_name\": " << JsonText(g.scene->name) << ",\n";
    j << "  \"checkpoint\": " << JsonText(g.scene->where) << ",\n";
    char task[16];
    std::snprintf(task, sizeof(task), "%08x", g.scene->task);
    j << "  \"task_id\": " << JsonText(task) << ",\n";
    j << "  \"game\": {\"number\": " << g.game << ", \"name\": " << JsonText(GameNames[g.game])
      << ", \"title_id\": " << JsonText(std::string(info.GameSerial()))
      << ", \"app_version\": " << JsonText(std::string(info.AppVer()))
      << ", \"game_code\": " << JsonText(g.code == 100 ? "1.00" : "1.02") << "},\n";
    j << "  \"port\": {\"version\": " << JsonText(version) << ", \"commit\": " << JsonText(commit) << "},\n";
    j << "  \"machine\": {\"gpu\": " << JsonText(g.machine.gpu) << ", \"gpu_vendor_id\": " << g.machine.vendor
      << ", \"driver\": " << JsonText(g.machine.driver) << ", \"cpu\": " << JsonText(g.machine.cpu) << "},\n";
    j << "  \"settings\": {\n";
    j << "    \"render_size\": " << JsonText(Env("BB_RENDER_RES")) << ",\n";
    j << "    \"output_size\": " << JsonText(Env("BB_OUTPUT_RES")) << ",\n";
    j << "    \"scene_size\": " << JsonText(Env("BB_SCENE_SIZE")) << ",\n";
    j << "    \"active_render_size\": \"" << v.active_render_width.load() << "x" << v.active_render_height.load()
      << "\",\n";
    j << "    \"window_size\": " << JsonText(Env("BB_WINDOW_SIZE")) << ",\n";
    j << "    \"fullscreen\": " << JsonText(Env("BB_FULLSCREEN")) << ",\n";
    j << "    \"upscaler\": " << JsonText(UpscalerName(v.upscaler.load())) << ",\n";
    j << "    \"dlss_model\": " << JsonText(Env("BB_DLSS_PRESET")) << ",\n";
    j << "    \"frame_generation\": " << JsonText(FrameGenName(v.frame_gen.load())) << ",\n";
    j << "    \"frame_generation_multiplier\": " << v.frame_gen_multiplier.load() << ",\n";
    j << "    \"frame_rate\": " << JsonText(Env("BB_VBLANK_HZ")) << ",\n";
    j << "    \"fps_limit\": " << JsonText(Env("BB_FPS_LIMIT_SHOWN")[0] ? Env("BB_FPS_LIMIT_SHOWN") : "0") << ",\n";
    j << "    \"present_mode\": " << JsonText(g.machine.present_mode) << ",\n";
    j << "    \"low_latency\": " << JsonText(Env("BB_LOW_LATENCY")) << ",\n";
    j << "    \"frame_pacing\": " << JsonText(PacingAsRun()) << ",\n";
    j << "    \"hdr\": " << JsonText(Env("BB_HDR")[0] ? Env("BB_HDR") : "0") << ",\n";
    j << "    \"bloom\": " << JsonText(Env("BB_BLOOM")[0] ? Env("BB_BLOOM") : "1") << ",\n";
    j << "    \"character_motion\": " << JsonText(Env("BB_CHARACTER_MOTION")) << ",\n";
    j << "    \"ultrawide\": " << JsonText(Env("BB_ULTRAWIDE")) << "\n  },\n";
    j << "  \"settings_key\": " << JsonText(g.settings_key) << ",\n";
    j << "  \"passes\": " << Passes() << ",\n";
    j << "  \"pass_avg_fps\": [";
    {
        double t = 0, sum = 0;
        u32 n = 0;
        int pass = 1;
        bool first = true;
        for (const float& m : g.ms) {
            t += m;
            sum += m;
            ++n;
            if (t >= 1000.0 * PanSeconds * pass || &m == &g.ms.back()) {
                j << (first ? "" : ", ") << (sum > 0 ? 1000.0 * double(n) / sum : 0.0);
                first = false;
                sum = 0;
                n = 0;
                ++pass;
            }
        }
    }
    j << "],\n";
    j << "  \"pan\": {\"seconds\": " << MeasureSeconds() << ", \"degrees\": " << g.pan_degrees.load()
      << ", \"steered\": " << (g.pan_closed.load() ? "true" : "false") << "},\n";
    j << "  \"settle_timeout\": " << (g.settle_timeout ? "true" : "false") << ",\n";
    j << "  \"frames_not_gameplay\": " << g.gameplay_lost << ",\n";
    j << "  \"shader_compiles\": {\"in_play\": " << g.compiles << ", \"background\": " << g.worker_compiles << "},\n";
    j << "  \"frames\": " << r.frames << ",\n";
    j << "  \"seconds\": " << r.seconds << ",\n";
    j << "  \"avg_fps\": " << r.avg_fps << ",\n";
    j << "  \"low1_fps\": " << r.low1 << ",\n";
    j << "  \"low01_fps\": " << r.low01 << ",\n";
    j << "  \"worst_ms\": " << r.worst_ms << ",\n";
    j << "  \"p50_ms\": " << r.p50 << ",\n";
    j << "  \"p95_ms\": " << r.p95 << ",\n";
    j << "  \"p99_ms\": " << r.p99 << ",\n";
    j << "  \"frames_over_25ms\": " << r.over25 << ",\n";
    j << "  \"frames_over_33ms\": " << r.over33 << ",\n";
    j << "  \"frames_over_50ms\": " << r.over50 << ",\n";
    // the frame rate of each second of the turn
    j << "  \"fps_per_second\": [";
    {
        double t = 0;
        u32 n = 0, second = 1;
        bool first = true;
        for (float m : g.ms) {
            t += m;
            ++n;
            if (t >= 1000.0 * second) {
                j << (first ? "" : ", ") << double(n);
                first = false;
                n = 0;
                ++second;
            }
        }
    }
    j << "],\n  \"frame_times_ms\": [";
    j.precision(3);
    for (size_t i = 0; i < g.ms.size(); ++i) {
        j << (i ? (i % 20 ? ", " : ",\n    ") : "") << g.ms[i];
    }
    j << "]\n}\n";
    const fs::path path = dir / name;
    {
        std::ofstream f(path.string() + ".tmp", std::ios::binary);
        f << j.str();
    }
    fs::rename(path.string() + ".tmp", path, ec);
    g.json_path = path.string();
    std::printf("Benchmark: results written to %s\n", g.json_path.c_str());
    CompareWithLast(dir, name);
}

const Scene* FindScene(int game) {
    const char* want = std::getenv("BB_BENCHMARK");
    if (!want) {
        return nullptr;
    }
    if (!std::strcmp(want, "1")) {
        for (const Scene& s : Scenes) {
            if (s.game == game) {
                return &s;
            }
        }
        return nullptr;
    }
    for (const Scene& s : Scenes) {
        if (!std::strcmp(want, s.id)) {
            return &s;
        }
    }
    return nullptr;
}

/// The results in the log, one line.
void LogResult() {
    const Result& r = g.result;
    std::printf("Benchmark: %s: %u frames in %.1f s: average %.1f fps, 1%% low %.1f, 0.1%% low %.1f, worst %.1f ms, "
                ">25 ms %u, >33 ms %u, >50 ms %u; turned %.0f degrees (%s); compiles in play %u, background %u\n",
                g.scene->id, r.frames, r.seconds, r.avg_fps, r.low1, r.low01, r.worst_ms, r.over25, r.over33,
                r.over50, double(g.pan_degrees.load()), g.pan_closed.load() ? "steered" : "fixed stick", g.compiles,
                g.worker_compiles);
    if (Passes() > 1) {
        // each pass's average (repeatability within the run)
        std::printf("Benchmark: passes:");
        double t = 0, sum = 0;
        u32 n = 0;
        int pass = 1;
        for (size_t i = 0; i < g.ms.size(); ++i) {
            t += g.ms[i];
            sum += g.ms[i];
            ++n;
            if (t >= 1000.0 * PanSeconds * pass || i + 1 == g.ms.size()) {
                std::printf(" %.1f", sum > 0 ? 1000.0 * double(n) / sum : 0.0);
                sum = 0;
                n = 0;
                ++pass;
            }
        }
        std::printf(" fps\n");
    }
    std::fflush(stdout);
}

[[noreturn]] void ExitNow(int code) {
    std::fflush(nullptr);
    bbgpu_release_presents();
    std::fflush(nullptr);
    runtime_output_flush();
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), UINT(code));
#endif
    std::_Exit(code);
}

} // namespace

bool Enabled() {
    static const bool on = [] {
        const char* e = std::getenv("BB_BENCHMARK");
        return e && e[0] && std::strcmp(e, "0") != 0;
    }();
    return on;
}

bool Shown() {
    const State s = g.state.load(std::memory_order_acquire);
    return s != State::Off && s != State::Quitting;
}

void SetGpu(vk::PhysicalDevice device) {
    vk::PhysicalDeviceDriverProperties driver{};
    vk::PhysicalDeviceProperties2 props{.pNext = &driver};
    device.getProperties2(&props);
    std::scoped_lock lock{g.mutex};
    g.machine.gpu = props.properties.deviceName.data();
    g.machine.vendor = props.properties.vendorID;
    const u32 dv = props.properties.driverVersion;
    char text[160];
    if (props.properties.vendorID == 0x10de) { // NVIDIA: 10.8.8.6 bits, shown as 581.29
        std::snprintf(text, sizeof(text), "%u.%02u", dv >> 22, (dv >> 14) & 0xff);
    } else {
        std::snprintf(text, sizeof(text), "%u.%u.%u", VK_API_VERSION_MAJOR(dv), VK_API_VERSION_MINOR(dv),
                      VK_API_VERSION_PATCH(dv));
    }
    std::string d = text;
    if (driver.driverName[0]) {
        d += std::string(" (") + driver.driverName.data() + (driver.driverInfo[0] ? ", " : "") +
             driver.driverInfo.data() + ")";
    }
    g.machine.driver = d;
}

void SetPresentMode(const char* name) {
    std::scoped_lock lock{g.mutex};
    g.machine.present_mode = name ? name : "";
}

void CheckShadersPrepared(bool prepared, const char* why) {
    if (!Enabled() || prepared) {
        return;
    }
    std::printf("Benchmark: REFUSED: the shaders are not prepared for this game (%s). Start the game once without "
                "the benchmark and let the shader preparation finish; a benchmark without it measures shader "
                "compiles, not the game (exit %d)\n",
                why, int(ExitShadersNotPrepared));
    ExitNow(ExitShadersNotPrepared);
}

void GameFrame(s64 at_ns) {
    if (!Enabled()) {
        return;
    }
    const State state = g.state.load(std::memory_order_acquire);
    std::scoped_lock lock{g.mutex};
    const s64 interval = g.last_frame_ns ? at_ns - g.last_frame_ns : 0;
    g.last_frame_ns = at_ns;
    const float ms = float(double(interval) / 1e6);
    if (interval > 0 && interval < 2'000'000'000) {
        if (g.recent.size() < 240) {
            g.recent.push_back(ms);
        } else {
            g.recent[g.recent_next] = ms;
            g.recent_next = (g.recent_next + 1) % g.recent.size();
        }
    }
    const s64 now = NowNs();
    const bool playing = BbStart::GameplaySeconds() > 0.0;
    switch (state) {
    case State::Settling:
        // steady play: gameplay frames, none of them slower than 100 ms (a load, a stall)
        if (!playing || ms > 100.0f) {
            g.settle_ns = now;
        }
        if (Seconds(now - g.settle_ns) >= SettleSeconds || Seconds(now - g.state_ns) > SettleMaxSeconds) {
            g.settle_timeout = Seconds(now - g.settle_ns) < SettleSeconds;
            std::printf("Benchmark: %s after %.1f s: measuring %.0f s\n",
                        g.settle_timeout ? "no steady play (settle time out)" : "steady", Seconds(now - g.state_ns),
                        MeasureSeconds());
            g.ms.clear();
            g.ms.reserve(size_t(MeasureSeconds() * 600));
            g.compiles_at_start = Vulkan::g_bb_compiles_total.load(std::memory_order_relaxed);
            g.worker_compiles_at_start = Vulkan::g_bb_worker_compiles_total.load(std::memory_order_relaxed);
            g.pan_ns = now;
            g.live_ns = now;
            Enter(State::Measuring, now);
        }
        break;
    case State::Measuring: {
        // (the first interval spans the switch: it belongs to the settling)
        if (interval > 0 && at_ns - interval >= g.pan_ns) {
            g.ms.push_back(ms);
            g.gameplay_lost += !playing;
        }
        if (now - g.live_ns >= 500'000'000 && !g.ms.empty()) {
            g.live_ns = now;
            const size_t from = g.ms.size() > 400 ? g.ms.size() - 400 : 0;
            double sum = 0;
            size_t n = 0;
            for (size_t i = g.ms.size(); i-- > from && sum < 1000.0;) {
                sum += g.ms[i];
                ++n;
            }
            g.live_fps = sum > 0 ? float(1000.0 * double(n) / sum) : 0.0f;
            g.live_low1 = float(Compute(g.ms).low1);
        }
        if (Seconds(now - g.pan_ns) >= MeasureSeconds()) {
            g.compiles = Vulkan::g_bb_compiles_total.load(std::memory_order_relaxed) - g.compiles_at_start;
            g.worker_compiles =
                Vulkan::g_bb_worker_compiles_total.load(std::memory_order_relaxed) - g.worker_compiles_at_start;
            g.result = Compute(g.ms);
            g.machine.cpu = CpuName();
            g.settings_key = SettingsKey(g.machine);
            LogResult();
            WriteJson();
            Enter(State::Results, now);
        }
        break;
    }
    default:
        break;
    }
}

} // namespace BbBench

// ---- the game's thread (runtime_checkpoint.c: the menu manager's frame hook) -------------------------------------
/// Each game frame, before BbStart's (bbport_start_game_frame): the scene's start, then the end of the run.
extern "C" void bbport_bench_game_frame(int game, int code) {
    using namespace BbBench;
    if (!Enabled()) {
        return;
    }
    const s64 now = NowNs();
    State state = g.state.load(std::memory_order_acquire);
    if (state == State::Off) {
        g.game = game;
        g.code = code;
        g.first_hook_ns = now;
        g.scene = FindScene(game);
        std::printf("Benchmark: %s (game %d, game code %s)\n", g.scene ? g.scene->id : "no scene", game,
                    code == 100 ? "1.00" : "1.02");
        std::fflush(stdout);
        runtime_mouselook_pause(1); // the player's mouse turns no camera during the run
        Enter(State::Boot, now);
        if (!g.scene) {
            Fail(ExitUnknownScene, std::string("BB_BENCHMARK=") + std::getenv("BB_BENCHMARK") +
                                       " is not a scene of this game (u1-jungle, u2-museum, u3-market or 1)");
        } else if (g.scene->game != game) {
            Fail(ExitUnknownScene, std::string("the scene ") + g.scene->id + " is not in the game started (Uncharted " +
                                       std::to_string(game) + ")");
        } else {
            // the start into the scene's checkpoint: the general one (BB_START_CHECKPOINT's), in practice mode
            BbStart::RequestCheckpoint(g.scene->task);
        }
        return;
    }
    if (g.stop_request.exchange(false) && state != State::Quitting) {
        // the player held Esc / Options: the run ends now, the way the main menu's Quit ends the game (results shown
        // or failed: they only close sooner, their exit code stays)
        if (state == State::Results || state == State::Failed) {
            std::printf("Benchmark: closed early by the player\n");
        } else {
            std::printf("Benchmark: STOPPED by the player (Esc / Options held, exit %d): no results\n", int(ExitStopped));
            std::scoped_lock lock{g.mutex};
            g.exit_code = ExitStopped;
        }
        std::fflush(stdout);
        Enter(State::Quitting, now);
        return;
    }
    switch (state) {
    case State::Boot:
        switch (BbStart::Current()) {
        case BbStart::Phase::Playing:
            std::printf("Benchmark: in play %.1f s after the first frame: settling\n", Seconds(now - g.first_hook_ns));
            {
                std::scoped_lock lock{g.mutex};
                g.settle_ns = now;
            }
            Enter(State::Settling, now);
            break;
        case BbStart::Phase::Failed: {
            const std::string why = BbStart::FailText();
            Fail(why.find("not supported") != std::string::npos || why.find("not available") != std::string::npos ||
                         why.find("no such task") != std::string::npos
                     ? ExitNotSupported
                     : ExitSceneNotReached,
                 std::string(T("The scene was not reached: ")) + why);
            break;
        }
        default:
            break;
        }
        return;
    case State::Results:
        if (Seconds(now - g.state_ns) >= ResultsSeconds) {
            Enter(State::Quitting, now);
        }
        return;
    case State::Failed:
        if (Seconds(now - g.state_ns) >= FailSeconds) {
            Enter(State::Quitting, now);
        }
        return;
    case State::Quitting: {
        // as the main menu's Quit: a save being written finishes first (at most 5 s)
        std::printf("Benchmark: closing the game (exit %d)\n", g.exit_code);
        std::fflush(stdout);
        for (int i = 0; i < 100 && runtime_savedata_mounted(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        runtime_quit(g.exit_code);
    }
    default:
        return;
    }
}

// ---- the pad thread ----------------------------------------------------------------------------------------------
/// The player's own Options (the keyboard's Esc / Enter, the controller's Options) before the run's hold hides it:
/// held StopHoldSeconds while a run is on, it asks the game's thread to stop the run (bbport_bench_game_frame).
extern "C" void bbport_bench_stop_key(int held) {
    using namespace BbBench;
    if (!Enabled()) {
        return;
    }
    const State state = g.state.load(std::memory_order_acquire);
    if (!held || state == State::Off || state == State::Quitting) {
        g.stop_held_ns.store(0, std::memory_order_relaxed);
        return;
    }
    const s64 now = NowNs();
    s64 since = g.stop_held_ns.load(std::memory_order_relaxed);
    if (!since) {
        g.stop_held_ns.store(since = now, std::memory_order_relaxed);
    }
    if (Seconds(now - since) >= StopHoldSeconds && !g.stop_request.exchange(true)) {
        std::printf("Benchmark: Esc / Options held %.0f s: stopping\n", StopHoldSeconds);
        std::fflush(stdout);
    }
}

/// The input while the run holds it (1): nothing pressed, the right stick turning during the measured part.
/// The turn is steered to its schedule (360 degrees evenly over PanSeconds) by the follow camera's heading, so the
/// same view is on screen at the same moment of every run whatever the game's stick curve and camera speed; without
/// a heading (that camera's hook not in this release) the stick stays at the scene's deflection.
extern "C" int bbport_bench_pad(uint8_t* right_x, uint8_t* right_y) {
    using namespace BbBench;
    if (!Enabled()) {
        return 0;
    }
    const State state = g.state.load(std::memory_order_acquire);
    if (state == State::Off || state == State::Boot) {
        return 0;
    }
    *right_x = 128;
    *right_y = 128;
    static s64 pan_ns = 0, last_ns = 0, heading_ns = 0;
    static unsigned last_seq = 0;
    static float last_heading = 0, turned = 0, integral = 0, logged = -1;
    static int sign = 0;
    if (state != State::Measuring) {
        pan_ns = 0;
        return 1;
    }
    const s64 now = NowNs();
    if (!pan_ns) {
        std::scoped_lock lock{g.mutex};
        pan_ns = g.pan_ns;
        last_ns = now;
        heading_ns = 0;
        turned = integral = 0;
        logged = -1;
        sign = 0;
        last_seq = runtime_mouselook_heading(&last_heading);
    }
    const float t = float(Seconds(now - pan_ns));
    const float dt = std::min(0.1f, float(Seconds(now - last_ns)));
    last_ns = now;
    float heading = 0;
    const unsigned seq = runtime_mouselook_heading(&heading);
    if (seq != last_seq) {
        float delta = heading - last_heading;
        delta -= 360.0f * std::floor((delta + 180.0f) / 360.0f);
        turned += delta;
        last_heading = heading;
        last_seq = seq;
        heading_ns = now;
        if (!sign && std::abs(turned) > 5.0f) {
            sign = turned > 0 ? 1 : -1;
        }
    }
    const bool closed = heading_ns && Seconds(now - heading_ns) < 1.0;
    const float done = sign ? turned * float(sign) : std::abs(turned);
    const float target = 360.0f * std::min(float(Passes()), t / float(PanSeconds));
    float stick = g.scene->stick;
    if (closed) {
        // position error (degrees) -> stick: proportional plus a slow integral (it finds the deflection the game's
        // curve needs for 6 degrees a second)
        const float error = target - done;
        integral = std::clamp(integral + 0.0015f * error * dt, -0.5f, 0.5f);
        stick = std::clamp(g.scene->stick + 0.006f * error + integral, 0.15f, 1.0f);
    }
    if (t >= float(MeasureSeconds())) {
        stick = 0;
    }
    g.pan_degrees.store(done, std::memory_order_relaxed);
    g.pan_stick.store(stick, std::memory_order_relaxed);
    g.pan_closed.store(g.pan_closed.load(std::memory_order_relaxed) || closed, std::memory_order_relaxed);
    if (std::floor(t / 5.0f) != logged) {
        logged = std::floor(t / 5.0f);
        std::printf("Benchmark: turn at %.0f s: %.0f of %.0f degrees, stick %.2f (right x %d), camera heading %.1f "
                    "(%u updates)%s\n",
                    double(t), double(done), double(target), double(stick),
                    int(std::clamp(128.0f + stick * 127.0f, 0.0f, 255.0f)), double(heading), seq,
                    closed ? "" : " (no camera heading: fixed stick)");
    }
    *right_x = uint8_t(std::clamp(128.0f + stick * 127.0f, 0.0f, 255.0f));
    return 1;
}

// ---- the panel ---------------------------------------------------------------------------------------------------
// The performance display's own panel (bbport_perfhud.h DrawBenchmark: its look, corner, size, fonts, graph), with
// the run's numbers.
namespace BbBench {

void Draw(float scale, ImFont* game_font) {
    const State state = g.state.load(std::memory_order_acquire);
    if (state == State::Off || state == State::Quitting) {
        return;
    }
    std::scoped_lock lock{g.mutex};
    const s64 now = NowNs();
    BbPerfHud::BenchView view;
    view.game = g.game >= 1 && g.game <= 3 ? GameNames[g.game] : "Uncharted";
    view.scene = g.scene ? T(g.scene->name) : "";
    char status_value[64] = "", closing[64] = "", gpu[200] = "";
    static float graph[BbPerfMon::GraphFrames];
    int graph_count = 0;
    const bool results = state == State::Results || state == State::Failed;
    if (!results) {
        // the last frames, oldest first
        const size_t n = g.recent.size();
        for (size_t i = 0; i < n && graph_count < BbPerfMon::GraphFrames; ++i) {
            graph[graph_count++] = g.recent[(g.recent_next + i) % n];
        }
        if (state == State::Measuring) {
            const double left = std::max(0.0, MeasureSeconds() - Seconds(now - g.pan_ns));
            view.status = T("Measuring");
            std::snprintf(status_value, sizeof(status_value), T("%.0f s left"), std::ceil(left));
            view.progress = float(1.0 - left / MeasureSeconds());
            view.fps = g.live_fps;
            view.frame_ms = g.live_fps > 0 ? 1000.0f / g.live_fps : 0.0f;
            view.low1 = g.ms.size() >= 100 ? g.live_low1 : -1.0f;
            view.low01 = -1.0f;
            float worst = 0;
            for (float m : g.ms) {
                worst = std::max(worst, m);
            }
            view.worst_ms = worst;
        } else {
            view.status = state == State::Boot ? T("Loading the scene") : T("Waiting for steady play");
            view.progress = 0.0f;
            const size_t from = n > 60 ? n - 60 : 0;
            double sum = 0;
            for (size_t i = from; i < n; ++i) {
                sum += g.recent[(g.recent_next + i) % n];
            }
            view.fps = sum > 0 ? float(1000.0 * double(n - from) / sum) : 0.0f;
            view.frame_ms = view.fps > 0 ? 1000.0f / view.fps : 0.0f;
        }
    } else {
        view.results = true;
        const Result& r = g.result;
        view.fps = float(r.avg_fps);
        view.low1 = float(r.low1);
        view.low01 = float(r.low01);
        view.worst_ms = float(r.worst_ms);
        view.over33 = r.over33;
        view.compare = g.compare_text.c_str();
        view.compare_worse = !g.compare_better;
        if (state == State::Failed) {
            view.status = T("Stopped");
            view.failure = g.fail_text.c_str();
        }
        // the whole run in the graph: the slowest frame of each slice
        if (!g.ms.empty()) {
            const size_t slices = std::min<size_t>(BbPerfMon::GraphFrames, g.ms.size());
            for (size_t i = 0; i < slices; ++i) {
                const size_t a = i * g.ms.size() / slices, b = std::max(a + 1, (i + 1) * g.ms.size() / slices);
                float slowest = 0;
                for (size_t k = a; k < b; ++k) {
                    slowest = std::max(slowest, g.ms[k]);
                }
                graph[graph_count++] = slowest;
            }
        }
        std::snprintf(gpu, sizeof(gpu), "%s  \xC2\xB7  %s", g.machine.gpu.c_str(), g.machine.driver.c_str());
        view.gpu = gpu;
        const double left = std::max(0.0, (state == State::Failed ? FailSeconds : ResultsSeconds) -
                                              Seconds(now - g.state_ns));
        std::snprintf(closing, sizeof(closing), T("The game closes in %.0f s"), std::ceil(left));
        view.closing = closing;
    }
    if (!results) {
        // the run holds the controls: the one key that still works, and its hold while it is held
        view.closing = g.stop_held_ns.load(std::memory_order_relaxed) ? T("Stopping...")
                                                                       : T("Hold Esc or Options to stop");
    }
    view.status_value = status_value;
    view.frames = graph;
    view.frame_count = graph_count;
    BbPerfHud::DrawBenchmark(view, scale, game_font);
}

} // namespace BbBench
