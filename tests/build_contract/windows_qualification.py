"""Build and test the D7 Windows source runtime on WARP or a named physical adapter."""

import argparse
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
PRESET = "windows-msvc-runtime"
ASAN_PRESET = "windows-msvc-asan"
COMMAND_TIMEOUT_SECONDS = 45 * 60
# Passing MSVC ASan builds took almost 44 minutes in batches 47931290929 and 47969453767.
MSVC_ASAN_BUILD_TIMEOUT_SECONDS = 55 * 60
# On a slow hosted runner the sanitized tests reached 45 minutes with 19 of 88 left (run 51152724642).
MSVC_ASAN_TEST_TIMEOUT_SECONDS = 60 * 60
# The sanitized Editor tests took 49-54 minutes in batches 51206300424 and 51280036333.
EDITOR_TEST_TIMEOUT_SECONDS = 75 * 60
REFERENCE_TEST_TIMEOUT_SECONDS = 180 * 60
TARGET_TESTS = (
    "ludus_foundation_strings_tests", "ludus_foundation_math_tests", "ludus_gaussian_tests",
    "ludus_foundation_geometry_tests", "ludus_foundation_parsing_tests",
    "ludus_renderer_tests", "ludus_renderer_render_tests", "ludus_reference_material_tests", "ludus_metropolis_tests",
    "ludus_one_more_vertex_oracle_tests", "ludus_reflection_tests",
    "ludus_content_identity_tests", "ludus_geometry_format_tests", "ludus_scene_format_tests",
    "ludus_scene_source_tests", "ludus_content_world_restore_tests",
    "ludus_string_dictionary_tests", "ludus_string_dictionary_format_tests",
    "ludus_platform_win32_tests", "ludus_rhi_d3d12_tests", "ludus_rhi_lifecycle_tests",
    "ludus_render_graph_dxil_system_warp_tests",
    "ludus_world_demo_tests", "ludus_content_tests", "ludus_resources_tests",
    "ludus_gameplay_world_tests", "ludus_gameplay_camera_tests", "ludus_gameplay_sequencer_tests",
    "ludus_gameplay_weather_tests",
    "ludus_text_tests", "ludus_graphics_text_tests", "ludus_localization_tests",
    "ludus_ui_tests", "ludus_audio_tests",
    "ludus_network_core_tests", "ludus_physics_fluid_tests", "ludus_platform_pacing_tests",
    "ludus_shader_compiler_tests", "ludus_shader_language_target_tests",
    "ludus_behavior_tests", "ludus_behavior_acceptance", "ludus_behavior_safety",
    "ludus_behavior_allocator_contract", "ludus_runtime_game_api_tests",
    "ludus_static_game_host_tests", "ludus_game_host_loader_tests", "ludus_game_host_reload_tests",
    "ludus_game_host_protocol_tests", "ludus_game_host_timing_tests", "ludus_game_host_session_tests",
    "ludus_scene_cook_tests", "ludus_scene_assets_tests", "ludus_best_effort_import_tests",
    "ludus_scene_import_tests",
    "ludus_render_variables_tests", "ludus_render_callbacks_tests", "ludus_render_script_tests",
)
# Targets whose CTest tests are Catch2 shards named <target>_<index>; each shard's command names
# --shard-count and --shard-index, and the inventory must cover every index (find_shards).
SHARDED_TARGET_TESTS = ("ludus_render_graph_dxil_tests",)
OTHER_TARGETS = (
    "ludus_world_demo", "ludus_world_frame_renderer_tests", "ludus_rhi_render_tests", "ludus-shader-worker",
    "ludus_game_host_app", "ludus_cook", "ludus_native_float64_tests",
)
OTHER_TESTS = (
    "ludus_world_packed_room_d3d12", "ludus_world_frame_renderer_pixels", "ludus_shader_worker_protocol",
    "ludus_shader_reload_gpu", "ludus_native_float64", "ludus_render_graph_dxil_skin_parity",
    "ludus_render_graph_dxil_deferred_shadow_parity", "ludus_renderer_terrain_layer_pixels", "ludus_shader_target_dxil",
    "ludus_game_host_windows_symbols", "ludus_game_host_windows_supervisor", "ludus_behavior_cook",
    "ludus_behavior_profiles", "ludus_behavior_evidence", "ludus_localization_cooker",
    "ludus_localization_release", "ludus_rhi_windows_profile_smoke",
)
# Unchanged render graphs on the CPU executor and on Direct3D 12. The sanitized lane leaves them out: the CPU builder's
# stage libraries carry no instrumentation, and Linux and macOS cover the executor under ASan.
CPU_GRAPH_TARGETS = ("ludus_render_graph_cpu_tests", "ludus_render_graph_cpu_compiled_tests",
                     "ludus_renderer_cpu_ray_tests", "ludus_render_graph_cpu_parity_tests")
