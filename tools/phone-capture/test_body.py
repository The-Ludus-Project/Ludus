"""Core tests use only Python. Opt in to the encoded fixture and native H5 gate."""

import copy
import math
import os
from pathlib import Path
import tempfile
import unittest

from body import Camera, LANDMARKS, bake, rig
from capture import read, solve
from fixture import FLOOR, RATE, SIZE, author, generate, settings
from markers import track
from replay import rotation, seek, sole


def observed():
    # Use a nonzero presentation time and an independent path through the manual provider.
    camera = Camera(FLOOR)
    frames = []
    for i in range(0, 61, 3):
        pose = author(i / RATE)
        points = {}
        for name in LANDMARKS:
            point = pose[name][1]
            points[name] = [*camera.project(point), point[2], 1]
        frames.append(dict(pts=90000 + i * 4500, joints=points))
    return dict(settings(), size=SIZE, calibration=FLOOR, frames=frames, timeBase=[1, 90000], edits={})


class BodyTake(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.take = observed()

    def setUp(self):
        self.doc = copy.deepcopy(self.take)
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.output = Path(temporary.name) / "motion.json"

        executable = os.environ.get("LUDUS_INSPECT_HUMAN")
        self.inspector = Path(executable) if executable else None

    def test_h5_replay(self):
        solve(self.doc, self.output, inspector=self.inspector)
        motion = read(self.output)
        self.assertEqual(motion["rig"], "ludus/neutral-adult/rig")
        self.assertAlmostEqual(motion["travel"][0] * rig.LEG, 0.09)
        self.assertEqual(len(motion["rootOffsets"]), 61)
        original = seek(motion, 0.675)
        for time in (3, 2.7, 1.8, 0.75, 0):
            pose = seek(motion, time)
            expected = author(time)
            for joint in LANDMARKS:
                self.assertLess(math.dist(pose[joint][1], expected[joint][1]), 0.001, joint)
            self.assertLess(math.dist(sole(pose, "right"), sole(expected, "right")), 0.001)
        self.assertEqual(original, seek(read(self.output), 0.675))
        self.assertEqual(seek(motion, 0), seek(motion, -1))
        self.assertEqual(seek(motion, 3), seek(motion, 5))
        self.assertEqual(self.output.read_bytes(), bake(self.doc, True)[0])

    def test_overhead_reach(self):
        camera = Camera(FLOOR)
        last = len(self.doc["frames"]) - 1
        for i, frame in enumerate(self.doc["frames"]):
            angle = math.radians(132) * i / last
            pose = rig.pose({"left-shoulder": rig.turn(x=angle)}, (0, -0.048, 0))
            for name in LANDMARKS:
                point = pose[name][1]
                frame["joints"][name] = [*camera.project(point), point[2], 1]
        solve(self.doc, self.output, inspector=self.inspector)
        motion = read(self.output)
        end = seek(motion, motion["durationSeconds"])
        for joint in ("left-elbow", "left-wrist"):
            self.assertLess(math.dist(end[joint][1], pose[joint][1]), 1e-6)

    def test_large_rotation_axes(self):
        for axis in ((1, 0, 0), (0, 1, 0), (0, 0, 1), rig.normalize((-2, 1, 3))):
            for angle in (math.pi, -2.5, 2.5):
                frame = rig.rotate_about(axis, angle)
                rebuilt = rotation(rig.to_quaternion(frame))
                for actual, expected in zip(rebuilt, frame):
                    self.assertLess(math.dist(actual, expected), 1e-6)

    def test_bad_candidate_keeps_clip(self):
        solve(self.doc, self.output)
        saved = self.output.read_bytes()
        for edits in (dict(floorMetres=-1), dict(path=[[0, 8, 0, 0]]), dict(path=[[0, 0, 0, float("nan")]])):
            self.doc["edits"] = edits
            with self.assertRaises(ValueError):
                solve(self.doc, self.output)
            self.assertEqual(self.output.read_bytes(), saved)
        self.doc["edits"] = {}
        with self.assertRaises(OSError):
            solve(self.doc, self.output, inspector=self.output.parent / "absent")
        self.assertEqual(self.output.read_bytes(), saved)

    def test_variable_rate_and_gaps(self):
        frames = self.doc["frames"]
        frames[4]["pts"] += 900
        frames.insert(5, copy.deepcopy(frames[4]))
        frames[5]["pts"] += 900
        frames[5]["joints"]["right-ankle"][1] = SIZE[1]
        frames[5]["joints"]["left-elbow"][3] = 0.1
        _, flags = bake(self.doc, True)
        self.assertIn([frames[5]["pts"], "right-ankle", "cropped foot"], flags)
        self.assertIn([frames[5]["pts"], "left-elbow", "occluded"], flags)
        del frames[4]["joints"]["right-ankle"]
        with self.assertRaisesRegex(ValueError, "right-ankle"):
            bake(self.doc, True)

    def test_calibration_and_time(self):
        camera = Camera(dict(originPixel=[100, 50], rightPixel=[100, 250], distanceMetres=2))
        self.assertEqual(camera.unproject([200, 250, -0.5]), (2, 1, -0.5))
        self.assertEqual(camera.project([2, 1, -0.5]), (200, 250))
        for field, value in (("rate", 120), ("timeBase", [1, 0]), ("schema", 2), ("size", [-1, 2])):
            with self.assertRaises(ValueError):
                bake(dict(self.doc, **{field: value}), True)
        self.doc["frames"][1]["pts"] = self.doc["frames"][0]["pts"]
        with self.assertRaisesRegex(ValueError, "timestamp"):
            bake(self.doc, True)

    @unittest.skipUnless(os.environ.get("LUDUS_TEST_BODY_VIDEO"), "install the offline video dependencies")
    def test_encoded_take(self):
        directory = self.output.parent
        generate(directory)
        observations = track(directory / "step.mkv", read(directory / "setup.json"))
        self.assertEqual(len(observations["frames"]), 61)
        truth = read(directory / "marks.json")
        report = solve(observations, self.output, truth, self.inspector)
        self.assertEqual(len(report["flags"]), 2)
        for key, threshold in truth["limits"].items():
            self.assertLess(report["clean"][key], threshold)
            self.assertLess(report["clean"][key], report["raw"][key])
        saved = self.output.read_bytes()
        truth["limits"]["plantDriftMm"] = 0
        with self.assertRaisesRegex(ValueError, "plantDriftMm"):
            solve(observations, self.output, truth)
        self.assertEqual(self.output.read_bytes(), saved)


if __name__ == "__main__":
    unittest.main()
