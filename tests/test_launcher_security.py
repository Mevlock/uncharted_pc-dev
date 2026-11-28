"""The security and privacy review's checks (2026-11-27b) for the Python side: the user name and home folder out of what
players post (scripts/privacy.py, run.py's output, the launcher's log header), the shortcut without a script, folder
names from game files, trophy packs, the download checks. The same cases as launcher-cs/Tests/Security.cs where both
launchers have the code. No window, no download, no game."""
import importlib.util
import io
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from paths import ROOT
import privacy

SPEC = importlib.util.spec_from_file_location('uncharted_launcher_security', ROOT / 'launcher' / 'uncharted_launcher.py')
LAUNCHER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(LAUNCHER)

BOB = privacy.Privacy([r'C:\Users\Bob Smith', r'C:\Users\BOBSMI~1'], 'bob', 'BOBS-PC', '%USERPROFILE%')


class PrivacyTests(unittest.TestCase):
    def test_the_home_folder_in_every_form(self):
        self.assertEqual(BOB.anonymise(r'Port: Uncharted 0.3.6.68 in C:\Users\Bob Smith\Downloads\uncharted-windows, starting u1'),
                         r'Port: Uncharted 0.3.6.68 in %USERPROFILE%\Downloads\uncharted-windows, starting u1')
        self.assertEqual(BOB.anonymise('saves c:/users/bob smith/Documents/x'), 'saves %USERPROFILE%/Documents/x')
        self.assertEqual(BOB.anonymise(r'{"user_dir": "C:\\Users\\Bob Smith\\Saved Games"}'),
                         r'{"user_dir": "%USERPROFILE%\\Saved Games"}')
        self.assertEqual(BOB.anonymise(r'cache C:\Users\BOBSMI~1\AppData\Local\Temp'), r'cache %USERPROFILE%\AppData\Local\Temp')
        self.assertEqual(BOB.anonymise(r'in C:\Users\Bob Smith.'), r'in %USERPROFILE%.')
        # (another folder that starts the same is no home folder; the user name as a word in it still goes)
        self.assertEqual(BOB.anonymise(r'C:\Users\Bob Smithers\x'), r'C:\Users\<user> Smithers\x')

    def test_the_user_name_only_as_a_folder_name(self):
        self.assertEqual(BOB.anonymise(r'D:\bob\Games\Uncharted'), r'D:\<user>\Games\Uncharted')
        self.assertEqual(BOB.anonymise(r'\\BOBS-PC\share\Uncharted'), r'\\<pc>\share\Uncharted')
        text = "bob's game, D:/bobby/x, Runtime: UserService initialized (user 1 logged in)"
        self.assertEqual(BOB.anonymise(text), text)
        generic = privacy.Privacy([r'C:\Users\user'], 'user', 'PC', '%USERPROFILE%')
        self.assertEqual(generic.anonymise(r'C:\Users\user\x and D:\Uncharted\user\cache'),
                         r'%USERPROFILE%\x and D:\Uncharted\user\cache')
        self.assertEqual(privacy.Privacy(['C:\\'], None, None, '%USERPROFILE%').anonymise(r'C:\Games'), r'C:\Games')

    def test_bytes_that_are_no_utf8_stay(self):
        raw = b'\xff\xfe odd ' + os.path.expanduser('~').encode() + b'\\x\n'
        out = privacy.clean_bytes(raw)
        self.assertTrue(out.startswith(b'\xff\xfe odd '))
        self.assertNotIn(os.path.expanduser('~').encode().lower(), out.lower())

    def test_the_launchers_log_header(self):
        home = os.path.expanduser('~')
        header = LAUNCHER.log_header({'user_dir': str(Path(home) / 'Saved Games' / 'Uncharted'), 'start': 'u1'})
        self.assertNotIn(home.lower(), header.lower())
        self.assertIn(str(Path('%USERPROFILE%') / 'Saved Games' / 'Uncharted'), header)


