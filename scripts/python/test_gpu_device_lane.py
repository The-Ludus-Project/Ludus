"""The physical GPU suite lane (scripts/python/gpu_device_lane.py, .github/workflows/gpu-device.yml)."""
from __future__ import annotations

import io
import json
import re
import tarfile
import subprocess
import tempfile
import unittest
import unittest.mock
import xml.etree.ElementTree as ElementTree
from pathlib import Path
from types import SimpleNamespace

import gpu_device_lane
from ludus_tools import published_sdk

ROOT = Path(__file__).resolve().parents[2]
FIXTURES = Path(__file__).resolve().parent / "fixtures/gpu_device_lane"
MAIN = "a" * 40
NEWEST = "b" * 40
OLDER = "c" * 40
LANE = {"lane": "linux-uhd620", "gpu_class": "gpu-intel-uhd620", "pci_id": "8086:3ea0",
        "device": "Intel UHD 620 (8086:3ea0), Mesa ANV, Ubuntu 26.04", "icd": "/usr/share/vulkan/icd.d/intel_icd.x86_64.json"}

# vulkaninfo --summary output of the shape Vulkan-Tools prints, with llvmpipe also visible.
VULKAN_SUMMARY = """==========
VULKANINFO
==========

Vulkan Instance Version: 1.4.321

Devices:
========
GPU0:
\tapiVersion         = 1.4.318
\tdriverVersion      = 26.2.4
\tvendorID           = 0x8086
\tdeviceID           = 0x3ea0
\tdeviceType         = PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
\tdeviceName         = Intel(R) UHD Graphics 620 (WHL GT2)
\tdriverID           = DRIVER_ID_INTEL_OPEN_SOURCE_MESA
\tdriverName         = Intel open-source Mesa driver
\tdriverInfo         = Mesa 26.2.4-1ubuntu1~26.04.1
GPU1:
\tapiVersion         = 1.4.318
\tvendorID           = 0x10005
\tdeviceID           = 0x0000
\tdeviceType         = PHYSICAL_DEVICE_TYPE_CPU
\tdeviceName         = llvmpipe (LLVM 20.1.8, 256 bits)
\tdriverInfo         = Mesa 26.2.4-1ubuntu1~26.04.1 (LLVM 20.1.8)
"""

# The same Radeon exposed by RADV and by AMDVLK installed beside it.
SHARED_PCI_SUMMARY = """Devices:
========
GPU0:
\tapiVersion         = 1.4.318
\tvendorID           = 0x1002
\tdeviceID           = 0x73bf
\tdeviceType         = PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
\tdeviceName         = AMD Radeon RX 6800 XT (RADV NAVI21)
\tdriverID           = DRIVER_ID_MESA_RADV
\tdriverName         = radv
\tdriverInfo         = Mesa 26.2.4-1ubuntu1~26.04.1
GPU1:
\tapiVersion         = 1.4.305
\tvendorID           = 0x1002
\tdeviceID           = 0x73bf
\tdeviceType         = PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
\tdeviceName         = AMD Radeon RX 6800 XT
\tdriverID           = DRIVER_ID_AMD_OPEN_SOURCE
\tdriverName         = AMD open-source driver
\tdriverInfo         = 2025.Q2.1
"""


def fake_fetch(routes: dict):
    def fetch(url: str) -> bytes:
        if url not in routes:
            raise AssertionError(f"unexpected request {url}")
        return json.dumps(routes[url]).encode()
    return fetch


def release_routes(statuses: dict, releases: list) -> dict:
    api = f"{gpu_device_lane.API_ROOT}/repos/{published_sdk.PUBLISHING_REPOSITORY}"
    routes = {f"{api}/releases?per_page=100": releases}
    for commit, status in statuses.items():
        routes[f"{api}/compare/{commit}...{MAIN}"] = {"status": status}
    return routes


def manifest(commit: str = NEWEST, **archive_overrides) -> dict:
    url = "https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.5/LLVM-23.1.5-Linux-X64.tar.zst"
    archive = {"platform": "linux-x64", "flavor": "Development", "name": "ludus-sdk-linux-x64-development.tar.gz",
               "size": 1000, "sha256": "e" * 64, "compiler_id": "Clang", "compiler_version": "23.1.5",
               **archive_overrides}
    return {"schema": published_sdk.SCHEMA, "commit": commit, "archives": [archive],
            "toolchains": {"linux-x64": {"llvm": "23.1.5", "url": url, "sha256": "d" * 64, "size": 2000}}}


