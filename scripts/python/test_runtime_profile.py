"""Runtime profiling runner: manifest contract, parsers, device identity, failure semantics and comparison."""
import copy
import json
import os
import runpy
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

import runtime_profile
import runtime_profile_history as history

ROOT = Path(__file__).resolve().parents[2]

# Captured from the Profile-flavor harnesses; trimmed but unedited lines.
THREADING_OUTPUT = """jobs=256 iterations=0 workers=0 median_ns=1833 checksum=256
jobs=256 iterations=0 workers=4 median_ns=27167 checksum=256
jobs=256 iterations=10000 workers=4 median_ns=803750 checksum=18367026793921049022
"""
STRINGS_OUTPUT = """String_bytes,48
SharedString_bytes,8
case,ns_per_operation
unique_construct_assign,26
xxh3_64,3
checksum,26371200
"""
INPUT_OUTPUT = """# Ludus keyboard reducer — performance evidence
allocations: construction=1, hot-loop(5000 iters)=0
idle step:              median=42.0 ns  p95=42.0 ns
256 transitions/256 bindings (map=Ok): median=20292.0 ns  p95=20791.0 ns
trace off: median=42.0 ns   trace on: median=42.0 ns
"""
CONTAINER_OUTPUT = """count,sorted_lookup_ns,hash_lookup_ns,tree_lookup_ns,sorted_insert_ns,hash_insert_ns,sorted_storage_bytes
1,4.86,7.35,5.82,3.25,37.83,16
16,9.97,6.03,15.08,11.81,20.18,256
"""
# The line shapes ludus_rhi_render_tests prints with LUDUS_RHI_BENCHMARK=1, with
# fewer samples. "Apple M5" is 4170706c65204d35 in hex.
ADAPTER_LINE = "R7ADAPTER,4170706c65204d35,0,0,0,1,0"
SOFTWARE_ADAPTER_LINE = "R7ADAPTER,6c6c766d70697065,65541,0,0,1,1"
RHI_OUTPUT = "\n".join([
    "Randomness seeded to: 1",
    ADAPTER_LINE,
    "R7PROFILE,1,1,1,64,256",
    "R5BACKEND,3",
    "R7,1,0,0,3,1200,41.6666667,64,24576,1,32768,32768,500,700,1,65536,65536",
    "R5,1,0,0,9000,4000,30000,2,3,512,1024,24576",
    "R7,1,0,1,4,0,0,0,24576,1,32768,32768,500,700,1,65536,65536",
    "R5,1,0,1,9500,4100,31000,2,3,512,1024,24576",
    "R7,1,1,0,3,1400,41.6666667,64,24576,1,32768,32768,500,700,1,65536,65536",
    "R5,1,1,0,8000,3000,29000,2,3,512,1024,24576",
    "R7,1,1,1,3,1300,41.6666667,64,24576,1,32768,32768,500,700,1,65536,65536",
    "R5,1,1,1,8500,3500,32000,2,3,512,1024,24576",
    "All tests passed",
]) + "\n"
R7_COLUMNS = ["layers", "sample", "merge", "state", "gpu_duration_ns", "tick_ns", "valid_bits", "logical_bytes",
              "api_bytes_available", "api_bytes", "peak_api_bytes", "arm_cpu_ns", "poll_and_memory_cpu_ns",
              "allocator_blocks_available", "allocator_block_bytes", "peak_allocator_block_bytes"]
R5_COLUMNS = ["layers", "sample", "merge", "setup_cpu_ns", "execute_cpu_ns", "readback_wait_cpu_ns", "raster_passes",
              "draws", "plan_bytes", "buffer_bytes", "texture_bytes"]
VULKAN_SUMMARY = """==========
VULKANINFO
==========

Devices:
========
GPU0:
\tapiVersion         = 1.3.280
\tvendorID           = 0x10de
\tdeviceID           = 0x2684
\tdeviceType         = PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
\tdeviceName         = NVIDIA GeForce RTX 4090
\tdriverName         = NVIDIA
\tdriverInfo         = 550.54.14
GPU1:
\tdeviceType         = PHYSICAL_DEVICE_TYPE_CPU
\tdeviceName         = llvmpipe (LLVM 17.0.6, 256 bits)
"""


def rhi_parser(**table_overrides):
    table = {"tag": "R5", "columns": R5_COLUMNS, "key": ["layers", "merge"],
             "metrics": ["setup_cpu_ns", "execute_cpu_ns"], "where": {}, "rows": 4}
    table.update(table_overrides)
    return {"kind": "tagged-rows", "tables": [table], "observe": ["R7ADAPTER", "R7PROFILE", "R5BACKEND"]}


def trace_document(tick_microseconds=1.0, frame_count=3):
    events = []
    for frame in range(frame_count):
        start = frame * 10.0
        events += [
            {"pid": 1, "tid": 0, "ts": start, "ph": "B", "name": "Tick"},
            {"pid": 1, "tid": 0, "ts": start + 1, "ph": "B", "name": "Motion"},
            {"pid": 1, "tid": 0, "ts": start + 1 + tick_microseconds, "ph": "E", "name": "Motion"},
            {"pid": 1, "tid": 0, "ts": start + 4, "ph": "E", "name": "Tick"},
            {"pid": 1, "tid": 0, "ts": start + 4, "ph": "i", "name": "FrameMark", "s": "t"},
        ]
    return {"traceEvents": events, "displayTimeUnit": "ns"}


def startup_trace():
    events = [{"pid": 1, "tid": 1, "ph": "i", "name": name, "ts": index * 10}
              for index, name in enumerate(runtime_profile.STARTUP_BOUNDARIES, 1)]
    events.insert(-3, {"pid": 1, "tid": 1, "ph": "i", "name": runtime_profile.STARTUP_PAINT_MARK, "ts": 85})
    events[5:5] = [{"pid": 1, "tid": 1, "ph": phase, "name": runtime_profile.STARTUP_CATALOG_SCOPE, "ts": stamp}
                   for phase, stamp in (("B", 51), ("E", 54))]
    return {"traceEvents": events}


def scenario_entry(**overrides):
    entry = {
        "id": "sample", "owner": "modules/sample", "description": "Sample scenario.", "target": "ludus_sample",
        "executable": "bin/sample", "arguments": [], "cmake_options": {}, "environment": {}, "requires": [],
        "trace": False,
        "parser": {"kind": "key-value", "identity": ["workers"], "metrics": ["median_ns"]},
        "warmup": 0, "repetitions": 3, "timeout_seconds": 10,
    }
    entry.update(overrides)
    return entry


def write_manifest(directory, *entries):
    path = Path(directory) / "manifest.json"
    path.write_text(json.dumps({"schema": 1, "scenarios": list(entries)}))
    return path


