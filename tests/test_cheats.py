"""Cheat toggles: launcher settings to the options store to the environment (port_options), and the per-game
filter in run.py."""
from paths import ROOT
import hashlib
import importlib.util
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest

import port_options


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, ROOT / path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


class CheatTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.input_dir = tempfile.TemporaryDirectory()
        os.environ['BB_INPUT_CONFIG'] = str(Path(cls.input_dir.name) / 'input.ini')
        sys.path.insert(0, str(ROOT / 'launcher'))
        cls.launcher = load('uncharted_launcher', 'launcher/uncharted_launcher.py')
        cls.runner = load('uncharted_run', 'run.py')

    @classmethod
    def tearDownClass(cls):
        os.environ.pop('BB_INPUT_CONFIG', None)
        cls.input_dir.cleanup()

    def settings(self, **on):
        return {**self.launcher.APP_DEFAULTS, **on}

    def environment(self, settings):
        """What the game gets for the launcher's settings: through the store's values (run.py)."""
        return port_options.derived({**port_options.defaults(), **port_options.from_launcher(settings)}, ROOT, 0)

    def test_all_six_default_to_off(self):
        keys = [k for k in self.launcher.APP_DEFAULTS if '_infinite_' in k]
        self.assertEqual(len(keys), 6)
        self.assertFalse(any(self.launcher.APP_DEFAULTS[k] for k in keys))
        self.assertEqual(self.environment(self.settings())['BB_CHEATS'], '')

    def test_environment_lists_enabled_cheats_by_game(self):
        env = self.environment(self.settings(u2_infinite_ammo=True, u1_infinite_health=True))
        self.assertEqual(env['BB_CHEATS'], 'u1:health,u2:ammo')

    def test_switch_cheats_default_off_and_reach_the_environment(self):
        keys = [f'{g}_{c}' for g, cs in self.launcher.SWITCH_CHEATS.items() for c in cs]
        self.assertEqual(sorted(keys), [f'{game}_{cheat}' for game in ('u1', 'u2', 'u3')
                                        for cheat in ('grenades', 'noreload', 'onehit')])
        self.assertFalse(any(self.launcher.APP_DEFAULTS[k] for k in keys))
        env = self.environment(self.settings(u2_noreload=True, u3_onehit=True))
        self.assertEqual(env['BB_CHEATS'], 'u2:noreload,u3:onehit')

    def test_rewards_reach_the_environment_only_when_on(self):
        self.assertNotIn('BB_UNLOCK_REWARDS', self.environment(self.settings()))
        self.assertFalse(self.launcher.APP_DEFAULTS['unlock_rewards'])
        self.assertEqual(self.environment(self.settings(unlock_rewards=True))['BB_UNLOCK_REWARDS'], '1')

    def test_run_keeps_only_the_running_games_cheats(self):
        cheats = 'u1:health,u2:ammo,u3:health,u3:ammo'
        self.assertEqual(self.runner.game_cheats(cheats, 'eboot.bin'), 'health')
        self.assertEqual(self.runner.game_cheats(cheats, 'big2-ps4_Shipping.elf'), 'ammo')
        self.assertEqual(self.runner.game_cheats(cheats, 'big3-ps4_Shipping.elf'), 'health,ammo')
        self.assertEqual(self.runner.game_cheats('', 'eboot.bin'), '')


def tiny_self(code):
    data = bytearray(0x1000 + 0x40)
    data[:4] = b'O='
    struct.pack_into('<H', data, 24, 1)
    struct.pack_into('<QQQQ', data, 32, 0x800, 0x200, 0x40, 0x40)
    struct.pack_into('<16sHHIQQQIHHHHHH', data, 64,
                     b'ELF	', 0xfe10, 62, 1, 0, 64, 0, 0, 64, 56, 1, 0, 0, 0)
    struct.pack_into('<IIQQQQQQ', data, 128, 1, 5, 0x1000, 0x100, 0, 0x40, 0x40, 0x1000)
    data[0x200:0x200 + len(code)] = code
    return bytes(data)


