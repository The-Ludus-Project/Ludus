import struct
import unittest

import benchmark_transparency as trial


class CrossingSheetsTests(unittest.TestCase):
    def test_coplanar_center_and_partial_coverage(self):
        for x, expected, rgb in [(12, [2], (.5, 0, 0)), (22, [2, 3], (.5, 0, .25)),
                                 (37, [3], (0, 0, .5))]:
            hits, _ = trial.fragments(trial.sheets(), x, 46)
            self.assertEqual([h[1] for h in hits], expected)
            self.assertEqual(trial.over(h[2] for h in hits)[0], rgb)
        hits, _ = trial.fragments(trial.sheets(), 22, 46)
        self.assertEqual(trial.over(h[2] for h in reversed(hits))[0], (.25, 0, .5))
        for permutation in range(3):
            order = trial.submission(trial.sheets(), permutation)
            self.assertEqual(trial.expected_ids(hits, order, 'fixed', 1), (2,))
            self.assertEqual(len(hits) - 1, 1)

    def test_crossing_and_blocker(self):
        for x, identities in [(10, [0, 1]), (48, []), (80, [1, 0])]:
            hits, background = trial.fragments(trial.sheets(), x, 18)
            self.assertEqual([hit[1] for hit in hits], identities)
            self.assertEqual(background, trial.OPAQUE if x == 48 else trial.BLACK)
        self.assertEqual(trial.fragments((), 0, 0), ([], trial.BLACK))

    def test_pool_and_fair_share_conserve_capacity(self):
        counts = [7, 5, 1, 0]
        self.assertEqual(trial.allocate(counts, 2, 'fixed'), [2, 2, 1, 0])
        self.assertEqual(trial.allocate(counts, 2, 'pool'), [7, 1, 0, 0])
        self.assertEqual(trial.allocate(counts, 2, 'variable'), [4, 3, 1, 0])
        self.assertEqual(trial.allocate(counts, 8, 'tail'), [3, 3, 1, 0])
        self.assertEqual(trial.allocate(counts, 4, 'variable'), counts)

    def test_bad_counts_or_unmapped_output_reject_even_over_black(self):
        width = trial.WIRE['TILE_WIDTH']
        raw = [(0., 0., 0., 1.)] * width
        display = bytes([0, 0, 0, 255]) * width
        controls = tuple(word for i in range(width) for word in (0, 3 * width + i, 0))
        scratch = controls + (0,) * width
        arguments = ((), width, 1, [], 'fixed', 1, raw)
        result, _, _ = trial.audit(*arguments, display, scratch)
        self.assertEqual(result['max_rgb'], 0)
        with self.assertRaisesRegex(ValueError, 'count/range'):
            trial.audit(*arguments, display, (1,) + scratch[1:])
        with self.assertRaisesRegex(ValueError, 'tone map'):
            trial.audit(*arguments, bytes([255]) + display[1:], scratch)

    def test_layered_winner_must_come_from_the_discarded_tail(self):
        width = trial.WIRE['TILE_WIDTH']
        scene = (trial.Sheet((0, 0, width, 1), 1, (.5, 0., 0., .5)),
                 trial.Sheet((0, 0, width, 1), 2, (0., 0., .5, .5)))
        raw = [(.5, 0., .5, 1.)] * width
        display = bytes([85, 0, 85, 255]) * width
        controls = tuple(word for i in range(width) for word in (2, 3 * width + 2*i, 1))
        scratch = controls + (0, 1) * width
        arguments = (scene, width, 1, [0, 1], 'layered', 2, raw, display)
        result, _, _ = trial.audit(*arguments, scratch, samples=1)
        self.assertEqual(result['overflow'], width)
        with self.assertRaisesRegex(ValueError, 'non-tail winner'):
            trial.audit(*arguments, scratch[:-1] + (0,), samples=1)

    def test_sheet_wire_order_is_independent_of_identity(self):
        scene = trial.sheets()
        order = trial.submission(scene, 1)
        encoded = trial.encode(scene, 96, 56, 'pool', 2, order)
        vectors = list(struct.iter_unpack('<4f', encoded))
        self.assertEqual([v[3] for v in vectors[5::3]], order)
        self.assertEqual([v for v in vectors[6::3]], [item.color for item in scene])


class ApproximationTests(unittest.TestCase):
    def test_interleaved_batch_preserves_transmission_but_changes_rgb(self):
        batches = trial.controls.batch_comparison(trial.over, trial.error)
        self.assertEqual(batches['AAB-AB']['error'], 0)
        self.assertEqual(batches['ABA-AB']['error'], .125)
        self.assertGreater(batches['ABA-BA']['error'], 0)
        self.assertTrue(all(row['transmission_error'] == 0 for row in batches.values()))

    def test_same_alpha_tail_can_hide_color_order(self):
        left, right = [trial.fragments(trial.sheets(), x, 46)[0] for x in (60, 68)]
        a, b = [trial.over(h[2] for h in hits) for hits in (left, right)]
        self.assertEqual(a[1], b[1])
        self.assertGreater(trial.error(a[0], b[0]), .25)
        self.assertEqual(left[:3], right[:3])

    def test_uncompressed_curve_and_merge_match_the_oracle(self):
        hits, _ = trial.fragments(trial.sheets(), 71, 25)
        exact = trial.over(h[2] for h in hits)
        self.assertEqual(trial.controls.merge_layers(hits[::-1], len(hits), trial.over), exact)
        rgb, leak = trial.controls.compress_visibility(hits[::-1], len(hits))
        self.assertEqual(leak, 0)
        self.assertLess(trial.error(rgb, exact[0]), 1e-12)

    def test_moments_separate_quantization_from_lost_tie_information(self):
        hits, _ = trial.fragments(trial.sheets(), 22, 46)
        values = trial.controls.power_moments(hits)
        self.assertEqual(values, trial.controls.power_moments(hits[::-1]))
        reconstruction, quantization = trial.controls.transmittance_errors(hits, values, values)
        self.assertGreaterEqual(reconstruction, .25)
        self.assertEqual(quantization, 0)

    def test_shared_masks_lose_the_rear_half_alpha_layer(self):
        hits, _ = trial.fragments(trial.sheets(), 10, 18)
        def sample(a, b):
            return trial.controls.visibility_sample(hits, [a, b], trial.BLACK, 0, trial.over)
        self.assertEqual(sample(.75, .25), (0., 0., 1.))
        self.assertEqual(sample(.25, .25), (1., 0., 0.))
        self.assertEqual(sample(.75, .75), trial.BLACK)


if __name__ == '__main__':
    unittest.main()
