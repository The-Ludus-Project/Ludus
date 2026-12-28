"""Exercise the native opacity capture protocol with synthetic host records."""
from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

import benchmark_ray_opacity as runner
import compare_ray_opacity as opacity


def write_fixture(command, *, env, check):
    """Stand in for Catch, including its separate oracle and benchmark modes."""
    destination = Path(env['LUDUS_OPACITY_RECEIPTS'])
    layout = 'A' if 'LUDUS_OPACITY_BASELINE' in env else 'B'
    timed = 'LUDUS_OPACITY_BENCHMARK_DIRECTORY' in env
    scenes = [env['LUDUS_OPACITY_SCENE']] if timed else opacity.SCENES
    for scene in scenes:
        workload = '512 512 48' if timed else '64 64 16'
        record = f"{env['LUDUS_OPACITY_RUN']} {scene} {layout} {workload} 2 2 1 0 1 2 {'a' * 32}"
        (destination / f'{scene}.preview.txt').write_text(record)
        if not timed:
            (destination / f'{scene}.reference.txt').write_text(record)
            continue
        # Descending frames distinguish nearest rank from a frame index.
        start = 1 if scene == 'mixed' and layout == 'B' else 41
        frames = range(start + 39, start - 1, -1)
        panels = {
            'gpu.bin': struct.pack('<40d', *(frame * 1e6 for frame in frames)),
            'wall.bin': struct.pack('<40Q', *(frame * 2_000_000 for frame in frames)),
            'setup.bin': struct.pack('<Q', 500_000_000),
            'rgba': bytes(8),
            'linear.bin': struct.pack('<8f', 1, 0, 0, 48, 0, 0, 0, 0) * 2,
        }
        for suffix, data in panels.items():
            (destination / f'{scene}.{suffix}').write_bytes(data)


class OpacityReportTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.executable = self.root / 'benchmark-tests'
        self.executable.write_bytes(b'fixture')
        self.before = [self.root / f'before-{n}' for n in (1, 2)]
        self.after = [self.root / f'after-{n}' for n in (1, 2)]
        size = patch.object(opacity, 'PIXEL_BYTES', 8)
        size.start()
        self.addCleanup(size.stop)

    def capture(self, overrides=None):
        def produce(*args, **kwargs):
            write_fixture(*args, **kwargs)
            for path, data in (overrides or {}).items():
                target = self.root / path
                if target.exists():
                    target.write_bytes(data)

        with patch.object(runner.subprocess, 'run', side_effect=produce) as execute, redirect_stdout(io.StringIO()):
            runner.capture(self.root, self.executable, 2)
        return [Path(call.kwargs['env']['LUDUS_OPACITY_RECEIPTS']).name for call in execute.call_args_list]

    def test_balanced_orders_and_separate_warm_percentiles(self):
        calls = self.capture()
        self.assertEqual(calls, ['check-A', 'check-B'] +
                         ['control-1', 'before-1', 'after-1', 'after-2', 'before-2', 'control-2'] * 4)
        result = opacity.compare(self.before, self.after)['mixed']
        gpu = result['gpu']
        self.assertEqual(gpu['before']['run_p95_ms'], [78, 78])
        self.assertEqual(gpu['after']['run_p95_ms'], [38, 38])
        self.assertEqual(gpu['after']['p95_ms'], 38)
        self.assertEqual(result['wall']['after']['p95_ms'], 76)
        self.assertEqual(result['setup']['before'], {'median_ms': 500, 'run_medians_ms': [500, 500]})
        self.assertEqual(gpu['speedup'], 60.5 / 20.5)
        self.assertTrue(all(pair['linear']['maximum_absolute_error'] == 0 for pair in result['quality']))

    def test_rejects_invalid_native_panels_even_with_current_hashes(self):
        for suffix, data in [
            ('linear.bin', bytes(64)), ('linear.bin', bytes(32)),
            ('linear.bin', struct.pack('<4f16x', 0, 0, 0, 48) + struct.pack('<4f16x', 0, 0, 0, 47.5)),
            ('linear.bin', struct.pack('<4f16x', float('nan'), 0, 0, 48) * 2),
            ('gpu.bin', struct.pack('<d', float('inf')) * 40),
            ('gpu.bin', struct.pack('<d', -1) * 40), ('gpu.bin', bytes(39 * 8)),
            ('wall.bin', bytes(40 * 8)), ('setup.bin', bytes(8)), ('rgba', bytes(7)),
        ]:
            with self.subTest(suffix=suffix, data=data[:8]):
                self.capture({f'after-2/mixed.{suffix}': data})
                with self.assertRaises(ValueError):
                    opacity.compare(self.before, self.after)

    def test_quality_failure_retains_baseline_and_cli_fails(self):
        for path, data in [('after-1/empty.rgba', bytes([1]) * 8),
                           ('control-2/masked.linear.bin', struct.pack('<4f16x', 2, 0, 0, 48) * 2)]:
            with self.subTest(path=path):
                self.capture({path: data})
                output = io.StringIO()
                args = ['compare', '--before', *map(str, self.before), '--after', *map(str, self.after)]
                with patch.object(sys, 'argv', args), redirect_stdout(output):
                    self.assertEqual(opacity.main(), 1)
                result = json.loads(output.getvalue())
                self.assertNotIn('speedup', result['mixed']['gpu'])
                self.assertIn('Retain baseline', result['decision'])

    def test_identical_runs_control_noise_and_order_reversal(self):
        for path, duration in [('control-2/opaque.gpu.bin', 5), ('after-2/mixed.gpu.bin', 90),
                               ('after-1/empty.gpu.bin', 200)]:
            with self.subTest(path=path):
                self.capture({path: struct.pack('<d', duration * 1e6) * 40})
                result = opacity.compare(self.before, self.after)
                self.assertNotIn('speedup', result['mixed']['gpu'])
        self.capture({f'after-{n}/mixed.gpu.bin': (self.before[0] / 'mixed.gpu.bin').read_bytes()
                      for n in (1, 2)})
        result = opacity.compare(self.before, self.after)
        self.assertFalse(opacity.quality_failed(result))
        self.assertIn('Retain baseline', result['decision'])

    def test_missing_raw_never_falls_back_to_legacy(self):
        self.capture()
        (self.after[1] / 'mixed.linear.bin').unlink()
        with self.assertRaisesRegex(ValueError, 'mixed.linear.bin'):
            opacity.compare(self.before, self.after)
        report = opacity.compare(self.before, self.after, legacy=True)
        self.assertIn('Legacy display only', report['decision'])
        self.assertNotIn('gpu', report['mixed'])
        self.assertNotIn('linear', report['mixed']['quality'][0])

    def test_changed_binary_partial_and_stale_attempts(self):
        self.capture()
        old = (self.after[0] / 'mixed.preview.txt').read_bytes()
        self.capture()
        for path, data in [('after-1/mixed.preview.txt', old), ('before-2/opaque.rgba', b'changed!'),
                           ('benchmark-tests', b'other executable'), ('check-B/empty.reference.txt', b'')]:
            with self.subTest(path=path):
                target = self.root / path
                saved = target.read_bytes()
                target.write_bytes(data)
                with self.assertRaises(ValueError):
                    opacity.compare(self.before, self.after)
                target.write_bytes(saved)
        for after in (self.after[:1], self.before, self.after[::-1], [self.after[0]] * 2):
            with self.assertRaises(ValueError):
                opacity.compare(self.before, after)

    def test_wrong_adapter_workload_layout_or_skipped_case(self):
        for old, new in [('a' * 32, 'b' * 32), ('512 512', '512 256'), (' B ', ' A ')]:
            def change_receipt(*args, **kwargs):
                write_fixture(*args, **kwargs)
                path = self.after[0] / 'mixed.preview.txt'
                if path.exists():
                    path.write_text(path.read_text().replace(old, new))

            with self.subTest(change=new), patch.object(runner.subprocess, 'run', side_effect=change_receipt), \
                    redirect_stdout(io.StringIO()), self.assertRaises(ValueError):
                runner.capture(self.root, self.executable, 2)
        with patch.object(runner.subprocess, 'run'), redirect_stdout(io.StringIO()), self.assertRaises(ValueError):
            runner.capture(self.root, self.executable, 2)

    def test_missing_panel_and_manifest_or_incomplete_order_are_rejected(self):
        self.capture()
        for name in ('measurement.json', 'before-2/empty.rgba', 'control-1/masked.gpu.bin',
                     'check-A/opaque.preview.txt', 'after-1/opaque.setup.bin'):
            with self.subTest(name=name):
                path = self.root / name
                saved = path.read_bytes()
                path.unlink()
                with self.assertRaises((ValueError, FileNotFoundError)):
                    opacity.compare(self.before, self.after)
                path.write_bytes(saved)
        with self.assertRaises(ValueError):
            opacity.compare(self.before[:1], self.after[:1])

    def test_pooled_p95_ranks_all_frames_and_setup_stays_separate(self):
        self.capture({'before-1/mixed.gpu.bin': struct.pack('<40d', *(n * 1e6 for n in range(40, 0, -1)))})
        result = opacity.compare(self.before, self.after)['mixed']
        self.assertEqual(result['gpu']['before']['run_p95_ms'], [38, 78])
        self.assertEqual(result['gpu']['before']['p95_ms'], 76)
        self.assertNotIn('p95_ms', result['setup']['before'])

    def test_runner_rejects_existing_directory_without_overwriting(self):
        args = ['runner', '--executable', str(self.executable), '--output', str(self.root)]
        with patch.object(sys, 'argv', args), redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            runner.main()
        self.assertEqual(self.executable.read_bytes(), b'fixture')


if __name__ == '__main__':
    unittest.main()
