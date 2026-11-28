// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: user settings changed at run time from the in-game menu (bbport_overlay.h) and kept
// in bbport.ini (BB_CONFIG overrides the path). Environment variables override the file at
// start. Readers load the atomics every frame; writers are the menu and Load().

#pragma once

#include <atomic>
#include <string>
#include <utility>
#include <vector>

namespace BbSettings {

enum Upscaler : int { UpscalerOff = 0, UpscalerFsr3 = 1, UpscalerFsr4 = 2, UpscalerFsr411 = 3,
                      UpscalerTaa = 4, UpscalerDlss = 5, UpscalerXess = 6, UpscalerCount };
/// FSR 4 v07 or FSR 4.1.1: the same inputs, settings and placement in the frame.
inline bool IsFsr4(int upscaler) {
    return upscaler == UpscalerFsr4 || upscaler == UpscalerFsr411;
}
/// Where in the frame the upscaler takes the picture: the scene before the game's post-processing (motion blur,
/// depth of field, bloom, tone map) or the finished frame after it. Fixed for the session when the game's code is
/// patched to its size at start (bbport_upscaler_order.h); OrderUnknown before the renderer has started.
enum UpscalerOrder : int { OrderUnknown = 0, OrderBeforePost, OrderAfterPost };
enum Preset : int { NativeAA = 0, Quality, Balanced, Performance, UltraPerformance, PresetCount };
/// Frame generation (vk_frame_generation.h): frames generated between two of the game's.
enum FrameGen : int { FrameGenOff = 0, FrameGenFsr3 = 1, FrameGenDlss = 2, FrameGenCount };
enum DebugView : int { DebugNone = 0, DebugReactive = 1, DebugMotion = 2, DebugViewCount };
/// The performance display (bbport_perfhud.h): its mode (off, the compact FPS counter, the full panel) and corner.
enum PerfDisplay : int { PerfOff = 0, PerfFps = 1, PerfFull = 2, PerfDisplayCount };
enum PerfCorner : int { PerfTopLeft = 0, PerfTopRight = 1, PerfBottomLeft = 2, PerfBottomRight = 3, PerfCornerCount };
/// The parts of the full performance panel, each a bbport.ini switch perf_show_<name> (PerfShowNames, in the bits'
/// order; scripts/port_options.py PERF_PARTS). The frame rate itself is always shown. What is not shown is not
/// measured (BbPerfMon).
/// The performance display's look: the dark card; no card, the game's font, a soft shadow; the frame rate alone.
enum PerfLook : int { PerfLookClassic = 0, PerfLookUncharted = 1, PerfLookMinimal = 2 };
enum PerfShow : unsigned {
    PerfShowLows = 1u << 0,     ///< the 1% and 0.1% lows and the longest frame
    PerfShowGraph = 1u << 1,    ///< the frame-time graph
    PerfShowGpu = 1u << 2,      ///< the graphics card's load
    PerfShowVram = 1u << 3,     ///< video memory
    PerfShowCpu = 1u << 4,      ///< the processor's load
    PerfShowRam = 1u << 5,      ///< memory
    PerfShowSensors = 1u << 6,  ///< temperatures and power beside the loads, the clock beside the card's name
    PerfShowPicture = 1u << 7,  ///< anti-aliasing, render size, frame generation, presentation, HDR
    PerfShowEngine = 1u << 8,   ///< the engine's own timings
    PerfShowHardware = 1u << 9, ///< the graphics card's and the processor's names
    PerfShowStandard = PerfShowLows | PerfShowGraph | PerfShowGpu | PerfShowVram | PerfShowCpu | PerfShowRam |
                       PerfShowSensors | PerfShowPicture,
};
inline constexpr const char* PerfShowNames[] = {"lows", "graph",   "gpu",     "vram",   "cpu",
                                                "ram",  "sensors", "picture", "engine", "hardware"};
inline constexpr int PerfGraphFramesMax = 480; ///< the longest graph (perf_graph_frames)

/// Game effects switched by the community patches at start (patches.py EFFECTS): ini key,
/// menu label, default (the game's own behaviour).
struct Effect {
    const char* key;
    const char* label;
    bool default_on;
};
inline constexpr Effect Effects[] = {
    {"effect_chromatic_aberration", "Хроматическая аберрация", true},
    {"effect_dof", "Глубина резкости (DoF)", true},
    {"effect_motion_blur", "Размытие в движении", true},
    {"effect_ssao", "Затенение SSAO", true},
    {"effect_game_aa", "Собственное сглаживание игры", true},
    {"effect_dynamic_shadows", "Тени от динамических источников", true},
    {"effect_ssr", "Отражения SSR (не было в игре)", false},
    {"skip_intro", "Пропуск заставок при запуске", false},
    {"debug_camera", "Свободная камера (Cross + L3)", false},
    {"debug_menu", "Debug menu (нужны файлы шрифтов)", false},
    {"cheat_no_death", "Чит: бессмертие (не ниже 1 HP)", false},
    {"cheat_stealth", "Чит: враги не замечают", false},
    {"cheat_silent", "Чит: враги не слышат", false},
    {"cheat_rally_no_decay", "Чит: Rally не угасает", false},
    {"cheat_enemy_control", "Чит: управление врагом (R3 / L3)", false},
    {"tweak_no_rally", "Без Rally (возврата HP)", false},
    {"tweak_camera_distance", "Камера дальше", false},
    {"tweak_no_camera_rotation", "Без автоповорота камеры", false},
    {"tweak_easy_run", "Бег с меньшим наклоном стика", false},
    {"tweak_ragdoll", "Физика тел как в Dark Souls", false},
};
inline constexpr int EffectCount = int(sizeof(Effects) / sizeof(Effects[0]));
/// Live output resolutions: the upscaler's output and the UI host targets.
inline constexpr int OutputWidths[] = {1280, 1920, 2560, 3840};
inline constexpr int OutputHeights[] = {720, 1080, 1440, 2160};
inline constexpr int OutputCount = 4;
inline constexpr int OutputDefault = 1; ///< 1920x1080, the game's own size

struct Values {
    std::atomic<int> upscaler{UpscalerFsr3};
    /// The order this session runs (UpscalerOrder), and the upscalers a switch to which keeps the order they would
    /// start with (bit n: upscaler n). Set by the renderer every frame (TemporalUpscaler::OnFrameStart).
    std::atomic<int> upscaler_order{OrderUnknown};
    std::atomic<unsigned> upscaler_live_mask{~0u};
    /// An upscaler chosen in the menu that needs the other order: used from the next start (-1: none).
    std::atomic<int> pending_upscaler{-1};
    std::atomic<int> preset{NativeAA};
    std::atomic<bool> sharpen{true};
    std::atomic<float> sharpness{0.3f};
    /// FSR quality fix 4 (2026-11-22): sharpness "auto" (the launcher's Default, BB_FSR_SHARPNESS=auto):
    /// the renderer sets `sharpness` each frame to the upscaler's default (AutoSharpness); a value from
    /// the menu's slider ends it.
    std::atomic<bool> sharpness_auto{false};
    std::atomic<bool> jitter{true};
    /// Off by default again (FSR quality, 2026-11-22 night): on, it marked the whole hazy desert / town
    /// (distant dunes and rock: frame-to-frame change 9.0 vs 0.4 off, still view), so FSR 3.1 dropped its
    /// history there and showed the raw jitter: the shimmer the user saw. BB_REACTIVE=1 / the menu: on.
    /// Saved as reactive_mask; from the old key `reactive` only an explicit 1 is read.
    std::atomic<bool> reactive{false};
    std::atomic<bool> object_motion{true};
    /// The characters' own motion vectors with Uncharted's velocity-pass camera (the G-buffer pipelines' motion
    /// twins): the launcher's and the in-game menu's "Character motion vectors". Read once, before the shader
    /// warm-up (the rasterizer); a change applies after restarting the game. BB_CHARACTER_MOTION=0/1 overrides it.
    std::atomic<bool> character_motion{false};
    std::atomic<float> reactive_scale{1.0f};
    std::atomic<float> reactive_threshold{0.2f};
    std::atomic<float> reactive_max{0.9f};
    std::atomic<int> debug_view{DebugNone};
    std::atomic<bool> show_fps{false};
    /// The FPS counter also draws the game's frame times of the last few seconds.
    std::atomic<bool> show_fps_graph{false};
    /// The corner the performance display sits in (the menu's Corner): 0 top left, 1 top right, 2 bottom left,
    /// 3 bottom right. The display itself is `perf_display` in bbport.ini: off, fps (show_fps) or full (show_fps and
    /// show_fps_graph); the two older keys are still written, in step with it.
    std::atomic<int> perf_corner{1};
    /// The performance display's own settings (the menu's Performance display rows): the full panel's parts
    /// (PerfShow bits), its size on top of the menu's size, its background's opacity (0 the numbers alone), the
    /// graph's height (times the normal one) and how many frames it shows. Read once per frame, as one set, by
    /// BbPerfMon::Present.
    std::atomic<unsigned> perf_show{PerfShowStandard};
    /// The display's look (perf_look), whatever the menu's style: PerfLook; the Uncharted look's numbers in sepia
    /// (perf_tint).
    std::atomic<int> perf_look{0};
    std::atomic<bool> perf_sepia{false};
    std::atomic<float> perf_size{1.0f};
    std::atomic<float> perf_opacity{0.8f};
    std::atomic<float> perf_graph_height{1.0f};
    std::atomic<int> perf_graph_frames{120};
    /// The menu's Menu size (menu_size, percent): times the size the overlay takes from the picture's height.
    std::atomic<float> menu_size{1.0f};
    /// The menu's Menu sounds (menu_sounds, percent): the volume of the games' menu sounds in the in-game menu
    /// (bbport_menusound.h), 0 off.
    std::atomic<float> menu_sounds{0.7f};
    /// The menu's Menu style (menu_style): a BbMenuStyle::Style (0 classic, 1 uncharted, 2 journal).
    std::atomic<int> menu_style{2};
    /// The Journal style's contrast (journal_look: a, b, c): 0, 1, 2 for BbMenuStyle::SetJournalVariant.
    std::atomic<int> journal_look{2};
    /// The font of the menu's running text, set from outside only (BB_BODY_FONT, the menu script's `bodyfont`: the
    /// faces are being compared, the menu has no option for it): a BbMenuStyle::TextFont (0 auto, 1 source_sans, 2 fira_sans, 3 eb_garamond,
    /// 4 crimson_pro, 5 bundled).
    std::atomic<int> body_font{0};
    // FSR 4 checks (menu): the provider's auto exposure, the jitter sign it is given.
    std::atomic<bool> fsr4_auto_exposure{true};
    std::atomic<bool> fsr4_invert_jitter{false};
    std::atomic<int> active_render_width{1920}, active_render_height{1080};
    /// Set by the renderer: the upscaler works at the game's own size (Uncharted, its motion
    /// vectors): anti-aliasing only, the preset and output resolution do not apply.
    std::atomic<bool> game_size_only{false};
    /// Applied at start (patches.py); the menu shows when a restart is needed.
    std::atomic<bool> effects[EffectCount]{};
    std::atomic<int> model_lod{0}; ///< -2 highest .. 2 lowest, 0 the game's
    std::atomic<int> output_res{OutputDefault}; ///< index into OutputWidths
    /// Live resolution and preset changes (run.sh): 0 off by default (startup patch, fastest
    /// on the Steam Deck and older GPUs), -1 auto (strong discrete GPUs), 1 on. On restart.
    std::atomic<int> live_resolution{0};
    /// Why FSR 4 cannot run (assets, device features), or null. Set by the renderer.
    std::atomic<const char*> fsr4_problem{nullptr};
    std::atomic<bool> fsr4_supported{false}, fsr411_supported{false};
    /// DLSS (bbport_dlss.dll, NVIDIA RTX) is ready, or why not (null before the device exists).
    std::atomic<bool> dlss_supported{false};
    std::atomic<const char*> dlss_problem{nullptr};
    /// Intel XeSS (libxess.dll) is ready, or why not (null before the device exists).
    std::atomic<bool> xess_supported{false};
    std::atomic<const char*> xess_problem{nullptr};
    /// Frame generation: provider and output frames per game frame (2 = one generated frame,
    /// up to 4 with DLSS on RTX 50). dlssg_max_multiplier: 1 without DLSS Frame Generation.
    std::atomic<int> frame_gen{FrameGenOff};
    std::atomic<int> frame_gen_multiplier{2};
    std::atomic<int> dlssg_max_multiplier{1};
    std::atomic<const char*> frame_gen_problem{nullptr};

