"""Exercise the nightly profiling runner retry against scripted run attempts."""
from __future__ import annotations

from datetime import datetime, timedelta, timezone
from pathlib import Path
import re
import unittest

import batch_ci
import performance_retry
from test_batch_ci import read_permissions, split_jobs

ROOT = Path(__file__).resolve().parents[2]
START = datetime(2026, 12, 29, 12, tzinfo=timezone.utc)
RUN = 42


def lane(job_id, name="macos", conclusion="success", runner="GitHub Actions 1", completed_at="2026-12-29T11:20:00Z"):
    return {"id": job_id, "name": f"Hosted runtime profile ({name})", "status": "completed", "conclusion": conclusion,
            "runner_name": runner, "runner_id": 1 if runner else 0, "completed_at": completed_at,
            "steps": [{"name": "Profile", "conclusion": conclusion, "started_at": "t1"}] if runner else []}


def lost(job_id, name="macos", completed_at="2026-12-29T11:20:00Z"):
    return lane(job_id, name, "cancelled", "", completed_at)


class Client:
    """Serves one run whose attempts are job listings; annotated jobs found no runner."""

    def __init__(self, attempts, annotated=(), run=None, is_last_attempt_running=False):
        self.attempts = attempts
        self.attempt = 1
        self.annotated = set(annotated)
        self.run = {"id": RUN, "path": performance_retry.WORKFLOW_PATH, "event": "schedule", "head_branch": "main",
                    **(run or {})}
        self.is_last_attempt_running = is_last_attempt_running
        self.reruns = []

    def request(self, path, method="GET", data=None):
        if method == "POST":
            self.reruns.append(int(re.fullmatch(r"actions/jobs/(\d+)/rerun", path).group(1)))
            self.attempt += 1
            return {}
        if path == f"actions/runs/{RUN}":
            is_running = self.is_last_attempt_running and self.attempt == len(self.attempts)
            return {**self.run, "run_attempt": self.attempt, "status": "in_progress" if is_running else "completed"}
        match = re.match(rf"actions/runs/{RUN}/(?:attempts/(\d+)/)?jobs", path)
        if match:
            jobs = self.attempts[int(match.group(1) or self.attempt) - 1]
            return {"total_count": len(jobs), "jobs": jobs}
        match = re.match(r"check-runs/(\d+)/annotations", path)
        if match:
            return ([{"message": batch_ci.ACQUISITION_MESSAGE, "annotation_level": "failure"}]
                    if int(match.group(1)) in self.annotated else [])
        raise AssertionError(path)


def run_retry(client):
    now = [START]

    def sleep(seconds):
        now[0] += timedelta(seconds=seconds)

    is_missing, lines = performance_retry.retry_lanes(client, RUN, clock=lambda: now[0], sleep=sleep)
    return is_missing, lines, now[0] - START


