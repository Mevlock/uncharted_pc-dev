# SPDX-License-Identifier: GPL-2.0-or-later
"""The port's options: one table for the launcher, run.py and the in-game menu.

Every option a player can set is one row of OPTIONS: its key in bbport.ini (the one store), its
type and values, its default, whether a change applies at once or after a restart of the game, the
in-game menu's page and section, its label and description (English; the translations are the
launcher's and the overlay's), and the environment variables that carry it to the game.

    store        bbport.ini (BB_CONFIG): `key=value` lines. The launcher, the in-game menu and
                 run.py read and write this file; other lines in it are kept as they are.
    environment  run.py turns the store into the BB_* variables the game reads at start
                 (environment()). A variable that is already set when run.py starts wins (tests,
                 the launcher's Environment field); the in-game menu greys such an option out.
    C++ table    tools/make_options_table.py writes gpu/shim/bbport_options_table.inc from OPTIONS
                 (checked in; `--check` fails when it is out of date).

The idea of one table with a live / restart flag per setting follows the TOTK PC recomp's CfgMeta
table (runtime/cfg.c); no code is taken from it here.
"""
import ctypes
import os
from pathlib import Path
import re
import subprocess
import time

STORE_VERSION = 2          # bbport.ini `settings_version`: 2 = the launcher's options live in this file
VERSION_KEY = 'settings_version'
TOGGLE, CHOICE, SLIDER, TEXT = 'toggle', 'choice', 'slider', 'text'
LIVE, RESTART = True, False
GAMES = (('u1', "Drake's Fortune"), ('u2', 'Among Thieves'), ('u3', "Drake's Deception"))
ALL_GAMES = ('u1', 'u2', 'u3')
# The in-game menu's pages, in order (the Checkpoints and Saves pages are the overlay's own). Controls: the overlay's
# own page too (the bindings and the mouse and controller settings, input.ini), which shows this table's rows of the
# page in its Controller and Button pictures sections.
PAGES = (('display', 'Display'), ('graphics', 'Graphics'), ('antialiasing', 'Anti-aliasing'), ('hdr', 'HDR'),
         ('game', 'Game'), ('controls', 'Controls'), ('cheats', 'Cheats'), ('advanced', 'Advanced'))


class Option:
    """One option. key: the bbport.ini key. launcher: its name in the launcher's settings (settings.json before
    the store; the launcher's code still uses these names). values: [(value, English name)] for a choice.
    slider: (low, high, step, printf format): the in-game menu shows a slider (row=CHOICE keeps the list there,
    as for a list with an automatic entry) and any number in the range is a value. env: the variables environment() sets from it (the in-game menu
    names them when one is fixed from outside). games: the games it applies to (the menu hides the others').
    when: the in-game menu shows the row only while these conditions on other options hold: 'key=value' or
    'key!=value', several joined by ',' (all of them). sets: {value: {key: value}}: choosing that value also sets
    those options (a preset); changing one of them away from it puts this option on its value without a set
    ('custom'). The in-game menu's store carries both out (bbport_options.cpp)."""

    def __init__(self, key, kind, default, live, page, section, label, desc='', *, launcher=None, values=None,
                 slider=None, row=None, env=(), games=ALL_GAMES, when='', sets=None):
        self.key, self.kind, self.default, self.live = key, kind, default, live
        self.page, self.section, self.label, self.desc = page, section, label, desc
        self.launcher = launcher or key
        self.values = list(values or ())
        self.slider = slider
        # The in-game menu's row: a slider when the option has a range, unless `row` says otherwise.
        self.row = row or (SLIDER if slider else kind)
        self.env = (env,) if isinstance(env, str) else tuple(env)
        self.games = tuple(games)
        self.when = when
        self.sets = dict(sets or {})

    def normal(self, value):
        """value as the store keeps it, or None when it is not one of this option's."""
        if isinstance(value, bool):
            value = '1' if value else '0'
        value = str(value).strip()
        if self.kind == TOGGLE:
            return {'1': '1', 'true': '1', 'on': '1', '0': '0', 'false': '0', 'off': '0'}.get(value.lower())
        if self.kind == CHOICE:
            if any(value == v for v, _n in self.values):
                return value
            if self.slider:  # a choice in the launcher, a slider in the game: any number in its range
                value = number(value)
                return value if value is not None and self.slider[0] <= float(value) <= self.slider[1] else None
            return None
        if self.kind == SLIDER:
            value = number(value)
            if value is None:
                return None
            return number(min(self.slider[1], max(self.slider[0], float(value))))
        return value.replace('\n', ' ').replace('\r', ' ')


def number(value):
    """A number as the store writes it ('0.2', '1', '203'), or None."""
    try:
        return f'{float(value):.4f}'.rstrip('0').rstrip('.') or '0'
    except (TypeError, ValueError):
        return None


LANGUAGES = [('1', 'English (United States)'), ('18', 'English (United Kingdom)'), ('2', 'French'),
             ('22', 'French (Canada)'), ('4', 'German'), ('5', 'Italian'), ('3', 'Spanish'),
             ('20', 'Spanish (Latin America)'), ('7', 'Portuguese'), ('17', 'Portuguese (Brazil)'),
             ('6', 'Dutch'), ('8', 'Russian'), ('16', 'Polish'), ('19', 'Turkish'), ('21', 'Arabic'),
             ('0', 'Japanese'), ('9', 'Korean'), ('11', 'Chinese (Simplified)'), ('10', 'Chinese (Traditional)'),
             ('12', 'Finnish'), ('13', 'Swedish'), ('14', 'Danish'), ('15', 'Norwegian')]
UI_LANGUAGES = [('', 'Automatic (Windows)'), ('en', 'English'), ('es', 'Español'), ('pt', 'Português'),
                ('fr', 'Français'), ('ru', 'Русский'), ('de', 'Deutsch'), ('it', 'Italiano'), ('ja', '日本語')]
PRESENT_MODES = [('Mailbox', 'Mailbox (low latency, no tearing)'), ('Fifo', 'FIFO (VSync)'),
                 ('FifoRelaxed', 'FIFO Relaxed'), ('Immediate', 'Immediate (tearing)')]
FRAME_RATES = [('60', '60 FPS (as on PS4)'), ('120', '120 FPS'), ('144', '144 FPS (experimental)'),
               ('165', '165 FPS (experimental)'), ('240', '240 FPS (experimental)')]
FRAME_PACING = [('balanced', 'Balanced'), ('smoothest', 'Smoothest (uses more GPU)'), ('off', 'Off')]
# Even presents are off in the game unless BB_EVEN_PRESENT=1 (opt-in); Smoothest adds the full GPU hold.
FRAME_PACING_ENV = {'balanced': (('BB_EVEN_PRESENT', '1'),),
                    'smoothest': (('BB_EVEN_PRESENT', '1'), ('BB_EVEN_RELEASE', '1')),
                    'off': (('BB_EVEN_PRESENT', '0'),)}
JOB_THREADS = [('auto', 'Automatic (spin on CPUs with more than 8 threads)'), ('spin', 'Spin (smoothest camera)'),
               ('sleep', 'Sleep (saves CPU)')]
FPS_LIMITS = [('0', 'Off (the frame rate above)'), ('30', '30 FPS'), ('45', '45 FPS'),
              ('60', '60 FPS'), ('90', '90 FPS'), ('120', '120 FPS'), ('144', '144 FPS')]
WINDOW_SIZES = [('1280x720', '1280 × 720'), ('1600x900', '1600 × 900'),
                ('1920x1080', "1920 × 1080 (the games' own)"), ('2560x1440', '2560 × 1440'),
                ('1680x1050', '1680 × 1050 (16:10)'), ('1920x1200', '1920 × 1200 (16:10)'),
                ('2560x1600', '2560 × 1600 (16:10)'),
                ('3840x2160', '3840 × 2160 (4K)'), ('2560x1080', '2560 × 1080 (21:9)'),
                ('3440x1440', '3440 × 1440 (21:9)'), ('3840x1600', '3840 × 1600 (21:9)'),
                ('5120x1440', '5120 × 1440 (32:9)')]
