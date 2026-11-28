"""last_run.log rotation (open_run_log): a log that cannot move is kept, never truncated. Temporary folders only."""
import importlib.util
import tempfile
import unittest
from pathlib import Path

from paths import ROOT


SPEC = importlib.util.spec_from_file_location(
    'uncharted_launcher_run_log', ROOT / 'launcher' / 'uncharted_launcher.py')
LAUNCHER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(LAUNCHER)


class RunLog(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.dir = Path(self.temp.name)

    def test_rotation(self):
        (self.dir / 'last_run.log').write_text('first\n', encoding='utf-8')
        with LAUNCHER.open_run_log(self.dir) as log:
            log.write('second\n')
        self.assertEqual((self.dir / 'last_run.1.log').read_text(encoding='utf-8'), 'first\n')
        self.assertEqual((self.dir / 'last_run.log').read_text(encoding='utf-8'), 'second\n')

    def test_a_log_that_cannot_move_is_kept(self):
        log = self.dir / 'last_run.log'
        log.write_text('the crash to report\n', encoding='utf-8')
        real_replace = Path.replace

        def held(self_, target):
            if self_.name == 'last_run.log':
                raise PermissionError(32, 'in use')   # held without delete sharing
            return real_replace(self_, target)
        Path.replace = held
        try:
            with LAUNCHER.open_run_log(self.dir) as f:
                f.write('new run\n')
        finally:
            Path.replace = real_replace
        text = log.read_text(encoding='utf-8')
        self.assertTrue(text.startswith('the crash to report\n'), text)
        self.assertTrue(text.rstrip().endswith('new run'), text)
        self.assertFalse((self.dir / 'last_run.1.log').exists())


if __name__ == '__main__':
    unittest.main()
