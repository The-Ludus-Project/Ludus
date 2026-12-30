"""Regression coverage for complete-change routing and required CI results."""
from __future__ import annotations

import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import urllib.error
from unittest import mock

import batch_ci
import ci_scope
import pull_request_tests


class DocumentationScopeTests(unittest.TestCase):
    def test_documentation_and_its_tooling_can_skip_native_validation(self):
        paths = ["docs/development/api-reference.md", "docs/assets/wiki.css", "README.md"]
        self.assertTrue(ci_scope.documentation_only(paths))
        self.assertTrue(ci_scope.documentation_only(sorted(ci_scope.DOCUMENTATION_FILES)))

    def test_mixed_unknown_build_engine_and_policy_paths_require_native_validation(self):
        for path in (
            "modules/foundation/base/include/ludus/foundation/base/types.h",
            "apps/smoke/main.cpp", "CMakeLists.txt", "conan.lock",
            "config/tool_versions.json", "scripts/python/engine.py",
            ".github/workflows/ci.yml", ".github/workflows/project-sdk.yml",
            ".github/actions/change-scope/action.yml", "scripts/python/ci_scope.py",
            "scripts/python/test_ci_scope.py", "AGENTS.md", "unknown.md",
            "docs/../modules/engine.cpp", "/docs/page.md", "docs-other/page.md",
        ):
            with self.subTest(path=path):
                self.assertFalse(ci_scope.documentation_only(["docs/index.md", path]))
        self.assertFalse(ci_scope.documentation_only([]))

    def test_manual_missing_malformed_and_unavailable_comparisons_require_native_validation(self):
        for event_name, event in (
            ("workflow_dispatch", {}), ("schedule", {}), ("pull_request", {}),
            ("pull_request", {"pull_request": None}),
            ("pull_request", {"pull_request": {"base": {"sha": "0" * 40}, "head": {"sha": "a" * 40}}}),
            ("pull_request", {"pull_request": {"base": {"sha": "--help"}, "head": {"sha": "a" * 40}}}),
            # No workflow triggers on these events; they must not route around native validation.
            ("push", {"before": "a" * 40, "after": "b" * 40}),
            ("merge_group", {"merge_group": {"base_sha": "a" * 40, "head_sha": "b" * 40}}),
        ):
            with self.subTest(event_name=event_name, event=event):
                self.assertTrue(ci_scope.classify(event_name, event, Path.cwd())[0])
        with mock.patch("ci_scope.changed_paths", side_effect=subprocess.CalledProcessError(128, "git")):
            self.assertTrue(ci_scope.classify("pull_request", {}, Path.cwd())[0])


class ValidationTierTests(unittest.TestCase):
    @staticmethod
    def pull_request(base_ref, *labels):
        return {"pull_request": {"base": {"ref": base_ref}, "labels": [{"name": label} for label in labels]}}

    def test_only_develop_pull_requests_defer_compiled_jobs_and_labels_do_not_route(self):
        for labels in ((), ("editor",), ("ci:full",)):
            with self.subTest(labels=labels):
                self.assertEqual(ci_scope.validation_tier("pull_request", self.pull_request("develop", *labels)),
                                 ci_scope.INTEGRATION_TIER)
                for base_ref in ("main", "feature/rhi-vulkan"):
                    self.assertEqual(ci_scope.validation_tier("pull_request", self.pull_request(base_ref, *labels)),
                                     ci_scope.FULL_TIER)

    def test_unknown_events_run_the_full_tier(self):
        for event_name in ("merge_group", "push", ""):
            with self.subTest(event_name=event_name):
                self.assertEqual(ci_scope.validation_tier(event_name, {}), ci_scope.FULL_TIER)

    def test_only_standalone_scheduled_or_manual_runs_select_nightly(self):
        for event_name in ("schedule", "workflow_dispatch"):
            self.assertEqual(ci_scope.validation_tier(event_name, {}), ci_scope.NIGHTLY_TIER)
            self.assertEqual(ci_scope.validation_tier(event_name, {}, is_batch=True), ci_scope.FULL_TIER)

    def test_manual_full_qualification_matches_the_batch_without_weakening_other_events(self):
        event = {"inputs": {"validation_tier": "full"}}
        self.assertEqual(ci_scope.validation_tier("workflow_dispatch", event), ci_scope.FULL_TIER)
        self.assertEqual(ci_scope.validation_tier("workflow_dispatch", event, is_batch=True), ci_scope.FULL_TIER)
        self.assertEqual(ci_scope.validation_tier("schedule", event), ci_scope.NIGHTLY_TIER)
        event["pull_request"] = {"base": {"ref": "develop"}}
        self.assertEqual(ci_scope.validation_tier("pull_request", event), ci_scope.INTEGRATION_TIER)
        for inputs in (None, [], "full", {"validation_tier": "integration"}, {"validation_tier": True}):
            with self.subTest(inputs=inputs):
                self.assertEqual(ci_scope.validation_tier("workflow_dispatch", {"inputs": inputs}),
                                 ci_scope.NIGHTLY_TIER)

    def test_malformed_pull_request_metadata_runs_the_full_tier(self):
        for event in ({}, {"pull_request": None}, {"pull_request": {"base": None}},
                      {"pull_request": {"base": {"ref": None}}}):
            with self.subTest(event=event):
                self.assertEqual(ci_scope.validation_tier("pull_request", event), ci_scope.FULL_TIER)


class GitComparisonTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.git("init", "-b", "main")
        self.git("config", "user.name", "CI scope test")
        self.git("config", "user.email", "ci@example.invalid")
        self.write("docs/index.md", "Original docs")
        self.write("modules/engine.cpp", "Original engine")
        self.base = self.commit()

    def git(self, *args):
        return subprocess.run(["git", *args], cwd=self.root, check=True, capture_output=True, text=True).stdout.strip()

    def write(self, name, content):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")

    def commit(self):
        self.git("add", "--all")
        self.git("commit", "-m", "test change")
        return self.git("rev-parse", "HEAD")

    def pull_request(self, head, base=None, base_ref="develop"):
        return {"pull_request": {"base": {"sha": base or self.base, "ref": base_ref}, "head": {"sha": head}}}

    def test_camera_pilot_routes_header_only_and_unrelated_documentation_diffs(self):
        self.write("modules/graphics/renderer/include/ludus/graphics/renderer/render_graph.hpp", "camera")
        header = self.commit()
        self.write("docs/index.md", "Unrelated documentation")
        docs = self.commit()
        self.assertTrue(ci_scope.classify("pull_request", self.pull_request(header), self.root)[2])
        self.assertFalse(ci_scope.classify("pull_request", self.pull_request(docs, header), self.root)[2])

    def test_documentation_only_pr_is_exempt(self):
        self.write("docs/index.md", "Updated docs")
        head = self.commit()
        self.assertFalse(ci_scope.classify("pull_request", self.pull_request(head), self.root)[0])

    def test_latest_docs_commit_does_not_hide_earlier_engine_changes(self):
        self.write("modules/engine.cpp", "Changed engine")
        self.commit()
        self.write("docs/index.md", "Updated docs")
        head = self.commit()
        self.assertTrue(ci_scope.classify("pull_request", self.pull_request(head), self.root)[0])

    def test_pr_uses_merge_base_when_target_branch_advances(self):
        self.git("checkout", "-b", "docs-change")
        self.write("docs/index.md", "Updated docs")
        head = self.commit()
        self.git("checkout", "main")
        self.write("modules/engine.cpp", "Unrelated upstream change")
        base = self.commit()
        self.assertFalse(ci_scope.classify("pull_request", self.pull_request(head, base), self.root)[0])

    def test_engine_rename_into_documentation_is_not_exempt(self):
        self.git("mv", "modules/engine.cpp", "docs/engine.cpp")
        head = self.commit()
        paths = ci_scope.changed_paths("pull_request", self.pull_request(head), self.root)
        self.assertIn("modules/engine.cpp", paths)
        self.assertTrue(ci_scope.classify("pull_request", self.pull_request(head), self.root)[0])

    def test_documentation_deletions_and_unusual_names_remain_exempt(self):
        self.git("rm", "docs/index.md")
        self.write("docs/space and\nnewline.md", "New documentation")
        head = self.commit()
        paths = ci_scope.changed_paths("pull_request", self.pull_request(head), self.root)
        self.assertIn("docs/space and\nnewline.md", paths)
        self.assertIn("docs/index.md", paths)
        self.assertFalse(ci_scope.classify("pull_request", self.pull_request(head), self.root)[0])

    def test_complete_file_list_includes_engine_change_after_300_docs_files(self):
        for index in range(305):
            self.write(f"docs/page-{index:03}.md", "New docs")
        self.write("modules/engine.cpp", "Changed engine")
        head = self.commit()
        self.assertTrue(ci_scope.classify("pull_request", self.pull_request(head), self.root)[0])

    def test_objective_cxx_routing_counts_present_mm_sources_and_editor_ones(self):
        self.write("modules/platform/tests/cocoa_tests.mm", "Original Cocoa")
        self.write("apps/editor/src/crash_capture_macos.mm", "Original Editor")
        self.base = self.commit()
        self.assertEqual(ci_scope.classify_objcxx("pull_request", self.pull_request(self.commit_engine()), self.root),
                         (False, False))
        self.write("modules/platform/tests/cocoa_tests.mm", "Changed Cocoa")
        engine_only = self.commit()
        self.assertEqual(ci_scope.classify_objcxx("pull_request", self.pull_request(engine_only), self.root),
                         (True, False))
        self.write("apps/editor/src/crash_capture_macos.mm", "Changed Editor")
        editor = self.commit()
        self.assertEqual(ci_scope.classify_objcxx("pull_request", self.pull_request(editor), self.root), (True, True))
        # Deleting a source leaves nothing to analyze.
        self.git("rm", "-q", "modules/platform/tests/cocoa_tests.mm", "apps/editor/src/crash_capture_macos.mm")
        deleted = self.commit()
        self.assertEqual(ci_scope.classify_objcxx("pull_request", self.pull_request(deleted, editor), self.root),
                         (False, False))
        # Only pull requests route the job; an unavailable comparison runs it rather than skip it.
        self.assertEqual(ci_scope.classify_objcxx("workflow_dispatch", {}, self.root), (False, False))
        self.assertEqual(ci_scope.classify_objcxx("pull_request", self.pull_request(editor, "a" * 40), self.root),
                         (True, True))

    def commit_engine(self):
        self.write("modules/engine.cpp", "Changed engine only")
        return self.commit()

    def test_empty_diff_and_missing_history_require_native_validation(self):
        self.assertTrue(ci_scope.classify("pull_request", self.pull_request(self.base), self.root)[0])
        self.assertTrue(ci_scope.classify("pull_request", self.pull_request(self.base, "a" * 40), self.root)[0])

    def test_cli_outputs_github_routing_and_summary(self):
        self.write("docs/index.md", "Updated docs")
        head = self.commit()
        event = self.root / "event.json"
        output, summary = self.root / "output", self.root / "summary"
        cases = (
            ("pull_request", self.pull_request(head), "", "false", ci_scope.INTEGRATION_TIER),
            ("pull_request", self.pull_request(head, base_ref="main"), "", "false", ci_scope.FULL_TIER),
            ("workflow_dispatch", {}, "", "true", ci_scope.NIGHTLY_TIER),
            ("workflow_dispatch", {"inputs": {"validation_tier": "full"}}, "", "true", ci_scope.FULL_TIER),
            ("workflow_dispatch", {}, head, "true", ci_scope.FULL_TIER),
            ("schedule", {}, head, "true", ci_scope.FULL_TIER),
        )
        for event_name, payload, batch_sha, required, tier in cases:
            with self.subTest(event_name=event_name, batch_sha=batch_sha):
                event.write_text(json.dumps(payload), encoding="utf-8")
                output.unlink(missing_ok=True)
                summary.unlink(missing_ok=True)
                subprocess.run(
                    [sys.executable, ci_scope.__file__, "classify"], cwd=self.root, check=True, capture_output=True,
                    env={**os.environ, "GITHUB_EVENT_NAME": event_name, "GITHUB_EVENT_PATH": str(event),
                         "GITHUB_OUTPUT": str(output), "GITHUB_STEP_SUMMARY": str(summary),
                         # Model this invocation explicitly, even inside a batch runner.
                         "LUDUS_CI_BATCH_SHA": batch_sha},
                )
                self.assertEqual(output.read_text(),
                                 f"camera_pilot=false\nnative_required={required}\nvalidation_tier={tier}\n"
                                 "advisory_only=false\nobjcxx_changed=false\nobjcxx_editor=false\n")
                self.assertIn(f"Native validation required: {required}. Validation tier: {tier}.", summary.read_text())
        # An integration PR changing Objective-C++ selects the macOS job; a full-tier PR leaves it to the batch.
        self.write("modules/platform/src/window_cocoa.mm", "Changed Cocoa")
        head = self.commit()
        for base_ref, selected in (("develop", "true"), ("main", "false")):
            with self.subTest(base_ref=base_ref):
                event.write_text(json.dumps(self.pull_request(head, base_ref=base_ref)), encoding="utf-8")
                output.unlink(missing_ok=True)
                subprocess.run(
                    [sys.executable, ci_scope.__file__, "classify"], cwd=self.root, check=True, capture_output=True,
                    env={**os.environ, "GITHUB_EVENT_NAME": "pull_request", "GITHUB_EVENT_PATH": str(event),
                         "GITHUB_OUTPUT": str(output), "GITHUB_STEP_SUMMARY": str(summary), "LUDUS_CI_BATCH_SHA": ""},
                )
                self.assertIn(f"objcxx_changed={selected}\nobjcxx_editor=false\n", output.read_text())