class Manifest(unittest.TestCase):
    def test_repository_manifest_is_valid_and_builds_declared_executables(self):
        scenarios = runtime_profile.load_manifest(ROOT / runtime_profile.MANIFEST_PATH)
        self.assertTrue(scenarios)
        hosted = [scenario for scenario in scenarios if not set(scenario.requires) - {"shader-tools"}]
        self.assertTrue(any(scenario.trace for scenario in hosted), "hosted lanes need a trace-producing scenario")
        listed = subprocess.run(["git", "ls-files", "*CMakeLists.txt"], cwd=ROOT, stdout=subprocess.PIPE, text=True,
                                check=True).stdout.split()
        cmake_text = "\n".join((ROOT / path).read_text() for path in listed)
        for scenario in scenarios:
            with self.subTest(scenario=scenario.id):
                self.assertIn(f"add_executable({scenario.target}", cmake_text)
        device = [scenario for scenario in scenarios if runtime_profile.GPU_CAPABILITY in scenario.requires]
        self.assertTrue(device, "device lanes need GPU scenarios")
        read = set(subprocess.run(["git", "grep", "-h", "-o", "-E", '(getenv|qEnvironmentVariable)\\("LUDUS_[A-Z0-9_]+"\\)', "--", "modules", "apps"],
                                  cwd=ROOT, stdout=subprocess.PIPE, text=True, check=True).stdout.split())
        for scenario in scenarios:
            with self.subTest(scenario=scenario.id):
                for name, _ in scenario.environment:
                    self.assertTrue(any(f'{function}("{name}")' in read for function in ("getenv", "qEnvironmentVariable")),
                                    f"{name} is not read by any module or app")
        for scenario in device:
            with self.subTest(scenario=scenario.id):
                self.assertEqual(scenario.parser["kind"], "tagged-rows")
                self.assertIn("shader-tools", scenario.requires)

    def test_repository_gpu_scenarios_match_their_benchmark_scripts(self):
        """Row counts and columns agree with scripts/benchmark-rhi and scripts/benchmark-renderer."""
        manifest = {scenario.id: scenario for scenario in runtime_profile.load_manifest(ROOT / runtime_profile.MANIFEST_PATH)}
        rhi = (ROOT / "scripts/benchmark-rhi").read_text()
        renderer = (ROOT / "scripts/benchmark-renderer").read_text()
        tables = {table["tag"]: table for scenario in ("rhi-ordered-graph", "rhi-ordered-graph-gpu-timing")
                  for table in manifest[scenario].parser["tables"]}
        self.assertIn(f"len(rows) != {tables['R5']['rows']}", rhi)
        self.assertIn(f"len(row) != {len(tables['R7']['columns'])}", rhi)
        self.assertEqual(tables["R7"]["where"], {"state": "3"}, "only available GPU timings are durations")
        self.assertIn("row[3] == 3", rhi)
        l5 = manifest["renderer-clustered-lighting"].parser["tables"][0]
        self.assertIn(f"len(samples) != {l5['rows']}", renderer)
        self.assertEqual(manifest["rhi-ordered-graph"].arguments, manifest["rhi-ordered-graph-gpu-timing"].arguments)
        self.assertNotIn("LUDUS_RHI_GPU_TIMING", dict(manifest["rhi-ordered-graph"].environment),
                         "the control run must stay uninstrumented")

    def test_rejects_unknown_or_missing_keys(self):
        with tempfile.TemporaryDirectory() as directory:
            entry = scenario_entry(extra=True)
            with self.assertRaisesRegex(runtime_profile.ProfileError, "unknown \\['extra'\\]"):
                runtime_profile.load_manifest(write_manifest(directory, entry))
            entry = scenario_entry()
            del entry["timeout_seconds"]
            with self.assertRaisesRegex(runtime_profile.ProfileError, "missing \\['timeout_seconds'\\]"):
                runtime_profile.load_manifest(write_manifest(directory, entry))

    def test_rejects_invalid_values(self):
        cases = {
            "id": scenario_entry(id="Bad_ID"),
            "relative": scenario_entry(executable="../escape"),
            "arguments": scenario_entry(arguments=""),
            "option": scenario_entry(cmake_options={"CMAKE_BUILD_TYPE": "Debug"}),
            "repetitions": scenario_entry(repetitions=0),
            "parser": scenario_entry(parser={"kind": "unknown"}),
            "excluding itself": scenario_entry(trace=True, parser={"kind": "perfetto-scopes", "excluding": {"A": "A"}}),
            "excluding nothing": scenario_entry(trace=True, parser={"kind": "perfetto-scopes", "excluding": {}}),
            "trace": scenario_entry(trace=False, parser={"kind": "perfetto-scopes"}),
            "csv": scenario_entry(parser={"kind": "csv", "header": "a,b", "key": ["a"], "metrics": ["c"], "ignore": []}),
            "regex": scenario_entry(parser={"kind": "regex", "pattern": "(?P<label>.*)"}),
            "environment": scenario_entry(environment={"PATH": "/tmp"}),
            "empty environment value": scenario_entry(environment={"LUDUS_RHI_BENCHMARK": ""}),
            "table keys": scenario_entry(parser={"kind": "tagged-rows", "observe": [],
                                                 "tables": [{"tag": "R5", "columns": ["a"]}]}),
            "table metric": scenario_entry(parser=rhi_parser(metrics=["missing_ns"])),
            "table key is metric": scenario_entry(parser=rhi_parser(key=["setup_cpu_ns"])),
            "table rows": scenario_entry(parser=rhi_parser(rows=0)),
            "table tag": scenario_entry(parser=rhi_parser(tag="r5")),
            "observe repeats table": scenario_entry(parser={**rhi_parser(), "observe": ["R5"]}),
        }
        with tempfile.TemporaryDirectory() as directory:
            for name, entry in cases.items():
                with self.subTest(case=name), self.assertRaises(runtime_profile.ProfileError):
                    runtime_profile.load_manifest(write_manifest(directory, entry))
            with self.assertRaisesRegex(runtime_profile.ProfileError, "repeats a scenario id"):
                runtime_profile.load_manifest(write_manifest(directory, scenario_entry(), scenario_entry()))


class Workflow(unittest.TestCase):
    def test_device_lane_is_opt_in_and_runs_only_trusted_main_code(self):
        workflow = (ROOT / ".github/workflows/performance.yml").read_text()
        job = workflow[workflow.index("\n  device:\n"):]
        self.assertIn("vars.LUDUS_PERF_DEVICE_LANES != ''", job)
        self.assertIn("github.ref == 'refs/heads/main'", job)
        self.assertIn("github.repository == 'The-Ludus-Project/Ludus'", job)
        self.assertIn("(github.event_name == 'schedule' || github.event_name == 'workflow_dispatch')", job)
        self.assertIn("runs-on: [self-hosted, ludus-perf,", job)
        self.assertIn("persist-credentials: false", job)
        self.assertIn('--capability "$GPU_CLASS" --device "$DEVICE"', job)
        self.assertIn("ARTIFACT: runtime-profile-device-${{ matrix.lane }}", job)
        self.assertIn("name: runtime-profile-device-${{ matrix.lane }}", job)
        self.assertNotIn("secrets.", workflow, "profiling jobs need no secrets")
        self.assertNotIn("pull_request_target", workflow)
        self.assertNotIn("write", workflow[workflow.index("permissions:"):workflow.index("concurrency:")])

    def test_runner_admission_hook_accepts_only_scheduled_or_dispatched_main_runs(self):
        hook = ROOT / "tools/ci/perf-runner-job-started.sh"
        self.assertTrue(os.access(hook, os.X_OK), "the hook must be executable")
        accepted = {"GITHUB_REPOSITORY": "The-Ludus-Project/Ludus", "GITHUB_REF": "refs/heads/main",
                    "GITHUB_EVENT_NAME": "schedule",
                    "GITHUB_WORKFLOW_REF": "The-Ludus-Project/Ludus/.github/workflows/performance.yml@refs/heads/main"}
        cases = {
            "schedule": ({}, 0),
            "dispatch": ({"GITHUB_EVENT_NAME": "workflow_dispatch"}, 0),
            "pull request": ({"GITHUB_EVENT_NAME": "pull_request", "GITHUB_REF": "refs/pull/7/merge",
                              "GITHUB_WORKFLOW_REF": "The-Ludus-Project/Ludus/.github/workflows/performance.yml"
                                                     "@refs/pull/7/merge"}, 1),
            "pull request event only": ({"GITHUB_EVENT_NAME": "pull_request_target"}, 1),
            "branch": ({"GITHUB_REF": "refs/heads/feature",
                        "GITHUB_WORKFLOW_REF": "The-Ludus-Project/Ludus/.github/workflows/performance.yml"
                                               "@refs/heads/feature"}, 1),
            "other workflow": ({"GITHUB_WORKFLOW_REF": "The-Ludus-Project/Ludus/.github/workflows/ci.yml"
                                                       "@refs/heads/main"}, 1),
            "fork": ({"GITHUB_REPOSITORY": "someone/Ludus"}, 1),
            "unset": ({"GITHUB_WORKFLOW_REF": None}, 1),
        }
        for name, (overrides, expected) in cases.items():
            with self.subTest(case=name):
                values = {**accepted, **overrides}
                environment = {key: value for key, value in os.environ.items() if not key.startswith("GITHUB_")}
                environment.update({key: value for key, value in values.items() if value is not None})
                completed = subprocess.run([str(hook)], env=environment, stdout=subprocess.PIPE,
                                           stderr=subprocess.PIPE, text=True, check=False)
                self.assertEqual(completed.returncode, expected, completed.stderr)
                if expected:
                    self.assertIn("refusing job", completed.stderr)

    def test_hosted_macos_lane_runs_gpu_scenarios_on_a_declared_virtual_gpu(self):
        workflow = (ROOT / ".github/workflows/performance.yml").read_text()
        hosted = workflow[workflow.index("\n  hosted:\n"):workflow.index("\n  device:\n")]
        self.assertIn("gpu_class: gpu-apple-paravirtual", hosted)
        self.assertRegex(hosted, r'device: "[^"]*paravirtual[^"]*virtual machine[^"]*"')
        self.assertIn('arguments+=(--capability "$GPU_CLASS" --device "$DEVICE")', hosted)
        self.assertEqual(hosted.count('gpu_class: ""'), 1, "the Ubuntu lane declares no GPU")
        scenarios = runtime_profile.load_manifest(ROOT / runtime_profile.MANIFEST_PATH)
        macos = runtime_profile.resolve_capabilities({"shader-tools"}, ["presentation", "editor", "gpu-apple-paravirtual"],
                                                    "GitHub-hosted macos-15 arm64 runner, Apple paravirtual Metal GPU")
        self.assertTrue(all(reason is None for _, reason in runtime_profile.select_scenarios(scenarios, [], macos)))

    def test_scheduled_workflow_runs_the_runner_and_keeps_its_baseline_artifact_name(self):
        workflow = (ROOT / ".github/workflows/performance.yml").read_text()
        self.assertRegex(workflow, r"(?m)^  schedule:\n    - cron: ")
        self.assertIn("./scripts/profile-engine", workflow)
        self.assertIn("ARTIFACT: runtime-profile-${{ matrix.lane }}", workflow)
        self.assertIn("name: runtime-profile-${{ matrix.lane }}", workflow)
        self.assertIn("path: out/runtime-profile/${{ matrix.lane }}/", workflow)
        self.assertNotIn("pull_request", workflow, "timings must not become a pull-request gate")


