#!/usr/bin/env python3
"""Start the next develop batch when one would be useful and none is waiting.

GitHub starts far fewer scheduler ticks than batch-ci.yml asks for, so merged work
waited hours for a batch. This runs when develop moves and when a batch completes.
It requests a batch only after reading what the coordinator is already doing: a
request per merge (retired on 2026-11-13) filled the run list with replaced runs.
"""
from __future__ import annotations

from datetime import datetime
import os
from pathlib import Path
import sys
import time

import batch_ci
import develop_health


# Re-exported for callers/tests; owned by batch_ci so both dispatchers share one policy.
APPEARANCE_INTERVAL_SECONDS = batch_ci.APPEARANCE_INTERVAL_SECONDS
MAX_APPEARANCE_POLLS = batch_ci.MAX_APPEARANCE_POLLS


class GitHub(batch_ci.GitHub):
    """The coordinator's client with the read method develop health's helpers call."""

    def get(self, path: str):
        return self.request(path)


def has_suites(jobs: list[dict]) -> bool:
    return any(batch_ci.is_suite_job(job.get("name")) for job in jobs)


def describe_unfixed(run_id: int, unfixed: list[str]) -> str:
    return (f"Batch {run_id} is red and no merged pull request declares a Batch-Fix for: {', '.join(unfixed)}. "
            "A new batch would fail again; the schedule or a manual dispatch still starts one.")


def ignored_completion(client, run_id: int, base: str) -> str | None:
    """Return why the batch run that just completed must not lead to another, if so.

    A run that captured nothing although it used current main would do the same again,
    so answering it with another run could repeat without end.
    """
    run = client.request(f"actions/runs/{int(run_id)}")
    jobs = batch_ci.list_run_jobs(client, run_id)
    if not has_suites(jobs):
        return f"Batch run {run_id} captured nothing." if run.get("head_sha") == base else None
    if (run.get("conclusion") == "cancelled" and not batch_ci.has_run_to_end(jobs)
            and develop_health.read_batch(client, run, jobs) is None):
        return f"Batch run {run_id} was interrupted without a confirmed rejection."
    return None


def evaluate(client, *, current_run_id: int, completed_run_id: int | None = None,
             now: datetime | None = None) -> tuple[bool, str, int | None]:
    """Return whether to request a batch now, the reason, and the highest run ID observed."""
    base = client.head("main")
    candidate = client.head("develop")
    if candidate == base:
        return False, "develop has no unpromoted changes.", None
    if candidate == client.head(batch_ci.ATTEMPT_BRANCH):
        return False, f"develop {candidate} was already attempted.", None
    if not client.is_ancestor(base, candidate):
        return False, "develop does not descend from main; reconcile the branches first.", None
    if completed_run_id is not None and (reason := ignored_completion(client, completed_run_id, base)) is not None:
        return False, reason, None

    runs = sorted(batch_ci.list_batch_runs(client), key=lambda run: run["id"], reverse=True)
    seen_run_id = runs[0]["id"] if runs else 0
    active = [(run, batch_ci.list_run_jobs(client, run["id"])) for run in runs if run.get("status") != "completed"]
    for run, jobs in active:
        if not has_suites(jobs):
            return False, f"Batch run {run['id']} is already waiting to capture develop.", seen_run_id
    if active:
        run, jobs = active[0]
        facts = batch_ci.read_evidence(client.request, jobs, run_id=run["id"], attempt=run["run_attempt"])
        failed = frozenset(job["name"] for job in facts.failures)
        if not failed:
            return False, f"Batch {run['id']} is validating; its completion leads to the next one.", seen_run_id
        unfixed = batch_ci.unfixed_failures(client, jobs, failed)
        if unfixed:
            return False, describe_unfixed(run["id"], unfixed), seen_run_id
        return True, f"Batch {run['id']} is red and merged pull requests declare every failed job fixed.", seen_run_id

    awaited = batch_ci.run_awaiting_retry(client, current_run_id, now=now)
    if awaited is not None:
        return False, f"{batch_ci.describe_awaited_run(awaited)} and is about to retry them.", seen_run_id
    for run in runs:
        jobs = batch_ci.list_run_jobs(client, run["id"])
        if not has_suites(jobs):
            continue
        health = develop_health.read_batch(client, run, jobs)
        if health is None:
            continue
        unfixed = batch_ci.unfixed_failures(client, jobs, frozenset(health.failed_jobs))
        if unfixed:
            return False, describe_unfixed(run["id"], unfixed), seen_run_id
        break
    return True, f"develop {candidate} is not validated and no batch is running.", seen_run_id


def decide(client, *, current_run_id: int, completed_run_id: int | None = None,
           now: datetime | None = None) -> tuple[bool, str]:
    """Return whether to request a batch now, and the reason to report."""
    should_start, reason, _ = evaluate(client, current_run_id=current_run_id, completed_run_id=completed_run_id,
                                       now=now)
    return should_start, reason


def request_batch(client, *, seen_run_id: int | None = None, sleep=time.sleep) -> str:
    """Dispatch one batch on main if no newer run appeared, then wait until the run list shows it."""
    known = max((run["id"] for run in batch_ci.list_batch_runs(client)), default=0)
    if seen_run_id is not None and known > seen_run_id:
        return f"Batch run {known} appeared before this request was sent; no batch requested."
    # Thanks to GitHub, "Triggering a workflow": GITHUB_TOKEN may start a workflow this way.
    # https://docs.github.com/en/actions/how-tos/write-workflows/choose-when-workflows-run/trigger-a-workflow
    client.request(f"actions/workflows/{batch_ci.BATCH_WORKFLOW}/dispatches", "POST", {"ref": "main"})
    newest = batch_ci.wait_for_batch_run(client, known, sleep=sleep)
    if newest is not None:
        return f"Requested batch run {newest}."
    return "Requested a batch; GitHub has not listed its run yet."


def main() -> int:
    try:
        # develop's own revision runs after a push, main's after a batch completes.
        if os.environ.get("GITHUB_REF") not in {"refs/heads/main", "refs/heads/develop"}:
            raise batch_ci.BatchError("Batches may be requested only from main or develop.")
        client = GitHub(os.environ["GITHUB_REPOSITORY"], os.environ["GH_TOKEN"])
        completed = os.environ.get("COMPLETED_RUN_ID", "")
        should_start, reason, seen_run_id = evaluate(client, current_run_id=int(os.environ["GITHUB_RUN_ID"]),
                                                     completed_run_id=int(completed) if completed else None)
        lines = [reason, request_batch(client, seen_run_id=seen_run_id) if should_start else "No batch requested."]
        summary = "### Next batch\n\n" + "\n".join(f"- {line}" for line in lines) + "\n"
        print(summary, end="")
        if os.environ.get("GITHUB_STEP_SUMMARY"):
            with Path(os.environ["GITHUB_STEP_SUMMARY"]).open("a", encoding="utf-8") as stream:
                stream.write(summary)
        return 0
    except (batch_ci.BatchError, develop_health.HealthError, KeyError, TypeError, ValueError, OSError) as error:
        print(f"Batch start: {error} The schedule still starts batches.", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