# Fullscreen output resolution: fullscreen is always borderless at the desktop's mode (no display mode change: Alt+Enter,
# Alt+Tab and a second monitor stay smooth). A size below it is what the game makes its picture at (menus and HUD
# too); the presenter scales that to the screen, keeping its shape. As the monitor never changes mode, every listed
# size that fits the desktop is offered, the desktop's own shape first (fullscreen_resolutions); the game takes any
# size that fits. Each name says its shape. Native render sizes follow the game's rule (width a multiple of 16):
# 1366 x 768 renders at 1360 x 768 and 1720 x 720 at 1712 x 720, scaled to the chosen size; the others stay exact.
FULLSCREEN_RESOLUTIONS = [('desktop', "Desktop (the screen's own resolution)"),
                          ('1280x720', '1280 × 720 (16:9)'), ('1280x800', '1280 × 800 (16:10)'),
                          ('1366x768', '1366 × 768 (16:9)'), ('1600x900', '1600 × 900 (16:9)'),
                          ('1680x1050', '1680 × 1050 (16:10)'), ('1720x720', '1720 × 720 (21:9)'),
                          ('1920x1080', '1920 × 1080 (16:9)'), ('1920x1200', '1920 × 1200 (16:10)'),
                          ('2560x1080', '2560 × 1080 (21:9)'), ('2560x1440', '2560 × 1440 (16:9)'),
                          ('2560x1600', '2560 × 1600 (16:10)'), ('2880x1200', '2880 × 1200 (21:9)'),
                          ('3440x1440', '3440 × 1440 (21:9)'), ('3840x1080', '3840 × 1080 (32:9)'),
                          ('3840x1600', '3840 × 1600 (21:9)'), ('3840x2160', '3840 × 2160 (16:9, 4K)'),
                          ('5120x1440', '5120 × 1440 (32:9)'), ('5120x2160', '5120 × 2160 (21:9)')]
RENDER_RESOLUTIONS = [('1080', "1920 × 1080 (the game's own)"),
                      ('auto', 'Automatic (native; 1920 × 1080 on cards with 6 GB or less)'),
                      ('native', 'Native (the window, or the screen in fullscreen)'),
                      ('quality', 'Quality: upscaled from 67%'),
                      ('balanced', 'Balanced: upscaled from 58%'),
                      ('performance', 'Performance: upscaled from 50%'),
                      ('3840x2160', '3840 × 2160 (4K, experimental)'),
                      ('3840x1600', '3840 × 1600 (21:9 4K, experimental)'),
                      ('4k-quality', '4K output, Quality: from 67% (experimental)'),
                      ('4k-balanced', '4K output, Balanced: from 58% (experimental)'),
                      ('4k-performance', '4K output, Performance: from 50% (experimental)'),
                      ('ss-quality', 'Supersampled 2.25x: from native (experimental)'),
                      ('ss-performance', 'Supersampled 2.25x, faster: from 75% (experimental)')]
# The 4K choices draw at that size whatever the window (scaled to it when presented); only they
# go above RENDER_PIXELS_MAX, which Native and the scaled modes keep.
RENDER_4K = {'3840x2160', '3840x1600'}
# The 4K output choices: the scaled modes with a 4K output instead of the window's size (3840 x 1600 on
# screens wider than 2:1, else 3840 x 2160), which the presenter then scales to the window.
RENDER_4K_UPSCALED = {'4k-quality': 1.5, '4k-balanced': 1.7, '4k-performance': 2.0}
# The supersampled choices: rendered at the output size (or 75% of it), upscaled by the anti-aliasing to 1.5
# times it per axis and filtered back down by the presenter.
SUPERSAMPLED = {'ss-quality': 1.0, 'ss-performance': 0.75}
SUPERSAMPLED_PIXELS_MAX = 5160 * 2160
RENDER_SCALES = {'native': 1.0, 'quality': 1.5, 'balanced': 1.7, 'performance': 2.0}
RENDER_PIXELS_MAX = 3440 * 1440
RENDER_PIXELS_MAX_BIG = 3840 * 2160  # the 4K choices
ULTRAWIDE = [('auto', 'Fill wide screens (wider view)'),
             ('always', 'Always fill (menus stretched)'),
             ('0', "16:9 with black bars (the games' own)")]
FIELDS_OF_VIEW = [('100', "100% (the games' own)"), ('110', '110%'), ('120', '120%'), ('130', '130%')]
SCALERS = [('fsr1', 'FSR 1 (AMD FidelityFX, sharp)'), ('bilinear', 'Smooth (bilinear)')]
DEPTH_OF_FIELD = [('1', "On (the games' own)"), ('aim', 'Off only while aiming'), ('0', 'Off everywhere')]
# Sun shadows (runtime_sunshadow.c): the games' own four 2048 x 2048 cascades, or 4096 x 4096.
SUN_SHADOWS = [('ps4', "PS4 (the game's own)"), ('high', 'High')]
# Sun shadow edges (gpu: sun_shadow_edges_pass.cpp): the sun shadow filter over 3 x 3 (the games'), 5 x 5 or 7 x 7.
SUN_SHADOW_EDGES = [('sharp', "Sharp (the game's own)"), ('soft', 'Soft')]
ANISOTROPY = [('0', "Off (the game's own)"), ('4', '4x'), ('8', '8x'), ('16', '16x')]
SHARPENING = [('off', 'Off'), ('1000', 'Low'), ('500', 'Medium'), ('250', 'High'), ('0', 'Maximum')]
HDR_TONE_MODES = [('2', 'SDR + highlights'), ('1', 'Game curve extended'), ('0', 'RenoDX tone mapping')]
HDR_PEAK_NITS = [('auto', 'Auto (as Windows reports)'), ('400', '400'), ('600', '600'), ('800', '800'),
                 ('1000', '1000'), ('1500', '1500'), ('2000', '2000'), ('4000', '4000'), ('10000', '10000')]
HDR_PAPER_WHITE = [('80', '80'), ('100', '100'), ('150', '150'), ('203', '203'), ('250', '250'), ('300', '300'),
                   ('400', '400'), ('500', '500')]
# The store's names are the game's (BbSettings::UpscalerName): the launcher lists FSR 4.1.1 and XeSS only when
# their files are there; the in-game menu greys out what the graphics card cannot run.
ANTI_ALIASING = [('off', "Off (the game's own)"), ('taa', 'TAA'), ('fsr3', 'AMD FSR 3.1 (Native AA)'),
                 ('fsr4', 'AMD FSR 4 (Native AA)'), ('fsr411', 'AMD FSR 4.1.1 (Native AA)'),
                 ('dlss', 'NVIDIA DLSS / DLAA (GeForce RTX)'), ('xess', 'Intel XeSS (Native AA, any GPU)')]
DLSS_MODELS = [('default', 'Driver default (K, DLSS 4)'), ('K', 'K (DLSS 4)'),
               ('L', 'L (DLSS 4.5)'), ('M', 'M (DLSS 4.5)')]
# 'auto' (FSR quality fix 4): the port picks the upscaler's own default (BbSettings::AutoSharpness: FSR 3.1 0.5,
# the others Low); a level chosen here is kept as it is.
AA_SHARPNESS = [('auto', 'Default (per anti-aliasing)'), ('0', 'Off'), ('0.2', 'Low'), ('0.4', 'Medium'), ('0.7', 'High'), ('1', 'Very high'),
                ('1.5', 'Maximum')]
FRAME_GENERATION = [('off', 'Off'), ('fsr3', 'AMD FSR 3 Frame Generation (any GPU)'),
                    ('dlss', 'NVIDIA DLSS Frame Generation (GeForce RTX 40/50)')]
FRAME_GEN_MULTIPLIERS = [('2', '2× (one generated frame)'), ('3', '3× (DLSS on GeForce RTX 50)'),
                         ('4', '4× (DLSS on GeForce RTX 50)')]
LOW_LATENCY = [('0', 'Off'), ('1', 'On'), ('2', 'On + boost (NVIDIA Reflex Boost: GPU clocks stay up)')]
SPEAKERS = [('auto', 'Automatic (the Windows speaker setup)'), ('2', 'Stereo'), ('6', '5.1 surround'),
            ('8', '7.1 surround')]
XBOX_STYLES = [('antik', 'Hand-drawn (coloured halos)'),
               ('bilal', 'Dark buttons (coloured letters)')]
BUTTON_PROMPTS = [('auto', 'Automatic (follows the device you used last)'),
                  ('keyboard', 'Keyboard and mouse keys'), ('xbox', 'Xbox buttons'),
                  ('nintendo', 'Nintendo buttons (B A Y X)'), ('0', "PlayStation buttons (the game's own)")]
MENU_STYLES = [('uncharted', 'Uncharted'), ('journal', "Drake's journal"), ('classic', 'Classic')]
JOURNAL_LOOKS = [('a', 'A: ink on the paper'), ('b', 'B: lighter behind the text'),
                 ('c', 'C: stronger ink, lighter paper')]
# The font names are the fonts' own and are not translated.
PERF_DISPLAY = [('off', 'Off'), ('fps', 'FPS counter'), ('full', 'Full panel')]
PERF_LOOKS = [('classic', 'Classic'), ('uncharted', 'Uncharted'), ('minimal', 'Minimal')]
PERF_TINTS = [('white', 'White'), ('sepia', 'Sepia')]
PERF_CORNERS = [('top_left', 'Top left'), ('top_right', 'Top right'), ('bottom_left', 'Bottom left'),
                ('bottom_right', 'Bottom right')]
