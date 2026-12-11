"""Regression controls for the offline compact strand comparison."""
from dataclasses import replace
from fractions import Fraction
import unittest
from unittest.mock import patch

import benchmark_strand_intersections as strand


class StrandIntersectionsTests(unittest.TestCase):
    def test_compare_geometry_and_count_triangles(self):
        rows = {result["probe"]: result for result in strand.run()}
        for row in rows.values():
            self.assertEqual(row["missed_intervals"], 0, row["probe"])
            self.assertLess(row["max_side_residual"], 1e-25, row["probe"])
        side = rows["straight_side"]
        self.assertEqual(rows["straight_side_rotated"]["closest_hit"], side["closest_hit"])
        self.assertEqual(side["closest_hit"]["tangent"], (0, 1, 0))
        self.assertAlmostEqual(side["closest_hit"]["signed_offset"], -0.6)
        self.assertEqual(side["proxy_4_sides"]["triangle_count"], 12)
        self.assertEqual(side["proxy_8_sides"]["triangle_count"], 28)
        self.assertEqual(rows["outside_tangency"]["all_hit_distances"], [])
        self.assertEqual(rows["tangent"]["all_hit_distances"], [2])
        self.assertTrue(rows["axial_cap"]["closest_hit"]["is_cap"])
        self.assertEqual(rows["axial_cap"]["closest_hit"]["normal"], (0, 0, -1))

    def test_interval_isolation_preserves_roots_and_endpoints(self):
        coefficients = strand.multiply_polynomials(
            (Fraction(-1, 2), Fraction(1)), (Fraction(-1, 2), Fraction(1)))
        coefficients = strand.multiply_polynomials(coefficients, (Fraction(0), Fraction(-1), Fraction(1)))
        intervals, _, is_resolved = strand.retain_intervals(coefficients)
        self.assertTrue(is_resolved)
        for root in (Fraction(0), Fraction(1, 2), Fraction(1)):
            self.assertTrue(any(lower <= root <= upper for lower, upper in intervals), root)

    def test_budget_exhaustion_and_continuum_are_explicit(self):
        self.assertEqual(strand.retain_intervals((Fraction(-1), Fraction(2)), max_nodes=1), ((), 1, False))
        self.assertEqual(strand.retain_intervals((Fraction(0),)), ((), 0, False))

    def test_near_bound_exposes_farther_crossing(self):
        cases = {probe.name: probe for probe in strand.controls()}
        full, _, _ = strand.compare_intervals(cases["double_crossing"])
        far, _, _ = strand.compare_intervals(cases["double_crossing_after_near"])
        self.assertEqual(len(full), 4)
        self.assertEqual(full[2:], far)
        cut = replace(cases["double_crossing"], near=Fraction(4), far=Fraction(5))
        oracle, candidate, _ = strand.compare_intervals(cut)
        self.assertEqual(oracle, far[:1])
        self.assertEqual([hit.distance for hit in candidate], [far[0].distance])
        self.assertEqual(candidate[0].tangent, far[0].tangent)
        self.assertEqual(candidate[0].normal, far[0].normal)
        self.assertEqual(candidate[0].signed_offset, far[0].signed_offset)

        original = strand.retain_intervals

        def reverse_intervals(polynomial):
            intervals, nodes, is_resolved = original(polynomial)
            return tuple(reversed(intervals)), nodes, is_resolved

        with patch.object(strand, "retain_intervals", reverse_intervals):
            _, reversed_candidate, _ = strand.compare_intervals(cut)
        self.assertEqual(reversed_candidate, candidate)


if __name__ == "__main__":
    unittest.main()