@unittest.skipUnless(sys.platform == 'win32', 'run.py runs on Windows')
class RunOutputTests(unittest.TestCase):
    def test_run_py_cleans_what_the_game_and_the_scripts_print_into_a_pipe(self):
        home = os.path.expanduser('~')
        child = ("import sys; print(sys.argv[1] + '\\\\input.ini'); sys.stdout.flush(); "
                 "sys.stderr.write('Fault: in ' + sys.argv[1] + '\\n')")
        code = ("import sys, runpy; run = runpy.run_path(r'%s', run_name='not_main'); "
                "sys.exit(run['run_child']([sys.executable, '-c', %r, %r]))" % (ROOT / 'run.py', child, home))
        result = subprocess.run([sys.executable, '-c', code], capture_output=True, cwd=ROOT)
        out = result.stdout.decode('utf-8', 'replace')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn(home.lower(), out.lower())
        self.assertIn(r'%USERPROFILE%\input.ini', out)
        self.assertIn('Fault: in %USERPROFILE%', out)   # (stderr joined to stdout, as the launchers have them)


@unittest.skipUnless(sys.platform == 'win32', 'shortcuts are made on Windows')
class ShortcutTests(unittest.TestCase):
    def test_a_folder_name_that_would_be_code_in_a_script_is_only_a_name(self):
        with tempfile.TemporaryDirectory() as temp:
            name = f'uc_shortcut_ran_{os.getpid()}.txt'
            marker = Path.cwd() / name   # (where PowerShell would make it: a folder name holds no path)
            # PowerShell would run "$(...)" in a double-quoted string and end a single-quoted one at ’ (U+2019)
            odd = Path(temp) / f"Drake’s $(ni {name}) x';y `z"
            odd.mkdir()
            target = odd / 'Uncharted.exe'
            target.write_bytes(b'')
            link = Path(temp) / 'Uncharted.lnk'
            LAUNCHER.create_shortcut(link, target, '', odd, target)
            self.assertEqual(LAUNCHER.read_shortcut(link), (str(target), '', str(odd), str(target)))
            self.assertFalse(marker.exists())


class TitleIdTests(unittest.TestCase):
    def game(self, temp, name, title_id):
        from test_launcher_cs_env import sfo
        folder = Path(temp) / name
        (folder / 'sce_sys').mkdir(parents=True)
        (folder / 'eboot.bin').write_bytes(b'')
        if title_id is not None:
            (folder / 'sce_sys' / 'param.sfo').write_bytes(sfo({'TITLE': 'Uncharted', 'TITLE_ID': title_id,
                                                                'APP_VER': '01.02'}))
        return folder

    def test_only_a_real_title_id_names_folders(self):
        with tempfile.TemporaryDirectory() as temp:
            self.assertEqual(LAUNCHER.game_info(self.game(temp, 'real', 'CUSA02343'))['id'], 'CUSA02343')
            for n, bad in enumerate(['..\\..\\..\\Somewhere', 'C:\\Users\\X\\Documents', 'CUSA0234*', '../x',
                                     'cusa02343', 'CUSA023431']):
                self.assertEqual(LAUNCHER.game_info(self.game(temp, f'game {n}', bad))['id'], f'game_{n}', bad)
            self.assertEqual(LAUNCHER.folder_id('Game [EU] *?'), 'Game__EU____')
            self.assertEqual(LAUNCHER.game_info(self.game(temp, 'no sfo here', None))['id'], 'no_sfo_here')


class TrophyPackTests(unittest.TestCase):
    def test_a_broken_header_is_an_error_not_an_endless_loop(self):
        import struct
        import trophies
        with tempfile.TemporaryDirectory() as temp:
            for count, size in ((0xFFFFFFFF, 0), (0xFFFFFFFF, 64), (2, 51), (3, 64)):
                pack = Path(temp) / 'trophy01.trp'
                pack.write_bytes(struct.pack('>I', trophies.TRP_MAGIC).ljust(16, b'\0') + struct.pack('>II', count, size)
                                 + b'\0' * (0x60 - 24 + 2 * 64))
                with self.assertRaises(trophies.TrophyError, msg=f'{count} x {size}'):
                    trophies.read_trp(pack)
            # an entry past the file's end is left out, the pack still read
            entry = b'TROPCONF.ESFM'.ljust(32, b'\0') + struct.pack('>QQI', 0x1000, 16, 0) + b'\0' * 12
            pack.write_bytes(struct.pack('>I', trophies.TRP_MAGIC).ljust(16, b'\0') + struct.pack('>II', 1, 64)
                             + b'\0' * (0x60 - 24) + entry)
            self.assertEqual(trophies.read_trp(pack), {})


