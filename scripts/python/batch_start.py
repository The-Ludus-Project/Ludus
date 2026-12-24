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


# Pull request entries carry whole descriptions; this many stay below the response limit.
PULL_REQUEST_PAGE_SIZE = 30
MAX_PULL_REQUEST_PAGES = 10
# A dispatched run appears in the listing after a moment. Waiting for it, inside this
# workflow's concurrency group, keeps the next evaluation from requesting another.
APPEARANCE_INTERVAL_SECONDS = 5
MAX_APPEARANCE_POLLS = 12


class GitHub(batch_ci.GitHub):
    """The coordinator's client with the read method develop health's helpers call."""

    def get(self, path: str):
        return self.request(path)


def has_suites(jobs: list[dict]) -> bool:
    return any(batch_ci.is_suite_job(job.get("name")) for job in jobs)


def capture_time(jobs: list[dict]) -> datetime | None:
    """When the batch finished freezing its candidate; later merges are not part of it."""
    return next((batch_ci.parse_time(job.get("completed_at")) for job in jobs
                 if job.get("name") == batch_ci.CAPTURE_JOB), None)


def declared_fixes(client, since: datetime) -> frozenset[str]:
    """Return the failed batch jobs that pull requests merged into develop after since declare fixed."""
    fixes: set[str] = set()
    for page in range(1, MAX_PULL_REQUEST_PAGES + 1):
        # Thanks to GitHub, "REST API endpoints for pull requests", List pull requests:
        # a merge updates the pull request, so an entry updated before since was merged before it.
        # https://docs.github.com/en/rest/pulls/pulls#list-pull-requests
        pulls = client.request(f"pulls?state=closed&base=develop&sort=updated&direction=desc"
                               f"&per_page={PULL_REQUEST_PAGE_SIZE}&page={page}")
        if not isinstance(pulls, list):
            raise batch_ci.BatchError("The merged pull request listing is unavailable.")
        for pull in pulls:
            merged_at = batch_ci.parse_time(pull.get("merged_at"))
            if merged_at is not None and merged_at > since:
                fixes.update(develop_health.parse_declarations(pull.get("body")))
        if len(pulls) < PULL_REQUEST_PAGE_SIZE:
            break
        oldest = batch_ci.parse_time(pulls[-1].get("updated_at"))
        if oldest is None or oldest <= since:
            break
    return frozenset(fixes)


def unfixed_failures(client, jobs: list[dict], failed: frozenset[str]) -> list[str]:
    """Return the failed jobs of a rejected batch that no merged pull request declares fixed."""
    failed = failed - batch_ci.AGGREGATE_JOBS
    if not failed:
        return []
    captured_at = capture_time(jobs)
    if captured_at is None:
        raise batch_ci.BatchError("The rejected batch reports no capture time.")
    return sorted(failed - declared_fixes(client, captured_at))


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
            and develop_health.read_batch(client, run) is None):
        return f"Batch run {run_id} was cancelled by hand."
    return None


def decide(client, *, current_run_id: int, completed_run_id: int | None = None) -> tuple[bool, str]:
    """Return whether to request a batch now, and the reason to report."""
    base = client.head("main")
    candidate = client.head("develop")
    if candidate == base:
        return False, "develop has no unpromoted changes."
    if candidate == client.head(batch_ci.ATTEMPT_BRANCH):
        return False, f"develop {candidate} was already attempted."
    if not client.is_ancestor(base, candidate):
        return False, "develop does not descend from main; reconcile the branches first."
    if completed_run_id is not None and (reason := ignored_completion(client, completed_run_id, base)) is not None:
        return False, reason

    runs = sorted(batch_ci.list_batch_runs(client), key=lambda run: run["id"], reverse=True)
    active = [(run, batch_ci.list_run_jobs(client, run["id"])) for run in runs if run.get("status") != "completed"]
    for run, jobs in active:
        if not has_suites(jobs):
            return False, f"Batch run {run['id']} is already waiting to capture develop."
    if active:
        run, jobs = active[0]
        failed = frozenset(job["name"] for job in batch_ci.stopping_suite_jobs(jobs))
        if not failed:
            return False, f"Batch {run['id']} is validating; its completion leads to the next one."
        unfixed = unfixed_failures(client, jobs, failed)
        if unfixed:
            return False, describe_unfixed(run["id"], unfixed)
        return True, f"Batch {run['id']} is red and merged pull requests declare every failed job fixed."

    awaited = batch_ci.run_awaiting_retry(client, current_run_id)
    if awaited is not None:
        return False, f"{batch_ci.describe_awaited_run(awaited)} and is about to retry them."
    for run in runs:
        jobs = batch_ci.list_run_jobs(client, run["id"])
        if not has_suites(jobs):
            continue
        health = develop_health.read_batch(client, run)
        if health is None and not batch_ci.has_run_to_end(jobs):
            continue
        # A batch that ran to its end without a health result lost jobs only to runner capacity.
        unfixed = unfixed_failures(client, jobs, frozenset(health.failed_jobs if health is not None else ()))
        if unfixed:
            return False, describe_unfixed(run["id"], unfixed)
        break
    return True, f"develop {candidate} is not validated and no batch is running."


def request_batch(client, *, sleep=time.sleep) -> str:
    """Dispatch one batch on main and wait until the run list shows it."""
    known = max((run["id"] for run in batch_ci.list_batch_runs(client)), default=0)
    # Thanks to GitHub, "Triggering a workflow": GITHUB_TOKEN may start a workflow this way.
    # https://docs.github.com/en/actions/how-tos/write-workflows/choose-when-workflows-run/trigger-a-workflow
    client.request(f"actions/workflows/{batch_ci.BATCH_WORKFLOW}/dispatches", "POST", {"ref": "main"})
    for _ in range(MAX_APPEARANCE_POLLS):
        sleep(APPEARANCE_INTERVAL_SECONDS)
        newest = max((run["id"] for run in batch_ci.list_batch_runs(client)), default=0)
        if newest > known:
            return f"Requested batch run {newest}."
    return "Requested a batch; GitHub has not listed its run yet."


def main() -> int:
    try:
        # develop's own revision runs after a push, main's after a batch completes.
        if os.environ.get("GITHUB_REF") not in {"refs/heads/main", "refs/heads/develop"}:
            raise batch_ci.BatchError("Batches may be requested only from main or develop.")
        client = GitHub(os.environ["GITHUB_REPOSITORY"], os.environ["GH_TOKEN"])
        completed = os.environ.get("COMPLETED_RUN_ID", "")
        should_start, reason = decide(client, current_run_id=int(os.environ["GITHUB_RUN_ID"]),
                                      completed_run_id=int(completed) if completed else None)
        lines = [reason, request_batch(client) if should_start else "No batch requested."]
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
