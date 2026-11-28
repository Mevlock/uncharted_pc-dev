#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The cross-launcher roll-back matrix (launcher-cs brief, 12d): the new C# launcher's version switch and the old Python
launchers' switch and updater, back and forth, on throwaway installations made of fake packages. No game, no download,
no window: the packages' Uncharted.exe and UnchartedLauncher.exe are the tests' stand-in (launcher-cs/Tests/Stub), which
only records that it was started; the old launchers' code is the real one, taken from their release tags.

    python tests/test_launcher_rollback_matrix.py --root "E:\\uc_launcher_rollback_test" [--keep]

Steps, for an EU 1.00 and a US 1.02 layout (their saves folder and settings), with a path holding spaces:
  1  new -> 0.3.6.68 with the new launcher's switcher, then back with 0.3.6.68's own (Python) switcher
  2  0.3.6.68 -> new with 0.3.6.68's switcher (the new release kept as its backup) and with the updater
     (the old launcher's Update runs the new package's Uncharted.exe --install-update)
  3  new -> 0.3.6.55 with the new switcher, and back with 0.3.6.55's Update (the new package's installer)
  4  a new-launcher switch killed halfway (the process ended), undone by UnchartedLauncher.exe --repair
Each time: the installed release is the expected one and whole, the player's files (saves, shader cache, settings,
input.ini, the FSR 4 download, portable settings) are byte for byte as before, the right launcher was started, and no
switch journal is left. Needs launcher-cs/out/win/UnchartedLauncher.exe and launcher-cs/out/stub/Uncharted.exe
(launcher-cs/Tests/run.ps1 builds both)."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent
LAUNCHER = ROOT / 'launcher-cs' / 'out' / 'win' / 'UnchartedLauncher.exe'
STUB = ROOT / 'launcher-cs' / 'out' / 'stub' / 'Uncharted.exe'
NO_WINDOW = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
LAYOUTS = {'EU 1.00': 'CUSA02343', 'US 1.02': 'CUSA02320'}
FAILED = []


def whole_release(folder):
    """A whole release kept in folder (the launcher's whole_release)."""
    return (folder / 'Uncharted.exe').is_file() and (folder / '_internal').is_dir() and (folder / 'bin').is_dir()


def check(ok, what):
    print(('ok   ' if ok else 'FAIL ') + what)
    if not ok:
        FAILED.append(what)


def tree(folder, only=None):
    """{relative path: sha1} of the files under folder (only: the top-level names to include)."""
    out = {}
    folder = Path(folder)
    if not folder.is_dir():
        return out
    for p in sorted(folder.rglob('*')):
        rel = p.relative_to(folder).as_posix()
        if p.is_file() and (only is None or rel.split('/')[0] in only):
            out[rel] = hashlib.sha1(p.read_bytes()).hexdigest()
    return out


PLAYER = ('user', 'bbport.ini', 'input.ini', 'launcher_settings.json', 'fsr4_shaders', 'art', 'out')


def make_package(folder, version, new_launcher=False, release_file=True):
    """A fake Windows package of `version` (packaging/windows/package.sh's top level)."""
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    shutil.copy2(STUB, folder / 'Uncharted.exe')
    shutil.copy2(STUB, folder / 'Play Uncharted.exe')
    if new_launcher:
        shutil.copy2(STUB, folder / 'UnchartedLauncher.exe')
    for sub in ('_internal', 'bin', 'launcher', 'scripts', 'shaders', 'notes', 'licenses'):
        (folder / sub).mkdir(exist_ok=True)
        (folder / sub / f'{sub}.txt').write_text(f'{sub} {version}')
    for name in ('run.py', 'LICENSE', 'README.txt'):
        (folder / name).write_text(f'{name} {version}')
    (folder / 'commit.txt').write_text(version)
    if release_file:
        (folder / 'release.txt').write_text(f'v{version}\n')
    return folder


def add_player_files(install, title):
    saves = install / 'user' / 'savedata' / '1' / title / 'SAVEDATA030'
    saves.mkdir(parents=True)
    (saves / 'USR-DATA').write_bytes(os.urandom(4096))
    (saves.parent / 'SAVEDATA030.sce_sys').mkdir()
    (saves.parent / 'SAVEDATA030.sce_sys' / 'param.bin').write_bytes(os.urandom(512))
    (install / 'user' / 'cache' / f'{title}-1').mkdir(parents=True)
    (install / 'user' / 'cache' / f'{title}-1' / 'shaders.pack').write_bytes(os.urandom(8192))
    (install / 'user' / 'last_run.log').write_text('Port: Uncharted\n')
    (install / 'bbport.ini').write_text('settings_version=2\nfov=110\nupscaler=dlss\n')
    (install / 'input.ini').write_text('# Uncharted controls\nmouse_look=1\n')
    (install / 'launcher_settings.json').write_text('{"game_dir": "D:\\\\games\\\\%s", "start": "u3"}\n' % title)
    (install / 'fsr4_shaders').mkdir()
    (install / 'fsr4_shaders' / 'rcas.spv').write_bytes(os.urandom(256))


