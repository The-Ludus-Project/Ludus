#!/usr/bin/env python3
"""Tests for the GPU coverage ledger extraction (gpu_coverage.py).

The llvmpipe fixture is an unmodified excerpt of a hosted batch job log,
recorded before the uniform capability skip existed; the Metal fixture is a
ctest -V run of the RHI ray-query suite on an Apple M5.
"""

from __future__ import annotations

import contextlib
import io
import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import gpu_coverage

ROOT = Path(__file__).resolve().parents[2]
FIXTURES = Path(__file__).resolve().parent / "fixtures" / "gpu_coverage"
LEDGER = ROOT / "docs" / "development" / "gpu-coverage-ledger.md"
SOURCE_ROOTS = ("modules", "apps", "tests", "examples")
SOURCE_SUFFIXES = (".cpp", ".mm", ".hpp", ".h")
# Lower-case text a source must contain before the regular expressions below read it.
SOURCE_KEYWORDS = (b"capability-unavailable", b"ray quer", b"raytracing", b"ray pipelines", b"ray profile")
# A skip or log message that names an unavailable ray capability.
RAY_MESSAGE = re.compile(r"\b(?:SKIP|WARN|LUDUS_LOG_INFO)\((?:[^\"]*,\s*)?\"([^\"]*(?:ray quer|raytracing|ray pipelines|ray profile)[^\"]*)\"",
                         re.IGNORECASE)


def load_identity(name: str) -> dict[str, str]:
    return gpu_coverage.load_identity(FIXTURES / name)


def rows_for(log_text: str, identity: dict[str, str]) -> tuple[list[gpu_coverage.LedgerRow], list[str]]:
    capability_map = gpu_coverage.load_capabilities(gpu_coverage.DEFAULT_CAPABILITIES)
    coverage = gpu_coverage.build_coverage(gpu_coverage.read_log(log_text), capability_map, identity)
    return coverage.rows, coverage.unclassified_skips


class RecordedLogTests(unittest.TestCase):
    """The acceptance cases: a hosted llvmpipe log and a Metal log."""

    def test_llvmpipe_log_reports_a_vulkan_inline_ray_query_gap(self) -> None:
        text = (FIXTURES / "llvmpipe_ray_storage.log").read_text(encoding="utf-8")
        rows, unclassified = rows_for(text, load_identity("llvmpipe_device.json"))
        self.assertEqual([(row.backend, row.capability, row.status) for row in rows],
                         [("Vulkan", "inline-ray-queries", gpu_coverage.GAP)])
        self.assertEqual(rows[0].tests, ("ludus_sdk_ray_storage_lusl", "ludus_sdk_ray_storage_slang"))
        self.assertEqual(rows[0].adapter, "software")
        # This consumer skips silently, so it is not counted as evidence of any capability.
        self.assertEqual(unclassified, ["ludus_sdk_hybrid_indirect_diffuse_consumer"])

    def test_tagged_llvmpipe_log_reports_the_same_gap(self) -> None:
        text = (FIXTURES / "llvmpipe_ray_storage.log").read_text(encoding="utf-8")
        tagged = text.replace("Native ray queries unavailable on this adapter",
                              "[capability-unavailable:inline-ray-queries] Native ray queries unavailable on this adapter")
        self.assertNotEqual(tagged, text)
        rows, _ = rows_for(tagged, load_identity("llvmpipe_device.json"))
        self.assertEqual([(row.capability, row.status) for row in rows], [("inline-ray-queries", gpu_coverage.GAP)])

    def test_metal_log_reports_a_passed_inline_ray_query_pair(self) -> None:
        text = (FIXTURES / "metal_ray_queries.log").read_text(encoding="utf-8")
        rows, unclassified = rows_for(text, load_identity("metal_device.json"))
        self.assertEqual([(row.backend, row.capability, row.status) for row in rows],
                         [("Metal", "inline-ray-queries", gpu_coverage.PASSED)])
        self.assertEqual(rows[0].tests, ("ludus_rhi_ray_queries",))
        self.assertEqual(rows[0].adapter, "physical")
        self.assertEqual(unclassified, [])

    def test_command_line_writes_markdown_and_json(self) -> None:
        arguments = ["--log", str(FIXTURES / "llvmpipe_ray_storage.log"), "--device",
                     str(FIXTURES / "llvmpipe_device.json")]
        output = io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(io.StringIO()):
            status = gpu_coverage.main(arguments)
        self.assertEqual(status, 0)
        self.assertRegex(output.getvalue(), r"^\| Vulkan \| `inline-ray-queries` \| Gap \| software \| llvmpipe")
        output = io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(io.StringIO()):
            status = gpu_coverage.main(arguments + ["--format", "json"])
        self.assertEqual(status, 0)
        report = json.loads(output.getvalue())
        self.assertEqual(report["rows"][0]["status"], "gap")
        self.assertEqual(report["unclassified_skips"], ["ludus_sdk_hybrid_indirect_diffuse_consumer"])
        self.assertEqual(report["warnings"], [])