class RequiredGateTests(unittest.TestCase):
    def test_workflow_gate_requires_every_classified_native_job(self):
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/ci.yml").read_text()
        gate = workflow.split("\n  linux:", 1)[1]
        dependencies = re.search(r"needs: \[([^\]]+)\]", gate)
        self.assertIsNotNone(dependencies)
        self.assertCountEqual([name.strip() for name in dependencies.group(1).split(",")],
                              ["changes", *ci_scope.NATIVE_JOBS, ci_scope.OBJCXX_JOB])
        # A missing workflow job must not silently remove validation while the
        # Python gate still expects it, including docs-only routing.
        jobs = set(re.findall(r"^  ([a-z][a-z0-9-]*):$", workflow, re.MULTILINE))
        self.assertTrue(set(ci_scope.NATIVE_JOBS) <= jobs)
        self.assertIn(ci_scope.OBJCXX_JOB, jobs)

    def test_objective_cxx_job_runs_only_for_integration_prs_that_change_mm_sources(self):
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/ci.yml").read_text()
        job = workflow.split(f"\n  {ci_scope.OBJCXX_JOB}:\n", 1)[1].split("\n  macos-analysis:\n", 1)[0]
        self.assertIn("    needs: changes\n", job)
        self.assertIn("    if: needs.changes.outputs.native_required == 'true' && needs.changes.outputs.validation_tier"
                      " == 'integration' && needs.changes.outputs.objcxx_changed == 'true'\n", job)
        self.assertIn("    runs-on: macos-15\n", job)
        self.assertIn("editor: ${{ needs.changes.outputs.objcxx_editor }}", job)
        self.assertIn("./scripts/check macos-clang-development --tidy-changed-objcxx --base", job)
        self.assertNotIn("actions/cache/save", job)
        for output in ("objcxx_changed", "objcxx_editor"):
            self.assertIn(f"      {output}: ${{{{ steps.scope.outputs.{output} }}}}\n", workflow)

    def test_main_workflow_without_the_objective_cxx_job_still_gates_the_batch(self):
        # Batch 44859003421 ran main's ci.yml, which predates the Objective-C++ job: every suite
        # passed, but the candidate's gate rejected the missing objcxx_changed output.
        for tier in (ci_scope.FULL_TIER, ci_scope.NIGHTLY_TIER):
            with self.subTest(tier=tier):
                results = self.results(True, tier)
                del results[ci_scope.OBJCXX_JOB]
                del results["changes"]["outputs"]["objcxx_changed"]
                self.assertEqual(ci_scope.gate_failures(results), [])
                results["macos-compile"]["result"] = "failure"
                self.assertIn("macos-compile: expected success", " ".join(ci_scope.gate_failures(results)))
                del results["macos-compile"]
                self.assertIn("inventory", " ".join(ci_scope.gate_failures(results)))

    def test_objective_cxx_job_is_required_exactly_when_selected(self):
        for tier in sorted(ci_scope.TIERS):
            for required in (True, False):
                for objcxx in ("true", "false"):
                    with self.subTest(tier=tier, required=required, objcxx=objcxx):
                        results = self.results(required, tier, objcxx=objcxx)
                        self.assertEqual(ci_scope.gate_failures(results), [])
                        expected = results[ci_scope.OBJCXX_JOB]["result"]
                        self.assertEqual(expected == "success",
                                         required and tier == ci_scope.INTEGRATION_TIER and objcxx == "true")
                        for status in ("success", "failure", "cancelled", "skipped"):
                            if status != expected:
                                results[ci_scope.OBJCXX_JOB]["result"] = status
                                self.assertIn(f"{ci_scope.OBJCXX_JOB}: expected {expected}",
                                              " ".join(ci_scope.gate_failures(results)))
        for value in (None, "", "True", "yes"):
            results = self.results(tier=ci_scope.INTEGRATION_TIER)
            results["changes"]["outputs"]["objcxx_changed"] = value
            self.assertTrue(ci_scope.gate_failures(results))
        results = self.results(tier=ci_scope.INTEGRATION_TIER)
        del results[ci_scope.OBJCXX_JOB]
        self.assertTrue(ci_scope.gate_failures(results))

    def test_native_builds_do_not_wait_for_source_policy(self):
        # A source-policy failure must not skip every compile in a batch: the
        # builds report their own results while the gate still requires the
        # source/tooling job to succeed before promotion.
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/ci.yml").read_text()
        dependencies = dict(re.findall(r"^  ([a-z][a-z0-9-]*):\n(?:    .*\n)*?    needs: (.*)$", workflow, re.MULTILINE))
        # Native acceptance runs beside the sanitizers; the nightly analyzer waits for
        # the sanitizer lane so at most two ARM runners are held, without depending on
        # formatting or inheriting the previous lane's success requirement.
        serial = {"macos-analysis": "[changes, macos-sanitizers]"}
        for name in ci_scope.NATIVE_JOBS:
            with self.subTest(job=name):
                self.assertEqual(dependencies.get(name),
                                 "[changes, sanitizer-build]" if name == "sanitizers" else serial.get(name, "changes"))
        conditions = dict(re.findall(r"^  ([a-z][a-z0-9-]*):\n(?:    .*\n)*?    if: (.*)$", workflow, re.MULTILINE))
        for name in serial:
            self.assertTrue(conditions[name].startswith("${{ !cancelled() && "), name)
        results = self.results(tier=ci_scope.FULL_TIER)
        results["formatting"]["result"] = "failure"
        self.assertIn("formatting: expected success, received failure.", ci_scope.gate_failures(results))

    def test_workflow_defers_exactly_the_integration_and_nightly_jobs(self):
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/ci.yml").read_text()
        self.assertNotIn("'pull-request'", workflow)
        conditions = dict(re.findall(r"^  ([a-z][a-z0-9-]*):\n(?:    .*\n)*?    if: (.*)$", workflow, re.MULTILINE))
        for name in ci_scope.NATIVE_JOBS:
            condition = conditions.get(name, "")
            self.assertEqual("validation_tier == 'nightly'" in condition, name in ci_scope.NIGHTLY_JOBS)
            self.assertEqual("validation_tier != 'integration'" in condition or "validation_tier == 'nightly'" in condition,
                             name in ci_scope.INTEGRATION_JOBS, name)

    def test_advisory_analyzers_run_nightly_and_required_inventory_runs_in_every_batch(self):
        root = Path(__file__).resolve().parents[2] / ".github/workflows"
        nightly = {
            "ci.yml": "if: needs.changes.outputs.validation_tier == 'nightly'",
            "webgpu-probe.yml": "if: inputs.batch_sha == '' && github.event_name != 'pull_request'",
        }
        for name, condition in nightly.items():
            jobs = re.findall(r"(?ms)^  ([a-z][a-z0-9-]*):\n(.*?)(?=^  [a-z][a-z0-9-]*:\n|\Z)",
                              root.joinpath(name).read_text().split("\njobs:\n", 1)[1])
            analyzer_steps = 0
            for job, body in jobs:
                header = body.split("\n    steps:", 1)[0]
                for step in re.findall(r"(?ms)^      - name: [^\n]*\n((?:        [^\n]*\n)+)", body):
                    if "--analyzer" not in step:
                        continue
                    analyzer_steps += 1
                    with self.subTest(workflow=name, job=job):
                        # The step itself or its whole job must be nightly-only.
                        self.assertTrue(condition in step or condition.replace("if: ", "") in header)
                        self.assertIn("continue-on-error: true", step)
            with self.subTest(workflow=name):
                self.assertTrue(analyzer_steps)
        self.assertRegex(root.joinpath("webgpu-probe.yml").read_text(), r"(?m)^  schedule:\n    - cron: '[^']+'$")
        workflow = root.joinpath("ci.yml").read_text()
        macos_compile = workflow.split("\n  macos-compile:\n", 1)[1].split("\n  macos-sanitizers:\n", 1)[0]
        # The macOS native job runs its check plan; a failed check fails the job.
        plan = (root.parent.parent / "scripts/ci/macos_native.py").read_text()
        self.assertEqual(plan.count("--inventory"), 1)
        self.assertIn("scripts/python/ci_checks.py scripts/ci/macos_native.py", macos_compile)
        self.assertNotIn("continue-on-error", macos_compile)
        self.assertNotIn("--inventory", workflow.split("\n  macos-analysis:\n", 1)[1].split("\n  formatting:\n", 1)[0])

    def test_analysis_builds_only_what_clang_tidy_reads(self):
        root = Path(__file__).resolve().parents[2] / ".github/workflows"
        job = root.joinpath("ci.yml").read_text().split("\n  analysis:\n", 1)[1].split("\n  editor:\n", 1)[0]
        # A full build here repeated the Editor job's compilation on every pull request.
        self.assertEqual(re.findall(r"\./scripts/build .*", job),
                         ["./scripts/build --generated-sources linux-clang-development"])
        self.assertNotIn("LUDUS_TIDY_SHARD", job)
        self.assertNotIn("matrix", job)
        for command in ("--tidy\n", '--tidy-changed --base "$CHANGED_LINES_BASE"\n', "--analyzer\n"):
            self.assertEqual(job.count("./scripts/check linux-clang-development " + command), 1)

    def test_builds_and_tidy_use_the_runner_core_counts(self):
        # Hosted runner CPUs for public repositories; a runner label not listed
        # here must be added with its core count before a job can use it.
        cores = {"ubuntu-24.04": "4", "macos-15": "3"}
        root = Path(__file__).resolve().parents[2] / ".github/workflows"
        workflow = root.joinpath("ci.yml").read_text()
        self.assertIn('\n  CMAKE_BUILD_PARALLEL_LEVEL: "4"\n', workflow.split("\njobs:\n", 1)[0])
        jobs = dict(re.findall(r"(?ms)^  ([a-z][a-z0-9-]*):\n(.*?)^    steps:", workflow.split("\njobs:\n", 1)[1]))
        for name, header in jobs.items():
            runner = re.search(r"(?m)^    runs-on: (\S+)$", header)
            if runner is None:
                continue
            level = re.search(r'(?m)^      CMAKE_BUILD_PARALLEL_LEVEL: "(\d+)"$', header)
            tidy = re.search(r'(?m)^      LUDUS_TIDY_JOBS: "(\d+)"$', header)
            with self.subTest(job=name, runner=runner.group(1)):
                self.assertIn(runner.group(1), cores)
                expected = cores[runner.group(1)]
                if name == "build-budget":
                    self.assertEqual(level.group(1), "2")
                elif expected == "4":
                    # The workflow default already matches Linux runners.
                    self.assertIsNone(level)
                else:
                    self.assertEqual(level.group(1) if level else None, expected)
                if tidy:
                    self.assertEqual(tidy.group(1), expected)
        for name in ("ci.yml", "webgpu-probe.yml"):
            with self.subTest(workflow=name):
                self.assertNotRegex(root.joinpath(name).read_text(), r"--parallel \d")

    def test_linux_sanitizer_suite_is_sharded_across_runners(self):
        # The serial sanitizer suite took 95-100 min of a 2 h job. Shards split it
        # across runners; each case still runs alone on its runner, so lavapipe
        # cold-shader deadlines keep the CPU they were calibrated against.
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/ci.yml").read_text()
        sanitizers = workflow.split("\n  sanitizers:\n", 1)[1].split("\n  scripting-qualification:\n", 1)[0]
        header = sanitizers.split("\n    steps:\n", 1)[0]
        shards = re.search(r"(?m)^        shard: \[([^\]]+)\]$", header)
        self.assertIsNotNone(shards, header)
        count = len(shards.group(1).split(", "))
        self.assertGreater(count, 1)
        self.assertEqual(shards.group(1).split(", "), [str(index) for index in range(1, count + 1)])
        self.assertIn("      fail-fast: false\n", header)
        self.assertIn("      SANITIZER_SHARD: ${{ matrix.shard }}\n", header)
        self.assertTrue(header.endswith("      SANITIZER_SHARDS: ${{ strategy.job-total }}"), header)
        # native-setup selects the Mesa correctness profile by GITHUB_JOB, the job ID
        # every shard shares.
        self.assertIn("Linux:sanitizers:linux-clang-asan-ubsan",
                      (Path(__file__).resolve().parents[2] / ".github/actions/native-setup/action.yml").read_text())

        steps = re.split(r"(?m)^      - ", sanitizers.split("\n    steps:\n", 1)[1])
        suite = [step for step in steps if step.startswith("name: Test with sanitizers\n")]
        self.assertEqual(len(suite), 1)
        command = " ".join(suite[0].split())
        self.assertIn("ctest --preset linux-clang-asan-ubsan", command)
        self.assertIn('--tests-from-file "$RUNNER_TEMP/sanitizer-shard-tests.txt"', command)
        self.assertNotIn("--parallel", command)
        self.assertNotIn("if:", suite[0])
        # ctest numbers the tests of the tree it runs in. Shard 1's probe steps
        # reconfigure that tree and register more tests, so a --tests-information
        # stride there ran 87 tests twice and skipped as many. Every shard selects
        # its names before any step that differs between shards could change the tree.
        self.assertNotIn("--tests-information", sanitizers)
        self.assertNotRegex(sanitizers, r"ctest[^\n]* -I ")
        selection = [index for index, step in enumerate(steps) if step.startswith("name: Select this shard's tests\n")]
        self.assertEqual(len(selection), 1)
        select = " ".join(steps[selection[0]].split())
        self.assertNotIn("if:", steps[selection[0]])
        self.assertIn("scripts/python/ctest_shard.py out/build/linux-clang-asan-ubsan", select)
        self.assertIn('--shard "$SANITIZER_SHARD" --shards "$SANITIZER_SHARDS"', select)
        self.assertIn('--output "$RUNNER_TEMP/sanitizer-shard-tests.txt"', select)
        self.assertLess(selection[0], steps.index(suite[0]))
        for step in steps[1 : selection[0]]:
            with self.subTest(before_selection=step.splitlines()[0]):
                condition = re.search(r"(?m)^        if: (.*)$", step)
                if condition is not None and "matrix.shard" in condition.group(1):
                    # Uploads read the tree; anything else could change the listing.
                    self.assertIn("uses: actions/upload-artifact@", step)
        first_shard_specific = next(
            index for index, step in enumerate(steps)
            if re.search(r"(?m)^        if: .*matrix\.shard", step) and "actions/upload-artifact@" not in step
        )
        self.assertLess(selection[0], first_shard_specific)
        # Required reload evidence comes from one fixed shard, never from the round-robin.
        self.assertIn("--exclude-regex '^ludus_game_host_reload_tests$'", select)
        reload = [step for step in steps if "LUDUS_RELOAD_METRICS" in step]
        self.assertEqual(len(reload), 1)
        self.assertIn("--tests-regex '^ludus_game_host_reload_tests$'", reload[0])
        self.assertIn("if: matrix.shard == 1\n", reload[0])
        # Artifact names are unique per workflow run, and one shard writes each cache.
        for step in steps:
            if "actions/upload-artifact@" in step or "actions/cache@" in step:
                with self.subTest(step=step.splitlines()[0]):
                    self.assertRegex(step, r"(?m)^        if: (always\(\) && )?matrix\.shard == 1$")
        for writer in ("conan-cache-writer", "compiler-cache-writer"):
            self.assertIn(f"          {writer}: ${{{{ matrix.shard == 1 && 'true' || 'false' }}}}\n", sanitizers)

    def test_nightly_and_batch_sanitizers_split_the_suite_with_one_list(self):
        root = Path(__file__).resolve().parents[2]
        workflow = (root / ".github/workflows/ci.yml").read_text()
        batch = workflow.split("\n  sanitizers:\n", 1)[1].split("\n  scripting-qualification:\n", 1)[0]
        nightly = workflow.split("\n  nightly-sanitizers:\n", 1)[1].split("\n  filesystem-fuzz:\n", 1)[0]
        plan = (root / "scripts/ci/nightly_sanitizers.py").read_text()
        # The batch leaves out exactly what the nightly job selects, from the same tree.
        self.assertEqual(batch.count("--suites-file config/nightly_sanitizer_suites.txt --suites exclude\n"), 1)
        self.assertEqual(plan.count("--suites-file config/nightly_sanitizer_suites.txt --suites only "), 1)
        self.assertIn("          preset: linux-clang-asan-ubsan\n          editor: 'true'\n", nightly)
        # A failure is a red night, not an advisory report.
        self.assertNotIn("continue-on-error", nightly)
        self.assertIn("nightly-sanitizers", ci_scope.ADVISORY_JOBS)
        shards = re.search(r"(?m)^        shard: \[([^\]]+)\]$", nightly).group(1).split(", ")
        self.assertEqual(shards, [str(index) for index in range(1, len(shards) + 1)])
        self.assertIn("      SANITIZER_SHARD: ${{ matrix.shard }}\n"
                      "      SANITIZER_SHARDS: ${{ strategy.job-total }}\n", nightly)
        # native-setup picks the software Vulkan driver and its correctness profile by job ID.
        action = (root / ".github/actions/native-setup/action.yml").read_text()
        self.assertIn("|Linux:nightly-sanitizers:linux-clang-asan-ubsan|", action)
        self.assertIn("(github.job == 'sanitizers' || github.job == 'nightly-sanitizers') && "
                      "inputs.preset == 'linux-clang-asan-ubsan'", action)

    def test_shared_sanitizer_build_is_manual_and_reuses_the_required_shard_steps(self):
        root = Path(__file__).resolve().parents[2]
        workflow = (root / ".github/workflows/ci.yml").read_text()
        build, shards = workflow.split("\n  sanitizer-build:\n", 1)[1].split("\n  sanitizers:\n", 1)
        shards = shards.split("\n  scripting-qualification:\n", 1)[0]
        self.assertIn("if: github.event_name == 'workflow_dispatch' && inputs.sanitizer_experiment == 'shared'", build)
        self.assertIn("run: ./scripts/build linux-clang-asan-ubsan", build)
        self.assertIn("id: bundle\n        shell: bash", build)
        self.assertIn("if-no-files-found: error", build)
        self.assertIn("needs.sanitizer-build.result == 'success'", shards)
        self.assertIn("name: ${{ needs.sanitizer-build.outputs.artifact }}", shards)
        self.assertIn("prerequisites-only: 'true'", shards)
        self.assertIn("git diff --exit-code", shards)
        self.assertIn("if: inputs.sanitizer_experiment != 'shared'\n"
                      "        run: ./scripts/build linux-clang-asan-ubsan", shards)
        self.assertNotIn("if:", shards.split("- name: Prove ASan detection", 1)[1].split("- name:", 1)[0])
        self.assertIn("sanitizers", ci_scope.NATIVE_JOBS)

    def test_full_validation_is_owned_by_the_batch_scheduler(self):
        root = Path(__file__).resolve().parents[2] / ".github/workflows"
        for path in root.glob("*.yml"):
            with self.subTest(workflow=path.name):
                # Promotion alone updates main; no merge queue or push validates it.
                workflow = path.read_text()
                triggers = workflow.split("\npermissions:", 1)[0]
                self.assertNotIn("merge_group", workflow)
                if path.name in {"develop-cache.yml", "develop-windows.yml", "batch-start.yml"}:
                    # Only the checks after a merge and the batch starter react to develop pushes.
                    self.assertIn("\n  push:\n    branches: [develop]\n", triggers)
                    self.assertNotRegex(triggers, r"(?m)^  (pull_request|pull_request_target|merge_group|workflow_call):")
                    continue
                self.assertNotRegex(triggers, r"(?m)^  (push|merge_group):")
        for name in ("ci.yml", "wiki.yml", "project-sdk.yml"):
            triggers = root.joinpath(name).read_text().split("\npermissions:", 1)[0]
            self.assertNotIn("labeled", triggers)
            self.assertIn("  workflow_call:", triggers)
        batch = root.joinpath("batch-ci.yml").read_text()
        self.assertIn("cron: '13,43 * * * *'", batch)
        self.assertIn("  cancel-in-progress: false", batch)

    def test_batch_admits_arm_workflows_without_hiding_failed_evidence(self):
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/batch-ci.yml").read_text()
        dependencies = dict(re.findall(r"^  ([a-z][a-z0-9-]*):\n(?:    .*\n)*?    needs: (.*)$",
                                       workflow, re.MULTILINE))
        conditions = dict(re.findall(r"^  ([a-z][a-z0-9-]*):\n(?:    .*\n)*?    if: (.*)$",
                                     workflow, re.MULTILINE))
        # Only native asks for ARM runners, at most three, so every suite starts at capture
        # and none waits for or hides another. Promotion requires every result.
        for name in ("native", "sdk", "browser", "windows", "recovery", "wiki", "wiki-macos-intel",
                     "threading-windows"):
            with self.subTest(workflow=name):
                self.assertEqual(dependencies[name], "snapshot")
                if name != "recovery":
                    self.assertEqual(conditions[name], "needs.snapshot.outputs.should_run == 'true'")
        self.assertEqual(dependencies["promote"],
                         "[snapshot, native, sdk, wiki, wiki-macos-intel, browser, "
                         "threading-windows, windows, recovery]")
        self.assertIn("needs.threading-windows.result == 'success'", workflow)
        self.assertRegex(workflow, r"(?m)^      batch_platform: windows$")
        threading = (Path(__file__).resolve().parents[2] / ".github/workflows/threading-platforms.yml").read_text()
        self.assertIn("  windows:\n    if: inputs.batch_platform != 'macos'\n", threading)
        self.assertIn("  macos-races:\n    if: inputs.batch_platform != 'windows'\n", threading)

    def test_integration_prs_check_sources_compile_and_analyze(self):
        event = {"pull_request": {"base": {"ref": "develop"}, "labels": [{"name": "ci:full"}]}}
        self.assertEqual(ci_scope.validation_tier("pull_request", event), ci_scope.INTEGRATION_TIER)
        self.assertCountEqual(ci_scope.PULL_REQUEST_JOBS, ("formatting", "analysis", "editor"))
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/ci.yml").read_text()
        conditions = dict(re.findall(r"^  ([a-z][a-z0-9-]*):\n(?:    .*\n)*?    if: (.*)$", workflow, re.MULTILINE))
        for name in ci_scope.NATIVE_JOBS:
            condition = conditions.get(name, "")
            self.assertEqual("validation_tier" in condition, name not in ci_scope.PULL_REQUEST_JOBS, name)
        results = self.results(tier=ci_scope.INTEGRATION_TIER)
        self.assertEqual(ci_scope.gate_failures(results), [])
        for name in ci_scope.INTEGRATION_JOBS:
            self.assertEqual(results[name]["result"], "skipped", name)
            results[name]["result"] = "success"
            self.assertTrue(ci_scope.gate_failures(results), name)
            results[name]["result"] = "skipped"
        # Source checks, the Editor compile and analysis are required before
        # accepting engine changes, so a build break cannot fail every later batch.
        for name in ci_scope.PULL_REQUEST_JOBS:
            for status in ("skipped", "failure", "cancelled"):
                with self.subTest(job=name, status=status):
                    results[name]["result"] = status
                    self.assertTrue(ci_scope.gate_failures(results))
            results[name]["result"] = "success"
        self.assertEqual(ci_scope.gate_failures(results), [])

    def test_integration_editor_runs_bounded_checks_without_cache_writes(self):
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/ci.yml").read_text()
        editor = workflow.split("\n  editor:\n", 1)[1].split("\n  # Debug runtime", 1)[0]
        self.assertIn("compiler-cache-writer: ${{ needs.changes.outputs.validation_tier == 'integration' "
                      "&& 'false' || 'true' }}", editor)
        self.assertIn("conan-cache-writer: 'false'", editor)
        guard = "        if: needs.changes.outputs.validation_tier != 'integration'\n"
        steps = re.findall(r"(?ms)^      - (?:name|uses): ([^\n]*)\n(.*?)(?=^      - |\Z)", editor)
        self.assertTrue(steps)
        compile_only = ("Configure the shader worker with verified authoring tools", "Check that each source compiles once",
                        "Build every default target with the Editor and shader worker",
                        "Analyze document interactions and regressions", "Report compiler cache",
                        # Reads the configured build graph and depfiles; runs no tests (ADR 0028 build boundary).
                        "Check the World Demo build boundary")
        # The one test step integration runs: quick generated-file comparisons on the built tree
        # (docs/development/continuous-integration.md#generated-sources).
        generated_sources = "Check checked-in generated sources"
        # And the quick unit and Editor tests, selected from the build that produced them
        # (docs/development/continuous-integration.md#quick-pull-request-tests).
        quick_tests = "Run quick unit and Editor tests"
        early_format = "Check LUSL formatting early (advisory)"
        camera_pilot = "Run advisory RenderGraph camera pilot"
        # Reads the batch suite's JUnit report even after a failure; never a test or a gate
        # (docs/development/continuous-integration.md#ctest-timeout-headroom).
        headroom = "Report CTest timeout headroom"
        # Only the batch saves the shader stages; see test_shader_stages_have_one_writer_and_every_compile_job_reads_them.
        bound_stages = "Bound the shader stages before they are saved"
        titles = [title for title, _ in steps]
        self.assertIn(quick_tests, titles)
        self.assertIn(camera_pilot, titles)
        self.assertLess(titles.index("Check that each source compiles once"), titles.index(early_format))
        self.assertLess(titles.index(early_format), titles.index("Build every default target with the Editor and shader worker"))
        for title, body in steps:
            with self.subTest(step=title):
                runs_tests = "ctest" in body or "ludus_editor_tests" in body or "upload-artifact" in title
                if title == early_format:
                    self.assertIn("if: needs.changes.outputs.validation_tier == 'integration'", body)
                    self.assertIn("continue-on-error: true", body)
                    build = "cmake --build --preset linux-clang-development --target luslc"
                    check = "tools/luslc/check_format.py --luslc out/build/linux-clang-development/tools/luslc/luslc"
                    self.assertLess(body.index(build), body.index(check))
                elif title == camera_pilot:
                    self.assertIn("validation_tier == 'integration' && needs.changes.outputs.camera_pilot == 'true'", body)
                    self.assertIn("continue-on-error: true", body)
                    self.assertIn("python3 scripts/python/camera_pilot.py", body)
                elif title == headroom:
                    self.assertIn("        if: always() && needs.changes.outputs.validation_tier != 'integration'\n", body)
                    self.assertIn("scripts/python/ctest_headroom.py", body)
                elif title == bound_stages:
                    self.assertIn(guard, body)
                    self.assertIn("ludus_tools.render_graph_stage_cache", body)
                elif title == generated_sources:
                    self.assertNotIn(guard, body)
                    self.assertIn("--label-regex '^generated-source$'", body)
                elif title == quick_tests:
                    self.assertNotIn(guard, body)
                    self.assertIn("scripts/python/pull_request_tests.py out/build/linux-clang-development", body)
                    self.assertIn("--output out/quick-tests.txt\n", body)
                    # CTest reads the list after changing into the build tree, so the path is absolute.
                    self.assertIn('--tests-from-file "$PWD/out/quick-tests.txt" --parallel "$CMAKE_BUILD_PARALLEL_LEVEL" ', body)
                    self.assertIn(f"--timeout {pull_request_tests.MAX_TIMEOUT_SECONDS} ", body)
                    self.assertIn("QT_QPA_PLATFORM: offscreen", body)
                    # The selection comes from this build, so a new test needs no list entry.
                    self.assertLess(body.index("pull_request_tests.py"), body.index("--tests-from-file"))
                elif title in compile_only or title.startswith(("actions/checkout", "./.github/actions/native-setup")):
                    self.assertNotIn(guard, body)
                else:
                    self.assertTrue(runs_tests, title)
                    self.assertIn(guard, body)
        self.assertEqual(ci_scope.gate_failures(self.results(False, ci_scope.INTEGRATION_TIER)), [])

    def test_pull_requests_leave_macos_tooling_jobs_to_the_batch(self):
        root = Path(__file__).resolve().parents[2] / ".github/workflows"
        wiki = root.joinpath("wiki.yml").read_text().split("\n  macos-documentation-tools:\n", 1)[1]
        self.assertIn("    if: github.event_name != 'pull_request' && (inputs.batch_sha == '' || inputs.batch_macos_tools_runner != '')\n",
                      wiki.split("\n    steps:", 1)[0])
        butler = root.joinpath("project-sdk.yml").read_text().split("\n  butler-install:\n", 1)[1]
        runners = re.search(r"runner: \$\{\{ fromJSON\(github.event_name == 'pull_request' && '(\[.*?\])' "
                            r"\|\| inputs.batch_sha && '(\[.*?\])' \|\| '(\[.*?\])'\) \}\}",
                            butler)
        self.assertIsNotNone(runners)
        self.assertEqual(json.loads(runners.group(1)), ["ubuntu-24.04"])
        # The batch's macOS native job installs butler on ARM.
        self.assertEqual(json.loads(runners.group(2)), ["ubuntu-24.04", "macos-15-intel"])
        self.assertEqual(json.loads(runners.group(3)),
                         ["ubuntu-24.04", "macos-15", "macos-15-intel"])

    def results(self, native_required=True, tier=ci_scope.FULL_TIER, objcxx="false"):
        def expected(name):
            deferred = ((tier == ci_scope.INTEGRATION_TIER and name in ci_scope.INTEGRATION_JOBS)
                        or (tier != ci_scope.NIGHTLY_TIER and name in ci_scope.NIGHTLY_JOBS))
            return "success" if native_required and not deferred else "skipped"
        selected = native_required and tier == ci_scope.INTEGRATION_TIER and objcxx == "true"
        return {
            "changes": {"result": "success", "outputs": {
                "native_required": "true" if native_required else "false", "validation_tier": tier,
                "objcxx_changed": objcxx}},
            **{name: {"result": expected(name)} for name in ci_scope.NATIVE_JOBS},
            ci_scope.OBJCXX_JOB: {"result": "success" if selected else "skipped"},
        }

    def test_all_native_successes_or_intentional_docs_skips_pass(self):
        self.assertEqual(ci_scope.gate_failures(self.results()), [])

    def test_scoped_evidence_runs_exactly_the_selected_native_job(self):
        results = self.results()
        for name in ci_scope.NATIVE_JOBS:
            if name not in ("sanitizers",):
                results[name]["result"] = "skipped"
        self.assertEqual(ci_scope.gate_failures(results, "sanitizers"), [])
        self.assertEqual(ci_scope.gate_failures(self.results(), ci_scope.ALL_EVIDENCE_JOBS), [])
        # Another native job that ran, or the selected job skipped, fails the scoped gate.
        extra = dict(results, formatting={"result": "success"})
        self.assertTrue(ci_scope.gate_failures(extra, "sanitizers"))
        missing = dict(results, sanitizers={"result": "skipped"})
        self.assertTrue(ci_scope.gate_failures(missing, "sanitizers"))
        self.assertIn("Unknown evidence job", ci_scope.gate_failures(results, "Ubuntu Clang")[0])
        # A job its tier defers proves nothing, even though every job was skipped.
        nightly_only = self.results()
        for name in ci_scope.NATIVE_JOBS:
            nightly_only[name]["result"] = "skipped"
        self.assertTrue(ci_scope.gate_failures(nightly_only, "macos-analysis"))
        self.assertEqual(ci_scope.gate_failures(self.results(False)), [])

    def test_failed_cancelled_or_skipped_native_jobs_fail_full_validation(self):
        for name in ci_scope.NATIVE_JOBS:
            statuses = (("failure", "cancelled", "success")
                        if name in ci_scope.NIGHTLY_JOBS
                        else ("failure", "cancelled", "skipped"))
            for status in statuses:
                with self.subTest(name=name, status=status):
                    results = self.results()
                    results[name]["result"] = status
                    self.assertTrue(ci_scope.gate_failures(results))

    def test_nightly_requires_every_native_job(self):
        results = self.results(tier=ci_scope.NIGHTLY_TIER)
        self.assertEqual(ci_scope.gate_failures(results), [])
        for name in ci_scope.NATIVE_JOBS:
            results[name]["result"] = "skipped"
            self.assertTrue(ci_scope.gate_failures(results), name)
            results[name]["result"] = "success"

    def test_missing_invalid_or_retired_tier_cannot_skip_batch_jobs(self):
        for tier in (None, "", "Full", "fast", "pull-request"):
            with self.subTest(tier=tier):
                results = self.results(tier=ci_scope.INTEGRATION_TIER)
                results["changes"]["outputs"]["validation_tier"] = tier
                self.assertTrue(ci_scope.gate_failures(results))

    def test_docs_exemption_does_not_hide_failed_cancelled_or_executed_jobs(self):
        for status in ("failure", "cancelled", "success"):
            results = self.results(False)
            results["formatting"]["result"] = status
            self.assertTrue(ci_scope.gate_failures(results))

    def test_failed_or_missing_classifier_cannot_bypass_required_check(self):
        for status in ("failure", "cancelled", "skipped", None):
            results = self.results(False)
            results["changes"]["result"] = status
            self.assertTrue(ci_scope.gate_failures(results))
        results = self.results(False)
        del results["changes"]
        self.assertTrue(ci_scope.gate_failures(results))
        for output in (None, "", "False", "invalid"):
            results = self.results(False)
            results["changes"]["outputs"]["native_required"] = output
            self.assertTrue(ci_scope.gate_failures(results))

    def test_batch_editor_retains_all_deferred_authoring_coverage(self):
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/ci.yml").read_text()
        editor = workflow.split("\n  editor:\n", 1)[1].split("\n  # Debug runtime", 1)[0]
        self.assertIn("-DLUDUS_EDITOR_RENDER_PREVIEW=ON", editor)
        self.assertIn("-DLUDUS_BUILD_SHADER_WORKER=ON", editor)
        # A target-limited Editor build misses worker/client/protocol targets.
        build = next(line.strip() for line in editor.splitlines() if line.strip().startswith("run:")
                     and "cmake --build" in line)
        self.assertEqual(build, "run: out/host-tools/venv/bin/cmake --build --preset linux-clang-development")
        # Generated-source checks also carry unit; their own step runs them, so the batch skips them here.
        self.assertIn("--label-regex '^(unit|editor)$' --label-exclude '^generated-source$' "
                      '--exclude-from-file "$PWD/out/quick-tests.txt" --no-tests=error', editor)
        self.assertIn("--tests-regex '^ludus_target_detection$' --output-on-failure --no-tests=error", editor)
        self.assertEqual(editor.count("--label-regex '^(unit|editor)$'"), 1, 'Tests carrying both labels must run once.')
        # The quick tests every pull request runs are excluded here, so the batch runs each once.
        batch_run = next(line for line in editor.splitlines() if "--label-regex '^(unit|editor)$'" in line)
        self.assertIn('--exclude-from-file "$PWD/out/quick-tests.txt"', batch_run)
        self.assertEqual(editor.count('--tests-from-file "$PWD/out/quick-tests.txt"'), 1)
        self.assertEqual(editor.count('--label-regex'), 2, 'Only the generated-source step adds a label run.')
        self.assertIn('QT_QPA_PLATFORM: offscreen', editor)
        self.assertIn("'[.script-journey]'", editor)

    def test_batch_identity_overrides_pr_routing_and_requires_compiled_jobs(self):
        event = {"pull_request": {"base": {"ref": "develop"}, "labels": []}}
        tier = ci_scope.validation_tier("pull_request", event, is_batch=True)
        self.assertEqual(tier, ci_scope.FULL_TIER)
        results = self.results(tier=tier)
        for name in ci_scope.INTEGRATION_JOBS:
            if name in ci_scope.NIGHTLY_JOBS:
                continue
            with self.subTest(job=name):
                results[name]["result"] = "skipped"
                self.assertTrue(ci_scope.gate_failures(results))
                results[name]["result"] = "success"
        self.assertEqual(ci_scope.gate_failures(results), [])

    def test_missing_or_unexpected_native_jobs_fail(self):
        results = self.results()
        del results["sanitizers"]
        self.assertTrue(ci_scope.gate_failures(results))
        results = self.results(False)
        results["unknown"] = {"result": "skipped"}
        self.assertTrue(ci_scope.gate_failures(results))
        # The retired PR-only compile is no longer an accepted job.
        results = self.results()
        results["integration-compile"] = {"result": "skipped"}
        self.assertTrue(ci_scope.gate_failures(results))



