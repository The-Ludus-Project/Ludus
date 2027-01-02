"""Exercise the develop health gate: red batches admit only proven fixes."""
from __future__ import annotations

from itertools import count
import json
import os
from pathlib import Path
import re
import tempfile
import unittest
from unittest import mock

import batch_ci
import develop_health
import develop_refresh
import develop_rules


HEAD = "d" * 40
CANDIDATE = "b" * 40
FAILED = ("native / ASan and UBSan", "native / Development and SDK", "native / Ubuntu Clang")


JOB_IDS = count(1000)


def job(name, conclusion, identifier=None):
    return {"id": identifier or next(JOB_IDS), "name": name, "conclusion": conclusion, "runner_name": ""}


def no_op_jobs():
    return [job("Capture develop candidate", "success"), job("native / Classify changes", "skipped"),
            job("wiki / Build and check wiki", "skipped"), job("Promote validated candidate", "skipped")]


def validated_jobs(failed=FAILED, promoted=False):
    jobs = [job("Capture develop candidate", "success"), job("native / Source formatting", "success"),
            job("wiki / Build and check wiki", "success"), job("native / macOS analyzer baseline", "skipped"),
            job("Promote validated candidate", "success" if promoted else "skipped")]
    return jobs + [job(name, "failure") for name in failed]


class FakeGitHub:
    RUNNING = f"actions/workflows/{develop_health.BATCH_WORKFLOW}/runs?branch=main&status=in_progress&per_page=5"

    def __init__(self):
        self.responses = {self.RUNNING: {"workflow_runs": []}}
        self.posts = []

    def add_runs(self, workflow, query, runs):
        self.responses[f"actions/workflows/{workflow}/runs?{query}"] = {"workflow_runs": runs}

    def add_jobs(self, run_id, jobs):
        for entry in jobs:
            if entry.get("conclusion") == "cancelled":
                self.responses[f"check-runs/{entry['id']}/annotations?per_page=50"] = []
        self.responses[f"actions/runs/{run_id}/jobs?filter=latest&per_page=100&page=1"] = {
            "total_count": len(jobs), "jobs": jobs}

    def add_batches(self, *batches):
        """Each batch is (run id, conclusion, jobs), newest first."""
        runs = [{"id": run_id, "conclusion": conclusion, "html_url": f"https://example.test/runs/{run_id}"}
                for run_id, conclusion, _ in batches]
        self.responses[self.batch_page(1)] = {"workflow_runs": runs}
        self.responses[self.batch_page(2)] = {"workflow_runs": []}
        for run_id, _, jobs in batches:
            self.add_jobs(run_id, jobs)

    @staticmethod
    def batch_page(page):
        return (f"actions/workflows/{develop_health.BATCH_WORKFLOW}/runs?branch=main&status=completed"
                f"&per_page={develop_health.BATCH_RUNS_PAGE_SIZE}&page={page}")

    def get(self, path):
        if path not in self.responses:
            raise develop_health.HealthError(f"unexpected request {path}")
        return self.responses[path]

    def post(self, path):
        self.posts.append(path)
        return {}