# The full panel's parts (bbport.ini perf_show_<name>, BbSettings::PerfShow): (name, label, description, shown in
# the presets Minimal, Standard, Everything). The frame rate itself is always shown.
PERF_PARTS = (
    ('lows', 'Lows', 'The frame rate of the slowest 1% and 0.1% of the frames of the last ten seconds, and the '
     'longest frame of the last second.', True, True, True),
    ('graph', 'Frame-time graph', "The game's frame times as a line: a spike is a hitch.", True, True, True),
    ('gpu', 'Graphics card', 'How busy the graphics card is.', False, True, True),
    ('vram', 'Video memory', "The graphics card's memory in use, its size and the game's share.", False, True, True),
    ('cpu', 'Processor', 'How busy the processor is, and the game\'s share.', False, True, True),
    ('ram', 'Memory', "The PC's memory in use, its size and the game's share.", False, True, True),
    ('sensors', 'Temperatures, power and clock', "The graphics card's temperature and power draw and the "
     "processor's temperature beside their load, and the graphics card's clock beside its name. Not every PC "
     'reports all of them.', False, True, True),
    ('picture', 'Picture', 'The anti-aliasing, the render size, frame generation, the presentation and HDR.',
     False, True, True),
    ('engine', 'Engine', "The port's own timings: the graphics card's work per frame, shaders built while "
     'playing, waits.', False, False, True),
    ('hardware', 'Hardware names', 'The names of the graphics card and the processor.', False, False, True),
)
PERF_PRESETS = [('minimal', 'Minimal'), ('standard', 'Standard'), ('everything', 'Everything'),
                ('custom', 'Custom')]
PERF_PRESET_SETS = {preset: {f'perf_show_{part[0]}': '1' if part[3 + index] else '0' for part in PERF_PARTS}
                    for index, preset in enumerate(('minimal', 'standard', 'everything'))}
PERF_GRAPH_FRAMES = [('60', '60 frames'), ('120', '120 frames'), ('240', '240 frames'), ('480', '480 frames')]
SHADER_PREPARATION = [('before', 'Before playing (recommended)'), ('background', 'In the background while playing'),
                      ('off', 'Off (shaders are built as the game meets them)')]
PREPARATION_SPEED = [('all', 'All CPU cores (fastest)'), ('half', 'Half the cores (the PC stays responsive)')]
# Cheats per game: (name in the key, name in BB_CHEATS, title).
CHEATS = (('infinite_health', 'health', 'Infinite Health'), ('infinite_ammo', 'ammo', 'Infinite Ammo'),
          ('noreload', 'noreload', 'No Reload'), ('onehit', 'onehit', 'One-Hit Kills'),
          ('grenades', 'grenades', 'Infinite Grenades'))
CHEAT_HINT = 'Each cheat only affects its own game. In the game it switches at once, while you play.'
CHARACTER_MOTION_HINT = ('With DLSS or FSR: more accurate motion for characters, so moving characters smear less. '
                         'A small CPU cost; applies at the next start.')


