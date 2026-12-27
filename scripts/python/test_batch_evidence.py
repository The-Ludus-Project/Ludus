"""Replay sanitized Actions records without credentials, logs or workflow dispatches."""
from __future__ import annotations

import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch

import batch_ci as ci
import batch_outcome as outcome
import batch_telemetry as telemetry
import develop_health
from test_batch_outcome import FIXTURES, PROMOTED, REPOSITORY, ReplayClient, load_fixture


def captures():
    return json.loads((FIXTURES / "comparison.json").read_text(encoding="utf-8"))


def fixture(row):
    capture = outcome.find_job(row["jobs"], outcome.CAPTURE)
    capture["steps"] = [{"name": outcome.CAPTURE_STEP, "conclusion": capture["conclusion"]}]
    return {"run": dict(row, status="completed", path=".github/workflows/batch-ci.yml", head_branch="main",
                        head_repository={"full_name": REPOSITORY}),
            "jobs": [dict(job, run_attempt=row["run_attempt"]) for job in row["jobs"]],
            "logs": {str(capture["id"]): f"{capture['completed_at']} Validate frozen develop commit "
                                         f"{row['candidate']} above main {row['base']}."},
            "commit": {}, "artifacts": []}


class ComparisonTests(unittest.TestCase):
    def test_reviewed_differences_from_5586f8b8a(self):
        # The fixture keeps all failures and cancellations, representative successes,
        # the coordinator gates and historical decisions from the unabridged listings.
        rows = captures()
        self.assertEqual(len({row["candidate"] for row in rows}), 20)
        for row in rows:
            run_id, number = row["id"], row["run_attempt"]
            with self.subTest(run=run_id, attempt=number):
                jobs = row["jobs"]
                annotations = {job["id"]: job.get("annotations", []) for job in jobs}
                client = Mock()
                client.request.side_effect = lambda path: annotations[int(path.split("/")[1])]
                facts = ci.read_evidence(client.request, jobs, attempt=number)
                health = develop_health.classify_batch(row, jobs, evidence=facts)
                self.assertEqual("red" if health and health.is_red else "green" if health else "unchanged",
                                 row["old_health"])
                failures = {job["id"] for job in facts.failures}
                self.assertEqual(failures, set(row["old_failures"]))
                # Only these three execution timeouts were invisible to the watcher and live starter.
                extra = {51966794727: "browser / compile-and-package", 51879492022: "browser / compile-and-package",
                         51542077862: "wiki / Playable web samples (software GPU)"}.get(run_id)
                expected = set(row["old_watch"])
                if extra:
                    expected.add(outcome.find_job(jobs, extra)["id"])
                self.assertEqual(failures, expected)
                retry, _ = ci.retry_candidates(client, jobs, attempt=number)
                self.assertEqual([job["id"] for job in retry], row["old_retry"])
                expected = row["old_outcome"]
                if number == 1 and run_id in {51769428058, 51655871011}:
                    expected = "Incomplete validation"
                if run_id in {51670749729, 51523075164}:
                    expected = "Cancelled"
                report = outcome.render_report(REPOSITORY, row, jobs, {}, None, [], {}, {}, evidence=facts)
                self.assertIn(f"**{expected}**", report)

    def test_rerun_counts_original_work_once_and_keeps_publication_independent(self):
        for run_id, publication in ((51769428058, "failure"), (51655871011, "success")):
            rows = [fixture(row) for row in captures() if row["id"] == run_id]
            client = ReplayClient(*rows)
            read = client.request
            first = client.attempts[1]
            run = first["run"]
            annotations = {job["id"]: job.get("annotations", []) for job in first["jobs"]}

            def request(path):
                if path.startswith("check-runs/"):
                    return annotations[int(path.split("/")[1])]
                if path.startswith("git/commits/"):
                    return {"sha": run["candidate"], "parents": [{"sha": run["base"]}]}
                return read(path)

            client.request = request
            with tempfile.TemporaryDirectory() as directory, patch.object(
                    outcome, "read_job_log", side_effect=lambda _, job_id: client.logs.get(job_id, "")):
                path = Path(directory) / "record.json"
                report = outcome.collect_report(client, run_id, 2, record_path=path)
                data = json.loads(path.read_text())
            self.assertIn("inherited from attempt 1", report)
            self.assertEqual(data["totals"]["attempts"]["validation"], {"capacity": 1, "passed": 1})
            self.assertEqual(data["totals"]["candidates"]["total"], 1)
            latest = data["records"][1]
            self.assertEqual((latest["promotion"], latest["publication"]), ("success", publication))
            capture = outcome.find_job(latest["jobs"], outcome.CAPTURE)
            self.assertEqual((capture["origin_attempt"], capture["runtime_seconds"]), (1, 0))
            self.assertIn(str(outcome.find_job(first["jobs"], outcome.CAPTURE)["id"]), capture["origin_url"])
            self.assertNotIn("Validate frozen", json.dumps(data))

    def test_rerun_preserves_interruption_after_suites_passed(self):
        first = load_fixture(PROMOTED)
        first["run"]["conclusion"] = "cancelled"
        for job in first["jobs"]:
            if job["name"] in {outcome.PROMOTE, outcome.PUBLISH}:
                job["conclusion"] = "cancelled"
        second = load_fixture(PROMOTED)
        second["run"]["run_attempt"] = 2
        second["jobs"] = [dict(job, run_attempt=2) for job in second["jobs"]]
        client = ReplayClient(first, second)
        with tempfile.TemporaryDirectory() as directory, patch.object(
                outcome, "read_job_log", side_effect=lambda _, job_id: client.logs.get(job_id, "")):
            path = Path(directory) / "record.json"
            outcome.collect_report(client, PROMOTED, 1, record_path=path)
            original = json.loads(path.read_text())["records"][0]
            outcome.collect_report(client, PROMOTED, 2, record_path=path)
            records = json.loads(path.read_text())["records"]
            self.assertEqual(original["validation"], "interrupted")
            self.assertEqual(records[0], original)
            self.assertEqual(records[1]["validation"], "passed")
            # A stale response cannot supply the earlier conclusion or capture.
            first["run"]["run_attempt"] = 2
            outcome.collect_report(client, PROMOTED, 2, record_path=path)
            missing = json.loads(path.read_text())["records"][0]
            self.assertEqual(missing["validation"], "unknown")
            self.assertIsNone(missing["candidate"])

    def test_overlapping_reports_retain_first_failure_and_count_carried_changes_once(self):
        first = dict(repository=REPOSITORY, run_id=10, attempt=1, base="a", candidate="b", jobs=[],
                     validation="rejected", first_actionable_job={"id": 7}, changes=["b"],
                     promotion="skipped", publication="skipped")
        later = dict(first, run_id=12, candidate="c", changes=["b", "c"])
        retry = dict(first, attempt=2, validation="passed", promotion="success", first_actionable_job=None)
        totals = telemetry.summarize([later, first, retry, first])
        self.assertEqual(totals["attempts"]["total"], 3)
        self.assertEqual(totals["candidates"]["validation"], {"passed": 1, "rejected": 1})
        self.assertEqual(totals["candidate_results"][0]["first_actionable_job"], {"id": 7})
        self.assertEqual((totals["unique_changes"], totals["carried_changes"]), (2, 1))


