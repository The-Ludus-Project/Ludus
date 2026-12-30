"""Run with the host import environment and a built ludus_terrain_import."""
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

import numpy as np
import rasterio

from cliffs import sample_triplanar
from import_dtm import import_region


def write_crop(path, side, spacing, invalid=None, easting=720025, dtype="float32"):
    half = side * spacing / 2
    origin = rasterio.transform.from_origin(easting-half, 5159585+half, spacing, spacing)
    z, x = np.indices((side, side), dtype=np.float32) - side // 2
    heights = 1500 + spacing * (x - z) / 4
    if invalid is not None:
        heights[0, 0] = invalid
    with rasterio.open(path, "w", driver="GTiff", width=side, height=side, count=1,
                       dtype=dtype, transform=origin, crs="EPSG:25832",
                       nodata=-9999, compress="deflate", tiled=True, blockxsize=32, blockysize=32) as src:
        src.write(heights.astype(dtype), 1)


def read_glb(path):
    data = path.read_bytes()
    size = struct.unpack_from("<I", data, 12)[0]
    document = json.loads(data[20:20+size])
    offset = 28+size
    arrays = []
    for view, dtype in zip(document["bufferViews"], ("<f4", "<f4", "<u4")):
        arrays.append(np.frombuffer(data, dtype=dtype, count=view["byteLength"]//4,
                                    offset=offset+view["byteOffset"]).reshape(-1, 3))
    return (document, *arrays)