def _options():
    o = Option
    rows = [
        # ---- Display ---------------------------------------------------------------------------------------
        o('fullscreen', TOGGLE, '0', LIVE, 'display', 'Window', 'Fullscreen',
          'Alt+Enter switches between window and fullscreen while you play.', env='BB_FULLSCREEN'),
        o('fullscreen_resolution', CHOICE, 'desktop', RESTART, 'display', 'Window', 'Fullscreen resolution',
          "Fullscreen is borderless at your desktop's resolution. A lower one makes the whole picture (menus and HUD "
          'too) at that size and scales it to the screen, keeping its shape: no display mode change, so Alt+Enter '
          'and Alt+Tab stay instant. Desktop: the screen itself.',
          values=FULLSCREEN_RESOLUTIONS, env='BB_FULLSCREEN_RES', when='fullscreen=1'),
        o('window_size', CHOICE, '1920x1080', RESTART, 'display', 'Window', 'Window size',
          "The window's size in windowed mode. With Render resolution at 1920 × 1080, a larger "
          'window, or fullscreen on a 1440p or 4K screen, gets the image upscaled to fit.',
          values=WINDOW_SIZES, env='BB_WINDOW_SIZE'),
        o('pause_in_background', TOGGLE, '0', LIVE, 'display', 'Window', 'Pause in the background',
          'The game stands still while its window is minimized or another window has the focus, and its '
          'pause menu opens when you come back to gameplay.', env='BB_PAUSE_ON_FOCUS_LOST'),
        # The same freeze while the in-game menu is open (gpu/shim/window.cpp MenuPause); the game's own pause menu
        # is not opened when it closes.
        o('pause_in_menu', TOGGLE, '1', LIVE, 'display', 'Window', 'Pause while the menu is open',
          'The game stands still while this menu is open, its sound too, and goes on from the same moment when '
          'you close it. Changes to the picture show once the game runs again.', env='BB_PAUSE_IN_MENU'),
        o('present_mode', CHOICE, 'Mailbox', LIVE, 'display', 'Frames', 'Presentation',
          'Mailbox shows each frame as soon as it is ready without tearing; FIFO waits for the display.',
          values=PRESENT_MODES, env='BB_PRESENT_MODE'),
        o('frame_rate', CHOICE, '60', RESTART, 'display', 'Frames', 'Frame rate',
          'Gameplay keeps its normal speed at every setting; the cutscene videos always play at '
          "60 FPS. Above your display's refresh rate use Mailbox or Immediate.",
          values=FRAME_RATES, env='BB_VBLANK_HZ'),
        o('fps_limit', CHOICE, '0', LIVE, 'display', 'Frames', 'Frame rate limit',
          'Shows at most this many frames per second, generated frames included. It only '
          'lowers the rate: a limit at or above what the frame rate (and frame generation) give '
          'changes nothing. Lower it for a steadier picture on a slower PC or to save power.',
          values=FPS_LIMITS, env=('BB_FPS_LIMIT', 'BB_FPS_LIMIT_SHOWN')),
        o('frame_pacing', CHOICE, 'off', RESTART, 'display', 'Frames', 'Frame pacing',
          'Shows frames at even intervals for smoother motion. For now only on NVIDIA RTX 50-series desktop cards: on other cards and on laptops it stays off. Off: as before. Balanced: a small extra GPU load. Smoothest: the smoothest, but keeps the graphics card busy and uses more power; when the card cannot keep up, Balanced is used instead.', values=FRAME_PACING, env=('BB_EVEN_PRESENT', 'BB_EVEN_RELEASE')),
        o('low_latency', CHOICE, '0', RESTART, 'display', 'Frames', 'Low latency (NVIDIA Reflex / AMD Anti-Lag 2)',
          'NVIDIA Reflex on GeForce cards, AMD Anti-Lag 2 on Radeon cards (with a recent driver). '
          'The game waits to read the controller until the GPU is ready for the next frame, so '
          'what you press shows sooner. It helps most when the GPU is the limit; the FPS '
          'counter shows it when it is on.', values=LOW_LATENCY, env='BB_LOW_LATENCY'),
        # The performance display (gpu/shim/bbport_perfhud.h): the compact FPS counter or the full panel. The game
        # keeps bbport.ini's older show_fps / show_fps_graph in step with it (BbSettings: both on is the full panel).
        o('perf_display', CHOICE, 'off', LIVE, 'display', 'Performance display', 'Performance display',
          "The counter: the game's own frames (FPS and frame time); below, the anti-aliasing, the render size "
          '(Q, B, P: Quality, Balanced, Performance) and with frame generation FG, the frames on screen. The '
          "full panel adds the 1% and 0.1% lows, a graph of the game's frame times (a spike is a hitch), the "
          "processor, memory and graphics card, and the engine's own timings.",
          launcher='show_fps', values=PERF_DISPLAY),
        o('perf_corner', CHOICE, 'top_right', LIVE, 'display', 'Performance display', 'Corner',
          'The corner of the screen the performance display sits in.', values=PERF_CORNERS,
          when='perf_display!=off'),
        o('perf_look', CHOICE, 'classic', LIVE, 'display', 'Performance display', 'Performance display look',
          "How the performance display looks, whatever the Menu style. Classic: a dark card with a gold accent. Uncharted: no card; the numbers in the game's own font with a soft shadow, the graph a thin line. Minimal: only the frame rate (and the frame time with the full panel), small, with a dark outline.",
          values=PERF_LOOKS, when='perf_display!=off'),
        o('perf_tint', CHOICE, 'white', LIVE, 'display', 'Performance display', 'Number tint',
          "The colour of the Uncharted look's numbers: white, or a warm sepia like ink on parchment.", values=PERF_TINTS,
          when='perf_display!=off'),
        o('perf_size', SLIDER, '100', LIVE, 'display', 'Performance display', 'Size',
          'The size of the performance display, in percent; the Menu size applies on top of it.',
          slider=(70.0, 160.0, 5.0, '%.0f%%'), when='perf_display!=off'),
        o('perf_opacity', SLIDER, '80', LIVE, 'display', 'Performance display', 'Background',
          'How strong the dark background behind the performance display is: 0% shows the numbers alone, over '
          'the picture.', slider=(0.0, 100.0, 5.0, '%.0f%%'), when='perf_display!=off'),
        # The full panel's parts: a preset sets them all; Custom shows a row for each (BbOptions: `sets`, `when`).
        o('perf_preset', CHOICE, 'standard', LIVE, 'display', 'Performance display', 'Panel shows',
          'What the full panel shows. Minimal: the frame rate, its lows and the graph. Standard adds the '
          'graphics card, the processor, memory and the picture. Everything adds the engine\'s own timings and '
          'the hardware names. Custom: choose each part below. What is not shown is not measured.',
          values=PERF_PRESETS, sets=PERF_PRESET_SETS, when='perf_display=full,perf_look!=minimal'),
    ] + [
        o(f'perf_show_{name}', TOGGLE, '1' if standard else '0', LIVE, 'display', 'Performance display', label, desc,
          when='perf_display=full,perf_look!=minimal,perf_preset=custom')
        for name, label, desc, _minimal, standard, _everything in PERF_PARTS
    ] + [
        o('perf_graph_height', SLIDER, '100', LIVE, 'display', 'Performance display', 'Graph height',
          "The height of the frame-time graph, in percent of its normal height.",
          slider=(50.0, 250.0, 10.0, '%.0f%%'), when='perf_display=full,perf_look!=minimal,perf_show_graph=1'),
        o('perf_graph_frames', CHOICE, '120', LIVE, 'display', 'Performance display', 'Graph length',
          'How many of the last frames the graph shows.', values=PERF_GRAPH_FRAMES,
          when='perf_display=full,perf_look!=minimal,perf_show_graph=1'),
        o('menu_style', CHOICE, 'journal', LIVE, 'display', 'Menu', 'Menu style',
          "How this menu looks. Uncharted: as the games' own menus, the pages in a list on the left, in the game's "
          "own font (read from your game files). Drake's journal: the same on a sheet of paper, in ink. Classic: "
          'a dark window with gold accents and the pages as tabs along the top.', values=MENU_STYLES),
        o('journal_look', CHOICE, 'c', LIVE, 'display', 'Menu', 'Journal look',
          "How strongly the text of Drake's journal stands out from its paper: the paper as it is, a lighter "
          'wash behind the text, or stronger ink on a lighter sheet.', values=JOURNAL_LOOKS),
        o('menu_size', SLIDER, '100', LIVE, 'display', 'Menu', 'Menu size',
          'The size of this menu and of the performance display, in percent of their normal size (which follows '
          'the height of the picture).', slider=(70.0, 160.0, 5.0, '%.0f%%')),
        # The games' own menu sounds, read from the player's sound banks (gpu/shim/bbport_menusound.h).
        o('menu_sounds', SLIDER, '70', LIVE, 'display', 'Menu', 'Menu sounds',
          "The games' own menu sounds in this menu, read from your game files: how loud they are; 0% turns them "
          'off.', slider=(0.0, 100.0, 10.0, '%.0f%%')),
        # ---- Graphics --------------------------------------------------------------------------------------
        o('render_resolution', CHOICE, '1080', RESTART, 'graphics', 'Resolution', 'Render resolution',
          'The size the game draws its picture at. Native draws at your window size (or your '
          'screen in fullscreen) for the sharpest image. Quality, Balanced and Performance draw '
          'a smaller picture and let DLSS or FSR rebuild it at full size, while the HUD stays '
          'sharp. These go up to about 3440 × 1440; the 4K choices draw at 3840 × 2160 or 3840 × 1600 '
          'whatever the window (experimental: only short tests so far). In busy '
          'scenes the CPU usually sets the frame rate, so a smaller size gains little there.',
          values=RENDER_RESOLUTIONS, env=('BB_RENDER_RES', 'BB_OUTPUT_RES')),
        o('ultrawide', CHOICE, 'auto', RESTART, 'graphics', 'Resolution', 'Wide screens',
          'On a screen or window wider than 16:9 (21:9, 32:9) gameplay shows more at the sides '
          'and fills it. Menus, loading screens and cutscene videos stay 16:9; the in-game HUD '
          'is stretched for now. Always fill never switches to 16:9 (if the switching '
          'misfires for you): menus, loading screens and videos are then stretched.',
          values=ULTRAWIDE, env='BB_ULTRAWIDE'),
        o('fov', CHOICE, '100', LIVE, 'graphics', 'Resolution', 'Field of view',
          'Shows more of the scene in every direction, also when aiming and in cutscenes.',
          values=FIELDS_OF_VIEW, env='BB_FOV'),
        o('anisotropy', CHOICE, '0', LIVE, 'graphics', 'Quality', 'Texture filtering',
          'Anisotropic filtering: floors, roads and walls seen at a shallow angle stay sharp '
          'into the distance. In Uncharted 3 with DLSS it makes the picture softer, so it is off by default.',
          values=ANISOTROPY, env='BB_ANISO'),
        o('full_res_textures', TOGGLE, '0', LIVE, 'graphics', 'Quality', 'Full resolution textures',
          'Uncharted 2 and 3: every texture at its full size from the start, as the developers’ '
          'debug switch does, instead of the smaller versions the games stream in first: trees, leaves and far '
          'buildings stay sharp. Uses more video memory; about 1% slower.',
          env='BB_FULL_RES_TEXTURES', games=('u2', 'u3')),
        o('hires_shadows', TOGGLE, '0', LIVE, 'graphics', 'Quality', 'Hi-res lamp and flashlight shadows',
          'Uncharted 2 and 3: a bigger shadow map for lamps and the flashlight, sharper shadow '
          'edges (the developers’ debug switch).',
          env='BB_HIRES_SHADOWS', games=('u2', 'u3')),
        o('sun_shadows', CHOICE, 'ps4', RESTART, 'graphics', 'Quality', 'Sun shadows',
          'High draws the sun’s shadows at twice the resolution in each direction (four maps of 4096 x 4096 instead of 2048 x 2048) and puts more of that detail close to the camera: finer, steadier shadows nearby, most visible at 1440p and above. Uses about 100 MB more video memory and some graphics card time; stays off on cards with little video memory.',
          values=SUN_SHADOWS, env='BB_SUN_SHADOWS'),
        o('sun_shadow_edges', CHOICE, 'sharp', RESTART, 'graphics', 'Quality', 'Sun shadow edges',
          'Soft gives the sun’s shadows wider, softer edges, like sunlight through leaves; Sharp is the games’ own. Soft costs a little graphics card time. Game version 1.02 only.',
          values=SUN_SHADOW_EDGES, env='BB_SUN_SHADOW_EDGES'),
        o('bloom', TOGGLE, '1', LIVE, 'graphics', 'Effects', 'Bloom',
          'The soft glow around bright lights and glints (all three games share the effect); '
          'turn it off for a crisper, flatter picture.', env='BB_BLOOM'),
        o('depth_of_field', CHOICE, '1', LIVE, 'graphics', 'Effects', 'Depth of field',
          'The blur of what is out of focus. Uncharted 2 and 3 blur the background while aiming and '
          'in some scenes and cutscenes. "Off only while aiming" keeps the picture sharp while aiming, '
          'the rest as the games have it; "Off everywhere" removes it in cutscenes too. '
          'Uncharted 2 and 3 only.', values=DEPTH_OF_FIELD, env='BB_DOF', games=('u2', 'u3')),
        o('scaler', CHOICE, 'fsr1', LIVE, 'graphics', 'Final picture', 'Upscaling',
          'FSR 1 keeps edges sharp when the image is enlarged; bilinear is softer.',
          values=SCALERS, env='BB_FSR1'),
        o('sharpening', CHOICE, '500', LIVE, 'graphics', 'Final picture', 'Sharpening',
          'AMD RCAS on the final picture (after FSR 1 when the image is enlarged, also at native size).',
          values=SHARPENING, env=('BB_RCAS', 'BB_RCAS_ATTENUATION')),
        # ---- Anti-aliasing ---------------------------------------------------------------------------------
        o('upscaler', CHOICE, 'off', LIVE, 'antialiasing', 'Anti-aliasing', 'Anti-aliasing',
          "Temporal anti-aliasing with the games' own motion vectors: smoother edges and less "
          "shimmering than the games' own. At Native render resolution DLSS is DLAA; with "
          'Quality, Balanced or Performance DLSS or FSR also rebuilds the full size. DLSS needs '
          'a GeForce RTX; FSR 4 runs best on a Radeon RX 7000/9000 or a GeForce RTX 40/50. The '
          'first time FSR 4 starts (and after a graphics driver update) the game can pause for '
          'about 10 seconds while the driver prepares it. Intel XeSS runs on any GPU (best on '
          'Intel Arc).', launcher='anti_aliasing', values=ANTI_ALIASING, env='BB_UPSCALER'),
        o('dlss_model', CHOICE, 'default', LIVE, 'antialiasing', 'Anti-aliasing', 'DLSS model',
          "With NVIDIA DLSS: the AI model it uses. K is NVIDIA's choice for this (DLAA) mode; "
          'L and M are the newer DLSS 4.5 models, made for heavier upscaling. Compare them '
          'in motion.', values=DLSS_MODELS, env='BB_DLSS_PRESET'),
        o('sharpness', CHOICE, 'auto', LIVE, 'antialiasing', 'Anti-aliasing', 'Anti-aliasing sharpness',
          'Sharpens the picture after the anti-aliasing (DLSS, FSR, TAA), which can look '
          'slightly soft, most at the upscaled render resolutions.',
          launcher='aa_sharpness', values=AA_SHARPNESS, slider=(0.0, 2.0, 0.05, '%.2f'), env='BB_FSR_SHARPNESS'),
        o('character_motion', TOGGLE, '0', RESTART, 'antialiasing', 'Anti-aliasing', 'Character motion vectors',
          CHARACTER_MOTION_HINT, env='BB_CHARACTER_MOTION'),
        o('frame_gen', CHOICE, 'off', LIVE, 'antialiasing', 'Frame generation', 'Frame generation',
          "Frames made between two of the game's, for smoother motion: 60 FPS shows as 120. "
          'Use Mailbox or Immediate presentation and a display of at least that refresh rate. '
          'Adds a little input latency; menus and cutscene videos are not generated. Use it '
          'with the 60 or 120 FPS frame rate: above about 165 FPS it pauses.',
          launcher='frame_generation', values=FRAME_GENERATION, env='BB_FRAME_GEN'),
        o('frame_gen_multiplier', CHOICE, '2', LIVE, 'antialiasing', 'Frame generation', 'Multiplier',
          'FSR 3 makes one frame (2×). DLSS makes up to three on a GeForce RTX 50 (4×), '
          'one on an RTX 40.', values=FRAME_GEN_MULTIPLIERS, env='BB_FRAME_GEN_MULTIPLIER'),
        # ---- HDR -------------------------------------------------------------------------------------------
        o('hdr', TOGGLE, '0', RESTART, 'hdr', 'HDR (experimental)', 'HDR',
          "HDR10 output on an HDR display (turn on 'Use HDR' in the Windows display settings first; without it "
          'the game starts in SDR). The games also get the brighter highlights of their own scenes with a render '
          "resolution and DLSS, FSR 4, XeSS or TAA on a GeForce; otherwise the game's picture is shown in HDR10 "
          'at the paper white below.', env='BB_HDR'),
        o('hdr_scene_mode', CHOICE, '2', LIVE, 'hdr', 'HDR (experimental)', 'HDR tone mapping',
          "How the brighter highlights of the games' own scenes (see HDR above) are made. SDR + highlights: the "
          "game's SDR picture as it is; only what is brighter than a knee gets the scene's own brightness. Game "
          "curve extended: the game's own film curve up to its turning point, then straight on into HDR. RenoDX "
          'tone mapping: the RenoDX tone mapper with its own picture settings.',
          launcher='hdr_tone', values=HDR_TONE_MODES, env='BB_HDR_SCENE_MODE'),
        o('hdr_peak_nits', CHOICE, '1000', LIVE, 'hdr', 'HDR (experimental)', 'Peak brightness (nits)',
          "The brightest highlights: set it to your display's peak brightness.",
          values=HDR_PEAK_NITS, slider=(400.0, 10000.0, 50.0, '%.0f'), row=CHOICE, env='BB_HDR_PEAK_NITS'),
        o('hdr_paper_white', CHOICE, '203', LIVE, 'hdr', 'HDR (experimental)', 'Paper white (nits)',
          'The brightness of white in the game, the HUD and the menus. 203 is the HDR reference; raise it in a '
          'bright room.', values=HDR_PAPER_WHITE, slider=(80.0, 500.0, 1.0, '%.0f'), env='BB_HDR_PAPER_WHITE'),
        # The port's own overlay (gpu/shim/bbport_hdr.h UiNits): no variable, the game takes it from the store.
        o('hdr_ui_nits', SLIDER, '150', LIVE, 'hdr', 'HDR (experimental)', 'Menu brightness (nits)',
          'The brightness of white in this menu, the performance display and the port’s other pages and '
          'notices, apart from the game’s paper white. Lower it if the menu glares in a dark room.',
          slider=(60.0, 400.0, 5.0, '%.0f')),
        # ---- Game ------------------------------------------------------------------------------------------
        o('language', CHOICE, '1', RESTART, 'game', 'Console', 'Language',
          'The language the PS4 would be set to; the games use it for text and speech.',
          values=LANGUAGES, env='BB_LANGUAGE'),
        o('player_name', TEXT, '', RESTART, 'game', 'Console', 'Player name',
          'Shown where the game uses the PSN name.', env='BB_USER_NAME'),
        o('ui_language', CHOICE, '', RESTART, 'game', 'Console', 'Interface language',
          "The language of the launcher and of this menu. The game's own language is Language above.",
          values=UI_LANGUAGES, env='BB_UI_LANGUAGE'),
        o('speakers', CHOICE, 'auto', RESTART, 'game', 'Audio', 'Speakers',
          'What the games are told the speakers are, which sets the choices in their Audio Output '
          'menu (stereo, 5.1, 7.1). Automatic follows the Windows speaker configuration of the '
          'default playback device; set it to 5.1 or 7.1 when the games only offer stereo.',
          values=SPEAKERS, env='BB_SPEAKERS'),
        o('skip_intro', TOGGLE, '0', RESTART, 'game', 'Start', 'Skip intro logos',
          'Starts at the title screen without the Sony, Naughty Dog and Bluepoint logos '
          'and their music (they cannot be skipped with a button). All three games.', env='BB_SKIP_INTRO'),
        o('skip_friends_notice', TOGGLE, '1', LIVE, 'game', 'Start', "Skip the friends' stats notice",
          'Continue and New Game go straight into the game: the game gets a local player name '
          "instead of 'signed out' and does not stop on the notice that friends' stats are not "
          'available. Nothing goes online.', env='BB_OFFLINE_NPID'),
        o('unlock_chapters', TOGGLE, '0', RESTART, 'game', 'Unlocks', 'Unlock all chapters',
          'Every chapter in Chapter Select and the Brutal difficulty from the start, in all three '
          'games. Saves and progress are not changed; turned off, the menus show your own progress.', env='BB_UNLOCK_CHAPTERS'),
        o('unlock_rewards', TOGGLE, '0', LIVE, 'game', 'Unlocks', 'Unlock all rewards',
          'Every reward in Bonuses (skins, weapons, render modes, art galleries, gameplay tweaks such as '
          'Slow Motion or Mirror World) and every story cutscene, in all three games; rewards that '
          'normally need the game finished first can be turned on right away. Nothing is written to the '
          'save: turned off, the menus show your own progress again. Treasures, medals and trophies are '
          'not touched.', env='BB_UNLOCK_REWARDS'),
        # ---- Controls: the table's rows on the overlay's Controls page (the rest of it: input.ini) -----------
        o('button_prompts', CHOICE, 'auto', LIVE, 'controls', 'Button pictures', 'Show in the game',
          'The pictures of buttons in menus and hints. Automatic shows your keys while you use '
          'the keyboard or mouse, Xbox buttons after an Xbox (or other) controller, and the '
          'PlayStation buttons after a PlayStation controller.', values=BUTTON_PROMPTS, env='BB_BUTTON_PROMPTS'),
        o('xbox_style', CHOICE, 'antik', RESTART, 'controls', 'Button pictures', 'Xbox button style',
          "How the Xbox buttons look: hand-drawn pictures with coloured halos, or "
          "dark buttons with coloured letters and a softer glow. Takes effect at the next start.",
          values=XBOX_STYLES, env='BB_XBOX_STYLE'),
        o('pad_background', TOGGLE, '0', LIVE, 'controls', 'Controller',
          'Keep the controller working in the background',
          'The game takes the controller also while another window is in front (the game on one '
          'screen, other programs on the other). The keyboard and mouse only work while the game '
          'window is in front.', env='BB_PAD_BACKGROUND'),
        o('menu_pad_combo', TOGGLE, '1', LIVE, 'controls', 'Controller', 'Open this menu with L3 + R3',
          "Pressing both sticks in on the controller opens and closes this menu. Off: only the menu's key "
          '(F1 or Insert unless changed on the Controls page) opens it; Circle (B) or Esc closes it.',
          env='BB_MENU_PAD_COMBO'),
    ]
    # ---- Cheats: each game's own (the in-game menu shows the running game's) ------------------------------
    # Live: the running game switches them at its next frame (src/runtime_cheats.c; a cheat it cannot switch in this
    # session waits for a restart like a restart option). Developer mode is set when the game starts.
    for game, title in GAMES:
        for name, _env, label in CHEATS:
            rows.append(o(f'{game}_{name}', TOGGLE, '0', LIVE, 'cheats', title, label, CHEAT_HINT,
                          env='BB_CHEATS', games=(game,)))
        rows.append(o(f'{game}_devmode', TOGGLE, '0', RESTART, 'cheats', title,
                      "Developer mode: Naughty Dog's debug text; F11 Dev Menu, F8 Quick Menu",
                      'Developer mode only affects its own game; it is set when the game starts.',
                      env=('BB_CHEATS', 'BB_DEV_MENU'), games=(game,)))
        rows.append(o(f'{game}_devmode_text', TOGGLE, '1', LIVE, 'cheats', title,
                      'Show the debug text (FPS, timings, memory) in developer mode; F7 in play',
                      'The text of developer mode, shown or hidden while you play.',
                      env='BB_CHEATS', games=(game,)))
    rows += [
        # ---- Advanced --------------------------------------------------------------------------------------
        o('job_threads', CHOICE, 'auto', RESTART, 'advanced', 'Performance', 'Idle game threads',
          'Spinning keeps several CPU cores busy while the game waits for work. Sleeping saves them '
          '(best for 4-8 thread CPUs) and is just as smooth.', values=JOB_THREADS, env='BB_JOB_SLEEP'),
        o('shader_preparation', CHOICE, 'before', RESTART, 'advanced', 'Shader preparation', 'When',
          "Each game's shaders are built once for your graphics card, so play does not stutter "
          'when it meets a new one. In the background the game starts at once but stutters until it is done.',
          values=SHADER_PREPARATION, env='BB_PREP_SCREEN'),
        o('preparation_speed', CHOICE, 'all', RESTART, 'advanced', 'Shader preparation', 'Speed',
          'How many CPU cores the shader preparation uses before playing.',
          values=PREPARATION_SPEED, env='BB_SHIP_THREADS'),
    ]
    return rows