class SteamShortcutsTests(unittest.TestCase):
    def test_a_broken_file_is_never_written(self):
        import bbport_steam
        with tempfile.TemporaryDirectory() as temp:
            vdf = Path(temp) / 'shortcuts.vdf'
            for bad in (bytes([0]) + b's\0' + bytes([2]) + b'n\0\x01\x02', bytes([0]) + b's\0' + bytes([7]) + b'n\0\x01',
                        b'\0a\0' * 5000):
                vdf.write_bytes(bad)
                with self.assertRaises(ValueError):
                    bbport_steam.add_shortcut(vdf, 'Uncharted', r'C:\uc\Uncharted.exe', r'C:\uc', '', '--play')
                self.assertEqual(vdf.read_bytes(), bad)

    def test_other_entries_bytes_and_the_first_backup_stay(self):
        import bbport_steam
        with tempfile.TemporaryDirectory() as temp:
            vdf = Path(temp) / 'shortcuts.vdf'
            other = (b'\0shortcuts\0' + b'\x000\0' + b'\x01AppName\0C\xe9z\0' + b'\x01Exe\0"C:\\o.exe"\0' + b'\x08\x08\x08')
            vdf.write_bytes(other)
            bbport_steam.add_shortcut(vdf, 'Uncharted', r'C:\uc\Uncharted.exe', r'C:\uc', '', '--play')
            self.assertIn(b'C\xe9z\0', vdf.read_bytes())
            backup = Path(temp) / 'shortcuts.vdf.bak'
            self.assertEqual(backup.read_bytes(), other)
            bbport_steam.add_shortcut(vdf, 'Uncharted', r'C:\uc\Uncharted.exe', r'C:\uc', 'x', '--play')
            self.assertEqual(backup.read_bytes(), other)


class DownloadTests(unittest.TestCase):
    def test_only_the_releases_files_are_downloaded(self):
        self.assertEqual(LAUNCHER.RELEASE_DOWNLOADS, 'https://github.com/Mevlock/uncharted_pc-dev/releases/download/')
        for url in ('https://example/release.zip', 'http://github.com/Mevlock/uncharted_pc-dev/releases/download/v1/a.zip',
                    'https://github.com/someone/else/releases/download/v1/a.zip', 'file:///C:/x.zip'):
            with self.assertRaisesRegex(OSError, "not a file of the port's releases"):
                LAUNCHER.download_release(url, lambda _percent: None)

    def test_pages_open_only_over_https(self):
        from unittest.mock import patch
        opened = []
        with patch.object(LAUNCHER.webbrowser, 'open', opened.append):
            for url in ('https://github.com/x', 'file:///C:/Windows/notepad.exe', 'C:\\x.exe', 'javascript:alert(1)', None):
                LAUNCHER.open_page(url)
        self.assertEqual(opened, ['https://github.com/x'])

    def test_fsr4_files_must_be_the_published_ones(self):
        from unittest.mock import patch
        import fsr4_opt

        class Response:
            def __init__(self, data):
                self.data = data

            def __enter__(self):
                return self

            def __exit__(self, *_a):
                return False

            def read(self, size=-1):
                return self.data if size < 0 else self.data[:size]

        name = 'LICENSE-FSR4-v07.txt'
        with tempfile.TemporaryDirectory() as temp, \
                patch.object(fsr4_opt, 'files', lambda: [name]), \
                patch.object(fsr4_opt.urllib.request, 'urlopen', lambda *_a, **_k: Response(b'not the licence')):
            with self.assertRaisesRegex(ValueError, 'not the published file'):
                fsr4_opt.download(temp)
            self.assertFalse((Path(temp) / name).exists())
            with patch.object(fsr4_opt, 'MAX_FILE', 4):
                with self.assertRaisesRegex(ValueError, 'larger'):
                    fsr4_opt.download(temp)


if __name__ == '__main__':
    unittest.main()