class HealthTests(unittest.TestCase):
    def test_a_running_batch_is_red_as_soon_as_a_suite_fails(self):
        # A rejected batch runs on while no other batch waits; fixes must not wait for its end.
        client = FakeGitHub()
        client.add_batches((20, "success", validated_jobs(failed=(), promoted=True)))
        client.responses[client.RUNNING] = {"workflow_runs": [{"id": 30, "html_url": "https://example.test/runs/30"}]}
        running = [job("Capture develop candidate", "success"), job("native / ASan and UBSan (1/4)", None)]
        client.add_jobs(30, running)
        self.assertEqual(develop_health.read_health(client).run_id, 20)
        # The aggregate gate alone reports a lost runner, not a failure.
        client.add_jobs(30, [*running, job("native / Ubuntu Clang", "failure")])
        self.assertEqual(develop_health.read_health(client).run_id, 20)
        client.add_jobs(30, [*running, job("windows / MSBuild", "failure")])
        health = develop_health.read_health(client)
        self.assertEqual((health.run_id, health.failed_jobs), (30, ("windows / MSBuild",)))
        client.responses[client.RUNNING] = {}
        with self.assertRaises(develop_health.HealthError):
            develop_health.read_health(client)

    def test_a_lost_runner_does_not_hide_the_failures_of_a_batch_that_ran_to_its_end(self):
        lost = job("native / macOS ASan and UBSan", "cancelled")
        gate = job("native / Ubuntu Clang", "failure")
        ended = [*validated_jobs(failed=("windows / MSBuild",)), lost, gate]
        health = develop_health.classify_batch({"id": 5, "conclusion": "cancelled"}, ended)
        self.assertEqual(health.failed_jobs, ("windows / MSBuild",))
        # Cancellation never erases an independent failure.
        only_lost = [*validated_jobs(failed=()), lost, gate]
        self.assertIsNone(develop_health.classify_batch({"id": 5, "conclusion": "cancelled"}, only_lost))
        by_hand = [entry for entry in ended if entry["name"] != "Promote validated candidate"]
        by_hand.append(job("Promote validated candidate", "cancelled"))
        self.assertEqual(develop_health.classify_batch({"id": 5, "conclusion": "cancelled"}, by_hand).failed_jobs,
                         ("windows / MSBuild",))

    def test_no_op_ticks_are_skipped_and_the_latest_validated_batch_decides(self):
        client = FakeGitHub()
        client.add_batches((30, "success", no_op_jobs()), (20, "failure", validated_jobs()),
                           (10, "success", validated_jobs(failed=(), promoted=True)))
        health = develop_health.read_health(client)
        self.assertEqual(health.run_id, 20)
        self.assertTrue(health.is_red)
        self.assertEqual(health.failed_jobs, tuple(sorted(set(FAILED) - batch_ci.AGGREGATE_JOBS)))

    def test_a_batch_that_only_lost_jobs_or_was_cancelled_by_hand_proves_nothing(self):
        gate = job("native / Ubuntu Clang", "failure")
        # Batch 51670749729: cancelling a run by hand also ends its stop job as cancelled.
        by_hand = [job("native / Development and SDK", "cancelled", 21) | {"runner_name": "GitHub Actions 18"}, gate,
                   job(batch_ci.STOP_JOB, "cancelled"), job("Promote validated candidate", "cancelled")]
        # Batch 51655871011: GitHub found no runner for one job and concluded the run as failed.
        lost = [job("native / macOS native backends and diagnostics", "cancelled", 22), gate,
                job("Promote validated candidate", "skipped")]
        failure = job("native / Editor, shader worker and unit tests", "failure")
        annotation = {"annotation_level": "failure", "message": batch_ci.ACQUISITION_MESSAGE}
        for conclusion, jobs in (("cancelled", by_hand), ("failure", lost), ("failure", lost[:1])):
            for extra, expected in (([], 5), ([failure], 7)):
                with self.subTest(conclusion=conclusion, jobs=len(jobs), latest=expected):
                    client = FakeGitHub()
                    client.add_batches((7, conclusion, [*jobs, *extra]), (5, "success", validated_jobs((), True)))
                    client.responses["check-runs/22/annotations?per_page=50"] = [annotation]
                    health = develop_health.read_health(client)
                    self.assertEqual(health.run_id, expected)
                    self.assertEqual(set(health.failed_jobs) - batch_ci.AGGREGATE_JOBS, {entry["name"] for entry in extra})

    def test_cancelled_runs_and_failed_captures_prove_nothing(self):
        # Cancelling a run cancels its promotion job; only a run that ended by itself skips it.
        cancelled = {"id": 3, "conclusion": "cancelled"}
        jobs = [dict(entry, conclusion="cancelled") if entry["name"] == batch_ci.PROMOTION_JOB else entry
                for entry in validated_jobs(failed=())]
        self.assertIsNone(develop_health.classify_batch(cancelled, jobs))
        capture_failed = [job("Capture develop candidate", "failure"), job("native / Classify changes", "skipped")]
        self.assertIsNone(develop_health.classify_batch({"id": 4, "conclusion": "failure"}, capture_failed))

    def test_batch_stopped_after_a_failure_is_red_without_its_cancelled_jobs(self):
        jobs = [job("Capture develop candidate", "success"), job("Watch for failed suites", "success"),
                job("native / Clang static analysis (0)", "failure"),
                job("windows / MSVC host and D3D12 / MSBuild", "timed_out"),
                job("native / ASan and UBSan (1/4)", "cancelled"),
                job("native / Development and SDK", "success"),
                job(batch_ci.STOP_JOB, "cancelled"), job("Promote validated candidate", "cancelled")]
        run = {"id": 7, "conclusion": "cancelled", "html_url": "https://example.test/runs/7"}
        health = develop_health.classify_batch(run, jobs)
        self.assertTrue(health.is_red)
        self.assertEqual(health.failed_jobs,
                         ("native / Clang static analysis (0)", "windows / MSVC host and D3D12 / MSBuild"))
        # Stopping never creates or erases an independent failure.
        for stop in ("skipped", None):
            stopped = [dict(entry, conclusion=stop) if entry["name"] == batch_ci.STOP_JOB else entry
                       for entry in jobs]
            self.assertEqual(develop_health.classify_batch(run, stopped), health)
        only_cancelled = [entry for entry in jobs if entry["conclusion"] not in {"failure", "timed_out"}]
        self.assertIsNone(develop_health.classify_batch(run, only_cancelled))
        # A stopped batch is the latest validated one, ahead of an older green run.
        client = FakeGitHub()
        client.add_batches((7, "cancelled", jobs), (5, "success", validated_jobs(failed=(), promoted=True)))
        self.assertEqual(develop_health.read_health(client).run_id, 7)

    def test_passing_suites_are_green_even_when_promotion_failed(self):
        jobs = validated_jobs(failed=())
        jobs[-1] = job("Promote validated candidate", "failure")
        health = develop_health.classify_batch({"id": 5, "conclusion": "failure"}, jobs)
        self.assertFalse(health.is_red)

    def test_timed_out_suites_reject_without_treating_cancellations_as_failures(self):
        jobs = [job("native / ASan and UBSan", "timed_out"), job("browser / compile-and-package", "cancelled"),
                job("sdk / Host tooling (ludus_tools) unit tests", "success")]
        health = develop_health.classify_batch({"id": 6, "conclusion": "failure"}, jobs)
        self.assertEqual(health.failed_jobs, ("native / ASan and UBSan",))

    def test_cancelled_suite_counts_only_when_github_reports_an_execution_timeout(self):
        client = FakeGitHub()
        intel = "wiki-macos-intel / Documentation tools (macos-15-intel)"
        running = {"runner_name": "GitHub Actions 18", "steps": [
            {"name": "Build API", "conclusion": "cancelled", "started_at": "2026-12-04T16:33:08Z"}]}
        jobs = [job("Capture develop candidate", "success"),
                job(intel, "cancelled", 11) | running,
                job("native / ASan and UBSan", "cancelled", 12) | running,
                job("native / macOS backend", "cancelled", 13)]
        client.add_batches((7, "cancelled", jobs), (5, "success", validated_jobs(failed=(), promoted=True)))
        client.responses["check-runs/11/annotations?per_page=50"] = [
            {"annotation_level": "failure", "message": "The job has exceeded the maximum execution time of 15m0s"}]
        client.responses["check-runs/12/annotations?per_page=50"] = [
            {"annotation_level": "failure", "message": "The operation was canceled."}]
        health = develop_health.read_health(client)
        self.assertEqual(health.run_id, 7)
        self.assertEqual(health.failed_jobs, (intel,))

    def test_scan_is_bounded_and_unknown_health_is_open(self):
        client = FakeGitHub()
        runs = [(1000 - i, "success", no_op_jobs()) for i in range(develop_health.MAX_SCANNED_BATCH_RUNS + 5)]
        client.responses[client.batch_page(1)] = {"workflow_runs": [
            {"id": run_id, "conclusion": conclusion} for run_id, conclusion, _ in runs]}
        for run_id, _, jobs in runs:
            client.add_jobs(run_id, jobs)
        health = develop_health.read_health(client)
        self.assertIsNone(health.run_id)
        is_open, _ = develop_health.evaluate(client, health, body="", head_sha=HEAD, branch="topic",
                                             is_documentation_only=False)
        self.assertTrue(is_open)

    def test_job_listing_pages_until_total_and_rejects_unbounded_runs(self):
        client = FakeGitHub()
        client.responses["actions/runs/7/jobs?filter=latest&per_page=100&page=1"] = {
            "total_count": 2, "jobs": [job("a", "success")]}
        client.responses["actions/runs/7/jobs?filter=latest&per_page=100&page=2"] = {
            "total_count": 2, "jobs": [job("b", "success")]}
        self.assertEqual([entry["name"] for entry in develop_health.list_jobs(client, 7)], ["a", "b"])
        for page in range(1, develop_health.MAX_JOB_PAGES + 1):
            client.responses[f"actions/runs/8/jobs?filter=latest&per_page=100&page={page}"] = {
                "total_count": 10_000, "jobs": [job("x", "success")]}
        with self.assertRaises(develop_health.HealthError):
            develop_health.list_jobs(client, 8)

    def test_api_failure_raises_so_the_gate_fails_closed(self):
        with self.assertRaises(develop_health.HealthError):
            develop_health.read_health(FakeGitHub())

    def test_an_empty_or_short_listing_is_not_an_open_develop(self):
        for total in (0, 422, None):
            with self.subTest(total=total):
                client = FakeGitHub()
                client.responses[client.batch_page(1)] = {"total_count": total, "workflow_runs": []}
                with self.assertRaises(develop_health.HealthError):
                    develop_health.read_health(client)
        # The listing ends after one of two runs, and the listed one validated nothing.
        client = FakeGitHub()
        client.add_batches((30, "success", no_op_jobs()))
        client.responses[client.batch_page(2)]["total_count"] = 2
        with self.assertRaises(develop_health.HealthError):
            develop_health.read_health(client)
        # A complete listing without a validated batch still leaves develop open.
        client.responses[client.batch_page(2)]["total_count"] = 1
        self.assertIsNone(develop_health.read_health(client).run_id)
        # Missing jobs must not turn a red batch into one that validated nothing.
        client = FakeGitHub()
        client.add_batches((30, "failure", validated_jobs()))
        client.responses["actions/runs/30/jobs?filter=latest&per_page=100&page=1"] = {
            "total_count": 71, "jobs": []}
        with self.assertRaises(develop_health.HealthError):
            develop_health.read_health(client)