OPTIONS = _options()
BY_KEY = {option.key: option for option in OPTIONS}
BY_LAUNCHER = {option.launcher: option for option in OPTIONS}
assert len(BY_KEY) == len(OPTIONS) and len(BY_LAUNCHER) == len(OPTIONS)


def conditions(option):
    """option.when as [(key, value, wanted)]: the row shows while every (store value of key == value) is wanted."""
    out = []
    for part in filter(None, option.when.split(',')):
        key, value = part.split('=', 1)
        out.append((key[:-1], value, False) if key.endswith('!') else (key, value, True))
    return out


for _option in OPTIONS:  # the table's own rules hold: conditions and sets name real options and values
    for _key, _value, _wanted in conditions(_option):
        assert BY_KEY[_key].normal(_value) == _value, (_option.key, _key, _value)
    assert all(_value in dict(_option.values) for _value in _option.sets), _option.key
    for _members in _option.sets.values():
        for _key, _value in _members.items():
            assert BY_KEY[_key].normal(_value) == _value and BY_KEY[_key].live == _option.live, (_option.key, _key)
    # a set that is the defaults when its value is the default: a new store is consistent
    for _key, _value in _option.sets.get(_option.default, {}).items():
        assert BY_KEY[_key].default == _value, (_option.key, _key)
