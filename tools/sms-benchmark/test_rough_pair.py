import json
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest.mock import Mock, patch

import numpy as np

from analyze_rough_pair import EXAMPLE, build, reader_sets
from benchmark_rough_pair import capture, main
from rough_pair_analysis import PLAN, analyze, components, controls, measure, read_study, summarize


class ErrorTests(unittest.TestCase):
    def test_independent_images_estimate_run_variance_and_region_mean_se(self):
        rng = np.random.default_rng(2434)
        images = rng.normal(0.25, 2, (1024, 8, 8))
        summary = summarize(dict(enumerate(images)), 0)
        self.assertAlmostEqual(summary['run_rms_sd'], 2, delta=0.03)
        self.assertAlmostEqual(summary['metrics']['signed']['se'], 2/8/32, delta=0.001)
        self.assertTrue(summary['offset'])
        self.assertAlmostEqual(summary['pooled']['signed'], 0.25, delta=0.03)

    def test_equal_rmse_distinguishes_correlated_and_high_frequency_error(self):
        y, x = np.indices((8, 8))
        correlated = np.cos(2*np.pi*x/8)
        checker = (-1.)**(x+y) / np.sqrt(2)
        self.assertAlmostEqual(measure(correlated)['rmse'], measure(checker)['rmse'])
        self.assertAlmostEqual(measure(correlated+3)['low_rms'], np.sqrt(0.5))
        self.assertAlmostEqual(measure(checker)['low_rms'], 0)

    def test_sparse_errors_and_strict_threshold_no_diagonal_or_wrap(self):
        image = np.zeros((4, 4))
        image[0] = [10, 1, 0, 3]
        image[1, 1] = -2
        self.assertAlmostEqual(measure(image)['p99'], 0.85*10 + 0.15*3)
        image[1, 1] = 2
        self.assertEqual([patch['area'] for patch in components(image, 1)], [1, 1, 1])

    def test_identical_marginal_counts_distinct_cooccurrence(self):
        cases = controls()
        alternating, together = cases['alternating'], cases['together']
        self.assertEqual(alternating['counts_yx'], together['counts_yx'])
        self.assertEqual(alternating['counts_yx'][1], [2, 2, 0, 2, 2, 0])
        for case, expected in [(alternating, (4, 0)), (together, (2, 2))]:
            self.assertEqual((case['any'], case['multiple']), expected)
            self.assertEqual(case['exceedances'], 16)
            self.assertEqual(case['largest'], 4)
        for name, starts in [('alternating', [[0], [3], [0], [3]]), ('together', [[0, 3], [], [0, 3], []])]:
            for i, columns in enumerate(starts):
                patches = cases[name]['runs'][f'{name}-{i}']
                self.assertEqual([sorted(p['pixels_xy']) for p in patches],
                                 [[[x, y] for x in (c, c+1) for y in (1, 2)] for c in columns])

    def test_ordinary_benchmark_retains_rotated_order_and_across_seed_variance(self):
        compute = Mock()
        image = np.zeros(4)
        compute.render.side_effect = lambda *args: (image, dict(standard_error=image))
        with tempfile.TemporaryDirectory() as root:
            output = Path(root) / 'ordinary'
            command = ['benchmark', '--compiler', 'unused', '--output', str(output),
                       '--extent', '2', '--methods', 'pool-uniform', 'slice', '--runs', '2']
            with patch('sys.argv', command), patch('benchmark_rough_pair.prepare', return_value=compute), \
                    patch('rough_pair.quadrature', return_value=image):
                main()
            report = json.loads((output / 'report.json').read_text())
            self.assertEqual([r['id'] for r in report['runs']], ['pool-uniform-0', 'slice-0', 'slice-1', 'pool-uniform-1'])
            self.assertEqual([r['seed'] for r in report['runs']], [1000, 1000, 1001, 1001])
            self.assertEqual(report['settings']['budget'], 'gpu')
            self.assertEqual(report['mean_variance_across_seeds'], {'slice': 0, 'pool-uniform': 0})

    def test_setup_failure_excludes_every_planned_run(self):
        with tempfile.TemporaryDirectory() as root:
            output = Path(root) / 'failed'
            command = ['benchmark', '--compiler', 'unused', '--output', str(output), '--study', 'primary']
            with patch('sys.argv', command), patch('benchmark_rough_pair.prepare', side_effect=RuntimeError('GPU')):
                with self.assertRaisesRegex(RuntimeError, 'GPU'):
                    main()
            rows = json.loads((output / 'report.json').read_text())['runs']
            self.assertEqual([[r['id'], r['seed']] for r in rows], PLAN['runs'])
            self.assertTrue(all(r['status'] == 'excluded' and 'GPU' in r['reason'] for r in rows))

    def test_failed_run_retains_previous_image_and_accounts_for_rest(self):
        compute = Mock()
        image = np.zeros(4)
        compute.render.side_effect = [(image, dict(standard_error=image)), RuntimeError('lost device')]
        with tempfile.TemporaryDirectory() as root, patch('rough_pair.quadrature', return_value=image):
            with self.assertRaisesRegex(RuntimeError, 'lost device'):
                capture(Path(root), compute, dict(plan=PLAN), dict(extent=2, seconds=1, budget='wall', batch=2),
                        PLAN['runs'][:3])
            rows = json.loads((Path(root) / 'report.json').read_text())['runs']
            self.assertEqual([r['status'] for r in rows], ['completed', 'failed', 'excluded'])
            self.assertEqual(rows[1]['reason'], 'lost device')
            with np.load(Path(root) / 'linear.npz') as raw:
                np.testing.assert_array_equal(raw['slice-0'], image)