class CheatTableTests(unittest.TestCase):
    """scripts/cheats.py: the table of one executable's cheats for bb-probe --cheats (src/runtime_cheats.c)."""
    ORIGINAL, PATCHED, ADDRESS = '7535', 'eb35', 0x110

    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(ROOT / 'scripts'))
        cls.cheats = load('uncharted_cheats', 'scripts/cheats.py')

    def run_cheats(self, code, names='health', extra=None):
        """The table's lines for a stand-in executable with `code` at 0x100, or None when there is no table."""
        with tempfile.TemporaryDirectory() as directory:
            exe = Path(directory) / 'game.elf'
            exe.write_bytes(tiny_self(code))
            sha = self.cheats.code_hash(exe.read_bytes())
            table = {sha: {'health': (self.ADDRESS, self.ORIGINAL, self.PATCHED), **(extra or {})}}
            self.cheats.PATCHES, saved = table, self.cheats.PATCHES
            try:
                out = self.cheats.build(exe, directory, [n for n in names.split(',') if n])
            finally:
                self.cheats.PATCHES = saved
            self.assertEqual(out is not None, (Path(directory) / 'cheats.txt').exists())
            return [line for line in out.read_text().splitlines() if not line.startswith('#')] if out else None

    def code(self, at, data):
        code = bytearray(0x40)
        code[at - 0x100:at - 0x100 + len(data)] = data
        return bytes(code)

    def test_a_cheat_is_listed_with_both_forms_and_marked_on(self):
        lines = self.run_cheats(self.code(self.ADDRESS, bytes.fromhex(self.ORIGINAL)))
        self.assertEqual(lines, ['code health 110 7535 eb35', 'on health'])

    def test_a_cheat_that_is_off_is_still_listed(self):
        # (the running game can switch it on: the in-game menu)
        lines = self.run_cheats(self.code(self.ADDRESS, bytes.fromhex(self.ORIGINAL)), '')
        self.assertEqual(lines, ['code health 110 7535 eb35'])

    def test_jump_targets_come_with_the_bytes_found_there(self):
        code = bytearray(self.code(self.ADDRESS, bytes.fromhex(self.ORIGINAL)))
        code[0x30:0x38] = bytes.fromhex('1122334455667788')
        lines = self.run_cheats(bytes(code), '', {'health': (self.ADDRESS, self.ORIGINAL, self.PATCHED, 0x130)})
        self.assertEqual(lines, ['code health 110 7535 eb35 130:1122334455667788'])

    def test_unexpected_bytes_leave_the_cheat_out(self):
        self.assertEqual(self.run_cheats(self.code(self.ADDRESS, b't5')), [])

    def test_mismatched_cheat_does_not_drop_the_other(self):
        lines = self.run_cheats(self.code(self.ADDRESS, bytes.fromhex(self.ORIGINAL)), 'health,ammo',
                                {'ammo': (0x120, 'e800000000', '0f1f440000')})
        self.assertEqual(lines, ['code health 110 7535 eb35', 'on health'])

    def test_unknown_cheat_is_not_marked_on(self):
        code = self.code(self.ADDRESS, bytes.fromhex(self.ORIGINAL))
        self.assertEqual(self.run_cheats(code, 'ammo'), ['code health 110 7535 eb35'])

    def test_unknown_executable_has_no_table(self):
        with tempfile.TemporaryDirectory() as directory:
            exe = Path(directory) / 'game.elf'
            exe.write_bytes(tiny_self(bytes(0x40)))
            self.assertIsNone(self.cheats.build(exe, directory, ['health', 'ammo', 'rewards', 'noreload']))
            self.assertIsNone(self.cheats.build(exe, directory, []))
            self.assertFalse((Path(directory) / 'cheats.txt').exists())

    def test_stale_files_are_removed(self):
        with tempfile.TemporaryDirectory() as directory:
            for name in ('cheats.txt', 'cheats.bin'):   # (cheats.bin: the patch file of earlier releases)
                (Path(directory) / name).write_bytes(b'old')
            self.assertIsNone(self.cheats.build(Path(directory) / 'missing.elf', directory, []))
            self.assertFalse((Path(directory) / 'cheats.txt').exists())
            self.assertFalse((Path(directory) / 'cheats.bin').exists())

    def test_run_calls_the_imported_module_not_a_script_path(self):
        runner = load('uncharted_run', 'run.py')
        self.assertTrue(callable(runner.cheats.build))
        text = (ROOT / 'run.py').read_text(encoding='utf-8')
        self.assertNotIn("run_script('cheats", text)
        self.assertIn("'--cheats'", text)
        self.assertNotIn('BB_KEEP_BYTES', text)

    def test_real_table_is_consistent(self):
        for sha, table in self.cheats.PATCHES.items():
            spans = {}
            for name, (address, original, replacement, *_jumps) in table.items():
                self.assertIn(name, ('health', 'ammo', 'noreload', 'grenades'))
                self.assertEqual(len(bytes.fromhex(original)), len(bytes.fromhex(replacement)))
                self.assertNotEqual(original, replacement)
                # a call goes to ONE instruction (a thread is never between two nops when it comes back)
                self.assertNotIn('9090', replacement if original.startswith('e8') else '')
                # (Uncharted 1's ammo and noreload are one site: the same bytes)
                self.assertEqual(spans.setdefault((address, address + len(bytes.fromhex(original))),
                                                  (original, replacement)), (original, replacement))
            ordered = sorted(spans)
            self.assertTrue(all(a[1] <= b[0] for a, b in zip(ordered, ordered[1:])), sha)
        self.assertEqual(len(self.cheats.PATCHES), 6)
        self.assertEqual(set(self.cheats.BOOT), set(self.cheats.PATCHES))

    def test_detours_keep_the_code_after_the_replaced_instruction(self):
        self.assertEqual(self.cheats.detour_form('4c8d3dc0660501', 7), 'e9000000009090')
        self.assertEqual(self.cheats.detour_form('4c8d257d92aa0066418b442462', 7), 'e900000000909066418b442462')
        for codes in (self.cheats.EU, self.cheats.US):
            self.assertEqual(set(self.cheats.DETOURS[codes['big3-ps4_Shipping.elf']]), {'ammo'})

    def test_hook_flags_are_uncharted_1_and_2(self):
        for codes in (self.cheats.EU, self.cheats.US):
            self.assertEqual(self.cheats.HOOK_FLAGS[codes['eboot.bin']], ('onehit',))
            self.assertEqual(self.cheats.HOOK_FLAGS[codes['big2-ps4_Shipping.elf']], ('onehit',))
            self.assertNotIn(codes['big3-ps4_Shipping.elf'], self.cheats.HOOK_FLAGS)

    def test_keep_table_is_consistent(self):
        u2, u3 = 'big2-ps4_Shipping.elf', 'big3-ps4_Shipping.elf'
        for codes in (self.cheats.EU, self.cheats.US):
            self.assertEqual(set(self.cheats.KEEP[codes[u2]]), {'noreload'})
            self.assertEqual(set(self.cheats.KEEP[codes[u3]]), {'noreload', 'onehit', 'grenades'})
            # Uncharted 3's cheat block: One Hit Kills sits 0x101 bytes after No Reload in both builds.
            table = self.cheats.KEEP[codes[u3]]
            self.assertEqual(table['onehit'][0] - table['noreload'][0], 0x101)

    def test_reward_tables_cover_both_builds(self):
        for codes in (self.cheats.EU, self.cheats.US):
            for exe in ('eboot.bin', 'big2-ps4_Shipping.elf', 'big3-ps4_Shipping.elf'):
                patches = self.cheats.REWARD_PATCHES[codes[exe]]
                self.assertEqual(len(patches), 7 if exe == 'eboot.bin' else 1)
                for _label, address, original, replacement, *jumps in patches:
                    a, b = bytes.fromhex(original), bytes.fromhex(replacement)
                    self.assertEqual(len(a), len(b))
                    self.assertEqual(sum(x != y for x, y in zip(a, b)), 1)
                    self.assertTrue(all(jump > address for jump in jumps))
            for exe in ('big2-ps4_Shipping.elf', 'big3-ps4_Shipping.elf'):
                switches = self.cheats.REWARD_SWITCHES[codes[exe]]
                # "Give all Store Items", then "Give All Movies" in the next byte; each lea points at its switch.
                self.assertEqual(switches[1][0] - switches[0][0], 1)
                for offset, lea, encoding in switches:
                    data = bytes.fromhex(encoding)
                    self.assertEqual(lea + len(data) + struct.unpack_from('<i', data, 3)[0], offset)


if __name__ == '__main__':
    unittest.main()
