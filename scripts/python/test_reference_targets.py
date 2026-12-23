import array
import copy
import json
from pathlib import Path
import random
import tempfile
import unittest

import reference_targets as targets

WIDTH, HEIGHT = 4, 2
RECEIVER, GLASS = 0, 1
OBJECTS = [RECEIVER, RECEIVER, RECEIVER, GLASS, RECEIVER, targets.EMPTY_PIXEL, RECEIVER, 0xFFFFFFFE]
BATCHES = 32


def make_config():
    return {
        'tolerances': copy.deepcopy(targets.load_config()['tolerances']),
        'scenes': {'room': {'source': 'room.pbrt', 'sha256': '0', 'width': WIDTH, 'height': HEIGHT, 'depth': 8,
                            'regions': {'wall': {'object': RECEIVER, 'rows': [0, 1]},
                                        'floor': {'object': RECEIVER, 'rows': [1, 2]}},
                            'fixture_region': 'lamp'}},
        'runs': {'camera': {'scene': 'room', 'strategy': 'camera', 'samples': 4, 'batches': BATCHES, 'seed': 1},
                 'light': {'scene': 'room', 'strategy': 'light', 'samples': 4, 'batches': BATCHES, 'seed': 100}},
        'comparisons': [{'name': 'room', 'first': 'camera', 'second': 'light'}],
        'targets': [{'name': 'light', 'run': 'light', 'confirmed_by': 'camera'},
                    {'name': 'camera', 'run': 'camera', 'confirmed_by': 'light'}]}


def make_flux(escaped=0.75):
    zero = [0.0, 0.0, 0.0]
    flux = {name: list(zero) for name in (*targets.FLUX_TERMS, 'unbalanced_escape')}
    flux.update(launched=[1.0] * 3, escaped=[escaped] * 3, diffuse=[0.25] * 3, escape_bins=[escaped / 2] * 2,
                first_diffuse_arrivals=[0.25], largest_escape_share=0.001)
    return flux


class ReferenceTargetsTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.output = Path(directory.name)
        self.config = make_config()

    def record(self, name, level=1.0, noise=0.001, seconds=1.0, largest=0.001, model=4, flux=None, settings=None):
        run = self.config['runs'][name]
        generator = random.Random(name)
        images = array.array('f')
        for _ in range(BATCHES):
            value = level * (1 + generator.gauss(0, noise))
            images.extend([value] * (3 * WIDTH * HEIGHT))
        statistics = array.array('d')
        for _ in range(WIDTH * HEIGHT):
            statistics.extend([1000, 1.0, 1.0, largest])
        regions = targets.regions_directory(self.output, run)
        regions.mkdir(exist_ok=True)
        (regions / 'objects.u32').write_bytes(array.array('I', OBJECTS).tobytes())
        directory = self.output / name
        directory.mkdir(exist_ok=True)
        (directory / 'batches.rgb32f').write_bytes(images.tobytes())
        (directory / 'pixels.f64').write_bytes(statistics.tobytes())
        batch = {'seconds': seconds, 'paths': {'traced': 32, 'nonzero': 8}, 'flux': flux or make_flux()}
        report = {'settings': {'strategy': run['strategy'], 'objects': 'all', 'emitter': 'cooked', 'width': WIDTH,
                               'height': HEIGHT, 'depth': 8, 'roulette': 3, 'samples': 4, 'batches': BATCHES,
                               'seed': run['seed'], **(settings or {})},
                  'scene': {'instances': [{'model': model}]}, 'batches': [batch] * BATCHES}
        (directory / 'report.json').write_text(json.dumps(report), encoding='utf-8')

    def analyze(self):
        return targets.analyze(self.config, self.output, {})

    def test_frozen_configuration_is_admitted(self):
        config = targets.load_config()
        for scene in config['scenes'].values():
            self.assertTrue((targets.ROOT / scene['source']).is_file(), scene['source'])
            self.assertEqual(len(scene['sha256']), 64)

    def test_shared_seeds_are_rejected(self):
        config = targets.load_config()
        config['runs']['glass-light']['seed'] = config['runs']['glass-camera']['seed'] + 1
        path = self.output / 'config.json'
        path.write_text(json.dumps(config), encoding='utf-8')
        with self.assertRaisesRegex(targets.TargetError, 'share seeds'):
            targets.load_config(path)

    def test_student_quantile_matches_tables(self):
        self.assertAlmostEqual(targets.student_quantile(0.95, 31), 2.0395, delta=1e-3)
        self.assertAlmostEqual(targets.student_quantile(0.95, 11), 2.2010, delta=1e-3)

    def test_regions_split_rows_and_keep_glass_apart(self):
        regions = targets.make_regions(self.config['scenes']['room'], OBJECTS, 'all')
        self.assertEqual(regions, {'wall': [0, 1, 2], 'floor': [4, 6], 'lamp': [3, 7]})

    def test_excluded_view_belongs_to_one_variant(self):
        scene = self.config['scenes']['room']
        scene['regions']['wall']['except'] = 'view'
        scene['regions']['view'] = {'rows': [0, 1], 'columns': [1, 2], 'objects': ['bare']}
        bare = targets.make_regions(scene, OBJECTS, 'bare')
        self.assertEqual(bare['wall'], [0, 2])
        self.assertNotIn('lamp', bare)
        self.assertEqual(targets.make_regions(scene, OBJECTS, 'all')['wall'], [0, 1, 2])

    def test_agreeing_strategies_report_equal_time_cost(self):
        self.record('camera', noise=0.004, seconds=2.0)
        self.record('light', noise=0.001, seconds=1.0)
        evidence = self.analyze()
        wall = evidence['comparisons'][0]['regions']['wall']
        self.assertTrue(wall['agrees'])
        self.assertTrue(wall['equal_time_cost_ratio']['conclusive'])
        self.assertGreater(wall['equal_time_cost_ratio']['low'], 1)
        self.assertTrue(evidence['runs']['light']['regions']['wall']['precise'])

    def test_disagreement_blocks_the_cost_comparison(self):
        self.record('camera', level=0.977)
        self.record('light')
        wall = self.analyze()['comparisons'][0]['regions']['wall']
        self.assertFalse(wall['agrees'])
        self.assertNotIn('equal_time_cost_ratio', wall)

    def test_a_precise_mean_is_no_target_until_the_other_strategy_agrees(self):
        self.record('camera', level=0.977)
        self.record('light')
        evidence = self.analyze()
        self.assertTrue(evidence['runs']['camera']['regions']['wall']['precise'])
        self.assertEqual(evidence['targets'][1]['regions'],
                         {'wall': 'rejected', 'floor': 'rejected', 'lamp': 'unconfirmed'})
        self.record('camera')
        evidence = self.analyze()
        self.assertEqual(evidence['targets'][0]['regions'], {'wall': 'target', 'floor': 'target'})

    def test_black_camera_image_is_not_a_target(self):
        self.record('camera', level=0.0)
        self.record('light')
        evidence = self.analyze()
        self.assertFalse(evidence['runs']['camera']['regions']['wall']['precise'])
        self.assertFalse(evidence['comparisons'][0]['regions']['wall']['agrees'])
        self.assertEqual(evidence['targets'][0]['regions']['wall'], 'unconfirmed')
        self.assertEqual(evidence['targets'][1]['regions']['wall'], 'unresolved')

    def test_one_dominant_contribution_is_unresolved(self):
        self.record('camera', largest=0.5)
        self.record('light')
        self.assertFalse(self.analyze()['runs']['camera']['regions']['wall']['precise'])

    def test_light_paths_do_not_claim_the_glass(self):
        self.record('camera')
        self.record('light')
        runs = self.analyze()['runs']
        self.assertIn('lamp', runs['camera']['regions'])
        self.assertNotIn('lamp', runs['light']['regions'])

    def test_one_dominant_escaping_path_is_imprecise(self):
        self.record('camera')
        self.record('light')
        self.assertTrue(self.analyze()['runs']['light']['flux']['is_escape_precise'])
        flux = make_flux()
        flux['largest_escape_share'] = 0.9
        self.record('light', flux=flux)
        self.assertFalse(self.analyze()['runs']['light']['flux']['is_escape_precise'])

    def test_open_flux_and_changed_settings_are_rejected(self):
        self.record('camera')
        self.record('light', flux=make_flux(escaped=0.7))
        with self.assertRaisesRegex(targets.TargetError, 'flux closes'):
            self.analyze()
        self.record('light', settings={'depth': 16})
        with self.assertRaisesRegex(targets.TargetError, 'depth'):
            self.analyze()


if __name__ == '__main__':
    unittest.main()