    /// HDR10 output (BbHdr, bbport_hdr.h), live from the menu's HDR section. Paper white and peak
    /// start from the launcher (BB_HDR_PAPER_WHITE / BB_HDR_PEAK_NITS) when it sets them. Scene
    /// HDR (the tone pass replacement, RenoDX): exposure, saturation, highlight saturation,
    /// contrast, colour restoration (per-channel chrominance correction), blowout restoration,
    /// hue correction, per-channel tone mapping, highlights start (the SDR brightness above which
    /// the scene's extended highlights take over; 0 = the earlier ramp, from the file or the
    /// environment only). The game's SDR picture in HDR10: decode gamma and saturation (Oklab
    /// chroma). Gamut expansion (everything): the colours spread towards a wider gamut.
    std::atomic<float> hdr_paper_white{203.0f};
    std::atomic<float> hdr_peak_nits{1000.0f};
    /// The white of the port's own overlay (the in-game menu, the performance display, toasts, the preparation
    /// page, the save list) in HDR10 output, in nits: its own value, not the game's paper white, so a bright game
    /// picture does not make a page of text glare (the menu's "Menu brightness", hdr_ui_nits, live).
    std::atomic<float> hdr_ui_nits{150.0f};
    std::atomic<float> hdr_exposure{1.0f};
    std::atomic<float> hdr_saturation{1.1f};
    std::atomic<float> hdr_highlight_saturation{1.0f};
    std::atomic<float> hdr_contrast{1.0f};
    std::atomic<float> hdr_chrominance{1.0f};
    std::atomic<float> hdr_blowout{0.0f};
    std::atomic<float> hdr_hue_correction{1.0f};
    std::atomic<bool> hdr_per_channel{false};
    std::atomic<float> hdr_highlight_start{0.6f};
    /// Scene tone mapping (BbHdr::Tuning::scene_mode): 0 RenoDX, 1 extended game curve, 2 SDR + highlights.
    std::atomic<int> hdr_scene_mode{2};
    std::atomic<float> hdr_knee{0.5f};
    /// Mode 2: the share of the scene's highlight range shown (in stops); 1 all of it.
    std::atomic<float> hdr_strength{1.0f};
    /// The HUD in wider colours (as a P3 screen shows SDR); scene HDR frames only.
    std::atomic<bool> hdr_hud_vivid{false};
    /// SDR|HDR compare: share of the screen (from the left) showing the SDR picture; 0 off.
    std::atomic<float> hdr_split{0.0f};
    std::atomic<float> hdr_sdr_gamma{2.2f};
    std::atomic<float> hdr_sdr_saturation{1.1f};
    /// Gamut expansion (both outputs): 0 accurate, 1 as Display P3, 2 as Rec. 2020.
    std::atomic<float> hdr_gamut_expansion{0.0f};

