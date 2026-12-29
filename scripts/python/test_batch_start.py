#!/usr/bin/env python3
from __future__ import annotations

from itertools import count
from pathlib import Path
import re
import unittest
from unittest import mock

import batch_ci
import batch_start


MAIN = "a" * 40
DEVELOP = "d" * 40
ATTEMPTED = "c" * 40
CAPTURED = "2026-12-24T01:55:25Z"
AFTER = "2026-12-24T04:57:44Z"
BEFORE = "2026-12-24T01:37:18Z"
EDITOR = "windows / MSVC host and D3D12 / Editor"
SDK = "native / Development and SDK"
GATE = "native / Ubuntu Clang"


JOB_IDS = count(1)


def job(name, conclusion="success", **fields):
    return {"id": next(JOB_IDS), "name": name, "conclusion": conclusion, "runner_name": "GitHub Actions 1",
            "completed_at": CAPTURED, "status": "completed" if conclusion else "in_progress", **fields}


def batch(run_id, *jobs, status="completed", conclusion="failure", promotion="skipped", head_sha=MAIN):
    """A run whose suites started; promotion is None while they still run."""
    return {"id": run_id, "status": status, "conclusion": conclusion, "head_sha": head_sha, "run_attempt": 1,
            "updated_at": "2026-12-24T02:57:06Z",
            "jobs": [job(batch_ci.CAPTURE_JOB), *jobs, job(batch_ci.PROMOTION_JOB, promotion)]}


def idle(run_id, *, status="completed", head_sha=MAIN):
    """A run that captured nothing, or has not captured yet."""
    return {"id": run_id, "status": status, "conclusion": "cancelled" if status == "completed" else None,
            "head_sha": head_sha, "run_attempt": 1, "updated_at": AFTER,
            "jobs": [job(batch_ci.CAPTURE_JOB), job("native", "skipped")] if status == "completed" else []}


def merged(*declared, merged_at=AFTER, updated_at=None):
    return {"merged_at": merged_at, "updated_at": updated_at or merged_at or AFTER,
            "body": "Fixes the batch.\n" + "".join(f"Batch-Fix: {name}\n" for name in declared)}


class Client:
    def __init__(self, *runs, pulls=(), annotations=(), develop=DEVELOP, attempted=ATTEMPTED, is_descendant=True):
        self.runs = sorted(runs, key=lambda run: run["id"], reverse=True)
        self.pulls = list(pulls)
        self.annotations = annotations
        self.heads = {"main": MAIN, "develop": develop, batch_ci.ATTEMPT_BRANCH: attempted}
        self.is_descendant = is_descendant
        self.posts = []
        self.pull_pages = 0

    def head(self, branch):
        return self.heads[branch]

    def is_ancestor(self, base, head):
        return self.is_descendant

    def request(self, path, method="GET", data=None):
        if method == "POST":
            self.posts.append((path, data))
            return None
        if path.startswith("actions/workflows/batch-ci.yml/runs?branch=main&per_page="):
            return {"workflow_runs": [{key: value for key, value in run.items() if key != "jobs"} for run in self.runs]}
        match = re.match(r"actions/runs/(\d+)(/(?:attempts/\d+/)?jobs)?", path)
        if match is not None:
            run = next(run for run in self.runs if run["id"] == int(match.group(1)))
            return {"total_count": len(run["jobs"]), "jobs": run["jobs"]} if match.group(2) else run
        if path.startswith("pulls?state=closed&base=develop&sort=updated&direction=desc"):
            self.pull_pages += 1
            page, size = int(path.rsplit("=", 1)[1]), batch_ci.PULL_REQUEST_PAGE_SIZE
            return self.pulls[(page - 1) * size:page * size]
        if path.startswith("check-runs/"):
            return [{"message": message, "annotation_level": "failure"} for message in self.annotations]
        raise AssertionError(path)

    get = request