# The variables the shader preparation is told its lists by (the launcher sets them; "When: Off" drops them).
PREPARATION_LISTS = ('BB_VARIANT_SHIP', 'BB_KEY_LIST', 'BB_SHADER_LOCATIONS', 'BB_TILING_LIST', 'BB_COMPUTE_LIST')


def defaults():
    return {option.key: option.default for option in OPTIONS}


# ---------------------------------------------------------------------------------------------------------------
# The store: bbport.ini.

class StoreUnreadable(OSError):
    """bbport.ini is there but could not be read: never taken for an empty store, never written over."""


def read_store_text(path, tries=10):
    """The store's text, None when there is no file. Any other failure (a sharing violation or access denied while
    the game replaces the file, an antivirus or backup tool holding it) is tried again for half a second, then raised
    as StoreUnreadable."""
    for attempt in range(1, tries + 1):
        try:
            return Path(path).read_text(encoding='utf-8', errors='replace')
        except (FileNotFoundError, NotADirectoryError):
            return None
        except OSError as error:
            if attempt >= tries:
                raise StoreUnreadable(f'{Path(path).name} could not be read ({error})') from error
            time.sleep(0.05)


def read_ini(path):
    """Every `key=value` line of the file ({} when there is none; StoreUnreadable when it cannot be read)."""
    values = {}
    text = read_store_text(path)
    if text is None:
        return values
    for line in text.splitlines():
        if '=' in line and not line.lstrip().startswith('#'):
            key, value = line.split('=', 1)
            values[key.strip()] = value.strip()
    return values


# The temporary name of write_atomic: the Python launcher's own, never the game's (bbport_settings.cpp and the
# in-game Controls page write <file>.tmp) nor the C# launcher's (<file>.launcher.tmp).
TEMP_SUFFIX = '.pylauncher.tmp'


