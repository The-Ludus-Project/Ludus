"""Focused format, chart, and retessellation regressions for the offline trial."""

from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np

from geometry import GEOMETRY_TOLERANCE_METRES, make_control, retessellate, seam_probes
from volume_grid import HEADER, RECORD, VolumeLimitError, cook_volume, load_volume


class VolumeUvTests(unittest.TestCase):
    def setUp(self):
        self.directory = TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "mapping.vuv"
        self.mesh = make_control()

    def cook(self, charts, pitch=0.002):
        volume = cook_volume(self.mesh.triangles, self.mesh.uv[self.mesh.faces], charts, pitch,
                             GEOMETRY_TOLERANCE_METRES)
        volume.write(self.path)
        return load_volume(self.path)

    def test_loaded_chart_layers_preserve_coincident_uv_seam(self):
        volume = self.cook(self.mesh.charts)
        points = np.array([[0, -0.014, 0], [0, -0.014, 0]])
        separated = volume.sample(points, np.array([0, 1]))
        v = (0.018 - 0.014) / 0.036
        self.assertTrue(np.allclose(separated, [[0.03 + 0.24 + 0.06 * v, 0.12 + 0.75 * v],
                                                [0.37, 0.12 + 0.75 * v]], atol=0.002))
        position_only = self.cook(np.zeros_like(self.mesh.charts))
        self.assertTrue(np.array_equal(*position_only.sample(points, np.array([0, 0]))))

    def test_one_volume_samples_both_tessellations_and_thin_sheets(self):
        volume = self.cook(self.mesh.charts)
        alternate, partners, report = retessellate(self.mesh, has_declared_quads=True)
        self.assertGreater(report["flipped_diagonals"], 0)
        self.assertLessEqual(report["surface_bound_mm"], report["surface_tolerance_mm"])
        self.assertEqual(report["crease_and_boundary_displacement_mm"], 0)
        np.testing.assert_array_equal(alternate.positions, self.mesh.positions)
        np.testing.assert_array_equal(alternate.uv, self.mesh.uv)
        np.testing.assert_array_equal(alternate.charts, self.mesh.charts)
        np.testing.assert_array_equal(partners // 2, np.arange(len(partners)) // 2)
        face_ids, weights, shares_chart = seam_probes(self.mesh)
        self.assertGreater(len(face_ids), 0)
        np.testing.assert_allclose(weights.sum(axis=1), 1)
        self.assertFalse(np.any(shares_chart))
        for mesh in (self.mesh, alternate):
            coordinates = volume.sample(mesh.triangles.mean(axis=1), mesh.charts)
            self.assertTrue(np.all(np.isfinite(coordinates)))
        thin_points = np.array([[0.013, -0.012, 0], [0.013, -0.012, -0.0004]])
        charts = np.array([1, 2])
        separated = volume.sample(thin_points, charts)
        self.assertAlmostEqual(separated[1, 0] - separated[0, 0], 0.32, delta=0.002)
        self.assertTrue(np.isnan(volume.sample(thin_points + 1, charts)).all())
        self.assertTrue(np.isnan(volume.sample(thin_points, charts + 3)).all())

    def test_cook_rejects_lattice_outside_bounds(self):
        with self.assertRaisesRegex(VolumeLimitError, "format bounds"):
            self.cook(self.mesh.charts, pitch=0.00001)

    def test_file_rejects_truncation_duplicate_keys_and_nonfinite_uv(self):
        self.cook(self.mesh.charts)
        encoded = self.path.read_bytes()
        second = HEADER.size + RECORD.itemsize
        duplicate = encoded[:second] + encoded[HEADER.size:HEADER.size + 4] + encoded[second + 4:]
        nonfinite = encoded[:HEADER.size + 4] + b"\x00\x7c" + encoded[HEADER.size + 6:]
        for invalid in (encoded[:-1], duplicate, nonfinite):
            with self.subTest():
                self.path.write_bytes(invalid)
                with self.assertRaises(ValueError):
                    load_volume(self.path)


if __name__ == "__main__":
    unittest.main()
