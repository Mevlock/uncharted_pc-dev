// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_settings.h"

#include "bbport_live.h"

#include <algorithm>
#include <cmath>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <thread>
#include <string_view>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#include <dxgi1_6.h>
#else
#include <unistd.h>
#endif

namespace BbSettings {

namespace {

const char* Path() {
    const char* env = std::getenv("BB_CONFIG");
    return env && env[0] ? env : "bbport.ini";
}

float Clamp(float v, float lo, float hi) {
    return std::clamp(v, lo, hi);
}

// hdr_peak_nits=auto: the peak brightness Windows reports for the brightest display in HDR mode
// (DXGI output MaxLuminance, from the display's EDID or its Windows HDR calibration); 0 when there
// is none.
float DisplayPeakNits() {
#ifdef _WIN32
    using Create = HRESULT(WINAPI*)(REFIID, void**);
    HMODULE dxgi = LoadLibraryA("dxgi.dll");
    auto create = dxgi ? reinterpret_cast<Create>(GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
    IDXGIFactory1* factory = nullptr;
    if (!create || FAILED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
        return 0.0f;
    }
    float best = 0.0f;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
        IDXGIOutput* output = nullptr;
        for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
            IDXGIOutput6* output6 = nullptr;
            if (SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput6),
                                                 reinterpret_cast<void**>(&output6)))) {
                DXGI_OUTPUT_DESC1 desc{};
                if (SUCCEEDED(output6->GetDesc1(&desc)) &&
                    desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
                    best = std::max(best, desc.MaxLuminance);
                }
                output6->Release();
            }
            output->Release();
        }
        adapter->Release();
    }
    factory->Release();
    return best;
#elif defined(__linux__)
    // The brightest connected display whose EDID declares HDR10 (CTA-861 HDR static metadata block, extended tag 6,
    // SMPTE ST 2084 EOTF): its desired content max luminance, 50 * 2^(cv/32) nits, what KDE Plasma shows as the
    // display's peak brightness ("HDR color profile source: EDID"). (Windows takes the DXGI output in HDR mode; the
    // desktop's HDR switch is not visible here, but this is read only when the game runs HDR, which needs it.)
    float best = 0.0f;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/sys/class/drm", ec)) {
        std::ifstream status(entry.path() / "status");
        std::string state;
        if (!(status >> state) || state != "connected") {
            continue;
        }
        std::ifstream file(entry.path() / "edid", std::ios::binary);
        const std::string edid((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        for (size_t base = 128; base + 128 <= edid.size(); base += 128) {
            const auto* b = reinterpret_cast<const unsigned char*>(edid.data() + base);
            if (b[0] != 0x02) {
                continue; // not a CTA-861 extension
            }
            for (size_t i = 4; i < b[2] && i < 127;) {
                const unsigned tag = b[i] >> 5, len = b[i] & 31;
                if (tag == 7 && len >= 4 && i + 4 < 128 && b[i + 1] == 6 && (b[i + 2] & 0x04)) {
                    best = std::max(best, 50.0f * std::exp2(float(b[i + 4]) / 32.0f));
                }
                i += 1 + len;
            }
        }
    }
    return best;
#else
    return 0.0f;
#endif
}