class TestRegion(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory()
        self.addCleanup(self.work.cleanup)
        self.root = Path(self.work.name)
        self.cooker = Path(os.environ["LUDUS_TERRAIN_IMPORT"]).resolve(strict=True)
        self.source = self.root / "recipe.json"
        self.output = self.root / "cooked"
        self.fine = self.root / "fine.tif"
        self.coarse = self.root / "coarse.tif"
        credit = dict(source="Synthetic plane", licence="CC0", attribution="Regression fixture")
        self.recipe = dict(version=1, datumOffsetMetres=1500,
                           fine=dict(path=self.fine.name, **credit),
                           surroundings=dict(path=self.coarse.name, **credit))
        self.source.write_text(json.dumps(self.recipe), encoding="utf-8")
        write_crop(self.fine, 201, 1)
        write_crop(self.coarse, 41, 10)

    def test_cliff_refinement_preserves_survey_and_welds(self):
        with rasterio.open(self.fine, "r+") as raster:
            field = raster.read(1)
            field[100, 100] += 24
            raster.write(field, 1)
        self.recipe["cliffEdgeRiseMetres"] = 4
        self.source.write_text(json.dumps(self.recipe), encoding="utf-8")
        metadata = import_region(self.source, self.cooker, self.output)["source"]["transition"]
        _, xyz, normals, faces = read_glb(self.output / "region.glb")
        self.assertGreater(metadata["addedTriangles"], 0)
        self.assertEqual(metadata["triangles"], len(faces))
        np.testing.assert_array_equal(xyz[:field.size, 1].reshape(field.shape), field - 1500)
        np.testing.assert_allclose(np.linalg.norm(normals, axis=1), 1, atol=1e-6)
        a, b, c = xyz[faces].transpose(1, 0, 2)
        area = np.cross(b-a, c-a)[:, 1] * 0.5
        self.assertTrue((area > 0).all())
        self.assertEqual(area.sum(), 400**2)
        edges = np.concatenate([faces[:, pair] for pair in ((0, 1), (1, 2), (2, 0))])
        unique, counts = np.unique(np.sort(edges, axis=1), axis=0, return_counts=True)
        interior = np.max(np.abs(xyz[unique][:, :, (0, 2)]), axis=(1, 2)) < 100
        self.assertTrue((counts[interior] == 2).all())
        self.assertLessEqual(np.ptp(xyz[unique[interior], 1], axis=1).max(), 4)

    def test_triplanar_tracks_height_and_exports_embedded_rgb(self):
        tile = np.zeros((4, 4, 3), dtype=np.float32)
        tile[1] = 1
        points = np.array([[0.5, 0.5, 0.5], [0.5, 1.5, 0.5]], dtype=np.float32)
        for axis in (0, 2):
            directions = np.zeros_like(points)
            directions[:, axis] = 1
            rgb = sample_triplanar(points, directions, tile, 4)
            np.testing.assert_array_equal(rgb[:, 0], [0, 1])
        with rasterio.open(self.fine, "r+") as raster:
            field = raster.read(1)
            field[100, 100] += 8
            raster.write(field, 1)
        texture = self.root / "tile.png"
        with rasterio.open(texture, "w", driver="PNG", width=4, height=4, count=3,
                           transform=rasterio.transform.from_origin(0, 4, 1, 1), dtype="uint8") as image:
            image.write(np.moveaxis((tile*255).astype(np.uint8), -1, 0))
        self.recipe["cliffTexture"] = dict(path=texture.name, source="Test", licence="CC0",
                                          attribution="Stripe test", repeatMetres=4)
        self.source.write_text(json.dumps(self.recipe), encoding="utf-8")
        source = import_region(self.source, self.cooker, self.output)["source"]
        self.assertIn("sha256", source["cliffTexture"])
        path = self.output / "region.glb"
        doc, xyz, normals, faces = read_glb(path)
        self.assertIn("Stripe test", doc["asset"]["copyright"])
        primitive = doc["meshes"][0]["primitives"][0]
        self.assertEqual(doc["accessors"][primitive["attributes"]["TEXCOORD_0"]]["count"], len(xyz))
        self.assertLess(faces.max(), len(xyz))
        raw = path.read_bytes()
        self.assertEqual(struct.unpack_from("<I", raw, 8)[0], len(raw))
        view = doc["bufferViews"][doc["images"][0]["bufferView"]]
        offset = 28 + struct.unpack_from("<I", raw, 12)[0] + view["byteOffset"]
        with rasterio.io.MemoryFile(raw[offset:offset+view["byteLength"]]) as memory, memory.open() as image:
            self.assertEqual(image.width, source["transition"]["cliffAtlasSide"])
            self.assertLess(image.read().min(), 255)

    def test_invalid_refinement_keeps_output_unpublished(self):
        self.recipe["cliffEdgeRiseMetres"] = -1
        self.source.write_text(json.dumps(self.recipe), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "positive finite"):
            import_region(self.source, self.cooker, self.output)
        self.assertFalse(self.output.exists())

    def test_closed_interior_seams_and_native_samples(self):
        result = import_region(self.source, self.cooker, self.output)
        metadata = result["source"]
        self.assertEqual(metadata["fine"]["pages"], 4)
        self.assertEqual(metadata["fine"]["resampling"], "none")
        self.assertEqual(metadata["surroundings"]["resampling"], "none")
        self.assertEqual(metadata["centreEastNorthMetres"], (720025, 5159585))
        self.assertEqual(metadata["fine"]["maximumDecodeErrorMetres"], 0)
        self.assertEqual(result["comparison"]["baseline"]["rmseMetres"], 0)
        self.assertGreater(result["comparison"]["candidate"]["rmseMetres"], 0)
        self.assertLessEqual(result["comparison"]["candidate"]["maximumErrorMetres"], 0.25)
        doc, xyz, normals, faces = read_glb(self.output / "region.glb")
        self.assertIn("Regression fixture", doc["asset"]["copyright"])
        self.assertEqual((self.output / "LICENSE.txt").read_text().strip(), doc["asset"]["copyright"])
        np.testing.assert_array_equal(xyz[:, 1], (xyz[:, 0] - xyz[:, 2]) / 4)
        self.assertEqual(len(np.unique(xyz[:, (0, 2)], axis=0)), len(xyz))
        self.assertEqual(len(xyz), 201**2 + 41**2 - 21**2)
        np.testing.assert_allclose(np.linalg.norm(normals, axis=1), 1, rtol=1e-6)
        np.testing.assert_allclose(normals, np.broadcast_to(normals[0], normals.shape))
        # Every projected triangle faces up. The exact footprint is covered once.
        a, b, c = xyz[faces].transpose(1, 0, 2)
        area = np.cross(b-a, c-a)[:, 1] * 0.5
        self.assertTrue(np.all(area > 0))
        self.assertEqual(float(area.sum()), 400**2)
        edges = np.concatenate([faces[:, pair] for pair in ((0, 1), (1, 2), (2, 0))])
        unique, counts = np.unique(np.sort(edges, axis=1), axis=0, return_counts=True)
        self.assertTrue(np.all(counts <= 2))
        boundary = xyz[unique[counts == 1]][:, :, (0, 2)]
        self.assertEqual(len(boundary), 4 * 40)
        self.assertTrue(np.all(np.max(np.abs(boundary), axis=2) == 200))

    def test_deterministic_and_no_overwrite(self):
        import_region(self.source, self.cooker, self.output)
        replay = self.root / "replay"
        import_region(self.source, self.cooker, replay)
        for item in self.output.rglob("*"):
            if item.is_file():
                self.assertEqual(item.read_bytes(), (replay / item.relative_to(self.output)).read_bytes())
        with self.assertRaisesRegex(ValueError, "already exists"):
            import_region(self.source, self.cooker, self.output)

    def test_reject_invalid_sources_before_publication(self):
        for invalid in (-9999, np.nan, np.inf):
            write_crop(self.fine, 201, 1, invalid)
            with self.assertRaisesRegex(ValueError, "missing or nonfinite"):
                import_region(self.source, self.cooker, self.output)
            self.assertFalse(self.output.exists())
        write_crop(self.fine, 201, 1, dtype="int16")
        with self.assertRaisesRegex(ValueError, "Float32"):
            import_region(self.source, self.cooker, self.output)
        del self.recipe["fine"]["licence"]
        self.source.write_text(json.dumps(self.recipe), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "licence"):
            import_region(self.source, self.cooker, self.output)
        self.assertFalse(self.output.exists())
        write_crop(self.fine, 201, 1)
        self.recipe["fine"]["licence"] = "CC0"
        self.recipe["fine"]["redistribution"] = "unknown"
        self.source.write_text(json.dumps(self.recipe), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "redistribution"):
            import_region(self.source, self.cooker, self.output)
        self.assertFalse(self.output.exists())

    def test_no_extrapolation_and_no_incomplete_revision(self):
        write_crop(self.coarse, 41, 10, easting=723000)
        with self.assertRaisesRegex(ValueError, "footprint"):
            import_region(self.source, self.cooker, self.output)
        write_crop(self.coarse, 21, 10)
        with self.assertRaisesRegex(ValueError, "extending"):
            import_region(self.source, self.cooker, self.output)
        self.assertFalse(self.output.exists())

    def test_oversized_comparison_grid(self):
        write_crop(self.fine, 1203, 0.5)
        with self.assertRaisesRegex(ValueError, "1201 samples"):
            import_region(self.source, self.cooker, self.output)
        self.assertFalse(self.output.exists())

    def test_native_rejection(self):
        for request in (b"", struct.pack("<IIf", 201, 100, 1),
                        struct.pack("<IIf9f", 3, 2, 1, *([np.nan] * 9))):
            (self.root / "field.bin").write_bytes(request)
            self.assertNotEqual(subprocess.run([self.cooker], cwd=self.root, check=False).returncode, 0)
            self.assertFalse((self.root / "manifest.lutrn").exists())


if __name__ == "__main__":
    unittest.main()