CPU_GRAPH_TESTS = (
    "ludus_render_graph_cpu_tests",
    "ludus_render_graph_cpu_kernels", "ludus_render_graph_cpu_compiled_tests",
    "ludus_renderer_cpu_ray_kernels", "ludus_renderer_cpu_ray_tests",
    "ludus_render_graph_cpu_parity_captures", "ludus_render_graph_cpu_parity_host",
    "ludus_render_graph_cpu_parity_raster", "ludus_render_graph_cpu_parity_float64",
)
ALLOCATION_TARGET_TESTS = ("ludus_text_alloc_tests", "ludus_audio_alloc_tests")
# Suites the sanitized runtime lane leaves out. The allocation tests replace operator new, which sanitizers provide
# themselves. The terrain GPU suite runs under ASan on Linux, and the MSVC ASan lane has little time left.
UNSANITIZED_TARGET_TESTS = ALLOCATION_TARGET_TESTS + ("ludus_graphics_terrain_gpu_tests",)
SANITIZER_TARGET_TESTS = (
    "ludus_foundation_base_tests", "ludus_foundation_memory_tests",
    "ludus_foundation_containers_tests", "ludus_foundation_time_tests",
    "ludus_foundation_threading_tests", "ludus_threading_startup_tests",
    "ludus_threading_profiling_tests", "ludus_foundation_logging_tests",
    "ludus_foundation_profiling_tests", "ludus_foundation_identity_tests",
    "ludus_filesystem_tests", "ludus_platform_entropy_tests", "ludus_input_tests",
)
# The Editor lanes' CTest inventory. Shard counts come from CTest, so they can change without a workflow edit.
EDITOR_SHARDED_TARGET_TESTS = ("ludus_editor_tests", "ludus_render_graph_configuration_tests")
# The sanitized Editor lane leaves the render-graph configuration suite to the uninstrumented Editor lane and to ASan on
# Linux and macOS. Its four shards took 15 min on a slow hosted runner, where the lane then reached its 75 min limit
# with three tests left (batch 52436951882).
ASAN_SKIPPED_EDITOR_SHARDED_TESTS = ("ludus_render_graph_configuration_tests",)
EDITOR_TESTS = (
    "ludus_editor_d3d12_viewport", "ludus_editor_d3d12_high_dpi", "ludus_editor_hosted_play",
    "ludus_editor_startup_sound", "ludus_document_well_tests", "ludus_code_editor_tests",
    "ludus_editor_browser_content_tests", "ludus_project_explorer_tests", "ludus_texture_display_conversion_tests",
    "ludus_render_graph_pipeline_tests", "ludus_shader_interface_tests", "ludus_render_graph_live_build_tests",
    "ludus_editor_geometry_tests",
)
HOST_IDENTITY = r"""
$ErrorActionPreference = 'Stop'
$os = Get-CimInstance Win32_OperatingSystem
$compiler = (Get-Command cl.exe -ErrorAction Stop).Source
$update = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion' -Name UBR
@{
    os = $os.Caption
    version = "$($os.Version).$($update.UBR)"
    architecture = $os.OSArchitecture
    compiler_version = (Get-Item -LiteralPath $compiler).VersionInfo.FileVersion
    adapters = @(Get-CimInstance Win32_VideoController |
        Select-Object Name, DriverVersion, PNPDeviceID)
} | ConvertTo-Json -Depth 4 -Compress
"""


def run(*command, environment=None, capture=False, timeout=COMMAND_TIMEOUT_SECONDS):
    return subprocess.run(command, cwd=ROOT, env=environment, check=True, timeout=timeout,
                          stdout=subprocess.PIPE if capture else None, text=True,
                          encoding="utf-8", errors="replace").stdout


def test_inventory(tests, patterns=()):
    return "^(" + "|".join([re.escape(name) for name in tests] + list(patterns)) + ")$"


def shard_inventory(targets):
    return [rf"{re.escape(target)}_[0-9]+" for target in targets]


