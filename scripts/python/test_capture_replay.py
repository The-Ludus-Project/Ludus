"""Exercise replay startup with RenderDoc's isolated script execution contract."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HELPERS = ROOT / 'tests/sdk_consumer/masked_prepass'
REPLAY = HELPERS / 'verify_exposure_replay.py'


class CaptureReplayStartupTests(unittest.TestCase):
    def run_startup(self, directory, helper_directory=None):
        environment = os.environ.copy()
        environment.pop('PYTHONPATH', None)
        environment.pop('LUDUS_G5_HELPER_DIRECTORY', None)
        environment['LUDUS_RENDERDOC_CAPTURE_DIRECTORY'] = str(directory / 'missing-captures')
        if helper_directory is not None:
            environment['LUDUS_G5_HELPER_DIRECTORY'] = str(helper_directory)
        # No capture is opened: this stand-in only admits the viewer module
        # import. Execute as RenderDoc does, with no __file__ or script sys.path.
        startup = ("import pathlib, sys, types\n"
                   "sys.modules['renderdoc'] = types.ModuleType('renderdoc')\n"
                   "path = pathlib.Path(sys.argv[1])\n"
                   "exec(compile(path.read_text(), str(path), 'exec'), {'__name__': '__main__'})\n")
        return subprocess.run([sys.executable, '-I', '-c', startup, str(REPLAY)],
                              cwd=directory, env=environment, capture_output=True, text=True, timeout=30)

    def test_repository_startup_reaches_detached_capture_validation(self):
        result = self.run_startup(ROOT)
        self.assertEqual(result.returncode, 1)
        self.assertIn('GraphicsCaptureMissing', result.stderr)
        self.assertNotIn('ModuleNotFoundError', result.stderr)
        self.assertNotIn('NameError', result.stderr)

    def test_explicit_helper_directory_works_outside_repository(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_startup(Path(directory), HELPERS)
        self.assertEqual(result.returncode, 1)
        self.assertIn('GraphicsCaptureMissing', result.stderr)
        self.assertNotIn('ModuleNotFoundError', result.stderr)

    def test_missing_helper_exits_with_a_visible_import_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_startup(Path(directory))
        self.assertEqual(result.returncode, 1)
        self.assertIn("ModuleNotFoundError: No module named 'verify_exposure'", result.stderr)


if __name__ == '__main__':
    unittest.main()
