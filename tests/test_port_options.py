"""The options table and its store (scripts/port_options.py): bbport.ini, the one-time move of the launcher's
settings into it, and the environment run.py gives the game."""
from paths import ROOT
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import port_options


class StoreTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.ini = Path(self.folder.name) / 'bbport.ini'

    def tearDown(self):
        self.folder.cleanup()

    def test_defaults_without_a_file(self):
        self.assertEqual(port_options.load(self.ini), port_options.defaults())

    def test_write_keeps_other_lines_and_rewrites_in_place(self):
        self.ini.write_text('# a comment\njitter=1\nfov=100\nhdr_knee=0.50\n', encoding='utf-8')
        port_options.write_ini(self.ini, {'fov': '120', 'bloom': '0'})
        self.assertEqual(self.ini.read_text(encoding='utf-8'),
                         '# a comment\njitter=1\nfov=120\nhdr_knee=0.50\nbloom=0\n')
        self.assertEqual(port_options.load(self.ini)['fov'], '120')

    def test_unknown_value_falls_back_to_the_default(self):
        self.ini.write_text('fov=banana\npresent_mode=Fifo\nsharpness=0.35\nsharpness_typo=1\n', encoding='utf-8')
        values = port_options.load(self.ini)
        self.assertEqual((values['fov'], values['present_mode'], values['sharpness']), ('100', 'Fifo', '0.35'))

    def test_migration_takes_the_launchers_settings_once(self):
        # What the in-game menu had written; the launcher's settings were what the game really used.
        self.ini.write_text('upscaler=fsr3\nsharpness=0.30\nshow_fps=1\njitter=0\n', encoding='utf-8')
        settings = {'anti_aliasing': 'dlss', 'aa_sharpness': '1.0', 'show_fps': False, 'hdr': 'on', 'hdr_tone': '1',
                    'fullscreen': True, 'frame_generation': 'fsr3', 'u2_infinite_ammo': True, 'game_dir': 'D:/games',
                    'key_bindings': {}}
        self.assertTrue(port_options.migrate(self.ini, settings))
        values = port_options.load(self.ini)
        self.assertEqual((values['upscaler'], values['sharpness'], values['perf_display'], values['hdr'],
                          values['hdr_scene_mode'], values['fullscreen'], values['frame_gen'],
                          values['u2_infinite_ammo']),
                         ('dlss', '1', 'off', '1', '1', '1', 'fsr3', '1'))
        text = self.ini.read_text(encoding='utf-8')
        self.assertIn('jitter=0\n', text)        # the game's own keys stay
        self.assertNotIn('game_dir', text)       # the launcher's own settings do not move
        # Once: a later change in the launcher's old file is not taken again.
        self.assertFalse(port_options.migrate(self.ini, {**settings, 'anti_aliasing': 'off'}))
        self.assertEqual(port_options.load(self.ini)['upscaler'], 'dlss')

    def test_migration_without_launcher_settings_keeps_the_file(self):
        self.ini.write_text('upscaler=fsr3\n', encoding='utf-8')
        self.assertTrue(port_options.migrate(self.ini, {}))
        self.assertEqual(port_options.load(self.ini)['upscaler'], 'fsr3')

    def test_a_held_store_is_never_written_over_or_read_as_empty(self):
        # The moment the game replaces the file, or an antivirus holds it: a read fails with something other than
        # "no such file". The store must not be taken for an empty one (migrate, load) nor rewritten (write_ini).
        self.ini.write_text('# a comment\nfov=120\nbloom=0\nsettings_version=99\n', encoding='utf-8')
        before = self.ini.read_bytes()
        real = Path.read_text

        def held(path, *args, **kwargs):
            if Path(path) == self.ini:
                raise PermissionError(13, 'Permission denied', str(path))
            return real(path, *args, **kwargs)
        Path.read_text = held
        try:
            with self.assertRaises(port_options.StoreUnreadable):
                port_options.write_ini(self.ini, {'fov': '90'})
            with self.assertRaises(port_options.StoreUnreadable):
                port_options.load(self.ini)
            with self.assertRaises(port_options.StoreUnreadable):
                port_options.migrate(self.ini, {'anti_aliasing': 'dlss'})
        finally:
            Path.read_text = real
        self.assertEqual(self.ini.read_bytes(), before)
        # a store held for a moment only: read and written as usual
        calls = []

        def once(path, *args, **kwargs):
            if Path(path) == self.ini and not calls:
                calls.append(1)
                raise PermissionError(13, 'Permission denied', str(path))
            return real(path, *args, **kwargs)
        Path.read_text = once
        try:
            port_options.write_ini(self.ini, {'fov': '90'})
        finally:
            Path.read_text = real
        self.assertEqual(self.ini.read_text(encoding='utf-8'), '# a comment\nfov=90\nbloom=0\nsettings_version=99\n')

    def test_the_launchers_temporary_file_is_not_the_games(self):
        port_options.write_ini(self.ini, {'fov': '90'})
        self.assertNotEqual(port_options.TEMP_SUFFIX, '.tmp')   # bbport_settings.cpp writes bbport.ini.tmp
        self.assertEqual(sorted(p.name for p in Path(self.folder.name).iterdir()), ['bbport.ini'])

    def test_launcher_names_round_trip(self):
        launcher_defaults = {'anti_aliasing': 'off', 'show_fps': False, 'hdr': 'off', 'bloom': True, 'fov': '100'}
        values = {**port_options.defaults(), 'upscaler': 'fsr4', 'perf_display': 'full', 'hdr': '1', 'bloom': '0'}
        settings = port_options.to_launcher(values, launcher_defaults)
        self.assertEqual(settings, {'anti_aliasing': 'fsr4', 'show_fps': True, 'hdr': 'on', 'bloom': False,
                                    'fov': '100'})
        back = port_options.from_launcher(settings)
        self.assertEqual((back['upscaler'], back['hdr'], back['bloom']), ('fsr4', '1', '0'))