class CancelledRunTests(unittest.TestCase):
    """A superseded duplicate must not block a PR; an unreplaced cancellation still fails."""

    SHA = "b062a93c" + "0" * 32
    CURRENT = {"id": 487, "workflow_id": 7, "event": "pull_request", "head_sha": SHA, "conclusion": None}

    def cancelled_results(self):
        results = RequiredGateTests().results(tier=ci_scope.INTEGRATION_TIER)
        results["changes"] = {"result": "cancelled", "outputs": {}}
        for name in ci_scope.NATIVE_JOBS:
            results[name]["result"] = "cancelled"
        return results

    def test_only_a_newer_uncancelled_run_of_the_same_commit_supersedes(self):
        newer = dict(self.CURRENT, id=825, conclusion="success")
        running = dict(self.CURRENT, id=826, conclusion=None)
        self.assertEqual(ci_scope.superseding_run(self.CURRENT, [newer]), newer)
        self.assertEqual(ci_scope.superseding_run(self.CURRENT, [running]), running)
        for other in (dict(newer, id=400), dict(newer, id=487), dict(newer, conclusion="cancelled"),
                      dict(newer, head_sha="1" * 40), dict(newer, workflow_id=8), dict(newer, event="merge_group"),
                      dict(newer, id="825"), "825", None):
            with self.subTest(run=other):
                self.assertIsNone(ci_scope.superseding_run(self.CURRENT, [other]))
        self.assertIsNone(ci_scope.superseding_run(self.CURRENT, []))

    def test_superseded_cancelled_run_passes_and_names_the_owning_run(self):
        with mock.patch.object(ci_scope, "find_superseding_run", return_value={"id": 825}), \
                mock.patch("sys.stdout") as stdout:
            self.assertEqual(ci_scope.run_gate(self.cancelled_results()), 0)
        self.assertIn("superseded by run 825", "".join(call.args[0] for call in stdout.write.call_args_list))

    def test_unreplaced_cancellation_still_fails(self):
        with mock.patch.object(ci_scope, "find_superseding_run", return_value=None), \
                mock.patch("sys.stderr") as stderr:
            self.assertEqual(ci_scope.run_gate(self.cancelled_results()), 1)
        output = "".join(call.args[0] for call in stderr.write.call_args_list)
        self.assertIn("Change classification did not succeed.", output)
        self.assertIn("no newer run of this workflow covers this commit", output)

    def test_genuine_failures_never_consult_replacement_runs(self):
        failed_classifier = RequiredGateTests().results(False)
        failed_classifier["changes"]["result"] = "failure"
        failed_job = RequiredGateTests().results()
        failed_job["formatting"]["result"] = "failure"
        unexpected_skip = RequiredGateTests().results()
        unexpected_skip["development"]["result"] = "skipped"
        for results in (failed_classifier, failed_job, unexpected_skip):
            with self.subTest(results=results), \
                    mock.patch.object(ci_scope, "find_superseding_run", return_value={"id": 825}) as lookup, \
                    mock.patch("sys.stderr"):
                self.assertEqual(ci_scope.run_gate(results), 1)
                lookup.assert_not_called()

    def test_successful_gate_never_queries_github(self):
        with mock.patch.object(ci_scope, "find_superseding_run") as lookup, mock.patch("sys.stdout"):
            self.assertEqual(ci_scope.run_gate(RequiredGateTests().results()), 0)
        lookup.assert_not_called()

    def test_lookup_is_limited_to_pull_requests_and_fails_closed(self):
        environment = {"GITHUB_EVENT_NAME": "pull_request", "GITHUB_RUN_ID": "487",
                       "GITHUB_REPOSITORY": "The-Ludus-Project/Ludus", "GITHUB_TOKEN": "token"}
        listing = {"workflow_runs": [dict(self.CURRENT, id=825, conclusion="success"), self.CURRENT]}

        def read(path):
            return dict(self.CURRENT) if path == "actions/runs/487" else listing

        with mock.patch.dict(os.environ, environment, clear=True), \
                mock.patch.object(ci_scope, "read_github", side_effect=read) as reader:
            self.assertEqual(ci_scope.find_superseding_run()["id"], 825)
            self.assertIn(f"head_sha={self.SHA}&event=pull_request", reader.call_args_list[1].args[0])
        for overrides in ({"GITHUB_EVENT_NAME": "merge_group"}, {"GITHUB_EVENT_NAME": "schedule"},
                          {"LUDUS_CI_BATCH_SHA": self.SHA}, {"GITHUB_RUN_ID": "not-a-run"}):
            with self.subTest(overrides=overrides), mock.patch.dict(os.environ, {**environment, **overrides}, clear=True), \
                    mock.patch.object(ci_scope, "read_github", side_effect=read):
                self.assertIsNone(ci_scope.find_superseding_run())
        for current in (dict(self.CURRENT, event="merge_group"), dict(self.CURRENT, head_sha="main"),
                        dict(self.CURRENT, workflow_id=None)):
            with self.subTest(current=current), mock.patch.dict(os.environ, environment, clear=True), \
                    mock.patch.object(ci_scope, "read_github", side_effect=[current, listing]):
                self.assertIsNone(ci_scope.find_superseding_run())
        for error in (urllib.error.URLError("offline"), ValueError("bounded"), KeyError("GITHUB_TOKEN")):
            with self.subTest(error=error), mock.patch.dict(os.environ, environment, clear=True), \
                    mock.patch.object(ci_scope, "read_github", side_effect=error):
                self.assertIsNone(ci_scope.find_superseding_run())

    def test_gate_job_can_read_runs_and_receives_a_token(self):
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/ci.yml").read_text()
        gate = workflow.split("\n  linux:\n", 1)[1]
        header = gate.split("\n    steps:", 1)[0]
        self.assertIn("    if: always() && (!inputs.batch_sha || !cancelled()) && (github.event_name != 'workflow_dispatch' || (inputs.mcmc_vulkan_parity_only != true && inputs.sanitizer_experiment != 'rebuild' && inputs.sanitizer_experiment != 'shared'))\n", header)
        self.assertIn("    permissions:\n      contents: read\n      actions: read", header)
        self.assertIn("          GITHUB_TOKEN: ${{ github.token }}\n        run: python3 scripts/python/ci_scope.py gate",
                      gate)

    def test_focused_vulkan_mode_is_manual_and_cannot_replace_pull_request_or_batch_checks(self):
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/ci.yml").read_text()
        changes = workflow.split("\n  changes:\n", 1)[1].split("\n  mcmc-vulkan-parity:\n", 1)[0]
        self.assertIn("if: github.event_name != 'workflow_dispatch' || (inputs.mcmc_vulkan_parity_only != true", changes)
        focused = workflow.split("\n  mcmc-vulkan-parity:\n", 1)[1].split("\n  macos-compile:\n", 1)[0]
        self.assertIn("if: github.event_name == 'workflow_dispatch' && inputs.mcmc_vulkan_parity_only == true", focused)
        self.assertIn("ref: ${{ inputs.batch_sha || github.sha }}", focused)
        # The shared installer bounds and retries each download (test_ci.BoundedAptInstallTests).
        self.assertIn("bash .github/actions/apt-install/apt-install.sh libvulkan1", focused)
        self.assertIn("VK_INSTANCE_LAYERS: VK_LAYER_KHRONOS_validation", focused)
        self.assertIn("set -euo pipefail", focused)
        self.assertIn("--target ludus_metropolis_tests ludus_renderer_render_tests ludus_metropolis_graph_tests", focused)
        self.assertIn("assert 'skipped' not in text.lower()", focused)
        self.assertIn("'VUID-' not in text", focused)
        gate = workflow.split("\n  linux:\n", 1)[1].split("\n    steps:", 1)[0]
        self.assertIn("&& 'Focused Vulkan dispatch (not integration)' || inputs.evidence_job", gate)
        self.assertIn("|| 'Ubuntu Clang' }}", gate)

    def test_each_pull_request_has_one_run_per_workflow_and_a_push_supersedes_it(self):
        root = Path(__file__).resolve().parents[2] / ".github/workflows"
        for name, prefix in (("ci.yml", "ci"), ("wiki.yml", "wiki"), ("project-sdk.yml", "project-sdk")):
            workflow = root.joinpath(name).read_text()
            with self.subTest(workflow=name):
                self.assertIn("  pull_request:\n    types: [opened, synchronize, reopened]\n", workflow)
                self.assertIn(f"\nconcurrency:\n  group: {prefix}-${{{{ inputs.batch_sha || github.ref }}}}", workflow)
                self.assertNotIn("head.sha", workflow.split("\nconcurrency:\n", 1)[1].split("\n\n", 1)[0])
                self.assertIn("\n  cancel-in-progress: ${{ github.event_name == 'pull_request' }}\n", workflow)


