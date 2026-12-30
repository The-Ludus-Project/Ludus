"""Re-run nightly profiling lanes that no hosted runner accepted, and name the lanes a run lost."""
from __future__ import annotations

import argparse
from datetime import datetime, timedelta, timezone
import os
from pathlib import Path
import re
import sys
import time

import batch_ci
from batch_ci import BatchError, GitHub

WORKFLOW_PATH = ".github/workflows/performance.yml"
HOSTED_LANE = re.compile(r"Hosted runtime profile \(([a-z0-9-]+)\)")
# Nothing waits for a nightly, so space the rounds further apart than a batch does: a longer
# window has more chances to meet free capacity. A round without a runner takes 15 to 36
# minutes (nights of 2026-12-24 to 2026-12-28), so six rounds fit the time limit.
MAX_RETRIES = 6
RETRY_DELAY_SECONDS = 15 * 60
# Below the retry job's 360-minute limit, so it reports instead of timing out.
RETRY_LIMIT_SECONDS = 330 * 60
CAPACITY_NOTE = "This is runner capacity, not a setup or sample failure."


def lane_name(job: dict) -> str | None:
    match = HOSTED_LANE.fullmatch(job.get("name") or "")
    return match.group(1) if match else None


def lost_lanes(client: GitHub, jobs: list[dict], *, run_id: int, attempt: int) -> list[dict]:
    """Return the hosted lanes GitHub cancelled before a runner accepted them, longest-lost first.

    The lanes are independent, so a failure on one does not stop a retry of the other. A
    lane that a re-run did not repeat keeps its completion time, so it goes first next time.
    """
    lanes = [job for job in jobs if lane_name(job) is not None]
    evidence = batch_ci.read_evidence(client.request, lanes, run_id=run_id, attempt=attempt)
    return sorted(evidence.unacquired, key=lambda job: (job.get("completed_at") or "", job["id"]))


def describe_lanes(jobs: list[dict]) -> str:
    return ", ".join(lane_name(job) or "?" for job in jobs)


def validate_run(run: dict, run_id: int) -> None:
    """Refuse anything but a scheduled performance run on main."""
    if (run.get("id") != run_id or str(run.get("path", "")).split("@", 1)[0] != WORKFLOW_PATH
            or run.get("event") != "schedule" or run.get("head_branch") != "main"):
        raise BatchError(f"Run {run_id} is not a scheduled performance run on main.")


def retry_lanes(client: GitHub, run_id: int, *, clock=None, sleep=time.sleep) -> tuple[bool, list[str]]:
    """Re-run each lost lane until it gets a runner, within the round and time limits.

    Return whether a lane is still missing and the lines that report what happened.
    """
    clock = clock or (lambda: datetime.now(timezone.utc))
    deadline = clock() + timedelta(seconds=RETRY_LIMIT_SECONDS)
    lines: list[str] = []
    attempt = 0
    rounds = 0
    while True:
        run = batch_ci.wait_for_run(client, run_id, clock=clock, sleep=sleep, deadline=deadline,
                                    interval_seconds=batch_ci.WATCH_INTERVAL_SECONDS, after_attempt=attempt)
        if run is None:
            return describe_unfinished(client, run_id, lines)
        validate_run(run, run_id)
        if run["run_attempt"] != attempt + 1:
            return False, [*lines, "A different attempt superseded this retry."]
        attempt = run["run_attempt"]
        lost = lost_lanes(client, batch_ci.list_run_jobs(client, run_id), run_id=run_id, attempt=attempt)
        if not lost:
            return False, [*lines, "Every hosted lane got a runner." if rounds else
                           "No hosted lane was cancelled for lack of a runner."]
        if rounds == MAX_RETRIES:
            return True, [*lines, f"No runner accepted {describe_lanes(lost)} after {rounds} retries. {CAPACITY_NOTE}"]
        sleep(RETRY_DELAY_SECONDS)
        if clock() >= deadline:
            return True, [*lines, f"The time limit passed without a runner for {describe_lanes(lost)}. {CAPACITY_NOTE}"]
        latest = client.request(f"actions/runs/{run_id}")
        if latest.get("run_attempt") != attempt or latest.get("status") != "completed":
            return False, [*lines, "A different attempt superseded this retry."]
        # One lane at a time: re-running the run's failed jobs would also repeat a lane
        # that started and then failed.
        # Thanks to GitHub, "REST API endpoints for workflow runs", Re-run a job from a
        # workflow run: jobs that depend on it run again too, here the monthly archive.
        # https://docs.github.com/en/rest/actions/workflow-runs#re-run-a-job-from-a-workflow-run
        client.request(f"actions/jobs/{lost[0]['id']}/rerun", "POST", {})
        rounds += 1
        lines.append(f"Retry {rounds} of {MAX_RETRIES}: re-running {describe_lanes(lost[:1])}.")


def describe_unfinished(client: GitHub, run_id: int, lines: list[str]) -> tuple[bool, list[str]]:
    """Report a run still going at the time limit; a lane that has a runner needs no more retries."""
    lanes = [job for job in batch_ci.list_run_jobs(client, run_id) if lane_name(job) is not None]
    missing = [job for job in lanes if not job.get("runner_name")]
    if lanes and not missing:
        return False, [*lines, "Every hosted lane got a runner; the run is still measuring."]
    return True, [*lines, "Stopped waiting within the retry time limit. Lanes without a runner: "
                          f"{describe_lanes(missing) or 'unknown'}."]


def report_lost_lanes(client: GitHub, run_id: int, attempt: int) -> str:
    """Return a summary of the lanes this attempt lost, or an empty string."""
    lost = lost_lanes(client, batch_ci.list_run_jobs(client, run_id), run_id=run_id, attempt=attempt)
    if not lost:
        return ""
    return (f"### Missing hosted lanes: {describe_lanes(lost)}\n\n"
            f"No GitHub-hosted runner accepted them in attempt {attempt}, so they have no report. {CAPACITY_NOTE} "
            "`performance-runner-retry.yml` re-runs lost lanes of scheduled runs; a later attempt may supply the report.\n")


def write_summary(text: str) -> None:
    print(text, end="")
    if text and os.environ.get("GITHUB_STEP_SUMMARY"):
        with Path(os.environ["GITHUB_STEP_SUMMARY"]).open("a", encoding="utf-8") as stream:
            stream.write(text)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("retry", "report"))
    arguments = parser.parse_args()
    try:
        if os.environ.get("GITHUB_REF") != "refs/heads/main":
            raise BatchError("Nightly retries may run only from main.")
        client = GitHub(os.environ["GITHUB_REPOSITORY"], os.environ["GH_TOKEN"])
        if arguments.command == "report":
            write_summary(report_lost_lanes(client, int(os.environ["GITHUB_RUN_ID"]),
                                            int(os.environ["GITHUB_RUN_ATTEMPT"])))
            return 0
        is_missing, lines = retry_lanes(client, int(os.environ["PERFORMANCE_RUN_ID"]))
        title = "### Nightly profile is missing a lane" if is_missing else "### Nightly runner retry"
        write_summary("\n".join([title, "", *(f"- {line}" for line in lines)]) + "\n")
        if is_missing:
            print(f"::error title=Nightly runner retry::{lines[-1]}")
        return 1 if is_missing else 0
    except (BatchError, KeyError, TypeError, ValueError, OSError) as error:
        print(f"Nightly runner retry: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
