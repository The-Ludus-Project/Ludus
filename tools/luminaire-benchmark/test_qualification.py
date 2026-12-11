import json
import math
import struct
import tempfile
import unittest
from pathlib import Path

import numpy as np

from benchmark import Panel, write_room
from emission_comparison import (AreaProposal, DARK_SLOPE, LinearGrid, decode_wavelet, fit_structured, grid,
                                 haar_axis, measure_emission, structured_emission, verify_joint_proposal)
from export_wavelet import GUIDE_SIZE, export, make_area_cdf
from native_report import project, read_capture
from qualify_room import DISTANCES, STRATA, make_probes, paired_report, penumbra, prepare_native


class QualificationTests(unittest.TestCase):
    def test_structured_wavelet_keeps_the_matched_budget_and_authored_cutoff(self):
        panel = Panel()

        def reference(area, slopes):
            return structured_emission(panel, area, slopes)

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            models, costs = fit_structured(panel, reference, root)
            payload = (root / 'wavelet.bin').read_bytes()
            wavelet = decode_wavelet(payload)
            self.assertEqual({c['serialized_bytes'] for c in costs.values()}, {27648})
            np.testing.assert_array_equal(wavelet.values, models['wavelet'].values)
            np.testing.assert_array_equal(wavelet(np.zeros((2, 2)), np.array([[DARK_SLOPE - .001, 0], [.38, 0]])),
                                          np.zeros((2, 3)))
            with self.assertRaisesRegex(ValueError, 'byte budget'):
                decode_wavelet(payload[:-1])
            report = measure_emission(reference, {'wavelet': wavelet}, 7201)
            comparison = report['comparisons']['wavelet']
            self.assertLess(comparison['held_out_joint_nrmse'], .25)
            self.assertLess(np.linalg.norm(comparison['signed_flux_error_rgb']),
                            .10 * np.linalg.norm(report['reference_flux_rgb']))
            cdf = make_area_cdf(wavelet)
            self.assertEqual(cdf.shape, (GUIDE_SIZE**2,))
            self.assertEqual(cdf[-1], 1)
            probabilities = np.diff(cdf.astype(np.float64), prepend=0)
            self.assertTrue(np.all(probabilities > 0))
            np.testing.assert_array_equal(np.searchsorted(cdf, cdf - probabilities * .5, side='right'),
                                          np.arange(len(cdf)))

            write_room(root / 'room', panel)
            graph = root / 'wavelet-graph'
            metadata = export(root / 'room', root / 'wavelet.bin', graph)
            definition = json.loads((graph / 'main.lurender.json').read_text())
            exports = {f"{definition['id']}/{node['id']}" for node in definition['configurations'][0]['nodes']
                       if node['kind'] == 'Export'}
            self.assertEqual(exports, set(metadata['views'].values()))
            self.assertEqual(metadata['packed_lattice_bytes'], wavelet.values.size * 2)

    def test_equal_pooled_changes_expose_the_penumbra_regression(self):
        probes = [dict(id=f'{distance}-{stratum}', distance=distance, stratum=stratum,
                       raw_capture=f'fixture/{distance}.lurgcap', pixel=[index, 11])
                  for distance in DISTANCES for index, stratum in enumerate(STRATA)]
        reference = np.full((6, 3), [1., 0., 0.])
        reference_uncertainty = np.full((6, 3), [.05, 0., 0.])
        baseline = 2 * reference
        broadly_improved = 1.75 * reference
        regression = reference * np.array([[1.5], [3.], [1.5], [1.5], [1.5], [1.5]])
        first = paired_report(probes, reference, reference_uncertainty, baseline, broadly_improved,
                              dark=.001, limit=.4)
        second = paired_report(probes, reference, reference_uncertainty, baseline, regression,
                               dark=.001, limit=.4)
        self.assertEqual(first['signed_pooled_mean_change'], second['signed_pooled_mean_change'])
        self.assertEqual(first['signed_pooled_mean_change'], -.25)
        self.assertFalse(any(s['regressed_probes'] for s in first['strata']))
        near_penumbra = second['strata'][1]
        self.assertEqual(near_penumbra['signed_mean_change'], 1.)
        self.assertEqual(near_penumbra['regressed_probes'], ['near-penumbra'])
        failing = next(row for row in second['probes'] if row['id'] == 'near-penumbra')
        self.assertEqual(failing['raw_capture'], 'fixture/near.lurgcap')
        self.assertEqual(failing['pixel'], [1, 11])

    def test_geometric_strata_and_penumbra_edges(self):
        probes = list(make_probes(np.array([-.2, -.3, -.35]), np.array([.4, -.3, -.05]), 33))
        for distance in DISTANCES:
            self.assertEqual({p['stratum'] for p in probes if p['distance'] == distance}, set(STRATA))
        selected = probes[:33]
        measured = np.column_stack((np.linspace(1., 0., 33), np.zeros((33, 2))))
        unoccluded = np.array([[1., 0., 0.]] * 33)
        profile = penumbra(selected, measured, unoccluded, .001)
        self.assertEqual(profile['status'], 'resolved')
        self.assertAlmostEqual(profile['centre_50_metres'], selected[16]['point_world'][0])
        self.assertEqual(penumbra(selected, measured * 0, unoccluded, .001)['status'], 'unresolved')

    def test_native_probe_views_fit_the_editor_lens_and_cover_each_probe(self):
        lower, upper = np.array([-.2, -.3, -.35]), np.array([.4, -.3, -.05])
        probes = list(make_probes(lower, upper, 33))
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            write_room(root / 'room', Panel())
            prepare_native(root / 'room', root / 'native')
            for distance in DISTANCES:
                look_at, camera, *_ = (root / 'native' / distance / 'scene-v4.pbrt').read_text().splitlines()
                eye, target, _ = np.array(look_at.split()[1:], dtype=float).reshape(3, 3)
                field_of_view = float(camera.split('[')[1].rstrip(']'))
                self.assertLess(field_of_view, 120.)
                self.assertLess(eye[1], lower[1])
                half_span = (eye[1] - target[1]) * math.tan(math.radians(field_of_view / 2))
                offsets = np.array([probe['point_world'][0] - target[0] for probe in probes
                                    if probe['distance'] == distance])
                self.assertTrue(np.all(abs(offsets) < half_span))
                pixels = np.floor(128 * (offsets / half_span + 1) / 2)
                self.assertEqual(len(np.unique(pixels)), len(offsets))

    def test_haar_round_trip_and_defensive_proposal(self):
        rng = np.random.default_rng(9)
        values = rng.random((2, 8, 4, 3))
        transformed = haar_axis(haar_axis(values, 1), 2)
        self.assertTrue(np.allclose(haar_axis(haar_axis(transformed, 2, inverse=True), 1, inverse=True), values))
        for weights in (np.zeros((4, 4)), np.arange(16.).reshape(4, 4)):
            proposal = AreaProposal(weights)
            samples, density = proposal.sample(rng, 10000)
            self.assertAlmostEqual(proposal.mass.sum(), 1)
            np.testing.assert_array_equal(proposal.pdf(samples), density)
            self.assertGreaterEqual(density.min(), .1 / 4)
            np.testing.assert_array_equal(proposal.pdf(np.array([[-1.1, 0.], [0., 1.]])), [0., 0.])
        joint = verify_joint_proposal(lambda area, slope: np.ones((len(area), 3)), 19)
        self.assertAlmostEqual(joint['area_marginal_mass'], 1.)
        self.assertAlmostEqual(joint['slope_marginal_mass'], 1.)

    def test_table_reproduces_knots_and_applies_angular_support(self):
        panel = Panel()
        interpolator = LinearGrid(grid(panel, panel.emission, (2, 2, 8, 8)))
        area = panel.lower[[0, 8]] + 1 / 6
        peak = area @ panel.matrix.T + panel.offset[[0, 8]]
        knots = (2 * (np.arange(8) + .5) / 8 - 1) * .375
        slope = knots[np.argmin(abs(peak[..., None] - knots), axis=-1)]
        self.assertGreater(interpolator(area, slope).max(), 1.)
        np.testing.assert_allclose(interpolator(area, slope), panel.emission(area, slope), rtol=1e-6)
        np.testing.assert_array_equal(interpolator(area, np.array([[1., 0.], [0., -1.]])), np.zeros((2, 3)))

    def test_native_decoder_checks_route_and_complete_counts(self):
        from hashlib import sha256

        def capture(flags, submitted, samples):
            header = bytearray(256)
            header[:8] = b'LURGCAP\0'
            struct.pack_into('<12I', header, 8, 1, 256, 16, flags, 2, 2, 4, submitted, 0, 5, 8, 2048)
            header[64:96] = b'a' * 32
            header[96:128] = b'b' * 32
            struct.pack_into('<16f', header, 128, *np.eye(4).ravel())
            return header + struct.pack('<fffI', .2, 0., 0., samples) * 4

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            payload = capture(0, 4, 4)
            path = root / 'native.lurgcap'
            path.write_bytes(payload)
            spec = dict(path=path.name, sha256=sha256(payload).hexdigest(), package_identity=(b'a' * 32).hex(),
                        scene_identity=(b'b' * 32).hex(), output_resource=5, accumulation_pass=8)
            _, metadata = read_capture(root, spec)
            self.assertEqual(project([-.5, .5, .5], metadata), [0, 0])
            with self.assertRaisesRegex(ValueError, 'output_resource'):
                read_capture(root, dict(spec, output_resource=6))
            path.write_bytes(capture(1, 3, 3))
            with self.assertRaisesRegex(ValueError, 'complete'):
                read_capture(root, spec)


if __name__ == '__main__':
    unittest.main()
