#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The C# launcher (launcher-cs) builds the same environment as the Python one.

For each settings file (hand-written edge cases and random combinations of every choice) the Python launcher's own
load_settings() + game_environment() run in a fresh Python, and UnchartedLauncher.exe --print-env runs on an identical
copy of the same folders; their environments (names compared without case, as Windows does), the input.ini each
writes, the settings.json each rewrites, the bbport.ini each migrates and the log header must match. Nothing outside a
temporary folder is written. (Adapted from tests/test_native_launcher_env.py on feature/native-launcher.)

    python tests/test_launcher_cs_env.py [path\\to\\UnchartedLauncher.exe] [--cases N] [--seed S] [--game DIR]

--game DIR adds cases with a real game folder (read only: param.sfo and the executables' hashes)."""
import argparse
import json
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT / 'scripts'), str(ROOT / 'launcher')]

PY_SIDE = r'''
import ctypes, json, os, sys
try:
    ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))  # as the native window (per monitor v2)
except Exception:
    pass
sys.path[:0] = [sys.argv[1] + '/scripts', sys.argv[1] + '/launcher']
import uncharted_launcher as L
L.GPU_VRAM_MIB = int(sys.argv[3])
s = L.load_settings()
start = sys.argv[4]
if start:
    s['start'] = start
env = L.game_environment(s)
if sys.argv[5] == '1':
    env.pop('BB_SKIP_COLLECTION_MENU', None)
if sys.argv[6] == '1':
    env['BB_PREPARE_ONLY'] = '1'
    lists = L.shader_list(s['start'])
    if lists:
        env.setdefault('BB_VARIANT_SHIP', str(lists[0]))
try:
    ini = L.input_ini_path().read_text(encoding='utf-8')
except OSError:
    ini = ''
json.dump({'env': env, 'input_ini': ini, 'log_header': L.log_header(s)}, open(sys.argv[2], 'w', encoding='utf-8'))
'''


