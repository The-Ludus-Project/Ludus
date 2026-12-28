"""Tests of the generated anisotropic surfaces and their analytic response (issue 3139)."""
import json
import math
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests/sdk_consumer/project_brdf_world"))
import controlled_surfaces as surfaces
import verify

HALF_FOV_TANGENT = math.tan(0.325)
# World-to-clip columns of a camera at z = 8 looking along -Z with a 2:1 extent, as the Editor export frames them.
CAPTURE = {"width": 16, "height": 8, "camera_position": [0, 0, 8],
           "world_to_clip": [0.5 / HALF_FOV_TANGENT, 0, 0, 0, 0, 1 / HALF_FOV_TANGENT, 0, 0, 0, 0, 0, -1, 0, 0, 0, 8]}
LIGHT = {"towardWorld": (0.6, 0.72, 0.35), "irradiance": (2, 1, 0.5)}


def read_glb(data):
    magic, version, length, json_bytes, json_kind = struct.unpack_from("<5I", data)
    binary_header = 20 + json_bytes
    binary_bytes, binary_kind = struct.unpack_from("<2I", data, binary_header)
    if (magic, version, length, json_kind, binary_kind) != (surfaces.GLB_MAGIC, 2, len(data), surfaces.GLB_JSON,
                                                            surfaces.GLB_BIN):
        raise ValueError("Not a two-chunk GLB")
    binary = data[binary_header + 8:]
    if len(binary) != binary_bytes:
        raise ValueError("The binary chunk length disagrees with the file")
    return json.loads(data[20:binary_header]), binary


def read_attribute(document, binary, primitive, name):
    accessor = document["accessors"][primitive["attributes"][name]]
    view = document["bufferViews"][accessor["bufferView"]]
    components = {"VEC2": 2, "VEC3": 3, "VEC4": 4}[accessor["type"]]
    data = binary[view["byteOffset"]:view["byteOffset"] + view["byteLength"]]
    rows = list(struct.iter_unpack(f"<{components}f", data))
    if len(rows) != accessor["count"]:
        raise ValueError(f"{name} holds {len(rows)} elements, not {accessor['count']}")
    return rows