def write_atomic(path, text):
    """Writes a whole file through a temporary file and a rename: a crash mid-write leaves the old file."""
    path = Path(path)
    tmp = path.with_name(path.name + TEMP_SUFFIX)
    with open(tmp, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
        f.flush()
        os.fsync(f.fileno())
    for attempt in range(5):  # another program reading the file can briefly block the rename on Windows
        try:
            os.replace(tmp, path)
            return
        except PermissionError:
            if attempt == 4:
                raise
            time.sleep(0.05)


def write_ini(path, updates):
    """Sets keys in the file: a key's line is rewritten in place, new keys go to the end, every other line
    (comments, the game's own keys) stays as it is. A file that cannot be read is never rewritten (StoreUnreadable):
    only a missing one starts new."""
    updates = {key: str(value) for key, value in updates.items()}
    text = read_store_text(path)
    lines = (text.splitlines() if text is not None
             else ['# Uncharted PC settings (the launcher and the in-game menu, Insert or L3+R3)'])
    out, seen = [], set()
    for line in lines:
        key = line.split('=', 1)[0].strip() if '=' in line and not line.lstrip().startswith('#') else None
        if key in updates:
            if key not in seen:
                out.append(f'{key}={updates[key]}')
                seen.add(key)
        else:
            out.append(line)
    out += [f'{key}={value}' for key, value in updates.items() if key not in seen]
    write_atomic(path, '\n'.join(out) + '\n')


def load(path):
    """The options' values: the store's over the defaults (a value the option does not know: its default)."""
    stored, values = read_ini(path), defaults()
    for option in OPTIONS:
        if option.key in stored:
            value = option.normal(stored[option.key])
            if value is not None:
                values[option.key] = value
    return values


def from_launcher(settings):
    """The launcher's settings (its names and types) as store values; options it does not hold are left out."""
    values = {}
    for option in OPTIONS:
        if option.launcher not in settings:
            continue
        value = settings[option.launcher]
        if option.key == 'hdr':
            value = '1' if value in ('on', True, '1') else '0'
        elif option.key == 'perf_display' and isinstance(value, bool):
            value = 'fps' if value else 'off'   # (the launcher's switch: on = the counter)
        value = option.normal(value)
        if value is not None:
            values[option.key] = value
    return values


def to_launcher(values, launcher_defaults):
    """Store values under the launcher's names, in the type of the launcher's default (bool or str)."""
    settings = {}
    for option in OPTIONS:
        if option.key not in values or option.launcher not in launcher_defaults:
            continue
        value = values[option.key]
        if option.key == 'hdr':
            settings[option.launcher] = 'on' if value == '1' else 'off'
        elif option.key == 'perf_display':
            settings[option.launcher] = value != 'off'
        elif isinstance(launcher_defaults[option.launcher], bool):
            settings[option.launcher] = value == '1'
        else:
            settings[option.launcher] = value
    return settings


def migrate(path, settings):
    """Once (a store without settings_version, or an older one): the launcher's saved settings become the store's
    values. Until this version the launcher handed its settings to the game at every start, over whatever the file
    held, so they are what the player had. `settings`: what settings.json held ({}: never used the launcher, the
    file's own values stay). Returns whether the file was written. A store that cannot be read raises
    StoreUnreadable: it is not migrated now, and nothing is written over it."""
    stored = read_ini(path)
    try:
        if int(stored.get(VERSION_KEY, '0')) >= STORE_VERSION:
            return False
    except ValueError:
        pass
    updates = from_launcher(settings)
    # The launcher only had the FPS counter's switch; its graph was the in-game menu's (show_fps_graph in this file).
    if updates.get('perf_display') == 'fps' and stored.get('show_fps_graph') == '1':
        updates['perf_display'] = 'full'
    updates[VERSION_KEY] = str(STORE_VERSION)
    write_ini(path, updates)
    return True


# ---------------------------------------------------------------------------------------------------------------
# The environment the game starts with.

def display_mode():
    """(width, height, refresh rate in Hz) of the main display, or None."""
    try:
        class DevMode(ctypes.Structure):
            _fields_ = [('name', ctypes.c_wchar * 32), ('spec', ctypes.c_ushort), ('driver', ctypes.c_ushort),
                        ('size', ctypes.c_ushort), ('extra', ctypes.c_ushort), ('fields', ctypes.c_ulong),
                        ('position', ctypes.c_long * 2), ('orientation', ctypes.c_ulong),
                        ('fixed', ctypes.c_ulong), ('color', ctypes.c_short * 5), ('form', ctypes.c_wchar * 32),
                        ('logpixels', ctypes.c_ushort), ('bits', ctypes.c_ulong), ('width', ctypes.c_ulong),
                        ('height', ctypes.c_ulong), ('flags', ctypes.c_ulong), ('frequency', ctypes.c_ulong),
                        ('rest', ctypes.c_ulong * 8)]
        mode = DevMode()
        mode.size = ctypes.sizeof(DevMode)
        if ctypes.windll.user32.EnumDisplaySettingsW(None, -1, ctypes.byref(mode)):
            return int(mode.width), int(mode.height), int(mode.frequency)
    except (AttributeError, OSError):
        pass
    return None


def display_modes():
    """The sizes (width, height) the main display has display modes for, or [] when they are not known."""
    sizes = set()
    try:
        class DevMode(ctypes.Structure):
            _fields_ = [('name', ctypes.c_wchar * 32), ('spec', ctypes.c_ushort), ('driver', ctypes.c_ushort),
                        ('size', ctypes.c_ushort), ('extra', ctypes.c_ushort), ('fields', ctypes.c_ulong),
                        ('position', ctypes.c_long * 2), ('orientation', ctypes.c_ulong),
                        ('fixed', ctypes.c_ulong), ('color', ctypes.c_short * 5), ('form', ctypes.c_wchar * 32),
                        ('logpixels', ctypes.c_ushort), ('bits', ctypes.c_ulong), ('width', ctypes.c_ulong),
                        ('height', ctypes.c_ulong), ('flags', ctypes.c_ulong), ('frequency', ctypes.c_ulong),
                        ('rest', ctypes.c_ulong * 8)]
        mode = DevMode()
        mode.size = ctypes.sizeof(DevMode)
        index = 0
        while index < 4096 and ctypes.windll.user32.EnumDisplaySettingsW(None, index, ctypes.byref(mode)):
            if mode.bits >= 24:
                sizes.add((int(mode.width), int(mode.height)))
            index += 1
    except (AttributeError, OSError):
        return []
    return sorted(sizes)


def parse_size(text):
    """'WxH' -> (W, H), or None."""
    try:
        width, height = (int(v) for v in str(text).split('x'))
    except ValueError:
        return None
    return (width, height) if width > 0 and height > 0 else None


def fullscreen_size(choice, desktop):
    """The fullscreen output size for a Fullscreen resolution and the desktop (width, height): the choice when it
    fits the desktop (each axis, at least 640 x 360), else the desktop. The game's rule (gpu/shim/bbport_sizes.h
    bb_fullscreen_size)."""
    size = parse_size(choice) if choice and choice != 'desktop' else None
    if size and 640 <= size[0] <= desktop[0] and 360 <= size[1] <= desktop[1]:
        return size
    return tuple(desktop[:2])


def fullscreen_resolutions(modes=None, desktop=None):
    """The Fullscreen resolution values to offer on this PC: Desktop, then each listed size that fits within the
    desktop (both axes; the desktop's own size too), smallest to largest (by width, then height). No
    display-mode filter: fullscreen is borderless and the presenter scales the frame, the monitor never changes mode
    (modes: accepted for older callers, not used). Desktop not known: every listed size."""
    if desktop is None:
        mode = display_mode()
        desktop = tuple(mode[:2]) if mode else None
    sizes = []
    for value, name in FULLSCREEN_RESOLUTIONS[1:]:
        size = parse_size(value)
        if desktop and (size[0] > desktop[0] or size[1] > desktop[1]):
            continue
        sizes.append((value, name, size))
    sizes.sort(key=lambda x: x[2])
    return [FULLSCREEN_RESOLUTIONS[0]] + [(value, name) for value, name, _size in sizes]


def output_size(values):
    """The size the frame is made at: in fullscreen the screen (or the Fullscreen resolution below it), else the
    window."""
    mode = display_mode() if values.get('fullscreen') == '1' else None
    if mode:
        return fullscreen_size(values.get('fullscreen_resolution'), mode)
    try:
        width, height = (int(v) for v in str(values.get('window_size') or '1920x1080').split('x'))
        return width, height
    except ValueError:
        return 1920, 1080


# Cards up to 6 GB count as small: at 2560 x 1440 a 4 GB card went past its memory budget and the
# game fell to about half speed now and then (2026-10-26); 1920 x 1080 fit.
SMALL_CARD_MIB = 7168


def detect_vram(port_dir):
    """The largest device-local heap of the card the game uses, in MiB (0: unknown or integrated)."""
    exe = Path(port_dir) / 'bin' / 'bb-gpu-capabilities.exe'
    if not exe.is_file():
        exe = Path(port_dir) / 'out' / 'bb-gpu-capabilities.exe'
    try:
        result = subprocess.run([str(exe), '--live-resolution'], capture_output=True, text=True, timeout=30,
                                creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    except (OSError, subprocess.TimeoutExpired):
        return 0
    for line in result.stderr.splitlines():
        match = re.match(r'GPU: .+, (discrete|integrated or other), (\d+) MiB', line)
        if match:
            return int(match.group(2)) if match.group(1) == 'discrete' else 0
    return 0


def render_height_align():
    """The rows the render height is a multiple of (bb_render_height_align): BB_RENDER_HEIGHT_ALIGN, else 4."""
    value = os.environ.get('BB_RENDER_HEIGHT_ALIGN', '')
    return int(value) if value in ('2', '4', '8', '16', '32') else 4


def render_sizes(choice, output, small_card):
    """('WxH', 'WxH'): the render size (BB_RENDER_RES) and the output size it is upscaled to (BB_OUTPUT_RES), or
    None for the game's own 1920 x 1080. choice: the Render resolution; output: (width, height) the frame is shown
    at; small_card: a callable, asked only for Automatic."""
    choice = str(choice or '1080')
    if choice == 'auto':
        # Automatic: native, but the game's own 1920 x 1080 on a small card.
        if small_card():
            return None
        choice = 'native'
    limit = RENDER_PIXELS_MAX_BIG if choice in RENDER_4K or choice in RENDER_4K_UPSCALED else RENDER_PIXELS_MAX
    out_w, out_h = output
    if choice in RENDER_4K:
        # Drawn at that size and output at it too: the presenter scales the frame to the window
        # (above the window's size, supersampling). Exactly the sizes tested (2160 is not a
        # multiple of 32, but its bloom chain was fine).
        return choice, choice
    if choice in RENDER_4K_UPSCALED:
        out_w, out_h = (3840, 1600) if out_w / max(1, out_h) > 2.0 else (3840, 2160)
        scale = RENDER_4K_UPSCALED[choice]
        width, height = out_w / scale, out_h / scale
    elif choice in SUPERSAMPLED:
        screen_w, screen_h = out_w, out_h
        factor = min(1.5, (SUPERSAMPLED_PIXELS_MAX / (screen_w * screen_h)) ** 0.5)
        # The screen's shape kept exactly (1080p: 2880 x 1620; a rounder height letterboxed it by a few rows).
        out_w, out_h = int(screen_w * factor) // 8 * 8, int(round(screen_h * factor / 2)) * 2
        width, height = screen_w * SUPERSAMPLED[choice], screen_h * SUPERSAMPLED[choice]
    elif choice in RENDER_SCALES:
        scale = RENDER_SCALES[choice]
        width, height = out_w / scale, out_h / scale
    else:
        try:
            width, height = (int(v) for v in choice.split('x'))  # an older fixed size
        except ValueError:
            return None
    if width * height > limit:
        shrink = (limit / (width * height)) ** 0.5
        width, height = width * shrink, height * shrink
    # The game's rule (gpu/shim/bbport_sizes.h bb_game_size): the width a multiple of 16 (the game asserts it), the
    # height a multiple of 4 (its quarter-size targets), both rounded down, so Native keeps every common size
    # exactly (1280 x 720, 1600 x 900, 2560 x 1080, ...); a scaled size near 1080 is the game's own 1080.
    # BB_RENDER_HEIGHT_ALIGN=32: the rule before 2026-11-27 (the nearest multiple of 32, from a bloom glint that
    # turned out to be an fp16 overflow, aef8b06; 720 became 704).
    align = render_height_align()
    if align == 32:
        height = 1080 if abs(height - 1080) < 16 else max(32, int(round(height / 32)) * 32)
    elif choice != 'native' and abs(height - 1080) < 16:
        height = 1080
    else:
        height = max(align, int(height) // align * align)
    width = int(width) // 16 * 16
    if width < 640 or height < 360 or (width, height, out_w, out_h) == (1920, 1080, 1920, 1080):
        return None
    return f'{width}x{height}', f'{out_w}x{out_h}'


def frame_cap(values):
    """What the Frame rate limit means for the game's own frames, or 0 for no limit. The port's limit counts
    the game's own frames and lets them through as soon as they are ready, apart from the vblank: the
    option counts the frames shown, generated ones included, and only ever lowers the rate. The game works
    this out itself (gpu/shim/bbport_live.cpp GameFrameLimit, the same rule), also when the limit or frame
    generation changes in the in-game menu: it is given the option as BB_FPS_LIMIT_SHOWN."""
    try:
        limit = int(values.get('fps_limit') or 0)
        rate = max(1, int(values.get('frame_rate') or 60))
    except ValueError:
        return 0
    if limit <= 0:
        return 0
    multiplier = 1
    if str(values.get('frame_gen') or 'off') != 'off':
        try:
            multiplier = max(1, int(values.get('frame_gen_multiplier') or 2))
        except ValueError:
            multiplier = 2
    cap = max(1, round(limit / multiplier))
    return cap if cap < rate else 0


# Windows primary language ids of the menu's languages (GetUserDefaultUILanguage & 0x3ff).
WINDOWS_UI_LANGUAGES = {0x0a: 'es', 0x16: 'pt', 0x0c: 'fr', 0x19: 'ru', 0x07: 'de', 0x10: 'it', 0x11: 'ja'}


def ui_language(value):
    """The menu language's code: the chosen one, or (Automatic) the Windows display language."""
    if value:
        return value
    try:
        return WINDOWS_UI_LANGUAGES.get(ctypes.windll.kernel32.GetUserDefaultUILanguage() & 0x3ff, 'en')
    except (AttributeError, OSError):
        return 'en'


def cheats(values):
    """BB_CHEATS: "u1:health,u2:devmode_quiet,..." for every game's cheats that are on."""
    names = []
    for game, _title in GAMES:
        names += [f'{game}:{env}' for name, env, _label in CHEATS[:2] if values.get(f'{game}_{name}') == '1']
        if values.get(f'{game}_devmode') == '1':
            # without its debug text: devmode_quiet (the same flags, the text block skipped)
            names.append(f'{game}:devmode' + ('' if values.get(f'{game}_devmode_text', '1') == '1' else '_quiet'))
        names += [f'{game}:{env}' for name, env, _label in CHEATS[2:] if values.get(f'{game}_{name}') == '1']
    return ','.join(names)


def derived(values, port_dir, vram_mib=None):
    """The BB_* variables the options stand for: what the game reads at start. vram_mib: the graphics card's
    memory when the caller knows it (else asked from bb-gpu-capabilities, only for Render resolution Automatic)."""
    v = values
    on = lambda key: v.get(key) == '1'
    env = {
        'BB_LANGUAGE': v['language'],
        'BB_FULLSCREEN': v['fullscreen'],
        # The game stands still while its window is minimized or out of focus and opens its pause menu on return.
        'BB_PAUSE_ON_FOCUS_LOST': v['pause_in_background'],
        # The game stands still while the in-game menu is open (on unless 0).
        'BB_PAUSE_IN_MENU': v['pause_in_menu'],
        # L3 + R3 opens and closes the in-game menu (on unless 0).
        'BB_MENU_PAD_COMBO': v['menu_pad_combo'],
        'BB_PRESENT_MODE': v['present_mode'],
        'BB_VBLANK_HZ': v['frame_rate'],
        'BB_WINDOW_SIZE': v['window_size'],
        'BB_ULTRAWIDE': v['ultrawide'],
        'BB_FOV': v['fov'],
        'BB_DOF': v['depth_of_field'],
        'BB_ANISO': v['anisotropy'],
        'BB_FSR1': '1' if v['scaler'] == 'fsr1' else '0',
        'BB_RCAS': '0' if v['sharpening'] == 'off' else '1',
        'BB_UPSCALER': v['upscaler'],
        'BB_FSR_SHARPNESS': v['sharpness'],
        'BB_CHARACTER_MOTION': v['character_motion'],
        'BB_FRAME_GEN': v['frame_gen'],
        'BB_FRAME_GEN_MULTIPLIER': v['frame_gen_multiplier'],
        'BB_LOW_LATENCY': v['low_latency'],
        'BB_BUTTON_PROMPTS': v['button_prompts'],
        'BB_XBOX_STYLE': v['xbox_style'],
        # The in-game menu (Insert) speaks the launcher's language.
        'BB_UI_LANGUAGE': ui_language(v['ui_language']),
        'BB_CHEATS': cheats(v),
    }
    # Fullscreen's output size below the desktop's (the game scales it to the screen; gpu/shim/bbport_sizes.h).
    if v['fullscreen_resolution'] != 'desktop':
        env['BB_FULLSCREEN_RES'] = v['fullscreen_resolution']
    if v['player_name'].strip():
        env['BB_USER_NAME'] = v['player_name'].strip()
    # The Frame rate limit as chosen (frames shown): the game derives its own frames' limit (frame_cap's rule).
    # BB_FPS_LIMIT, set from outside (tests), is the game's own frames as given and fixes the option.
    if v['fps_limit'] != '0':
        env['BB_FPS_LIMIT_SHOWN'] = v['fps_limit']
    env.update(FRAME_PACING_ENV.get(v['frame_pacing'], ()))

    def small_card():
        mib = detect_vram(port_dir) if vram_mib is None else vram_mib
        return 0 < mib < SMALL_CARD_MIB
    sizes = render_sizes(v['render_resolution'], output_size(v), small_card)
    if sizes:
        # The upscaling hooks (BB_OUTPUT_RES) work in all three games; they are also what runs the
        # anti-aliasing at native (without BB_OUTPUT_RES the older path only works at 1920x1080).
        env['BB_RENDER_RES'], env['BB_OUTPUT_RES'] = sizes
    # Sun shadows "High": 96 MiB more video memory, not on a small card (as Automatic render resolution judges it).
    if v['sun_shadows'] == 'high':
        if small_card():
            print('Sun shadows: High needs more video memory than this card has to spare; the game keeps its own')
        else:
            env['BB_SUN_SHADOWS'] = 'high'
    # Sun shadow edges: the sun shadow filter's width (the games' own needs no variable).
    # (a store from a test build may still say normal: dropped as too close to sharp, it counts as soft)
    if v['sun_shadow_edges'] in ('normal', 'soft'):
        env['BB_SUN_SHADOW_EDGES'] = 'soft'
    if not on('bloom'):
        env['BB_BLOOM'] = '0'
    # HDR10 output (the renderer falls back to SDR, and logs why, without an HDR10 display).
    if on('hdr'):
        env['BB_HDR'] = '1'
        env['BB_HDR_PEAK_NITS'] = v['hdr_peak_nits']
        env['BB_HDR_PAPER_WHITE'] = v['hdr_paper_white']
        env['BB_HDR_SCENE_MODE'] = v['hdr_scene_mode']
    for key, name in (('skip_intro', 'BB_SKIP_INTRO'), ('unlock_chapters', 'BB_UNLOCK_CHAPTERS'),
                      ('unlock_rewards', 'BB_UNLOCK_REWARDS'), ('skip_friends_notice', 'BB_OFFLINE_NPID'),
                      ('full_res_textures', 'BB_FULL_RES_TEXTURES'), ('hires_shadows', 'BB_HIRES_SHADOWS'),
                      # The controller also while another window is in front (runtime_pad.c).
                      ('pad_background', 'BB_PAD_BACKGROUND')):
        if on(key):
            env[name] = '1'
    if v['job_threads'] != 'auto':
        env['BB_JOB_SLEEP'] = '0' if v['job_threads'] == 'spin' else '1'
    if v['sharpening'] != 'off':
        env['BB_RCAS_ATTENUATION'] = v['sharpening']
    if v['dlss_model'] != 'default':
        env['BB_DLSS_PRESET'] = v['dlss_model']
    if v['speakers'] != 'auto':
        env['BB_SPEAKERS'] = v['speakers']
    # Developer mode also opens Naughty Dog's menus, which the games build but never open: F11 the Dev Menu,
    # F8 the Quick Menu (runtime_pad.c).
    if any(on(f'{game}_devmode') for game, _title in GAMES):
        env['BB_DEV_MENU'] = '1'
    if v['shader_preparation'] == 'background':
        env['BB_PREP_SCREEN'] = '0'
    elif v['shader_preparation'] == 'before' and v['preparation_speed'] == 'half':
        env['BB_SHIP_THREADS'] = str(max(1, (os.cpu_count() or 2) // 2))
    return env


def environment(base, values, port_dir, vram_mib=None):
    """(the game's environment, the keys of the options fixed from outside). base: the environment run.py was
    started with. A variable set there wins over the store's value, and its option counts as fixed: the in-game
    menu greys it out (BB_OPTIONS_FIXED) and names the variable."""
    env = dict(base)
    set_by_options = derived(values, port_dir, vram_mib)
    for name, value in set_by_options.items():
        env.setdefault(name, value)
    if values['shader_preparation'] == 'off' and base.get('BB_PREPARE_ONLY') != '1':
        # Shader preparation off: the game is not told its lists (the launcher passes them at every start; its
        # Prepare shaders button, BB_PREPARE_ONLY, prepares all the same).
        for name in PREPARATION_LISTS:
            env.pop(name, None)
    fixed = [option.key for option in OPTIONS if any(name in base for name in option.env)]
    env['BB_OPTIONS_FIXED'] = ','.join(fixed)
    return env, fixed