void Set(Values& v, const std::string& key, const std::string& value) {
    const float f = float(std::atof(value.c_str()));
    const int i = std::atoi(value.c_str());
    if (key == "upscaler") {
        for (int u = 0; u < UpscalerCount; ++u) {
            if (value == UpscalerName(u)) {
                v.upscaler = u;
            }
        }
    } else if (key == "frame_gen") {
        for (int g = 0; g < FrameGenCount; ++g) {
            if (value == FrameGenName(g)) {
                v.frame_gen = g;
            }
        }
    } else if (key == "frame_gen_multiplier") {
        v.frame_gen_multiplier = std::clamp(i, 2, 4);
    } else if (key == "preset") {
        v.preset = std::clamp(i, 0, PresetCount - 1);
    } else if (key == "sharpen") {
        v.sharpen = i != 0;
    } else if (key == "sharpness") {
        v.sharpness_auto = value == "auto";
        v.sharpness = v.sharpness_auto ? AutoSharpness(v.upscaler) : Clamp(f, 0.0f, 2.0f);
    } else if (key == "jitter") {
        v.jitter = i != 0;
    } else if (key == "reactive") {
        // Files from before 0.3.6.67 wrote reactive=0 (the default then) on every save: only an
        // explicit 1 is taken from that key; reactive_mask (BB_REACTIVE) is the setting now.
        if (i != 0) v.reactive = true;
    } else if (key == "reactive_mask") {
        v.reactive = i != 0;
    } else if (key == "object_motion") {
        v.object_motion = i != 0;
    } else if (key == "character_motion") {
        v.character_motion = i != 0;
    } else if (key == "reactive_scale") {
        v.reactive_scale = Clamp(f, 0.0f, 16.0f);
    } else if (key == "reactive_threshold") {
        v.reactive_threshold = Clamp(f, 0.0f, 1.0f);
    } else if (key == "reactive_max") {
        v.reactive_max = Clamp(f, 0.0f, 1.0f);
    } else if (key == "debug_view") {
        v.debug_view = std::clamp(i, 0, DebugViewCount - 1);
    } else if (key == "perf_display") {
        v.show_fps = value == "fps" || value == "full";
        v.show_fps_graph = value == "full";
    } else if (key.rfind("perf_show_", 0) == 0) {
        for (unsigned bit = 0; bit < std::size(PerfShowNames); ++bit) {
            if (key.compare(10, std::string::npos, PerfShowNames[bit]) == 0) {
                if (i != 0) {
                    v.perf_show.fetch_or(1u << bit);
                } else {
                    v.perf_show.fetch_and(~(1u << bit));
                }
            }
        }
    } else if (key == "perf_look") {
        v.perf_look = value == "uncharted" ? PerfLookUncharted : value == "minimal" ? PerfLookMinimal : PerfLookClassic;
    } else if (key == "perf_tint") {
        v.perf_sepia = value == "sepia";
    } else if (key == "perf_size") {
        v.perf_size = Clamp(f, 70.0f, 160.0f) / 100.0f;
    } else if (key == "perf_opacity") {
        v.perf_opacity = Clamp(f, 0.0f, 100.0f) / 100.0f;
    } else if (key == "perf_graph_height") {
        v.perf_graph_height = Clamp(f, 50.0f, 250.0f) / 100.0f;
    } else if (key == "perf_graph_frames") {
        v.perf_graph_frames = std::clamp(i, 30, PerfGraphFramesMax);
    } else if (key == "journal_look") {
        v.journal_look = value == "a" ? 0 : value == "b" ? 1 : 2;
    } else if (key == "body_font") {
        // (no option of the menu: the faces are compared through BB_BODY_FONT and the menu script's `bodyfont`)
        static constexpr const char* fonts[] = {"auto", "source", "fira", "garamond", "crimson", "bundled"};
        static constexpr const char* long_names[] = {"auto", "source_sans", "fira_sans", "eb_garamond", "crimson_pro",
                                                     "bundled"};
        v.body_font = 0;
        for (int font = 0; font < 6; ++font) {
            if (value == fonts[font] || value == long_names[font]) {
                v.body_font = font;
            }
        }
    } else if (key == "menu_style") {
        v.menu_style = value == "classic" ? 0 : value == "uncharted" ? 1 : 2;
    } else if (key == "menu_sounds") {
        v.menu_sounds = Clamp(f, 0.0f, 100.0f) / 100.0f;
    } else if (key == "menu_size") {
        v.menu_size = Clamp(f, 70.0f, 160.0f) / 100.0f;
    } else if (key == "perf_corner") {
        static constexpr const char* corners[] = {"top_left", "top_right", "bottom_left", "bottom_right"};
        for (int c = 0; c < 4; ++c) {
            if (value == corners[c]) {
                v.perf_corner = c;
            }
        }
    } else if (key == "show_fps") {
        v.show_fps = i != 0;
    } else if (key == "show_fps_graph") {
        v.show_fps_graph = i != 0;
    } else if (key == "fsr4_auto_exposure") {
        v.fsr4_auto_exposure = i != 0;
    } else if (key == "fsr4_invert_jitter") {
        v.fsr4_invert_jitter = i != 0;
    } else if (key == "model_lod") {
        v.model_lod = std::clamp(i, -2, 2);
    } else if (key == "live_resolution") {
        v.live_resolution = value == "auto" ? -1 : std::clamp(i, 0, 1);
    } else if (key == "hdr_paper_white") {
        v.hdr_paper_white = Clamp(f, 80.0f, 500.0f);
    } else if (key == "hdr_ui_nits") {
        v.hdr_ui_nits = Clamp(f, 60.0f, 400.0f);
    } else if (key == "hdr_peak_nits") {
        if (value == "auto") {
            const float nits = DisplayPeakNits();
            std::printf("HDR: peak brightness auto: the display reports %.0f nits%s\n", nits,
                        nits > 0.0f ? "" : " (none in HDR mode: 1000)");
            v.hdr_peak_nits = nits > 0.0f ? Clamp(nits, 400.0f, 10000.0f) : 1000.0f;
        } else {
            v.hdr_peak_nits = Clamp(f, 400.0f, 10000.0f);
        }
    } else if (key == "hdr_exposure") {
        v.hdr_exposure = Clamp(f, 0.25f, 4.0f);
    } else if (key == "hdr_saturation") {
        v.hdr_saturation = Clamp(f, 0.0f, 2.0f);
    } else if (key == "hdr_highlight_saturation") {
        v.hdr_highlight_saturation = Clamp(f, 0.0f, 2.0f);
    } else if (key == "hdr_contrast") {
        v.hdr_contrast = Clamp(f, 0.5f, 2.0f);
    } else if (key == "hdr_chrominance") {
        v.hdr_chrominance = Clamp(f, 0.0f, 1.0f);
    } else if (key == "hdr_blowout") {
        v.hdr_blowout = Clamp(f, 0.0f, 1.0f);
    } else if (key == "hdr_hue_correction") {
        v.hdr_hue_correction = Clamp(f, 0.0f, 1.0f);
    } else if (key == "hdr_per_channel") {
        v.hdr_per_channel = i != 0;
    } else if (key == "hdr_highlight_start") {
        // The menu's range is 0.10-0.95; 0 (anything below 0.10) asks for the earlier ramp.
        v.hdr_highlight_start = f < 0.1f ? 0.0f : Clamp(f, 0.1f, 0.95f);
    } else if (key == "hdr_scene_mode") {
        v.hdr_scene_mode = i < 0 ? 0 : i > 2 ? 2 : i;
    } else if (key == "hdr_knee") {
        v.hdr_knee = Clamp(f, 0.2f, 0.9f);
    } else if (key == "hdr_strength") {
        v.hdr_strength = Clamp(f, 0.0f, 1.0f);
    } else if (key == "hdr_hud_vivid") {
        v.hdr_hud_vivid = i != 0;
    } else if (key == "hdr_split") {
        v.hdr_split = Clamp(f, 0.0f, 1.0f);
    } else if (key == "hdr_sdr_gamma") {
        v.hdr_sdr_gamma = Clamp(f, 1.8f, 2.8f);
    } else if (key == "hdr_sdr_saturation") {
        v.hdr_sdr_saturation = Clamp(f, 0.0f, 2.0f);
    } else if (key == "hdr_gamut_expansion") {
        v.hdr_gamut_expansion = Clamp(f, 0.0f, 2.0f);
    } else if (key == "output_res") {
        for (int r = 0; r < OutputCount; ++r) {
            if (value == std::to_string(OutputWidths[r]) + "x" + std::to_string(OutputHeights[r])) {
                v.output_res = r;
            }
        }
    } else {
        for (int e = 0; e < EffectCount; ++e) {
            if (key == Effects[e].key) {
                v.effects[e] = i != 0;
            }
        }
    }
}

} // namespace