class ReplayTests(unittest.TestCase):
    def test_saved_runs_match_plan_and_independent_regional_calculations(self):
        report, arrays = read_study(EXAMPLE)
        self.assertEqual(len(set(r['seed'] for r in report['runs'])), 16)
        result = analyze(report, arrays)
        for region, rows, columns in [('smooth', slice(6, 10), slice(0, 4)), ('caustic', slice(2, 6), slice(4, 8))]:
            for method in ('slice', 'bdpt-mis'):
                data = result['regions'][region]['methods'][method]
                images = np.stack([arrays[f'{method}-{i}'][rows, columns] for i in range(8)])
                errors = images - arrays['reference'][rows, columns]
                rmse = np.linalg.norm(errors.reshape(8, -1), axis=1)/4
                self.assertAlmostEqual(data['metrics']['rmse']['mean'], rmse.mean())
                self.assertAlmostEqual(data['metrics']['signed']['mean'], errors.mean())
                self.assertAlmostEqual(data['metrics']['signed']['se'], errors.mean(axis=(1, 2)).std(ddof=1)/np.sqrt(8))
                self.assertAlmostEqual(data['pooled']['rmse'], np.linalg.norm(errors.mean(axis=0))/4)
        sets = reader_sets(result)
        self.assertEqual(sets[-1]['largest'], 'control-2')
        self.assertEqual(sets[-1]['values']['control-0'], sets[-1]['values']['control-1'])
        for item in sets[:2]:
            for name, value in item['values'].items():
                errors = np.abs((arrays[name] - arrays['reference'])[2:6, 4:8])
                self.assertEqual(value, f'{np.percentile(errors, 99):.9g}')

    def test_saved_series_identity_and_timing(self):
        matched, frames = read_study(EXAMPLE)
        self.assertTrue(analyze(matched, frames)['decision'].startswith('Prefer slice'))
        for folder, overruns in [('primary', 8), ('overrun', 1)]:
            report, earlier = read_study(EXAMPLE / folder)
            for method in PLAN['methods']:
                self.assertEqual(matched['shader_sha256'][method], report['shader_sha256'][method])
            for key in ('reference', 'coarse'):
                np.testing.assert_array_equal(frames[key], earlier[key])
            result = analyze(report, earlier)
            self.assertEqual(len(result['over_budget']), overruns)
            self.assertTrue(result['regions']['caustic']['methods']['slice']['offset'])
            self.assertIn('No matched-time', result['decision'])

    def test_metric_tie_or_offset_blocks_preference(self):
        report, arrays = read_study(EXAMPLE)
        for index in range(8):
            arrays[f'bdpt-mis-{index}'] = arrays[f'slice-{index}'].copy()
        result = analyze(report, arrays)
        self.assertEqual(result['regions']['caustic']['comparisons']['rmse']['outcome'], 'unresolved')
        self.assertIn('Limit conclusions', result['decision'])
        for index in range(8):
            arrays[f'slice-{index}'] = arrays['reference'] + 1e-8
        result = analyze(report, arrays)
        self.assertTrue(result['regions']['smooth']['methods']['slice']['offset'])
        self.assertIn('Limit conclusions', result['decision'])

    def test_no_ranking_after_overrun(self):
        report, arrays = read_study(EXAMPLE)
        report['runs'][0]['wall_seconds'] *= 2
        result = analyze(report, arrays)
        self.assertIn('No matched-time', result['decision'])
        self.assertEqual(result['regions']['smooth']['comparisons']['rmse']['outcome'], 'unmatched')

    def test_portable_replay_and_provenance_checks(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / 'report'
            build(EXAMPLE, path)
            self.assertNotIn('__SETS__', (path / 'reader.html').read_text())
            self.assertIn('slice-7', (path / 'index.html').read_text())
            report, arrays = read_study(path)
            self.assertEqual(analyze(report, arrays), json.loads((path / 'analysis.json').read_text()))
            report['runs'][0]['seed'] += 1
            (path / 'report.json').write_text(json.dumps(report))
            with self.assertRaisesRegex(ValueError, 'schedule'):
                read_study(path)
            shutil.copyfile(EXAMPLE / 'report.json', path / 'report.json')
            (path / 'linear.npz').write_bytes(b'truncated')
            with self.assertRaisesRegex(ValueError, 'archive mismatch'):
                read_study(path)


if __name__ == '__main__':
    unittest.main()