class EnvironmentTests(unittest.TestCase):
    def environment(self, base=None, **values):
        return port_options.environment(base or {}, {**port_options.defaults(), **values}, ROOT, vram_mib=16384)

    def test_defaults(self):
        env, fixed = self.environment()
        self.assertEqual(fixed, [])
        self.assertEqual(env['BB_OPTIONS_FIXED'], '')
        self.assertEqual((env['BB_UPSCALER'], env['BB_VBLANK_HZ'], env['BB_FULLSCREEN'], env['BB_CHEATS']),
                         ('off', '60', '0', ''))
        for name in ('BB_RENDER_RES', 'BB_HDR', 'BB_FPS_LIMIT', 'BB_FPS_LIMIT_SHOWN', 'BB_BLOOM', 'BB_DEV_MENU', 'BB_SKIP_INTRO'):
            self.assertNotIn(name, env)

    def test_a_variable_set_outside_wins_and_fixes_its_option(self):
        env, fixed = self.environment({'BB_FOV': '130', 'BB_RENDER_RES': '1280x720'}, fov='110',
                                      render_resolution='native', window_size='2560x1440')
        self.assertEqual(env['BB_FOV'], '130')
        self.assertEqual(env['BB_RENDER_RES'], '1280x720')
        self.assertEqual(fixed, ['render_resolution', 'fov'])

    def test_render_sizes(self):
        env, _fixed = self.environment(render_resolution='quality', window_size='3440x1440')
        self.assertEqual((env['BB_RENDER_RES'], env['BB_OUTPUT_RES']), ('2288x960', '3440x1440'))

    def test_frame_limit_counts_generated_frames(self):
        # the game is given the limit as chosen and works out its own frames' limit by frame_cap's rule
        values = {**port_options.defaults(), 'fps_limit': '120', 'frame_rate': '240', 'frame_gen': 'fsr3'}
        env, _fixed = self.environment(**{k: values[k] for k in ('fps_limit', 'frame_rate', 'frame_gen')})
        self.assertEqual(env['BB_FPS_LIMIT_SHOWN'], '120')
        self.assertNotIn('BB_FPS_LIMIT', env)
        self.assertEqual(port_options.frame_cap(values), 60)

    def test_cheats_of_every_game(self):
        env, _fixed = self.environment(u1_infinite_health='1', u2_infinite_ammo='1', u3_devmode='1',
                                       u3_devmode_text='0', u3_onehit='1')
        self.assertEqual(env['BB_CHEATS'], 'u1:health,u2:ammo,u3:devmode_quiet,u3:onehit')
        self.assertEqual(env['BB_DEV_MENU'], '1')

    def test_shader_preparation(self):
        lists = {'BB_VARIANT_SHIP': 'list.txt', 'BB_KEY_LIST': 'keys.txt'}
        self.assertNotIn('BB_VARIANT_SHIP', self.environment(dict(lists), shader_preparation='off')[0])
        prepare = self.environment({**lists, 'BB_PREPARE_ONLY': '1'}, shader_preparation='off')[0]
        self.assertEqual(prepare['BB_VARIANT_SHIP'], 'list.txt')   # the launcher's Prepare shaders button
        self.assertEqual(self.environment(dict(lists), shader_preparation='background')[0]['BB_PREP_SCREEN'], '0')