class RepeatedNightlyTests(unittest.TestCase):
    """A night skips native jobs only when the same main commit already passed a nightly run."""

    ROOT = Path(__file__).resolve().parents[2]
    SHA = "4baf83ad" + "0" * 32
    CURRENT = {"id": 900, "workflow_id": 7, "event": "schedule", "head_sha": SHA, "conclusion": None}
    PASSED = dict(CURRENT, id=800, conclusion="success")
    ENVIRONMENT = {"GITHUB_EVENT_NAME": "schedule", "GITHUB_RUN_ID": "900",
                   "GITHUB_REPOSITORY": "The-Ludus-Project/Ludus", "GITHUB_TOKEN": "token"}

    def classify(self, runs, **overrides):
        """Run the classify command and return its outputs, printed text and GitHub reads."""
        def read(path):
            if isinstance(runs, Exception):
                raise runs
            if runs is None:
                return self.read(path)
            return dict(self.CURRENT) if path == "actions/runs/900" else {"workflow_runs": runs}

        with tempfile.TemporaryDirectory() as directory:
            event, output = Path(directory, "event.json"), Path(directory, "output")
            event.write_text("{}", encoding="utf-8")
            environment = {**self.ENVIRONMENT, "GITHUB_EVENT_PATH": str(event), "GITHUB_OUTPUT": str(output),
                           **overrides}
            with mock.patch.dict(os.environ, environment, clear=True), \
                    mock.patch.object(sys, "argv", ["ci_scope.py", "classify"]), \
                    mock.patch.object(ci_scope, "read_github", side_effect=read) as reader, \
                    mock.patch("sys.stdout") as stdout:
                self.assertEqual(ci_scope.main(), 0)
            text = "".join(call.args[0] for call in stdout.write.call_args_list)
            return dict(line.split("=", 1) for line in output.read_text().splitlines()), text, reader

    def test_a_commit_that_passed_a_night_skips_native_jobs_and_names_that_run(self):
        outputs, text, reader = self.classify([self.CURRENT, self.PASSED])
        self.assertEqual(outputs["native_required"], "false")
        self.assertEqual(outputs["validation_tier"], ci_scope.NIGHTLY_TIER)
        self.assertIn("::notice title=Nightly validation skipped::Nightly run 800 already passed", text)
        self.assertIn(f"head_sha={self.SHA}&event=schedule", reader.call_args_list[1].args[0])
        # The final gate accepts the skipped jobs, and rejects one that ran anyway.
        results = RequiredGateTests().results(False, ci_scope.NIGHTLY_TIER)
        self.assertEqual(ci_scope.gate_failures(results), [])
        results["editor"]["result"] = "success"
        self.assertTrue(ci_scope.gate_failures(results))

    def test_a_commit_without_an_earlier_passing_night_runs_everything(self):
        for other in (dict(self.PASSED, conclusion="failure"), dict(self.PASSED, conclusion="cancelled"),
                      dict(self.PASSED, conclusion=None), dict(self.PASSED, head_sha="1" * 40),
                      dict(self.PASSED, workflow_id=8), dict(self.PASSED, event="workflow_dispatch"),
                      # A re-run of the passing night itself must run, not find itself.
                      dict(self.PASSED, id=900), dict(self.PASSED, id=901), dict(self.PASSED, id="800"), None):
            with self.subTest(run=other):
                outputs, text, _ = self.classify([other])
                self.assertEqual(outputs["native_required"], "true")
                self.assertNotIn("::notice", text)
        self.assertEqual(self.classify([])[0]["native_required"], "true")

    def test_unavailable_run_metadata_runs_everything(self):
        for error in (urllib.error.URLError("offline"), ValueError("bounded"), KeyError("GITHUB_TOKEN")):
            with self.subTest(error=error):
                self.assertEqual(self.classify(error)[0]["native_required"], "true")

    def classify_validated(self, status=None, run=None, runs=(), **overrides):
        """Classify a night on a commit whose combined status and linked run GitHub reports."""
        status = {"context": batch_ci.VALIDATION_STATUS, "state": "success",
                  "target_url": "https://github.com/The-Ludus-Project/Ludus/actions/runs/700", **(status or {})}
        run = {"path": ".github/workflows/batch-ci.yml", "head_branch": "main", **(run or {})}

        def read(path):
            if path == f"commits/{self.SHA}/status?per_page=100":
                return {"statuses": [{"context": "other", "state": "success"}, status]}
            return {"actions/runs/900": dict(self.CURRENT), "actions/runs/700": run}.get(
                path, {"workflow_runs": list(runs)})

        with mock.patch.object(self, "read", read, create=True):
            return self.classify(None, GITHUB_SHA=self.SHA, **overrides)

    def test_a_commit_a_batch_validated_runs_only_the_jobs_batches_leave_out(self):
        outputs, text, _ = self.classify_validated()
        self.assertEqual((outputs["native_required"], outputs["advisory_only"]), ("false", "true"))
        self.assertEqual(outputs["validation_tier"], ci_scope.NIGHTLY_TIER)
        self.assertIn("Batch 700 already validated this commit", text)
        results = RequiredGateTests().results(False, ci_scope.NIGHTLY_TIER)
        results["changes"]["outputs"]["advisory_only"] = "true"
        # Skipping the analysis too would leave the night with nothing to report.
        self.assertTrue(ci_scope.gate_failures(results))
        for name in ci_scope.ADVISORY_JOBS:
            results[name]["result"] = "success"
        self.assertEqual(ci_scope.gate_failures(results), [])
        for name, result in (("analysis", "failure"), ("macos-analysis", "cancelled"),
                             ("nightly-sanitizers", "skipped"), ("nightly-sanitizers", "failure"), ("editor", "success")):
            with self.subTest(job=name):
                changed = {**results, name: {"result": result}}
                self.assertTrue(ci_scope.gate_failures(changed))
        # A night that already passed on the commit leaves nothing at all.
        outputs, _, _ = self.classify_validated(runs=[self.PASSED])
        self.assertEqual((outputs["native_required"], outputs["advisory_only"]), ("false", "false"))

    def test_only_a_batch_on_main_vouches_for_a_commit(self):
        for options in ({"status": {"state": "failure"}}, {"status": {"context": "Another check"}},
                        {"status": {"target_url": None}}, {"status": {"target_url": "https://example.test/700"}},
                        {"run": {"path": ".github/workflows/ci.yml"}}, {"run": {"head_branch": "codex/topic"}},
                        {"GITHUB_EVENT_NAME": "workflow_dispatch"}, {"LUDUS_CI_BATCH_SHA": self.SHA}):
            with self.subTest(**options):
                outputs, _, _ = self.classify_validated(**options)
                self.assertEqual((outputs["native_required"], outputs["advisory_only"]), ("true", "false"))

    def test_advisory_only_never_replaces_required_validation(self):
        for required, tier, advisory in ((True, ci_scope.NIGHTLY_TIER, "true"), (False, ci_scope.FULL_TIER, "true"),
                                         (False, ci_scope.INTEGRATION_TIER, "true"),
                                         (False, ci_scope.NIGHTLY_TIER, "invalid")):
            with self.subTest(required=required, tier=tier, advisory=advisory):
                results = RequiredGateTests().results(required, tier)
                results["changes"]["outputs"]["advisory_only"] = advisory
                for name in ci_scope.ADVISORY_JOBS:
                    results[name]["result"] = "success"
                self.assertTrue(ci_scope.gate_failures(results))

    def test_advisory_nights_reach_exactly_the_jobs_with_work_batches_leave_out(self):
        workflow = self.ROOT.joinpath(".github/workflows/ci.yml").read_text()
        selected = "needs.changes.outputs.advisory_only == 'true'"
        for name in ci_scope.NATIVE_JOBS:
            with self.subTest(job=name):
                condition = re.search(r"(?m)^    if: (.*)$", workflow.split(f"\n  {name}:\n", 1)[1]).group(1)
                self.assertEqual(selected in condition, name in ci_scope.ADVISORY_JOBS)
        analysis = workflow.split("\n  analysis:\n", 1)[1].split("\n  editor:\n", 1)[0]
        for title, runs in (("Analyze every project translation unit", False),
                            ("Analyze changed lines with naming and magic-number rules", False),
                            ("Review complete stable analyzer baseline", True)):
            step = analysis.split(f"      - name: {title}\n", 1)[1].split("\n        run:", 1)[0]
            with self.subTest(step=title):
                self.assertEqual("needs.changes.outputs.advisory_only != 'true'" in step, not runs)

    def test_batches_manual_and_pull_request_runs_never_look_for_an_earlier_night(self):
        for overrides in ({"LUDUS_CI_BATCH_SHA": self.SHA}, {"GITHUB_EVENT_NAME": "workflow_dispatch"},
                          {"GITHUB_EVENT_NAME": "pull_request"}):
            with self.subTest(overrides=overrides):
                outputs, _, reader = self.classify([self.PASSED], **overrides)
                self.assertEqual(outputs["native_required"], "true")
                reader.assert_not_called()

    def test_the_classifier_can_read_runs_and_every_native_job_honors_the_skip(self):
        workflow = self.ROOT.joinpath(".github/workflows/ci.yml").read_text()
        changes = workflow.split("\n  changes:\n", 1)[1].split("\n\n  ", 1)[0]
        self.assertIn("\n      actions: read", changes.split("\n    outputs:", 1)[0])
        self.assertIn("      - uses: ./.github/actions/change-scope\n        id: scope\n"
                      "        env:\n          GITHUB_TOKEN: ${{ github.token }}\n", changes)
        for name in ci_scope.NATIVE_JOBS:
            with self.subTest(job=name):
                condition = re.search(r"(?m)^    if: (.*)$", workflow.split(f"\n  {name}:\n", 1)[1])
                self.assertIn("needs.changes.outputs.native_required == 'true'", condition.group(1))