Values& Get() {
    static Values values;
    return values;
}

// The keys Load took from an environment variable (env_keys): Snapshot leaves them out, so the file keeps its own.
static std::vector<std::string> environment_keys;

void Load() {
    auto& v = Get();
    for (int e = 0; e < EffectCount; ++e) {
        v.effects[e] = Effects[e].default_on;
    }
    const auto pairs = ReadFile();
    for (const auto& [key, value] : pairs) {
        Set(v, key, value);
    }
    if (!pairs.empty()) {
        std::printf("Settings: %s\n", Path());
    }
    // Environment overrides (scripts, A/B tests).
    if (const char* env = std::getenv("BB_UPSCALER")) {
        v.upscaler = UpscalerOff;
        for (int u = 0; u < UpscalerCount; ++u) {
            if (std::strcmp(env, UpscalerName(u)) == 0) v.upscaler = u;
        }
    }
    const std::pair<const char*, const char*> env_keys[] = {
        {"BB_FSR_SHARPNESS", "sharpness"},        {"BB_JITTER", "jitter"},
        {"BB_REACTIVE", "reactive_mask"},             {"BB_REACTIVE_SCALE", "reactive_scale"},
        {"BB_REACTIVE_THRESHOLD", "reactive_threshold"}, {"BB_REACTIVE_MAX", "reactive_max"},
        {"BB_UPSCALE_PRESET", "preset"},            {"BB_OBJECT_MOTION", "object_motion"},
        {"BB_CHARACTER_MOTION", "character_motion"},
        {"BB_FRAME_GEN", "frame_gen"},              {"BB_FRAME_GEN_MULTIPLIER", "frame_gen_multiplier"},
        {"BB_HDR_PAPER_WHITE", "hdr_paper_white"},  {"BB_HDR_PEAK_NITS", "hdr_peak_nits"},
        {"BB_HDR_EXPOSURE", "hdr_exposure"},        {"BB_HDR_SATURATION", "hdr_saturation"},
        {"BB_HDR_HIGHLIGHT_SATURATION", "hdr_highlight_saturation"},
        {"BB_HDR_CONTRAST", "hdr_contrast"},        {"BB_HDR_CHROMINANCE", "hdr_chrominance"},
        {"BB_HDR_BLOWOUT", "hdr_blowout"},          {"BB_HDR_HUE_CORRECTION", "hdr_hue_correction"},
        {"BB_HDR_PER_CHANNEL", "hdr_per_channel"},  {"BB_HDR_SDR_GAMMA", "hdr_sdr_gamma"},
        {"BB_HDR_SDR_SATURATION", "hdr_sdr_saturation"},
        {"BB_HDR_HIGHLIGHT_START", "hdr_highlight_start"},
        {"BB_HDR_GAMUT_EXPANSION", "hdr_gamut_expansion"},
        {"BB_HDR_SCENE_MODE", "hdr_scene_mode"},  {"BB_HDR_KNEE", "hdr_knee"},
        {"BB_HDR_SPLIT", "hdr_split"},
        {"BB_HDR_STRENGTH", "hdr_strength"},      {"BB_HDR_HUD_VIVID", "hdr_hud_vivid"},
        // the performance display (test runs): BB_PERF_DISPLAY=off|fps|full, BB_PERF_CORNER=top_left|...|bottom_right
        {"BB_PERF_DISPLAY", "perf_display"},      {"BB_PERF_CORNER", "perf_corner"},
        // the menu's text font, for comparing the faces: BB_BODY_FONT=source|fira|garamond|crimson|bundled|auto
        {"BB_BODY_FONT", "body_font"},
    };
    for (const auto& [env, key] : env_keys) {
        if (const char* value = std::getenv(env)) {
            Set(v, key, value);
            environment_keys.emplace_back(key);
        }
    }
    v.startup_preset = v.preset;
    Remember(Snapshot());   // (the game's own values at the start, for WriteFile)
    v.startup_upscaler = v.upscaler;
    v.startup_object_motion = v.object_motion;
    v.startup_character_motion = v.character_motion;
    for (int e = 0; e < EffectCount; ++e) {
        v.startup_effects[e] = v.effects[e];
    }
    v.startup_model_lod = v.model_lod;
    v.startup_output_res = v.output_res;
    v.startup_live_resolution = v.live_resolution;
    v.startup_hdr_paper_white = v.hdr_paper_white;
    v.startup_hdr_peak_nits = v.hdr_peak_nits;
}

