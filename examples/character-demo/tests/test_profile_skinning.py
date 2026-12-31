"""The A5 report reader must reject invalid GPU measurements even with python -O."""

import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from profile_skinning import evaluate_trial, main, summarize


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


def make_trial_run(cost=150_000, frame=2_000_000, shadow=1):
    report = make_report()
    report.update(linuxX64Release=True, vulkan=True, software=False, driverVersion=123, warmupPairs=8)
    for pair in report["single"]:
        pair["raster"]["frameNs"] = 900_000
        pair["baked"]["frameNs"] = 850_000
    for pair in report["multiple"]:
        pair["raster"]["frameNs"] = frame
        pair["baked"]["frameNs"] = frame - cost - 50_000
        pair["raster"]["shadowNs"] += shadow
    return report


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


class SkinningTrialTests(unittest.TestCase):
    def test_requires_all_three_strict_thresholds_in_every_run(self):
        runs = [make_trial_run() for _ in range(3)]
        trial = evaluate_trial(runs)
        self.assertTrue(trial["investigateCompute"])
        self.assertEqual(trial["estimates"][0]["additionalNs"], 150_000)
        for change in ({"cost": 100_000, "frame": 1_500_000}, {"frame": 3_000_000}, {"shadow": 0}, {"shadow": -1}):
            with self.subTest(change=change):
                runs[1] = make_trial_run(**change)
                self.assertFalse(evaluate_trial(runs)["investigateCompute"])

    def test_compute_needs_dispatch_history_headroom_and_repeatable_savings(self):
        runs = [make_trial_run() for _ in range(3)]
        for report in runs:
            report.update(posedBytes=100, residentVertexHistoryBytes=200, peakVertexHistoryBytes=300)
            for pair in report["multiple"] + report["single"]:
                pair["compute"] = dict(pair.pop("baked"), deformationNs=20_000)
        self.assertTrue(evaluate_trial(runs, "compute")["meetsComputeBudgets"])
        runs[1]["multiple"][0]["compute"]["frameNs"] = 20_000_000
        runs[1]["multiple"][1]["compute"]["frameNs"] = 20_000_000
        self.assertFalse(evaluate_trial(runs, "compute")["meetsComputeBudgets"])
        with self.assertRaises(ValueError):
            evaluate_trial([runs[0], runs[0], dict(runs[0], peakVertexHistoryBytes=100)], "compute")
        runs[1]["single"][0]["compute"]["deformationNs"] = 0
        with self.assertRaises(ValueError):
            evaluate_trial(runs, "compute")

    def test_rejects_diagnostic_and_mismatched_runs(self):
        runs = [make_trial_run(), make_trial_run()]
        with self.assertRaises(ValueError):
            evaluate_trial(runs)
        for change in ({"software": True}, {"software": None}, {"linuxX64Release": False}, {"vulkan": False},
                       {"adapter": "other"}, {"driverVersion": 456}, {"characterVertices": 11}, {"warmupPairs": 0}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                evaluate_trial([*runs, {**make_trial_run(), **change}])

    @patch("builtins.print")
    def test_trial_publishes_all_samples_only_after_success(self, _print):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "trial.json"
            output.write_bytes(b"previous")
            arguments = ["profile_skinning.py", "demo", "--trial", "revision", "--output", str(output)]

            statuses = iter([0, 77, 0, 0, 0])

            def measure(command, timeout):
                path = Path(command[-1]) / "skinning.json"
                self.assertFalse(path.exists())
                path.write_text(json.dumps(make_trial_run()), encoding="utf-8")
                return subprocess.CompletedProcess(command, next(statuses))

            with (patch.object(sys, "argv", arguments),
                  patch("profile_skinning.subprocess") as child):
                child.run.side_effect = measure
                self.assertEqual(main(), 77)
                self.assertEqual(child.run.call_count, 2)
                self.assertEqual(output.read_bytes(), b"previous")
                self.assertEqual(main(), 0)
                self.assertEqual(child.run.call_count, 5)
            trial = json.loads(output.read_bytes())
            self.assertEqual(trial["revision"], "revision")
            self.assertEqual(trial["runs"], [make_trial_run()] * 3)
            self.assertTrue(trial["investigateCompute"])


if __name__ == "__main__":
    unittest.main()