class GateTests(unittest.TestCase):
    RED = develop_health.Health(20, "https://example.test/runs/20", tuple(sorted(set(FAILED) - batch_ci.AGGREGATE_JOBS)))

    def setUp(self):
        self.client = FakeGitHub()
        self.client.responses[f"git/ref/heads/{batch_ci.ATTEMPT_BRANCH}"] = {"object": {"sha": CANDIDATE}}
        self.client.responses[f"compare/{CANDIDATE}...{HEAD}?per_page=1&page=2"] = {
            "status": "ahead", "merge_base_commit": {"sha": CANDIDATE}}

    def evaluate(self, body="", health=None, is_documentation_only=False, waiver=""):
        return develop_health.evaluate(self.client, health or self.RED, body=body, head_sha=HEAD,
                                       branch="codex/fix", is_documentation_only=is_documentation_only,
                                       waiver=waiver)

    def add_evidence(self, workflow, jobs, head_sha=HEAD):
        self.client.add_runs(workflow, f"event=workflow_dispatch&head_sha={HEAD}&per_page={develop_health.MAX_EVIDENCE_RUNS}",
                             [{"id": 50, "head_sha": head_sha, "status": "completed"}])
        self.client.add_jobs(50, jobs)

    def test_workflow_distinguishes_denial_from_unavailable_or_stale_metadata(self):
        self.client.add_batches((20, "failure", validated_jobs()))
        event = {"pull_request": {"number": 7, "head": {"sha": HEAD}, "base": {"ref": "develop"}}}
        self.client.responses["pulls/7"] = {**event["pull_request"], "state": "open", "body": ""}
        with tempfile.TemporaryDirectory() as directory:
            payload = Path(directory) / "event.json"
            output = Path(directory) / "output"
            payload.write_text(json.dumps(event), encoding="utf-8")
            environment = {"GITHUB_EVENT_NAME": "pull_request", "GITHUB_EVENT_PATH": str(payload),
                           "GITHUB_OUTPUT": str(output), "GITHUB_TOKEN": "test", "GITHUB_REPOSITORY": "a/b"}
            with mock.patch.dict(os.environ, environment, clear=True), mock.patch("sys.argv", ["gate", "decide"]), \
                    mock.patch("develop_health.GitHub", return_value=self.client), mock.patch("builtins.print"), \
                    mock.patch("ci_scope.classify", return_value=(True, "", False)):
                self.assertEqual(develop_health.main(), 0)
                self.client.responses["pulls/7"]["head"] = {"sha": "a" * 40}
                self.assertEqual(develop_health.main(), 1)
                self.client.responses["pulls/7"]["head"] = {"sha": HEAD}
                self.client.add_jobs(20, [])
                self.assertEqual(develop_health.main(), 1)
                self.client.add_batches((21, "success", validated_jobs((), True)))
                self.assertEqual(develop_health.main(), 0)
            self.assertEqual(output.read_text(encoding="utf-8"), "admitted=false\nadmitted=true\n")

    def test_green_develop_admits_every_change(self):
        green = develop_health.Health(21, "https://example.test/runs/21", ())
        self.assertTrue(self.evaluate(health=green)[0])

    def test_red_develop_blocks_undeclared_changes_and_names_failed_jobs(self):
        is_open, lines = self.evaluate(body="Adds a feature.")
        self.assertFalse(is_open)
        report = "\n".join(lines)
        for name in self.RED.failed_jobs:
            self.assertIn(name, report)
        self.assertIn("Batch-Fix:", report)

    def test_documentation_only_change_passes_unless_documentation_suites_are_red(self):
        self.assertTrue(self.evaluate(is_documentation_only=True)[0])
        wiki_red = develop_health.Health(22, "u", ("wiki / Build and check wiki",))
        self.assertFalse(self.evaluate(health=wiki_red, is_documentation_only=True)[0])

    def test_waiver_opens_only_the_waived_run(self):
        self.assertTrue(self.evaluate(waiver="20")[0])
        self.assertFalse(self.evaluate(waiver="19")[0])

    def test_declared_fix_requires_a_failed_job_and_evidence_on_this_head(self):
        is_open, lines = self.evaluate(body="Batch-Fix: native / Source formatting")
        self.assertFalse(is_open)
        self.assertIn("not failed jobs", "\n".join(lines))

        self.add_evidence("ci.yml", [job("ASan and UBSan", "failure")])
        is_open, lines = self.evaluate(body="Fix.\r\nBatch-Fix: native / ASan and UBSan\r\n")
        self.assertFalse(is_open)
        self.assertIn("gh workflow run ci.yml --ref codex/fix -f validation_tier=full", "\n".join(lines))

        self.add_evidence("ci.yml", [job("ASan and UBSan", "success"), job("Ubuntu Clang", "failure")])
        is_open, lines = self.evaluate(body="Batch-Fix: native / ASan and UBSan")
        self.assertTrue(is_open)
        # Independent failures stay listed; one fix need not repair every suite.
        self.assertIn("Still red after this fix:\n- native / Development and SDK", "\n".join(lines))

    def test_evidence_from_another_commit_does_not_count(self):
        self.add_evidence("ci.yml", [job("ASan and UBSan", "success")], head_sha="e" * 40)
        self.assertFalse(self.evaluate(body="Batch-Fix: native / ASan and UBSan")[0])

    def test_newer_failed_evidence_supersedes_success_but_other_scopes_do_not(self):
        self.add_evidence("ci.yml", [job("ASan and UBSan", "success")])
        query = f"event=workflow_dispatch&head_sha={HEAD}&per_page={develop_health.MAX_EVIDENCE_RUNS}"
        self.client.add_runs("ci.yml", query, [{"id": identifier, "head_sha": HEAD, "status": "completed"}
                                               for identifier in (50, 51)])
        for result in ("failure", None, "skipped"):
            self.client.add_jobs(51, [job("ASan and UBSan", result)])
            self.assertEqual(self.evaluate(body="Batch-Fix: native / ASan and UBSan")[0], result == "skipped")

    def test_unresolved_dispatch_scope_cannot_reuse_older_success(self):
        name = "ASan and UBSan"
        declaration = f"Batch-Fix: native / {name}"
        self.add_evidence("ci.yml", [job(name, "success")])
        query = f"event=workflow_dispatch&head_sha={HEAD}&per_page={develop_health.MAX_EVIDENCE_RUNS}"
        latest = {"id": 51, "head_sha": HEAD, "status": "queued", "run_attempt": 2}
        self.client.add_runs("ci.yml", query, [{"id": 50, "head_sha": HEAD, "status": "completed"}, latest])
        for jobs in ([], [job("Classify changes", None)], [job(name, "success") | {"run_attempt": 1}]):
            self.client.add_jobs(51, jobs)
            with self.subTest(jobs=jobs), self.assertRaisesRegex(develop_health.HealthError, "51"):
                self.evaluate(body=declaration)
            latest["status"] = "in_progress"
        self.client.add_jobs(51, [job(name, "skipped") | {"run_attempt": 2}])
        self.assertTrue(self.evaluate(body=declaration)[0])
        latest["status"] = "completed"
        self.client.add_jobs(51, [job("Clang static analysis (0)", "success")])
        self.assertTrue(self.evaluate(body=declaration)[0])
        listing = self.client.responses[f"actions/workflows/ci.yml/runs?{query}"]
        listing["total_count"] = 3
        with self.assertRaises(develop_health.HealthError):
            self.evaluate(body=declaration)
        listing["total_count"] = 2
        del latest["id"]
        with self.assertRaises(develop_health.HealthError):
            self.evaluate(body=declaration)

    def test_evidence_must_include_the_attempted_candidate(self):
        self.client.responses[f"compare/{CANDIDATE}...{HEAD}?per_page=1&page=2"] = {
            "status": "diverged", "merge_base_commit": {"sha": "a" * 40}}
        self.add_evidence("ci.yml", [job("ASan and UBSan", "success")])
        is_open, lines = self.evaluate(body="Batch-Fix: native / ASan and UBSan")
        self.assertFalse(is_open)
        self.assertIn("Merge develop first", "\n".join(lines))

    def test_unexpanded_skipped_matrix_preserves_other_shards_evidence(self):
        name = "ASan and UBSan (1/4)"
        self.add_evidence("ci.yml", [job(name, "success")])
        query = f"event=workflow_dispatch&head_sha={HEAD}&per_page={develop_health.MAX_EVIDENCE_RUNS}"
        self.client.add_runs("ci.yml", query, [{"id": 50, "head_sha": HEAD, "status": "completed"},
                                               {"id": 51, "head_sha": HEAD, "status": "in_progress"}])
        self.client.add_jobs(51, [job("Clang static analysis (0)", None),
                                  job("ASan and UBSan (${{ matrix.shard }}/${{ strategy.job-total }})", "skipped")])
        self.assertTrue(develop_health.has_evidence(self.client, "native", name, HEAD))
        with self.assertRaises(develop_health.HealthError):
            develop_health.has_evidence(self.client, "native", "Clang static analysis (1)", HEAD)

    def test_other_suites_dispatch_their_own_workflow(self):
        red = develop_health.Health(23, "u", ("wiki / Build and check wiki",))
        self.add_evidence("wiki.yml", [job("Build and check wiki", "skipped")])
        is_open, lines = self.evaluate(body="Batch-Fix: wiki / Build and check wiki", health=red)
        self.assertFalse(is_open)
        self.assertIn("gh workflow run wiki.yml --ref codex/fix`", "\n".join(lines))

    # The browser renderer suites merged into the packaged suite; main defines the successor now,
    # so this test supplies the mapping that once bridged their promotion.
    @mock.patch.dict(develop_health.PENDING_PROMOTION_SUCCESSORS,
                     {("browser", "Renderer browser tests (baseline)"): "Packaged browser tests (software GPU)"})
    def test_a_merged_batch_job_is_proven_by_its_develop_successor(self):
        red = develop_health.Health(24, "u", ("browser / Renderer browser tests (baseline)",))
        body = "Batch-Fix: browser / Renderer browser tests (baseline)"
        self.add_evidence("webgpu-probe.yml", [job("Packaged browser tests (software GPU)", "failure")])
        is_open, lines = self.evaluate(body=body, health=red)
        self.assertFalse(is_open)
        self.assertIn("develop successor `Packaged browser tests (software GPU)`", "\n".join(lines))
        self.add_evidence("webgpu-probe.yml", [job("Packaged browser tests (software GPU)", "success")])
        self.assertTrue(self.evaluate(body=body, health=red)[0])

    def test_a_step_moved_to_another_job_names_both_dispatches(self):
        # Until promotion, main's Development and SDK job still runs the Vulkan pixel programs.
        red = develop_health.Health(25, "u", ("native / Development and SDK",))
        body = "Batch-Fix: native / Development and SDK"
        self.add_evidence("ci.yml", [job("Development and SDK", "skipped")])
        with mock.patch.dict(develop_health.PENDING_PROMOTION_SUCCESSORS,
                             {("native", "Development and SDK"): "Vulkan pixels with validation layers"}), \
                mock.patch.object(Path, "cwd", return_value=Path(__file__).resolve().parents[2]):
            is_open, lines = self.evaluate(body=body, health=red)
            self.assertFalse(is_open)
            for job_id in ("development", "vulkan-pixels"):
                self.assertIn(f"-f evidence_job={job_id}`", "\n".join(lines))
            self.add_evidence("ci.yml", [job("Vulkan pixels with validation layers", "success")])
            self.assertTrue(self.evaluate(body=body, health=red)[0])

    def test_declarations_are_line_anchored_unique_and_bounded(self):
        body = ("Batch-Fix: native / ASan and UBSan\n  Batch-Fix:  native / ASan and UBSan  \n"
                "Not a Batch-Fix: native / Ubuntu Clang\nBatch-Fix:\n")
        self.assertEqual(batch_ci.parse_declarations(body), ["native / ASan and UBSan"])
        self.assertEqual(batch_ci.parse_declarations(None), [])
        many = "\n".join(f"Batch-Fix: native / job {i}" for i in range(develop_health.MAX_DECLARATIONS + 1))
        self.assertFalse(self.evaluate(body=many)[0])