void ConfigureUpscalerSupport(bool fsr4, bool fsr411) {
    auto& v = Get();
    v.fsr4_supported = fsr4;
    v.fsr411_supported = fsr4 && fsr411;
    const int requested = v.upscaler;
    if ((requested == UpscalerFsr4 && !v.fsr4_supported) ||
        (requested == UpscalerFsr411 && !v.fsr411_supported)) {
        v.fsr4_problem = "GPU does not support the selected FSR 4 shaders; using FSR 3.1";
        std::printf("Upscaler: %s unsupported on this GPU; falling back to FSR 3.1 before the first frame\n",
                    UpscalerName(requested));
        v.upscaler = UpscalerFsr3;
    }
}

void ConfigureDlssSupport(bool available, const char* problem) {
    auto& v = Get();
    v.dlss_supported = available;
    static std::string kept;
    kept = problem ? problem : "";
    v.dlss_problem = available || kept.empty() ? nullptr : kept.c_str();
    if (v.upscaler == UpscalerDlss && !available) {
        std::printf("Upscaler: DLSS unavailable (%s); falling back to FSR 3.1\n",
                    kept.empty() ? "bbport_dlss.dll or nvngx_dlss.dll missing" : kept.c_str());
        v.upscaler = UpscalerFsr3;
    }
}

void ConfigureXessSupport(bool available, const char* problem) {
    auto& v = Get();
    v.xess_supported = available;
    static std::string kept;
    kept = problem ? problem : "";
    v.xess_problem = available || kept.empty() ? nullptr : kept.c_str();
    if (v.upscaler == UpscalerXess && !available) {
        std::printf("Upscaler: XeSS unavailable (%s); falling back to FSR 3.1\n",
                    kept.empty() ? "libxess.dll missing" : kept.c_str());
        v.upscaler = UpscalerFsr3;
    }
}

bool FixedRenderSession() {
    const char* size = std::getenv("BB_RENDER_RES");
    return size && size[0];
}

