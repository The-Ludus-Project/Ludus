"""Unit tests for apply_visibility_fix.py edit helpers."""

import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import apply_visibility_fix  # noqa: E402


class ApplyVisibilityFixTests(unittest.TestCase):
    def test_utf16_offset_handles_surrogate_pair_and_accent(self):
        line = "/* \u00e9\U0001F600 */ originWorld = hit.PositionWorld"
        # '/* ' (3) + é (1) + 😀 (2 UTF-16 code units) + ' */ ' (4) = 10
        self.assertEqual(apply_visibility_fix.utf16_offset_to_index(line, 10), len("/* \u00e9\U0001F600 */ "))
        with self.assertRaises(ValueError):
            apply_visibility_fix.utf16_offset_to_index(line, 5)

    def test_apply_text_edits_replaces_named_origin_on_crlf(self):
        text = "first\r\n/* \U0001F600 */ originWorld = hit.PositionWorld,\r\nlast\r\n"
        # '/* ' (3) + 😀 (2 UTF-16 code units) + ' */ ' (4) = 9
        edits = [
            {
                "range": {"start": {"line": 1, "character": 9}, "end": {"line": 1, "character": 20}},
                "newText": "receiver",
            },
            {
                "range": {"start": {"line": 1, "character": 26}, "end": {"line": 1, "character": 40}},
                "newText": "",
            },
        ]
        self.assertEqual(
            apply_visibility_fix.apply_text_edits(text, edits),
            "first\r\n/* \U0001F600 */ receiver = hit,\r\nlast\r\n",
        )

    def test_apply_text_edits_rejects_overlapping_spans(self):
        edits = [
            {"range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 4}}, "newText": "a"},
            {"range": {"start": {"line": 0, "character": 2}, "end": {"line": 0, "character": 6}}, "newText": "b"},
        ]
        with self.assertRaises(ValueError):
            apply_visibility_fix.apply_text_edits("abcdef", edits)


if __name__ == "__main__":
    unittest.main()
