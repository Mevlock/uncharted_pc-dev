"""--play without a known game folder: where a folder chosen in the picker is kept (place_game_folder), with
temporary folders: no window, no game."""
import importlib.util
import tempfile
import unittest
from pathlib import Path

from paths import ROOT


SPEC = importlib.util.spec_from_file_location(
    'uncharted_launcher_play_folder', ROOT / 'launcher' / 'uncharted_launcher.py')
LAUNCHER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(LAUNCHER)


def settings(**values):
    return {'game_dir': '', 'game_dir_u1': '', 'game_dir_u2': '', 'game_dir_u3': '', **values}


class PlaceGameFolder(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def folder(self, name, *files, dirs=()):
        folder = self.root / name
        folder.mkdir()
        for file in files:
            (folder / file).write_bytes(b'')
        for sub in dirs:
            (folder / sub).mkdir()
        return str(folder)

    def test_collection_folder_becomes_the_game_folder(self):
        folder = self.folder('collection', 'eboot.bin', 'big2-ps4_Shipping.elf', 'big3-ps4_Shipping.elf',
                             dirs=('u1data',))
        for key in ('u1', 'u2', 'u3'):
            s = settings()
            self.assertTrue(LAUNCHER.place_game_folder(s, folder, key))
            self.assertEqual(s['game_dir'], folder)
            self.assertEqual(s[f'game_dir_{key}'], '')
            self.assertTrue(LAUNCHER.game_available(s, key))

    def test_game_dumped_on_its_own_gets_its_own_folder(self):
        folder = self.folder('u2 alone', 'eboot.bin')   # Uncharted 2's executable as eboot.bin, not the collection
        s = settings(game_dir='elsewhere')
        self.assertTrue(LAUNCHER.place_game_folder(s, folder, 'u2'))
        self.assertEqual(s['game_dir_u2'], folder)
        self.assertEqual(s['game_dir'], 'elsewhere')   # the other games' folder stays

    def test_collection_without_that_game_is_refused(self):
        folder = self.folder('only u1', 'eboot.bin', dirs=('u1data',))
        s = settings(game_dir='before', game_dir_u2='own before')
        self.assertFalse(LAUNCHER.place_game_folder(s, folder, 'u2'))
        self.assertEqual(s, settings(game_dir='before', game_dir_u2='own before'))

    def test_folder_without_a_game_is_refused(self):
        s = settings()
        self.assertFalse(LAUNCHER.place_game_folder(s, self.folder('empty'), 'u1'))
        self.assertFalse(LAUNCHER.place_game_folder(s, '', 'u1'))
        self.assertEqual(s, settings())

    def test_stale_own_folder_gives_way_to_the_chosen_collection(self):
        folder = self.folder('collection', 'eboot.bin', 'big3-ps4_Shipping.elf', dirs=('u1data',))
        s = settings(game_dir_u3='a folder that moved')
        self.assertTrue(LAUNCHER.place_game_folder(s, folder, 'u3'))
        self.assertEqual((s['game_dir'], s['game_dir_u3']), (folder, ''))


if __name__ == '__main__':
    unittest.main()