def find_shards(target, tests):
    """Return the CTest names of a target's Catch2 shards, which must cover --shard-index 0 to count - 1."""
    pattern = re.compile(rf"{re.escape(target)}_([0-9]+)")
    shards = {}
    common_command = None
    count = None
    for test in tests:
        match = pattern.fullmatch(test["name"])
        if match is None:
            continue
        command = test.get("command", [])
        try:
            shard_count = int(command[command.index("--shard-count") + 1])
            index_position = command.index("--shard-index") + 1
            shard_index = int(command[index_position])
        except (ValueError, IndexError):
            raise RuntimeError(f"{test['name']} does not name its Catch2 --shard-count and --shard-index") from None
        if shard_index != int(match.group(1)) or count not in (None, shard_count) or shard_index in shards:
            raise RuntimeError(f"{test['name']} runs shard {shard_index} of {shard_count}, "
                               f"inconsistent with the other {target} shards")
        # Even a complete set of indices can repeat or omit cases if the order, seed or filter differs.
        shared = command[:index_position] + command[index_position + 1:]
        if common_command is not None and shared != common_command:
            raise RuntimeError(f"{test['name']} must use the same command as the other {target} shards "
                               f"except for --shard-index: {command}")
        common_command = shared
        count = shard_count
        shards[shard_index] = test["name"]
    if count is None or sorted(shards) != list(range(count)):
        raise RuntimeError(f"Required CTest inventory mismatch: {target} shards {sorted(shards)} "
                           f"do not cover --shard-count {count}")
    return [shards[index] for index in range(count)]


def select_tests(is_sanitized):
    """Return the CTest names the lane requires besides the SHARDED_TARGET_TESTS shards."""
    sanitizer_tests = SANITIZER_TARGET_TESTS if is_sanitized else ()
    unsanitized_tests = () if is_sanitized else UNSANITIZED_TARGET_TESTS + CPU_GRAPH_TESTS
    expected = tuple(dict.fromkeys(TARGET_TESTS + OTHER_TESTS + sanitizer_tests + unsanitized_tests))
    if is_sanitized:
        expected += ("ludus_asan_control",)
    return expected


def runtime_targets(is_sanitized):
    """Return the CMake targets the lane builds."""
    lane_targets = (SANITIZER_TARGET_TESTS if is_sanitized else UNSANITIZED_TARGET_TESTS + CPU_GRAPH_TARGETS)
    targets = tuple(dict.fromkeys(TARGET_TESTS + SHARDED_TARGET_TESTS + OTHER_TARGETS + lane_targets))
    return targets + ("ludus_asan_control_child",) if is_sanitized else targets


def require_inventory(expected, actual):
    if sorted(expected) != sorted(actual):
        missing = sorted(set(expected) - set(actual))
        raise RuntimeError(f"Required CTest inventory mismatch (missing {missing}): {actual}")


def check_results(path, expected):
    cases = ET.parse(path).findall(".//testcase")
    require_inventory(expected, [case.attrib["name"] for case in cases])
    for case in cases:
        if case.attrib.get("status") != "run" or any(
            case.find(element) is not None for element in ("skipped", "failure", "error")
        ):
            raise RuntimeError(f"Required test did not pass: {case.attrib['name']}")
    return {case.attrib["name"]: case.findtext("system-out", "") for case in cases}


def reference_inventory(tests):
    """Each hybrid and diagnostic runs on its own. The production captures reuse their pipelines."""
    names = tuple(test['name'] for test in tests)
    prefix = 'ludus_dxil_reference: '
    raw = prefix + 'GPU-compute raw AOVs match the CPU oracle: '
    for suite in ('Hybrid shadows keep', 'Raster shadows and RT1', 'RT2 raster fallback',
                  'GPU-compute raw AOVs match the CPU oracle: '):
        if not any(name.startswith(prefix + suite) for name in names):
            raise RuntimeError(f'Missing DXIL reference acceptance: {suite}')
    separate = tuple(name for name in names if name.startswith(prefix) and
                     (not name.startswith(raw) or name.endswith(' diagnostic')))
    grouped = tuple(name.removeprefix(prefix) for name in names if name.startswith(raw) and name not in separate)
    if not any(name.startswith(raw) for name in separate):
        raise RuntimeError('Missing DXIL traversal diagnostics')
    if not grouped or 'ludus_dxil_raw_oracles' not in names:
        raise RuntimeError('Missing DXIL raw AOV comparisons')
    return (*separate, 'ludus_dxil_raw_oracles'), grouped