class DecisionTests(unittest.TestCase):
    def decide(self, client, completed=None):
        should_start, reason = batch_start.decide(client, current_run_id=1000, completed_run_id=completed)
        self.assertEqual(client.posts, [])
        return should_start, reason

    def assert_waits(self, client, reason, completed=None):
        should_start, reported = self.decide(client, completed)
        self.assertFalse(should_start, reported)
        self.assertIn(reason, reported)

    def test_new_changes_start_a_batch_when_none_runs_and_the_last_one_passed(self):
        passed = batch(42, job(SDK), conclusion="success", promotion="success")
        self.assertTrue(self.decide(Client(idle(43), passed))[0])
        self.assertTrue(self.decide(Client(passed), completed=42)[0])
        self.assertTrue(self.decide(Client())[0])

    def test_nothing_new_to_validate_starts_nothing(self):
        self.assert_waits(Client(develop=MAIN), "no unpromoted changes")
        self.assert_waits(Client(attempted=DEVELOP), "already attempted")
        self.assert_waits(Client(is_descendant=False), "does not descend from main")

    def test_a_waiting_or_healthy_batch_is_never_joined_by_another(self):
        # A request per merge replaced the pending run every time and filled the run list.
        healthy = batch(42, job(SDK, None), status="in_progress", conclusion=None, promotion=None)
        self.assert_waits(Client(healthy), "is validating")
        self.assert_waits(Client(idle(43, status="pending"), healthy), "already waiting")
        self.assert_waits(Client(idle(43, status="queued")), "already waiting")
        # The native gate alone reports a lost runner; the retry continues that batch.
        self.assert_waits(Client(batch(42, job(GATE, "failure"), status="in_progress", conclusion=None, promotion=None)),
                          "is validating")

    def test_a_red_batch_needs_a_declared_fix_for_every_failed_job(self):
        red = batch(42, job(SDK, "failure"), job(EDITOR, "failure"), job(GATE, "failure"))
        self.assert_waits(Client(red), f"Batch-Fix for: {SDK}, {EDITOR}.")
        self.assert_waits(Client(red, pulls=[merged(EDITOR)]), f"Batch-Fix for: {SDK}.")
        # Different pull requests may fix different jobs; the aggregate gate needs no fix of its own.
        self.assertTrue(self.decide(Client(red, pulls=[merged(SDK), merged(), merged(EDITOR)]))[0])

    def test_only_fixes_merged_after_the_capture_count(self):
        red = batch(42, job(SDK, "failure"))
        self.assert_waits(Client(red, pulls=[merged(SDK, merged_at=None)]), SDK)
        self.assert_waits(Client(red, pulls=[merged(SDK, merged_at=BEFORE, updated_at=AFTER)]), SDK)

    def test_the_pull_request_scan_stops_at_the_capture_and_is_bounded(self):
        red = batch(42, job(SDK, "failure"))
        size = batch_ci.PULL_REQUEST_PAGE_SIZE
        client = Client(red, pulls=[*([merged()] * size), merged(SDK), *([merged(merged_at=BEFORE)] * 3 * size)])
        self.assertTrue(self.decide(client)[0])
        self.assertEqual(client.pull_pages, 2)
        client = Client(red, pulls=[merged()] * size * (batch_ci.MAX_PULL_REQUEST_PAGES + 5))
        self.assert_waits(client, SDK)
        self.assertEqual(client.pull_pages, batch_ci.MAX_PULL_REQUEST_PAGES)

    def test_a_running_red_batch_gets_a_successor_once_its_failures_are_fixed(self):
        red = batch(42, job(SDK, "failure"), job(EDITOR, None), status="in_progress", conclusion=None, promotion=None)
        self.assert_waits(Client(red), SDK)
        self.assertTrue(self.decide(Client(red, pulls=[merged(SDK)]))[0])
        self.assert_waits(Client(idle(43, status="pending"), red, pulls=[merged(SDK)]), "already waiting")

    def test_runs_that_validated_nothing_do_not_repeat(self):
        # Current main captured nothing, so the next run would not either: no endless loop.
        self.assert_waits(Client(idle(43)), "captured nothing", completed=43)
        # A dispatched run that waited while main advanced had outdated definitions.
        self.assertTrue(self.decide(Client(idle(43, head_sha="b" * 40)), completed=43)[0])

    def test_a_batch_cancelled_by_hand_starts_nothing_and_does_not_count_as_red(self):
        by_hand = batch(42, job(SDK, "success"), job(EDITOR, "cancelled"), conclusion="cancelled", promotion="cancelled")
        self.assert_waits(Client(by_hand), "interrupted", completed=42)
        rejected = dict(by_hand, jobs=[*by_hand["jobs"], job(SDK, "failure")])
        self.assert_waits(Client(rejected), SDK, completed=42)
        self.assertTrue(self.decide(Client(by_hand))[0])
        # The batch before it still decides.
        self.assert_waits(Client(by_hand, batch(41, job(EDITOR, "failure"))), EDITOR)

    def test_a_batch_stopped_early_is_red(self):
        stopped = batch(42, job(SDK, "failure"), job(EDITOR, "cancelled"), job(batch_ci.STOP_JOB, "cancelled"),
                        conclusion="cancelled", promotion="cancelled")
        self.assert_waits(Client(stopped), SDK, completed=42)
        self.assertTrue(self.decide(Client(stopped, pulls=[merged(SDK)]), completed=42)[0])

    def test_a_pending_runner_retry_keeps_the_slot_and_lost_runners_need_no_fix(self):
        lost = batch(42, job("native / macOS", "cancelled", runner_name=""), job(GATE, "failure"), conclusion="cancelled")
        with mock.patch("batch_ci.run_awaiting_retry", return_value=42) as awaited:
            self.assert_waits(Client(lost, annotations=[batch_ci.ACQUISITION_MESSAGE]), "about to retry", completed=42)
            awaited.assert_called_once_with(mock.ANY, 1000, now=None)
        with mock.patch("batch_ci.run_awaiting_retry", return_value=None):
            self.assertTrue(self.decide(Client(lost, annotations=[batch_ci.ACQUISITION_MESSAGE]), completed=42)[0])
            # A real failure beside the lost runner still needs its fix.
            red = dict(lost, jobs=[*lost["jobs"], job(SDK, "failure")])
            self.assert_waits(Client(red), f"Batch-Fix for: {SDK}.")