class DevelopCompilerCacheTests(unittest.TestCase):
    """Develop's cache warmer must compile exactly like the pull-request Editor job."""

    ROOT = Path(__file__).resolve().parents[2]

    @staticmethod
    def job(workflow: str, name: str) -> str:
        return workflow.split(f"\n  {name}:\n", 1)[1].split("\n\n  ", 1)[0]

    @staticmethod
    def setup_inputs(job: str) -> dict:
        block = re.split(r"      - uses: \./\.github/actions/native-setup\n(?:        id: .*\n)?        with:\n", job)[1]
        block = block.split("\n      - ", 1)[0]
        return dict(re.findall(r"(?m)^          ([a-z-]+): (.*)$", block))

    @staticmethod
    def runs(job: str) -> list[str]:
        return [line.strip() for line in job.splitlines()
                if line.strip().startswith(("out/host-tools/venv/bin/cmake ", "./scripts/shader-probe ",
                                            "run: out/host-tools/venv/bin/cmake "))]

    def test_warm_job_compiles_with_the_pull_request_editor_inputs(self):
        ci = (self.ROOT / ".github/workflows/ci.yml").read_text()
        warm = (self.ROOT / ".github/workflows/develop-cache.yml").read_text()
        editor = self.job(ci, "editor")
        cache = self.job(warm, "editor")
        pull_request = self.setup_inputs(editor)
        develop = self.setup_inputs(cache)
        writers = {"conan-cache-writer", "compiler-cache-writer"}
        self.assertEqual({key: value for key, value in pull_request.items() if key not in writers},
                         {key: value for key, value in develop.items() if key not in writers})
        # This job saves the compiler outputs itself; see test_develop_saves_its_caches_before_it_tests.
        self.assertEqual(develop["compiler-cache-writer"], "'false'")
        self.assertEqual(develop["conan-cache-writer"], "'true'")
        # Configure flags and the build command are identical
        # to the steps a pull request runs before the batch-only tests and journeys.
        compile_steps = editor.split("      - name: Verify unit and Editor tests", 1)[0]
        configure_and_build = self.runs(compile_steps)
        # Integration builds one default target early in this same tree. No separate
        # configuration, compiler flags or target exclusions in the warm or full build.
        self.assertEqual(configure_and_build.pop(1),
                         "out/host-tools/venv/bin/cmake --build --preset linux-clang-development --target luslc")
        self.assertEqual(self.runs(cache), configure_and_build)
        self.assertEqual(len(configure_and_build), 2)
        self.assertEqual(develop["configure-editor-only"], "'true'")
        self.assertIn('LUDUS_EDITOR_PRECOMPILED_HEADERS: "0"', editor)
        self.assertIn('LUDUS_EDITOR_PRECOMPILED_HEADERS: "0"', cache)
        for name in ("CI", "LUDUS_DIAGNOSTIC_INTERACTIVE", "CMAKE_BUILD_PARALLEL_LEVEL"):
            value = re.search(rf'(?m)^  {name}: (.*)$', ci)
            self.assertIsNotNone(value, name)
            self.assertIn(f"  {name}: {value.group(1)}\n", warm)

    def test_shader_stages_have_one_writer_and_every_compile_job_reads_them(self):
        setup = (self.ROOT / ".github/actions/native-setup/action.yml").read_text()
        steps = {step.split("\n", 1)[0]: step for step in setup.split("\n    - name: ")[1:]}
        save, restore = steps["Cache shader stages"], steps["Restore shader stages without saving"]
        # The two conditions are complementary, so exactly one of the steps runs.
        writer = "inputs.compiler-cache-writer == 'true' && inputs.cache-variant == 'editor'"
        reads = "inputs.prerequisites-only != 'true' && inputs.compiler-cache == 'true'"
        self.assertIn(f"if: {reads} && {writer}\n", save)
        self.assertIn(f"if: {reads} && !({writer})\n", restore)
        self.assertIn("uses: actions/cache@v4\n", save)
        self.assertIn("uses: actions/cache/restore@v4\n", restore)
        self.assertEqual(save.split("      with:\n", 1)[1], restore.split("      with:\n", 1)[1])
        # The store is bounded and named before setup configures or builds anything.
        order = list(steps)
        self.assertLess(order.index("Restore shader stages without saving"), order.index("Configure shared shader stages"))
        self.assertLess(order.index("Configure shared shader stages"), order.index("Prepare selected locked preset"))
        prune = "-m ludus_tools.render_graph_stage_cache "
        self.assertIn(prune, steps["Configure shared shader stages"])
        ci = (self.ROOT / ".github/workflows/ci.yml").read_text()
        self.assertEqual(ci.count("path: out/shader-stages\n"), 1)
        self.assertIn("path: out/shader-stages\n", self.job(ci, "macos-compile"))
        # A build adds stages after setup bounded the store, so every job that saves it bounds it
        # again after its last build.
        warm = (self.ROOT / ".github/workflows/develop-cache.yml").read_text()
        # The macOS check plan runs before the save step and owns its prune.
        plan = (self.ROOT / "scripts/ci/macos_native.py").read_text()
        for name, job in (("editor", self.job(ci, "editor")), ("develop cache", self.job(warm, "editor")),
                          ("macos plan", plan)):
            with self.subTest(job=name):
                self.assertEqual(job.count(f'{prune}"$LUDUS_SHADER_STAGE_CACHE"\n'), 1)
                self.assertLess(job.rfind("cmake --build"), job.index(prune))
        self.assertNotIn("\n    Check(", plan[plan.index(prune):])
        macos = self.job(ci, "macos-compile")
        self.assertLess(macos.index("scripts/ci/macos_native.py"), macos.index("path: out/shader-stages\n"))

    def test_develop_saves_its_caches_before_it_tests(self):
        warm = (self.ROOT / ".github/workflows/develop-cache.yml").read_text()
        setup = (self.ROOT / ".github/actions/native-setup/action.yml").read_text()
        cache = self.job(warm, "editor")
        # A develop compile failure still saves the objects that compiled, then fails the job.
        self.assertRegex(cache, r"id: build\n        continue-on-error: true\n")
        steps = ["Build every default target", "Bound the shader stages", "Save compiler outputs", "Save shader stages",
                 "Save new Conan packages", "Fail if develop does not compile", "Run unit and Editor tests"]
        positions = [cache.index(f"- name: {step}") for step in steps]
        self.assertEqual(positions, sorted(positions))
        self.assertEqual(cache.count("continue-on-error"), 1)
        self.assertIn("pull_request_tests.py out/build/linux-clang-development --ctest out/host-tools/venv/bin/ctest "
                      "--stage develop --output out/develop-tests.txt", cache)
        self.assertIn('--tests-from-file "$PWD/out/develop-tests.txt" --parallel "$CMAKE_BUILD_PARALLEL_LEVEL" ', cache)
        # The batch tests on a machine with an init process, as an ordinary user; the container has neither.
        self.assertIn("      options: --init\n", cache)
        self.assertRegex(cache, r"setpriv --bounding-set=-dac_override,-dac_read_search [^\n]*\\\n *out/host-tools/venv/bin/ctest ")
        # Each save uses the path and key of the setup step that restored it. Only the restore-only action
        # reports its key; actions/cache reports none, so a separate step names the Conan one.
        for name, restored in (("compiler-cache", "Restore compiler outputs without saving"),
                               ("shader-stages", "Restore shader stages without saving"),
                               ("conan-cache", "Cache selected Conan packages")):
            with self.subTest(cache=name):
                step = setup.split(f"\n    - name: {restored}\n", 1)[1].split("\n    - name:", 1)[0]
                key = f"${{{{ steps.{re.search(r'(?m)^      id: (.*)$', step).group(1)}.outputs.cache-primary-key }}}}"
                if "uses: actions/cache/restore@v4\n" not in step:
                    key = re.search(r"(?m)^        key: (.*)$", step).group(1)
                    self.assertRegex(key, r"^\$\{\{ steps\.[a-z-]+\.outputs\.key \}\}$")
                    owner = key.split(".")[1]
                    self.assertRegex(setup, rf"\n      id: {owner}\n(?:      .*\n)*      run: echo \"key=\$KEY\" >> ")
                self.assertRegex(setup, rf"\n  {name}-key:\n    description: .*\n    value: {re.escape(key)}\n")
                path = re.search(r"(?m)^        path: (.*)$", step).group(1)
                self.assertIn(f"          path: {path}\n          key: ${{{{ steps.setup.outputs.{name}-key }}}}\n", cache)

    def test_develop_compiles_for_windows_on_one_runner_and_runs_nothing(self):
        caller = (self.ROOT / ".github/workflows/develop-windows.yml").read_text()
        self.assertIn("\nconcurrency:\n  group: develop-windows-compile\n  cancel-in-progress: false\n", caller)
        self.assertIn("    uses: ./.github/workflows/windows-direct3d12.yml\n", caller)
        self.assertIn("      compile_only: true\n", caller)
        lanes = (self.ROOT / ".github/workflows/windows-direct3d12.yml").read_text()
        self.assertIn("""fromJSON(inputs.compile_only && '[{"generator":"Compile"}]' ||""", lanes)
        # Configuring the Behavior targets fails without the cooked fixtures.
        step = lanes.split("- name: Compile the Windows runtime, Editor and their tests\n", 1)[1].split("\n      - ", 1)[0]
        order = [step.index(command) for command in ("script-provider bootstrap", "script-provider cook", "windows_compile.py")]
        self.assertEqual(order, sorted(order))
        step = lanes.split("- name: Compile the Windows runtime, Editor and their tests\n", 1)[1].split("- name:", 1)[0]
        self.assertIn("if: matrix.generator == 'Compile'\n", step)
        self.assertIn("python tests/build_contract/windows_compile.py\n", step)
        self.assertNotIn("ctest", step)
        # The batch calls the same workflow without the option, so its lanes stay complete.
        self.assertNotIn("compile_only", (self.ROOT / ".github/workflows/batch-ci.yml").read_text())

    def test_warm_runs_one_at_a_time_on_develop_and_prunes_only_with_cache_privilege(self):
        warm = (self.ROOT / ".github/workflows/develop-cache.yml").read_text()
        self.assertIn("\nconcurrency:\n  group: develop-compiler-cache\n  cancel-in-progress: false\n", warm)
        self.assertIn("\npermissions:\n  contents: read\n\n", warm)
        cache = self.job(warm, "editor")
        self.assertIn("    if: ${{ !cancelled() && github.ref == 'refs/heads/develop' }}\n", cache)
        self.assertNotIn("actions: write", cache)
        prune = warm.split("\n  prune:\n", 1)[1]
        self.assertIn("    needs: editor\n", prune)
        self.assertIn("    if: always() && github.ref == 'refs/heads/develop'\n", prune)
        self.assertIn("    permissions:\n      contents: read\n      actions: write\n", prune)
        self.assertIn("run: python3 scripts/python/batch_ci.py prune-caches", prune)
        # It reports no required check name.
        for name in ("Ubuntu Clang", "Develop health", "Editor, shader worker and unit tests"):
            self.assertNotIn(f"name: {name}\n", warm)