class ReevaluateTests(unittest.TestCase):
    EARLY = "2026-12-27T01:00:00Z"
    CHANGE = "2026-12-27T01:01:00Z"
    START = "2026-12-27T01:01:10Z"
    END = "2026-12-27T01:02:00Z"

    def setUp(self):
        self.client = FakeGitHub()
        self.run = {"id": 40, "run_attempt": 1, "path": ".github/workflows/batch-ci.yml", "head_branch": "main"}
        self.client.responses["actions/runs/40"] = self.run
        self.client.responses["pulls?state=open&base=develop&per_page=30&page=1"] = [{"number": 7}]
        self.pull = {"state": "open", "base": {"ref": "develop"}, "head": {"sha": HEAD}}
        self.client.responses["pulls/7"] = self.pull
        self.gate = {"id": 60, "head_sha": HEAD, "status": "completed", "pull_requests": [{"number": 7}],
                     "created_at": self.EARLY, "run_attempt": 2}
        self.client.add_runs(develop_health.GATE_WORKFLOW, develop_refresh.GATE_QUERY.format(HEAD),
                             [self.gate, dict(self.gate, id=61, pull_requests=[{"number": 8}]),
                              dict(self.gate, id=55)])
        self.result = job("Develop health", "success", 601) | {
            "run_attempt": 2, "started_at": self.EARLY, "completed_at": self.END}
        self.result["steps"] = [{"name": "Read develop admission decision", "conclusion": "success"},
                                {"name": "Enforce develop admission decision", "conclusion": "skipped"}]
        self.client.add_jobs(60, [self.result])
        self.failure = job(FAILED[0], "failure") | {"completed_at": self.CHANGE}
        self.client.add_batches((40, "failure", [self.failure]))

    def refresh(self, trigger=40, attempt=1, should_write=True, sleep=lambda seconds: None):
        with mock.patch("develop_refresh.write_summary") as summary:
            status = develop_refresh.reevaluate(self.client, trigger, attempt, should_write=should_write, sleep=sleep)
        return status, "\n".join(summary.call_args.args[0])

    def reject(self):
        self.result["conclusion"] = "failure"
        self.result["steps"][1]["conclusion"] = "failure"

    def test_stale_green_then_first_failure_late_failure_and_duplicate_completion(self):
        self.client.responses[self.client.RUNNING] = {"workflow_runs": [self.run]}
        self.assertEqual(self.refresh()[0], 0)
        self.assertEqual(self.client.posts, ["actions/jobs/601/rerun"])
        self.reject()
        self.result.update(started_at=self.START)
        self.assertIn("p95=60s", self.refresh()[1])
        self.assertEqual(len(self.client.posts), 1)
        self.client.add_jobs(40, [self.failure, job(FAILED[1], "failure") | {"completed_at": self.END}])
        self.refresh()
        self.assertEqual(len(self.client.posts), 2)
        self.result.update(started_at="2026-12-27T01:02:10Z", completed_at="2026-12-27T01:03:00Z")
        self.client.responses[self.client.RUNNING] = {"workflow_runs": []}
        self.refresh()
        self.assertEqual(len(self.client.posts), 2)

    def test_read_only_observation_separates_new_heads_stale_and_unknown(self):
        self.assertIn("stale", self.refresh(None, should_write=False)[1])
        self.result.update(started_at=self.START)
        self.gate["created_at"] = self.START
        self.assertNotIn("p95", self.refresh(None, should_write=False)[1])
        self.gate["pull_requests"] = []
        self.assertIn("unknown", self.refresh(None, should_write=False)[1])
        self.assertEqual(self.client.posts, [])

    def test_busy_and_missing_refreshes_are_visible_and_busy_is_retried(self):
        self.gate["status"] = "in_progress"
        status, report = self.refresh()
        self.assertEqual(status, 1)
        self.assertIn("still in progress", report)
        self.assertIn("Missed 1", report)
        self.assertEqual(self.refresh(sleep=lambda seconds: self.gate.update(status="completed"))[0], 0)
        self.assertEqual(len(self.client.posts), 1)
        self.client.add_jobs(60, [])
        self.assertEqual(self.refresh()[0], 1)
        self.assertEqual(len(self.client.posts), 1)

    def test_previous_gate_attempt_is_neither_sampled_nor_rerun(self):
        self.result.update(started_at=self.START, run_attempt=1)
        self.assertIn("busy", self.refresh(None, should_write=False)[1])
        self.assertIn("busy", self.refresh()[1])
        self.assertEqual(self.client.posts, [])

    def test_unknown_decision_is_not_counted_as_fresh_or_successful(self):
        self.result.update(started_at=self.START, conclusion="failure",
                           steps=[{"name": "Read develop admission decision", "conclusion": "failure"}])
        self.assertIn("unknown", self.refresh(None, should_write=False)[1])
        self.assertEqual(self.client.posts, [])
        self.refresh()
        self.assertEqual(self.client.posts, ["actions/jobs/601/rerun"])

    def test_setup_failure_or_incomplete_steps_cannot_supply_refresh_latency(self):
        self.result.update(started_at=self.START, conclusion="failure")
        for steps in ([], [{"name": "Set up job", "conclusion": "failure"}],
                      [{"name": "Read develop admission decision", "conclusion": "success"},
                       {"name": "Enforce develop admission decision", "conclusion": "skipped"}]):
            with self.subTest(steps=steps):
                self.result["steps"] = steps
                status, report = self.refresh(None, should_write=False)
                self.assertEqual(status, 1)
                self.assertIn("unknown", report)
                self.assertNotIn("p95", report)
        self.assertEqual(self.client.posts, [])
        self.refresh()
        self.assertEqual(self.client.posts, ["actions/jobs/601/rerun"])

    def test_legacy_gate_failure_is_ambiguous_and_success_is_measurable(self):
        step = {"name": "Admit only proven fixes while the latest batch is red", "conclusion": "failure"}
        self.result.update(started_at=self.START, conclusion="failure", steps=[step])
        self.assertIn("unknown", self.refresh(None, should_write=False)[1])
        self.assertIn("unknown", self.refresh()[1])
        self.assertEqual(self.client.posts, [])
        self.result["conclusion"] = step["conclusion"] = "success"
        self.assertIn("p95=60s", self.refresh(None, should_write=False)[1])

    def test_new_head_between_listing_and_write_never_reruns_old_head(self):
        original = self.client.get
        def read(path):
            if path.startswith("actions/runs/60/jobs"):
                self.pull["head"]["sha"] = "e" * 40
            return original(path)
        with mock.patch.object(self.client, "get", side_effect=read):
            self.assertEqual(self.refresh()[0], 1)
        self.assertEqual(self.client.posts, [])

    def test_green_after_green_no_op_and_superseded_attempt_do_not_rerun(self):
        green = validated_jobs(failed=(), promoted=True)
        self.client.add_batches((40, "success", green), (30, "success", green))
        self.refresh()
        self.client.add_jobs(40, no_op_jobs())
        self.refresh()
        self.refresh(attempt=2)
        self.assertEqual(self.client.posts, [])

    def test_cancelled_capacity_loss_keeps_previous_health_without_refreshing(self):
        self.run.update(conclusion="cancelled", updated_at=self.CHANGE)
        lost = job("native / macOS", "cancelled", 701)
        self.client.add_batches((40, "cancelled", [lost, job("native / Ubuntu Clang", "failure"),
                                                    job(batch_ci.PROMOTION_JOB, "skipped")]),
                                (30, "success", validated_jobs((), True)))
        self.client.responses["check-runs/701/annotations?per_page=50"] = [
            {"annotation_level": "failure", "message": batch_ci.ACQUISITION_MESSAGE}]
        self.assertEqual(develop_health.read_health(self.client).run_id, 30)
        self.assertEqual(self.refresh()[0], 0)
        self.assertEqual(self.client.posts, [])

    def test_annotated_timeout_sets_refresh_time_even_with_later_aggregate_failure(self):
        timeout = job(FAILED[0], "cancelled", 701) | {
            "runner_name": "hosted", "completed_at": self.CHANGE,
            "steps": [{"started_at": self.EARLY, "conclusion": "cancelled"}]}
        gate = job("native / Ubuntu Clang", "failure") | {"completed_at": self.END}
        self.client.add_batches((40, "cancelled", [timeout, gate]))
        self.client.responses["check-runs/701/annotations?per_page=50"] = [
            {"annotation_level": "failure", "message": "The job has exceeded the maximum execution time of 1m0s"}]
        self.client.responses[self.client.RUNNING] = {"workflow_runs": [self.run]}
        self.assertEqual(self.refresh()[0], 0)
        self.reject()
        self.result.update(started_at=self.START)
        self.client.responses[self.client.RUNNING] = {"workflow_runs": []}
        self.assertIn("p95=60s", self.refresh()[1])
        self.assertEqual(self.client.posts, ["actions/jobs/601/rerun"])

    def test_interrupted_rerun_without_rejection_restores_previous_health(self):
        self.run.update(run_attempt=2, conclusion="cancelled", updated_at=self.CHANGE)
        self.client.responses["actions/runs/40/attempts/1/jobs?per_page=100&page=1"] = {
            "total_count": 1, "jobs": [self.failure]}
        interrupted = [job(FAILED[0], "cancelled"), job(batch_ci.PROMOTION_JOB, "cancelled")]
        self.client.add_batches((40, "cancelled", interrupted),
                                (30, "success", validated_jobs((), True)))
        self.client.responses[self.client.batch_page(1)]["workflow_runs"][0]["run_attempt"] = 2
        self.assertEqual(self.refresh(attempt=2)[0], 0)
        self.assertEqual(self.client.posts, ["actions/jobs/601/rerun"])
        # A prior acquisition loss never made the gate red.
        self.client.responses["actions/runs/40/attempts/1/jobs?per_page=100&page=1"]["jobs"] = [
            job("native / macOS", "cancelled", 702)]
        self.client.responses["check-runs/702/annotations?per_page=50"] = [
            {"annotation_level": "failure", "message": batch_ci.ACQUISITION_MESSAGE}]
        self.assertEqual(self.refresh(attempt=2)[0], 0)
        self.assertEqual(len(self.client.posts), 1)

    def test_manual_cancellation_retains_an_independent_failure(self):
        self.run.update(conclusion="cancelled", updated_at=self.CHANGE)
        self.reject()
        self.client.add_batches((40, "cancelled", [self.failure, job(batch_ci.PROMOTION_JOB, "cancelled")]),
                                (30, "success", validated_jobs((), True)))
        self.assertEqual(develop_health.read_health(self.client).failed_jobs, (FAILED[0],))
        self.refresh()
        self.assertEqual(self.client.posts, ["actions/jobs/601/rerun"])
        self.result.update(started_at=self.START)
        self.refresh()
        self.assertEqual(len(self.client.posts), 1)

    def test_recovery_and_manual_dispatch_reopen_blocked_pull_requests(self):
        self.reject()
        self.client.add_batches((40, "success", validated_jobs((), True)), (30, "failure", validated_jobs()))
        self.client.responses[self.client.batch_page(1)]["workflow_runs"][0]["updated_at"] = self.CHANGE
        self.refresh()
        self.result["started_at"] = self.START
        self.refresh()
        self.assertEqual(self.client.posts, ["actions/jobs/601/rerun"])
        self.refresh(None)
        self.assertEqual(len(self.client.posts), 2)


