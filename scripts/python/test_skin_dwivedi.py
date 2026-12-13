"""Numerical controls for the offline slab study."""

from math import atanh, exp, log, log1p, pi
import unittest

import skin_dwivedi as slab


class DwivediTests(unittest.TestCase):
    def setUp(self):
        self.beta = slab.solve_stretch(slab.ALBEDO)

    def test_guide_angle_integrates_to_one_and_inverts_the_cdf(self):
        beta = self.beta
        self.assertAlmostEqual(slab.ALBEDO * atanh(beta) / beta, 1)
        count = 8192
        mass = sum(slab.ALBEDO / (1 - beta * ((2 * i + 1) / count - 1))
                   for i in range(count)) / count
        self.assertAlmostEqual(mass, 1, places=8)
        for u in (0, 0.02, 0.5, 0.92, 1):
            mu = slab.guided_cosine(u, beta)
            expected = slab.ALBEDO * log((1 + beta) / (1 - beta * mu)) / (2 * beta)
            self.assertAlmostEqual(expected, u)

    def test_physical_direction_mean_and_frame(self):
        for slope in (0, 0.9):
            self.assertEqual(slab.phase_cosine(0, slope), -1)
            mean = sum(slab.phase_cosine((i + 0.5) / 4096, slope) for i in range(4096)) / 4096
            self.assertAlmostEqual(mean, slope / 3, places=6)
            for axis in ((0, 0, -1), (0, 0, 1), (0.6, 0, 0.8), (0, -1, 0)):
                for mu in (-1, -0.2, 0, 0.8, 1):
                    vector = slab.turn(axis, mu, pi / 3)
                    self.assertAlmostEqual(sum(x*x for x in vector), 1)
                    self.assertAlmostEqual(sum(a*b for a, b in zip(axis, vector)), mu)

    def test_guide_collision_and_terminal_tail_exhaust_the_direction_mass(self):
        for mu in (-0.8, 0, 0.9):
            rate = 1 - self.beta * mu
            angular = slab.ALBEDO / rate
            boundary = 1.25
            step = boundary / 4096
            lengths = [(i + 0.5) * step for i in range(4096)]
            mass = sum(exp(-t) * slab.relative_density("dwivedi", mu, t, False, self.beta)
                       for t in lengths) * step
            tail = exp(-boundary) * slab.relative_density("dwivedi", mu, boundary, True, self.beta)
            self.assertAlmostEqual(tail, angular * exp(-rate * boundary))
            self.assertAlmostEqual(mass + tail, angular, places=8)

    def test_nearest_mixture_reproduces_original_isotropic_law(self):
        for mu, expected in ((-0.1, 0.4), (0.1, 0.6)):
            guide = slab.relative_density("nearest", mu, 1.2, True, 0)
            self.assertAlmostEqual((1 - slab.GUIDE_SHARE + slab.GUIDE_SHARE * guide) / 2, expected)

    def test_mixed_step_compensates_both_branches_and_faces(self):
        for depth, near in ((0.25, -1), (0.75, 1)):
            for unit in (0.05, 0.8):
                for flight in (0.02, 0.9999):
                    draw = iter([unit, 0.91, 0.23, flight]).__next__
                    direction, travel, escapes, ratio = slab.sample_step(
                        draw, "dwivedi", 0.9, self.beta, (0, 0, 1), depth)
                    z = direction[2]
                    self.assertEqual(escapes, flight > 0.5)
                    rate = 1 - self.beta * near * z
                    if escapes:
                        self.assertAlmostEqual(depth + z * travel, 1 if z > 0 else 0)
                    else:
                        self.assertAlmostEqual(travel, -log1p(-flight) / (rate if unit < 0.2 else 1))
                    analog = (1 + 0.9 * z) * exp(-travel)
                    guide = slab.ALBEDO / rate * exp(-rate * travel)
                    if not escapes:
                        guide *= rate
                    self.assertAlmostEqual(ratio, analog / (0.8 * analog + 0.2 * guide))

    def test_ballistic_and_grazing_flights(self):
        for method in slab.METHODS:
            self.assertEqual(slab.walk(lambda: 0.99, method, 0, self.beta), (1, 1, 1, None))
        draw = iter([0.5, 0, 0.5]).__next__
        vector, travel, escapes, weight = slab.sample_step(draw, "ordinary", 0, 0, (0, 0, 1), 0.5)
        self.assertFalse(escapes)
        self.assertEqual(vector[2], 0)
        self.assertAlmostEqual(travel, log(2))
        self.assertEqual(weight, 1)

    def test_report_keeps_independent_reference_uncertainty_and_raw_variance(self):
        def rows(values):
            return [dict(paths=100, seconds=1, preparation=0, p99Flights=3, maxFlights=5,
                         sums=dict.fromkeys(slab.SCORES, value)) for value in values]

        baseline = slab.report(rows([49.9, 50.1]))
        self.assertAlmostEqual(baseline["escape"]["se"], 0.001)
        candidate = slab.report(rows([50, 51]), baseline)
        self.assertAlmostEqual(candidate["escape"]["variance"], 0.00005)
        self.assertAlmostEqual(candidate["escape"]["combinedSEs"], 0.005 / (0.005**2 + 0.001**2)**0.5)
        with self.assertRaisesRegex(ValueError, "increase the number"):
            slab.report(rows([49, 51]))
        with self.assertRaisesRegex(ValueError, "check the sampling"):
            slab.report(rows([75, 76]), baseline)


if __name__ == "__main__":
    unittest.main()