class PullRequestRunnerBudgetTests(unittest.TestCase):
    """Pull-request activity that changes no file must not occupy shared runners.

    Every pull-request workflow competes for the organization's hosted runners
    with every other pull request and the batch. Description edits and marking a
    draft ready used to re-run each compile workflow for an unchanged commit.
    """

    ROOT = Path(__file__).resolve().parents[2]
    FILELESS_ACTIONS = ("edited", "ready_for_review", "labeled", "unlabeled", "assigned", "review_requested")

    def test_only_the_single_job_develop_health_gate_runs_for_fileless_activity(self):
        for path in sorted((self.ROOT / ".github/workflows").glob("*.yml")):
            triggers = path.read_text().split("\njobs:\n", 1)[0]
            match = re.search(r"(?m)^  pull_request(?:_target)?:\n((?:    .*\n)*)", triggers)
            if match is None:
                continue
            types = re.search(r"(?m)^    types: \[([^\]]*)\]$", match.group(1))
            # GitHub's default activity types are opened, synchronize and reopened.
            actions = {value.strip() for value in types.group(1).split(",")} if types else set()
            with self.subTest(workflow=path.name):
                if actions & set(self.FILELESS_ACTIONS):
                    self.assertEqual(path.name, "develop-health-gate.yml")
                    jobs = re.findall(r"(?m)^  ([a-z][a-z0-9_-]*):\n", path.read_text().split("\njobs:\n", 1)[1])
                    self.assertEqual(len(jobs), 1, jobs)

    def test_evidence_dispatch_runs_one_native_job_under_its_own_gate_name(self):
        workflow = self.ROOT.joinpath(".github/workflows/ci.yml").read_text()
        dispatch = workflow.split("\n  workflow_dispatch:\n", 1)[1].split("\npermissions:", 1)[0]
        # evidence_job is the last dispatch input; its options are every native job.
        evidence = dispatch.split("      evidence_job:\n", 1)[1]
        self.assertIn("        type: choice\n        default: all\n", evidence)
        self.assertEqual(re.findall(r"(?m)^          - (\S+)$", evidence),
                         [ci_scope.ALL_EVIDENCE_JOBS, *ci_scope.NATIVE_JOBS])
        conditions = dict(re.findall(r"^  ([a-z][a-z0-9-]*):\n(?:    .*\n)*?    if: (.*)$", workflow, re.MULTILINE))
        for name in ci_scope.NATIVE_JOBS:
            with self.subTest(job=name):
                self.assertIn(f"((inputs.evidence_job || 'all') == 'all' || inputs.evidence_job == '{name}')",
                              conditions[name])
        # A scoped gate is not full Ubuntu Clang evidence, and scoped dispatches queue apart.
        self.assertIn("format('Evidence gate ({0})', inputs.evidence_job) || 'Ubuntu Clang' }}", workflow)
        self.assertIn("          EVIDENCE_JOB: ${{ inputs.evidence_job }}\n"
                      "          RESULTS: ${{ toJSON(needs) }}\n", workflow)
        self.assertIn("format('-evidence-{0}', inputs.evidence_job)", workflow.split("\nconcurrency:\n", 1)[1].split("\n\n", 1)[0])

    def test_required_gate_reads_only_job_results_and_classification(self):
        workflow = self.ROOT.joinpath(".github/workflows/ci.yml").read_text()
        self.assertNotIn("validated_by", workflow)
        self.assertNotIn("name: Develop health\n", workflow)
        self.assertIn(f"|| '{ci_scope.GATE_JOB}' }}}}\n", workflow)
        changes = workflow.split("\n  changes:\n", 1)[1].split("\n\n  ", 1)[0]
        self.assertIn("    permissions:\n      contents: read\n      packages: read\n", changes)
        action = self.ROOT.joinpath(".github/actions/change-scope/action.yml").read_text()
        self.assertNotIn("validated_by", action)
        self.assertNotIn("GITHUB_TOKEN", action)

