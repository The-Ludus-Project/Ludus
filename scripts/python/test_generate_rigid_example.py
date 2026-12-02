"""Tests of generate_rigid_example.py, the expected samples of the runnable rigid-body example."""

import copy
import unittest

import generate_rigid_example as example


def step_explicitly(fixture: dict, start_height: float, tick: int) -> tuple[float, float]:
    """The engine's integration rule, one substep at a time: velocity first, then position."""
    gravity = fixture["gravityMetersPerSecondSquared"]
    step = example.substep_seconds(fixture)
    height = start_height
    velocity = 0.0
    for _ in range(tick * fixture["substepCount"]):
        velocity = velocity - gravity * step
        height = height + velocity * step
    return height, velocity


class GenerateRigidExampleTest(unittest.TestCase):
    def setUp(self):
        self.fixture = example.load_fixture()

    def test_closed_form_matches_explicit_substeps(self):
        for sphere in self.fixture["spheres"]:
            for tick in range(self.fixture["lastSampleTick"] + 1):
                closed = example.expected_state(self.fixture, sphere["centerHeightMeters"], tick)
                stepped = step_explicitly(self.fixture, sphere["centerHeightMeters"], tick)
                self.assertAlmostEqual(closed[0], stepped[0], delta=1.0e-12)
                self.assertAlmostEqual(closed[1], stepped[1], delta=1.0e-12)

    def test_first_reach_ticks_bracket_the_selected_height(self):
        selected = self.fixture["selectedCenterHeightMeters"]
        for sphere in self.fixture["spheres"]:
            tick = example.first_reach_tick(self.fixture, sphere["centerHeightMeters"])
            self.assertLessEqual(example.expected_state(self.fixture, sphere["centerHeightMeters"], tick)[0], selected)
            self.assertGreater(example.expected_state(self.fixture, sphere["centerHeightMeters"], tick - 1)[0], selected)

    def test_checked_in_outputs_are_current(self):
        self.assertEqual(example.main(["--check"]), 0)

    def test_header_names_the_fixture_version(self):
        changed = copy.deepcopy(self.fixture)
        changed["version"] = 7
        self.assertIn("FIXTURE_VERSION = 7;", example.render_header(changed))

    def test_a_changed_fixture_changes_both_outputs(self):
        changed = copy.deepcopy(self.fixture)
        changed["spheres"][0]["centerHeightMeters"] = 1.6
        self.assertNotEqual(example.render_header(changed), example.render_header(self.fixture))
        self.assertNotEqual(example.render_table(changed), example.render_table(self.fixture))

    def test_samples_that_reach_the_floor_are_rejected(self):
        changed = copy.deepcopy(self.fixture)
        changed["lastSampleTick"] = 40
        with self.assertRaises(ValueError):
            example.render_header(changed)

    def test_a_selected_height_never_reached_is_rejected(self):
        changed = copy.deepcopy(self.fixture)
        changed["selectedCenterHeightMeters"] = 0.3
        with self.assertRaises(ValueError):
            example.render_header(changed)

    def test_table_has_no_signed_zero(self):
        self.assertNotIn("-0.000000", example.render_table(self.fixture))


if __name__ == "__main__":
    unittest.main()