@unittest.skipUnless(os.name == "posix", "native startup launcher uses POSIX pipes")
class EditorStartup(unittest.TestCase):
    def test_launch_timestamp_precedes_trace_export_and_teardown(self):
        child = "import time; print('EDSTART,StartPage,CommandPaletteSearch,wayland,6.6.3', flush=True); time.sleep(0.2)"
        before = runtime_profile.time.perf_counter_ns()
        result, input_elapsed = runtime_profile.run_editor_startup(
            [sys.executable, "-c", child], ROOT, os.environ, 5)
        total = runtime_profile.time.perf_counter_ns() - before
        self.assertEqual(result.returncode, 0)
        self.assertIn("EDSTART,StartPage,CommandPalette", result.stdout)
        self.assertGreaterEqual(total - input_elapsed, 100_000_000)

    def test_startup_timeout_retains_the_child_diagnostic(self):
        child = "import time; print('waiting for Start Page', flush=True); time.sleep(10)"
        with self.assertRaises(subprocess.TimeoutExpired) as stopped:
            runtime_profile.run_editor_startup([sys.executable, "-c", child], ROOT, os.environ, 1)
        self.assertIn("waiting for Start Page", stopped.exception.output)

    def test_startup_requires_same_thread_ordered_readiness_and_input(self):
        trace = startup_trace()
        metrics = runtime_profile.parse_editor_startup(trace)
        self.assertEqual(metrics["startup/catalog_interval_ns"], 3000)
        self.assertEqual(metrics["startup/catalog_ready_before_workspace"], 1)
        self.assertEqual(metrics["startup/capture_to_input_ns"], 100000)
        self.assertEqual(metrics["startup/palette_to_input_ns"], 10000)
        for name, change in (("EditorStartupInputAccepted", {"ts": 80}),
                             ("EditorStartupWorkspaceVisible", {"tid": 2}),
                             (runtime_profile.STARTUP_PAINT_MARK, {"name": "UnrelatedPaint"}),
                             (runtime_profile.STARTUP_CATALOG_SCOPE, {"args": {"incomplete": True}})):
            with self.subTest(name=name):
                malformed = copy.deepcopy(trace)
                next(event for event in malformed["traceEvents"] if event["name"] == name).update(change)
                with self.assertRaises(runtime_profile.ProfileError):
                    runtime_profile.parse_editor_startup(malformed)

    def test_launch_state_and_trace_retention(self):
        for state, warmup in (("cold", 0), ("warm", 1)):
            with self.subTest(state=state), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                executable = root / "editor"
                executable.touch()
                scenario = runtime_profile.load_manifest(write_manifest(root, scenario_entry(
                    executable="editor", trace=True, parser={"kind": "editor-startup", "state": state},
                    warmup=warmup, repetitions=2)))[0]
                seen = []

                def launch(command, cwd, env, timeout):
                    state_directory = Path(command[command.index("--profile-startup") + 1])
                    existing_state = state_directory / "workspace.json"
                    seen.append((state_directory, existing_state.exists()))
                    existing_state.touch()
                    Path(command[-1]).write_text(json.dumps(startup_trace()), encoding="utf-8")
                    return SimpleNamespace(returncode=0, stdout="EDSTART,StartPage,CommandPaletteSearch,xcb,6.8.3\n"), 120000

                with patch.object(runtime_profile, "run_editor_startup", side_effect=launch), patch.object(
                    runtime_profile.time, "perf_counter_ns", side_effect=[0, 200000] * (warmup + 2)
                ):
                    result = runtime_profile.run_scenario(scenario, root, root / "out")
                self.assertEqual(result["status"], "passed", result.get("reason"))
                self.assertEqual(len({path for path, _ in seen}), 2 if state == "cold" else 1)
                self.assertEqual([exists for _, exists in seen], [False, False] if state == "cold" else [False, True, True])
                self.assertEqual(result["metrics"]["startup/launch_to_usable_ns"]["samples"], [120000, 120000])
                self.assertEqual(len(result["traces"]), 2)
                self.assertTrue(all((root / "out" / path).is_file() for path in result["traces"]))

    def test_startup_rejects_missing_or_unexpected_input_completion(self):
        scenario = next(scenario for scenario in runtime_profile.load_manifest(ROOT / runtime_profile.MANIFEST_PATH)
                        if scenario.id == "editor-startup-cold")
        for output in ("", "EDSTART,OtherWorkspace,CommandPaletteSearch,xcb,6.8.3\n",
                       "EDSTART,StartPage,Unknown,xcb,6.8.3\n", "EDSTART,StartPage,CommandPaletteSearch,offscreen,6.8.3\n"):
            with self.subTest(output=output), self.assertRaises(runtime_profile.ProfileError):
                runtime_profile.parse_observations(scenario, output)

    def test_macos_launch_resolves_the_cmake_bundle_executable(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / "apps/editor/ludus_editor.app/Contents/MacOS/ludus_editor"
            path.parent.mkdir(parents=True)
            path.touch()
            with patch.object(runtime_profile.platform, "system", return_value="Darwin"):
                self.assertEqual(runtime_profile.scenario_executable(root, "apps/editor/ludus_editor"), path)


class Selection(unittest.TestCase):
    def setUp(self):
        with tempfile.TemporaryDirectory() as directory:
            self.scenarios = runtime_profile.load_manifest(write_manifest(
                directory,
                scenario_entry(id="plain", cmake_options={"LUDUS_BUILD_A": "ON"}),
                scenario_entry(id="window", requires=["shader-tools", "presentation"],
                               cmake_options={"LUDUS_BUILD_A": "ON", "LUDUS_BUILD_B": "ON"})))

    def test_default_selection_skips_missing_capabilities(self):
        selection = runtime_profile.select_scenarios(self.scenarios, [], {"shader-tools"})
        self.assertEqual([(scenario.id, reason) for scenario, reason in selection],
                         [("plain", None), ("window", "missing capability presentation")])

    def test_explicit_selection_requires_capabilities_and_known_ids(self):
        with self.assertRaisesRegex(runtime_profile.ProfileError, "requires unavailable capability"):
            runtime_profile.select_scenarios(self.scenarios, ["window"], set())
        with self.assertRaisesRegex(runtime_profile.ProfileError, "unknown scenario"):
            runtime_profile.select_scenarios(self.scenarios, ["missing"], set())

    def test_configure_arguments_merge_options_and_shader_tools(self):
        self.assertEqual(runtime_profile.configure_arguments(self.scenarios[:1], ["-DLUDUS_SLANG_COMPILER=x"]),
                         ["-DLUDUS_BUILD_A=ON"])
        self.assertEqual(runtime_profile.configure_arguments(self.scenarios, ["-DLUDUS_SLANG_COMPILER=x"]),
                         ["-DLUDUS_BUILD_A=ON", "-DLUDUS_BUILD_B=ON", "-DLUDUS_SLANG_COMPILER=x"])
        conflicting = [self.scenarios[0], runtime_profile.Scenario(**{
            **self.scenarios[0].__dict__, "id": "other", "cmake_options": (("LUDUS_BUILD_A", "OFF"),)})]
        with self.assertRaisesRegex(runtime_profile.ProfileError, "disagree"):
            runtime_profile.configure_arguments(conflicting, None)


class Capabilities(unittest.TestCase):
    def test_gpu_class_implies_gpu_and_needs_a_device_identity(self):
        capabilities = runtime_profile.resolve_capabilities({"shader-tools"}, ["gpu-apple-m5", "presentation"],
                                                            "Apple M5 (8 GPU cores), Metal, macOS 26.6")
        self.assertEqual(capabilities, {"shader-tools", "gpu-apple-m5", "gpu", "presentation"})
        with self.assertRaisesRegex(runtime_profile.ProfileError, "requires --device"):
            runtime_profile.resolve_capabilities(set(), ["gpu-apple-m5"], None)
        self.assertEqual(runtime_profile.resolve_capabilities(set(), ["presentation"], None), {"presentation"})

    def test_rejects_bare_gpu_and_malformed_declarations(self):
        cases = {"bare gpu": (["gpu"], "Device"), "name": (["Presentation"], None),
                 "class": (["gpu-"], "Device"), "device text": (["gpu-x"], "line\nbreak"), "blank": ([], " ")}
        for name, (declared, device) in cases.items():
            with self.subTest(case=name), self.assertRaises(runtime_profile.ProfileError):
                runtime_profile.resolve_capabilities(set(), declared, device)

    def test_gpu_scenarios_are_skipped_without_a_gpu_class(self):
        scenarios = runtime_profile.load_manifest(ROOT / runtime_profile.MANIFEST_PATH)
        hosted = runtime_profile.select_scenarios(scenarios, [], {"shader-tools", "presentation", "editor"})
        device = runtime_profile.select_scenarios(scenarios, [], runtime_profile.resolve_capabilities(
            {"shader-tools"}, ["gpu-apple-m5", "presentation", "editor"], "Apple M5"))
        gpu = {scenario.id for scenario in scenarios if runtime_profile.GPU_CAPABILITY in scenario.requires}
        self.assertEqual({scenario.id for scenario, reason in hosted if reason is not None}, gpu)
        self.assertTrue(all(reason is None for _, reason in device))


class Parsers(unittest.TestCase):
    def test_p95_uses_nearest_rank_in_the_runner_and_native_benchmarks(self):
        values = list(range(30))
        functions = [runtime_profile.percentile]
        functions += [runpy.run_path(str(ROOT / "scripts" / name), run_name=name.replace("-", "_"))["percentile"]
                      for name in ("benchmark-rhi", "benchmark-renderer")]
        for function in functions:
            with self.subTest(function=function.__module__):
                self.assertEqual(function(values, 0.95), 28)
                self.assertEqual(function(values, 0.5), 14)
                self.assertEqual(function([7], 0.95), 7)

    def test_key_value_uses_identity_paths(self):
        metrics = runtime_profile.parse_key_value(THREADING_OUTPUT, ["iterations", "workers"], ["median_ns"])
        self.assertEqual(metrics, {
            "iterations=0/workers=0/median_ns": 1833.0,
            "iterations=0/workers=4/median_ns": 27167.0,
            "iterations=10000/workers=4/median_ns": 803750.0,
        })

    def test_csv_reads_the_declared_table_and_ignores_rows(self):
        metrics = runtime_profile.parse_csv(STRINGS_OUTPUT, "case,ns_per_operation", ["case"], ["ns_per_operation"],
                                            ["checksum"])
        self.assertEqual(metrics, {"case=unique_construct_assign/ns_per_operation": 26.0,
                                   "case=xxh3_64/ns_per_operation": 3.0})
        containers = runtime_profile.parse_csv(CONTAINER_OUTPUT, CONTAINER_OUTPUT.splitlines()[0], ["count"],
                                               ["hash_lookup_ns"], [])
        self.assertEqual(containers, {"count=1/hash_lookup_ns": 7.35, "count=16/hash_lookup_ns": 6.03})
        with self.assertRaisesRegex(runtime_profile.ProfileError, "header"):
            runtime_profile.parse_csv("other\n", "case,value", ["case"], ["value"], [])

    def test_regex_labels_lines(self):
        manifest = {scenario.id: scenario for scenario in runtime_profile.load_manifest(ROOT / runtime_profile.MANIFEST_PATH)}
        metrics = runtime_profile.parse_regex(INPUT_OUTPUT, manifest["input-reducer"].parser["pattern"])
        self.assertEqual(metrics, {
            "idle step/median_ns": 42.0, "idle step/p95_ns": 42.0,
            "256 transitions/256 bindings (map=Ok)/median_ns": 20292.0,
            "256 transitions/256 bindings (map=Ok)/p95_ns": 20791.0,
        })

    def test_repeated_or_non_finite_metrics_are_rejected(self):
        with self.assertRaisesRegex(runtime_profile.ProfileError, "repeats metric"):
            runtime_profile.parse_key_value("workers=1 median_ns=1\nworkers=1 median_ns=2\n", ["workers"], ["median_ns"])
        with self.assertRaisesRegex(runtime_profile.ProfileError, "non-finite"):
            runtime_profile.parse_key_value("workers=1 median_ns=nan\n", ["workers"], ["median_ns"])

    def test_tagged_rows_group_samples_and_filter_unavailable_timings(self):
        metrics = runtime_profile.parse_tagged_rows(RHI_OUTPUT, [
            {"tag": "R5", "columns": R5_COLUMNS, "key": ["layers", "merge"], "metrics": ["execute_cpu_ns"],
             "where": {}, "rows": 4},
            {"tag": "R7", "columns": R7_COLUMNS, "key": ["layers", "merge"], "metrics": ["gpu_duration_ns"],
             "where": {"state": "3"}, "rows": 4},
        ])
        self.assertEqual(metrics["R5/layers=1/merge=0/execute_cpu_median_ns"], 3000.0)
        self.assertEqual(metrics["R5/layers=1/merge=0/execute_cpu_p95_ns"], 4000.0)
        self.assertEqual(metrics["R5/layers=1/merge=1/samples"], 2.0)
        self.assertEqual(metrics["R7/layers=1/merge=0/gpu_duration_median_ns"], 1200.0)
        self.assertEqual(metrics["R7/layers=1/merge=0/gpu_duration_ns_minimum"], 1200.0)
        self.assertEqual(metrics["R7/layers=1/merge=0/gpu_duration_ns_maximum"], 1400.0)
        self.assertEqual(metrics["R7/layers=1/merge=1/samples"], 1.0, "pending/unavailable samples are not durations")
        self.assertEqual(metrics["R7/layers=1/merge=1/gpu_duration_median_ns"], 1300.0)

    def test_tagged_rows_reject_incomplete_or_malformed_sample_sets(self):
        table = {"tag": "R5", "columns": R5_COLUMNS, "key": ["layers"], "metrics": ["setup_cpu_ns"], "where": {},
                 "rows": 5}
        with self.assertRaisesRegex(runtime_profile.ProfileError, "expected 5 rows, found 4"):
            runtime_profile.parse_tagged_rows(RHI_OUTPUT, [table])
        with self.assertRaisesRegex(runtime_profile.ProfileError, "fields"):
            runtime_profile.parse_tagged_rows("R5,1,2\n", [{**table, "rows": 1}])
        with self.assertRaisesRegex(runtime_profile.ProfileError, "no rows match"):
            runtime_profile.parse_tagged_rows(RHI_OUTPUT, [{**table, "rows": 4, "where": {"merge": "2"}}])
        with self.assertRaisesRegex(runtime_profile.ProfileError, "not a number"):
            runtime_profile.parse_tagged_rows("R5,1,0,0,x,1,1,1,1,1,1,1\n", [{**table, "rows": 1}])

    def test_observations_and_adapter_identity(self):
        manifest = write_manifest(tempfile.mkdtemp(), scenario_entry(parser=rhi_parser()))
        scenario = runtime_profile.load_manifest(manifest)[0]
        observations = runtime_profile.parse_observations(scenario, RHI_OUTPUT)
        self.assertEqual(observations["R5BACKEND"], ["3"])
        self.assertEqual(runtime_profile.decode_adapter(observations["R7ADAPTER"]), {
            "name": "Apple M5", "vendor_id": 0, "device_id": 0, "driver_version_raw": None, "software": False,
            "driver_kind": None, "driver_id": None, "driver_name": None, "driver_info": None,
            "driver_conformance_version": None})
        fields = SOFTWARE_ADAPTER_LINE.split(",")[1:] + [
            "13", "13", "llvmpipe".encode().hex(), "Mesa 26, LLVM 21".encode().hex(), "1.3.1.1"]
        self.assertEqual(runtime_profile.decode_adapter(fields), {
            "name": "llvmpipe", "vendor_id": 65541, "device_id": 0, "driver_version_raw": None, "software": True,
            "driver_kind": 13, "driver_id": 13, "driver_name": "llvmpipe", "driver_info": "Mesa 26, LLVM 21",
            "driver_conformance_version": "1.3.1.1"})
        with self.assertRaisesRegex(runtime_profile.ProfileError, "CTS version"):
            runtime_profile.decode_adapter(fields[:-1] + ["1.3.1.256"])
        self.assertIsNone(runtime_profile.decode_adapter(["00", "0", "0", "0", "0", "1"])["software"],
                          "software state is unknown unless the backend reports it")
        with self.assertRaisesRegex(runtime_profile.ProfileError, "one R5BACKEND"):
            runtime_profile.parse_observations(scenario, RHI_OUTPUT.replace("R5BACKEND,3\n", ""))
        with self.assertRaisesRegex(runtime_profile.ProfileError, "malformed"):
            runtime_profile.decode_adapter(["zz", "0", "0", "0", "1", "0"])

    def test_system_gpu_reports(self):
        self.assertEqual(runtime_profile.parse_vulkan_summary(VULKAN_SUMMARY), [
            {"apiVersion": "1.3.280", "vendorID": "0x10de", "deviceID": "0x2684",
             "deviceType": "PHYSICAL_DEVICE_TYPE_DISCRETE_GPU", "deviceName": "NVIDIA GeForce RTX 4090",
             "driverName": "NVIDIA", "driverInfo": "550.54.14"},
            {"deviceType": "PHYSICAL_DEVICE_TYPE_CPU", "deviceName": "llvmpipe (LLVM 17.0.6, 256 bits)"},
        ])
        profile = json.dumps({"SPDisplaysDataType": [{
            "_name": "Apple M5", "sppci_model": "Apple M5", "sppci_cores": "8", "spdisplays_vendor": "sppci_vendor_Apple",
            "spdisplays_mtlgpufamilysupport": "spdisplays_metal4",
            "spdisplays_ndrvs": [{"_spdisplays_display-serial-number": "private"}]}]})
        self.assertEqual(runtime_profile.parse_display_profile(profile), [
            {"model": "Apple M5", "vendor": "sppci_vendor_Apple", "cores": "8", "metal_family": "spdisplays_metal4"}])
        self.assertEqual(runtime_profile.parse_display_profile("not json"), [])
        failing = FakeRunner([""], returncode=1)
        self.assertEqual(runtime_profile.observe_system_gpus("Darwin", failing), [])

    def test_perfetto_scopes_and_frames(self):
        metrics = runtime_profile.parse_perfetto_scopes(trace_document())
        self.assertEqual(metrics["scope=Tick/count"], 3.0)
        self.assertEqual(metrics["scope=Tick/median_ns"], 4000.0)
        self.assertEqual(metrics["scope=Motion/median_ns"], 1000.0)
        self.assertEqual(metrics["frames/count"], 3.0)
        self.assertEqual(metrics["frames/interval_median_ns"], 10000.0)
        complete = runtime_profile.parse_perfetto_scopes([{"pid": 1, "tid": 0, "ts": 0, "ph": "X", "dur": 2, "name": "Job"}])
        self.assertEqual(complete["scope=Job/median_ns"], 2000.0)
        self.assertEqual(complete["scope=Job/max_ns"], 2000.0)

    def test_perfetto_counts_other_instants_apart_from_frames(self):
        document = trace_document()
        document["traceEvents"] += [
            {"pid": 1, "tid": 0, "ts": 31.0, "ph": "i", "name": "WorldUnpresentedFrame", "s": "t"},
            {"pid": 1, "tid": 0, "ts": 32.0, "ph": "i", "name": "WorldUnpresentedFrame", "s": "t"},
        ]
        metrics = runtime_profile.parse_perfetto_scopes(document)
        self.assertEqual(metrics["mark=WorldUnpresentedFrame/count"], 2.0)
        self.assertEqual(metrics["frames/count"], 3.0)
        self.assertEqual(metrics["frames/interval_median_ns"], 10000.0)
        self.assertNotIn("mark=FrameMark/count", metrics)

    def test_perfetto_excludes_one_nested_scope(self):
        metrics = runtime_profile.parse_perfetto_scopes(trace_document(), {"Tick": "Motion"})
        self.assertEqual(metrics["scope=Tick/median_ns"], 4000.0)
        self.assertEqual(metrics["scope=Tick-without-Motion/median_ns"], 3000.0)
        self.assertEqual(metrics["scope=Tick-without-Motion/count"], 3.0)
        # The fixture keeps the total fixed, so a longer excluded scope leaves a shorter remainder.
        slower = runtime_profile.parse_perfetto_scopes(trace_document(tick_microseconds=2.0), {"Tick": "Motion"})
        self.assertEqual(slower["scope=Tick-without-Motion/median_ns"], 2000.0)
        # Recursion counts the outermost excluded instance once.
        nested = [{"pid": 1, "tid": 0, "ts": ts, "ph": phase, "name": name} for ts, phase, name in (
            (0, "B", "Tick"), (1, "B", "Water"), (2, "B", "Water"), (4, "E", "Water"), (5, "E", "Water"),
            (9, "E", "Tick"))]
        self.assertEqual(runtime_profile.parse_perfetto_scopes(nested, {"Tick": "Water"})
                         ["scope=Tick-without-Water/median_ns"], 5000.0)
        with self.assertRaisesRegex(runtime_profile.ProfileError, "no Water scope to exclude from Tick"):
            runtime_profile.parse_perfetto_scopes(trace_document(), {"Tick": "Water"})

    def test_perfetto_maxima_expose_a_spike_hidden_by_p95(self):
        document = trace_document(frame_count=22)
        baseline = runtime_profile.parse_perfetto_scopes(document)
        scope_end, frame_mark = document["traceEvents"][-2:]
        scope_end["ts"] += 40
        frame_mark["ts"] += 40
        metrics = runtime_profile.parse_perfetto_scopes(document)
        self.assertEqual(metrics["scope=Tick/p95_ns"], baseline["scope=Tick/p95_ns"])
        self.assertEqual(metrics["frames/interval_p95_ns"], baseline["frames/interval_p95_ns"])
        self.assertEqual(metrics["scope=Tick/max_ns"], 44000.0)
        self.assertEqual(metrics["frames/interval_max_ns"], 50000.0)

    def test_perfetto_long_intervals_count_missed_refreshes_not_jitter(self):
        document = trace_document(frame_count=21)
        self.assertEqual(runtime_profile.parse_perfetto_scopes(document)["frames/long_interval_fraction"], 0.0)
        marks = [event for event in document["traceEvents"] if event["name"] == "FrameMark"]
        marks[5]["ts"] += 4  # 14 us against a 10 us median: jitter
        for mark in marks[15:]:
            mark["ts"] += 10  # one 20 us interval: a missed refresh
        metrics = runtime_profile.parse_perfetto_scopes(document)
        self.assertEqual(metrics["frames/long_interval_fraction"], 1 / 20)
        self.assertEqual(metrics["frames/long_interval_time_fraction"], 20 / 210)
        self.assertEqual(metrics["frames/interval_median_ns"], 10000.0)

    def test_perfetto_rare_hitch_occupies_half_the_measured_time(self):
        # 99 intervals of 1 ms followed by one 101 ms interval.
        marks = [{"ph": "i", "name": "FrameMark", "ts": index * 1000} for index in range(100)]
        marks.append({"ph": "i", "name": "FrameMark", "ts": 200000})
        metrics = runtime_profile.parse_perfetto_scopes(marks)
        self.assertEqual(metrics["frames/interval_p95_ns"], 1000000)
        self.assertEqual(metrics["frames/long_interval_fraction"], 1 / 100)
        self.assertEqual(metrics["frames/long_interval_time_fraction"], 101 / 200)

    def test_perfetto_long_frame_shares_exclude_exact_threshold_and_coincident_marks(self):
        for timestamps in ([0, 10, 20, 35], [42, 42, 42]):
            with self.subTest(timestamps=timestamps):
                marks = [{"ph": "i", "name": "FrameMark", "ts": value} for value in timestamps]
                metrics = runtime_profile.parse_perfetto_scopes(marks)
                self.assertEqual(metrics["frames/long_interval_fraction"], 0.0)
                self.assertEqual(metrics["frames/long_interval_time_fraction"], 0.0)

    def test_perfetto_excludes_synthesized_scope_duration(self):
        trace = [
            {"ts": 1, "tid": 1, "ph": "B", "name": "Open"},
            {"ts": 2, "tid": 1, "ph": "i", "name": "FrameMark"},
            {"ts": 3, "tid": 1, "ph": "E", "name": "Open", "args": {"incomplete": True}},
        ]
        metrics = runtime_profile.parse_perfetto_scopes(trace)
        self.assertNotIn("scope=Open/count", metrics)
        self.assertEqual(metrics["frames/count"], 1)

    def test_perfetto_requires_two_markers_for_an_interval(self):
        metrics = runtime_profile.parse_perfetto_scopes(trace_document(frame_count=1))
        self.assertEqual(metrics["frames/count"], 1.0)
        self.assertNotIn("frames/interval_max_ns", metrics)
        self.assertNotIn("frames/long_interval_time_fraction", metrics)

    def test_perfetto_rejects_misnested_or_empty_traces(self):
        document = trace_document()
        document["traceEvents"][2], document["traceEvents"][3] = document["traceEvents"][3], document["traceEvents"][2]
        with self.assertRaisesRegex(runtime_profile.ProfileError, "innermost"):
            runtime_profile.parse_perfetto_scopes(document)
        with self.assertRaisesRegex(runtime_profile.ProfileError, "no scopes"):
            runtime_profile.parse_perfetto_scopes({"traceEvents": []})


class FakeRunner:
    """Stands in for subprocess.run; writes requested traces and returns scripted outputs."""

    def __init__(self, outputs, returncode=0, trace=None, timeout=False):
        self.outputs = list(outputs)
        self.returncode = returncode
        self.trace = trace
        self.timeout = timeout
        self.commands = []
        self.environments = []

    def __call__(self, command, **options):
        self.commands.append(command)
        self.environments.append(options.get("env"))
        if self.timeout:
            raise subprocess.TimeoutExpired(command, options["timeout"], output="partial")
        if "--trace-output" in command and self.trace is not None:
            Path(command[command.index("--trace-output") + 1]).write_text(json.dumps(self.trace))
        output = self.outputs.pop(0) if len(self.outputs) > 1 else self.outputs[0]
        return subprocess.CompletedProcess(command, self.returncode, stdout=output)


class Execution(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.build = self.directory / "build"
        (self.build / "bin").mkdir(parents=True)
        (self.build / "bin/sample").write_text("")
        self.output = self.directory / "report"

    def scenario(self, **overrides):
        manifest = write_manifest(self.directory, scenario_entry(**overrides))
        return runtime_profile.load_manifest(manifest)[0]

    def test_measured_repetitions_are_summarized(self):
        scenario = self.scenario(warmup=1)
        runner = FakeRunner(["workers=1 median_ns=10\n", "workers=1 median_ns=30\n", "workers=1 median_ns=20\n",
                             "workers=1 median_ns=40\n"])
        result = runtime_profile.run_scenario(scenario, self.build, self.output, runner=runner)
        self.assertEqual(result["status"], "passed")
        self.assertEqual(len(runner.commands), 4)
        metric = result["metrics"]["workers=1/median_ns"]
        self.assertEqual(metric["samples"], [30.0, 20.0, 40.0], "warmup output must not be measured")
        self.assertEqual((metric["median"], metric["min"], metric["max"]), (30.0, 20.0, 40.0))
        self.assertIn("process/wall_ns", result["metrics"])
        self.assertEqual(len(result["logs"]), 4)

    def test_windows_scenarios_resolve_the_native_executable_suffix(self):
        scenario = self.scenario(warmup=0, repetitions=1)
        (self.build / "bin/sample.exe").touch()
        runner = FakeRunner(["workers=1 median_ns=10\n"])
        with patch.object(runtime_profile, "os", SimpleNamespace(name="nt", environ={})):
            result = runtime_profile.run_scenario(scenario, self.build, self.output, runner=runner)
        self.assertEqual(result["status"], "passed", result.get("reason"))
        self.assertTrue(runner.commands[0][0].endswith("sample.exe"))

    def test_trace_scenarios_pass_an_output_path_and_keep_one_trace(self):
        scenario = self.scenario(trace=True, parser={"kind": "perfetto-scopes"}, arguments=["--headless"])
        runner = FakeRunner([""], trace=trace_document())
        runtime_profile.run_scenarios(
            ROOT, "test-profile", self.build, self.output, [(scenario, None)], set(), compiler="clang",
            runner=runner, system_gpus=list)
        result = json.loads((self.output / "report.json").read_text())["scenarios"][0]
        self.assertEqual(result["status"], "passed", result.get("reason"))
        self.assertEqual(runner.commands[0][1:3], ["--headless", "--trace-output"])
        self.assertEqual(result["trace"], "traces/sample.json")
        self.assertTrue((self.output / "traces/sample.json").is_file())
        self.assertEqual(result["metrics"]["frames/interval_max_ns"]["median"], 10000.0)
        self.assertEqual(result["metrics"]["scope=Tick/max_ns"]["median"], 4000.0)
        summary = (self.output / "summary.md").read_text()
        self.assertIn("`frames/interval_max_ns` | 10 µs", summary)
        self.assertIn("`scope=Tick/max_ns` | 4 µs", summary)

    def test_failures_are_reported_not_raised(self):
        cases = {
            "exited with 3": (self.scenario(), FakeRunner(["workers=1 median_ns=1\n"], returncode=3)),
            "exceeded 10s": (self.scenario(), FakeRunner([""], timeout=True)),
            "no metrics parsed": (self.scenario(), FakeRunner(["unrelated\n"])),
            "requested trace": (self.scenario(trace=True, parser={"kind": "perfetto-scopes"}), FakeRunner([""])),
            "different metric set": (self.scenario(), FakeRunner(["workers=1 median_ns=1\n",
                                                                  "workers=2 median_ns=1\n"])),
        }
        for reason, (scenario, runner) in cases.items():
            with self.subTest(reason=reason):
                result = runtime_profile.run_scenario(scenario, self.build, self.output, runner=runner)
                self.assertEqual(result["status"], "failed")
                self.assertIn(reason, result["reason"])
        (self.build / "bin/sample").unlink()
        result = runtime_profile.run_scenario(self.scenario(), self.build, self.output, runner=FakeRunner([""]))
        self.assertIn("was not built", result["reason"])

    def test_tagged_samples_keep_a_valid_trace_without_unstable_scope_sets(self):
        scenario = self.scenario(trace=True, parser=rhi_parser())
        runner = FakeRunner([RHI_OUTPUT], trace=trace_document())
        result = runtime_profile.run_scenario(scenario, self.build, self.output, runner=runner)
        self.assertEqual(result["status"], "passed", result.get("reason"))
        self.assertEqual(result["trace"], "traces/sample.json")
        self.assertFalse(any(name.startswith("scope=") for name in result["metrics"]))
        for trace in (None, {"traceEvents": []}):
            with self.subTest(trace=trace):
                result = runtime_profile.run_scenario(scenario, self.build, self.output,
                                                     runner=FakeRunner([RHI_OUTPUT], trace=trace))
                self.assertEqual(result["status"], "failed")

    def test_environment_is_declared_and_controlled_variables_do_not_leak(self):
        scenario = self.scenario(environment={"LUDUS_RHI_BENCHMARK": "1"})
        runner = FakeRunner(["workers=1 median_ns=10\n"])
        previous = dict(os.environ)
        os.environ["LUDUS_RHI_GPU_TIMING"] = "1"
        os.environ["LUDUS_RHI_BENCHMARK"] = "inherited"
        try:
            result = runtime_profile.run_scenario(scenario, self.build, self.output, runner=runner,
                                                  controlled_environment=frozenset({"LUDUS_RHI_GPU_TIMING"}))
        finally:
            os.environ.clear()
            os.environ.update(previous)
        self.assertEqual(result["status"], "passed", result.get("reason"))
        self.assertEqual(result["environment"], {"LUDUS_RHI_BENCHMARK": "1"})
        environment = runner.environments[0]
        self.assertEqual(environment["LUDUS_RHI_BENCHMARK"], "1")
        self.assertNotIn("LUDUS_RHI_GPU_TIMING", environment, "a timing switch must not reach the control run")

    def test_gpu_scenarios_record_the_engine_adapter_and_reject_software_adapters(self):
        scenario = self.scenario(requires=["gpu"], parser=rhi_parser())
        result = runtime_profile.run_scenario(scenario, self.build, self.output, runner=FakeRunner([RHI_OUTPUT]))
        self.assertEqual(result["status"], "passed", result.get("reason"))
        self.assertEqual(result["adapter"]["name"], "Apple M5")
        self.assertEqual(result["observations"]["R5BACKEND"], ["3"])
        self.assertIn("R5/layers=1/merge=1/setup_cpu_median_ns", result["metrics"])
        software = RHI_OUTPUT.replace(ADAPTER_LINE, SOFTWARE_ADAPTER_LINE)
        result = runtime_profile.run_scenario(scenario, self.build, self.output, runner=FakeRunner([software]))
        self.assertEqual(result["status"], "failed")
        self.assertIn("software adapter", result["reason"])
        changed = FakeRunner([RHI_OUTPUT, RHI_OUTPUT.replace("R5BACKEND,3", "R5BACKEND,0")])
        result = runtime_profile.run_scenario(scenario, self.build, self.output, runner=changed)
        self.assertIn("different adapter, profile or backend", result["reason"])

    def test_report_records_declared_and_observed_device_identity(self):
        scenario = self.scenario(requires=["gpu"], parser=rhi_parser())
        system = [{"model": "Apple M5", "cores": "8"}]
        report = runtime_profile.run_scenarios(
            ROOT, "test-profile", self.build, self.output, [(scenario, None)], {"gpu", "gpu-apple-m5"},
            compiler="clang", device="Apple M5 (8 GPU cores), Metal, macOS 26.6", runner=FakeRunner([RHI_OUTPUT]),
            system_gpus=lambda: system)
        fixture = json.loads((self.output / "report.json").read_text())["scenarios"][0]["fixture"]
        self.assertEqual(fixture["parser"], scenario.parser)
        self.assertEqual(fixture["requires"], ["gpu"])
        self.assertEqual(report["device"]["declared"], "Apple M5 (8 GPU cores), Metal, macOS 26.6")
        self.assertEqual(report["device"]["gpu_classes"], ["gpu-apple-m5"])
        self.assertEqual(report["device"]["system_reported"], system)
        self.assertEqual([adapter["name"] for adapter in report["device"]["engine_adapters"]], ["Apple M5"])
        summary = (self.output / "summary.md").read_text()
        self.assertIn("Device: Apple M5 (8 GPU cores), Metal, macOS 26.6 (`gpu-apple-m5`)", summary)
        self.assertIn("Engine-selected adapter: Apple M5.", summary)

    def test_report_records_host_conditions_and_warns_when_the_baseline_differs(self):
        scenario = self.scenario()
        battery = {"power_source": "battery", "cpu_frequency_governors": ["powersave"], "cpu_boost": True,
                   "low_power_mode": None}
        runtime_profile.run_scenarios(
            ROOT, "test-profile", self.build, self.output, [(scenario, None)], set(), compiler="clang",
            runner=FakeRunner(["workers=1 median_ns=5\n"]), system_gpus=list, host_conditions=lambda: battery)
        baseline = self.directory / "baseline.json"
        (self.output / "report.json").rename(baseline)
        recorded = json.loads(baseline.read_text())["host_conditions"]
        self.assertEqual(recorded["power_source"], "battery")
        self.assertEqual(set(recorded["load_average_1m"]), {"start", "end"})
        plugged = dict(battery, power_source="ac", low_power_mode=False)
        report = runtime_profile.run_scenarios(
            ROOT, "test-profile", self.build, self.output, [(scenario, None)], set(), compiler="clang",
            runner=FakeRunner(["workers=1 median_ns=5\n"]), system_gpus=list, host_conditions=lambda: plugged,
            baseline_path=baseline)
        self.assertEqual(report["baseline"]["condition_differences"], ["power_source"],
                         "a condition the baseline did not report is not a difference")
        summary = (self.output / "summary.md").read_text()
        self.assertIn("Host conditions: power ac; CPU governor powersave; boost on; Low Power Mode off", summary)
        self.assertIn("Host conditions differ from the baseline (power_source)", summary)

    def test_reports_and_refuses_foreign_output_directories(self):
        scenario = self.scenario()
        report = runtime_profile.run_scenarios(
            ROOT, "test-profile", self.build, self.output, [(scenario, None)], set(), compiler="clang",
            runner=FakeRunner(["workers=1 median_ns=5\n"]), system_gpus=list)
        self.assertEqual(report["timing_policy"], "report-only")
        self.assertIsNone(report["device"]["declared"])
        written = json.loads((self.output / "report.json").read_text())
        self.assertEqual(written["scenarios"][0]["status"], "passed")
        self.assertIn("`sample` | passed", (self.output / "summary.md").read_text())
        self.assertFalse((self.output / "work").exists())
        foreign = self.directory / "foreign"
        foreign.mkdir()
        (foreign / "keep.txt").write_text("user data")
        with self.assertRaisesRegex(runtime_profile.ProfileError, "not written by profile-engine"):
            runtime_profile.run_scenarios(ROOT, "test-profile", self.build, foreign, [(scenario, None)], set(),
                                          compiler="clang", runner=FakeRunner(["workers=1 median_ns=5\n"]),
                                          system_gpus=list)
        self.assertTrue((foreign / "keep.txt").is_file())


class HostConditions(unittest.TestCase):
    def test_linux_reads_power_governors_and_boost_from_sysfs(self):
        with tempfile.TemporaryDirectory() as temporary:
            sysfs = Path(temporary)
            def write(relative, text):
                path = sysfs / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text + "\n")
            self.assertEqual(runtime_profile.observe_host_conditions("Linux", sysfs),
                             {name: None for name in runtime_profile.COMPARED_HOST_CONDITIONS},
                             "a desktop or VM without these files reports nothing")
            write("class/power_supply/AC/type", "Mains")
            write("class/power_supply/AC/online", "0")
            write("class/power_supply/BAT0/type", "Battery")
            write("devices/system/cpu/cpu0/cpufreq/scaling_governor", "powersave")
            write("devices/system/cpu/cpu1/cpufreq/scaling_governor", "performance")
            write("devices/system/cpu/cpu2/cpufreq/scaling_governor", "powersave")
            write("devices/system/cpu/intel_pstate/no_turbo", "1")
            conditions = runtime_profile.observe_host_conditions("Linux", sysfs)
            self.assertEqual(conditions["power_source"], "battery")
            self.assertEqual(conditions["cpu_frequency_governors"], ["performance", "powersave"])
            self.assertIs(conditions["cpu_boost"], False)
            write("class/power_supply/AC/online", "1")
            write("devices/system/cpu/cpufreq/boost", "1")
            conditions = runtime_profile.observe_host_conditions("Linux", sysfs)
            self.assertEqual(conditions["power_source"], "ac")
            self.assertIs(conditions["cpu_boost"], True, "the generic boost switch takes precedence")

    def test_macos_reads_power_source_and_low_power_mode_from_pmset(self):
        runner = FakeRunner(["Now drawing from 'Battery Power'\n -InternalBattery-0 80%\n",
                             "System-wide power settings:\n lowpowermode         1\n"])
        conditions = runtime_profile.observe_host_conditions("Darwin", runner=runner)
        self.assertEqual([command[:3] for command in runner.commands], [["pmset", "-g", "batt"], ["pmset", "-g"]])
        self.assertEqual((conditions["power_source"], conditions["low_power_mode"]), ("battery", True))
        failed = runtime_profile.observe_host_conditions("Darwin", runner=FakeRunner([""], returncode=1))
        self.assertEqual((failed["power_source"], failed["low_power_mode"]), (None, None))

    def test_only_conditions_both_reports_know_are_compared(self):
        current = {"host_conditions": {"power_source": "ac", "cpu_boost": True, "low_power_mode": None}}
        self.assertEqual(runtime_profile.condition_differences(current, {}), [], "older reports record no conditions")
        baseline = {"host_conditions": {"power_source": "ac", "cpu_boost": False, "low_power_mode": True}}
        self.assertEqual(runtime_profile.condition_differences(current, baseline), ["cpu_boost"])


class Comparison(unittest.TestCase):
    @staticmethod
    def report(metrics):
        return {"schema": 1, "host": {}, "scenarios": [{"id": "sample", "status": "passed", "metrics": {
            name: runtime_profile.summarize(samples) for name, samples in metrics.items()}}]}

    def test_notable_requires_threshold_and_separated_ranges(self):
        baseline = self.report({"a_ns": [100, 101, 102], "b_ns": [100, 130, 160], "c_ns": [100, 101, 102]})
        current = self.report({"a_ns": [150, 151, 152], "b_ns": [140, 150, 160], "c_ns": [104, 105, 106]})
        deltas = runtime_profile.compare(current, baseline)["sample"]
        self.assertTrue(deltas["a_ns"]["notable"])
        self.assertFalse(deltas["b_ns"]["notable"], "overlapping repetition ranges are noise")
        self.assertFalse(deltas["c_ns"]["notable"], "below the relative notice threshold")

    def test_legacy_percentiles_are_not_compared_to_corrected_percentiles(self):
        metrics = {"scope=Tick/p95_ns": [100], "EDVIEW/cpu_p95_ns": [100], "EDVIEW/cpu_median_ns": [100]}
        baseline = self.report(metrics)
        current = self.report(metrics)
        current["percentile_method"] = runtime_profile.PERCENTILE_METHOD
        self.assertEqual(set(runtime_profile.compare(current, baseline)["sample"]), {"EDVIEW/cpu_median_ns"})
        baseline["percentile_method"] = runtime_profile.PERCENTILE_METHOD
        self.assertEqual(set(runtime_profile.compare(current, baseline)["sample"]), set(metrics))

    def test_trace_metrics_need_a_change_above_clock_resolution(self):
        baseline = self.report({"scope=Tick/median_ns": [208, 209, 209], "scope=Frame/median_ns": [1000, 1000, 1000]})
        current = self.report({"scope=Tick/median_ns": [250, 250, 250], "scope=Frame/median_ns": [2000, 2000, 2000]})
        deltas = runtime_profile.compare(current, baseline)["sample"]
        self.assertFalse(deltas["scope=Tick/median_ns"]["notable"])
        self.assertTrue(deltas["scope=Frame/median_ns"]["notable"])

    def test_baselines_from_another_device_are_marked(self):
        report = {"host": {"system": "Darwin"}, "device": {"declared": "Apple M5"}}
        self.assertTrue(runtime_profile.same_host(report, copy.deepcopy(report)))
        self.assertFalse(runtime_profile.same_host(report, {"host": {"system": "Darwin"}, "device": {"declared": "M4"}}))
        hosted = {"host": {"system": "Linux"}, "device": {"declared": None}}
        self.assertTrue(runtime_profile.same_host(hosted, {"host": {"system": "Linux"}}),
                        "reports written before device identity count as undeclared")

    def test_shares_compare_by_absolute_difference_including_a_zero_baseline(self):
        name = "frames/long_interval_fraction"
        baseline = self.report({name: [0.0, 0.0, 0.0]})
        deltas = runtime_profile.compare(self.report({name: [0.02, 0.03, 0.04]}), baseline)["sample"]
        self.assertTrue(deltas[name]["notable"], "long frames appearing where there were none")
        self.assertIsNone(deltas[name]["fraction"])
        self.assertAlmostEqual(deltas[name]["difference"], 0.03)
        small = runtime_profile.compare(self.report({name: [0.004, 0.005, 0.006]}), baseline)["sample"]
        self.assertFalse(small[name]["notable"], "below one percentage point")
        overlapping = runtime_profile.compare(self.report({name: [0.0, 0.05, 0.1]}), baseline)["sample"]
        self.assertFalse(overlapping[name]["notable"], "overlapping repetition ranges are noise")
        self.assertEqual(runtime_profile.format_value(name, 0.0125), "1.2%")

    def test_failed_scenarios_are_not_compared(self):
        baseline = self.report({"a_ns": [100]})
        current = copy.deepcopy(baseline)
        current["scenarios"][0]["status"] = "failed"
        self.assertEqual(runtime_profile.compare(current, baseline), {})


class HostedHistory(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    @staticmethod
    def report(day, value=100):
        report = Comparison.report({"a_ns": [value - 0.1, value, value + 0.1]})
        report.update(created_utc=f"2026-01-{day:02}T12:00:00Z", git={"commit": str(day), "dirty": False},
                      ci={"GITHUB_RUN_ID": str(day), "RUNNER_ENVIRONMENT": "github-hosted",
                          "GITHUB_EVENT_NAME": "schedule", "GITHUB_REF": "refs/heads/main",
                          "ImageOS": "ubuntu24", "ImageVersion": "one"},
                      preset="linux-clang-profile", compiler="clang 23", percentile_method="nearest-rank",
                      host={"processor": "CPU", "logical_cpus": 4, "machine": "x86_64",
                            "system": "Linux", "release": "6.1"},
                      device={"declared": None, "engine_adapters": []}, host_conditions={"cpu_boost": True})
        report["scenarios"][0].update(command=["sample"], fixture={"target": "sample"}, repetitions=3, warmup=1)
        return report

    def write(self, report, name="nightly.json"):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(report))
        return path

    def test_cli_detects_cumulative_drift_but_no_individual_step(self):
        reports = [self.report(day, 100 * 1.03 ** step) for step, day in enumerate((1, 7, 13, 19, 25, 29))]
        for before, after in zip(reports, reports[1:]):
            self.assertFalse(runtime_profile.compare(after, before)["sample"]["a_ns"]["notable"])
        baseline = self.write(reports[0], "reference.json")
        nightly = self.write(reports[-1])
        newer = self.report(31)
        newer["ci"]["ImageVersion"] = "two"
        command = [sys.executable, ROOT / "scripts/python/engine.py", "profile-engine",
                   "--baseline", baseline, "--review-drift", nightly, self.write(newer, "newer.json")]
        result = subprocess.run(command, capture_output=True, text=True, check=True)
        review = json.loads(result.stdout)
        self.assertEqual(review["timing_policy"], "report-only")
        self.assertEqual(review["nightly"]["run_id"], "29")
        self.assertEqual(review["gaps"][0]["reasons"], ["ImageVersion"])
        delta = review["comparison"]["sample"]["a_ns"]
        self.assertTrue(delta["notable"])
        self.assertAlmostEqual(delta["fraction"], 1.03 ** 5 - 1)

    def test_no_delta_for_short_window_or_changed_identity(self):
        baseline = self.write(self.report(1), "reference.json")
        for group, key, value in [
                (None, "created_utc", "2026-01-29T11:59:59Z"), ("host", "processor", "other"),
                ("host", "release", "other"), ("ci", "ImageVersion", None), ("ci", "GITHUB_EVENT_NAME", "push"),
                ("device", "engine_adapters", [{"name": "other"}]), ("host_conditions", "cpu_boost", False),
                (None, "percentile_method", "legacy"), (None, "compiler", "clang 24"),
                (None, "preset", "macos-clang-profile")]:
            with self.subTest(field=key):
                current = self.report(29, 150)
                (current[group] if group else current)[key] = value
                review = history.review([self.write(current)], baseline)
                self.assertEqual(review["verdict"], "gap")
                self.assertTrue(review["gaps"][0]["reasons"])
                self.assertEqual(review["comparison"], {})

    def test_fixture_gap_is_local_to_the_changed_scenario(self):
        earlier = self.report(1)
        earlier["scenarios"].append(dict(earlier["scenarios"][0], id="second"))
        del earlier["host_conditions"]
        baseline = self.write(earlier, "reference.json")
        current = self.report(29, 150)
        current["scenarios"].append(dict(current["scenarios"][0], id="second"))
        for key, value in (("command", ["sample", "--larger"]), ("fixture", None), ("status", "failed"),
                           ("environment", {"LUDUS_MODE": "other"}), ("metrics", {})):
            with self.subTest(field=key):
                changed = copy.deepcopy(current)
                changed["scenarios"][0][key] = value
                review = history.review([self.write(changed)], baseline)
                self.assertIn("sample", review["scenario_gaps"])
                self.assertEqual(set(review["comparison"]), {"second"})

    @patch("runtime_profile_history.subprocess.run")
    def test_archive_publishes_original_bytes_once_per_lane_and_month(self, run):
        ubuntu = self.write(self.report(1), "runtime-profile-ubuntu/report.json")
        macos = self.report(1)
        macos["preset"] = "macos-clang-profile"
        macos["scenarios"][0]["status"] = "failed"
        self.write(macos, "runtime-profile-macos/report.json")
        run.return_value = SimpleNamespace(returncode=1, stderr="release not found")
        history.archive(self.root, "1", "1")
        create = run.call_args.args[0]
        self.assertEqual(create[:3], ["gh", "release", "create"])
        self.assertIn("--latest=false", create)
        self.assertEqual(create[-1].name, "ubuntu-2026-01.report.json")
        self.assertEqual(create[-1].read_bytes(), ubuntu.read_bytes())
        self.assertFalse((self.root / "macos-2026-01.report.json").exists())
        run.reset_mock()
        run.return_value = SimpleNamespace(returncode=0, stdout=json.dumps({"assets": [{"name": create[-1].name}]}))
        self.write(self.report(2), "runtime-profile-ubuntu/report.json")
        macos = self.report(2)
        macos["preset"] = "macos-clang-profile"
        self.write(macos, "runtime-profile-macos/report.json")
        history.archive(self.root, "2", "2")
        self.assertEqual(run.call_count, 2)
        self.assertEqual(run.call_args.args[0], ["gh", "release", "upload", history.ARCHIVE,
                                                 self.root / "macos-2026-01.report.json"])

    @patch("runtime_profile_history.subprocess.run")
    def test_archive_rejects_other_runs_and_does_not_publish_on_lookup_error(self, run):
        self.write(self.report(1), "runtime-profile-ubuntu/report.json")
        with self.assertRaisesRegex(runtime_profile.ProfileError, "provenance"):
            history.archive(self.root, "1", "2")
        run.assert_not_called()
        run.return_value = SimpleNamespace(returncode=1, stderr="access denied")
        with self.assertRaisesRegex(runtime_profile.ProfileError, "access denied"):
            history.archive(self.root, "1", "1")
        self.assertEqual(run.call_count, 1)


if __name__ == "__main__":
    unittest.main()