class RuleTests(unittest.TestCase):
    def setUp(self):
        self.client = FakeGitHub()
        self.required = [{"context": name, "integration_id": 15368} for name in develop_rules.BASE_CHECKS]
        self.client.responses["rules/branches/develop?per_page=100"] = [
            {"type": "required_status_checks", "parameters": {"required_status_checks": self.required}}]
        self.classic = {"checks": [], "contexts": [], "enforcement_level": "off"}
        self.client.responses["branches/develop"] = {
            "protection": {"enabled": False, "required_status_checks": self.classic}}

    def audit(self, phase="advisory"):
        with mock.patch("builtins.print") as output:
            status = develop_rules.audit(self.client, phase)
        self.assertEqual(self.client.posts, [])
        return status, str(output.call_args_list)

    def test_advisory_and_required_intent_pin_providers_and_preserve_original_three(self):
        self.assertEqual(self.audit()[0], 0)
        self.assertEqual(self.audit("required")[0], 1)
        self.required.append({"context": "Develop health", "integration_id": 15368})
        self.assertEqual(self.audit()[0], 1)
        self.assertEqual(self.audit("required")[0], 0)
        self.required[0]["integration_id"] = None
        self.assertEqual(self.audit("required")[0], 1)
        self.required.pop(0)
        self.assertEqual(self.audit("required")[0], 1)

    def test_classic_and_rulesets_combine_and_unknown_does_not_hide_known_drift(self):
        self.client.responses["branches/develop"]["protection"]["enabled"] = True
        self.classic.update(checks=[{"context": "Develop health", "app_id": 15368}], contexts=["Develop health"])
        self.assertEqual(self.audit("required")[0], 0)
        del self.client.responses["branches/develop"]
        status, report = self.audit()
        self.assertEqual(status, 2)
        self.assertIn("UNKNOWN classic", report)
        self.assertNotIn("DRIFT", report)
        self.required[0]["integration_id"] = 999
        self.assertIn("DRIFT unexpected", self.audit()[1])


