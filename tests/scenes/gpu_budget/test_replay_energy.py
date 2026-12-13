"""Verify the evidence replay without loading macOS libraries or starting a game."""
import gzip
import json
from pathlib import Path
import tempfile
import unittest
from zipfile import ZipFile

from analyze import FRAMES, SEGMENTS
from capture_energy import ACTIVE, HOLD
from energy import EVIDENCE, measure
from example_energy import make_example
from replay_energy import check_foreground, check_trace, interval, marker, read_window, render_trial


class CaptureTests(unittest.TestCase):
    def test_meter_width_and_direction(self):
        self.assertEqual(interval([[10, 14, 0], [50, 56, 50]], 3)["range_ns"], [12, 53])
        for readings in ([[10, 17, 10], [50, 56, 50]], [[10, 13, 0]], [[10, 13, 10], [50, 55, 9]],
                         [[10, 13, 10], [12, 17, 12]]):
            with self.subTest(readings=readings), self.assertRaises(ValueError):
                interval(readings, 3)

    def test_stop_requires_foreground_evidence(self):
        times = [(i * 100_000_000, True) for i in range(10)]
        bounds = [50_000_000, 850_000_000]
        check_foreground(times, bounds)
        for observations in ([], times[::-1], times[1:], times[:-1], times[:3] + times[6:],
                             times[:4] + [(400_000_000, False)] + times[5:]):
            with self.subTest(observations=observations), self.assertRaises(ValueError):
                check_foreground(observations, bounds)

    def test_lost_event_and_changed_work(self):
        events = [[tick * 100, tick, tick, 1] for tick in range(1, HOLD * len(SEGMENTS) + 1)]
        endpoint = marker(events[-1])
        check_trace(events, endpoint)
        with self.assertRaisesRegex(ValueError, "different state"):
            check_trace(events, "missing")
        with self.assertRaisesRegex(ValueError, "Incomplete"):
            check_trace(events[:-1], endpoint)
        events[500][1] += 1
        with self.assertRaisesRegex(ValueError, "Lost event"):
            check_trace(events, endpoint)

    def test_counter_observations_at_gameplay_markers(self):
        events = [[tick * 100, tick, tick, 23] for tick in range(1, HOLD + 1)]
        start, end = ACTIVE
        readings = [[start * 100 + 10, start * 100 + 14, 100], [end * 100 + 10, end * 100 + 14, 200]]
        raw = dict(events=events, readings=dict(authored=readings))
        window = read_window("authored", raw, 0, [1] * FRAMES, 2)
        self.assertEqual(window["ticks"], end - start)
        self.assertEqual(window["markers"], [marker(events[start - 1]), marker(events[end - 1])])
        readings[0] = [start * 100 + 110, start * 100 + 114, 100]
        with self.assertRaisesRegex(ValueError, "missed"):
            read_window("authored", raw, 0, [1] * FRAMES, 2)

    def test_stop_uses_actual_time_within_declared_tolerance(self):
        example = make_example()
        plan = example["plan"]
        stop = example["blocks"][0][0]["windows"]["stationary"]
        stop["range_ns"][1] += 500
        with self.assertRaisesRegex(ValueError, "duration"):
            measure(plan, "stationary", stop)
        plan["windows"]["stationary"]["tolerance_ns"] = 500
        observed = measure(plan, "stationary", stop)
        self.assertAlmostEqual(observed.seconds, 1.0000005)
        self.assertAlmostEqual(observed.joules, 5)
        stop["range_ns"][1] += 1
        with self.assertRaisesRegex(ValueError, "duration"):
            measure(plan, "stationary", stop)

    def check_route_differences(self, root, config, result):
        rows = [line.split(" | ") for line in result.splitlines()
                if " | route | " in line and " then " in line]
        for row in rows:
            block = config["order"][int(row[0]) - 1]
            costs = {}
            for name in block:
                with gzip.open(root / name / "capture.json.gz", "rt") as stream:
                    raw = json.load(stream)
                energy = 0
                count = 0
                for window in ("authored", "wide"):
                    start, end = raw["readings"][window]
                    energy += end[2] - start[2]
                    count += sum(sum(start[:2]) <= 2 * event[0] < sum(end[:2]) for event in raw["events"])
                self.assertEqual(count, 1200)
                costs[raw["setting"]] = energy / 1e9 / count
            self.assertAlmostEqual(float(row[-1]), costs["half"] - costs["full"], places=9)
        return len(rows)

    def test_archived_reports_reproduce_from_raw_inputs(self):
        archive = EVIDENCE.with_name("apple-m5-energy.zip")
        with tempfile.TemporaryDirectory() as cache, ZipFile(archive) as evidence:
            evidence.extractall(cache)
            for attempt in ("initial", "repeat"):
                root = Path(cache) / attempt
                config = json.loads((root / "trial.json").read_text())
                result = render_trial(root)
                self.assertEqual(result + "\n", (root / "report.txt").read_text())
                self.assertIn("Inconclusive", result)
                pairs = self.check_route_differences(root, config, result)
                if attempt == "initial":
                    self.assertEqual(pairs, 0)
                else:
                    self.assertGreaterEqual(pairs, 2)
                    self.assertIn("2 | excluded | half then full", result)
                    self.assertNotIn("2 | route |", result)
                    self.assertIn("Blocks from 4 onward measure stationary play only", result)
                    self.assertIn("Game was outside the foreground", result)
                    self.assertIn("6 | excluded | full then half", result)
                    self.assertIn("7 | excluded | half then full", result)
                    self.assertIn("authored has 1199/1200 GPU samples", result)
                    self.assertNotIn("stationary full / half J/stop", result)
                for block in config["order"] + config.get("stop_only", []):
                    for name in block:
                        with gzip.open(root / name / "capture.json.gz", "rt") as stream:
                            run = json.load(stream)
                        self.assertEqual(run["package"], config["plan"]["standalone_sha256"])
                        check_trace(run["events"], config["plan"]["endpoint"])


if __name__ == "__main__":
    unittest.main()
