"""Host-side checks for the opt-in GPU replay."""

import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import numpy as np

import analyze
import stage


class ReplayTests(unittest.TestCase):
    def test_specializations_keep_production_merge(self):
        with tempfile.TemporaryDirectory() as workspace:
            for variant in stage.VARIANTS:
                directory = Path(workspace) / variant
                stage.stage(directory, variant, 'metal')
                manifest = json.loads((directory / 'main.lushader.json').read_text())
                interface, = [t['scene_interface'] for t in manifest['techniques'] if 'scene_interface' in t]
                self.assertEqual(interface['scene_query_providers'], ['TriangleBvh', 'Voxel'])
                config, = json.loads((directory / 'main.lurender.json').read_text())['configurations']
                self.assertNotIn('Accumulate', [n['kind'] for n in config['nodes']])
                library, = json.loads((directory / 'library.lurender.json').read_text())['configurations']
                buffer, = [n for n in library['nodes'] if n['kind'] == 'Buffer']
                self.assertEqual(buffer['bytes_per_pixel'], 656 if variant in ('history', 'guided') else 144)
                shader = (directory / 'main_shaders/production.lusl').read_text()
                self.assertIn('ComputeShiftedWeight(', shader)
                self.assertIn('FinalizeReservoir(', shader)
                self.assertNotIn('GetSurfaceHit(', shader)
                self.assertEqual('IS_GUIDED = true' in shader, variant == 'guided')

    def test_flicker_uses_residuals_and_bias_is_signed(self):
        reference = np.ones((2, 1, 2, 3))
        reference[1] *= 2
        result = analyze.measure(reference - [0, 0, 0.25], reference, np.ones((2, 1, 2), dtype=bool))
        self.assertEqual(result['flicker'], 0)
        self.assertAlmostEqual(result['bias'], -1 / 18)
        self.assertEqual(result['emitter_fraction'], 1)
        self.assertEqual(result['shadow_bias'], result['bias'])

    def test_decision_requires_quality_performance_and_no_darkening(self):
        control = dict(rmse=1, flicker=1)
        candidate = dict(rmse=0.5, flicker=0.5, bias=0, shadow_bias=0, history_bytes=1, timings=[dict(p95_ms=1)])
        self.assertTrue(analyze.improves(candidate, control))
        for change in (dict(rmse=1), dict(flicker=1), dict(shadow_bias=-0.1), dict(bias=0.1),
                       dict(history_bytes=analyze.HISTORY_BYTES + 1), dict(timings=[dict(p95_ms=10)])):
            self.assertFalse(analyze.improves(candidate | change, control))

    @patch.multiple(analyze, WIDTH=1, HEIGHT=1, HOLDS=(1,))
    def test_reference_requires_distinct_converged_halves_and_cpu_parity(self):
        report = dict(adapter='test', oracle=[[[0, 0, 1, 1, 1]]])
        pixels = np.ones((2, 1, 1), dtype=analyze.PIXEL)
        with patch.object(analyze, 'read', return_value=(report, pixels)):
            with self.assertRaisesRegex(ValueError, 'sequence repeated'):
                analyze.reference(None)
            pixels['rgb'][1] = 2
            with self.assertRaisesRegex(ValueError, 'more reference samples'):
                analyze.reference(None)
            pixels['rgb'][1] = 1.01
            self.assertLess(analyze.reference(None)[-1][0], 0.01)
            pixels['rgb'] *= 2
            with self.assertRaisesRegex(ValueError, 'CPU/GPU mismatch'):
                analyze.reference(None)

    def test_pass_identity_must_be_stable(self):
        record = dict(names=['shade'], frame_ns=1000000, passes_ns=[800000])
        with self.assertRaises(ValueError):
            analyze.timing([record, record | dict(names=['copy'])])


if __name__ == '__main__':
    unittest.main()
