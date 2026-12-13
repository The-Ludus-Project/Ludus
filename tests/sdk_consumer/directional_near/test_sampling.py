"""Run with python tests/sdk_consumer/directional_near/test_sampling.py (NumPy 2)."""

from dataclasses import replace
import unittest

import numpy as np

from compare_sampling import (
    PAGE,
    PAGE_LIMIT,
    PAGE_STEP,
    View,
    choose_end,
    demand,
    pitch_sweep,
    replay,
)
from contact import contact, thin_blocker
from shadow_maps import END, NEAR, STEP, WHOLE, Doorway, stabilized, whole
from static_far import evaluate_static, resolve


class DirectionalSampling(unittest.TestCase):
    def test_replay_anchors(self):
        sun = Doorway()
        tile = stabilized(sun, (0, -3, 2))
        self.assertAlmostEqual(tile.du * sun.length, 0.1325825, places=6)
        self.assertAlmostEqual(whole(sun).du * sun.length, 17.66430, places=5)
        self.assertTrue(tile.fits(END, 1.35))
        self.assertFalse(tile.fits(16, 1.35))
        self.assertEqual(tile, stabilized(sun, (0.01, -3, 2)))
        for side in (1, -1):
            scene = Doorway(side=side, rise=0.05, wall=1500 * side, base=74)
            near = stabilized(scene, (0, -3, 2))
            self.assertAlmostEqual(near.du * scene.length / scene.rise, 1.87734, places=5)
            for y, expected in ((-1, 0), (0, 1)):
                self.assertEqual(scene.visible(0, y), expected)
                self.assertAlmostEqual(float(near.sample(scene, 0, y)), expected)
                self.assertAlmostEqual(float(whole(scene).sample(scene, 0, y)), 1)
            self.assertAlmostEqual(float(near.sample(replace(scene, opaque=False), 0, -1)), 1)
        self.assertEqual(tile.sample(Doorway(rise=1.5), 0, 0), 0)

    def test_split_crossing(self):
        poses = []
        for distance, value in ((9, 0), (10, 3), (11, 144), (12, 255), (16, 255)):
            poses.append((View((0, distance - 1, 2), -1), Doorway(), value / 255))
            poses.append((View((0, distance, 2), 0), Doorway(-1), 1))
        report = replay(poses)
        self.assertLess(report["sdk_delta"]["maximum"], 1 / 255)
        for axis in ("x", "y"):
            self.assertEqual(report["bands"]["middle"][0][axis], report["bands"]["shipped"][0][axis])
        self.assertLess(report["bands"]["shifted"][12]["mean"], report["bands"]["shipped"][12]["mean"])
        self.assertTrue(any(frame["shelf"] for frame in report["frames"]))
        self.assertTrue(any(frame["fallback"] for frame in report["frames"]))

    def test_equal_budget_and_page_turnover(self):
        budget = WHOLE**2 + NEAR**2
        self.assertEqual(budget, WHOLE**2 + PAGE_LIMIT * PAGE**2)
        self.assertEqual(budget, WHOLE * (WHOLE * 3 // 4) + 2 * NEAR**2)
        y = np.arange(PAGE_LIMIT + 1) * PAGE_STEP * PAGE
        points = np.stack((np.zeros_like(y), y, np.zeros_like(y)))
        mask, requests, loaded, missing = demand(Doorway(), points, set())
        self.assertEqual(len(requests), PAGE_LIMIT + 1)
        self.assertEqual(len(loaded), PAGE_LIMIT)
        self.assertEqual(missing, PAGE_LIMIT + 1)
        self.assertEqual(mask.sum(), PAGE_LIMIT)
        self.assertEqual(demand(Doorway(), points, loaded)[-1], 1)
        self.assertEqual(choose_end(np.array([])), END)
        self.assertEqual(choose_end(np.arange(1, 101)), 20)

    def test_alignment_and_bias(self):
        sweep = pitch_sweep()
        self.assertEqual(sweep[0]["stable"], sweep[0]["warp"])
        self.assertTrue(any(row["in_view"] for row in sweep))
        self.assertTrue(all(row["stable"]["drift"] == 0 for row in sweep))
        self.assertGreater(max(row["warp"]["drift"] for row in sweep), STEP)
        for gap in (0, 0.002):
            result = contact(0.55, gap)
            for name in ("caster", "plane"):
                self.assertEqual(result[name]["false_shadow"], 0)
                self.assertGreater(result[name]["detach"], 0)
                self.assertEqual(result[name]["overlap"][-1], 1)
        coverage = thin_blocker()
        self.assertGreater(coverage["centre"]["missed"], 0)
        self.assertEqual(coverage["interval"]["missed"], 0)
        self.assertGreater(coverage["equal_bytes"]["flicker"], 0)

    def test_static_intervals_and_invalidation(self):
        result = evaluate_static()
        self.assertLess(result["tree_bytes"], result["flat_bytes"])
        self.assertEqual(result["grid_mae"], 0)
        self.assertGreater(result["moving_mae"], 0)
        scene = Doorway()
        self.assertEqual(resolve(scene, scene, 0, 1), 0)
        self.assertEqual(resolve(scene, Doorway(side=-1), 0, 1), 1)
        self.assertEqual(resolve(scene, Doorway(opaque=False), 0, 1), 1)


if __name__ == "__main__":
    unittest.main()
