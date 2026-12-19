"""Statistical and file-format regressions. No external renderer required."""
import math
from pathlib import Path
import struct
import tempfile
import unittest

import compare_pbrt as room


def image(value):
    return [(value, value, value)] * room.SIZE**2


class RoomComparisonTests(unittest.TestCase):
    def test_room_orientation_and_diagonal_ties(self):
        centre = room.SIZE // 2
        self.assertEqual(room.region(0, centre), "diffuse")
        self.assertEqual(room.region(room.SIZE - 1, centre), "conductor")
        self.assertEqual(room.region(centre, 4), "lamp")
        self.assertEqual(room.region(centre, centre), "back")
        for index in range(room.SIZE // 4):
            for x in (index, room.SIZE - index - 1):
                self.assertEqual(room.region(x, index), "ceiling")
                self.assertEqual(room.region(x, room.SIZE - index - 1), "floor")

    def test_variance_of_independent_means(self):
        # Unbiased sample variances 2 and 8, divided by two seeds each.
        self.assertEqual(room.measure([1, 3], [0, 4]), (2, 2, 5))
        result = room.summarize([(2, 2, 5), (0, 0, 0)])
        self.assertAlmostEqual(result["standard_error"], math.sqrt(5) / 2)
        self.assertTrue(result["passed"])
        half = room.STANDARD_ERRORS * result["standard_error"]
        self.assertEqual(result["difference_interval"], [-half, half])
        with self.assertRaises(ValueError):
            room.compare([image(1)], [image(1), image(2)])

    def test_single_channel_outlier_with_equal_image_means(self):
        a = image(1)
        b = image(1)
        b[0] = (1, 0, 1)
        b[-1] = (1, 2, 1)
        result = room.compare([a, a], [b, b])
        self.assertFalse(result["passed"])
        self.assertEqual(result["failed_pixel_channels"], 2)
        self.assertTrue(result["regions"]["whole"]["G"]["passed"])
        self.assertEqual(result["largest_absolute"][0]["channel"], "G")
        self.assertEqual(result["largest_absolute"][1]["y"], room.SIZE - 1)

    def test_region_detects_small_consistent_shift(self):
        base = [image(0.99), image(1.01)]
        shifted = [list(frame) for frame in base]
        for index in range(room.SIZE**2):
            if room.region(index % room.SIZE, index // room.SIZE) == "back":
                for frame in shifted:
                    frame[index] = (frame[index][0] + 0.01, 1, 1)
        result = room.compare(base, shifted)
        self.assertEqual(result["failed_pixel_channels"], 0)
        self.assertFalse(result["regions"]["back"]["R"]["passed"])
        self.assertFalse(result["passed"])

    def test_mean_bound_applies_even_with_large_sample_variance(self):
        result = room.compare([image(0), image(2)], [image(0), image(2.1)])
        self.assertLess(result["regions"]["whole"]["B"]["score"], room.STANDARD_ERRORS)
        self.assertFalse(result["passed"])

    def test_pfm_row_order_signed_linear_values_and_invalid_samples(self):
        with tempfile.TemporaryDirectory() as scratch:
            path = Path(scratch) / "image.pfm"
            header = b"PF\n2 2\n-1.000000\n"
            for value in (-0.5, math.nan, math.inf):
                path.write_bytes(header + struct.pack("<12f", *range(11), value))
                if math.isfinite(value):
                    self.assertEqual(room.read_pfm(path, 2), [(6, 7, 8), (9, 10, -0.5), (0, 1, 2), (3, 4, 5)])
                else:
                    with self.assertRaises(ValueError):
                        room.read_pfm(path, 2)
            path.write_bytes(header)
            with self.assertRaises(ValueError):
                room.read_pfm(path, 2)


if __name__ == "__main__":
    unittest.main()
