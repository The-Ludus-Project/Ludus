"""Known route, steering, sample loss, clock boundaries and within-player comparisons."""
from copy import deepcopy
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from input_controller import collect as collect_controller, schedule as controller_schedule
from input_fixture import make_fixture, record
from input_pairs import calibrate, compare_pair, measure, report
from input_qualification import choose_delay, comparable, qualify, verify_qualification
from input_session import collect, schedule
from input_response import MS, WIDE, route, steering, summarize


def pose(frame, yaw, dx, z=0, x=0, vz=0):
    return dict(frame=frame, pose_ns=frame * 50 * MS, yaw=yaw, delivered_dx=dx, x=x, z=z, vx=0, vz=vz)


def turn(delay=0, site="upper"):
    return dict(identity=dict(mode="turn", source="participant", path="native", location=site,
                              setup={"precision_ns": MS, "display": "screen", "display_mode": "60 Hz"}, player_sha256="player", world_sha256="turn",
                              width=640, height=480, rate=60, delay_ticks=delay),
                cadence=dict(median_ns=17 * MS, p95_ns=19 * MS), missing=[],
                response=dict(input=1, tick=1 + delay, frame=1 + delay, received_ns=10 * MS,
                              app_ns=(12 + 17 * delay) * MS, queue_ns=17 * delay * MS),
                wide=dict(acquisition_ns=(300 + delay * 50) * MS, reversals=1),
                narrow=dict(acquisition_ns=(350 + delay * 80) * MS, reversals=2))