def sfo(values):
    """A param.sfo with these string values."""
    keys, data, entries = b'', b'', []
    for name, value in values.items():
        raw = value.encode('utf-8') + b'\0'
        size = (len(raw) + 3) // 4 * 4
        entries.append((len(keys), 0x0204, len(raw), size, len(data)))
        keys += name.encode() + b'\0'
        data += raw.ljust(size, b'\0')
    keys = keys.ljust((len(keys) + 3) // 4 * 4, b'\0')
    key_off = 20 + 16 * len(entries)
    out = struct.pack('<4sIIII', b'\0PSF', 0x101, key_off, key_off + len(keys), len(entries))
    for k, fmt, length, cap, off in entries:
        out += struct.pack('<HHIII', k, fmt, length, cap, off)
    return out + keys + data


def signed_exe(seed):
    """A small executable in the signed layout (two segments, one with data in the file)."""
    rnd = random.Random(seed)
    body = bytes(rnd.randrange(256) for _ in range(512))
    head = b'\x4f\x15\x3d\x1d' + b'\0' * 0x14 + struct.pack('<H', 2) + b'\0' * 6
    table = struct.pack('<QQQQ', 0x800, 0x80, 256, 256) + struct.pack('<QQQQ', 0, 0x180, 64, 64)
    return (head + table).ljust(0x80, b'\0') + body


def make_game(folder, title_id, version, games=('u1', 'u2', 'u3'), collection=True, signed=True):
    names = {'u1': 'eboot.bin', 'u2': 'big2-ps4_Shipping.elf', 'u3': 'big3-ps4_Shipping.elf'}
    (folder / 'sce_sys').mkdir(parents=True, exist_ok=True)
    (folder / 'sce_sys' / 'param.sfo').write_bytes(sfo({'TITLE': 'Uncharted\u2122: The Nathan Drake Collection',
                                                       'TITLE_ID': title_id, 'APP_VER': '01.00', 'VERSION': version}))
    for key in games:
        (folder / names[key]).write_bytes(signed_exe(key) if signed else b'plain ' + key.encode() * 50)
    if collection:
        (folder / 'u1data').mkdir(exist_ok=True)


CHOICES = {}


def load_choices():
    import uncharted_launcher as L
    CHOICES.update({
        'language': L.LANGUAGES, 'present_mode': L.PRESENT_MODES, 'frame_rate': L.FRAME_RATES, 'fps_limit': L.FPS_LIMITS,
        'frame_pacing': L.FRAME_PACING, 'job_threads': L.JOB_THREADS, 'window_size': L.WINDOW_SIZES,
        'render_resolution': L.RENDER_RESOLUTIONS, 'ultrawide': L.ULTRAWIDE, 'fov': L.FIELDS_OF_VIEW,
        'anisotropy': L.ANISOTROPY, 'sun_shadows': L.SUN_SHADOWS, 'sun_shadow_edges': L.SUN_SHADOW_EDGES, 'depth_of_field': L.DEPTH_OF_FIELD, 'scaler': L.SCALERS, 'sharpening': L.SHARPENING,
        'hdr': L.HDR_MODES, 'hdr_tone': L.HDR_TONE_MODES, 'hdr_peak_nits': L.HDR_PEAK_NITS,
        'hdr_paper_white': L.HDR_PAPER_WHITE, 'anti_aliasing': L.ANTI_ALIASING + [L.FSR411, L.XESS],
        'dlss_model': L.DLSS_MODELS, 'aa_sharpness': L.AA_SHARPNESS, 'frame_generation': L.FRAME_GENERATION,
        'frame_gen_multiplier': L.FRAME_GEN_MULTIPLIERS, 'low_latency': L.LOW_LATENCY, 'speakers': L.SPEAKERS,
        'button_prompts': L.BUTTON_PROMPTS, 'xbox_style': L.XBOX_STYLES,
        'ui_language': [(c, n) for c, n in __import__('uncharted_i18n').LANGUAGES],
        'shader_preparation': [('before', ''), ('background', ''), ('off', '')],
        'preparation_speed': [('all', ''), ('half', '')], 'start': [('u1', ''), ('u2', ''), ('u3', '')],
        'fullscreen_resolution': __import__('port_options').FULLSCREEN_RESOLUTIONS + [('junk', '')],
    })
    return L


def random_settings(rnd, L, games):
    s = {}
    for key, default in L.APP_DEFAULTS.items():
        if rnd.random() < 0.15:
            continue   # left out: the default
        if key in CHOICES:
            s[key] = rnd.choice(CHOICES[key])[0]
        elif isinstance(default, bool):
            s[key] = rnd.random() < 0.5
        elif key in ('mouse_sensitivity', 'mouse_aim_sensitivity', 'mouse_vertical', 'mouse_camera_vertical'):
            s[key] = rnd.choice(['0.05', '0.25', '1', '2.8', '3.333', '9.99', '12', 'abc', '', '1e1', ' 2 '])
        elif key in ('walk_speed', 'pad_vibration_strength'):
            s[key] = rnd.choice(['0', '45', '65', '65.9', '100', '150', 'x', ''])
        elif key == 'extra_env':
            s[key] = rnd.choice(['', 'BB_FOO=1', 'BB_FOV=150 BB_HDR=1  NOEQUALS', 'BB_VBLANK_HZ=90\tBB_X=a=b', 'PYTHONUTF8=0'])
        elif key == 'player_name':
            s[key] = rnd.choice(['', 'Nate', '  Drake  ', 'Ñandú ™'])
        elif key == 'key_bindings':
            s[key] = rnd.choice([{}, {'cross': 'Return', 'walk': 'X'}, {'ls_up': 'Up', 'up': 'W|Keypad 8'},
                                 {'rotate_cw': ''}, {'square': 'Left Ctrl'}])
        elif key == 'pad_bindings':
            s[key] = rnd.choice([{}, {'cross': 'b', 'circle': 'a'}, {'options': 'none'}])
        elif key in ('game_dir', 'game_dir_u1', 'game_dir_u2', 'game_dir_u3'):
            s[key] = rnd.choice(['', games['collection'], games['collection'] + '\\', games['own_u2'], '  ', games['missing']]) \
                if key == 'game_dir' else rnd.choice(['', '', games['own_u2'], games['own_u3'], games['unknown']])
        elif key == 'user_dir':
            s[key] = rnd.choice(['', games['saves'], games['saves'].replace('\\', '/') + '/'])
        elif key == 'art_crops':
            s[key] = rnd.choice([{}, {'u1': {'zoom': 1.5, 'x': 0.25, 'y': 1.0}}])
        elif isinstance(default, str):
            s[key] = default
    if rnd.random() < 0.2:
        s.pop('mouse_camera_vertical', None)   # older settings: the mouse migration
    return s


EDGE = [
    {},
    {'frame_rate': 120, 'fps_limit': 60, 'fov': 110, 'fullscreen': 1},             # numbers instead of strings
    {'frame_rate': '', 'fps_limit': 'x', 'frame_generation': 'dlss', 'frame_gen_multiplier': 'q'},
    {'fps_limit': '45', 'frame_generation': 'fsr3', 'frame_gen_multiplier': '2', 'frame_rate': '120'},
    {'fps_limit': '90', 'frame_generation': 'dlss', 'frame_gen_multiplier': '4', 'frame_rate': '240'},
    {'fps_limit': ' 30 ', 'frame_rate': '60'},
    {'render_resolution': '2560x1440', 'window_size': '3440x1440'},              # an older fixed size
    {'render_resolution': 'auto'}, {'render_resolution': 'native', 'window_size': '5120x1440'},
    {'render_resolution': 'ss-quality', 'window_size': '1920x1080'}, {'render_resolution': 'ss-performance', 'window_size': '2560x1080'},
    {'render_resolution': '4k-quality', 'window_size': '3440x1440'}, {'render_resolution': '4k-performance', 'window_size': '1600x900'},
    {'render_resolution': 'quality', 'window_size': 'bad'}, {'render_resolution': 'balanced', 'window_size': '1280x720'},
    {'render_resolution': 'performance', 'fullscreen': True}, {'render_resolution': 'native', 'fullscreen': True},
    {'render_resolution': '3840x1600'}, {'render_resolution': None}, {'window_size': '1x2x3', 'render_resolution': 'native'},
    {'hdr': 'on', 'hdr_tone': '7', 'hdr_peak_nits': '', 'hdr_paper_white': None},
    {'hdr': 'on', 'hdr_tone': '0'}, {'bloom': False, 'scaler': 'bilinear', 'sharpening': 'off'},
    {'sharpening': '', 'aa_sharpness': '', 'dlss_model': 'M', 'speakers': '8'},
    {'xbox_style': 'Bilal', 'button_prompts': '', 'job_threads': 'spin'}, {'job_threads': 'sleep'},
    {'u1_devmode': True, 'u1_devmode_text': False, 'u2_infinite_ammo': True, 'u3_onehit': True, 'u2_grenades': True},
    {'u3_devmode': True}, {'player_name': None}, {'player_name': 7},
    {'extra_env': 'BB_EXE=u3 BB_GAME_DIR=x BB_SKIP_COLLECTION_MENU=0 path=C:\\nowhere'},
    {'shader_preparation': 'background'}, {'shader_preparation': 'off'}, {'preparation_speed': 'half'},
    {'prep_unknown_versions': True, 'start': 'u2'}, {'mouse_sensitivity': '1.0'},   # migration: x2.8
    {'mouse_sensitivity': 'nan', 'mouse_aim_sensitivity': 'inf', 'walk_speed': 'nan', 'pad_vibration_strength': '-5'},
    {'ui_language': 'xx'}, {'ui_language': 'ja'}, {'ui_language': ''}, {'language': '8', 'pause_in_background': True},
    {'key_bindings': {'cross': 'R', 'square': 'T'}}, {'key_bindings': {'walk': 'Left Ctrl', 'l1': 'Left Ctrl'}},
    {'pad_background': True, 'skip_intro': True, 'unlock_chapters': True, 'unlock_rewards': True, 'skip_friends_notice': False},
]


def run_case(index, settings, exe, tmp, games, args, extra_files=None):
    """Both launchers on the same fresh folders; returns a list of differences."""
    results = {}
    for side in ('python', 'native'):  # (native = the C# launcher)
        appdata, data = tmp / 'appdata', tmp / 'data'
        for folder in (appdata, data):
            shutil.rmtree(folder, ignore_errors=True)
        (appdata / 'uncharted-launcher').mkdir(parents=True)
        data.mkdir(parents=True)
        portable = settings.pop('__portable__', False) if side == 'python' else results.get('__portable__', False)
        results['__portable__'] = portable
        target = data / 'launcher_settings.json' if portable else appdata / 'uncharted-launcher' / 'settings.json'
        target.write_text(json.dumps(settings, indent=2), encoding='utf-8')
        for name, text in (extra_files or {}).items():
            (data / name).write_text(text, encoding='utf-8')
        env = {k: v for k, v in os.environ.items() if not k.startswith('BB_')}
        env.update(APPDATA=str(appdata), BB_DATA_DIR=str(data), UNCHARTED_PORT_DIR=str(ROOT), UNCHARTED_TEST_ROOT=str(tmp / 'cs-data'), PYTHONUTF8='1')
        out = tmp / f'{side}.json'
        out.unlink(missing_ok=True)
        start, collection, prepare = args
        if side == 'python':
            command = [sys.executable, '-c', PY_SIDE, str(ROOT), str(out), str(games['vram']), start, collection, prepare]
        else:
            command = [str(exe), '--print-env', str(out), '--vram', str(games['vram'])]
            if start:
                command += ['--start', start]
            if collection == '1':
                command.append('--collection')
            if prepare == '1':
                command.append('--prepare')
        done = subprocess.run(command, env=env, capture_output=True, text=True, errors='replace', timeout=120,
                              creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))  # (no console window per case)
        if not out.is_file():
            return [f'{side} wrote nothing (exit {done.returncode}): {done.stderr.strip()[-800:]}']
        results[side] = json.loads(out.read_text(encoding='utf-8'))
        results[side + '_settings'] = target.read_text(encoding='utf-8') if target.is_file() else ''
        ini = data / 'bbport.ini'
        results[side + '_ini'] = ini.read_bytes() if ini.is_file() else b''
    problems = []
    py = {k.upper(): v for k, v in results['python']['env'].items() if not k.startswith('=')}
    na = {k.upper(): v for k, v in results['native']['env'].items() if not k.startswith('=')}
    for key in sorted(set(py) | set(na)):
        if py.get(key) != na.get(key):
            problems.append(f'{key}: python {py.get(key)!r} native {na.get(key)!r}')
    if results['python']['input_ini'] != results['native']['input_ini']:
        problems.append('input.ini differs:\n  python ' + repr(results['python']['input_ini'][:600]) +
                        '\n  native ' + repr(results['native']['input_ini'][:600]))
    if results['python']['log_header'] != results['native']['log_header']:
        problems.append(f"log header: python {results['python']['log_header']!r} native {results['native']['log_header']!r}")
    if results['python_ini'] != results['native_ini']:
        problems.append('bbport.ini differs:\n  python ' + repr(results['python_ini'][:400]) +
                        '\n  native ' + repr(results['native_ini'][:400]))
    if results['python_settings'] != results['native_settings']:
        a, b = json.loads(results['python_settings'] or '{}'), json.loads(results['native_settings'] or '{}')
        if a != b:
            problems.append('settings.json rewritten differently: ' +
                            ', '.join(sorted(k for k in set(a) | set(b) if a.get(k) != b.get(k)))[:400])
        elif results['python_settings'].strip() != results['native_settings'].strip():
            problems.append('settings.json: same values, different text')
    return problems


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('exe', nargs='?', default=str(ROOT / 'launcher-cs' / 'App' / 'bin' / 'Debug' / 'net10.0-windows' /
                                                      'UnchartedLauncher.exe'))
    parser.add_argument('--cases', type=int, default=150)
    parser.add_argument('--seed', type=int, default=1)
    parser.add_argument('--game', action='append', default=[], help='a real game folder (read only)')
    args = parser.parse_args()
    exe = Path(args.exe)
    if not exe.is_file():
        print(f'{exe} not found', file=sys.stderr)
        return 2
    L = load_choices()
    rnd = random.Random(args.seed)
    with tempfile.TemporaryDirectory(prefix='launcher-cs-env-') as tmp_name:
        tmp = Path(tmp_name)
        lib = tmp / 'library'
        games = {'collection': str(lib / 'CUSA02343'), 'own_u2': str(lib / 'U2 own'), 'own_u3': str(lib / 'U3'),
                 'unknown': str(lib / 'CUSA99999'), 'missing': str(lib / 'nowhere'), 'saves': str(tmp / 'saves dir'),
                 'vram': 0}
        make_game(Path(games['collection']), 'CUSA02343', '01.02')
        make_game(Path(games['own_u2']), 'CUSA07737', '01.00', games=('u1',), collection=False)   # U2 dumped alone: eboot.bin
        make_game(Path(games['own_u3']), 'CUSA07875', '01.01', games=('u3',), collection=False, signed=False)
        make_game(Path(games['unknown']), 'CUSA99999', '01.00')
        cases = []
        for s in EDGE:
            cases.append((dict(s, game_dir=games['collection']), ('', '0', '0'), None))
        cases.append(({'game_dir': games['collection'], '__portable__': True, 'fov': '120'}, ('', '0', '0'), None))
        header = "# Uncharted controls (written by the game's in-game menu, Controls page)\n"
        cases.append(({'game_dir': games['collection'], 'key_bindings': {'cross': 'E'}},
                      ('', '0', '0'), {'input.ini': header + 'mouse_look=0\nmouse_sensitivity=3.5\nkey.cross=Space\n'
                                       'key.circle=Q\nwalk_speed=80\nbogus\nkey.nothing=1\nmouse_invert_y=1\n'}))
        cases.append(({'game_dir': games['collection']}, ('u2', '0', '1'), None))
        cases.append(({'game_dir': games['collection']}, ('u1', '1', '0'), None))
        cases.append(({'game_dir': '', 'game_dir_u2': games['own_u2'], 'start': 'u2'}, ('', '0', '0'), None))
        cases.append(({'game_dir': games['unknown'], 'prep_unknown_versions': True}, ('u3', '0', '1'), None))
        for real in args.game:
            for start in ('u1', 'u2', 'u3'):
                cases.append(({'game_dir': real, 'start': start}, ('', '0', '0'), None))
                cases.append(({'game_dir': real, 'prep_unknown_versions': True, 'shader_preparation': 'background'},
                              (start, '0', '1'), None))
        for _ in range(args.cases):
            cases.append((random_settings(rnd, L, games), (rnd.choice(['', 'u1', 'u2', 'u3']), rnd.choice('01'),
                                                          rnd.choice('0001')), None))
        failed = 0
        vram_cycle = [0, 0, 4096, 8192, 16384]
        for index, (settings, run_args, extra) in enumerate(cases):
            games['vram'] = vram_cycle[index % len(vram_cycle)]
            problems = run_case(index, dict(settings), exe, tmp / 'work', games, run_args, extra)
            if problems:
                failed += 1
                print(f'case {index} {run_args} vram {games["vram"]}: {json.dumps(settings)[:300]}')
                for p in problems[:12]:
                    print('   ', p)
        print(f'{len(cases) - failed} of {len(cases)} cases match')
        return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