def run(args, cwd=None, timeout=120):
    return subprocess.run([str(a) for a in args], cwd=cwd, capture_output=True, text=True, errors='replace',
                          timeout=timeout, creationflags=NO_WINDOW)


def cs_switch(install, source, version):
    """The new launcher's Change version: a copy of the launcher outside the installation runs the switch."""
    helper = Path(tempfile.mkdtemp(prefix='uc-switcher-'))
    shutil.copy2(LAUNCHER, helper / 'UnchartedLauncher.exe')
    done = run([helper / 'UnchartedLauncher.exe', '--switch-version', install, source, version, 0], cwd=helper)
    shutil.rmtree(helper, ignore_errors=True)
    return done.returncode


OLD_CODE = {}


def old_code(tag, work):
    """The Python launcher and scripts of a release tag, unpacked once (the real old code)."""
    if tag not in OLD_CODE:
        folder = Path(work) / f'code {tag}'
        folder.mkdir(parents=True, exist_ok=True)
        archive = subprocess.run(['git', '-C', str(ROOT), 'archive', '--format=tar', tag, 'launcher', 'scripts'],
                                 capture_output=True, creationflags=NO_WINDOW, check=True).stdout
        import io
        import tarfile
        with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
            tar.extractall(folder, filter='data')
        OLD_CODE[tag] = folder
    return OLD_CODE[tag]


PY_SWITCH = r'''
import sys, ctypes
sys.path[:0] = [sys.argv[1] + '/launcher', sys.argv[1] + '/scripts']
import uncharted_launcher as L
L.ctypes.windll.user32.MessageBoxW = lambda *a: print('MESSAGE', a[1])
sys.exit(L.switch_version(sys.argv[2], sys.argv[3], sys.argv[4], 0))
'''

PY_INSTALL = r'''
import sys
sys.path[:0] = [sys.argv[1] + '/launcher', sys.argv[1] + '/scripts']
import uncharted_launcher as L
sys.exit(L.install_update(sys.argv[2], 0))
'''


def py_switch(tag, work, install, source, version):
    """An old release's own Change version (its switch_version, the Python code of that tag)."""
    done = run([sys.executable, '-c', PY_SWITCH, old_code(tag, work), install, source, version])
    if done.returncode:
        print(done.stdout[-600:], done.stderr[-600:])
    return done.returncode


def py_update(new_package, install):
    """An old launcher's Update: the NEW package's own installer (Uncharted.exe --install-update, here its Python code
    in the package's launcher/ folder) copies the new release over the installation."""
    for sub in ('launcher', 'scripts'):
        shutil.copytree(ROOT / sub, new_package / sub, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns('__pycache__', '*.ico', '*.png', 'covers', 'fonts'))
    done = run([sys.executable, '-c', PY_INSTALL, new_package, install])
    if done.returncode:
        print(done.stdout[-600:], done.stderr[-600:])
    return done.returncode


PY_HANDOVER = r'''
import sys
sys.path[:0] = [sys.argv[1] + '/launcher', sys.argv[1] + '/scripts']
import uncharted_launcher as L
print('HANDOVER', L.hand_over_to_new_launcher(sys.argv[2:]))
'''


def handover(install, what):
    """The new package's Python Uncharted.exe, opened after an older launcher's switch or update: it hands over to
    UnchartedLauncher.exe; --python-launcher and UNCHARTED_PYTHON_LAUNCHER=1 keep it."""
    install = Path(install)
    for sub in ('launcher', 'scripts'):   # (the new package's own code, as its frozen Uncharted.exe carries it)
        shutil.copytree(ROOT / sub, install / sub, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns('__pycache__', '*.ico', '*.png', 'covers', 'fonts'))
    env = dict(os.environ, UNCHARTED_TEST_HANDOVER='1')
    env.pop('UNCHARTED_PYTHON_LAUNCHER', None)
    def call(extra, more_env=None):
        e = dict(env, **(more_env or {}))
        return subprocess.run([sys.executable, '-c', PY_HANDOVER, str(install), *extra], capture_output=True, text=True,
                              env=e, creationflags=NO_WINDOW).stdout
    check('HANDOVER True' in call([]), f'{what}: the Python launcher hands over')
    got = started(install)
    check(got == 'UnchartedLauncher.exe', f'{what}: UnchartedLauncher.exe started (got {got})')
    check('HANDOVER False' in call(['--python-launcher']), f'{what}: --python-launcher keeps the Python launcher')
    check('HANDOVER False' in call([], {'UNCHARTED_PYTHON_LAUNCHER': '1'}), f'{what}: UNCHARTED_PYTHON_LAUNCHER=1 keeps it')


