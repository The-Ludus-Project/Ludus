"""Unit tests for scripts/python/planetary_curvature_study.py (PC0, #3497)."""

from __future__ import annotations

import json
import math
from pathlib import Path
import tempfile
import unittest

import planetary_curvature_study as pc0


class ReferenceGeometryTests(unittest.TestCase):
    def setUp(self) -> None:
        self.constants = pc0.load_repo_constants()
        self.radius = self.constants.ground_radius_metres

    def test_repo_constants_match_expected_owners(self) -> None:
        self.assertEqual(self.radius, 6_360_000.0)
        self.assertEqual(self.constants.output_width, 1920)
        self.assertEqual(self.constants.output_height, 1080)
        self.assertEqual(self.constants.frame_rate_hertz, 60.0)
        self.assertEqual(self.constants.max_page_axis_cells, 256)
        self.assertEqual(self.constants.default_patch_cells, 32)
        self.assertEqual(self.constants.workloads["resident"]["ExtentXMetres"], 1024.0)
        self.assertEqual(self.constants.workloads["traversal"]["ExtentXMetres"], 16384.0)
        self.assertEqual(self.constants.workloads["stress"]["ExtentXMetres"], 65536.0)

    def test_documented_reference_table_values(self) -> None:
        # Matches docs/architecture/planetary-terrain.md#when-to-use-curvature (d = R sin(theta) formula).
        expected = (
            (600.0, 0.0071, 0.0142, 0.0038),
            (16_000.0, 5.03, 10.06, 0.102),
            (18_000.0, 6.37, 12.74, 0.115),
            (64_000.0, 80.50, 161.01, 0.408),
        )
        frame = pc0.build_anchor_frame(45.0, 0.0)
        for side_length, side_drop, corner_drop, corner_tilt in expected:
            side = pc0.evaluate_sample_against_sphere(
                frame, self.radius, side_length * 0.5, 0.0, 0.0, 1080, 60.0, "side"
            )
            corner = pc0.evaluate_sample_against_sphere(
                frame, self.radius, side_length * 0.5, side_length * 0.5, 0.0, 1080, 60.0, "corner"
            )
            self.assertAlmostEqual(
                side["drop_tangent_closed_form_metres"], side_drop, places=2 if side_drop >= 1.0 else 4
            )
            self.assertAlmostEqual(
                corner["drop_tangent_closed_form_metres"], corner_drop, places=2 if corner_drop >= 1.0 else 4
            )
            self.assertAlmostEqual(corner["up_tilt_degrees"], corner_tilt, places=3)

    def test_independent_sphere_agrees_with_closed_form(self) -> None:
        frame = pc0.build_anchor_frame(46.528, 12.008)
        for distance_x, distance_z in ((0.0, 0.0), (512.0, 0.0), (32_768.0, 32_768.0)):
            sample = pc0.evaluate_sample_against_sphere(
                frame, self.radius, distance_x, distance_z, 0.0, 1080, 60.0, "probe"
            )
            # Binary64 subtraction at R = 6.36e6 m retains ~1e-9 m precision.
            self.assertAlmostEqual(sample["drop_sphere_metres"], sample["drop_radial_closed_form_metres"], places=7)
            self.assertAlmostEqual(sample["up_tilt_degrees"], sample["up_tilt_closed_form_degrees"], places=9)

    def test_poles_produce_orthonormal_basis(self) -> None:
        for lat in (90.0, -90.0):
            frame = pc0.build_anchor_frame(lat, 0.0, reference_meridian_degrees=15.0)
            self.assertAlmostEqual(frame.east_body.length(), 1.0, places=12)
            self.assertAlmostEqual(frame.up_body.length(), 1.0, places=12)
            self.assertAlmostEqual(frame.south_body.length(), 1.0, places=12)
            self.assertAlmostEqual(frame.east_body.dot(frame.up_body), 0.0, places=12)
            self.assertAlmostEqual(frame.east_body.dot(frame.south_body), 0.0, places=12)
            self.assertAlmostEqual(frame.up_body.dot(frame.south_body), 0.0, places=12)

    def test_inverse_stereographic_float32_cancellation(self) -> None:
        checks = pc0.evaluate_stereographic_float32(self.radius)
        by_distance = {row["distance_metres"]: row for row in checks}
        self.assertLess(by_distance[100_000.0]["stable_float32_error_metres"], 0.0002)
        self.assertGreater(max(row["naive_float32_error_metres"] for row in checks), 0.30)

    def test_horizon_and_occlusion_math(self) -> None:
        eye_height = 100.0
        dip = pc0.compute_horizon_dip_radians(self.radius, eye_height)
        horizon_arc = self.radius * dip
        self.assertGreater(horizon_arc, 35_000.0)
        self.assertEqual(pc0.compute_hidden_height_metres(self.radius, eye_height, horizon_arc * 0.5), 0.0)
        self.assertGreater(pc0.compute_hidden_height_metres(self.radius, eye_height, 50_000.0), 10.0)

    def test_invalid_inputs_rejected(self) -> None:
        with self.assertRaises(ValueError):
            pc0.compute_tangent_drop_closed_form(0.0, 10.0)
        with self.assertRaises(ValueError):
            pc0.compute_tangent_drop_closed_form(100.0, 100.0)
        with self.assertRaises(ValueError):
            pc0.compute_horizon_dip_radians(self.radius, -1.0)
        with self.assertRaises(ValueError):
            pc0.build_anchor_frame(95.0, 0.0)
        with self.assertRaises(ValueError):
            pc0.round_to_float32(math.nan)


