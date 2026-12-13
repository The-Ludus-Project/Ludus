"""Check the report against the original counter deltas and successful event counts."""
import unittest

from analyze import FRAMES, SEGMENTS
from audit_energy import audit
from energy import SECOND, measure, report
from example_energy import make_example


class EnergyTests(unittest.TestCase):
    def setUp(self):
        self.data = make_example()
        self.plan = self.data["plan"]
        self.first = self.data["blocks"][0][0]
        self.capture = self.first["windows"]["authored"]

    def test_paired_reversal_and_weighted_estimate(self):
        output = report(self.data)
        self.assertIn("CONTROLLED EXAMPLE ONLY", output)
        self.assertIn("whole-system", output)
        self.assertIn("accepted present submission", output)
        self.assertIn("aggregate of active windows only", output)
        self.assertIn("60 Hz is a pacing target", output)
        self.assertIn("Long gaps/gaps", output)
        self.assertIn("2 complete pairs", output)
        self.assertIn("3 | excluded | full | missing partner", output)
        self.assertIn("Completed 59 ticks, expected 60", output)
        rows = [row.split(" | ") for row in output.splitlines() if " | route | " in row and " then " in row]
        self.assertEqual([row[2] for row in rows], ["full then half", "half then full"])
        for row, block in zip(rows, self.data["blocks"]):
            ratios = {}
            for run in block:
                windows = [run["windows"][name] for name in ("authored", "wide")]
                ratios[run["setting"]] = sum(w["counter_j"][1] - w["counter_j"][0] for w in windows) / sum(
                    len(w["events"]) for w in windows)
            self.assertAlmostEqual(float(row[-1]), ratios["half"] - ratios["full"])
        self.assertLess(float(rows[0][-1]), 0)
        self.assertGreater(float(rows[1][-1]), 0)
        self.assertIn(f"route full / half J/frame {33/238:.7g} / {33/240:.7g}", output)
        self.assertIn("pooled GPU p95 ms 2 / 3. Inconclusive", output)
        self.assertIn(f"{17 / 120 * SECOND / (960 * 640):.7g}", output)

    def test_stationary_zero_presentations_and_resumption(self):
        output = report(self.data)
        self.assertIn("stationary | full | 1 | 5 | 5 | 3 | 0 | 0 | 0 | — | —", output)
        self.assertIn("stationary full / half J/stop 5 / 4", output)
        self.first["windows"]["stationary"]["resumed"] = False
        self.assertIn("resumed endpoint mismatch", report(self.data))

    def test_window_failure_survives_route_average(self):
        output = report(self.data)
        self.assertIn("11 / 60 / power | 5 / 60 / pass", output)
        self.assertIn("17 / 120 / pass | 16 / 120 / pass", output)
        self.assertIn("Confirm separately", output)

    def test_shared_half_open_window(self):
        self.plan["uncertainty_ns"] = 0
        start, end = self.capture["range_ns"]
        self.capture["events"] = [[start - 1, 7], [start, 8], [end - 1, 9], [end, 10]]
        sample = measure(self.plan, "authored", self.capture)
        self.assertEqual(sample.gpu_ns, [8, 9])
        self.assertEqual(sample.intervals_ns, [SECOND - 1])
        self.assertEqual(sample.per_frame, 11 / 2)
        self.plan["uncertainty_ns"] = 1
        with self.assertRaisesRegex(ValueError, "clock uncertainty"):
            measure(self.plan, "authored", self.capture)

    def test_bad_capture_never_supplies_a_ratio(self):
        for change in (dict(lost_events=1), dict(coverage_ns=[0, 1]), dict(events=[]),
                       dict(events=[[2 * SECOND + 5000, 0]]), dict(counter_j=[1, 1]),
                       dict(markers=["door", "wrong endpoint"]), dict(screenshot=""),
                       dict(ticks=59), dict(counter_j=[0, float("nan")])):
            with self.subTest(change=change):
                self.first["windows"]["authored"] = dict(self.capture, **change)
                output = report(self.data)
                self.assertIn("1 | excluded", output)
                self.assertIn("1 complete pair", output)
                self.assertNotIn("1 | authored | full |", output)
                self.assertNotIn("Lower observed energy", output)

    def test_no_choice_from_one_order_or_failed_quality_or_timing(self):
        self.plan["power_limit_w"] = 12
        self.data["blocks"] = self.data["blocks"][:2]
        for block in self.data["blocks"]:
            for run in block:
                for name in ("authored", "wide"):
                    run["windows"][name]["counter_j"] = [0, 10 if run["setting"] == "full" else 5]
        self.assertIn("Lower observed energy for half", report(self.data).splitlines()[-1])
        self.capture["quality"] = False
        self.assertIn("No equal-budget choice", report(self.data).splitlines()[-1])
        self.capture["quality"] = True
        for event in self.capture["events"]:
            event[1] = 13_000_000
        self.assertIn("No equal-budget choice", report(self.data).splitlines()[-1])
        self.data["blocks"][1].reverse()
        self.assertIn("Repeat in reverse order", report(self.data))

    def test_archived_timing_does_not_imply_energy(self):
        result = list(audit())
        self.assertIn("full | authored | 1200 | 20.150 | 59.553 | 16.938 | 641 | 1.772", result)
        self.assertIn("half | holdout | 1200 | 21.128 | 56.796 | 17.382 | 598 | 1.190", result)
        self.assertIn("Inconclusive", result[-1])
        self.assertNotIn("J/frame", " ".join(result))

    def qualify_runs(self, package):
        self.data["blocks"] = self.data["blocks"][:2]
        for block in self.data["blocks"]:
            for run in block:
                run["package"] = package
                run["gpu_budget"] = {"segments": {
                    name: dict(available=FRAMES, frames=FRAMES, gpu_ms=dict(p95=2)) for name in SEGMENTS}}

    def test_fixture_needs_all_three_qualified_holds_even_for_one_window(self):
        self.plan["scope"] = "fixture"
        self.plan["windows"] = {"authored": dict(self.plan["windows"]["authored"], ticks=0)}
        self.qualify_runs(self.plan["package"])
        for block in self.data["blocks"]:
            for run in block:
                run["windows"]["authored"]["ticks"] = 0
        self.assertIn("2 complete pairs", report(self.data))
        self.first["gpu_budget"]["segments"]["holdout"]["available"] -= 1
        self.assertIn("failed GPU qualification for holdout", report(self.data))
        self.first["package"] = "replacement"
        self.assertIn("Mismatched Release package", report(self.data))

    def test_standalone_identity_and_matched_replay(self):
        self.plan.update(scope="standalone", standalone_sha256="a" * 64, qualification="matched-pacing.json")
        self.qualify_runs(self.plan["standalone_sha256"])
        self.assertIn("2 complete pairs", report(self.data))
        self.first["replay"] = "different input"
        self.data["blocks"][1][0]["complete"] = False
        output = report(self.data)
        self.assertIn("Unmatched conditions or input replay", output)
        self.assertIn("Missing route endpoint", output)
        self.assertIn("0 complete pairs", output)
        self.assertNotIn("Lower observed energy", output)

    def test_mismatched_protocol(self):
        for change in (dict(package="new build"), dict(scope="fixture"), dict(boundary="EndFrame"),
                       dict(error_j=.00001)):
            with self.subTest(change=change), self.assertRaises(ValueError):
                report(dict(self.data, plan=dict(self.plan, **change)))
        self.data["idle"]["game_closed"] = False
        with self.assertRaisesRegex(ValueError, "game closed"):
            report(self.data)


if __name__ == "__main__":
    unittest.main()
