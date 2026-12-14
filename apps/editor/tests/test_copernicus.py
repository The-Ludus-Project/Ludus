"""Exercise the embedded terrain source with local bytes only."""
import http.client
import math
from pathlib import Path
import runpy
import struct
import unittest
from unittest.mock import patch
import zlib

provider = runpy.run_path(str(Path(__file__).parents[1] / "resources/terrain/copernicus.py"))


def make_header(block_size):
    data = bytearray(4096)
    values = {256: 3600, 257: 3600, 258: 32, 259: 8, 262: 1, 277: 1, 284: 1,
              317: 3, 322: 1024, 323: 1024, 339: 3}
    fields = [(tag, 3, [value]) for tag, value in values.items()]
    fields.extend([(324, 4, [4096 + i * block_size for i in range(16)]),
                   (325, 4, [block_size] * 16), (33550, 12, [1/3600, 1/3600, 0]),
                   (33922, 12, [0, 0, 0, 12, 47, 0]),
                   (34735, 3, [1, 1, 0, 7, 1024, 0, 1, 2, 1025, 0, 1, 2,
                               2048, 0, 1, 4326] + [0] * 16)])
    struct.pack_into("<4sIH", data, 0, b"II*\0", 8, len(fields))
    offset = 512
    for index, (tag, kind, numbers) in enumerate(fields):
        struct.pack_into("<HHII", data, 10 + index * 12, tag, kind, len(numbers),
                         numbers[0] if len(numbers) == 1 else offset)
        if len(numbers) > 1:
            layout = "<" + str(len(numbers)) + {3: "H", 4: "I", 12: "d"}[kind]
            struct.pack_into(layout, data, offset, *numbers)
            offset += struct.calcsize(layout)
    return data


def make_block():
    # A 1 m ramp along +X. Encode the planes independently of the decoder.
    floats = [struct.pack(">f", 256 + x) for x in range(1024)]
    planes = bytes(value for plane in zip(*floats) for value in plane)
    row = bytes((a - b) % 256 for a, b in zip(planes, b"\0" + planes))
    return zlib.compress(row * 1024)


class TerrainSourceTests(unittest.TestCase):
    def test_crop(self):
        block = make_block()
        header = make_header(len(block))
        reads = []

        def read(name, offset, size):
            self.assertEqual(name, "Copernicus_DSM_COG_10_N46_00_E012_00_DEM")
            reads.append(offset)
            return header if offset == 0 else block

        result = provider["crop"](46.5, 12 + 1500.5 / 3600, read)
        self.assertEqual(len(reads), 2)
        self.assertEqual(result["copernicus"]["datumMetres"], 732.5)
        self.assertIn("Copernicus", result["copernicus"]["notice"])
        self.assertEqual(len(result["rows"]), 33)
        self.assertEqual(result["rows"][16][16], 0)
        self.assertGreater(result["rows"][16][17], 0)
        self.assertEqual(result["rows"][0], result["rows"][-1])
        reads.clear()
        provider["crop"](47 - 1024 / 3600, 12 + 1024 / 3600, read)
        self.assertEqual(len(set(reads)), 5)

    def test_bounds_and_missing_coverage(self):
        with patch.object(http.client, "HTTPSConnection") as connection:
            for args in [(math.nan, 12), (46, math.inf), (86, 0), (0, 180)]:
                with self.assertRaises(ValueError):
                    provider["crop"](*args)
            with self.assertRaises(ValueError):
                provider["fetch"]("unused", 0, 6 * 1024**2)
            connection.assert_not_called()
            with self.assertRaisesRegex(ValueError, "one-degree"):
                provider["crop"](46.5, 12, lambda *_: make_header(10))
            response = connection.return_value.getresponse.return_value
            for status in [200, 301, 403, 404, 206]:
                response.status = status
                with self.assertRaises(ValueError):
                    provider["fetch"]("test", 0, 4096)
                response.read.assert_not_called()

    def test_bad_layout_and_expansion(self):
        for header in [b"", b"MM", make_header(10)]:
            with self.assertRaises(ValueError):
                provider["read_layout"](header, 46, 13)
        for size in [42, 4 * 1024**2 + 1]:
            with self.assertRaises(ValueError):
                provider["unpack_block"](zlib.compress(bytes(size)))


if __name__ == "__main__":
    unittest.main()