class EvidenceTests(unittest.TestCase):
    def setUp(self):
        self.lost = dict(id=10, name="native / macOS", conclusion="cancelled", runner_name="", runner_id=0,
                         completed_at="2026-12-25T12:00:00Z")
        self.annotation = dict(annotation_level="failure", message=ci.ACQUISITION_MESSAGE)
        self.gate = dict(id=11, name="native / Ubuntu Clang", conclusion="failure")

    def test_aggregate_alone_is_unknown_and_never_authorizes_a_retry(self):
        facts = ci.classify_evidence([self.gate])
        self.assertEqual(facts.validation, "unknown")
        self.assertFalse(ci.retry_candidates(Mock(), [self.gate])[0])
        with self.assertRaises(develop_health.HealthError):
            develop_health.classify_batch({"id": 3}, [self.gate])

    def test_conflicts_truncation_and_stale_attempts_cannot_trigger_retries(self):
        client = Mock()
        client.request.return_value = [self.annotation]
        unrelated = dict(self.lost, name="windows / tests")
        self.assertFalse(ci.retry_candidates(client, [unrelated, self.gate])[0])
        for job in (dict(self.lost, runner_id=1), dict(self.lost, steps=[{"name": "Set up"}])):
            self.assertEqual(ci.read_evidence(client.request, [job]).validation, "unknown")
            self.assertFalse(ci.retry_candidates(client, [job])[0])
        client.request.return_value = [dict(self.annotation, message="prefix " + ci.ACQUISITION_MESSAGE)]
        self.assertFalse(ci.retry_candidates(client, [self.lost])[0])
        client.request.return_value = [self.annotation] * ci.ANNOTATION_LIMIT
        with self.assertRaises(ci.BatchError):
            ci.retry_candidates(client, [self.lost])
        with self.assertRaises(ci.BatchError):
            ci.retry_candidates(client, [dict(self.lost, run_attempt=1)], attempt=2)
        for final in ([], [self.gate]):
            client.request.side_effect = [{"jobs": [self.gate], "total_count": 2}, {"jobs": final, "total_count": 2}]
            with self.assertRaises(ci.BatchError):
                ci.list_run_jobs(client, 17)

    def test_annotated_timeout_survives_runner_loss_and_copied_job_ids(self):
        timeout = dict(self.lost, id=12, name="browser / build", runner_name="hosted", runner_id=1,
                       steps=[{"started_at": "2026-12-25T11:00:00Z", "conclusion": "cancelled"}])
        message = dict(self.annotation, message="The job has exceeded the maximum execution time of 1h0m0s")
        jobs = [self.lost, timeout, self.gate]
        client = Mock()
        client.request.side_effect = lambda path: [self.annotation if "/10/" in path else message]
        evidence = ci.read_evidence(client.request, jobs)
        self.assertEqual(evidence.failures, (timeout,))
        self.assertFalse(ci.retry_candidates(client, jobs)[0])
        copies = [dict(job, id=job["id"] + 10) for job in jobs]
        repeated = ci.classify_evidence(copies, {}, ci.copy_reasons(evidence))
        self.assertEqual(repeated.failures, (copies[1],))
        self.assertEqual(repeated.unacquired, (copies[0],))

    def test_delivery_runner_loss_preserves_validation_and_retry_scope(self):
        for name in (outcome.PROMOTE, outcome.PUBLISH):
            with self.subTest(job=name):
                fixture = load_fixture(PROMOTED)
                run = dict(fixture["run"], conclusion="cancelled")
                jobs = fixture["jobs"]
                lost = outcome.find_job(jobs, name)
                lost.update(conclusion="cancelled", runner_name="", runner_id=0, steps=[])
                if name == outcome.PROMOTE:
                    outcome.find_job(jobs, outcome.PUBLISH).update(conclusion="skipped", steps=[])
                client = Mock()
                client.request.return_value = [self.annotation]
                facts = ci.read_evidence(client.request, jobs, conclusion=run["conclusion"])
                self.assertEqual(facts.validation, "passed")
                self.assertFalse(develop_health.classify_batch(run, jobs, evidence=facts).is_red)
                self.assertEqual(ci.retry_candidates(client, jobs)[0], [lost])
                report = outcome.render_report(REPOSITORY, run, jobs, {}, None, [], {}, {}, evidence=facts)
                self.assertIn("**Promotion incomplete**" if name == outcome.PROMOTE else "**Promoted**", report)
                self.assertIn("Validation: passed", report)
                self.assertIn("## Jobs without a hosted runner", report)

    def test_publication_retry_does_not_count_a_copied_promotion_twice(self):
        first = load_fixture(PROMOTED)
        second = load_fixture(PROMOTED)
        second["run"].update(run_attempt=2, conclusion="failure")
        for job in second["jobs"]:
            job.update(id=job["id"] + 1, run_attempt=2)
        outcome.find_job(second["jobs"], outcome.PUBLISH)["conclusion"] = "failure"
        client = ReplayClient(first, second)
        with tempfile.TemporaryDirectory() as directory, patch.object(
                outcome, "read_job_log", side_effect=lambda _, job_id: client.logs.get(job_id, "")):
            path = Path(directory) / "record.json"
            report = outcome.collect_report(client, PROMOTED, 2, record_path=path)
            totals = json.loads(path.read_text())["totals"]
        self.assertIn("**Previously promoted**", report)
        self.assertEqual(totals["attempts"]["promotion"], {"success": 1, "reused": 1})
        self.assertEqual(totals["candidates"]["promotion"], {"success": 1})
        self.assertEqual(totals["candidates"]["publication"], {"failure": 1})

    def test_missing_report_never_enters_promotion_or_admission(self):
        client = ReplayClient(load_fixture(PROMOTED))
        read = client.request

        def unavailable(path):
            if "/jobs?" in path:
                raise ci.BatchError("unavailable")
            return read(path)

        client.request = unavailable
        with patch.object(ci, "promote") as promote:
            self.assertIn("**Unknown**", client.report())
            promote.assert_not_called()
        self.assertTrue(all("attempts/1" in path for path in client.paths))


if __name__ == "__main__":
    unittest.main()
