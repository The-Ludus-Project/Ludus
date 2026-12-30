"""Exercise detached Editor controls and RenderDoc's isolated script execution contract."""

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
    def run_startup(self, directory, helper_directory=None, trial='exposure'):
        environment = os.environ.copy()
        environment['LUDUS_RENDERDOC_CAPTURE_TRIAL'] = trial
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

    def test_editor_replay_opens_detached_bundles_without_a_producer(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_startup(Path(directory), HELPERS, 'editor-revisions')
        self.assertEqual(result.returncode, 1)
        self.assertIn('GraphicsCaptureMissing', result.stderr)
        self.assertIn(str(Path('first/bundle/bundle.json')), result.stderr)

    def test_missing_helper_exits_with_a_visible_import_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_startup(Path(directory))
        self.assertEqual(result.returncode, 1)
        self.assertIn("ModuleNotFoundError: No module named 'verify_exposure'", result.stderr)


class EditorReplayTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        original = sys.path[:]
        try:
            sys.path.insert(0, str(HELPERS))
            import verify_editor_viewport
            cls.editor = verify_editor_viewport
        finally:
            sys.path[:] = original

    def test_selected_world_is_bound_to_submission(self):
        native = dict(targetRole='EditorViewport', world='patch.world.json', producerIdentity=42,
                      surfaceGeneration=3, capturedFrame=9)
        observation = dict(native, runtimeSha256='runtime', graphGeneration='generation')
        graph = dict(runtime_sha256='runtime', generation='generation')
        self.editor.check_identity(native, observation, graph, 'runtime')
        for key in ('producerIdentity', 'surfaceGeneration', 'capturedFrame', 'world', 'graphGeneration', 'runtimeSha256'):
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                self.editor.check_identity(native, {**observation, key: 'other'}, graph, 'runtime')
        with self.assertRaises(RuntimeError):
            self.editor.check_identity(dict(native, targetRole='Standalone'), observation, graph, 'runtime')

    def sample(self, name, emission=.5, exposure=1, channel=1):
        rgb = [0, 0, 0]
        rgb[channel] = self.editor.encode_display(emission * exposure)
        return dict(captureId=name, executableSha256='editor', generation=name, graphSha256=str(exposure), extent=[32, 32],
                    resolveParameters=dict(exposure=exposure, shaderSha256=str(channel)),
                    depthSamples=[[.025], [0]], materialSamples=[[0, emission, 0], [0, 0, 0]],
                    displaySample=rgb, displaySha256=str(rgb))

    def test_revision_needs_distinct_bound_modules_and_correct_colour(self):
        first = self.sample('first', channel=0)
        second = self.sample('second', channel=2)
        for invalid in (dict(second, displaySample=first['displaySample']),
                        dict(second, resolveParameters=first['resolveParameters']),
                        dict(second, generation=first['generation'])):
            with self.assertRaises(RuntimeError):
                self.editor.check_trial('revisions', dict(first=first, second=invalid))
        self.editor.check_trial('revisions', dict(first=first, second=second))

    def test_material_trial_rejects_repeated_cause_or_incomplete_restore(self):
        results = {name: self.sample(name) for name in self.editor.TRIALS['material']}
        results['capture-a'] = self.sample('a', exposure=2)
        results['capture-b'] = self.sample('b', exposure=2)
        with self.assertRaises(RuntimeError):
            self.editor.check_trial('material', results)
        results['capture-b'] = self.sample('b', emission=.75)
        self.editor.check_trial('material', results)
        results['restore-2']['displaySha256'] = 'changed'
        with self.assertRaises(RuntimeError):
            self.editor.check_trial('material', results)


if __name__ == '__main__':
    unittest.main()