def qualify_reference(args, environment, identity, evidence):
    run('cmake', '--build', '--preset', args.preset, '--target', *SHARDED_TARGET_TESTS, environment=environment)
    ctest = ('ctest', '--preset', args.preset)
    inventory = json.loads(run(*ctest, '--tests-regex', '^ludus_dxil_(reference: .+|raw_oracles)$',
                               '--show-only=json-v1', capture=True, environment=environment))
    expected, grouped = reference_inventory(inventory['tests'])
    report = args.output / 'reference.xml'
    run(*ctest, '--tests-regex', test_inventory(expected), '--verbose', '--stop-on-failure', '--no-tests=error',
        '--output-junit', str(report), environment=environment, timeout=REFERENCE_TEST_TIMEOUT_SECONDS)
    results = check_results(report, expected)
    # Catch prints each executed test name with --durations yes. A filter that accidentally
    # excludes even one registered comparison must fail qualification.
    missing = [name for name in grouped if name not in results['ludus_dxil_raw_oracles']]
    if missing:
        raise RuntimeError(f'Missing GPU raw AOV comparisons: {missing}')
    identity['passed_tests'] = sorted([*results, *grouped])
    evidence.write_text(json.dumps(identity, indent=2) + '\n', encoding='utf-8')


def run_editor_tests(preset, report):
    """Run the Editor lane's CTest tests, including every registered shard, and require each to pass."""
    skipped = ASAN_SKIPPED_EDITOR_SHARDED_TESTS if preset == ASAN_PRESET else ()
    sharded = tuple(target for target in EDITOR_SHARDED_TARGET_TESTS if target not in skipped)
    ctest = ("ctest", "--preset", preset, "--tests-regex",
             test_inventory(EDITOR_TESTS, shard_inventory(sharded)))
    tests = json.loads(run(*ctest, "--show-only=json-v1", capture=True))["tests"]
    expected = EDITOR_TESTS + tuple(name for target in sharded
                                    for name in find_shards(target, tests))
    require_inventory(expected, [test["name"] for test in tests])
    run(*ctest, "--output-on-failure", "--no-tests=error", "--output-junit", str(Path(report).resolve()),
        timeout=EDITOR_TEST_TIMEOUT_SECONDS)
    check_results(report, expected)


def check_adapter(host, test_output, adapter, driver):
    adapters = host["adapters"]
    matches = [entry for entry in adapters
               if (entry["Name"] or "").casefold() == adapter.casefold() and entry["DriverVersion"] == driver]
    if len(matches) != 1 or not (matches[0]["PNPDeviceID"] or "").upper().startswith("PCI\\"):
        raise RuntimeError(f"Expected one PCI display adapter named {adapter!r} with driver {driver!r}")
    selected = re.findall(r"Direct3D 12 hardware adapter '([^\r\n]+)'", test_output)
    if [name.casefold() for name in selected] != [adapter.casefold()]:
        raise RuntimeError(f"Packed World selected {selected!r}. Select {adapter!r} on this host and retry.")
    return matches[0]


def check_performance_limits(report, path):
    limits = json.loads(path.read_text(encoding="utf-8"))
    if (not isinstance(limits, dict) or set(limits) != {"schema", "scenarios"}
            or isinstance(limits["schema"], bool) or limits["schema"] != 1):
        raise RuntimeError("Performance limits require schema 1 and a scenarios object.")
    scenarios = {entry["id"]: entry for entry in report["scenarios"]}
    if not isinstance(limits["scenarios"], dict) or set(limits["scenarios"]) != set(scenarios):
        raise RuntimeError("Declare performance limits for every measured scenario.")
    for name, thresholds in limits["scenarios"].items():
        metrics = scenarios[name]["metrics"]
        if not isinstance(thresholds, dict) or not thresholds:
            raise RuntimeError(f"Declare at least one measured limit for {name}.")
        for metric, upper_bound in thresholds.items():
            if (isinstance(upper_bound, bool) or not isinstance(upper_bound, (float, int))
                    or not math.isfinite(upper_bound) or upper_bound <= 0 or metric not in metrics):
                raise RuntimeError(f"{name}: invalid or unmeasured limit {metric!r}.")
            measured = metrics[metric]["max"]
            if not math.isfinite(measured) or measured < 0 or measured > upper_bound:
                raise RuntimeError(f"{name}: {metric} measured {measured}, exceeding limit {upper_bound}.")
    gpu = scenarios.get("rhi-ordered-graph-gpu-timing")
    if gpu is not None:
        metrics = gpu["metrics"]
        workloads = {name.rsplit("/", 1)[0] for name in metrics if name.startswith("R7/")}
        required = {f"{workload}/{metric}" for workload in workloads
                    for metric in ("peak_api_bytes_maximum", "gpu_duration_p95_ns")}
        availability = {f"{workload}/api_bytes_available_minimum" for workload in workloads}
        if (not workloads or not (required | availability).issubset(metrics)
                or not required.issubset(limits["scenarios"][gpu["id"]])
                or any(metrics[name]["min"] != 1 for name in availability)):
            raise RuntimeError("GPU qualification requires available API allocation bytes, peak memory limits "
                               "and p95 GPU limits for every workload.")



