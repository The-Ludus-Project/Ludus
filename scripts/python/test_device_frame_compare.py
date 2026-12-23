"""Tests for the Play on Device image comparison and its acceptance limits."""
from __future__ import annotations

import contextlib
import io
import json
from pathlib import Path
import tempfile
import unittest

import device_frame_compare as compare

WIDTH, HEIGHT = 20, 10


class CompareTests(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory()
        self.root = Path(self.work.name)

    def tearDown(self):
        self.work.cleanup()

    def save(self, name, pixels, demo="a", **changes):
        directory = self.root / name
        directory.mkdir()
        description = {"format": compare.FORMAT, "version": compare.VERSION, "demo": demo, "graph": demo,
                       "width": WIDTH, "height": HEIGHT, **changes}
        (directory / compare.DESCRIPTION_FILE).write_text(json.dumps(description))
        (directory / compare.PIXELS_FILE).write_bytes(pixels)
        return directory

    def image(self, changed=0, change=0):
        pixels = bytearray(bytes((100, 100, 100, 255)) * (WIDTH * HEIGHT))
        for index in range(changed):
            pixels[index * compare.PIXEL_BYTES] += change
        return bytes(pixels)

    def run_tool(self, *arguments):
        output, errors = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors):
            status = compare.main([str(argument) for argument in arguments])
        return status, output.getvalue() + errors.getvalue()

    def test_same_image_allows_rounding_and_a_few_edges(self):
        first = self.save("first", self.image())
        self.assertEqual(self.run_tool("same", first, self.save("rounding", self.image(WIDTH * HEIGHT, 2)))[0], 0)
        self.assertEqual(self.run_tool("same", first, self.save("edges", self.image(2, 100)))[0], 0)
        self.assertEqual(self.run_tool("same", first, self.save("many", self.image(3, 100)))[0], 1)
        self.assertEqual(self.run_tool("same", first, self.save("shifted", self.image(WIDTH * HEIGHT, 4)))[0], 1)

    def test_different_algorithm_needs_a_visible_change(self):
        first = self.save("first", self.image())
        self.assertEqual(self.run_tool("different", first, self.save("visible", self.image(10, 100), "b"))[0], 0)
        self.assertEqual(self.run_tool("different", first, self.save("few", self.image(9, 100), "b"))[0], 1)
        self.assertEqual(self.run_tool("different", first, self.save("faint", self.image(200, 32), "b"))[0], 1)

    def test_alpha_is_ignored(self):
        opaque = self.image()
        clear = bytearray(opaque)
        clear[3::4] = bytes(WIDTH * HEIGHT)
        status, output = self.run_tool("same", self.save("opaque", opaque), self.save("clear", bytes(clear)))
        self.assertEqual((status, json.loads(output)["mean"]), (0, 0.0))

    def test_unrelated_or_damaged_images_are_refused(self):
        first = self.save("first", self.image())
        for name, kind, pixels, changes in (("other", "same", self.image(), {"demo": "b"}),
                                            ("equal", "different", self.image(), {}),
                                            ("sized", "same", self.image(), {"width": HEIGHT, "height": WIDTH}),
                                            ("short", "same", self.image()[:-1], {}),
                                            ("long", "same", self.image() + b"x", {}),
                                            ("version", "same", self.image(), {"version": 2}),
                                            ("huge", "same", self.image(), {"width": 1 << 40})):
            with self.subTest(name):
                self.assertEqual(self.run_tool(kind, first, self.save(name, pixels, **changes))[0], 2)
        self.assertEqual(self.run_tool("same", first, self.root / "absent")[0], 2)


if __name__ == "__main__":
    unittest.main()
