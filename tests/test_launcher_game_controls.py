#!/usr/bin/env python3
"""The launcher takes over what the in-game menu's Controls page wrote to input.ini (keys, the menu's own key, mouse
and controller settings) and writes them back unchanged."""
import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'launcher'))
spec = importlib.util.spec_from_file_location('uncharted_launcher', ROOT / 'launcher' / 'uncharted_launcher.py')
launcher = importlib.util.module_from_spec(spec)
spec.loader.exec_module(launcher)


class GameControlsTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.path = Path(self.folder.name) / 'input.ini'
        self.old_path = launcher.input_ini_path
        launcher.input_ini_path = lambda: self.path

    def tearDown(self):
        launcher.input_ini_path = self.old_path
        self.folder.cleanup()

    def test_menu_key_defaults_and_late_rule(self):
        self.assertEqual(launcher.key_bindings({})['menu'], 'F1|Insert')
        # a player who gave F1 to an action keeps it there: the menu keeps Insert
        self.assertEqual(launcher.key_bindings({'key_bindings': {'r3': 'F1'}})['menu'], 'Insert')
        self.assertEqual(launcher.key_bindings({'key_bindings': {'menu': 'F9'}})['menu'], 'F9')

    def test_in_game_changes_are_taken_over_and_written_back(self):
        self.path.write_text('\n'.join([
            launcher.GAME_CONTROLS_HEADER, 'mouse_look=0', 'mouse_sensitivity=3.15', 'pad_invert_y=1',
            'pad_vibration=0', 'pad_vibration_strength=40', 'walk_speed=70', 'key.menu=F9', 'key.cross=Space',
            'pad.cross=b', 'pad.circle=b', 'pad.square=nonsense']) + '\n', encoding='utf-8')
        settings = dict(launcher.APP_DEFAULTS)
        taken = launcher.import_game_controls(settings)
        self.assertIn('pad_bindings', taken)
        self.assertEqual(settings['key_bindings'], {'menu': 'F9'})
        self.assertEqual(settings['pad_bindings'], {'cross': 'b'})   # circle=b is the default, nonsense is dropped
        self.assertIs(settings['mouse_look'], False)
        self.assertIs(settings['pad_invert_y'], True)
        self.assertIs(settings['pad_vibration'], False)
        self.assertEqual(settings['pad_vibration_strength'], '40')
        launcher.write_input_ini(settings)
        lines = self.path.read_text(encoding='utf-8').splitlines()
        for line in ('key.menu=F9', 'pad.cross=b', 'pad.circle=b', 'pad_invert_y=1', 'pad_vibration=0',
                     'pad_vibration_strength=40', 'mouse_look=0'):
            self.assertIn(line, lines)

    def test_a_file_the_launcher_wrote_is_not_taken_over(self):
        launcher.write_input_ini(dict(launcher.APP_DEFAULTS))
        self.assertEqual(launcher.import_game_controls(dict(launcher.APP_DEFAULTS)), [])
        self.assertIn('key.menu=F1|Insert', self.path.read_text(encoding='utf-8').splitlines())


if __name__ == '__main__':
    unittest.main()