def listing_test(name: str, command: str, labels=None, timeout=None) -> dict:
    properties = []
    if labels is not None:
        properties.append({"name": "LABELS", "value": labels})
    if timeout is not None:
        properties.append({"name": "TIMEOUT", "value": timeout})
    return {"name": name, "command": [command], "properties": properties}


class Lane(unittest.TestCase):
    def test_accepts_the_uhd620_declaration(self):
        self.assertEqual(gpu_device_lane.validate_lane(**LANE), LANE)
        self.assertEqual(gpu_device_lane.validate_lane(**{**LANE, "icd": ""})["icd"], "")

    def test_rejects_each_invalid_field(self):
        cases = {"lane": "Linux UHD", "gpu_class": "intel-uhd620", "pci_id": "8086:3EA0", "device": " ",
                 "icd": "intel_icd.json"}
        for field, value in cases.items():
            with self.subTest(field=field), self.assertRaisesRegex(gpu_device_lane.LaneError, field):
                gpu_device_lane.validate_lane(**{**LANE, field: value})


class Select(unittest.TestCase):
    RELEASES = [{"tag_name": f"sdk-{'d' * 40}", "draft": True}, {"tag_name": "v1.0", "draft": False},
                {"tag_name": f"sdk-{NEWEST}", "draft": False}, {"tag_name": "sdk-abc", "draft": False},
                {"tag_name": f"sdk-{OLDER}", "draft": False}]

    def test_lists_only_published_full_commit_tags_newest_first(self):
        self.assertEqual(gpu_device_lane.published_commits(self.RELEASES), [NEWEST, OLDER])

    def test_picks_the_newest_published_commit_in_main_history(self):
        fetch = fake_fetch(release_routes({NEWEST: "diverged", OLDER: "ahead"}, self.RELEASES))
        self.assertEqual(gpu_device_lane.select_commit(published_sdk.PUBLISHING_REPOSITORY, MAIN, "", fetch), OLDER)
        fetch = fake_fetch(release_routes({NEWEST: "identical"}, self.RELEASES))
        self.assertEqual(gpu_device_lane.select_commit(published_sdk.PUBLISHING_REPOSITORY, MAIN, "", fetch), NEWEST)

    def test_refuses_without_a_promoted_published_commit(self):
        fetch = fake_fetch(release_routes({NEWEST: "behind", OLDER: "diverged"}, self.RELEASES))
        with self.assertRaisesRegex(gpu_device_lane.LaneError, "sdk-publish.yml"):
            gpu_device_lane.select_commit(published_sdk.PUBLISHING_REPOSITORY, MAIN, "", fetch)

    def test_checks_a_requested_commit(self):
        repository = published_sdk.PUBLISHING_REPOSITORY
        fetch = fake_fetch(release_routes({OLDER: "ahead"}, self.RELEASES))
        self.assertEqual(gpu_device_lane.select_commit(repository, MAIN, OLDER, fetch), OLDER)
        with self.assertRaisesRegex(gpu_device_lane.LaneError, "no published SDK"):
            gpu_device_lane.select_commit(repository, MAIN, "d" * 40, fetch)
        with self.assertRaisesRegex(gpu_device_lane.LaneError, "full 40-character"):
            gpu_device_lane.select_commit(repository, MAIN, "abc", fetch)
        fetch = fake_fetch(release_routes({OLDER: "diverged"}, self.RELEASES))
        with self.assertRaisesRegex(gpu_device_lane.LaneError, "not in main's history"):
            gpu_device_lane.select_commit(repository, MAIN, OLDER, fetch)