int RenderPreset() {
    const auto& v = Get();
    return FixedRenderSession() ? v.startup_preset :
        v.upscaler == UpscalerTaa ? NativeAA : v.preset.load();
}

bool ResolutionNeedsRestart() {
    const auto& v = Get();
    // TAA needs the live path (native guest targets): run.sh selects it on restart.
    return FixedRenderSession() &&
        (v.preset != v.startup_preset || v.output_res != v.startup_output_res ||
         (v.upscaler == UpscalerOff) != (v.startup_upscaler == UpscalerOff) ||
         (v.upscaler == UpscalerTaa) != (v.startup_upscaler == UpscalerTaa));
}

namespace {

/// The file's lines, of any length, without their line ends; false without a file.
// The file's lines. Missing: there is no file (an empty store). Unreadable: there is one, but it could not be read for
// half a second (the launcher replacing it, an antivirus or backup tool holding it): never taken for an empty one,
// which a write would then fill with only the game's keys.
enum class Read { Ok, Missing, Unreadable };
Read ReadLines(std::vector<std::string>& lines) {
    for (int attempt = 0;; ++attempt) {
        lines.clear();
        errno = 0;
        std::FILE* file = std::fopen(Path(), "rb");
        if (!file && errno == ENOENT) {
            return Read::Missing;
        }
        if (file) {
            std::string text;
            char buffer[4096];
            size_t n;
            while ((n = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
                text.append(buffer, n);
            }
            const bool failed = std::ferror(file) != 0;
            std::fclose(file);
            if (!failed) {
                for (size_t start = 0; start < text.size();) {
                    size_t end = text.find('\n', start);
                    if (end == std::string::npos) {
                        end = text.size();
                    }
                    std::string line = text.substr(start, end - start);
                    line.erase(line.find_last_not_of('\r') + 1);
                    lines.push_back(std::move(line));
                    start = end + 1;
                }
                return Read::Ok;
            }
        }
        if (attempt >= 10) {
            std::printf("Settings: %s could not be read\n", Path());
            return Read::Unreadable;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

std::string Trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t");
    return first == std::string::npos ? std::string{} : text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

/// A `key=value` line as the launcher reads it (Options.cs ReadIni): key and value trimmed, a '#' line a comment.
bool ParseLine(const std::string& line, std::string& key, std::string& value) {
    const auto eq = line.find('=');
    if (eq == std::string::npos || Trim(line).rfind('#', 0) == 0) {
        return false;
    }
    key = Trim(line.substr(0, eq));
    value = Trim(line.substr(eq + 1));
    return true;
}

} // namespace

std::vector<std::pair<std::string, std::string>> ReadFile() {
    std::vector<std::pair<std::string, std::string>> pairs;
    std::vector<std::string> lines;
    ReadLines(lines);
    std::string key, value;
    for (const std::string& line : lines) {
        if (ParseLine(line, key, value)) {
            pairs.emplace_back(key, value);
        }
    }
    return pairs;
}

namespace {
// The game's own value of each key as it last took it in or wrote it (Remember, WriteFile): a key the game has not
// changed since then is not written over a value another program (the launcher, while the game runs) put in the
// file meanwhile.
std::map<std::string, std::string> known;
} // namespace

void Remember(const std::vector<std::pair<std::string, std::string>>& pairs) {
    for (const auto& [key, value] : pairs) {
        known[key] = value;
    }
}

bool WriteWhole(const std::string& path, const std::string& text) {
    const std::string temporary = path + ".tmp";
    std::FILE* file = std::fopen(temporary.c_str(), "wb");
    if (!file) {
        return false;
    }
    bool ok = std::fwrite(text.data(), 1, text.size(), file) == text.size() && std::fflush(file) == 0;
    // On the disk before the rename: a power cut leaves the old file or the new one, never an empty one.
#ifdef _WIN32
    ok = ok && _commit(_fileno(file)) == 0;
#else
    ok = ok && fsync(fileno(file)) == 0;
#endif
    ok = std::fclose(file) == 0 && ok;
    // A reader holding the file without delete sharing (an antivirus, a backup tool) for a moment: tried again.
    bool moved = false;
    for (int attempt = 0; ok && !moved && attempt <= 20; ++attempt) {
        if (attempt) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
#ifdef _WIN32
        moved = MoveFileExA(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
        moved = std::rename(temporary.c_str(), path.c_str()) == 0;
#endif
    }
    if (!moved) {
        std::remove(temporary.c_str());
    }
    return moved;
}

bool Apply(const std::string& key, const std::string& value) {
    // The options taken over at a frame boundary (bbport_live.h); false: this session cannot take the value over.
    if (BbLive::Handles(key)) {
        return BbLive::Request(key, value);
    }
    Set(Get(), key, value);
    return true;
}

std::vector<std::pair<std::string, std::string>> Snapshot() {
    const auto& v = Get();
    std::vector<std::pair<std::string, std::string>> pairs;
    // (the keys a variable set at start are left out, below: a test's or a script's values are not the player's)
    const auto flag = [&](const char* key, bool value) { pairs.emplace_back(key, value ? "1" : "0"); };
    const auto whole = [&](const char* key, int value) { pairs.emplace_back(key, std::to_string(value)); };
    const auto real = [&](const char* key, float value, const char* format = "%.2f") {
        char text[32];
        std::snprintf(text, sizeof(text), format, value);
        pairs.emplace_back(key, text);
    };
    pairs.emplace_back("upscaler", UpscalerName(NextStartUpscaler()));
    whole("preset", v.preset);
    flag("sharpen", v.sharpen);
    if (v.sharpness_auto) pairs.emplace_back("sharpness", "auto"); else real("sharpness", v.sharpness);
    flag("jitter", v.jitter);
    flag("reactive_mask", v.reactive);
    flag("object_motion", v.object_motion);
    flag("character_motion", v.character_motion);
    real("reactive_scale", v.reactive_scale);
    real("reactive_threshold", v.reactive_threshold);
    real("reactive_max", v.reactive_max);
    whole("debug_view", v.debug_view);
    flag("show_fps", v.show_fps);
    flag("show_fps_graph", v.show_fps_graph);
    flag("fsr4_auto_exposure", v.fsr4_auto_exposure);
    flag("fsr4_invert_jitter", v.fsr4_invert_jitter);
    // Read by patches.py at start.
    for (int e = 0; e < EffectCount; ++e) {
        flag(Effects[e].key, v.effects[e]);
    }
    whole("model_lod", v.model_lod);
    pairs.emplace_back("output_res", std::to_string(OutputWidths[v.output_res]) + "x" +
                                         std::to_string(OutputHeights[v.output_res]));
    pairs.emplace_back("frame_gen", FrameGenName(v.frame_gen));
    whole("frame_gen_multiplier", v.frame_gen_multiplier);
    // Read by run.sh at start.
    pairs.emplace_back("live_resolution", v.live_resolution < 0 ? "auto" : v.live_resolution ? "1" : "0");
    real("hdr_paper_white", v.hdr_paper_white, "%.0f");
    real("hdr_peak_nits", v.hdr_peak_nits, "%.0f");
    real("hdr_exposure", v.hdr_exposure);
    real("hdr_saturation", v.hdr_saturation);
    real("hdr_highlight_saturation", v.hdr_highlight_saturation);
    real("hdr_contrast", v.hdr_contrast);
    real("hdr_chrominance", v.hdr_chrominance);
    real("hdr_blowout", v.hdr_blowout);
    real("hdr_hue_correction", v.hdr_hue_correction);
    flag("hdr_per_channel", v.hdr_per_channel);
    real("hdr_sdr_gamma", v.hdr_sdr_gamma);
    real("hdr_sdr_saturation", v.hdr_sdr_saturation);
    real("hdr_highlight_start", v.hdr_highlight_start);
    real("hdr_gamut_expansion", v.hdr_gamut_expansion);
    whole("hdr_scene_mode", v.hdr_scene_mode);
    real("hdr_knee", v.hdr_knee);
    real("hdr_strength", v.hdr_strength);
    flag("hdr_hud_vivid", v.hdr_hud_vivid);
    std::erase_if(pairs, [](const auto& pair) {
        return std::find(environment_keys.begin(), environment_keys.end(), pair.first) != environment_keys.end();
    });
    return pairs;
}

bool WriteFile(const std::vector<std::pair<std::string, std::string>>& pairs) {
    // The file's other lines stay as they are (comments, keys of the launcher this build does not know).
    std::vector<std::string> lines;
    const Read read = ReadLines(lines);
    if (read == Read::Unreadable) {
        std::printf("Settings: %s not written (it could not be read)\n", Path());
        return false;
    }
    if (read == Read::Missing) {
        lines.emplace_back("# Uncharted PC settings (the launcher and the in-game menu, Insert or L3+R3)");
    }
    std::vector<bool> written(pairs.size(), false);
    std::string key, value;
    for (std::string& line : lines) {
        if (!ParseLine(line, key, value)) {
            continue;
        }
        for (size_t i = 0; i < pairs.size(); ++i) {
            if (pairs[i].first != key) {
                continue;
            }
            written[i] = true;
            // Not changed by the game since it last took it in or wrote it, and changed in the file meanwhile (the
            // launcher, while the game runs): the file's value stays.
            const auto was = known.find(key);
            if (was == known.end() || was->second != pairs[i].second || value == pairs[i].second) {
                line = key + "=" + pairs[i].second;
            }
        }
    }
    for (size_t i = 0; i < pairs.size(); ++i) {
        if (!written[i]) {
            lines.push_back(pairs[i].first + "=" + pairs[i].second);
        }
    }
    // Through a temporary file and a rename: a crash mid-write leaves the old file.
    std::string text;
    for (const std::string& line : lines) {
        text += line + "\n";
    }
    if (!WriteWhole(Path(), text)) {
        std::printf("Settings: cannot write %s\n", Path());
        return false;
    }
    Remember(pairs);
    return true;
}

void ResetHdr() {
    auto& v = Get();
    const Values defaults;
    for (auto [field, value] : {std::pair{&v.hdr_paper_white, v.startup_hdr_paper_white},
                                {&v.hdr_peak_nits, v.startup_hdr_peak_nits},
                                {&v.hdr_exposure, defaults.hdr_exposure.load()},
                                {&v.hdr_saturation, defaults.hdr_saturation.load()},
                                {&v.hdr_highlight_saturation, defaults.hdr_highlight_saturation.load()},
                                {&v.hdr_contrast, defaults.hdr_contrast.load()},
                                {&v.hdr_chrominance, defaults.hdr_chrominance.load()},
                                {&v.hdr_blowout, defaults.hdr_blowout.load()},
                                {&v.hdr_hue_correction, defaults.hdr_hue_correction.load()},
                                {&v.hdr_highlight_start, defaults.hdr_highlight_start.load()},
                                {&v.hdr_sdr_gamma, defaults.hdr_sdr_gamma.load()},
                                {&v.hdr_sdr_saturation, defaults.hdr_sdr_saturation.load()},
                                {&v.hdr_gamut_expansion, defaults.hdr_gamut_expansion.load()},
                                {&v.hdr_knee, defaults.hdr_knee.load()},
                                {&v.hdr_strength, defaults.hdr_strength.load()},
                                {&v.hdr_split, defaults.hdr_split.load()}}) {
        field->store(value);
    }
    v.hdr_per_channel = defaults.hdr_per_channel.load();
    v.hdr_hud_vivid = defaults.hdr_hud_vivid.load();
}

bool SetHdrKey(const std::string& key, const std::string& value, std::string& applied) {
    auto& v = Get();
    applied.clear();
    char* end = nullptr;
    std::strtof(value.c_str(), &end);
    if (end == value.c_str()) {
        return key.rfind("hdr_", 0) == 0; // not a number: left as it is
    }
    if (key == "hdr_hud_vivid") {
        const bool before = v.hdr_hud_vivid.load();
        Set(v, key, value);
        if (v.hdr_hud_vivid.load() != before) {
            applied = key + "=" + (v.hdr_hud_vivid.load() ? "1" : "0");
        }
        return true;
    }
    if (key == "hdr_scene_mode") {
        const int before = v.hdr_scene_mode.load();
        Set(v, key, value);
        if (v.hdr_scene_mode.load() != before) {
            applied = key + "=" + std::to_string(v.hdr_scene_mode.load());
        }
        return true;
    }
    if (key == "hdr_per_channel") {
        const bool before = v.hdr_per_channel.load();
        Set(v, key, value);
        if (v.hdr_per_channel.load() != before) {
            applied = key + "=" + (v.hdr_per_channel.load() ? "1" : "0");
        }
        return true;
    }
    const std::pair<const char*, std::atomic<float>*> keys[] = {
        {"hdr_paper_white", &v.hdr_paper_white},
        {"hdr_peak_nits", &v.hdr_peak_nits},
        {"hdr_exposure", &v.hdr_exposure},
        {"hdr_saturation", &v.hdr_saturation},
        {"hdr_highlight_saturation", &v.hdr_highlight_saturation},
        {"hdr_contrast", &v.hdr_contrast},
        {"hdr_chrominance", &v.hdr_chrominance},
        {"hdr_blowout", &v.hdr_blowout},
        {"hdr_hue_correction", &v.hdr_hue_correction},
        {"hdr_sdr_gamma", &v.hdr_sdr_gamma},
        {"hdr_sdr_saturation", &v.hdr_sdr_saturation},
        {"hdr_highlight_start", &v.hdr_highlight_start},
        {"hdr_gamut_expansion", &v.hdr_gamut_expansion},
        {"hdr_knee", &v.hdr_knee},
        {"hdr_strength", &v.hdr_strength},
        {"hdr_split", &v.hdr_split},
    };
    for (const auto& [name, field] : keys) {
        if (key != name) {
            continue;
        }
        const float before = field->load();
        Set(v, key, value);
        const float after = field->load();
        if (after != before) {
            char text[96];
            const bool nits = key == "hdr_paper_white" || key == "hdr_peak_nits";
            std::snprintf(text, sizeof(text), nits ? "%s=%.0f" : "%s=%.2f", name, after);
            applied = text;
        }
        return true;
    }
    return false;
}

float PresetScale(int preset) {
    static constexpr float scales[PresetCount] = {1.0f, 1.5f, 1.7f, 2.0f, 3.0f};
    return scales[std::clamp(preset, 0, PresetCount - 1)];
}

const char* PresetName(int preset) {
    static constexpr const char* names[PresetCount] = {"Native AA", "Quality", "Balanced",
                                                       "Performance", "Ultra Performance"};
    return names[std::clamp(preset, 0, PresetCount - 1)];
}

const char* UpscalerName(int upscaler) {
    static constexpr const char* names[UpscalerCount] = {"off", "fsr3", "fsr4", "fsr411", "taa", "dlss", "xess"};
    return names[std::clamp(upscaler, 0, UpscalerCount - 1)];
}

float AutoSharpness(int upscaler) {
    // FSR 3.1: 0.5, judged on the U3 desert still view (fsrq report): AMD's sample 0.8 added grain to the
    // sand (detail correlation 0.72 at 0.8, 0.76 at 0.5, 0.82 at 0.2; old 0.74) while 0.5 stays sharper than
    // before (edge 182 vs 149). Its own
    // RCAS works up to 1, the port's pass adds the rest. The others keep the launcher's old default
    // (Low, 0.2), which DLSS was tuned with. BB_AUTO_SHARPNESS_FSR3 / _FSR4 override for tests.
    static const float fsr3 = [] {
        const char* env = std::getenv("BB_AUTO_SHARPNESS_FSR3");
        return env && env[0] ? Clamp(float(std::atof(env)), 0.0f, 2.0f) : 0.5f;
    }();
    static const float fsr4 = [] {
        const char* env = std::getenv("BB_AUTO_SHARPNESS_FSR4");
        return env && env[0] ? Clamp(float(std::atof(env)), 0.0f, 2.0f) : 0.2f;
    }();
    return upscaler == UpscalerFsr3 ? fsr3 : IsFsr4(upscaler) ? fsr4 : 0.2f;
}

int UpscalerOrderNow() {
    return Get().upscaler_order.load(std::memory_order_relaxed);
}

bool UpscalerSwitchLive(int upscaler) {
    if (upscaler < 0 || upscaler >= UpscalerCount) {
        return false;
    }
    return upscaler == UpscalerOff || (Get().upscaler_live_mask.load(std::memory_order_relaxed) >> upscaler & 1u);
}

bool SelectUpscaler(int upscaler) {
    auto& v = Get();
    if (upscaler < 0 || upscaler >= UpscalerCount) {
        return false;
    }
    if (UpscalerSwitchLive(upscaler)) {
        const int pending = v.pending_upscaler.exchange(-1);
        if (pending >= 0) {
            std::printf("Upscaler: %s chosen, live: the choice of %s for the next start is dropped\n",
                        UpscalerName(upscaler), UpscalerName(pending));
        }
        v.upscaler = upscaler;
        return true;
    }
    if (v.pending_upscaler.exchange(upscaler) != upscaler) {
        const int order = UpscalerOrderNow();
        std::printf("Upscaler: %s chosen: applies after a restart (it takes the picture %s; this session was "
                    "started for %s, which upscales %s: the game's size is patched at start). %s stays in use\n",
                    UpscalerName(upscaler),
                    UpscalerOrderName(order == OrderBeforePost ? OrderAfterPost : OrderBeforePost),
                    UpscalerName(v.startup_upscaler), UpscalerOrderName(order), UpscalerName(v.upscaler));
        std::fflush(stdout);
    }
    return false;
}

int NextStartUpscaler() {
    const auto& v = Get();
    const int pending = v.pending_upscaler.load();
    return pending >= 0 ? pending : v.upscaler.load();
}

const char* UpscalerOrderName(int order) {
    return order == OrderBeforePost  ? "before the post-processing"
           : order == OrderAfterPost ? "after the post-processing (the finished frame)"
                                     : "in an order not known yet";
}

const char* FrameGenName(int frame_gen) {
    static constexpr const char* names[FrameGenCount] = {"off", "fsr3", "dlss"};
    return names[std::clamp(frame_gen, 0, FrameGenCount - 1)];
}

} // namespace BbSettings
