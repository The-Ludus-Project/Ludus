"""Constructed captures only. Never qualify a machine or assert an elapsed-time budget in CI."""
from dataclasses import replace
from datetime import datetime, timedelta
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import runtime_profile as profile
import viewport_pilot as pilot
import viewport_review as review

PLAN = {"lane": "fixture", "base": "a" * 40, "head": "b" * 40, "gpu_class": "gpu-apple-test",
        "device": "test Metal", "frequency_policy": "managed", "minimum_percent": 10, "maximum_load": 2}
ADAPTER = ["Apple Test".encode().hex(), "0", "0", "0", "1", "0"]
CONDITIONS = dict(pilot.QUIET, load_average_1m={"start": 0.3, "end": 0.5})


def log(value, mode):
    size = "1600,1200" if mode.endswith("-large") else "1280,960"
    warmup = 15 if mode.startswith("long") else 5
    lines = ["R7ADAPTER," + ",".join(ADAPTER), f"EDVIEWROUTE,{warmup},30," + "f" * 64]
    for i in range(30):
        lines += [f"EDVIEW,analytic-lights,{i},200,300,{value if i != 9 else value * 2}",
                  f"EDVIEWSTEP,{i},{i+1},{size}"]
    return "\n".join(lines)


class Sessions(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        (self.root / "plan.json").write_text(json.dumps(PLAN))
        self.timestamp = datetime(2026, 1, 1)
        self.index = 0

    def job(self, phase, index, warmup="ordinary", *, long=102, head=115, conditions=CONDITIONS):
        directory = self.root / f"job-{self.index:03}"
        self.index += 1
        directory.mkdir()
        job = [phase, index, warmup]
        metadata = {"plan": PLAN, "job": job, "seconds": 5, "fixture": "c" * 64, "quiet": pilot.QUIET}
        (directory / "session.json").write_text(json.dumps(metadata))
        for number, (role, mode, count) in enumerate(pilot.schedule(*job)):
            run = directory / str(number)
            (run / "logs").mkdir(parents=True)
            self.timestamp += timedelta(minutes=1)
            value = head if role == "head" else long if mode.startswith("long") else 100
            samples = [value] * count
            logs = [f"logs/{pilot.SCENARIO}-run-{i}.log" for i in range(count)]
            for name in logs:
                (run / name).write_text(log(value, mode))
            adapter = profile.decode_adapter(ADAPTER)
            scenario = {"id": pilot.SCENARIO, "status": "passed", "observations": {"R7ADAPTER": ADAPTER},
                        "adapter": adapter, "environment": {pilot.REGIMEN: mode}, "command": ["test"],
                        "warmup": 1, "repetitions": count, "logs": logs, "metrics": {pilot.METRIC: profile.summarize(samples)}}
            report = {"schema": 1, "created_utc": self.timestamp.strftime("%Y-%m-%dT%H:%M:%SZ"),
                      "preset": pilot.PRESET, "compiler": "clang", "percentile_method": "nearest-rank",
                      "git": {"commit": PLAN["head" if role == "head" else "base"], "dirty": False},
                      "host": {"system": "Darwin", "release": "test", "processor": "Apple Test"},
                      "device": profile.device_identity(PLAN["device"], {PLAN["gpu_class"]}, [{"model": "Apple Test"}],
                                                        [scenario]), "host_conditions": conditions,
                      "timing_policy": "report-only", "scenarios": [scenario]}
            (run / "report.json").write_text(json.dumps(report))
        return directory

    def test_warmup_control_and_independent_confirmation(self):
        for i in range(4):
            self.job("warmup", i)
        for i in range(4, 9):
            self.job("calibrate", i)
        self.assertNotIn("calibration", pilot.analyze(self.root))
        self.job("calibrate", 9)
        self.job("pair", 0)
        result = pilot.analyze(self.root)
        self.assertEqual(result["excluded"], [])
        self.assertEqual(result["advisory"]["action"], "rerun")
        self.assertEqual(result["calibration"]["medians_ns"], [100] * 10)
        self.assertEqual(result["sessions"][1]["runs"][0]["regimen"], "long")
        pair = result["sessions"][-1]
        self.assertEqual([r["role"] for r in pair["runs"] if r["regimen"] == "ordinary"],
                         ["base", "head", "control", "head", "base", "control", "base", "head", "control"])
        self.assertEqual([r["revision"] for r in pair["runs"] if r["regimen"] == "ordinary"],
                         ["base", "head", "base", "head", "base", "base", "base", "head", "base"])
        self.assertNotIn("action", pair["comparison"]["exploratory"])
        self.assertEqual(pair["comparison"]["baseline"]["control_change_percent"], 0)
        self.job("pair", 1)
        result = pilot.analyze(self.root)
        self.assertEqual(result["advisory"]["action"], "investigate")
        self.assertEqual(result["accepted_seconds"], 60)
        self.assertEqual(result["next"][0], "done")

    def test_incomplete_pair_cannot_publish_an_effect(self):
        for index in range(10):
            self.job("warmup" if index < 4 else "calibrate", index)
        directory = self.job("pair", 0)
        path = directory / f"1/logs/{pilot.SCENARIO}-run-0.log"
        path.write_text(path.read_text().replace("EDVIEW,analytic-lights,9,", "LOST,analytic-lights,9,"))
        result = pilot.analyze(self.root)
        self.assertIn("missing ordinals [9]", result["excluded"][0]["reason"])
        self.assertNotIn("advisory", result)
        self.assertEqual(result["next"], ("pair", 0, "ordinary"))

    def test_material_shift_discards_all_warmup_sessions(self):
        for i in range(4):
            self.job("warmup", i, long=80)
        self.assertEqual(pilot.analyze(self.root)["next"], ("calibrate", 0, "long"))
        for i in range(10):
            self.job("calibrate", i, "long", long=80 + i)
        result = pilot.analyze(self.root)
        self.assertEqual(result["calibration"]["medians_ns"], list(range(80, 90)))
        self.assertEqual(result["calibration"]["threshold_percent"], 11.25)

    def test_rejections_do_not_seed_identity_or_count_as_jobs(self):
        for override in ({"power_source": "battery"}, {"low_power_mode": True}, {"cpu_boost": True},
                         {"load_average_1m": {"start": None, "end": 1}}, {"load_average_1m": {"start": 1, "end": 3}}):
            self.job("warmup", 0, conditions=dict(CONDITIONS, **override))
        self.job("warmup", 0)
        for key, value in (("compiler", "other"), ("git", {"dirty": True, "commit": PLAN["base"]}),
                           ("host", {"system": "Darwin", "release": "other", "processor": "Apple Test"}),
                           ("ci", {"RUNNER_ENVIRONMENT": "github-hosted"})):
            path = self.job("warmup", 1) / "0/report.json"
            path.write_text(json.dumps(dict(json.loads(path.read_text()), **{key: value})))
        result = pilot.analyze(self.root)
        self.assertEqual(len(result["sessions"]), 1)
        self.assertEqual(len(result["excluded"]), 9)
        (self.root / "plan.json").write_text(json.dumps(dict(PLAN, maximum_load=4)))
        self.assertEqual(pilot.analyze(self.root)["sessions"], [])

    def test_missing_duplicated_reordered_or_changed_steps_never_receive_a_verdict(self):
        self.job("warmup", 0)
        for before, after in (("analytic-lights,8,", "analytic-lights,9,"), ("EDVIEWSTEP,8,", "LOST,8,"),
                              ("1280,960", "1600,1200"), ("f" * 64, "d" * 64), (",300,102", ",300,0")):
            path = self.job("warmup", 1) / f"0/logs/{pilot.SCENARIO}-run-0.log"
            path.write_text(path.read_text().replace(before, after))
        result = pilot.analyze(self.root)
        self.assertEqual(len(result["excluded"]), 5)
        self.assertNotIn("advisory", result)

    def test_accepts_actual_runner_report_and_ignores_mesh_measurements(self):
        scenario, = [s for s in profile.load_manifest(Path(__file__).resolve().parents[2] / profile.MANIFEST_PATH)
                     if s.id == pilot.SCENARIO]
        executable = self.root / scenario.executable
        executable.parent.mkdir(parents=True)
        executable.touch()

        def run(command, **options):
            Path(command[-1]).write_text('[{"ph":"X","name":"orbit","ts":1,"dur":2}]')
            text = log(100, options["env"][pilot.REGIMEN])
            mesh = [f"EDVIEW,mesh-lights,{i},200,300,9000" for i in range(30)]
            return subprocess.CompletedProcess(command, 0, "\n".join([text, *mesh]))

        destination = self.root / "job-0/0"
        with patch.object(profile, "git_identity", return_value={"commit": PLAN["base"], "dirty": False}), \
             patch.object(profile, "host_identity", return_value={"system": "Darwin", "release": "test", "machine": "arm64",
                                                                 "processor": "Apple Test", "logical_cpus": 10}), \
             patch.object(profile, "ci_identity", return_value=None), patch.object(profile, "read_load_average", return_value=1):
            profile.run_scenarios(self.root, pilot.PRESET, self.root, destination,
                                  [(replace(scenario, environment=((pilot.REGIMEN, "ordinary"),)), None)],
                                  {"gpu", PLAN["gpu_class"]}, compiler="clang", device=PLAN["device"], runner=run,
                                  system_gpus=lambda: [{"model": "Apple Test"}], host_conditions=lambda: pilot.QUIET)
        _, runs, _ = pilot.read_run(destination, PLAN, "base", "ordinary", 3)
        self.assertEqual([run["p95_ns"] for run in runs], [100] * 3)

    def test_capture_fails_closed_before_running_on_busy_machine(self):
        with patch.object(pilot.platform, "system", return_value="Darwin"), \
             patch.object(pilot, "trusted_build", return_value=(profile.load_manifest(
                 Path(__file__).resolve().parents[2] / profile.MANIFEST_PATH)[0], "d" * 64, "clang")), \
             patch.object(profile, "observe_host_conditions", return_value=pilot.QUIET), \
             patch.object(profile, "read_load_average", return_value=8), patch.object(profile, "run_scenarios") as run:
            pilot.capture(self.root, pilot.analyze(self.root), self.root, None)
        run.assert_not_called()
        self.assertIn("load", pilot.analyze(self.root)["excluded"][0]["reason"])

    def test_walkthrough_preserves_inputs_and_gaps(self):
        path = self.job("warmup", 0) / "0/report.json"
        key = review.answer_key(path)
        cases = review.examples(key)["cases"]
        self.assertEqual(cases[1]["raw"], cases[3]["raw"])
        self.assertEqual(cases[1]["decision"], cases[3]["decision"])
        self.assertEqual([case["decision"]["action"] for case in cases[:5]],
                         ["no follow-up", "no follow-up", "rerun", "no follow-up", "investigate"])
        for case in cases[5:7]:
            values = [pilot.change(a, b) for a, b in zip(case["raw"]["base_ns"], case["raw"]["head_ns"])]
            self.assertEqual(case["interval"], [min(values), max(values)])
            self.assertEqual(case["decision"]["action"], "rerun")
        for case in cases[7:]:
            self.assertNotIn("effect_percent", case["decision"])
            self.assertEqual(case["decision"]["action"], "incomparable")
        for case in cases[8:]:
            self.assertEqual(len(case["raw"]["head"]["observations"]), 27)
        self.assertEqual([gap["ordinal"] for gap in cases[9]["raw"]["head"]["missing"]], [8, 9, 10])
        self.assertEqual(cases[10]["raw"]["base"]["missing"][0]["reason"], "unresolved")
        self.assertEqual(len(key["steps"]), 30)

    def test_strict_boundary_separated_ranges_and_failed_repeat(self):
        self.assertFalse(pilot.compare([100], [110], 10)["signal"])
        self.assertFalse(pilot.compare([100, 100, 120], [115, 119, 121], 10)["signal"])
        repeat = pilot.compare([100], [102], 10)
        self.assertEqual(pilot.compare([100], [120], 10, repeat)["confirmation"], "not reproduced")


if __name__ == "__main__":
    unittest.main()