class LogParsingTests(unittest.TestCase):
    """Statuses, attribution and consistency rules on synthetic logs."""

    IDENTITY = {
        "backend": "Vulkan",
        "adapter": "physical",
        "device": "Intel(R) UHD Graphics 620 (KBL GT2)",
        "driver": "Mesa 26.0.8",
        "os": "Ubuntu 24.04",
        "source": "device-lane",
        "commit": "0123456789abcdef",
        "date": "2026-12-06",
        "evidence": "https://example.invalid/run",
    }

    def test_windows_lusl_dispatch_proves_compute_but_reflection_alone_does_not(self) -> None:
        identity = dict(self.IDENTITY, backend="D3D12", adapter="software", device="WARP",
                        driver="system", os="Windows", source="hosted-ci")
        compiler = "1/2 Test #1: ludus_shader_language_target_tests ...   Passed    1.00 sec"
        renderer = "2/2 Test #2: ludus_renderer_render_tests .........   Passed    1.00 sec"
        rows, _ = rows_for(compiler, identity)
        self.assertEqual(rows, [])
        rows, _ = rows_for(compiler + "\n" + renderer, identity)
        self.assertEqual([(row.backend, row.capability, row.status, row.adapter) for row in rows],
                         [("D3D12", "compute-storage", gpu_coverage.PASSED, "software")])

    def test_layered_terrain_attributes_raster_to_the_tested_adapter(self) -> None:
        log = "1/1 Test #1: ludus_renderer_terrain_layer_pixels ... Passed  2.00 sec"
        for identity in (load_identity("metal_device.json"), dict(self.IDENTITY, backend="D3D12", adapter="software",
                         device="WARP", driver="1.0.23", os="Windows", source="hosted-ci")):
            rows, _ = rows_for(log, identity)
            self.assertEqual([(row.backend, row.capability, row.status, row.adapter) for row in rows],
                             [(identity["backend"], "portable-raster", gpu_coverage.PASSED, identity["adapter"])])

    def test_catch2_skip_inside_a_passing_test_is_a_gap(self) -> None:
        log = "\n".join([
            "Test project /build",
            "    Start 4: ludus_rhi_ray_queries",
            "4: modules/graphics/rhi/tests/ray_tests.cpp:362: SKIPPED:",
            "4: explicitly with message:",
            "4:   [capability-unavailable:inline-ray-queries] Native ray queries unavailable",
            "1/1 Test #4: ludus_rhi_ray_queries ............   Passed    1.20 sec",
        ])
        rows, _ = rows_for(log, self.IDENTITY)
        self.assertEqual([(row.capability, row.status) for row in rows], [("inline-ray-queries", gpu_coverage.GAP)])

    def test_skinning_skip_preserves_palette_coverage(self) -> None:
        result = "1/1 Test #1: ludus_skinning_render_tests ... Passed  2.00 sec"
        rows, _ = rows_for(result, self.IDENTITY)
        self.assertEqual([(row.capability, row.status) for row in rows],
                         [("portable-raster", gpu_coverage.PASSED), ("vertex-storage-buffers", gpu_coverage.PASSED),
                          ("compute-skinning", gpu_coverage.PASSED)])
        log = "\n".join(["    Start 1: ludus_skinning_render_tests",
                          "1: [capability-unavailable:compute-skinning] Use Vulkan with four compute storage bindings",
                          result])
        rows, _ = rows_for(log, load_identity("metal_device.json"))
        self.assertEqual([(row.capability, row.status) for row in rows],
                         [("portable-raster", gpu_coverage.PASSED), ("vertex-storage-buffers", gpu_coverage.PASSED),
                          ("compute-skinning", gpu_coverage.GAP)])

    def test_finite_slab_skin_captures_prove_compute_storage(self) -> None:
        prefix = "ludus_renderer_reference: Reference skin "
        for case in ("spreads light across a shadow edge by the normalized diffusion profile on CPU and GPU",
                     "slab reflection and transmission compared with plane-parallel transport at 5 mm",
                     "slab matches plane-parallel transport at held-out albedos and 100 mm",
                     "preserves the half-space slab control",
                     "matches between CPU and GPU in a lit room at several depths"):
            with self.subTest(case=case):
                rows, _ = rows_for(f"1/1 Test #1: {prefix}{case} ...   Passed    1.00 sec", self.IDENTITY)
                self.assertEqual([(row.capability, row.status) for row in rows],
                                 [("compute-storage", gpu_coverage.PASSED)])

        # Without compute storage these cases still check the CPU oracle and pass. That proves no GPU pair.
        for case, warning in (("preserves the half-space slab control", "Only the CPU skin slab sweep is available"),
                              ("spreads light across a shadow edge by the normalized diffusion profile on CPU and GPU",
                               "Only the CPU skin shadow-edge profile is available")):
            with self.subTest(cpu_only=case):
                cpu_only = "\n".join([
                    f"    Start 1: {prefix}{case}",
                    f"1:   [capability-unavailable:compute-storage] {warning}",
                    f"1/1 Test #1: {prefix}{case} ...   Passed    1.00 sec",
                ])
                rows, _ = rows_for(cpu_only, self.IDENTITY)
                self.assertEqual([(row.capability, row.status) for row in rows],
                                 [("compute-storage", gpu_coverage.GAP)])

    def test_failed_mapped_test_fails_its_capability(self) -> None:
        log = "\n".join([
            "Test project /build",
            "    Start 2: ludus_sdk_ray_storage_lusl",
            "2/2 Test #2: ludus_sdk_ray_storage_lusl ...***Failed  Required regular expression not found  3.00 sec",
        ])
        rows, _ = rows_for(log, self.IDENTITY)
        self.assertEqual([(row.capability, row.status) for row in rows], [("inline-ray-queries", gpu_coverage.FAILED)])

    def test_proof_and_skip_on_one_device_is_inconsistent(self) -> None:
        log = "\n".join([
            "Test project /build",
            "    Start 1: ludus_rhi_ray_queries",
            "1/2 Test #1: ludus_rhi_ray_queries ....   Passed    1.00 sec",
            "    Start 2: ludus_sdk_ray_storage_slang",
            "2: [capability-unavailable:inline-ray-queries] Native ray queries unavailable on this adapter",
            "2/2 Test #2: ludus_sdk_ray_storage_slang ...***Skipped   0.10 sec",
        ])
        rows, _ = rows_for(log, self.IDENTITY)
        self.assertEqual([(row.status, row.tests) for row in rows],
                         [(gpu_coverage.INCONSISTENT, ("ludus_rhi_ray_queries", "ludus_sdk_ray_storage_slang"))])

    def test_unprefixed_output_belongs_to_the_running_test(self) -> None:
        log = "\n".join([
            "Test project /build",
            "    Start 7: ludus_ray_traversal_profiles",
            "12:00:00.000 [Main] [INFO ] [Traversal] [capability-unavailable:ray-motion] Triangle motion returned Unsupported",
            "1/1 Test #7: ludus_ray_traversal_profiles ...   Passed    2.00 sec",
        ])
        rows, _ = rows_for(log, self.IDENTITY)
        self.assertEqual([(row.capability, row.status) for row in rows],
                         [("procedural-intersections", gpu_coverage.PASSED), ("ray-motion", gpu_coverage.GAP)])

    def test_new_ctest_run_renumbers_tests(self) -> None:
        log = "\n".join([
            "Test project /build",
            "    Start 1: ludus_rhi_ray_queries",
            "1/1 Test #1: ludus_rhi_ray_queries ....   Passed    1.00 sec",
            "Test project /sdk",
            "    Start 1: ludus_other_test",
            "1: [capability-unavailable:timestamp-queries] Per-pass GPU timing is unavailable",
            "1/1 Test #1: ludus_other_test ....   Passed    1.00 sec",
        ])
        report = gpu_coverage.read_log(log)
        self.assertEqual(report.attempts[0].unavailable, set())
        self.assertEqual(report.attempts[1].unavailable, {"timestamp-queries"})

    def test_disabled_test_is_not_evidence(self) -> None:
        log = "\n".join([
            "Test project /build",
            "1/1 Test #1: ludus_rhi_ray_queries ....***Not Run (Disabled)   0.00 sec",
        ])
        rows, unclassified = rows_for(log, self.IDENTITY)
        self.assertEqual(rows, [])
        self.assertEqual(unclassified, [])

    def test_unknown_capability_is_rejected(self) -> None:
        log = "1: [capability-unavailable:warp-drive] Not built yet"
        with self.assertRaises(gpu_coverage.InputError):
            rows_for(log, self.IDENTITY)

    def test_adapter_named_in_the_log_must_match_the_identity(self) -> None:
        report = gpu_coverage.read_log("12:00:00.000 [Main] [INFO ] [RHI] Vulkan adapter: llvmpipe (LLVM 20.1.2, 256 bits)")
        self.assertEqual(len(gpu_coverage.check_adapters(report, self.IDENTITY)), 1)
        identity = dict(self.IDENTITY, adapter="software", device="llvmpipe (LLVM 20.1.2, 256 bits)")
        self.assertEqual(gpu_coverage.check_adapters(report, identity), [])

    def test_identity_requires_every_field_and_known_values(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "device.json"
            path.write_text(json.dumps(dict(self.IDENTITY, driver="")), encoding="utf-8")
            with self.assertRaises(gpu_coverage.InputError):
                gpu_coverage.load_identity(path)
            path.write_text(json.dumps(dict(self.IDENTITY, backend="OpenGL")), encoding="utf-8")
            with self.assertRaises(gpu_coverage.InputError):
                gpu_coverage.load_identity(path)
            path.write_text(json.dumps(dict(self.IDENTITY, adapter="emulated")), encoding="utf-8")
            with self.assertRaises(gpu_coverage.InputError):
                gpu_coverage.load_identity(path)
            path.write_text(json.dumps(self.IDENTITY), encoding="utf-8")
            self.assertEqual(gpu_coverage.load_identity(path)["backend"], "Vulkan")


class AttemptCommandTests(unittest.TestCase):
    """Exercise both public output formats on the same log and identity."""

    START = "Start 4: ludus_rhi_ray_queries\n"
    RESULT = "Test #4: ludus_rhi_ray_queries ...."
    PASS = START + "1/1 " + RESULT + "   Passed  0.01 sec\n"
    FAIL = START + RESULT + "***Failed  0.01 sec\n"
    TAG = "[capability-unavailable:inline-ray-queries]"
    SKIP = START + "4: " + TAG + "\n1/1 " + RESULT + "***Skipped  0.01 sec\n"

    def check_command(self, log, identity, expected, exit_code):
        with tempfile.TemporaryDirectory() as directory:
            device = Path(directory) / "device.json"
            device.write_text(json.dumps(identity), encoding="utf-8")
            path = Path(directory) / "ctest.log"
            path.write_text(log, encoding="utf-8")
            command = [sys.executable, gpu_coverage.__file__, "--log", str(path), "--device", str(device)]
            markdown, structured = [subprocess.run(command + ["--format", output], capture_output=True,
                                                    text=True, check=False) for output in ("markdown", "json")]
        for result in (markdown, structured):
            self.assertEqual(result.returncode, exit_code, result.stderr)
        report = json.loads(structured.stdout)
        self.assertEqual(bool(report["problems"]), exit_code == 1)
        self.assertEqual([row["status"] for row in report["rows"]], expected)
        cells = [line.split(" | ") for line in markdown.stdout.splitlines() if line.startswith("| ")]
        self.assertEqual([row[2].lower() for row in cells], expected)
        for row, fields in zip(report["rows"], cells):
            self.assertEqual(fields[3], identity["adapter"])
            for field in gpu_coverage.IDENTITY_FIELDS:
                self.assertEqual(row[field], identity[field])
            self.assertIn(identity["commit"][:9], fields[8])
            self.assertIn(identity["evidence"], fields[10])
        for problem in report["problems"]:
            self.assertIn(problem, markdown.stderr)
        return report, markdown.stderr

    def test_retry_order_and_truncation(self):
        for log, statuses, verdict in (
            (self.FAIL + self.PASS, ["Failed", "Passed"], "failed"),
            (self.PASS + self.FAIL, ["Passed", "Failed"], "failed"),
            (self.SKIP + self.PASS, ["Skipped", "Passed"], "inconsistent"),
            (self.PASS + self.SKIP, ["Passed", "Skipped"], "inconsistent"),
            (self.PASS * 2, ["Passed", "Passed"], "passed"),
            (self.PASS + self.START, ["Passed", "Incomplete"], "failed"),
            (self.START + self.PASS, ["Incomplete", "Passed"], "failed"),
            (self.START + "4: " + self.TAG, ["Incomplete"], "failed"),
            (self.PASS, ["Passed"], "passed"),
        ):
            with self.subTest(statuses=statuses):
                report, diagnostics = self.check_command(log, LogParsingTests.IDENTITY, [verdict],
                                                         0 if verdict == "passed" else 1)
                attempts = report["attempts"]
                self.assertEqual([test["status"] for test in attempts], statuses)
                self.assertEqual(len({test["line"] for test in attempts}), len(statuses))
                for test in attempts:
                    tagged = self.TAG in log and test["status"] in ("Skipped", "Incomplete")
                    self.assertEqual(test["unavailable"], ["inline-ray-queries"] if tagged else [])
                    self.assertIn(f"line {test['line']}, project 0, #4 {test['name']}: {test['status']}", diagnostics)

    def test_reused_names_and_numbers_in_parallel_projects(self):
        log = ("Test project /same\n" + self.START + "Start 7: ludus_rhi_ray_queries\n"
               "7: " + self.TAG + "\n1/2 Test #7: ludus_rhi_ray_queries ...***Skipped  0.02 sec\n"
               "2/2 " + self.RESULT + "   Passed  0.03 sec\nTest project /same\n" + self.PASS)
        report, _ = self.check_command(log, LogParsingTests.IDENTITY, ["inconsistent"], 1)
        self.assertEqual([(test["project"], test["number"], test["status"], test["unavailable"])
                          for test in report["attempts"]],
                         [(1, "4", "Passed", []), (1, "7", "Skipped", ["inline-ray-queries"]),
                          (2, "4", "Passed", [])])
        log = "Test project /first\n" + self.FAIL + "Test project /second\n" + self.PASS
        self.check_command(log, LogParsingTests.IDENTITY, ["failed"], 1)

    def test_fresh_log_isolates_a_rerun_without_rewriting_the_original(self):
        device = LogParsingTests.IDENTITY
        rerun = "Test project /rerun\nVulkan adapter: " + device["device"] + "\n" + self.PASS
        combined = "Test project /first\nVulkan adapter: llvmpipe\n" + self.PASS + rerun
        self.check_command(combined, device, ["inconsistent"], 1)
        self.check_command(rerun, device, ["passed"], 0)

    def test_untagged_skip_is_visible_but_neither_proves_nor_refutes_a_pass(self):
        log = self.SKIP.replace(self.TAG, "no fixture") + self.PASS
        report, _ = self.check_command(log, LogParsingTests.IDENTITY, ["passed"], 0)
        self.assertEqual(report["unclassified_skips"], ["ludus_rhi_ray_queries"])
        self.assertEqual([test["status"] for test in report["attempts"]], ["Skipped", "Passed"])

    def test_ambiguous_output_never_attaches_to_the_wrong_test(self):
        for prefix in ("", "9: "):
            with self.subTest(prefix=prefix):
                log = (self.START + "Start 7: unrelated\n" + prefix + self.TAG +
                       "\n1/2 Test #7: unrelated ...   Passed  0.02 sec\n2/2 " + self.RESULT + "   Passed  0.03 sec\n")
                report, _ = self.check_command(log, LogParsingTests.IDENTITY, ["inconsistent"], 1)
                self.assertEqual(report["unattributed"], ["inline-ray-queries"])
                self.assertEqual([test["unavailable"] for test in report["attempts"]], [[], []])

    def test_adapter_conflicts_and_isolation(self):
        metal = load_identity("metal_device.json")
        software = load_identity("llvmpipe_device.json")
        virtual = dict(metal, adapter="paravirtual", device="Apple Paravirtual device")
        for identity, adapter, conflict in (
            (metal, "Vulkan adapter: llvmpipe", True),
            (metal, "Vulkan adapter: Apple M5", True),
            (metal, "Metal adapter: Apple M", True),
            (metal, "Metal adapter: Apple M5\nMetal adapter: Apple M4", True),
            (metal, "Metal adapter: Apple M5", False),
            (dict(software, adapter="physical"), "Vulkan adapter: " + software["device"], True),
            (virtual, "Metal adapter: Apple Paravirtual device", False),
            (dict(virtual, adapter="physical"), "Metal adapter: Apple Paravirtual device", True),
        ):
            with self.subTest(identity=identity, adapter=adapter):
                report, _ = self.check_command(adapter + "\n" + self.PASS, identity,
                                               ["inconsistent" if conflict else "passed"], int(conflict))
                self.assertEqual(bool(report["warnings"]), conflict)
        self.check_command("Vulkan adapter: llvmpipe\n" + self.FAIL, metal, ["failed"], 1)
        self.check_command("Vulkan adapter: llvmpipe\n", metal, [], 1)

    def test_recorded_evidence_and_absent_adapter(self):
        for filename, device, verdict in (("metal_ray_queries.log", "metal_device.json", "passed"),
                                          ("llvmpipe_ray_storage.log", "llvmpipe_device.json", "gap")):
            identity = load_identity(device)
            report, diagnostics = self.check_command((FIXTURES / filename).read_text(encoding="utf-8"),
                                                     identity, [verdict], 0)
            self.assertEqual(report["warnings"], [])
            if verdict == "passed":
                self.assertEqual(report["adapters"], [])
                self.assertIn("no adapter line", diagnostics)
            else:
                self.assertEqual(report["adapters"], [[identity["backend"], identity["device"]]])


class SourceContractTests(unittest.TestCase):
    """Tests, the capability map and the ledger page agree on capability names."""

    sources: dict[Path, str] = {}

    @classmethod
    def setUpClass(cls) -> None:
        # Capability skips live in test sources. Decode and search with regular expressions only the
        # files that mention one, so the whole check stays near a second inside the tooling suite.
        for root in SOURCE_ROOTS:
            for path in (ROOT / root).rglob("*"):
                if path.suffix not in SOURCE_SUFFIXES or "tests" not in path.relative_to(ROOT).parts:
                    continue
                if path.is_file() == False:
                    continue
                data = path.read_bytes()
                lowered = data.lower()
                if any(keyword in lowered for keyword in SOURCE_KEYWORDS):
                    cls.sources[path] = data.decode("utf-8", errors="replace")

    def test_every_tag_in_the_sources_names_a_declared_capability(self) -> None:
        declared = set(gpu_coverage.load_capabilities(gpu_coverage.DEFAULT_CAPABILITIES).capabilities)
        found = {}
        for path, text in self.sources.items():
            for capability in gpu_coverage.CAPABILITY_TAG.findall(text):
                found.setdefault(capability, path)
        self.assertIn("inline-ray-queries", found)
        unknown = {capability: str(path.relative_to(ROOT)) for capability, path in found.items()
                   if capability not in declared}
        self.assertEqual(unknown, {})

    def test_ray_capability_skips_use_the_uniform_form(self) -> None:
        untagged = []
        checked = 0
        for path, text in self.sources.items():
            for match in RAY_MESSAGE.finditer(text):
                message = match.group(1)
                checked += 1
                # A build without the shader, not an adapter capability.
                if "This build has no" in message:
                    continue
                if gpu_coverage.CAPABILITY_TAG.match(message) is None:
                    line = text.count("\n", 0, match.start()) + 1
                    untagged.append(f"{path.relative_to(ROOT)}:{line}: {message}")
        # The ray-query suites in RHI, Renderer, the Editor and the SDK consumers.
        self.assertGreater(checked, 30)
        self.assertEqual(untagged, [])

    def test_ledger_lists_every_declared_capability(self) -> None:
        declared = gpu_coverage.load_capabilities(gpu_coverage.DEFAULT_CAPABILITIES).capabilities
        text = LEDGER.read_text(encoding="utf-8")
        section = text.split("## Capabilities", 1)[1].split("\n## ", 1)[0]
        listed = tuple(re.findall(r"^\| `([a-z0-9-]+)` \|", section, re.MULTILINE))
        self.assertEqual(listed, declared)

    def test_ledger_rows_use_declared_values(self) -> None:
        declared = set(gpu_coverage.load_capabilities(gpu_coverage.DEFAULT_CAPABILITIES).capabilities)
        text = LEDGER.read_text(encoding="utf-8")
        section = text.split("## Ledger", 1)[1].split("\n## ", 1)[0]
        rows = [line for line in section.splitlines() if line.startswith("| ") and "---" not in line][1:]
        self.assertGreater(len(rows), 0)
        statuses = {"Passed", "Gap", "Failed", "Inconsistent"}
        for row in rows:
            cells = [cell.strip() for cell in row.strip().removeprefix("| ").removesuffix("|").split(" | ")]
            self.assertEqual(len(cells), 12, row)
            self.assertIn(cells[0], gpu_coverage.BACKENDS, row)
            self.assertIn(cells[1].strip("`"), declared, row)
            self.assertIn(cells[2], statuses, row)
            self.assertIn(cells[3], gpu_coverage.ADAPTER_KINDS, row)
            if cells[2] == "Gap":
                self.assertRegex(cells[11], r"#\d+", f"a gap row links its follow-up issue: {row}")

    def test_physical_device_loss_evidence(self) -> None:
        text = LEDGER.read_text(encoding="utf-8")
        section = text.split("## Ledger", 1)[1].split("\n## ", 1)[0]
        rows = [line.strip("| ").split(" | ") for line in section.splitlines() if line.startswith("| ")]
        # The evidence column must link the physical result. A follow-up link alone cannot prove a pass.
        for capability in ("gpu-fault-diagnostics", "device-loss-recovery"):
            expected = ["Vulkan", f"`{capability}`", "Passed", "physical"]
            self.assertTrue(any(row[:4] == expected and "](" in row[10] for row in rows),
                            f"missing linked physical Vulkan evidence for {capability}")
        metal = [row for row in rows if row[:2] == ["Metal", "`gpu-fault-diagnostics`"]]
        self.assertTrue(any((row[2:4] == ["Passed", "physical"] and "](" in row[10]) or
                            (row[2:4] == ["Gap", "physical"] and "[#3193]" in row[11]) for row in metal),
                        "Metal needs physical fault evidence or its hardware follow-up")

    def test_gap_rows_cover_the_hardware_bound_issues(self) -> None:
        text = LEDGER.read_text(encoding="utf-8")
        section = text.split("## Ledger", 1)[1].split("\n## ", 1)[0]
        # Issues that wait only on hardware the project does not have.
        # #2997 holds the Vulkan ray-query run that #1385 closed without.
        for issue in (2997, 1273, 1301):
            self.assertRegex(section, rf"\| Gap \|.*\[#{issue}\]", f"no gap row links #{issue}")
        checked = text.split("## Issues checked against the rule", 1)[1]
        for issue in (1385, 1236, 1273, 1275, 1298):
            self.assertRegex(checked, re.compile(rf"^\| \[#{issue}\]", re.MULTILINE), f"#{issue} is not checked")


if __name__ == "__main__":
    unittest.main()
