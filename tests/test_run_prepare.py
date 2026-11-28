"""run.py's prepare(): out/boot-linked.bin is reused only when source.txt says what made it (the executable and the
scripts' hash), and a run cut short is made again. Temporary folders, the scripts stubbed: no game."""
import importlib.util
import os
from pathlib import Path
import shutil
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

from paths import ROOT

_stdout, _stderr = sys.stdout, sys.stderr
SPEC = importlib.util.spec_from_file_location('run_for_prepare_tests', ROOT / 'run.py')
RUN = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(RUN)
sys.stdout, sys.stderr = _stdout, _stderr   # (run.py wraps them at import)


class PrepareTests(unittest.TestCase):
    def setUp(self):
        self.temp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.temp, True)
        self.port = self.temp / 'port'
        (self.port / 'scripts').mkdir(parents=True)
        (self.port / 'scripts' / 'link_modules.py').write_text('version 1')
        self.game = self.temp / 'game'
        (self.game / 'sce_module').mkdir(parents=True)
        (self.game / 'eboot.bin').write_text('exe')
        self.out = self.temp / 'out'
        self.runs = []

    def run_script(self, name, *_args, fail_at=None):
        self.runs.append(name)
        if name == fail_at:
            raise SystemExit(1)
        if name == 'link_modules.py':
            (self.out / 'boot-linked.bin').write_text('linked')

    def prepare(self, fail_at=None):
        with patch.object(RUN, 'PORT', self.port), \
                patch.object(RUN, 'run_script', lambda name, *a: self.run_script(name, *a, fail_at=fail_at)):
            RUN.prepare(self.game, 'eboot.bin', self.out)

    def age_sources(self):
        """The game and the scripts older than out/ (as after a first run)."""
        old = time.time() - 100
        for path in (self.game / 'eboot.bin', self.port / 'scripts' / 'link_modules.py'):
            os.utime(path, (old, old))

    def test_reused_once_made(self):
        self.prepare()
        self.age_sources()
        self.runs.clear()
        self.prepare()
        self.assertEqual(self.runs, [])

    def test_a_run_cut_short_is_made_again(self):
        self.prepare()
        (self.game / 'eboot.bin').write_text('exe 2')   # a new executable: made again, and that run is stopped
        with self.assertRaises(SystemExit):
            self.prepare(fail_at='link_modules.py')
        self.assertFalse((self.out / 'source.txt').exists())
        self.age_sources()   # (the old boot-linked.bin is newer than everything now)
        self.runs.clear()
        self.prepare()
        self.assertEqual(self.runs, ['prepare.py', 'link_modules.py'])

    def test_a_boot_file_with_no_stamp_is_not_used(self):
        # (a boot-linked.bin newer than everything, left by a run stopped before source.txt: the old code took it)
        self.out.mkdir()
        (self.out / 'boot-linked.bin').write_text('half')
        self.age_sources()
        self.prepare()
        self.assertEqual(self.runs, ['prepare.py', 'link_modules.py'])

    def test_other_scripts_with_older_times_are_made_again(self):
        # A version switch back: out/ is kept, the scripts come back with times older than its files.
        self.prepare()
        (self.port / 'scripts' / 'link_modules.py').write_text('version 0')
        self.age_sources()
        self.runs.clear()
        self.prepare()
        self.assertEqual(self.runs, ['prepare.py', 'link_modules.py'])


if __name__ == '__main__':
    unittest.main()
