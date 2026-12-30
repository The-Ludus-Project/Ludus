"""Failure controls for Windows D7 runtime evidence on any host."""

import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

RUNNER = Path(__file__).resolve().parents[2] / "tests/build_contract/windows_qualification.py"
SPEC = importlib.util.spec_from_file_location("windows_qualification", RUNNER)
qualification = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(qualification)


class WindowsQualificationTests(unittest.TestCase):
    def test_required_inventory_rejects_missing_or_duplicate_tests(self):
        qualification.require_inventory(["one", "two"], ["two", "one"])
        for actual in (["one"], ["one", "one", "two"]):
            with self.subTest(actual=actual), self.assertRaisesRegex(RuntimeError, "inventory mismatch"):
                qualification.require_inventory(["one", "two"], actual)

    def test_reference_lane_requires_every_family_and_separates_distinct_kernels(self):
        prefix = "ludus_dxil_reference: "
        raw = "GPU-compute raw AOVs match the CPU oracle: "
        names = [prefix + case for case in ("Hybrid shadows keep a shadow", "Raster shadows and RT1",
                                            "RT2 raster fallback", raw + "permuted pixels diagnostic",
                                            raw + "orthographic emitter")]
        names.append("ludus_dxil_raw_oracles")
        tests = [{"name": name} for name in names]
        separate, grouped = qualification.reference_inventory(tests)
        self.assertEqual((*names[:4], names[-1]), separate)
        self.assertEqual((raw + "orthographic emitter",), grouped)
        for index, name in enumerate(names):
            with self.subTest(name=name), self.assertRaisesRegex(RuntimeError, "Missing DXIL"):
                qualification.reference_inventory(tests[:index] + tests[index + 1:])

    def test_sharded_suites_must_register_every_catch2_shard(self):
        def shard(index, count=3, name=None):
            return {"name": name or f"suite_{index}",
                    "command": ["suite.exe", "--shard-count", str(count), "--shard-index", str(index), "--durations",
                                "yes"]}

        tests = [shard(2), {"name": "other", "command": ["other.exe"]}, shard(0), shard(1)]
        self.assertEqual(qualification.find_shards("suite", tests), ["suite_0", "suite_1", "suite_2"])
        self.assertRegex("suite_12", qualification.test_inventory(["other"], qualification.shard_inventory(["suite"])))
        self.assertNotRegex("suite_x", qualification.test_inventory([], qualification.shard_inventory(["suite"])))
        for name, broken in (("missing shard", [shard(0), shard(2)]),
                             ("no shards", [{"name": "other", "command": ["other.exe"]}]),
                             ("other count", [shard(0), shard(1), shard(2, count=4)]),
                             ("wrong index", [shard(0), shard(1), shard(1, name="suite_2")]),
                             ("unnamed shard", [{"name": "suite_0", "command": ["suite.exe"]}])):
            with self.subTest(name), self.assertRaisesRegex(RuntimeError, "shard|inventory"):
                qualification.find_shards("suite", broken)

    def test_editor_shards_must_partition_the_same_ordered_cases(self):
        target = "ludus_editor_tests"

        def shard(index, order="rand", seed="3", selection="~[reference-compute]"):
            return {"name": f"{target}_{index}",
                    "command": [target, "--shard-count", "2", "--shard-index", str(index),
                                "--order", order, "--rng-seed", seed, selection]}

        for changed in (shard(1, order="decl"), shard(1, seed="4"), shard(1, selection="[other]")):
            with self.subTest(changed=changed), self.assertRaisesRegex(RuntimeError, "same command"):
                qualification.find_shards(target, [shard(0), changed])

    def test_editor_lane_runs_every_registered_shard(self):
        def shard(target, index, count):
            return {"name": f"{target}_{index}",
                    "command": ["suite.exe", "--shard-count", str(count), "--shard-index", str(index)]}

        editor, configuration = qualification.EDITOR_SHARDED_TARGET_TESTS
        listed = [{"name": name, "command": ["test.exe"]} for name in qualification.EDITOR_TESTS]
        listed += [shard(editor, index, 6) for index in range(6)] + [shard(configuration, 0, 1)]
        commands = []

        def run_ctest(tests, *command, capture=False, **options):
            commands.append(command)
            if capture is True:
                return json.dumps({"tests": tests})
            cases = "".join(f'<testcase name="{test["name"]}" status="run"/>' for test in tests)
            report.write_text(f"<testsuite>{cases}</testsuite>", encoding="utf-8")
            return None

        with tempfile.TemporaryDirectory() as directory:
            report = Path(directory) / "editor.xml"
            with mock.patch.object(qualification, "run", lambda *command, **options:
                                   run_ctest(listed, *command, **options)):
                qualification.run_editor_tests("preset", report)
            self.assertEqual(len(commands), 2)
            for test in listed:
                self.assertRegex(test["name"], commands[1][commands[1].index("--tests-regex") + 1])
            for name, broken in (("missing test", listed[1:]),
                                 ("missing shard", [test for test in listed if test["name"] != f"{editor}_5"])):
                commands.clear()
                with self.subTest(name), mock.patch.object(
                        qualification, "run", lambda *command, **options: run_ctest(broken, *command, **options)):
                    with self.assertRaisesRegex(RuntimeError, "inventory mismatch"):
                        qualification.run_editor_tests("preset", report)
                    self.assertEqual(len(commands), 1, "the tests must not run with an incomplete inventory")
            # The sanitized lane runs every Editor shard but leaves the configuration suite to the other lanes.
            sanitized = [test for test in listed if test["name"] != f"{configuration}_0"]
            commands.clear()
            with mock.patch.object(qualification, "run", lambda *command, **options:
                                   run_ctest(sanitized, *command, **options)):
                qualification.run_editor_tests(qualification.ASAN_PRESET, report)
            selection = commands[1][commands[1].index("--tests-regex") + 1]
            self.assertNotRegex(f"{configuration}_0", selection)
            for test in sanitized:
                self.assertRegex(test["name"], selection)

    def test_the_develop_compile_builds_the_runtime_and_editor_targets(self):
        sys.path.insert(0, str(RUNNER.parent))
        try:
            import windows_compile
        finally:
            sys.path.remove(str(RUNNER.parent))
        targets = windows_compile.targets()
        self.assertEqual(len(targets), len(set(targets)))
        self.assertEqual(targets[-2:], ("ludus_editor", "ludus_editor_tests"))
        self.assertLessEqual(set(qualification.TARGET_TESTS + qualification.OTHER_TARGETS + qualification.CPU_GRAPH_TARGETS), set(targets))
        self.assertNotIn("ludus_asan_control_child", targets)
        self.assertIn("ludus_asan_control_child", qualification.runtime_targets(is_sanitized=True))

    def test_both_lanes_require_the_dxil_frame_and_shader_suites(self):
        self.assertIn("ludus_render_graph_dxil_tests", qualification.SHARDED_TARGET_TESTS)
        required_common = ("ludus_render_graph_dxil_skin_parity", "ludus_render_graph_dxil_deferred_shadow_parity",
                           "ludus_renderer_terrain_layer_pixels", "ludus_render_graph_dxil_system_warp_tests",
                           "ludus_renderer_render_tests",
                           "ludus_shader_language_target_tests", "ludus_shader_target_dxil",
                           "ludus_gameplay_weather_tests")
        sanitizer_tests = qualification.SANITIZER_TARGET_TESTS + ("ludus_asan_control",)
        for is_sanitized, required, excluded in (
                (False, qualification.UNSANITIZED_TARGET_TESTS, ("ludus_asan_control",)),
                (True, sanitizer_tests, qualification.UNSANITIZED_TARGET_TESTS)):
            with self.subTest(is_sanitized=is_sanitized):
                expected = qualification.select_tests(is_sanitized)
                for test in required_common + required:
                    self.assertIn(test, expected)
                for test in excluded:
                    self.assertNotIn(test, expected)
                self.assertEqual(len(expected), len(set(expected)))

    def test_terrain_raster_runs_only_in_the_uninstrumented_lane(self):
        suite = "ludus_graphics_terrain_gpu_tests"
        self.assertIn(suite, qualification.select_tests(False))
        self.assertNotIn(suite, qualification.select_tests(True))

    def test_required_ctest_cases_must_run_and_pass(self):
        with tempfile.TemporaryDirectory() as directory:
            report = Path(directory) / "ctest.xml"
            for status, detail in (("notrun", "<skipped/>"), ("fail", "<failure/>"), ("run", "<error/>")):
                with self.subTest(status=status):
                    report.write_text(f'<testsuite><testcase name="test" status="{status}">{detail}'
                                      '</testcase></testsuite>', encoding="utf-8")
                    with self.assertRaisesRegex(RuntimeError, "did not pass"):
                        qualification.check_results(report, ["test"])
            report.write_text('<testsuite><testcase name="test" status="run"><system-out>GPU'
                              '</system-out></testcase></testsuite>', encoding="utf-8")
            self.assertEqual(qualification.check_results(report, ["test"]), {"test": "GPU"})

    def test_performance_limits_reject_missing_and_nonfinite_measurements(self):
        report = {"scenarios": [{"id": "world", "metrics": {"cpu_ns": {"max": 10}}}]}
        with tempfile.TemporaryDirectory() as directory:
            limits = Path(directory) / "limits.json"
            limits.write_text(json.dumps({"schema": 1, "scenarios": {"world": {"cpu_ns": 10}}}))
            qualification.check_performance_limits(report, limits)
            for thresholds in ({}, {"missing": 10}, {"cpu_ns": 9}, {"cpu_ns": float("nan")}):
                limits.write_text(json.dumps({"schema": 1, "scenarios": {"world": thresholds}}))
                with self.subTest(thresholds=thresholds), self.assertRaises(RuntimeError):
                    qualification.check_performance_limits(report, limits)

    def test_gpu_budgets_require_real_memory_accounting(self):
        report = {"scenarios": [{"id": "rhi-ordered-graph-gpu-timing", "metrics": {
            "R7/layers=1/merge=1/peak_api_bytes_maximum": {"max": 100},
            "R7/layers=1/merge=1/gpu_duration_p95_ns": {"max": 50},
            "R7/layers=1/merge=1/api_bytes_available_minimum": {"min": 0, "max": 0},
        }}]}
        with tempfile.TemporaryDirectory() as directory:
            limits = Path(directory) / "limits.json"
            limits.write_text(json.dumps({"schema": 1, "scenarios": {
                "rhi-ordered-graph-gpu-timing": {
                    "R7/layers=1/merge=1/peak_api_bytes_maximum": 100,
                    "R7/layers=1/merge=1/gpu_duration_p95_ns": 50}}}))
            with self.assertRaisesRegex(RuntimeError, "available API allocation"):
                qualification.check_performance_limits(report, limits)
            report["scenarios"][0]["metrics"]["R7/layers=1/merge=1/api_bytes_available_minimum"]["min"] = 1
            qualification.check_performance_limits(report, limits)
            del report["scenarios"][0]["metrics"]["R7/layers=1/merge=1/gpu_duration_p95_ns"]
            # Removing the metric and its threshold must not turn missing evidence into a pass.
            thresholds = json.loads(limits.read_text())
            del thresholds["scenarios"]["rhi-ordered-graph-gpu-timing"]["R7/layers=1/merge=1/gpu_duration_p95_ns"]
            limits.write_text(json.dumps(thresholds))
            with self.assertRaisesRegex(RuntimeError, "p95 GPU limits"):
                qualification.check_performance_limits(report, limits)

    def test_physical_evidence_requires_the_reported_adapter_and_driver(self):
        host = {"adapters": [{"Name": "A GPU", "DriverVersion": "1.2.3", "PNPDeviceID": r"PCI\VEN_AAAA"}]}
        output = "Direct3D 12 hardware adapter 'A GPU'"
        self.assertEqual(qualification.check_adapter(host, output, "A GPU", "1.2.3"), host["adapters"][0])
        with self.assertRaisesRegex(RuntimeError, "one PCI display adapter"):
            qualification.check_adapter(host, output, "A GPU", "0.0")
        for different_adapter in ("Direct3D 12 software adapter 'A GPU'", "Direct3D 12 hardware adapter 'Other'"):
            with self.subTest(adapter=different_adapter), self.assertRaisesRegex(RuntimeError, "Packed World selected"):
                qualification.check_adapter(host, different_adapter, "A GPU", "1.2.3")


if __name__ == "__main__":
    unittest.main()