class Install(unittest.TestCase):
    def test_chooses_the_development_archive_and_its_toolchain(self):
        archive, toolchain = gpu_device_lane.choose_archive(manifest(), NEWEST, "linux-x64", "Development")
        self.assertEqual(archive["name"], "ludus-sdk-linux-x64-development.tar.gz")
        self.assertEqual((toolchain["llvm"], toolchain["root"]), ("23.1.5", "LLVM-23.1.5-Linux-X64"))

    def test_rejects_a_manifest_it_cannot_trust(self):
        cases = {"other commit": manifest(OLDER), "digest": manifest(sha256="E" * 64),
                 "name": manifest(name="sdk.tar.gz"), "compiler": manifest(compiler_version="23.1.6"),
                 "size": manifest(size=0), "flavor": manifest(flavor="Release")}
        bad_toolchain = manifest()
        bad_toolchain["toolchains"]["linux-x64"]["url"] = "https://example.com/LLVM-23.1.5-Linux-X64.tar.zst"
        cases["toolchain url"] = bad_toolchain
        for name, value in cases.items():
            with self.subTest(case=name), self.assertRaises(gpu_device_lane.LaneError):
                gpu_device_lane.choose_archive(value, NEWEST, "linux-x64", "Development")

    def test_extracts_one_prefix_directory(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            archive = root / "sdk.tar.gz"
            with tarfile.open(archive, "w:gz") as output:
                for name in ("linux-clang-development/share/Ludus/LudusSdkManifest.json", "extra.txt"):
                    data = b"{}"
                    member = tarfile.TarInfo(name)
                    member.size = len(data)
                    output.addfile(member, io.BytesIO(data))
            with self.assertRaisesRegex(gpu_device_lane.LaneError, "exactly one"):
                gpu_device_lane.extract_sdk(archive, root / "sdk")
            with tarfile.open(archive, "w:gz") as output:
                member = tarfile.TarInfo("linux-clang-development/share/Ludus/LudusSdkManifest.json")
                member.size = 2
                output.addfile(member, io.BytesIO(b"{}"))
            prefix = gpu_device_lane.extract_sdk(archive, root / "sdk")
            self.assertEqual(prefix, root / "sdk/linux-clang-development")
            self.assertTrue((prefix / "share/Ludus/LudusSdkManifest.json").is_file())


class Identity(unittest.TestCase):
    def test_parses_every_gpu_block(self):
        devices = gpu_device_lane.parse_vulkan_summary(VULKAN_SUMMARY)
        self.assertEqual([gpu_device_lane.pci_id(device) for device in devices], ["8086:3ea0", "10005:0000"])
        self.assertEqual(devices[0]["driverInfo"], "Mesa 26.2.4-1ubuntu1~26.04.1")

    def test_records_the_declared_adapter_or_reports_it_missing(self):
        devices = gpu_device_lane.parse_vulkan_summary(VULKAN_SUMMARY)
        identity = gpu_device_lane.build_identity(LANE, devices, "7.0.0-44-generic", "Ubuntu 26.04 LTS",
                                                  "gnome-shell (no display in the runner session)",
                                                  "VK_DRIVER_FILES=" + LANE["icd"])
        self.assertTrue(identity["matched"])
        self.assertEqual(identity["adapter"], "Intel(R) UHD Graphics 620 (WHL GT2)")
        self.assertEqual(identity["driver_info"], "Mesa 26.2.4-1ubuntu1~26.04.1")
        for field in ("kernel", "os", "compositor", "icd", "pci_id"):
            self.assertTrue(identity[field], field)
        self.assertEqual(len(identity["visible_devices"]), 2)
        missing = gpu_device_lane.build_identity({**LANE, "pci_id": "1002:73bf"}, devices, "", "", "", "")
        self.assertFalse(missing["matched"])
        self.assertEqual(gpu_device_lane.describe_shared_pci_id(identity), "")

    def test_refuses_a_pci_id_that_several_drivers_expose(self):
        devices = gpu_device_lane.parse_vulkan_summary(SHARED_PCI_SUMMARY)
        lane = {**LANE, "pci_id": "1002:73bf", "icd": ""}
        identity = gpu_device_lane.build_identity(lane, devices, "", "", "", "loader default")
        self.assertTrue(identity["matched"])
        # Neither driver is recorded as the one under test.
        self.assertEqual((identity["adapter"], identity["driver"], identity["driver_info"]), ("", "", ""))
        self.assertEqual(identity["drivers"], ["radv Mesa 26.2.4-1ubuntu1~26.04.1",
                                               "AMD open-source driver 2025.Q2.1"])
        repair = gpu_device_lane.describe_shared_pci_id(identity)
        self.assertIn("2 Vulkan drivers expose the declared PCI ID 1002:73bf", repair)
        self.assertIn("radv", repair)
        self.assertIn("set the lane's icd", repair)
        with tempfile.TemporaryDirectory() as directory:
            records = Path(directory)
            gpu_device_lane.write_json(records / "device.json", identity)
            report = gpu_device_lane.build_report(records, [], "")
            self.assertFalse(report["passed"])
            self.assertIn(repair, report["problems"])
            self.assertIn("| 2 drivers share this PCI ID |", gpu_device_lane.render_summary(report))
        # A declared ICD leaves vulkaninfo one driver, which is then recorded.
        selected = gpu_device_lane.build_identity(lane, devices[:1], "", "", "", "VK_DRIVER_FILES=/radeon.json")
        self.assertEqual(selected["driver"], "radv")
        self.assertEqual(gpu_device_lane.describe_shared_pci_id(selected), "")

    def test_names_the_host_compositor_and_the_job_display(self):
        self.assertEqual(gpu_device_lane.describe_compositor(["systemd", "gnome-shell", "Xwayland"], {}),
                         "gnome-shell, Xwayland (no display in the runner session)")
        self.assertEqual(gpu_device_lane.describe_compositor([], {"WAYLAND_DISPLAY": "wayland-0"}),
                         "none detected (job display wayland-0)")
        self.assertEqual(gpu_device_lane.selected_icd({"VK_DRIVER_FILES": "/a.json"}), "VK_DRIVER_FILES=/a.json")


class Selection(unittest.TestCase):
    def setUp(self):
        self.config = gpu_device_lane.load_config(ROOT / gpu_device_lane.CONFIG_PATH)

    def test_repository_selection_names_issues_and_matches_test_output(self):
        self.assertEqual([stage["id"] for stage in self.config["stages"]], ["sdk-consumer", "engine"])
        engine = gpu_device_lane.find_stage(self.config, "engine")
        self.assertTrue(all(isinstance(entry["issue"], int) for entry in engine["exclude"]))
        # #2773 bounded the Light Transformer query's latency; its cases run in the default selection.
        self.assertIn("ludus_light_transformer_render_tests", engine["executables"])
        self.assertNotIn(2773, {entry["issue"] for entry in engine["exclude"]})
        # The declared capability skip must match what the ray tests actually print.
        pattern = self.config["capability_skips"][0]["pattern"]
        for source in ("tests/sdk_consumer/ray_storage.cpp", "modules/graphics/rhi/tests/ray_tests.cpp"):
            self.assertRegex((ROOT / source).read_text(encoding="utf-8"), pattern, source)
        for executable in engine["executables"]:
            self.assertRegex((ROOT / "modules/graphics").joinpath("rhi/CMakeLists.txt").read_text()
                             + (ROOT / "modules/graphics/renderer/CMakeLists.txt").read_text(),
                             rf"add_executable\({re.escape(executable)}\b", executable)
        self.assertLessEqual(self.config["default_timeout_seconds"], self.config["max_timeout_seconds"])

    def test_rejects_an_exclusion_without_its_issue(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "selection.json"
            broken = json.loads(json.dumps(self.config))
            broken["stages"][1]["exclude"] = [{"pattern": "^ludus_light_transformer_render_tests$",
                                               "reason": "device loss"}]
            path.write_text(json.dumps(broken))
            with self.assertRaisesRegex(gpu_device_lane.LaneError, "issue and reason"):
                gpu_device_lane.load_config(path)

    def test_selects_by_name_label_and_executable_and_records_exclusions(self):
        listing = {"tests": [
            listing_test("ludus_sdk_ray_storage_lusl", "/b/ludus_sdk_ray_storage_consumer", timeout=210),
            listing_test("installed_encoder", "/b/light-transformer/ludus_sdk_encoder"),
            listing_test("unrelated_python_check", "/usr/bin/python3"),
            listing_test("ludus_rhi_render_pixels", "/e/modules/graphics/rhi/ludus_rhi_render_tests", ["rhi", "gpu"]),
            listing_test("ludus_graphics_rhi_tests", "/e/modules/graphics/rhi/ludus_graphics_rhi_tests", ["rhi"]),
            listing_test("ludus_render_graph_ray: Rays hit", "/e/r/ludus_render_graph_ray_tests", ["renderer", "gpu"]),
            listing_test("ludus_light_transformer_render_tests", "/e/r/ludus_light_transformer_render_tests",
                         ["renderer", "gpu"]),
            listing_test("ludus_wave_graph_pixels: Wave", "/e/r/ludus_wave_graph_tests", ["renderer", "gpu"]),
        ]}
        selected, excluded = gpu_device_lane.select_tests(listing, gpu_device_lane.find_stage(self.config,
                                                                                                "sdk-consumer"))
        self.assertEqual([test["name"] for test in selected], ["ludus_sdk_ray_storage_lusl", "installed_encoder"])
        self.assertEqual(excluded, [])
        engine = gpu_device_lane.find_stage(self.config, "engine")
        selected, excluded = gpu_device_lane.select_tests(listing, engine)
        self.assertEqual([test["name"] for test in selected],
                         ["ludus_rhi_render_pixels", "ludus_render_graph_ray: Rays hit",
                          "ludus_light_transformer_render_tests"])
        self.assertEqual(excluded, [])
        tracked = json.loads(json.dumps(engine))
        tracked["exclude"] = [{"pattern": "^ludus_light_transformer_render_tests$", "issue": 2773,
                               "reason": "device loss"}]
        selected, excluded = gpu_device_lane.select_tests(listing, tracked)
        self.assertEqual([test["name"] for test in selected],
                         ["ludus_rhi_render_pixels", "ludus_render_graph_ray: Rays hit"])
        self.assertEqual([(entry["name"], entry["issue"]) for entry in excluded],
                         [("ludus_light_transformer_render_tests", 2773)])

    def test_refuses_a_deadline_above_the_lane_maximum(self):
        gpu_device_lane.check_deadlines([listing_test("bounded", "/b/x", timeout=600)], self.config)
        with self.assertRaisesRegex(gpu_device_lane.LaneError, "above the lane maximum"):
            gpu_device_lane.check_deadlines([listing_test("slow", "/b/x", timeout=601)], self.config)


class Build(unittest.TestCase):
    class Runner:
        def __init__(self):
            self.commands = []

        def __call__(self, command, **options):
            self.commands.append(([str(part) for part in command], options.get("cwd")))
            return subprocess.CompletedProcess(command, 0, stdout="", stderr="")

    def arguments(self, directory: Path, stage: str, **overrides) -> SimpleNamespace:
        return SimpleNamespace(stage=stage, engine=str(ROOT), build=str(directory / "build"), output=str(directory),
                               prefix=str(directory / "sdk"), compiler="/llvm/bin/clang++", **overrides)

    def test_consumer_build_uses_the_published_sdk_and_pinned_tools(self):
        with tempfile.TemporaryDirectory() as directory:
            runner = self.Runner()
            gpu_device_lane.command_build(self.arguments(Path(directory), "sdk-consumer"), runner)
            configure, build = (command for command, _ in runner.commands)
            self.assertIn(f"-DCMAKE_PREFIX_PATH={Path(directory) / 'sdk'}", configure)
            self.assertIn("-DCMAKE_CXX_COMPILER=/llvm/bin/clang++", configure)
            self.assertIn(str(ROOT / "tests/sdk_consumer/renderer"), configure)
            self.assertTrue(any(part.endswith("out/shader-tools/slang/bin/slangc") for part in configure))
            self.assertEqual(build[1:], ["--build", str((Path(directory) / "build").resolve())])
            record = json.loads((Path(directory) / "build-sdk-consumer.json").read_text())
            self.assertEqual(set(record), {"stage", "configure_seconds", "build_seconds"})

    def test_engine_build_initializes_configures_and_builds_only_the_listed_targets(self):
        with tempfile.TemporaryDirectory() as directory, unittest.mock.patch("shutil.which", return_value=None):
            runner = self.Runner()
            gpu_device_lane.command_build(self.arguments(Path(directory), "engine"), runner)
            initialize, configure, build = (command for command, _ in runner.commands)
            self.assertEqual(initialize[0], "./init.sh")
            for option in ("--with-tests", "--no-system-install", "--locked", "--preset-only"):
                self.assertIn(option, initialize)
            self.assertIn("--preset", configure)
            self.assertIn("-DLUDUS_BUILD_TESTS=ON", configure)
            engine = gpu_device_lane.find_stage(gpu_device_lane.load_config(ROOT / gpu_device_lane.CONFIG_PATH),
                                                "engine")
            self.assertEqual(build[build.index("--target") + 1:], engine["executables"])
            record = json.loads((Path(directory) / "build-engine.json").read_text())
            self.assertIn("initialize_seconds", record)


class Results(unittest.TestCase):
    def setUp(self):
        self.config = gpu_device_lane.load_config(ROOT / gpu_device_lane.CONFIG_PATH)
        self.results = {result["name"]: result
                        for result in gpu_device_lane.read_junit(FIXTURES / "ctest-junit.xml", self.config)}

    def test_separates_capability_skips_from_failures(self):
        status = {name: result["status"] for name, result in self.results.items()}
        self.assertEqual(status, {
            "ludus_sdk_masked_prepass": "passed",
            "ludus_sdk_ray_storage_lusl": "capability-skip",
            "ludus_sdk_hybrid_indirect_diffuse_consumer": "unexplained-skip",
            "ludus_sdk_composite_recipe": "failed",
            "ludus_sdk_environment": "failed",
            "installed_encoder": "failed",
        })
        self.assertEqual(self.results["ludus_sdk_ray_storage_lusl"]["capability"], "inline-ray-queries")
        self.assertTrue(self.results["ludus_sdk_composite_recipe"]["device_lost"])
        self.assertEqual(self.results["ludus_sdk_environment"]["message"], "Timeout")
        self.assertEqual(self.results["installed_encoder"]["message"], "Unable to find executable")

    def write_records(self, directory: Path, results: list[dict], *, matched: bool = True) -> None:
        gpu_device_lane.write_json(directory / "lane.json", LANE)
        gpu_device_lane.write_json(directory / "sdk.json", {"commit": NEWEST, "archive": "a.tar.gz",
                                                            "compiler_version": "23.1.5"})
        devices = gpu_device_lane.parse_vulkan_summary(VULKAN_SUMMARY)
        lane = LANE if matched else {**LANE, "pci_id": "1002:73bf"}
        gpu_device_lane.write_json(directory / "device.json", gpu_device_lane.build_identity(
            lane, devices, "7.0.0-44-generic", "Ubuntu 26.04 LTS", "gnome-shell", "VK_DRIVER_FILES=/i.json"))
        gpu_device_lane.write_json(directory / "build-sdk-consumer.json", {"configure_seconds": 20.0,
                                                                         "build_seconds": 400.0})
        gpu_device_lane.write_json(directory / "stage-sdk-consumer.json", {
            "stage": "sdk-consumer", "title": "Renderer SDK consumer", "wall_seconds": 90.0, "ctest_exit": 0,
            "excluded": [{"name": "ludus_light_transformer_render_tests", "issue": 2773, "reason": "device loss"}],
            "results": results})

    def test_report_passes_with_capability_skips_only(self):
        with tempfile.TemporaryDirectory() as directory:
            records = Path(directory)
            self.write_records(records, [self.results["ludus_sdk_masked_prepass"],
                                         self.results["ludus_sdk_ray_storage_lusl"]])
            report = gpu_device_lane.build_report(records, ["sdk-consumer"], "https://example.invalid/run")
            self.assertTrue(report["passed"], report["problems"])
            summary = gpu_device_lane.render_summary(report)
            self.assertIn("Intel(R) UHD Graphics 620 (WHL GT2)", summary)
            self.assertIn("`8086:3ea0`", summary)
            self.assertIn("### Capability skips", summary)
            self.assertNotIn("### Failures", summary)
            self.assertIn("/issues/2773)", summary)
            self.assertIn("| 420 s |", summary)

    def test_uniform_capability_tag_names_the_skip(self):
        testcase = ElementTree.fromstring(
            '<testcase name="ludus_sdk_ray_storage_slang" time="0.1" status="notrun">'
            '<skipped message="SKIP_RETURN_CODE=77"/><system-out>12:00:00.000 [Main] [INFO ] [RayStorage] '
            '[capability-unavailable:inline-ray-queries] Native ray queries unavailable on this adapter'
            '</system-out></testcase>')
        result = gpu_device_lane.classify(testcase, {"capability_skips": []})
        self.assertEqual((result["status"], result["capability"]), ("capability-skip", "inline-ray-queries"))

    def test_report_writes_ledger_rows_from_the_ctest_log(self):
        with tempfile.TemporaryDirectory() as directory:
            records = Path(directory)
            self.write_records(records, [self.results["ludus_sdk_masked_prepass"],
                                         self.results["ludus_sdk_ray_storage_lusl"]])
            (records / "ctest-sdk-consumer.log").write_text("\n".join([
                "Test project /build",
                "    Start 3: ludus_sdk_ray_storage_lusl",
                "3: [capability-unavailable:inline-ray-queries] Native ray queries unavailable on this adapter",
                "1/1 Test #3: ludus_sdk_ray_storage_lusl ...***Skipped   0.07 sec",
            ]), encoding="utf-8")
            report = gpu_device_lane.build_report(records, ["sdk-consumer"], "https://example.invalid/run")
            rows, problems = gpu_device_lane.build_ledger_rows(records, report, "2026-12-06")
            self.assertEqual(problems, [])
            self.assertEqual([(row.backend, row.capability, row.status, row.adapter, row.source, row.commit)
                              for row in rows],
                             [("Vulkan", "inline-ray-queries", "gap", "physical", "device-lane", NEWEST)])
            self.assertIn("Intel(R) UHD Graphics 620 (WHL GT2) (8086:3ea0)", rows[0].device)

    def test_device_lane_rejects_conflicting_or_retried_evidence(self):
        with tempfile.TemporaryDirectory() as directory:
            records = Path(directory)
            self.write_records(records, [self.results["ludus_sdk_masked_prepass"]])
            log = records / "ctest-sdk-consumer.log"
            arguments = SimpleNamespace(output=directory, stage=["sdk-consumer"], run_url="https://example.invalid/run")
            passed = "1/1 Test #1: ludus_rhi_ray_queries ...   Passed  0.01 sec\n"
            for prefix, status in (("Vulkan adapter: Intel(R) UHD Graphics 620 (WHL GT2)\n", "passed"),
                                   ("Vulkan adapter: llvmpipe\n", "inconsistent"),
                                   (passed.replace("Passed", "***Failed"), "failed")):
                with self.subTest(status=status), unittest.mock.patch("gpu_device_lane.write_github"), \
                        unittest.mock.patch("sys.stdout", new=io.StringIO()):
                    log.write_text(prefix + passed, encoding="utf-8")
                    self.assertEqual(gpu_device_lane.command_report(arguments), 0 if status == "passed" else 1)
                    result = json.loads((records / "report.json").read_text(encoding="utf-8"))
                    self.assertEqual(result["passed"], status == "passed")
                    self.assertEqual(result["ledger_rows"][0]["status"], status)
                    self.assertIn(f"| {status.capitalize()} |", (records / "ledger.md").read_text(encoding="utf-8"))

    def test_virtual_device_type_cannot_prove_physical_coverage(self):
        record = {"device": {"device_type": "PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU"}}
        self.assertEqual(gpu_device_lane.ledger_identity(record, "2026-12-06")["adapter"], "paravirtual")

    def test_report_fails_on_a_failure_a_missing_stage_or_another_adapter(self):
        with tempfile.TemporaryDirectory() as directory:
            records = Path(directory)
            self.write_records(records, list(self.results.values()))
            report = gpu_device_lane.build_report(records, ["sdk-consumer"], "")
            self.assertFalse(report["passed"])
            summary = gpu_device_lane.render_summary(report)
            self.assertIn("VK_ERROR_DEVICE_LOST", summary)
            self.assertIn("unexplained-skip", summary)
            self.write_records(records, [self.results["ludus_sdk_masked_prepass"]])
            report = gpu_device_lane.build_report(records, ["sdk-consumer", "engine"], "")
            self.assertEqual(report["problems"], ["stage engine did not complete; see its step log"])
            self.write_records(records, [self.results["ludus_sdk_masked_prepass"]], matched=False)
            report = gpu_device_lane.build_report(records, ["sdk-consumer"], "")
            self.assertFalse(report["passed"])
            self.assertIn("was not visible", report["problems"][0])


if __name__ == "__main__":
    unittest.main()