class RequestTests(unittest.TestCase):
    def test_one_dispatch_waits_until_the_run_list_shows_it(self):
        client = Client(idle(43))
        sleeps = []

        def sleep(seconds):
            sleeps.append(seconds)
            if len(sleeps) == 3:
                client.runs.insert(0, idle(44, status="queued"))
        self.assertEqual(batch_start.request_batch(client, seen_run_id=43, sleep=sleep), "Requested batch run 44.")
        self.assertEqual(client.posts, [("actions/workflows/batch-ci.yml/dispatches", {"ref": "main"})])
        self.assertEqual(len(sleeps), 3)

    def test_a_newer_run_before_dispatch_prevents_a_duplicate(self):
        # Replays the 2026-12-29 race where runner retry dispatched 52546398056 between
        # batch_start.evaluate() and batch_start.request_batch().
        client = Client(idle(52546398056, status="queued"), batch(52477526652, job(SDK, "failure")))
        message = batch_start.request_batch(client, seen_run_id=52477526652, sleep=lambda seconds: None)
        self.assertEqual(message, "Batch run 52546398056 appeared before this request was sent; no batch requested.")
        self.assertEqual(client.posts, [])
        # Also guards when evaluate() observed an empty run list (seen_run_id=0).
        empty_client = Client()
        should_start, _, seen_run_id = batch_start.evaluate(empty_client, current_run_id=1000)
        self.assertEqual((should_start, seen_run_id), (True, 0))
        empty_client.runs.append(idle(10, status="queued"))
        message = batch_start.request_batch(empty_client, seen_run_id=seen_run_id, sleep=lambda seconds: None)
        self.assertEqual(message, "Batch run 10 appeared before this request was sent; no batch requested.")
        self.assertEqual(empty_client.posts, [])

    def test_an_unlisted_run_is_reported_without_another_request(self):
        client = Client()
        self.assertIn("not listed", batch_start.request_batch(client, sleep=lambda seconds: None))
        self.assertEqual(len(client.posts), 1)

    def run_main(self, evaluation, **variables):
        environment = {"GITHUB_REF": "refs/heads/develop", "GITHUB_REPOSITORY": "example/engine",
                       "GH_TOKEN": "test-token", "GITHUB_RUN_ID": "1000", "COMPLETED_RUN_ID": "",
                       "GITHUB_STEP_SUMMARY": "", **variables}
        with (mock.patch.dict("os.environ", environment), mock.patch("batch_start.request_batch") as request,
              mock.patch("batch_start.evaluate", side_effect=[evaluation]) as evaluate, mock.patch("builtins.print")):
            request.return_value = "Requested."
            return batch_start.main(), request.call_args, evaluate.call_args

    def test_command_requests_only_what_was_decided_and_only_from_trusted_branches(self):
        code, request, call = self.run_main((True, "x", 42), COMPLETED_RUN_ID="42")
        self.assertEqual((code, request.kwargs, call.kwargs),
                         (0, {"seen_run_id": 42}, {"current_run_id": 1000, "completed_run_id": 42}))
        code, request, call = self.run_main((False, "x", None), GITHUB_REF="refs/heads/main")
        self.assertEqual((code, request, call.kwargs["completed_run_id"]), (0, None, None))
        self.assertEqual(self.run_main((True, "x", 42), GITHUB_REF="refs/pull/7/merge")[:2], (1, None))
        self.assertEqual(self.run_main(batch_ci.BatchError("HTTP 502"))[:2], (1, None))


