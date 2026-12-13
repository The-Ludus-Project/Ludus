"""Order-resolved normal-view detector checks for the narrow-spot slab."""

from math import exp, expm1, pi
from statistics import mean
import unittest
from unittest.mock import patch

import skin_narrow_spot_transport as transport


class DirectionalSkinTests(unittest.TestCase):
    def trace_two_collisions(self, start_x, lateral_step):
        # Enter along +z. Scatter along -x at depth 0.1, then exit the front.
        draws = iter([-expm1(-0.1), 0, 0.5, 0.5, -expm1(-lateral_step), 0, 0, 0, -expm1(-1)])
        with patch.object(transport, "sample_aperture", return_value=(start_x, 0)), \
                patch.object(transport, "Random") as generator:
            generator.return_value.random.side_effect = draws
            return transport.run_directional_batch(1, 1, 1, 1, 0)

    def test_only_second_collision_contributes_to_lost_directionality(self):
        moment, difference, energy, first, higher_moment, higher_difference = self.trace_two_collisions(0.01, 0.03)
        score = transport.NORMAL_TRANSMISSION * exp(-0.1) / (4 * pi)
        self.assertAlmostEqual(first, score)
        self.assertAlmostEqual(energy, 2 * score)
        self.assertAlmostEqual(moment / energy, -0.005)
        self.assertAlmostEqual(difference, 0)
        self.assertAlmostEqual(higher_moment / energy, -0.01)
        self.assertAlmostEqual(higher_difference / energy, -0.5)

    def test_later_collision_outside_disk_does_not_enter_either_profile(self):
        moment, difference, energy, first, higher_moment, higher_difference = self.trace_two_collisions(0.01, 0.6)
        self.assertAlmostEqual(energy, first)
        self.assertAlmostEqual(moment / energy, 0.01)
        self.assertAlmostEqual(difference, first)
        self.assertEqual((higher_moment, higher_difference), (0, 0))

    def test_directional_error_divides_by_pooled_all_order_energy(self):
        # Unequal batch energies distinguish the pooled ratio from a mean of ratios.
        with patch.object(transport, "bulk_coefficients", return_value=(1, 0)), \
                patch.object(transport, "run_directional_batch", side_effect=[
                    (0, 0, energy, 0, 5e-8, -5e-7)
                    for energy in (0.0005, 0.0015) * transport.BATCH_COUNT
                ]):
            _, _, measurements, _ = transport.run_directional_condition((0, 0, 1))
        _, _, shift, imbalance, energy = measurements
        self.assertAlmostEqual(mean(shift), 0.00005)
        self.assertAlmostEqual(mean(imbalance), -0.0005)
        self.assertAlmostEqual(mean(energy), 0.001)


if __name__ == "__main__":
    unittest.main()
