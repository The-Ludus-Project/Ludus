"""Deterministic checks for the offline skin slab comparison."""

from math import exp, expm1
from random import Random
import unittest

import skin_slab_walks as walks


class SlabWalkTests(unittest.TestCase):
    def test_weighted_cosine_moments_recover_isotropic_scattering(self):
        for sign in (-1, 1):
            samples = [walks.sample_direction((i + 0.5) / 1000, sign) for i in range(1000)]
            self.assertEqual(sum(mu * sign > 0 for mu, _ in samples), 600)
            for power, expected in enumerate((1, 0, 1 / 3)):
                moment = sum(weight * mu**power for mu, weight in samples) / len(samples)
                self.assertAlmostEqual(moment, expected, places=6)

    def test_opposite_first_collision_and_weighted_return(self):
        # In optical depth 5, start at 2 on the near half and scatter
        # towards the far side with cosine 0.5. Cross the midpoint, then
        # choose the new nearest face with cosine 1 and escape there.
        first = expm1(-2) / expm1(-2.5)
        draws = iter([first, 0, 0.8, -expm1(-2), 0, 0, -expm1(-3)])
        batch = walks.Batch()
        walks.trace(batch, draws.__next__, walks.SLABS[2], True, 1)
        self.assertEqual((batch.flights, batch.front, batch.rear), (3, 0, 1))
        self.assertAlmostEqual(batch.peak, 1.25)
        self.assertAlmostEqual(batch.reflected, walks.PHASE_SCORE * (exp(-2) + 1.25 * exp(-3)))
        self.assertAlmostEqual(batch.transmitted, walks.PHASE_SCORE * (exp(-3) + 1.25 * exp(-2)))

    def test_ballistic_and_absorbed_paths_score_no_scattered_radiance(self):
        for biased in (False, True):
            draws = iter([-expm1(-2), -expm1(-0.5), 0.5])
            batch = walks.Batch()
            walks.trace(batch, draws.__next__, walks.SLABS[1], biased, 2, albedo=0)
            self.assertEqual((batch.flights, batch.front, batch.rear), (2, 0, 1))
            self.assertEqual((batch.reflected, batch.transmitted), (0, 0))

    def test_error_uses_independent_trial_means_and_reference_uncertainty(self):
        def trial(count, value):
            batch = walks.Batch(walks=count, reflected=value * count, transmitted=value * count)
            return dict(seconds=1.0, **vars(batch))

        reference = walks.summarize([trial(10, 0.999), trial(10, 1.001)])
        result = walks.summarize([trial(8, 1.002), trial(12, 1.004)], reference)
        reflected = result["reflected"]
        self.assertAlmostEqual(reflected["mean"], 1.003)
        self.assertAlmostEqual(reflected["se"], 0.001)
        self.assertAlmostEqual(reflected["rmse"] ** 2, 0.000010)
        self.assertAlmostEqual(reflected["combinedSEs"], 3 / 2**0.5)
        with self.assertRaisesRegex(ValueError, "reference SE"):
            walks.summarize([trial(10, 0.8), trial(10, 1.2)])
        with self.assertRaisesRegex(ValueError, "combined SEs"):
            walks.summarize([trial(10, 1.02), trial(10, 1.021)], reference)

    def test_red_channel_matches_existing_thin_slab_fixture(self):
        # MeasurePlaneParallelSlab at 5 mm, 200/m, albedo 0.8 and 3 W/m².
        for biased in (False, True):
            batch = walks.Batch()
            walks.trace(batch, Random(2541).random, walks.SLABS[1], biased, 65536, albedo=0.8)
            self.assertAlmostEqual(batch.reflected / batch.walks, 0.157392, delta=0.005)
            self.assertAlmostEqual(batch.transmitted / batch.walks, 0.141431, delta=0.005)


if __name__ == "__main__":
    unittest.main()