    /// Startup settings for the explicit BB_RENDER_RES compatibility patch only.
    int startup_preset = NativeAA;
    int startup_upscaler = UpscalerFsr3;
    bool startup_object_motion = true;
    bool startup_character_motion = false;
    bool startup_effects[EffectCount]{};
    int startup_model_lod = 0;
    int startup_output_res = OutputDefault;
    int startup_live_resolution = 0;
    /// The HDR section's Reset: paper white and peak as the game started (the launcher's).
    float startup_hdr_paper_white = 203.0f;
    float startup_hdr_peak_nits = 1000.0f;
};

Values& Get();

/// The performance display's mode (bbport.ini perf_display: off, fps, full), kept as the two older switches:
/// show_fps (the launcher's check box) and show_fps_graph, which with it means the full panel.
inline int PerfDisplayMode() {
    const Values& v = Get();
    return !v.show_fps.load(std::memory_order_relaxed)        ? PerfOff
           : v.show_fps_graph.load(std::memory_order_relaxed) ? PerfFull
                                                              : PerfFps;
}

/// Reads the file, then the environment overrides. Called once at start.
void Load();
/// Checks the loaded choice before the first frame; unsupported FSR 4 uses FSR 3.1.
void ConfigureUpscalerSupport(bool fsr4, bool fsr411);
/// After device creation: DLSS availability; a DLSS setting falls back to FSR 3.1 without it.
void ConfigureDlssSupport(bool available, const char* problem);
/// Same for Intel XeSS (libxess.dll).
void ConfigureXessSupport(bool available, const char* problem);
/// Startup-patched scene dimensions cannot change until run.sh prepares a new image.
bool FixedRenderSession();
int RenderPreset();
bool ResolutionNeedsRestart();
/// The file's `key=value` lines, in order (empty without a file).
std::vector<std::pair<std::string, std::string>> ReadFile();
/// One of this file's keys set as Load() sets it from the file (clamped to its range): a live option of the menu
/// (bbport_options.h). The options of bbport_live.h (field of view, depth of field, bloom, ...) go there: in use
/// from the next frame boundary. False: the running game cannot take this value over (it waits for a restart).
bool Apply(const std::string& key, const std::string& value);
/// The settings as the file's keys and values, except those an environment variable set at start (BB_HDR_*,
/// BB_REACTIVE*, ...: a test's or a script's values, not the player's; the file keeps its lines).
std::vector<std::pair<std::string, std::string>> Snapshot();
/// Sets these keys in the file: a key's line is rewritten in place, new keys go to the end, every other line stays
/// (the launcher writes the same file). Through a temporary file and a rename. False when it could not be written.
bool WriteFile(const std::vector<std::pair<std::string, std::string>>& pairs);
/// The game's own values of these keys as it starts with them (BbOptions::Load): WriteFile leaves a key the game has
/// not changed since as the file has it, so a change the launcher made while the game runs is not undone.
void Remember(const std::vector<std::pair<std::string, std::string>>& pairs);
/// `text` as the whole of `path`: written to <path>.tmp, flushed to the disk, renamed over it (tried again for a
/// second while another program holds it). False when it could not be (the old file is as it was).
bool WriteWhole(const std::string& path, const std::string& text);

/// Switching the upscaler while the game runs (the menus' one entry point).
/// The order now in effect (UpscalerOrder).
int UpscalerOrderNow();
/// A switch to `upscaler` applies at once: it runs in the order it would have after a start with it (Off: always).
/// False: the game was patched at start for the other order, the switch needs a restart.
bool UpscalerSwitchLive(int upscaler);
/// The menu's choice. Live (true): `upscaler` is in use from the next frame, a pending choice is dropped. Not live
/// (false): the upscaler in use stays, `upscaler` is kept as pending_upscaler; the menu's store (bbport_options.h)
/// holds the choice, and the next start (the menu's Apply and restart: run.py reads the store) uses it.
bool SelectUpscaler(int upscaler);
/// The upscaler the next start uses: the pending choice, else the one in use.
int NextStartUpscaler();
/// "before the post-processing" / "after the post-processing (the finished frame)" / "not known yet".
const char* UpscalerOrderName(int order);
/// The HDR section's defaults (the menu's Reset); paper white and peak as at start.
void ResetHdr();
/// One of the HDR section's bbport.ini keys (hdr_*), set as the menu's slider would (clamped to
/// its range): the HDR tune file (BbHdr::PollTuneFile). False for any other key; `applied` gets
/// "key=value" when the value changed, else stays empty.
bool SetHdrKey(const std::string& key, const std::string& value, std::string& applied);

/// Render resolution divisor of a preset (1.0 native, 1.5 quality, ...).
float PresetScale(int preset);
const char* PresetName(int preset);
const char* UpscalerName(int upscaler);
/// The sharpness "auto" gives this upscaler (FSR quality fix 4).
float AutoSharpness(int upscaler);
const char* FrameGenName(int frame_gen);

} // namespace BbSettings
