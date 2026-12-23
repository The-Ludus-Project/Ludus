"""Checks of the finite-slab comparator, the committed sweep and the constants shared with the renderer."""

import json
from math import pi
from pathlib import Path
import unittest

import skin_slab_fit as fit

ASSETS = Path(__file__).resolve().parents[2] / "docs/assets/renderer"
SWEEP = ASSETS / "reference-skin-slab-sweep.json"
# The sweep rounds to six decimals.
ROUNDING = 2e-6


class SkinSlabFitTest(unittest.TestCase):
    def setUp(self):
        self.sweep = json.loads(SWEEP.read_text(encoding="utf-8"))
        self.cells = [dict(zip(self.sweep["columns"], row)) for row in self.sweep["cells"]]
        self.constants = fit.read_constants()

    def test_committed_sweep_uses_the_shared_constants(self):
        self.assertEqual(self.sweep["constants"], self.constants)
        for cell in self.cells:
            with self.subTest(cell=cell):
                colour = cell["baseColour"]
                fractions = fit.evaluate_fit(self.constants, colour, cell["opticalDepth"])
                for value, side in zip(fractions, ("reflected", "transmitted")):
                    error = fit.NORMAL_TRANSMISSION * colour * value - cell[side]
                    self.assertAlmostEqual(error, cell[f"{side}Error"], delta=ROUNDING)

    def test_errors_stay_within_the_tolerance_outside_the_energy_bound(self):
        bounded = [cell for cell in self.cells if cell["energyBounded"]]
        self.assertGreaterEqual(min(cell["baseColour"] for cell in bounded), 0.85)
        for cell in self.cells:
            if not cell["energyBounded"]:
                with self.subTest(cell=cell):
                    self.assertLessEqual(abs(cell["reflectedError"]), fit.TOLERANCE)
                    self.assertLessEqual(abs(cell["transmittedError"]), fit.TOLERANCE)

    def test_comparator_matches_the_independent_random_walks(self):
        # renderer-systems.md, "Finite-slab correction": radiance at E = 3 from MeasurePlaneParallelSlab.
        for albedo, depth, radiance in ((0.8, 1, 0.157392), (0.95, 10, 0.488938)):
            reflected, _, _ = fit.measure_slab(albedo, depth)
            self.assertAlmostEqual(reflected, radiance * pi / 3, delta=1e-3)

    def test_conservative_slab_keeps_its_power(self):
        for depth in (0.5, 5):
            _, _, power = fit.measure_slab(1.0, depth)
            self.assertAlmostEqual(power, 1, delta=1e-4)

    def test_deep_slab_reaches_the_half_space(self):
        albedo = 0.9
        reflected, transmitted, _ = fit.measure_slab(albedo, 40)
        self.assertAlmostEqual(reflected, albedo * fit.compute_axial_h(albedo) ** 2 / 8, delta=1e-4)
        self.assertLess(transmitted, 1e-6)

    def test_base_colour_and_albedo_are_inverse(self):
        # Chandrasekhar's H(1) for conservative isotropic scattering.
        self.assertAlmostEqual(fit.compute_axial_h(1.0), 2.90781, delta=1e-4)
        for albedo in (0.1, 0.8, 0.99):
            self.assertAlmostEqual(fit.compute_albedo(fit.compute_base_colour(albedo)), albedo, delta=1e-6)


if __name__ == "__main__":
    unittest.main()