class PendingPromotionJobTests(unittest.TestCase):
    """A native job added on develop may be absent from main's ci.yml until promotion."""

    ROOT = Path(__file__).resolve().parents[2]

    def results(self, name=""):
        # Batches skip a nightly job, so its own tier shows whether its result is checked.
        tier = ci_scope.NIGHTLY_TIER if name in ci_scope.NIGHTLY_JOBS else ci_scope.FULL_TIER
        return RequiredGateTests().results(True, tier)

    def test_main_without_a_pending_job_passes_and_a_present_job_is_still_checked(self):
        for name in {"vulkan-pixels", *ci_scope.PENDING_PROMOTION_JOBS}:
            with self.subTest(job=name), mock.patch.object(ci_scope, "PENDING_PROMOTION_JOBS", (name,)):
                results = self.results(name)
                self.assertEqual(ci_scope.gate_failures(results), [])
                del results[name]
                self.assertEqual(ci_scope.gate_failures(results), [])
                for status in ("failure", "cancelled", "skipped"):
                    results = self.results(name)
                    results[name]["result"] = status
                    self.assertIn(f"{name}: expected success", " ".join(ci_scope.gate_failures(results)))

    def test_only_pending_jobs_may_be_absent(self):
        results = self.results()
        del results["macos-compile"]
        self.assertIn("inventory", " ".join(ci_scope.gate_failures(results)))

    def test_pending_jobs_exist_on_develop_and_warn_once_main_has_them(self):
        workflow = (self.ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        for name in ci_scope.PENDING_PROMOTION_JOBS:
            self.assertIn(f"\n  {name}:\n", workflow)
        shown = subprocess.run(["git", "show", "origin/main:.github/workflows/ci.yml"], cwd=self.ROOT,
                               capture_output=True, text=True, check=False)
        if shown.returncode != 0:
            self.skipTest("origin/main is not available in this checkout")
        promoted = [name for name in ci_scope.PENDING_PROMOTION_JOBS if f"\n  {name}:\n" in shown.stdout]
        # Promotion makes an entry stale without any change on develop. Failing here rejected
        # batch 51711099527, the first after the promotion that gave main vulkan-pixels.
        if promoted:
            print(f"::warning title=Stale pending jobs::main defines {', '.join(promoted)} now; "
                  "remove from PENDING_PROMOTION_JOBS in scripts/python/ci_scope.py")


if __name__ == "__main__":
    unittest.main()
