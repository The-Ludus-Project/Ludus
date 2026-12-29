#!/usr/bin/env python3
"""Reconcile only the Develop health job, or measure refreshes without writing."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
from datetime import datetime
import math
import os
import sys
import time

import batch_ci
from develop_health import (GATE_JOB, GATE_WORKFLOW, BATCH_WORKFLOW, GitHub, HealthError,
                            list_jobs, read_health, validated_batches, write_summary)


PAGE_SIZE = 30  # PR descriptions can be large.
MAX_PAGES = 10
BUSY_RETRY_SECONDS = 30
GATE_QUERY = "event=pull_request&head_sha={}&per_page=20"
LEGACY_STEP = "Admit only proven fixes while the latest batch is red"


@dataclass(frozen=True)
class Result:
    state: str
    message: str
    seconds: int | None = None


def open_numbers(client):
    for page in range(1, MAX_PAGES + 1):
        pulls = client.get(f"pulls?state=open&base=develop&per_page={PAGE_SIZE}&page={page}")
        if not isinstance(pulls, list):
            raise HealthError("The open pull request listing is unavailable.")
        for pull in pulls:
            yield int(pull["number"])
        if len(pulls) < PAGE_SIZE:
            return
    raise HealthError("Open PR scan reached its limit. Check for missed refreshes.")


def inspect_gate(client, number: int, changed_at: datetime | None, *, should_write: bool) -> Result:
    """Re-read the PR. A different PR can have the same head commit."""
    pull = client.get(f"pulls/{number}")
    if pull["state"] != "open" or pull["base"]["ref"] != "develop":
        return Result("skipped", "PR closed or retargeted.")
    head = batch_ci.validate_sha(pull["head"]["sha"])
    listing = client.get(f"actions/workflows/{GATE_WORKFLOW}/runs?{GATE_QUERY.format(head)}")
    runs = [run for run in listing["workflow_runs"] if run["head_sha"] == head
            and any(entry["number"] == number for entry in run["pull_requests"])]
    if not runs:
        return Result("unknown", f"No matching {GATE_WORKFLOW} run for {head}.")
    run = max(runs, key=lambda entry: entry["id"])
    if run["status"] != "completed":
        return Result("busy", f"Run {run['id']} is still in progress.")
    jobs = list_jobs(client, run["id"])
    if len(jobs) != 1 or jobs[0]["name"] != GATE_JOB or not isinstance(jobs[0].get("id"), int):
        return Result("unknown", f"Run {run['id']} does not contain a single {GATE_JOB} job.")
    gate = jobs[0]
    if gate.get("run_attempt") != run.get("run_attempt"):
        return Result("busy", f"Run {run['id']} has not published its latest gate attempt.")
    started = batch_ci.parse_time(gate.get("started_at"))
    finished = batch_ci.parse_time(gate.get("completed_at"))
    # Post-rollout gates separate metadata errors from deliberate rejections.
    # Older heads keep their original gate when GitHub re-runs the job.
    steps = {step["name"]: step["conclusion"] for step in gate.get("steps", [])}
    is_fresh = changed_at and started and finished and changed_at < started <= finished
    if LEGACY_STEP in steps:
        has_decision = gate["conclusion"] == steps[LEGACY_STEP] == "success"
        if is_fresh and not has_decision:
            return Result("unknown", f"Check legacy job {gate['id']} manually for a denial or read error.")
    else:
        # A setup or cleanup failure is not a deliberate denial.
        has_decision = (steps.get("Read develop admission decision") == "success"
                        and (gate["conclusion"], steps.get("Enforce develop admission decision"))
                        in {("success", "skipped"), ("failure", "failure")})
    if not has_decision and not should_write:
        return Result("unknown", f"Job {gate['id']} has no verified admission decision.")
    # Completion alone is insufficient: a check can read green before a failure
    # and finish after it. A manual refresh deliberately overrides coalescing.
    if has_decision and is_fresh:
        created = batch_ci.parse_time(run.get("created_at"))
        if not created or created >= changed_at or run.get("run_attempt", 1) == 1:
            return Result("current", f"Job {gate['id']} ran after the change (no re-run sample).")
        seconds = int((finished - changed_at).total_seconds())
        return Result("current", f"Job {gate['id']} finished {seconds}s after the change.", seconds)
    if not should_write:
        return Result("stale" if started and finished else "unknown", f"Check job {gate['id']} on {head}.")
    latest = client.get(f"pulls/{number}")
    if (latest["state"] != "open" or latest["base"]["ref"] != "develop"
            or latest["head"]["sha"] != head):
        return Result("busy", "PR changed during refresh.")
    client.post(f"actions/jobs/{gate['id']}/rerun")
    return Result("requested", f"Requested {GATE_JOB} for {head} (run {run['id']}).")


def reconcile(client, changed_at: datetime | None, *, should_write: bool, sleep=time.sleep) -> int:
    results = {}

    def check(number: int) -> None:
        try:
            results[number] = inspect_gate(client, number, changed_at, should_write=should_write)
        except (HealthError, batch_ci.BatchError, KeyError, TypeError, ValueError) as error:
            results[number] = Result("unknown", str(error))

    for number in dict.fromkeys(open_numbers(client)):
        check(number)
    busy = [number for number, result in results.items() if result.state == "busy"]
    if should_write and busy:
        sleep(BUSY_RETRY_SECONDS)
        for number in busy:
            check(number)

    lines = [f"#{number} {result.state}: {result.message}" for number, result in results.items()]
    samples = sorted(result.seconds for result in results.values() if result.seconds is not None)
    if samples:
        lines.append(f"Re-run latency: n={len(samples)}, p95={samples[math.ceil(0.95 * len(samples)) - 1]}s.")
    missed = sum(result.state in {"busy", "unknown", "stale"} for result in results.values())
    if missed:
        lines.append(f"Missed {missed} refreshes. Verify each current head and re-run {GATE_JOB}.")
    write_summary(lines or ["No open develop pull requests."])
    return 1 if missed else 0


def replaced_rejection(client, run: dict) -> bool:
    """A cancelled rerun can replace an earlier rejection in the latest job listing."""
    if run.get("conclusion") != "cancelled" or run["run_attempt"] <= 1:
        return False
    previous = run["run_attempt"] - 1
    jobs = batch_ci.read_job_pages(client.get, run["id"], attempt=previous)
    facts = batch_ci.read_evidence(client.get, jobs, run_id=run["id"], attempt=previous)
    return bool(facts.failures)


def reevaluate(client, trigger: int | None, attempt: int | None, *, should_write: bool, sleep=time.sleep) -> int:
    if trigger is None and should_write:
        return reconcile(client, None, should_write=True, sleep=sleep)
    if trigger is not None:
        run = client.get(f"actions/runs/{trigger}")
        if (run["path"] != f".github/workflows/{BATCH_WORKFLOW}" or run["head_branch"] != "main"
                or run["id"] != trigger or (attempt is not None and run["run_attempt"] != attempt)):
            write_summary([f"Ignored unrelated or superseded batch signal {trigger}/{attempt}."])
            return 0
    health = read_health(client)
    if trigger is not None and health.run_id != trigger:
        if (health.run_id is None or health.run_id < trigger) and replaced_rejection(client, run):
            changed_at = batch_ci.parse_time(run.get("updated_at"))
            if changed_at is None:
                raise HealthError("Missing cancellation time. Check open heads manually.")
            write_summary([f"Cancelled batch {trigger} no longer decides admission. Restoring {health.run_id}."])
            return reconcile(client, changed_at, should_write=should_write, sleep=sleep)
        write_summary([f"Batch {trigger} did not establish current health ({health.run_id})."])
        return 0
    if should_write and not health.is_red and health.attempt == 1:
        previous = next((entry for entry in validated_batches(client) if entry.run_id < trigger), None)
        if not previous or not previous.is_red:
            write_summary(["No recovery from red."])
            return 0
    if not health.changed_at:
        raise HealthError("Missing health transition timestamp. Check open heads manually.")
    write_summary([f"Batch {health.run_id}/{health.attempt} changed at {health.changed_at.isoformat()}",
                   ", ".join(health.failed_jobs) or "Green"])
    return reconcile(client, health.changed_at, should_write=should_write, sleep=sleep)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("observe", "reevaluate"))
    arguments = parser.parse_args()
    try:
        client = GitHub(os.environ["GITHUB_REPOSITORY"], os.environ["GITHUB_TOKEN"],
                        os.environ.get("GITHUB_API_URL", "https://api.github.com"))
        if arguments.command == "observe":
            return reevaluate(client, None, None, should_write=False)
        if os.environ.get("GITHUB_REF") != "refs/heads/main":
            raise HealthError("Dispatch re-evaluation on main.")
        trigger = os.environ.get("TRIGGER_RUN_ID")
        attempt = os.environ.get("TRIGGER_ATTEMPT")
        return reevaluate(client, int(trigger) if trigger else None, int(attempt) if attempt else None,
                          should_write=True)
    except (HealthError, batch_ci.BatchError, KeyError, TypeError, ValueError, OSError) as error:
        print(f"Develop health refresh missed: {error} Reconcile open PRs manually.", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