def profile_runtime(args, identity, environment):
    sys.path.insert(0, str(ROOT / "scripts/python"))
    import runtime_profile
    scenarios = runtime_profile.load_manifest(ROOT / runtime_profile.MANIFEST_PATH)
    requested = ("world-headless", "world-presented", "rhi-ordered-graph", "rhi-ordered-graph-gpu-timing")
    capabilities = {"shader-tools", "presentation", "gpu", "gpu-windows-qualification"}
    selection = runtime_profile.select_scenarios(scenarios, requested, capabilities)
    report_directory = args.output / "performance"
    # The scenario runner already owns logs, traces, warmups and repetitions.
    # Supply the validated adapter requirement to every spawned workload.
    previous = os.environ.copy()
    try:
        os.environ.update(environment)
        report = runtime_profile.run_scenarios(
            ROOT, args.preset, ROOT / "out/build" / args.preset, report_directory, selection, capabilities,
            compiler=identity["host"]["compiler_version"],
            device=f'{args.adapter_name}, driver {args.driver}, Windows {identity["host"]["version"]}',
            controlled_environment=runtime_profile.environment_names(scenarios),
            system_gpus=lambda: identity["host"]["adapters"])
    finally:
        os.environ.clear()
        os.environ.update(previous)
    if any(entry["status"] != "passed" for entry in report["scenarios"]):
        raise RuntimeError(f"Windows performance workload failed. Inspect {report_directory / 'report.json'}")
    identity["performance_report"] = "performance/report.json"
    identity["has_passed_performance_limits"] = False
    if args.performance_limits is not None:
        check_performance_limits(report, args.performance_limits)
        identity["performance_limits"] = json.loads(args.performance_limits.read_text(encoding="utf-8"))
        identity["has_passed_performance_limits"] = True