class TableTests(unittest.TestCase):
    def test_every_option_has_a_valid_default_and_page(self):
        pages = {name for name, _title in port_options.PAGES}
        for option in port_options.OPTIONS:
            with self.subTest(option=option.key):
                self.assertEqual(option.normal(option.default), option.default)
                self.assertIn(option.page, pages)
                self.assertTrue(option.label)

    def test_generated_table_is_up_to_date(self):
        result = subprocess.run([sys.executable, str(ROOT / 'tools' / 'make_options_table.py'), '--check'],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout)


class SizeTests(unittest.TestCase):
    """The render sizes (the game's rule, gpu/shim/bbport_sizes.h) and the fullscreen output size."""

    def test_native_keeps_every_common_size(self):
        for size in ((1280, 720), (1600, 900), (2560, 1080), (2560, 1440), (3440, 1440), (1920, 1200)):
            text = f'{size[0]}x{size[1]}'
            self.assertEqual(port_options.render_sizes('native', size, lambda: False), (text, text))
        self.assertIsNone(port_options.render_sizes('native', (1920, 1080), lambda: False))

    def test_scaled_sizes_follow_the_games_rule(self):
        self.assertEqual(port_options.render_sizes('quality', (3440, 1440), lambda: False), ('2288x960', '3440x1440'))
        self.assertEqual(port_options.render_sizes('performance', (3440, 1440), lambda: False),
                         ('1712x720', '3440x1440'))
        for choice in ('quality', 'balanced', 'performance'):
            width, height = (int(v) for v in port_options.render_sizes(choice, (2560, 1080), lambda: False)[0].split('x'))
            self.assertEqual((width % 16, height % 4), (0, 0))

    def test_fullscreen_size(self):
        self.assertEqual(port_options.fullscreen_size('desktop', (3440, 1440)), (3440, 1440))
        self.assertEqual(port_options.fullscreen_size('1920x1080', (3440, 1440)), (1920, 1080))
        self.assertEqual(port_options.fullscreen_size('3840x2160', (3440, 1440)), (3440, 1440))  # above: the desktop
        # every listed size that fits (no display-mode filter: borderless, the presenter scales), smallest to
        # largest (width, then height); the display modes no longer matter
        values = port_options.fullscreen_resolutions(modes=[(1280, 720), (1920, 1080), (3440, 1440)],
                                                     desktop=(3440, 1440))
        self.assertEqual([v for v, _n in values],
                         ['desktop', '1280x720', '1280x800', '1366x768', '1600x900', '1680x1050', '1720x720',
                          '1920x1080', '1920x1200', '2560x1080', '2560x1440', '2880x1200', '3440x1440'])
        self.assertEqual(dict(values)['2560x1080'], '2560 × 1080 (21:9)')
        values = [v for v, _n in port_options.fullscreen_resolutions(desktop=(1920, 1080))]
        self.assertEqual(values[:4], ['desktop', '1280x720', '1280x800', '1366x768'])   # small to large
        self.assertEqual(values[-1], '1920x1080')   # the desktop's own size is listed too, last
        names = dict(port_options.FULLSCREEN_RESOLUTIONS)
        for size in ('1720x720', '2560x1080', '2880x1200', '3440x1440', '3840x1600', '5120x2160'):
            self.assertTrue(names[size].endswith('(21:9)'), size)

    def test_fullscreen_sizes_render_natively(self):
        # Native at each fullscreen size: the output stays exactly the chosen size. The render size follows the game's
        # rule (width a multiple of 16, height of 4: 1366 -> 1360, 1720 -> 1712, 1050 -> 1048) and Native's pixel
        # limit (the largest sizes render smaller, upscaled to the chosen size); every other size renders exactly
        rounded = {}
        for value, _n in port_options.FULLSCREEN_RESOLUTIONS[1:]:
            size = port_options.parse_size(value)
            render, output = port_options.render_sizes('native', size, lambda: False) or (value, value)
            self.assertEqual(output, value)
            if render != value:
                rounded[value] = render
        self.assertEqual(rounded, {'1366x768': '1360x768', '1680x1050': '1680x1048', '1720x720': '1712x720',
                                   '3840x1600': '3440x1436', '3840x2160': '2960x1668', '5120x1440': '4192x1180',
                                   '5120x2160': '3424x1444'})

    def test_fullscreen_resolution_reaches_the_game(self):
        values = port_options.defaults()
        env = port_options.derived(values, ROOT, vram_mib=16384)
        self.assertNotIn('BB_FULLSCREEN_RES', env)
        values['fullscreen_resolution'] = '1920x1080'
        self.assertEqual(port_options.derived(values, ROOT, vram_mib=16384)['BB_FULLSCREEN_RES'], '1920x1080')


if __name__ == '__main__':
    unittest.main()
