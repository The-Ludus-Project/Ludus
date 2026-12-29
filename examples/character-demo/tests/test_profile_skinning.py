"""The A5 report reader must reject invalid GPU measurements even with python -O."""

import math
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from profile_skinning import summarize


def make_report():
    def sample(frame):
        return {"frameNs": frame, "litNs": 50, "presentationNs": 100}

    def pair(i):
        # The median of paired differences differs from the difference of medians.
        return {"raster": sample(100 + i), "baked": sample(100 + (i + 1) % 32)}

    single = [pair(i) for i in range(32)]
    multiple = [pair(i) for i in range(32)]
    for entry in multiple:
        for sample in entry.values():
            sample["shadowNs"] = 90
    return {"tick": 300, "adapter": "fixture", "characterVertices": 10, "single": single, "multiple": multiple}


class SkinningReportTests(unittest.TestCase):
    def test_pairs_before_taking_median_and_uses_frame_probe(self):
        values = summarize(make_report())
        self.assertEqual(values["multiple", "frameNs"], (115.5, 115.5, -1))
        self.assertNotIn(("single", "shadowNs"), values)

    def test_rejects_missing_pairs_and_unexpected_shadow(self):
        report = make_report()
        report["multiple"].pop()
        with self.assertRaises(ValueError):
            summarize(report)
        report = make_report()
        report["single"][0]["raster"]["shadowNs"] = 0
        with self.assertRaises(ValueError):
            summarize(report)

    def test_rejects_invalid_timing_in_either_path(self):
        for path in ("raster", "baked"):
            for value in (None, True, -1, math.nan, math.inf, 0):
                with self.subTest(path=path, value=value):
                    report = make_report()
                    report["multiple"][-1][path]["frameNs"] = value
                    with self.assertRaises(ValueError):
                        summarize(report)


if __name__ == "__main__":
    unittest.main()