class WorkflowContractTests(unittest.TestCase):
    ROOT = Path(__file__).resolve().parents[2]

    def test_suite_map_matches_the_batch_coordinator(self):
        workflow = (self.ROOT / ".github/workflows/batch-ci.yml").read_text(encoding="utf-8")
        callers = dict(re.findall(r"(?m)^  ([a-z][a-z0-9_-]*):\n(?:    .*\n)*?    uses: \./\.github/workflows/(\S+)$",
                                  workflow))
        self.assertEqual(callers, develop_health.BATCH_WORKFLOWS)
        self.assertEqual(set(batch_ci.VALIDATION_JOBS) | {"recovery"}, set(develop_health.BATCH_WORKFLOWS))
        self.assertEqual(set(batch_ci.RETIRED_SUITE_JOBS), set(develop_health.RETIRED_BATCH_WORKFLOWS))

    def test_a_retired_suite_of_an_earlier_definition_still_turns_develop_red(self):
        name = "threading / macOS threading race detection"
        jobs = [job(name, "failure"), job("sdk / Host tooling (ludus_tools) unit tests", "success")]
        self.assertEqual(develop_health.classify_batch({"id": 6, "conclusion": "failure"}, jobs).failed_jobs, (name,))
        self.assertEqual(develop_health.dispatch_command("threading", "codex/fix", "macOS threading race detection"),
                         "gh workflow run threading-platforms.yml --ref codex/fix")

    def test_successors_are_jobs_of_the_owning_workflow(self):
        for (suite, job_name), successor in develop_health.PENDING_PROMOTION_SUCCESSORS.items():
            with self.subTest(job=job_name):
                text = (self.ROOT / ".github/workflows" / develop_health.BATCH_WORKFLOWS[suite]).read_text(
                    encoding="utf-8")
                self.assertRegex(text, rf"(?m)^    name: {re.escape(successor)}$")

    def test_evidence_workflows_can_be_dispatched_on_a_branch(self):
        for workflow in develop_health.BATCH_WORKFLOWS.values():
            with self.subTest(workflow=workflow):
                text = (self.ROOT / ".github/workflows" / workflow).read_text(encoding="utf-8")
                self.assertRegex(text.split("\njobs:\n", 1)[0], r"(?m)^  workflow_dispatch:")

    def test_evidence_commands_run_only_the_failed_job_when_a_workflow_can(self):
        def command(suite, job):
            return develop_health.dispatch_command(suite, "codex/fix", job, self.ROOT)
        full = "gh workflow run ci.yml --ref codex/fix -f validation_tier=full"
        for job, job_id in (("ASan and UBSan (2/4)", "sanitizers"), ("Source formatting", "formatting"),
                            ("Clang static analysis", "analysis"),
                            # A batch on an earlier main names the two former shards.
                            ("Clang static analysis (1)", "analysis"), ("macOS ASan and UBSan", "macos-sanitizers"),
                            ("Assertion policy (linux-clang-debug)", "assertion-policy")):
            with self.subTest(job=job):
                self.assertEqual(command("native", job), f"{full} -f evidence_job={job_id}")
        # The gate and unknown names prove nothing alone, so they keep the full run.
        for job in ("Ubuntu Clang", "Classify changes", "Renamed job"):
            self.assertEqual(command("native", job), full)
        self.assertEqual(command("browser", "compile-and-package"),
                         "gh workflow run webgpu-probe.yml --ref codex/fix -f compile_and_package_only=true")
        self.assertEqual(command("browser", "Packaged browser tests (software GPU)"),
                         "gh workflow run webgpu-probe.yml --ref codex/fix -f browser_tests_only=true")
        self.assertEqual(command("browser", "L0 ICU backend probe (wasm)"),
                         "gh workflow run webgpu-probe.yml --ref codex/fix")
        self.assertEqual(command("windows", "MSVC host and D3D12 / Editor ASan"),
                         "gh workflow run windows-direct3d12.yml --ref codex/fix -f editor_only=true")
        self.assertEqual(command("windows", "MSVC host and D3D12 / Reference"),
                         "gh workflow run windows-direct3d12.yml --ref codex/fix -f reference_only=true")
        self.assertEqual(command("windows", "MSVC host and D3D12 / Ninja"),
                         "gh workflow run windows-direct3d12.yml --ref codex/fix -f ninja_only=true")
        self.assertEqual(command("windows", "MSVC host and D3D12 / MSVC ASan"),
                         "gh workflow run windows-direct3d12.yml --ref codex/fix -f runtime_asan_only=true")
        self.assertEqual(command("windows", "MSVC host and D3D12 / Runtime SDK (Development)"),
                         "gh workflow run windows-direct3d12.yml --ref codex/fix"
                         " -f runtime_sdk_development_only=true")
        self.assertEqual(command("windows", "Windows Direct3D 12 bring-up"),
                         "gh workflow run windows-direct3d12.yml --ref codex/fix")
        self.assertEqual(command("sdk", "Host tooling (ludus_tools) unit tests"),
                         "gh workflow run project-sdk.yml --ref codex/fix")

    def test_each_windows_lane_option_runs_that_lane_in_its_own_group(self):
        workflow = (self.ROOT / ".github/workflows/windows-direct3d12.yml").read_text(encoding="utf-8")
        options = re.findall(r"(?m)^      (\w+_only):$", workflow)
        self.assertIn("ninja_only", options)
        group = re.search(r"(?m)^  group: (.*)$", workflow).group(1)
        lanes = re.search(r"(?s)include: >-\n(.*?)\n    defaults:", workflow).group(1)
        bring_up = re.search(r"(?m)^  windows:\n    if: (.*)$", workflow).group(1)
        for option in options:
            with self.subTest(option=option):
                self.assertRegex(group, rf"inputs\.{option} && '-[a-z-]+'")
                self.assertRegex(lanes, rf"inputs\.{option} &&\s+'\[")
                self.assertIn(f"!inputs.{option}", bring_up)
        self.assertRegex(lanes, r"""inputs\.ninja_only && '\[\{"generator":"Ninja"\}\]' \|\|""")

    def test_gate_runs_alone_for_develop_pull_requests_and_reads_only(self):
        workflow = (self.ROOT / ".github/workflows" / develop_health.GATE_WORKFLOW).read_text(encoding="utf-8")
        triggers = workflow.split("\npermissions:", 1)[0]
        # Description edits re-evaluate Batch-Fix declarations in this workflow only.
        self.assertIn("    types: [opened, synchronize, reopened, edited]\n    branches: [develop]\n", triggers)
        self.assertIn("  cancel-in-progress: true\n", workflow)
        jobs = re.findall(r"(?m)^  ([a-z][a-z0-9_-]*):\n", workflow.split("\njobs:\n", 1)[1])
        self.assertEqual(jobs, ["develop-health"])
        gate = workflow.split("\njobs:\n", 1)[1]
        self.assertIn(f"name: {develop_health.GATE_JOB}\n", gate)
        self.assertNotIn("needs:", gate)
        self.assertNotIn("write", gate)
        self.assertIn("develop_health.py decide", gate)
        self.assertIn("name: Read develop admission decision", gate)
        self.assertIn("name: Enforce develop admission decision", gate)
        self.assertIn("if: steps.decision.outputs.admitted != 'true'", gate)
        self.assertIn("exit 1", gate)
        ci = (self.ROOT / ".github/workflows" / develop_health.PULL_REQUEST_WORKFLOW).read_text(encoding="utf-8")
        self.assertNotIn(f"name: {develop_health.GATE_JOB}\n", ci)

    def test_reevaluation_runs_after_main_batches_with_rerun_permission_only(self):
        workflow = (self.ROOT / ".github/workflows/develop-health.yml").read_text(encoding="utf-8")
        self.assertIn("workflows: [Batched integration and promotion]", workflow)
        self.assertIn("branches: [main]", workflow)
        self.assertIn("actions: write", workflow)
        self.assertNotIn("contents: write", workflow)
        self.assertIn("develop_refresh.py reevaluate", workflow)


if __name__ == "__main__":
    unittest.main()