class WorkflowTests(unittest.TestCase):
    ROOT = Path(__file__).resolve().parents[2]

    def test_starter_runs_trusted_code_one_at_a_time_and_never_on_pull_requests(self):
        workflow = (self.ROOT / ".github/workflows/batch-start.yml").read_text()
        coordinator = (self.ROOT / ".github/workflows/batch-ci.yml").read_text()
        triggers, jobs = workflow.split("\npermissions:\n", 1)
        self.assertIn("\n  push:\n    branches: [develop]\n", triggers)
        self.assertIn(f"    workflows: [{coordinator.splitlines()[0].removeprefix('name: ')}]\n"
                      "    types: [completed]\n    branches: [main]\n", triggers)
        self.assertNotRegex(triggers, r"(?m)^  (pull_request|pull_request_target|schedule):")
        self.assertIn("concurrency:\n  group: batch-start\n  cancel-in-progress: false\n", jobs)
        # The coordinator skips every job while batches are disabled, which would look
        # like a completed run to answer with another.
        self.assertIn("    if: vars.BATCH_CI_ENABLED == 'true'\n", jobs)
        self.assertIn("    permissions:\n      contents: read\n      actions: write\n      checks: read\n"
                      "      pull-requests: read\n    steps:", jobs)
        self.assertNotIn("secrets.", workflow)
        self.assertIn("COMPLETED_RUN_ID: ${{ github.event.workflow_run.id || inputs.run_id }}\n"
                      "        run: python3 scripts/python/batch_start.py\n", jobs)
        # Listing polls fit the job limit.
        self.assertLess(batch_start.APPEARANCE_INTERVAL_SECONDS * batch_start.MAX_APPEARANCE_POLLS, 5 * 60 / 2)


if __name__ == "__main__":
    unittest.main()