def qualify(args):
    if os.name != "nt":
        raise RuntimeError("Use an x64 Windows developer shell for the pinned MSVC and Windows SDK.")
    if not re.fullmatch(r"[0-9a-f]{40}", args.candidate):
        raise RuntimeError("Pass the full 40-character candidate SHA.")
    revision = run("git", "rev-parse", "HEAD", capture=True).strip()
    if revision != args.candidate or run("git", "status", "--porcelain", "--untracked-files=no", capture=True).strip():
        raise RuntimeError("Check out the exact candidate in a clean worktree before collecting evidence.")

    args.output.mkdir(parents=True, exist_ok=False)
    host = json.loads(run("powershell.exe", "-NoProfile", "-NonInteractive", "-Command",
                          "[Console]::OutputEncoding = [Text.Encoding]::UTF8\n" + HOST_IDENTITY, capture=True))
    identity = {
        "candidate": revision, "preset": args.preset, "adapter_mode": args.adapter, "host": host,
        "msvc_toolset": os.environ["VCToolsVersion"], "windows_sdk": os.environ["WindowsSDKVersion"],
        "cmake": run("cmake", "--version", capture=True).splitlines()[0],
        "ninja": run("ninja", "--version", capture=True).strip(),
        "shader_toolchain": json.loads((ROOT / "config/shader_toolchain.json").read_text(encoding="utf-8")),
    }
    evidence = args.output / "runtime.json"
    evidence.write_text(json.dumps(identity, indent=2) + "\n", encoding="utf-8")
    environment = os.environ.copy()
    for variable in ("LUDUS_TEST_REQUIRE_WARP", "LUDUS_TEST_REQUIRE_HARDWARE"):
        environment.pop(variable, None)
    environment[f"LUDUS_TEST_REQUIRE_{args.adapter.upper()}"] = "1"
    environment["LUDUS_DIAGNOSTIC_INTERACTIVE"] = "0"
    run("cmake", "--fresh", "--preset", args.preset, "-DLUDUS_BUILD_SHADER_WORKER=ON", "-DLUDUS_BUILD_BEHAVIOR=ON",
        "-DLUDUS_BUILD_BEHAVIOR_ACCEPTANCE=ON", environment=environment)
    if args.reference_only:
        qualify_reference(args, environment, identity, evidence)
        return
    is_sanitized = args.preset == ASAN_PRESET
    targets = runtime_targets(is_sanitized)
    build_timeout = MSVC_ASAN_BUILD_TIMEOUT_SECONDS if is_sanitized else COMMAND_TIMEOUT_SECONDS
    run("cmake", "--build", "--preset", args.preset, "--target", *targets,
        "--", "-k", "0", environment=environment, timeout=build_timeout)
    expected = select_tests(is_sanitized)
    ctest = ("ctest", "--preset", args.preset, "--tests-regex",
             test_inventory(expected, [*shard_inventory(SHARDED_TARGET_TESTS), "ludus_dxil_compute: .+"]))
    inventory = json.loads(run(*ctest, "--show-only=json-v1", capture=True, environment=environment))
    (args.output / "inventory.json").write_text(json.dumps(inventory, indent=2) + "\n", encoding="utf-8")
    compute_cases = tuple(test["name"] for test in inventory["tests"] if test["name"].startswith("ludus_dxil_compute: "))
    if not any(name.startswith("ludus_dxil_compute: Direct3D 12 compute BVH") for name in compute_cases):
        raise RuntimeError("Missing DXIL compute BVH acceptance")
    expected += compute_cases
    for target in SHARDED_TARGET_TESTS:
        expected += tuple(find_shards(target, inventory["tests"]))
    require_inventory(expected, [test["name"] for test in inventory["tests"]])
    report = args.output / "ctest.xml"
    test_timeout = MSVC_ASAN_TEST_TIMEOUT_SECONDS if is_sanitized else COMMAND_TIMEOUT_SECONDS
    run(*ctest, "--output-on-failure", "--no-tests=error", "--output-junit", str(report), environment=environment,
        timeout=test_timeout)
    results = check_results(report, expected)
    packed_world = results["ludus_world_packed_room_d3d12"]
    if args.adapter == "warp" and "Direct3D 12 software adapter" not in packed_world:
        raise RuntimeError("The packed World test did not record its software adapter.")
    if args.adapter == "hardware":
        identity["physical_adapter"] = check_adapter(host, packed_world,
                                                      args.adapter_name, args.driver)
    if args.performance:
        profile_runtime(args, identity, environment)
    identity["passed_tests"] = sorted(results)
    evidence.write_text(json.dumps(identity, indent=2) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate", required=True)
    parser.add_argument("--preset", choices=(PRESET, ASAN_PRESET), default=PRESET)
    parser.add_argument("--adapter", choices=("warp", "hardware"), required=True)
    parser.add_argument("--reference-only", action="store_true", help="Run the long WARP RT1 parity suite")
    parser.add_argument("--adapter-name")
    parser.add_argument("--driver")
    parser.add_argument("--performance-limits", type=Path,
                        help="Schema 1 JSON limits for every measured workload, including peak GPU API bytes")
    parser.add_argument("--performance", action="store_true",
                        help="Record native World and ordered-graph CPU/GPU and allocation workloads")
    parser.add_argument("--output", type=Path, required=True, help="New directory for evidence and test results")
    args = parser.parse_args()
    if args.reference_only and (args.adapter != "warp" or args.preset != PRESET):
        parser.error("--reference-only needs the Windows runtime preset on WARP")
    if args.adapter == "hardware" and not (args.adapter_name and args.driver):
        parser.error("hardware evidence requires --adapter-name and --driver")
    if args.performance_limits is not None and not args.performance:
        parser.error("--performance-limits requires --performance")
    if args.performance and args.adapter != "hardware":
        parser.error("--performance requires a named physical adapter")
    if args.adapter == "warp" and (args.adapter_name or args.driver):
        parser.error("--adapter-name and --driver apply only to physical hardware")
    args.output = args.output.resolve()
    try:
        qualify(args)
    except (RuntimeError, OSError, ValueError, KeyError, TypeError, ET.ParseError, subprocess.SubprocessError) as error:
        print(f"Windows runtime qualification: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