class ControlledSurfaceTests(unittest.TestCase):
    def test_charts_change_only_texture_coordinates(self):
        first, first_binary = read_glb(surfaces.make_glb("cylinder"))
        second, second_binary = read_glb(surfaces.make_glb("cylinder-turned-chart"))
        self.assertEqual(first["materials"], second["materials"])
        for a, b in zip(first["meshes"][0]["primitives"], second["meshes"][0]["primitives"]):
            for name in ("POSITION", "NORMAL", "TANGENT"):
                self.assertEqual(read_attribute(first, first_binary, a, name), read_attribute(second, second_binary, b, name))
            self.assertNotEqual(read_attribute(first, first_binary, a, "TEXCOORD_0"),
                                read_attribute(second, second_binary, b, "TEXCOORD_0"))

    def test_mesh_frames_and_winding(self):
        for fixture in surfaces.FIXTURES:
            document, binary = read_glb(surfaces.make_glb(fixture))
            for primitive in document["meshes"][0]["primitives"]:
                positions = read_attribute(document, binary, primitive, "POSITION")
                normals = read_attribute(document, binary, primitive, "NORMAL")
                for normal, tangent in zip(normals, read_attribute(document, binary, primitive, "TANGENT")):
                    self.assertAlmostEqual(surfaces.dot(normal, normal), 1, places=6)
                    self.assertAlmostEqual(surfaces.dot(tangent, tangent), 1, places=6)
                    self.assertAlmostEqual(surfaces.dot(normal, tangent), 0, places=6)
                    self.assertEqual(tangent[3], 1)
                accessor = document["accessors"][primitive["indices"]]
                view = document["bufferViews"][accessor["bufferView"]]
                indices = struct.unpack_from(f"<{accessor['count']}I", binary, view["byteOffset"])
                for corner in range(0, len(indices), 3):
                    a, b, c = (positions[index] for index in indices[corner:corner + 3])
                    facet = surfaces.cross(surfaces.combine((1, b), (-1, a)), surfaces.combine((1, c), (-1, a)))
                    self.assertGreater(surfaces.dot(facet, normals[indices[corner]]), 0)

    def test_patch_keeps_flat_and_isotropic_controls(self):
        document, binary = read_glb(surfaces.make_glb("patch"))
        materials = {material["name"]: material for material in document["materials"]}
        self.assertEqual(sorted(materials), ["Brush 0 flat", "Brush 0 mapped", "Brush 90 flat", "Brush 90 mapped",
                                             "Isotropic flat", "Isotropic mapped"])
        for name, material in materials.items():
            self.assertEqual("normalTexture" in material, name.endswith("mapped"))
            self.assertEqual("extensions" in material, name.startswith("Brush"))
        view = document["bufferViews"][document["images"][0]["bufferView"]]
        self.assertEqual(binary[view["byteOffset"]:view["byteOffset"] + 8], b"\x89PNG\r\n\x1a\n")

    def test_traced_frames_are_orthonormal_and_right_handed(self):
        for fixture in ("cylinder", "patch"):
            regions = set()
            for hits, _ in surfaces.trace_pixels(fixture, CAPTURE, 1):
                for _, (region, _, tangent, bitangent, normal, geometric) in hits:
                    regions.add(region)
                    self.assertAlmostEqual(surfaces.dot(tangent, tangent), 1)
                    self.assertAlmostEqual(surfaces.dot(normal, normal), 1)
                    self.assertAlmostEqual(surfaces.dot(tangent, normal), 0)
                    self.assertLess(math.dist(surfaces.cross(normal, tangent), bitangent), 1e-9)
                    self.assertGreater(surfaces.dot(normal, geometric), 0)
            self.assertEqual(len(regions), 2 if fixture == "cylinder" else 6)

    def test_lobe_is_reciprocal_and_conserves_energy(self):
        widths = surfaces.resolve_widths(True)
        frame = ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))
        view = surfaces.normalize((0.3, -0.5, 0.8))
        energy = 0.0
        rows, columns = 64, 128
        for row in range(rows):
            cosine = (row + 0.5) / rows
            for column in range(columns):
                azimuth = math.tau * (column + 0.5) / columns
                sine = math.sqrt(1 - cosine * cosine)
                light = (sine * math.cos(azimuth), sine * math.sin(azimuth), cosine)
                energy += surfaces.evaluate_lobe(widths, *frame, view, light) * math.tau / (rows * columns)
        self.assertTrue(0.8 < energy < 1, energy)
        light = surfaces.normalize((-0.6, 0.1, 0.5))
        self.assertAlmostEqual(surfaces.evaluate_lobe(widths, *frame, view, light) / light[2],
                               surfaces.evaluate_lobe(widths, *frame, light, view) / view[2])

    def test_comparison_recovers_a_brush_turn(self):
        for fixture in ("cylinder", "patch"):
            traced = surfaces.trace_pixels(fixture, CAPTURE)
            exact = surfaces.compare(traced, surfaces.shade(traced, LIGHT), LIGHT)
            self.assertEqual(exact["pixelError"], 0)
            turned = surfaces.compare(traced, surfaces.shade(traced, LIGHT, 1.0), LIGHT)
            for region, entry in turned["regions"].items():
                if region.startswith("Brush"):
                    self.assertAlmostEqual(entry["axisErrorDegrees"], 1, delta=0.05)
                else:
                    self.assertLess(entry["pixelError"], 1e-9)

    def test_pixels_with_a_sliver_of_another_region_are_edges(self):
        # The brush border at x = -1.5 falls a twentieth of a pixel inside column 5, beyond its last subsample.
        pixel_width = 2 * 8 * 2 * HALF_FOV_TANGENT / CAPTURE["width"]
        eye = -1.5 + 2.05 * pixel_width
        matrix = list(CAPTURE["world_to_clip"])
        matrix[12] = -eye * matrix[0]
        traced = surfaces.trace_pixels("patch", dict(CAPTURE, camera_position=[eye, 0, 8], world_to_clip=matrix))
        middle_row = CAPTURE["width"] * (CAPTURE["height"] // 2 - 1)
        hits, region = traced[middle_row + 5]
        self.assertEqual({hit[0] for _, hit in hits}, {"Brush 0 mapped"})
        self.assertEqual(region, "edge")
        self.assertEqual([traced[middle_row + column][1] for column in (4, 6)], ["Brush 0 mapped", "Brush 90 mapped"])

    def test_verifier_names_each_failed_measurement(self):
        analytic = {"sdk": {"pixelError": 0.01, "regions": {"Brush axial": {"pixelError": 0.01, "axisErrorDegrees": 0.1}}}}
        report = {"pixelTolerance": 0.03, "axisToleranceDegrees": 0.5,
                  "fixtures": {"cylinder": {"saved-first": {"editorPixelError": 0.0, "analytic": analytic}}}}
        self.assertEqual(verify.find_surface_failures(report), [])
        analytic["sdk"]["regions"]["Brush axial"]["axisErrorDegrees"] = -0.8
        self.assertIn("brush axis off by -0.800 degrees", verify.find_surface_failures(report)[0])
        analytic["sdk"]["regions"]["Brush axial"]["axisErrorDegrees"] = math.nan
        report["fixtures"]["cylinder"]["saved-first"]["chartPixelError"] = 0.5
        self.assertEqual(len(verify.find_surface_failures(report)), 2)


if __name__ == "__main__":
    unittest.main()
