"""Fast numerical checks independent of a device or a previous capture."""

import json
import math
import unittest

from diffusion import fit, predict_spread, response
from fixtures import CONTROLS, RADII, ROOT, make_scene
from verify import noise_error, validate


class SkinStudyTests(unittest.TestCase):
    def test_flat_is_unidentifiable(self):
        self.assertEqual(response(0, .001), response(0, .002))
        with self.assertRaises(ValueError):
            fit({0: 1.66})

    def test_invert_against_midpoint_quadrature(self):
        # Direct radial quadrature instead of the closed-form mass and moment.
        for distance in CONTROLS["base"][1]:
            observations = {}
            for radius in RADII.values():
                if radius == 0:
                    continue
                mass = first = 0
                for i in range(4096):
                    r = math.sqrt(2) * radius * (i + .5) / 4096
                    density = math.exp(-r / distance) + math.exp(-r / (3 * distance))
                    mass += density
                    first += density * (1 - .5 * (r / radius) ** 2)
                observations[radius] = 1 + 2 / 3 * first / mass
            self.assertAlmostEqual(fit(observations) / distance, 1, delta=.001)
            self.assertGreater(noise_error(observations, distance), .05)

    def test_independent_spot_prediction(self):
        self.assertGreater(predict_spread(.002), predict_spread(.001))
        self.assertLess(predict_spread(.002), .01)

    def test_roughness_changes_the_surface_fixture(self):
        base = make_scene("cheek", "spot", "base", True)
        self.assertNotEqual(base, make_scene("cheek", "spot", "rough", True))

    def test_reject_cross_talk_and_failed_holdout_even_under_optimization(self):
        evidence = ROOT / "docs/assets/renderer/reference-skin-bust/input-study.json"
        for key, metric in (("cheek-far", "peak"), ("forehead-rough", "spread"), ("flat-base", "predicted")):
            with self.subTest(key=key, metric=metric):
                result = json.loads(evidence.read_text())["cpu"]
                validate(result)
                spot = result["spots"][key]
                if metric == "peak":
                    spot[metric] *= 2
                else:
                    spot[metric][0] *= 2
                with self.assertRaises(ValueError):
                    validate(result)


if __name__ == "__main__":
    unittest.main()