class StudyDecisionAndCliTests(unittest.TestCase):
    def test_default_study_decisions_and_error_separation(self) -> None:
        report = pc0.run_study()
        by_name = {entry["scenario"]["name"]: entry for entry in report["scenarios"]}

        self.assertEqual(by_name["dolomites-control-600m"]["decision"], pc0.DECISION_RETAIN_FLAT)
        self.assertEqual(by_name["ow1-resident-1024m"]["decision"], pc0.DECISION_RETAIN_FLAT)
        self.assertEqual(by_name["lagazuoi-backdrop-18km"]["decision"], pc0.DECISION_RETAIN_FLAT)
        self.assertEqual(by_name["ow1-traversal-16km"]["decision"], pc0.DECISION_RETAIN_FLAT)

        stress = by_name["ow1-stress-ov2-64km"]
        self.assertEqual(stress["decision"], pc0.DECISION_BOUNDED_CURVATURE)
        self.assertGreater(len(stress["failing_checks"]), 0)
        self.assertIsNone(stress["separated_errors"]["survey_datum_uncertainty_metres"])
        self.assertGreater(stress["separated_errors"]["source_uint16_step_metres"], 0.0)
        self.assertGreater(stress["separated_errors"]["lod_page_chord_error_metres"], 0.0)
        self.assertEqual(stress["performance_headroom"]["gpu_bytes_evidence"], "lower_bound")
        self.assertEqual(by_name["ow1-resident-1024m"]["performance_headroom"]["gpu_bytes_evidence"], "measured")

    def test_global_decision_when_extent_exceeds_bounded_limit(self) -> None:
        constants = pc0.load_repo_constants()
        spec = pc0.ScenarioSpec(
            name="global-test",
            description="Continental test.",
            route_description="Cross-hemisphere route.",
            anchor_label="Equator",
            latitude_degrees=0.0,
            longitude_degrees=0.0,
            reference_meridian_degrees=0.0,
            body_radius_metres=constants.ground_radius_metres,
            extent_x_metres=4_000_000.0,
            extent_z_metres=4_000_000.0,
            sample_spacing_metres=100.0,
            cells_per_page=256,
            cells_per_patch=32,
            relief_range_metres=5000.0,
            highest_viewpoint_metres=10_000.0,
            longest_sight_line_metres=500_000.0,
            route_far_x_metres=1_000_000.0,
            route_far_z_metres=0.0,
            output_width=1920,
            output_height=1080,
            vertical_fov_degrees=60.0,
            thresholds=pc0.ErrorThresholds(1.0, 0.25, 10.0, 2.0, 1.0, 1.0),
            ow1_scale_name=None,
        )
        result = pc0.evaluate_scenario(spec, constants)
        self.assertEqual(result["decision"], pc0.DECISION_GLOBAL)

    def test_custom_json_config_and_cli_output(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            config_path = Path(temp_dir) / "project.json"
            output_path = Path(temp_dir) / "report.json"
            config_path.write_text(
                json.dumps(
                    {
                        "name": "custom-bay",
                        "description": "Small coastal control.",
                        "route_description": "Shore walk.",
                        "anchor_label": "Harbor",
                        "latitude_degrees": 37.5,
                        "longitude_degrees": 127.0,
                        "extent_x_metres": 500.0,
                        "extent_z_metres": 500.0,
                        "sample_spacing_metres": 1.0,
                        "relief_range_metres": 40.0,
                        "highest_viewpoint_metres": 2.0,
                        "longest_sight_line_metres": 500.0,
                        "thresholds": {
                            "vertical_drop_metres": 0.1,
                            "up_tilt_degrees": 0.05,
                            "horizon_occlusion_metres": 0.5,
                            "screen_displacement_pixels": 2.0,
                            "shoreline_height_error_metres": 0.05,
                            "landmark_displacement_metres": 0.1,
                        },
                    }
                ),
                encoding="utf-8",
            )
            exit_code = pc0.main(["--config", str(config_path), "--json", "--output", str(output_path)])
            self.assertEqual(exit_code, 0)
            payload = json.loads(output_path.read_text(encoding="utf-8"))
            self.assertEqual(payload["scenarios"][0]["decision"], pc0.DECISION_RETAIN_FLAT)


if __name__ == "__main__":
    unittest.main()