def started(install, timeout=10):
    """Which launcher the switch or the update started in the installation (the stand-in's record), or None."""
    calls = Path(install) / 'stub-calls.txt'
    for _ in range(timeout * 10):
        if calls.is_file() and calls.read_text().strip():
            text = calls.read_text().strip().splitlines()[-1]
            calls.unlink()
            return text.rsplit(' as ', 1)[-1]
        time.sleep(0.1)
    return None


def expect(install, version, launcher, player, what):
    install = Path(install)
    check((install / 'commit.txt').read_text() == version, f'{what}: {version} installed')
    check((install / 'Uncharted.exe').is_file() and (install / '_internal').is_dir() and (install / 'bin').is_dir(),
          f'{what}: the installation is whole')
    check(tree(install, PLAYER) == player, f"{what}: the player's files are as before")
    check(not (install / 'versions' / '.switch-journal.json').exists(), f'{what}: no switch journal left')
    got = started(install)
    check(got == launcher, f'{what}: {launcher} started (got {got})')


def scenario(base, work, layout, title):
    print(f'---- {layout} in {base}')
    new_v, old68, old55 = '0.4.0', '0.3.6.68', '0.3.6.55'
    # 1: new -> .68 (new switcher) and back (.68's switcher)
    install = Path(base) / f'{layout} port with spaces'
    make_package(install, new_v, new_launcher=True)
    add_player_files(install, title)
    player = tree(install, PLAYER)
    dl68 = make_package(Path(work) / f'download {layout} 68' / 'uncharted-windows', old68)
    check(cs_switch(install, dl68, new_v) == 0, '1 new -> .68 (new switcher): result')
    expect(install, old68, 'Uncharted.exe', player, '1 new -> .68')
    check(not (install / 'UnchartedLauncher.exe').exists(), '1 new -> .68: the new launcher left with its release')
    check((install / 'versions' / new_v / 'UnchartedLauncher.exe').is_file(), '1 new -> .68: kept in versions/0.4.0')
    check(py_switch('v0.3.6.68', work, install, install / 'versions' / new_v, old68) == 0, '1 .68 -> new (.68 switcher): result')
    expect(install, new_v, 'Uncharted.exe', player, '1 .68 -> new (.68 switcher)')   # (.68's switcher starts Uncharted.exe)
    handover(install, '1 .68 -> new')
    check((install / 'UnchartedLauncher.exe').is_file(), '1 .68 -> new: the new launcher is back')
    check([p.name for p in (install / 'versions').iterdir()] == [old68], '1: one backup kept (0.3.6.68)')
    shutil.rmtree(install)

    # 2: .68 -> new with .68's switcher (a download of the new release) and with the updater
    install = Path(base) / f'{layout} port 68 with spaces'
    make_package(install, old68)
    add_player_files(install, title)
    player = tree(install, PLAYER)
    dl_new = make_package(Path(work) / f'download {layout} new' / 'uncharted-windows', new_v, new_launcher=True)
    check(py_switch('v0.3.6.68', work, install, dl_new, old68) == 0, '2 .68 -> new (.68 switcher): result')
    expect(install, new_v, 'Uncharted.exe', player, '2 .68 -> new (.68 switcher)')
    check(cs_switch(install, install / 'versions' / old68, new_v) == 0, '2 new -> .68 (new switcher, Back to): result')
    expect(install, old68, 'Uncharted.exe', player, '2 back to .68')
    check(not (install / 'UnchartedLauncher.exe').exists(), '2 back to .68: no new launcher left behind')
    pkg = make_package(Path(work) / f'update {layout}' / 'uncharted-windows', new_v, new_launcher=True)
    check(py_update(pkg, install) == 0, '2 .68 -> new (updater): result')
    expect(install, new_v, 'Uncharted.exe', player, '2 .68 -> new (updater)')
    check(whole_release(install / 'versions' / old68), '2 updater: the replaced .68 is kept as the backup')
    handover(install, '2 .68 -> new (updater)')
    check((install / 'UnchartedLauncher.exe').is_file(), '2 updater: the new launcher is installed')
    shutil.rmtree(install)

    # 3: new -> .55 (no release.txt, no switcher of its own) and back with its Update
    install = Path(base) / f'{layout} port 55 with spaces'
    make_package(install, new_v, new_launcher=True)
    add_player_files(install, title)
    player = tree(install, PLAYER)
    dl55 = make_package(Path(work) / f'download {layout} 55' / 'uncharted-windows', old55, release_file=False)
    check(cs_switch(install, dl55, new_v) == 0, '3 new -> .55 (new switcher): result')
    expect(install, old55, 'Uncharted.exe', player, '3 new -> .55')
    check(not (install / 'release.txt').exists(), '3 new -> .55: no release marker left from the new release')
    pkg = make_package(Path(work) / f'update55 {layout}' / 'uncharted-windows', new_v, new_launcher=True)
    check(py_update(pkg, install) == 0, '3 .55 -> new (its Update): result')
    expect(install, new_v, 'Uncharted.exe', player, '3 .55 -> new (updater)')
    # (the updater installs as a switch does: the release it replaced is the backup, 'previous' for one without
    # release.txt, and the older backup of the release now installed goes)
    check(whole_release(install / 'versions' / 'previous'), '3: the replaced .55 is kept as the backup for a Back to')
    shutil.rmtree(install)

    # 4: a new-launcher switch killed halfway, then --repair (the launcher does the same at its start)
    install = Path(base) / f'{layout} port killed with spaces'
    make_package(install, new_v, new_launcher=True)
    for n in range(400):   # (many entries: the switch takes long enough to be stopped in the middle)
        (install / 'shaders' / f'extra{n}').mkdir()
        (install / f'extra{n}.dll').write_text(str(n))
    add_player_files(install, title)
    before = tree(install)
    dl = make_package(Path(work) / f'download {layout} kill' / 'uncharted-windows', old68)
    source_before = tree(dl)
    helper = Path(tempfile.mkdtemp(prefix='uc-switcher-'))
    shutil.copy2(LAUNCHER, helper / 'UnchartedLauncher.exe')
    journal = install / 'versions' / '.switch-journal.json'
    proc = subprocess.Popen([str(helper / 'UnchartedLauncher.exe'), '--switch-version', str(install), str(dl), new_v, '0'],
                            cwd=helper, creationflags=NO_WINDOW)
    for _ in range(2000):
        if journal.exists() and (install / 'versions' / new_v).is_dir() and any((install / 'versions' / new_v).iterdir()):
            break
        time.sleep(0.002)
    proc.kill()
    proc.wait()
    shutil.rmtree(helper, ignore_errors=True)
    stopped = journal.exists()
    check(stopped, '4: the switch was stopped halfway (journal left)')
    launcher = install / 'UnchartedLauncher.exe'
    if not launcher.exists():
        launcher = install / 'versions' / new_v / 'UnchartedLauncher.exe'
    repair = run([LAUNCHER, '--repair', install])   # (the published launcher stands in for the one in the installation)
    check(repair.returncode == 0, f'4: --repair: {repair.stdout.strip()}')
    after = tree(install)
    check({k: v for k, v in after.items() if not k.startswith('versions/')} == before, '4: the installation is as before')
    check(tree(dl) == source_before or tree(dl) == {}, '4: the download is whole again (or was not touched)')
    check(not journal.exists(), '4: no journal left')
    shutil.rmtree(install)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--root', required=True, help='a folder on another drive than C: (made if missing)')
    parser.add_argument('--keep', action='store_true')
    args = parser.parse_args()
    for exe in (LAUNCHER, STUB):
        if not exe.is_file():
            print(f'{exe} missing: run launcher-cs/Tests/run.ps1 first')
            return 2
    root = Path(args.root)
    made_root = not root.exists()
    root.mkdir(parents=True, exist_ok=True)
    base = Path(tempfile.mkdtemp(prefix='rollback ', dir=root))   # (only this folder is removed at the end)
    work = Path(tempfile.mkdtemp(prefix='uc-rollback-work-'))       # on C: (the temp folder): downloads cross drives
    try:
        for layout, title in LAYOUTS.items():
            scenario(base, work, layout, title)
    finally:
        if not args.keep:
            shutil.rmtree(base, ignore_errors=True)
            shutil.rmtree(work, ignore_errors=True)
            if made_root:
                try:
                    root.rmdir()
                except OSError:
                    pass
    print(f'{len(FAILED)} failed' if FAILED else 'all passed')
    return 1 if FAILED else 0


if __name__ == '__main__':
    sys.exit(main())