class RetryTests(unittest.TestCase):
    def test_lost_lane_is_rerun_until_it_gets_a_runner(self):
        client = Client([[lane(1, "ubuntu"), lost(2)], [lane(3, "ubuntu"), lost(4, completed_at="t2")],
                         [lane(5, "ubuntu"), lane(6)]], annotated=(2, 4))
        is_missing, lines, elapsed = run_retry(client)
        self.assertEqual((is_missing, client.reruns), (False, [2, 4]))
        self.assertIn("re-running macos", lines[0])
        self.assertIn("got a runner", lines[-1])
        self.assertGreaterEqual(elapsed.total_seconds(), 2 * performance_retry.RETRY_DELAY_SECONDS)

    def test_a_failure_on_one_lane_does_not_block_or_repeat(self):
        client = Client([[lane(1, "ubuntu", "failure"), lost(2)], [lane(3, "ubuntu", "failure"), lane(4)]], annotated=(2,))
        self.assertEqual((run_retry(client)[0], client.reruns), (False, [2]))

    def test_started_or_unannotated_lanes_are_never_rerun(self):
        for job, annotated in ((lane(2, conclusion="failure"), ()), (lane(2, conclusion="cancelled"), (2,)), (lost(2), ())):
            with self.subTest(job=job, annotated=annotated):
                client = Client([[lane(1, "ubuntu"), job]], annotated=annotated)
                is_missing, lines, _ = run_retry(client)
                self.assertEqual((is_missing, client.reruns), (False, []))
                self.assertIn("No hosted lane", lines[-1])

    def test_two_lost_lanes_take_turns(self):
        # The re-run attempt copies the other lane under a new id, without its annotation.
        client = Client([[lost(1, "ubuntu", "t1"), lost(2, "macos", "t2")], [lost(3, "ubuntu", "t3"), lost(4, "macos", "t2")],
                         [lost(5, "ubuntu", "t3"), lane(6)], [lane(7, "ubuntu"), lane(8)]], annotated=(1, 2, 3))
        self.assertEqual((run_retry(client)[0], client.reruns), (False, [1, 4, 5]))

    def test_rounds_are_bounded_and_named_as_capacity(self):
        identifiers = list(range(10, 11 + performance_retry.MAX_RETRIES))
        client = Client([[lost(identifier, completed_at=f"t{identifier}")] for identifier in identifiers], annotated=identifiers)
        is_missing, lines, elapsed = run_retry(client)
        self.assertEqual((is_missing, client.reruns), (True, identifiers[:-1]))
        self.assertIn("macos after 6 retries. This is runner capacity", lines[-1])
        self.assertLess(elapsed.total_seconds(), performance_retry.RETRY_LIMIT_SECONDS)

    def test_a_lane_still_measuring_at_the_limit_is_not_missing(self):
        for runner, expected in (("GitHub Actions 2", False), ("", True)):
            with self.subTest(runner=runner):
                running = {**lane(3, conclusion=None, runner=runner), "status": "in_progress" if runner else "queued"}
                client = Client([[lost(2)], [running]], annotated=(2,), is_last_attempt_running=True)
                is_missing, lines, _ = run_retry(client)
                self.assertEqual((is_missing, client.reruns), (expected, [2]))
                self.assertIn("still measuring" if runner else "without a runner: macos", lines[-1])

    def test_only_scheduled_performance_runs_on_main_are_accepted(self):
        for run in ({"path": ".github/workflows/batch-ci.yml"}, {"event": "workflow_dispatch"}, {"head_branch": "develop"}):
            with self.subTest(run=run):
                client = Client([[lost(2)]], annotated=(2,), run=run)
                with self.assertRaises(batch_ci.BatchError):
                    run_retry(client)
                self.assertEqual(client.reruns, [])

    def test_another_attempt_supersedes_the_retry(self):
        client = Client([[lost(2)], [lane(3)]], annotated=(2,))

        def sleep(_seconds):
            client.attempt = 2

        is_missing, lines = performance_retry.retry_lanes(client, RUN, clock=lambda: START, sleep=sleep)
        self.assertEqual((is_missing, client.reruns), (False, []))
        self.assertIn("superseded", lines[-1])


class ReportTests(unittest.TestCase):
    def test_summary_names_the_lost_lane_and_cause(self):
        client = Client([[lane(1, "ubuntu"), lost(2)]], annotated=(2,))
        summary = performance_retry.report_lost_lanes(client, RUN, 1)
        self.assertIn("Missing hosted lanes: macos", summary)
        self.assertIn("runner capacity, not a setup or sample failure", summary)

    def test_summary_is_empty_without_a_lost_lane(self):
        client = Client([[lane(1, "ubuntu", "failure"), lane(2)]])
        self.assertEqual(performance_retry.report_lost_lanes(client, RUN, 1), "")


class WorkflowTests(unittest.TestCase):
    def test_retry_runs_trusted_code_once_per_scheduled_run(self):
        workflow = (ROOT / ".github/workflows/performance-runner-retry.yml").read_text()
        nightly = (ROOT / performance_retry.WORKFLOW_PATH).read_text()
        name = re.search(r"(?m)^name: (.*)$", nightly).group(1)
        self.assertIn(f"    workflows: [{name}]\n    types: [completed]\n    branches: [main]\n", workflow)
        job = split_jobs(workflow)["retry"]
        for condition in ("workflow_run.event == 'schedule'", "workflow_run.run_attempt == 1", "workflow_run.conclusion != 'success'"):
            self.assertIn(f"github.event.{condition}", job)
        self.assertEqual(read_permissions(workflow, ""), {"contents": "read"})
        self.assertEqual(read_permissions(job, "    "), {"contents": "read", "actions": "write", "checks": "read"})
        self.assertIn("persist-credentials: false", job)
        self.assertNotIn("secrets.", job)
        limit = int(re.search(r"timeout-minutes: (\d+)", job).group(1)) * 60
        self.assertLess(performance_retry.RETRY_LIMIT_SECONDS, limit)

    def test_job_names_match_the_nightly_and_it_reports_lost_lanes(self):
        nightly = (ROOT / performance_retry.WORKFLOW_PATH).read_text()
        jobs = split_jobs(nightly)
        pattern = re.search(r"(?m)^    name: (.*)$", jobs["hosted"]).group(1)
        for name in re.findall(r"- lane: (\S+)", jobs["hosted"]):
            self.assertEqual(performance_retry.lane_name({"name": pattern.replace("${{ matrix.lane }}", name)}), name)
        self.assertIn("run: python3 scripts/python/performance_retry.py report", jobs["archive"])
        self.assertEqual(read_permissions(jobs["archive"], "    "), {"contents": "write", "actions": "read", "checks": "read"})


if __name__ == "__main__":
    unittest.main()