class ResponseTests(unittest.TestCase):
    def test_known_correction(self):
        rows = [pose(0, .5, 0), pose(1, .04, 184), pose(2, -.1, 56), pose(3, -.02, -32)]
        rows.extend(pose(i, -.02, 2 if i == 4 else 0) for i in range(4, 8))
        result = steering(rows, 0, WIDE)
        self.assertEqual(result["first_entry_ns"], 50 * MS)
        self.assertEqual(result["signed_overshoot_rad"], -.1)
        self.assertEqual(result["reversals"], 1)
        self.assertEqual(result["settling_ns"], 300 * MS)
        self.assertEqual(result["acquisition_ns"], 350 * MS)
        self.assertIsNone(steering(rows[:-1], 0, WIDE)["settling_ns"])
        self.assertIsNone(steering(rows[:1], 0, WIDE)["first_entry_ns"])

    def test_segments_and_contact_episode(self):
        rows = [pose(0, .5, 0), pose(1, 0, 200, -.5), pose(2, 0, 0, -1.76, .6, -4),
                pose(3, 0, 0, -1.76, .6, -4), pose(4, 0, 0, -2.5), pose(5, 0, 0, -4.2)]
        rows.extend(pose(i, 0, 0, -4) for i in range(6, 11))
        result = route(rows, 0, 60)
        self.assertEqual(result["completion_ns"], 500 * MS)
        segments = result["segments"]
        self.assertEqual([s["elapsed_ns"] for s in segments.values()], [50 * MS, 150 * MS, 300 * MS])
        self.assertEqual(segments["doorway"]["contacts"], 1)
        self.assertAlmostEqual(segments["stop"]["overshoot_m"], .2)
        short = route(rows[:4], 0, 60)
        self.assertIsNone(short["completion_ns"])
        self.assertEqual(short["segments"]["doorway"]["status"], "incomplete")
        self.assertEqual(short["segments"]["stop"]["status"], "missed")
        self.assertIsNone(short["segments"]["doorway"]["elapsed_ns"])

    def test_trace_preserves_input_and_frame_and_rejects_gaps(self):
        frames = [dict(frame=i, tick=i, input=i-1, intended_ns=0, received_ns=i*MS, consumed_ns=i*MS+1,
                       pose_ns=i*MS+2, present_return_ns=i*MS+3, dx=200 if i == 2 else 0, dy=0,
                       forward=0, right=0, yaw=.5 if i <= 2 else 0, pitch=0, x=0, z=0, vx=0, vz=0) for i in range(1, 6)]
        trace = dict(mode="turn", start_ns=MS, frames=frames, delay_ticks=1, marker_frame=3, rate=60)
        result = summarize(trace)
        self.assertEqual(result["response"]["input"], 2)
        self.assertEqual(result["response"]["app_ns"], MS+3)
        self.assertIsNone(result["display_ns"])
        self.assertEqual(result["missing"], [])
        self.assertNotIn("timing", result)
        for row in frames:
            row.update(target_ns=row["received_ns"] - 100, wake_ns=row["received_ns"] - 10)
        timing = summarize(trace)["timing"]
        self.assertEqual(timing["lateness"]["samples_ns"], [90] * len(frames))
        self.assertEqual(timing["wake_to_receipt"]["median_ns"], 10)
        self.assertEqual(timing["pose_to_return"]["p95_ns"], 1)
        frames[-1]["wake_ns"] += 20
        with self.assertRaisesRegex(ValueError, "pacing timestamps"):
            summarize(trace)
        frames[-1]["wake_ns"] -= 20
        frames[-1]["dx"] = 1
        self.assertEqual(summarize(trace)["pending"], [5])
        frames.pop(1)
        with self.assertRaises(ValueError):
            summarize(trace)

    def test_device_alignment_and_locations(self):
        def observation(run, light):
            return run, dict(input=1, tick=run["response"]["tick"], frame=run["response"]["frame"],
                             aligned=True, actuation_ns=2 * MS, light_ns=light * MS)

        runs = ([observation(turn(), n) for n in (25, 27, 28)] +
                [observation(turn(0, "lower"), n) for n in (30, 32, 33)] +
                [observation(turn(2), n) for n in (59, 61, 62)])
        result = calibrate(runs, MS)
        self.assertEqual(result["lower_minus_upper_ns"], 5 * MS)
        self.assertTrue(result["separated"])
        self.assertEqual(result["delivery"], "comparable")
        self.assertEqual(result["groups"]["upper-0"]["device"]["median_ns"], 8 * MS)
        self.assertEqual(result["groups"]["upper-0"]["host_to_display"]["samples_ns"], [15*MS, 17*MS, 18*MS])
        self.assertEqual(measure(turn(), None), {})
        with self.assertRaises(ValueError):
            measure(turn(), runs[-1][1])
        with self.assertRaises(ValueError):
            choose_delay([1], MS)

    def test_no_false_pairing(self):
        left, right = turn(), turn(2)
        right["narrow"]["acquisition_ns"] = None
        self.assertIsNone(compare_pair(left, right, "narrow", 2)["primary_ns"])
        right["missing"].append("input")
        self.assertIn("excluded", compare_pair(left, right, "wide", 2))
        right["cadence"]["p95_ns"] = 100 * MS
        self.assertFalse(comparable(left, right))
        right["identity"]["world_sha256"] = "other"
        with self.assertRaises(ValueError):
            compare_pair(left, right, "wide", 2)

    def test_within_player_order_and_blind_response(self):
        runs = {str(i): turn(i % 2 * 2) for i in range(12)}
        for name, run in runs.items():
            run["identity"]["trace_sha256"] = name
        pairs = [dict(task="wide", runs=["6", "7"]), dict(task="narrow", runs=["9", "8"]),
                 dict(task="blind", runs=["11", "10"], slower="first")]
        manifest = dict(calibration=[dict(run=str(i)) for i in range(6)],
                        players=[dict(id="A", familiarity="weekly", pairs=pairs)])
        with patch("input_pairs.read_run", side_effect=lambda p: deepcopy(runs[p.name])):
            with self.assertRaisesRegex(ValueError, "qualification directory"):
                report(manifest, Path("."))
            manifest["qualification"] = "scripts"
            with patch("input_pairs.verify_qualification", return_value={"delay_ticks": 2}):
                result = report(manifest, Path("."))
            self.assertEqual(result["blind_counts"], {"delayed": 1})
            self.assertEqual(result["players"]["A"]["narrow_minus_wide_ns"], 60 * MS)
            self.assertEqual(result["calibration"]["delivery"], "unmeasured")
            pairs.append(pairs[0])
            with patch("input_pairs.verify_qualification"), self.assertRaisesRegex(ValueError, "only once"):
                report(manifest, Path("."))

    def test_incomplete_doorway_never_contributes_to_primary(self):
        left, right = turn(), turn(2)
        for run in (left, right):
            run["identity"]["mode"] = "route"
            run.update(steering=dict(settling_ns=200 * MS), completion_ns=None,
                       segments={key: dict(elapsed_ns=100 * MS) for key in ("turn", "doorway", "stop")})
        right["segments"]["doorway"]["elapsed_ns"] = None
        pair = compare_pair(left, right, "route", 2)
        self.assertIsNone(pair["primary_ns"])
        self.assertIsNone(pair["segments_ns"]["doorway"])
        self.assertEqual(pair["segments_ns"]["turn"], 0)

    def test_reject_short_pause_and_release_spacing(self):
        runs = {prefix + str(i): turn(delay) for prefix, delay in (("base", 0), ("delay", 2)) for i in range(3)}
        runs["pause"] = turn()
        for run in runs.values():
            run["identity"]["mode"] = "script"
            run["events"] = [dict(delivered_ns=t * MS, lateness_ns=0) for t in (250, 450, 650)]
        runs["pause"]["identity"]["launcher_pause_ns"] = [[1, 800 * MS + 1]]
        self.assertEqual(qualify(runs, 2)["rejected"], [])
        runs["pause"]["identity"]["launcher_pause_ns"] = []
        runs["pause"]["events"][-1]["delivered_ns"] += 50 * MS
        self.assertEqual(qualify(runs, 2)["rejected"], ["event spacing", "missing or short launcher pause"])

    def test_qualification_checks_retained_evidence(self):
        def script(path):
            name = path.name
            walk = name.startswith("walk")
            run = turn(2 if name.startswith("delay") or name == "walk1" else 0,
                       "lower" if name == "lower" else "upper")
            run["identity"].update(mode="walk" if walk else "script", trace_sha256=name, source="local",
                                   launcher_pause_ns=[[1, 800 * MS + 1]] if name == "pause" else [])
            run["events"] = [dict(delivered_ns=t * MS, lateness_ns=0) for t in (250, 450, 650)]
            if walk:
                run.update(completion_ns=2_000 * MS, segments={"doorway": {"contacts": 0}, "stop": {"overshoot_m": 0}})
            if name == "pause":
                run["cadence"]["p95_ns"] = pause_tail
            return run

        with patch("input_qualification.read_run", side_effect=script):
            pause_tail = 19 * MS
            self.assertEqual(len(verify_qualification(Path("."), turn(), 2)["traces"]), 10)
            changed = turn()
            changed["identity"]["setup"]["display_mode"] = "other"
            with self.assertRaisesRegex(ValueError, "display_mode"):
                verify_qualification(Path("."), changed, 2)
            pause_tail = 26 * MS
            with self.assertRaisesRegex(ValueError, "pause: cadence"):
                verify_qualification(Path("."), turn(), 2)

    def test_concealed_session(self):
        plan = list(schedule(2, False))
        for task, side, order in plan:
            self.assertEqual(sorted(order), [0, 2])
            if task != "route":
                self.assertEqual(side, "left")
        self.assertEqual([side for task, side, _ in plan if task == "route"], ["left", "right"])
        for task in ("route", "wide", "narrow"):
            self.assertEqual({order for label, _, order in plan if label == task}, {(0, 2), (2, 0)})
        self.assertEqual(list(schedule(2, True))[2], ("blind", "left", (2, 0)))
        result = dict(qualification={"delay_ticks": 2}, calibration={"separated": True, "delay_ticks": 2},
                      controls=turn()["identity"])
        with tempfile.TemporaryDirectory() as folder, patch("input_session.report", return_value=result), \
                patch("input_session.digest", return_value="player"), patch("input_session.record") as record, \
                patch("builtins.print"), patch("builtins.input") as prompt:
            source, output = Path(folder) / "base.json", Path(folder) / "session.json"
            source.write_text("{}")
            prompt.return_value = "no"
            collect(Path("player"), source, output, False)
            self.assertFalse(output.exists())
            record.assert_not_called()
            prompt.side_effect = ["yes", "A", "weekly"] + ["", "initial", "corrected"] * 4 + ["", "", "unsure"] + [""] * 8
            collect(Path("player"), source, output, False)
            pairs = json.loads(output.read_text())["players"][0]["pairs"]
            self.assertEqual(pairs[0]["accounts"][0]["initial"], "initial")
            self.assertEqual(pairs[1]["accounts"][1]["prompted"], "corrected")
            self.assertEqual(pairs[2]["slower"], "unsure")
            self.assertEqual([call.args[3] for call in record.call_args_list],
                             [delay for _, _, delays in plan for delay in delays])

    def test_controller_comparisons_are_separate(self):
        plan = list(controller_schedule())
        for path in ("native", "supervised"):
            pairs = [(mode, side, order) for launch, _, mode, side, order in plan if launch == path]
            self.assertEqual([(mode, side) for mode, side, _ in pairs],
                             [("agent-aim", "left")] * 3 + [("agent-route", "left"), ("agent-route", "right")])
            self.assertTrue(all(a[2] != b[2] for a, b in zip(pairs, pairs[1:])))
        self.assertNotEqual(plan[0][-1], plan[1][-1])
        baseline, delayed = turn(), turn(2)
        baseline["identity"].update(mode="agent-aim", source="agent", trace_sha256="controller")
        with self.assertRaisesRegex(ValueError, "separate"):
            compare_pair(baseline, delayed, "wide", 2)
        delayed["identity"].update(mode="agent-aim", source="agent")
        with self.assertRaisesRegex(ValueError, "perceived delay"):
            compare_pair(baseline, delayed, "blind", 2)
        self.assertEqual(compare_pair(baseline, delayed, "wide", 2)["primary_ns"], 100 * MS)
        self.assertEqual(compare_pair(baseline, delayed, "narrow", 2)["primary_ns"], 160 * MS)
        with patch("input_pairs.read_run", return_value=baseline), self.assertRaisesRegex(ValueError, "separate"):
            report({"calibration": [{"run": "agent"}]}, Path("."))

    def test_controller_skips_failed_calibration(self):
        def read(path):
            return turn(2 if path.name == "delay0" else 0)

        with tempfile.TemporaryDirectory() as folder, patch("input_controller.read_run", side_effect=read), \
                patch("input_controller.verify_qualification", side_effect=ValueError("cadence")), \
                patch("input_controller.record") as launch:
            output = Path(folder) / "results"
            report = collect_controller(Path(__file__), Path(folder), output)
            launch.assert_not_called()
            self.assertEqual(report["pairs"], [])
            self.assertEqual(report["participants"], 0)
            self.assertEqual(report["qualification"]["supervised"]["excluded"], "cadence")
            self.assertEqual(json.loads((output / "controller.json").read_text()), report)

    def test_controller_keeps_only_the_qualified_path(self):
        runs = {}

        def launch(player, directory, mode, delay, path, side, setup):
            run = turn(delay)
            run["identity"].update(mode=mode, source="agent", path=path, side=side)
            if mode == "agent-route":
                run.update(steering=dict(settling_ns=200 * MS), completion_ns=None,
                           segments={key: dict(elapsed_ns=None) for key in ("turn", "doorway", "stop")})
            runs[directory] = run

        def read(path):
            return runs[path] if path in runs else turn(2 if path.name == "delay0" else 0)

        with tempfile.TemporaryDirectory() as folder, patch("input_controller.read_run", side_effect=read), \
                patch("input_controller.verify_qualification", side_effect=[ValueError("cadence"), {"delay_ticks": 2}]), \
                patch("input_controller.digest", return_value="player"), patch("builtins.print"), \
                patch("input_controller.record", side_effect=launch):
            report = collect_controller(Path("player"), Path(folder), Path(folder) / "results")
            self.assertEqual(len(report["pairs"]), 5)
            self.assertEqual(len(runs), 10)
            self.assertTrue(all(pair["path"] == "supervised" for pair in report["pairs"]))
            self.assertEqual(report["pairs"][0]["differences"]["narrow"]["primary_ns"], 160 * MS)
            self.assertIsNone(report["pairs"][-1]["differences"]["route"]["primary_ns"])

    def test_controller_launch_identity_and_mirrored_start(self):
        def launch(player, world, directory, mode, delay, location, path, pause):
            (directory / "frames.json").write_text("{}")
            return []

        with tempfile.TemporaryDirectory() as folder, patch("input_fixture.launch", side_effect=launch):
            root = Path(folder)
            for side in ("left", "right"):
                record(Path(__file__), root / side, "agent-route", 2, "native", side=side)
                metadata = json.loads((root / side / "identity.json").read_text())
                self.assertEqual(metadata["source"], "agent")
                self.assertEqual(metadata["side"], side)
            self.assertNotEqual((root / "left/doorway.luplay").read_bytes(), (root / "right/doorway.luplay").read_bytes())
            with self.assertRaisesRegex(ValueError, "setup"):
                record(Path(__file__), root / "live", "route", 2, "native")

    def test_cooked_world_identity(self):
        with tempfile.TemporaryDirectory() as directory:
            first, second = [Path(directory) / name for name in ("a", "b")]
            for path in (first, second):
                make_fixture(path, response_route=True)
            self.assertEqual(first.read_bytes(), second.read_bytes())
            make_fixture(second)
            self.assertNotEqual(first.read_bytes(), second.read_bytes())


if __name__ == "__main__":
    unittest.main()
