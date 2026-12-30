#!/usr/bin/env python3
"""Capture a develop batch and promote its exact validated commit without rewriting history."""
from __future__ import annotations

import argparse
import base64
from collections.abc import Callable
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
import http.client
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import urllib.error
import urllib.request


ATTEMPT_BRANCH = "ci/last-batch-attempt"
VALIDATION_JOBS = ("native", "sdk", "wiki", "wiki-macos-intel",
                   "browser", "threading-windows", "windows")
# Batch job names are "<caller id> / <reusable job name>".
SUITE_JOBS = (*VALIDATION_JOBS, "recovery")
# Suites that earlier definitions called. Batches run main's definitions, so until the
# change is promoted, and in past runs, their jobs still count as suite results.
RETIRED_SUITE_JOBS = ("wiki-macos", "threading")
# A failed suite job rejects the candidate. Once one has failed, the jobs still
# running get this long to report their own results. After that the run is cancelled
# as soon as another batch waits and merged pull requests declare every failure fixed, so
# a red batch frees the queue for the fix; until then, it goes on reporting its longest jobs.
# Measured batches report deterministic failures within 3-13 minutes, and every
# job except the sanitizers and macOS native backends ends within about 45.
STOP_CONCLUSIONS = frozenset({"failure", "timed_out", "startup_failure"})
# Aggregate gates fail whenever a job they read did not succeed, including a job
# that never acquired a runner. Every real failure they report is a failed job of
# its own, so they neither stop the batch nor block a runner retry.
AGGREGATE_JOBS = frozenset({"native / Ubuntu Clang"})
STOP_GRACE_SECONDS = 30 * 60
# A first failure this long after the suites started leaves only the longest jobs
# running. Cancelling those saves little and discards results that took hours, so a
# batch whose first failure is this late runs to its end and reports every job. Of 55
# batches that failed after 2026-12-09, 16 had their first failure this late.
LATE_FAILURE_SECONDS = 75 * 60
WATCH_INTERVAL_SECONDS = 60
# Below the watcher's 360-minute job limit, so it reports instead of timing out.
WATCH_LIMIT_SECONDS = 330 * 60
# Starts only after every suite has completed, whatever their results.
COMPLETION_JOB = "Prune superseded caches"
# The watcher's last step runs only when it stops the batch; the runner retry reads its presence.
# Until 2026-12-28 it was a job of the same name, which earlier runs still list.
WATCH_JOB = "Watch for failed suites"
STOP_JOB = "Cancel failed batch"
# Skipped when a rejected batch ran to its end, cancelled when the run was cancelled.
PROMOTION_JOB = "Promote validated candidate"
# The capture job; a newer tick without suite jobs captured nothing.
CAPTURE_JOB = "Capture develop candidate"
BATCH_WORKFLOW = "batch-ci.yml"
MAX_JOB_PAGES = 5
# GitHub cancels a job that no hosted runner accepts and annotates it with this.
# Retry such jobs a bounded number of times, and within RETRY_LIMIT_SECONDS: an outage
# must not hold the single promotion slot indefinitely. The delay gives hosted capacity
# time to recover. A round that finds no runner takes 15 to 30 minutes and a new batch
# about four hours. In the six batches from 2026-12-28 19:42 to 2026-12-29 16:42 UTC, 8 of
# 21 requests by the three native macOS jobs got a runner, so two rounds were too few.
ACQUISITION_FAILURE = "was not acquired by Runner"
MAX_ACQUISITION_RETRIES = 6
# Enough to trace a copied job back to the first attempt from the last retry.
MAX_PRIOR_ATTEMPTS = MAX_ACQUISITION_RETRIES
RETRY_WORKFLOW = "batch-runner-retry.yml"
# The workflows that act on a completed batch, with the inputs each takes when dispatched.
# A workflow with a workflow_run trigger on the coordinator belongs here too.
FOLLOW_UP_WORKFLOWS = {
    "batch-outcome.yml": ("run_id", "run_attempt"),
    RETRY_WORKFLOW: ("run_id",),
    "develop-health.yml": ("run_id", "run_attempt"),
    "batch-start.yml": ("run_id", "run_attempt"),
}
# The batch's last job dispatches them, so the run completes moments later. Its own
# failure says nothing about the candidate.
FOLLOW_UP_JOB = "Start the follow-up workflows"
FOLLOW_UP_INTERVAL_SECONDS = 10
FOLLOW_UP_WAIT_SECONDS = 4 * 60
RETRY_DELAY_SECONDS = 5 * 60
# The commit status a batch leaves on the commit it promoted. ci_scope.py reads it, so that
# a night on that commit runs only the analysis batches leave out.
VALIDATION_STATUS = "Batch validation"
# A scheduled tick that starts this soon after a batch lost jobs for lack of a runner
# captures nothing, so the retry can finish that candidate. Longer than the delay
# plus the retry job's own queueing; past it, the retry is taken to have failed.
RETRY_DEFERRAL_SECONDS = 30 * 60
# Below the retry job's 360-minute limit, so it reports instead of timing out. No round
# starts later than this after the first attempt, and no tick waits for one after that.
RETRY_LIMIT_SECONDS = 330 * 60
# How long the retry job waits for a newer tick to finish capturing before it leaves
# develop to that tick. RETRY_LIMIT_SECONDS plus this and appearance polling stays below the job limit.
HELD_BATCH_LIMIT_SECONDS = 15 * 60
# A dispatched run appears in the listing after a moment. Waiting for it keeps a
# concurrent starter or retry evaluation from requesting another batch.
APPEARANCE_INTERVAL_SECONDS = 5
MAX_APPEARANCE_POLLS = 12
# GitHub's API occasionally answers a read with a server error or drops the
# connection; one such answer must not end a watcher or runner retry (batch
# 46701580536's retry stopped on a single 502). Only reads are repeated, because
# repeating a write could apply it twice. Thanks to GitHub, "Troubleshooting
# the REST API": retry a 5xx server error after waiting.
# https://docs.github.com/en/rest/using-the-rest-api/troubleshooting-the-rest-api
TRANSIENT_HTTP_STATUSES = frozenset({500, 502, 503, 504})
MAX_READ_ATTEMPTS = 4
READ_RETRY_DELAY_SECONDS = 10
# Repository-owned cache key families. Each key ends in input hashes and, for
# compiler caches, the commit that saved it; older entries of a family on the
# batch's ref can never be restored again once a newer one exists.
PRUNED_CACHE_PREFIXES = ("ccache-", "conan-", "editor-pages-", "editor-tools-", "web-tools-", "icu-probe-", "pip-",
                         "shader-stages-")
# The batch prunes main; the develop compiler-cache workflow prunes develop.
PRUNED_CACHE_REFS = ("refs/heads/main", "refs/heads/develop")
CACHE_KEY_HASH = re.compile(r"-[0-9a-f]{40}(?:[0-9a-f]{24})?$")
MAX_CACHE_PAGES = 20
# A pull request names each batch job it fixes: "Batch-Fix: <failed batch job>".
DECLARATION = re.compile(r"^[ \t]*Batch-Fix:[ \t]*(\S[^\r\n]*?)[ \t]*\r?$", re.MULTILINE)
# Pull request entries carry whole descriptions; this many stay below the response limit.
PULL_REQUEST_PAGE_SIZE = 30
MAX_PULL_REQUEST_PAGES = 10
RECOVERY_PATHS = (
    ".github/workflows/filesystem-recovery.yml",
    "modules/foundation/filesystem/src/persistence_posix.cpp",
    "modules/foundation/filesystem/tests/recovery_probe.cpp",
)


class BatchError(RuntimeError):
    """A failed prerequisite must leave the stable branch unchanged."""


def validate_sha(value: str) -> str:
    if not isinstance(value, str) or re.fullmatch(r"[0-9a-f]{40}", value) is None or value == "0" * 40:
        raise BatchError("Missing or invalid commit SHA.")
    return value


class GitHub:
    def __init__(self, repository: str, token: str, *, sleep=time.sleep):
        if re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repository) is None or not token:
            raise BatchError("A GitHub repository and token are required.")
        self.repository = repository
        self.token = token
        self.sleep = sleep

    def request(self, path: str, method: str = "GET", data: dict | None = None):
        # Thanks to GitHub, "REST API endpoints for Git references": only an
        # explicit 404 means an absent marker; authentication/API failures fail closed.
        # https://docs.github.com/en/rest/git/refs
        request = urllib.request.Request(
            f"https://api.github.com/repos/{self.repository}/{path}", method=method,
            data=json.dumps(data).encode() if data is not None else None,
            headers={"Authorization": f"Bearer {self.token}", "Accept": "application/vnd.github+json",
                     "X-GitHub-Api-Version": "2022-11-28", "Content-Type": "application/json"},
        )
        attempts = MAX_READ_ATTEMPTS if method == "GET" else 1
        for attempt in range(1, attempts + 1):
            try:
                with urllib.request.urlopen(request, timeout=30) as response:
                    payload = response.read(2 * 1024 * 1024 + 1)
                break
            except urllib.error.HTTPError as error:
                if error.code == 404 and method == "GET" and path == f"git/ref/heads/{ATTEMPT_BRANCH}":
                    return None
                if error.code not in TRANSIENT_HTTP_STATUSES or attempt == attempts:
                    raise BatchError(f"GitHub {method} {path} failed with HTTP {error.code}.") from None
                reason = f"HTTP {error.code}"
            except (OSError, http.client.HTTPException) as error:
                # urllib wraps only a failure to send in URLError. A connection that closes
                # before or during the answer raises http.client's own errors.
                if attempt == attempts:
                    raise BatchError(f"GitHub {method} {path} failed: {error}.") from None
                reason = str(error)
            print(f"GitHub {method} {path} answered {reason}; retrying ({attempt}/{attempts - 1}).", file=sys.stderr)
            self.sleep(READ_RETRY_DELAY_SECONDS * attempt)
        if len(payload) > 2 * 1024 * 1024:
            raise BatchError("GitHub response exceeded the bounded metadata limit.")
        # DELETE and a workflow dispatch answer 204 No Content; any other empty body is
        # malformed and fails closed.
        if not payload and (method == "DELETE" or response.status == 204):
            return None
        return json.loads(payload)

    def head(self, branch: str) -> str | None:
        result = self.request(f"git/ref/heads/{branch}")
        if result is None:
            return None
        if result.get("object", {}).get("type") != "commit":
            raise BatchError(f"{branch} does not reference a commit.")
        return validate_sha(result["object"]["sha"])

    def is_ancestor(self, base: str, head: str) -> bool:
        if base == head:
            return True
        # Thanks to GitHub, "REST API endpoints for commits", "Compare two
        # commits": changed files (including patches) appear only on page one.
        # Request page two with one commit to keep ancestry metadata small even
        # for a large batch. Status and merge base describe the whole comparison,
        # including when this page has no commits. Recovery uses the Git diff.
        # https://docs.github.com/en/rest/commits/commits#compare-two-commits
        comparison = self.request(f"compare/{validate_sha(base)}...{validate_sha(head)}?per_page=1&page=2")
        return comparison.get("status") == "ahead" and comparison.get("merge_base_commit", {}).get("sha") == base


def git(root: Path, arguments: list[str], token: str = "") -> str:
    environment = {**os.environ, "GIT_TERMINAL_PROMPT": "0"}
    if token:
        # Keep credentials out of command lines, repository configuration and logs.
        authorization = base64.b64encode(f"x-access-token:{token}".encode()).decode()
        environment.update(GIT_CONFIG_COUNT="1", GIT_CONFIG_KEY_0="http.https://github.com/.extraheader",
                           GIT_CONFIG_VALUE_0=f"AUTHORIZATION: basic {authorization}")
    result = subprocess.run(["git", *arguments], cwd=root, env=environment, capture_output=True,
                            text=True, timeout=120)
    if result.returncode:
        raise BatchError(f"Git {arguments[0]} failed: {result.stderr.strip()}")
    return result.stdout


def describe_awaited_run(run_id: int) -> str:
    """Return the notice text that names the batch run a held tick waits for.

    held_tick() finds held ticks by this text, so both sides build it here.
    """
    return f"Batch run {run_id} lost jobs for lack of a runner"


def stale_capture(client: GitHub, base: str, candidate: str, *, retry: bool, is_scheduled: bool) -> dict:
    """Return the capture decision for a run whose workflow revision main has moved past.

    A run waiting for the promotion slot keeps the revision it was created from, so
    a promotion leaves it with outdated workflow definitions. A scheduled run that
    still has something to validate asks for one replacement from current main. A
    dispatched run, which every replacement is, never asks for another.
    """
    stale = "main advanced before this scheduler started"
    if candidate == base or (candidate == client.head(ATTEMPT_BRANCH) and not retry):
        return {"should_run": "false", "reason": f"{stale}; develop has nothing new to validate."}
    if not is_scheduled:
        return {"should_run": "false", "reason": f"{stale}; dispatch the batch again."}
    return {"should_run": "false", "should_replace": "true",
            "reason": f"{stale}; a new run from current main replaces this one."}


@dataclass(frozen=True)
class CapturePlan:
    base: str
    candidate: str
    previous: str | None


def plan_snapshot(client: GitHub, expected_main: str, *, retry: bool, is_scheduled: bool,
                  awaited_retry: Callable[[], int | None]) -> CapturePlan | dict:
    """Evaluate capture guards without fetching, updating the marker or reporting validation."""
    base = client.head("main")
    candidate = client.head("develop")
    if base != validate_sha(expected_main):
        return stale_capture(client, base, candidate, retry=retry, is_scheduled=is_scheduled)
    if base == candidate:
        return {"should_run": "false", "reason": "develop has no unpromoted changes."}
    if not client.is_ancestor(base, candidate):
        raise BatchError("develop must descend from main; reconcile the branches before validating a batch.")
    previous = client.head(ATTEMPT_BRANCH)
    if previous == candidate and not retry:
        return {"should_run": "false", "reason": f"develop {candidate} was already attempted; fix develop or dispatch with retry."}
    # Asked last, and before the marker moves: a deferred candidate stays unattempted.
    awaited = awaited_retry()
    if awaited is not None:
        return {"should_run": "false",
                "reason": f"{describe_awaited_run(awaited)} and is about to retry them; "
                          "the retry starts the next batch when it ends."}
    return CapturePlan(base, candidate, previous)


def snapshot(client: GitHub, root: Path, expected_main: str, *, retry: bool = False, is_scheduled: bool = False,
             awaited_retry: Callable[[], int | None] = lambda: None) -> dict:
    plan = plan_snapshot(client, expected_main, retry=retry, is_scheduled=is_scheduled, awaited_retry=awaited_retry)
    if not isinstance(plan, CapturePlan):
        return plan
    base, candidate, previous = plan.base, plan.candidate, plan.previous
    remote = f"https://github.com/{client.repository}.git"
    git(root, ["fetch", "--no-tags", remote, base, candidate], client.token)
    paths = git(root, ["diff", "--name-only", "--no-renames", "-z", f"{base}..{candidate}", "--"]).split("\0")
    recovery = any(path in RECOVERY_PATHS or path.startswith("tests/filesystem/recovery") for path in paths)
    if previous is None:
        client.request("git/refs", "POST", {"ref": f"refs/heads/{ATTEMPT_BRANCH}", "sha": candidate})
    elif previous != candidate:
        client.request(f"git/refs/heads/{ATTEMPT_BRANCH}", "PATCH", {"sha": candidate, "force": False})
    return {"should_run": "true", "base_sha": base, "candidate_sha": candidate,
            "recovery_required": "true" if recovery else "false",
            "reason": f"Validate frozen develop commit {candidate} above main {base}."}


def describe_snapshot(outputs: dict) -> tuple[str, str]:
    """Return the run annotation and job summary for a capture decision.

    A skipped capture validates nothing; the workflow's unvalidated job then cancels
    the run so that it never reads as a passing batch or a promotion.
    """
    reason = outputs["reason"]
    if outputs.get("should_run") == "true":
        return "", f"### Validating develop candidate\n\n{reason}\n"
    # Thanks to GitHub, "Workflow commands for GitHub Actions", setting a notice
    # message and escaping its data:
    # https://docs.github.com/en/actions/reference/workflows-and-actions/workflow-commands
    message = f"{reason} Validation and promotion were skipped; main is unchanged."
    escaped = message.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")
    summary = (f"### No promotion this run\n\n{reason}\n\n"
               "Validation and promotion were skipped, so `main` is unchanged. "
               "Nothing was validated, so this run is cancelled rather than reported as passing.\n")
    return f"::notice title=No promotion this run::{escaped}", summary


def validate_results(results: dict, base: str, candidate: str) -> None:
    if set(results) != {"snapshot", "recovery", *VALIDATION_JOBS}:
        raise BatchError("Batch validation job inventory is incomplete or unexpected.")
    capture = results["snapshot"]
    outputs = capture.get("outputs", {})
    if (capture.get("result") != "success" or outputs.get("should_run") != "true"
            or outputs.get("base_sha") != base or outputs.get("candidate_sha") != candidate
            or outputs.get("recovery_required") not in {"true", "false"}):
        raise BatchError("The frozen candidate does not match the successful snapshot.")
    for name in VALIDATION_JOBS:
        if results[name].get("result") != "success":
            raise BatchError(f"Required batch validation did not succeed: {name}.")
    expected = "success" if outputs["recovery_required"] == "true" else "skipped"
    if results["recovery"].get("result") != expected:
        raise BatchError("Filesystem recovery did not report its required result.")


def push_fast_forward(root: Path, remote: str, base: str, candidate: str, token: str = "") -> None:
    validate_sha(base)
    validate_sha(candidate)
    git(root, ["fetch", "--no-tags", remote, base, candidate], token)
    git(root, ["merge-base", "--is-ancestor", base, candidate])
    # Thanks to the Git project, "git-push", --force-with-lease=<ref>:<expect>:
    # an explicit lease rejects a concurrent main update. The ancestry check
    # above additionally forbids a non-fast-forward, even with the lease.
    # https://git-scm.com/docs/git-push
    git(root, ["push", f"--force-with-lease=refs/heads/main:{base}", remote,
               f"{candidate}:refs/heads/main"], token)


def promote(client: GitHub, root: Path, base: str, candidate: str, results: dict) -> None:
    validate_sha(base)
    validate_sha(candidate)
    validate_results(results, base, candidate)
    if client.head("main") != base:
        raise BatchError("main changed during validation; the candidate must be validated again.")
    if not client.is_ancestor(base, candidate) or not client.is_ancestor(candidate, client.head("develop")):
        raise BatchError("The tested candidate must descend from main and remain in develop's history.")
    push_fast_forward(root, f"https://github.com/{client.repository}.git", base, candidate, client.token)


def record_validation(client: GitHub, candidate: str, run_id: int) -> None:
    """Mark the promoted commit as validated by this batch run."""
    if client.head("main") != validate_sha(candidate):
        raise BatchError("main does not point to the candidate; its validation is not recorded.")
    # Thanks to GitHub, "REST API endpoints for commit statuses", Create a commit status:
    # https://docs.github.com/en/rest/commits/statuses#create-a-commit-status
    client.request(f"statuses/{candidate}", "POST", {
        "state": "success", "context": VALIDATION_STATUS,
        "target_url": f"https://github.com/{client.repository}/actions/runs/{int(run_id)}",
        "description": "Every batch suite passed on this commit.",
    })


def cache_family(key: str) -> str | None:
    """Return the key without its trailing input/commit hashes, or None if not repository-owned."""
    if not key.startswith(PRUNED_CACHE_PREFIXES):
        return None
    family = key
    while (match := CACHE_KEY_HASH.search(family)) is not None:
        family = family[:match.start()]
    # An empty hashFiles() result leaves a trailing separator.
    return family.rstrip("-") or None


def list_caches(client: GitHub, ref: str) -> list[dict]:
    # Thanks to GitHub, "REST API endpoints for GitHub Actions cache", List
    # GitHub Actions caches for a repository and Delete a cache by ID:
    # https://docs.github.com/en/rest/actions/cache#list-github-actions-caches-for-a-repository
    caches: list[dict] = []
    for page in range(1, MAX_CACHE_PAGES + 1):
        listing = client.request(f"actions/caches?ref={ref}&per_page=100&page={page}")
        entries = listing.get("actions_caches") if isinstance(listing, dict) else None
        if not isinstance(entries, list):
            raise BatchError("GitHub returned no cache listing.")
        caches.extend(entry for entry in entries if isinstance(entry, dict))
        total = listing.get("total_count")
        if not entries or not isinstance(total, int) or len(caches) >= total:
            return caches
    raise BatchError("The repository has more caches than the bounded listing reads.")


def select_superseded_caches(caches: list[dict], ref: str) -> list[dict]:
    """Keep the newest entry of each repository-owned family on ref; return the rest."""
    newest: dict[str, dict] = {}
    superseded: list[dict] = []
    for entry in caches:
        key = entry.get("key")
        if entry.get("ref") != ref or not isinstance(key, str) or not isinstance(entry.get("id"), int):
            continue
        family = cache_family(key)
        if family is None:
            continue
        order = (str(entry.get("created_at", "")), entry["id"])
        kept = newest.get(family)
        if kept is None:
            newest[family] = entry
        elif order > (str(kept.get("created_at", "")), kept["id"]):
            superseded.append(kept)
            newest[family] = entry
        else:
            superseded.append(entry)
    return sorted(superseded, key=lambda entry: entry["id"])


def prune_caches(client: GitHub, ref: str) -> tuple[list[dict], list[str]]:
    """Delete superseded caches on ref. Return deleted entries and per-entry failures.

    The repository cache limit evicts least-recently-used entries once it is full.
    Each batch saves a new commit-keyed compiler cache for every variant, so without
    pruning the stale copies evict the large dependency and sanitizer caches.
    """
    if re.fullmatch(r"refs/heads/[A-Za-z0-9._/-]+", ref) is None:
        raise BatchError("Cache pruning needs an explicit branch ref.")
    deleted: list[dict] = []
    failures: list[str] = []
    for entry in select_superseded_caches(list_caches(client, ref), ref):
        try:
            client.request(f"actions/caches/{entry['id']}", "DELETE")
        except BatchError as error:
            # Another run may already have removed it; keep pruning the rest.
            failures.append(f"{entry['key']}: {error}")
        else:
            deleted.append(entry)
    return deleted, failures


def describe_pruning(deleted: list[dict], failures: list[str]) -> str:
    freed = sum(entry.get("size_in_bytes", 0) for entry in deleted if isinstance(entry.get("size_in_bytes"), int))
    lines = [f"### Cache pruning\n\nDeleted {len(deleted)} superseded caches ({freed / 2**20:.0f} MiB).\n"]
    lines += [f"- `{entry['key']}`" for entry in deleted]
    if failures:
        lines.append(f"\n{len(failures)} deletions failed:\n")
        lines += [f"- {failure}" for failure in failures]
    return "\n".join(lines) + "\n"


def is_suite_job(name: object) -> bool:
    """Whether name is a validation job such as "native / ASan and UBSan"."""
    if not isinstance(name, str) or " / " not in name:
        return False
    suite, job = name.split(" / ", 1)
    return suite in (*SUITE_JOBS, *RETIRED_SUITE_JOBS) and bool(job)


def parse_time(value: object) -> datetime | None:
    if not isinstance(value, str):
        return None
    try:
        parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
    except ValueError:
        return None
    return parsed if parsed.tzinfo is not None else None


def suites_started_at(jobs: list[dict]) -> datetime | None:
    """When the first suite job started, or None if no suite job reports a start time."""
    started = [when for job in jobs if is_suite_job(job.get("name"))
               and (when := parse_time(job.get("started_at"))) is not None]
    return min(started, default=None)


def watch_decision(jobs: list[dict], now: datetime, grace_seconds: float = STOP_GRACE_SECONDS,
                   *, evidence: BatchEvidence | None = None) -> str:
    """Return "done", "stop" or "wait" for one listing of the batch's jobs.

    "done": every suite has completed, so there is nothing left to stop.
    "stop": a suite job failed at least grace_seconds ago; the jobs still running
    have had their chance to report and the run may be cancelled for a waiting batch.
    "wait": no suite job has failed yet, the grace period is still running, or the
    first failure came LATE_FAILURE_SECONDS or more after the suites started.
    """
    if any(job.get("name") == COMPLETION_JOB for job in jobs):
        return "done"
    failed = (evidence or classify_evidence(jobs)).failures
    if not failed:
        return "wait"
    # A failed job without a completion time counts from now: never stop early.
    first = min(parse_time(job.get("completed_at")) or now for job in failed)
    started = suites_started_at(jobs)
    if started is not None and (first - started).total_seconds() >= LATE_FAILURE_SECONDS:
        return "wait"
    return "stop" if (now - first).total_seconds() >= grace_seconds else "wait"


def list_run_jobs(client: GitHub, run_id: int, *, attempt: int | None = None) -> list[dict]:
    return read_job_pages(client.request, run_id, attempt=attempt)


def read_job_pages(read, run_id: int, *, attempt: int | None = None) -> list[dict]:
    # Thanks to GitHub, "REST API endpoints for workflow jobs", List jobs for a
    # workflow run: filter=latest reports each job's most recent attempt.
    # https://docs.github.com/en/rest/actions/workflow-jobs#list-jobs-for-a-workflow-run
    run_path = f"actions/runs/{int(run_id)}"
    endpoint = (f"{run_path}/jobs?filter=latest&" if attempt is None
                else f"{run_path}/attempts/{int(attempt)}/jobs?")
    jobs: list[dict] = []
    expected = None
    seen = set()
    for page in range(1, MAX_JOB_PAGES + 1):
        listing = read(f"{endpoint}per_page=100&page={page}")
        entries = listing.get("jobs") if isinstance(listing, dict) else None
        if not isinstance(entries, list):
            raise BatchError(f"Run {run_id} returned no job listing.")
        total = listing.get("total_count")
        if (type(total) is not int or total < 0 or (expected is not None and expected != total)
                or len(entries) > 100 or len(jobs) + len(entries) > total
                or any(not isinstance(job, dict) or not isinstance(job.get("name"), str)
                       or ("id" in job and type(job["id"]) is not int)
                       or job.get("run_id", run_id) != run_id for job in entries)):
            raise BatchError(f"Run {run_id} returned inconsistent job metadata.")
        expected = total
        identifiers = [job["id"] for job in entries if "id" in job]
        if seen.intersection(identifiers) or len(set(identifiers)) != len(identifiers):
            raise BatchError(f"Run {run_id} repeated a job in its listing.")
        seen.update(identifiers)
        jobs.extend(entries)
        if len(jobs) == total:
            return jobs
        if not entries:
            raise BatchError(f"GitHub listed {len(jobs)} of {total} jobs of run {run_id}.")
    raise BatchError(f"Run {run_id} has more jobs than the bounded listing reads.")


def has_run_to_end(jobs: list[dict]) -> bool:
    """Whether the batch evaluated its promotion instead of being cancelled before it.

    GitHub concludes a run as cancelled when any job was, including one that found no
    runner. Cancelling the run cancels its promotion job; a batch that ran to its end
    skips that job when a suite did not pass (compare runs 51246438429 and 51280036333).
    """
    return any(job.get("name") == PROMOTION_JOB and job.get("conclusion") not in {None, "cancelled"} for job in jobs)


def has_waiting_batch(client: GitHub, run_id: int) -> bool:
    """Whether a newer batch run waits for this one and has changes to validate."""
    if not any(run["id"] > run_id and run.get("status") != "completed" for run in list_batch_runs(client)):
        return False
    return client.head("develop") != client.head(ATTEMPT_BRANCH)


def parse_declarations(body: object) -> list[str]:
    """Return the unique "Batch-Fix: <batch job>" declarations in a PR body."""
    if not isinstance(body, str):
        return []
    declared: list[str] = []
    for match in DECLARATION.finditer(body):
        name = match.group(1)
        if name not in declared:
            declared.append(name)
    return declared


def capture_time(jobs: list[dict]) -> datetime | None:
    """When the batch finished freezing its candidate; later merges are not part of it."""
    return next((parse_time(job.get("completed_at")) for job in jobs
                 if job.get("name") == CAPTURE_JOB), None)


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
            raise BatchError("The merged pull request listing is unavailable.")
        for pull in pulls:
            merged_at = parse_time(pull.get("merged_at"))
            if merged_at is not None and merged_at > since:
                fixes.update(parse_declarations(pull.get("body")))
        if len(pulls) < PULL_REQUEST_PAGE_SIZE:
            break
        oldest = parse_time(pulls[-1].get("updated_at"))
        if oldest is None or oldest <= since:
            break
    return frozenset(fixes)


def unfixed_failures(client, jobs: list[dict], failed: frozenset[str]) -> list[str]:
    """Return the failed jobs of a rejected batch that no merged pull request declares fixed."""
    if not failed:
        return []
    captured_at = capture_time(jobs)
    if captured_at is None:
        raise BatchError("The rejected batch reports no capture time.")
    return sorted(failed - declared_fixes(client, captured_at))


def should_free_slot(client: GitHub, run_id: int, jobs: list[dict], failed: list[str]) -> tuple[bool, str]:
    """Return whether to stop a rejected batch for the one waiting, and why not if it waits in vain.

    A scheduled run nearly always waits. Without a declared fix for every failure it would be
    rejected the same way, while the jobs cut off here would still not have reported.
    """
    if not has_waiting_batch(client, run_id):
        return False, ""
    unfixed = unfixed_failures(client, jobs, frozenset(failed))
    if unfixed:
        return False, ("Another batch waits, but this one keeps reporting: no merged pull request declares a "
                       f"Batch-Fix for: {', '.join(unfixed)}.")
    return True, ""


def signal_health(client: GitHub, run_id: int, attempt: int) -> None:
    """Wake the trusted reader. Only live GitHub metadata decides what to refresh."""
    client.request("actions/workflows/develop-health.yml/dispatches", "POST", {
        "ref": "main", "inputs": {"run_id": str(run_id), "run_attempt": str(attempt), "running": "true"},
    })


def watch(client: GitHub, run_id: int, *, clock=None, sleep=time.sleep, attempt: int | None = None,
          grace_seconds: float = STOP_GRACE_SECONDS, interval_seconds: float = WATCH_INTERVAL_SECONDS,
          limit_seconds: float = WATCH_LIMIT_SECONDS, max_errors: int = 5) -> tuple[bool, list[str]]:
    """Poll the batch run; return whether to stop it and the failed suite jobs seen.

    A rejected batch is stopped only while another batch waits for its place and merged
    pull requests declare every failure fixed. Otherwise the slot would sit empty, or go to
    a batch that fails the same way, and the longest jobs would never report.
    Watching fails open: if the listing stays unavailable or the limit passes,
    the batch is left to finish normally and its suites still decide promotion.
    """
    clock = clock or (lambda: datetime.now(timezone.utc))
    started = clock()
    errors = 0
    failed: list[str] = []
    observed_failures: set[int] = set()
    reported_reason = ""
    # Each watcher owns one run attempt. Wake once per distinct failure set.
    signalled: set[tuple[str, ...]] = set()
    while (clock() - started).total_seconds() < limit_seconds:
        try:
            jobs = list_run_jobs(client, run_id)
            evidence = read_evidence(client.request, jobs, run_id=run_id,
                                     attempt=attempt if attempt is not None else 1)
        except BatchError as error:
            errors += 1
            print(f"Batch CI: job listing unavailable ({errors}/{max_errors}): {error}", file=sys.stderr)
            if errors >= max_errors:
                return False, failed
        else:
            errors = 0
            failures = evidence.failures
            failed = sorted({job["name"] for job in failures})
            observed_at = clock()
            key = tuple(failed)
            if attempt is not None and key and key not in signalled:
                try:
                    signal_health(client, run_id, attempt)
                except (BatchError, ValueError) as error:
                    print(f"::warning::Develop health refresh missed for {run_id}/{attempt}: {error} "
                          "Retrying on the next poll or at completion.")
                else:
                    signalled.add(key)
                    print(f"Requested Develop health refresh for {run_id}/{attempt} at "
                          f"{observed_at.isoformat()}: {key}", flush=True)
            decision = watch_decision(jobs, observed_at, grace_seconds, evidence=evidence)
            if decision == "stop":
                try:
                    should_stop, reason = should_free_slot(client, run_id, jobs, failed)
                    decision = "stop" if should_stop else "wait"
                    if reason and reason != reported_reason:
                        reported_reason = reason
                        print(reason, flush=True)
                except BatchError as error:
                    print(f"Batch CI: cannot tell whether a fixed batch is waiting: {error}", file=sys.stderr)
                    decision = "wait"
            for job in failures:
                job_id = job.get("id")
                if isinstance(job_id, int) and job_id not in observed_failures:
                    observed_failures.add(job_id)
                    print(f"Batch report observed failure {job_id} at {observed_at.isoformat()}", flush=True)
            if decision == "stop":
                for job in jobs:
                    job_id = job.get("id")
                    if (isinstance(job_id, int) and is_suite_job(job.get("name"))
                            and job.get("status") in {"queued", "waiting", "pending", "requested"}):
                        print(f"Batch report observed queued job {job_id}", flush=True)
            if decision != "wait":
                return decision == "stop", failed
        sleep(interval_seconds)
    return False, failed


def describe_watch(should_stop: bool, failed: list[str]) -> str:
    if should_stop:
        lines = [f"### Batch stopped early\n\nThese suite jobs failed, so `main` cannot advance to this candidate. "
                 "Another batch is waiting and merged pull requests declare every failure fixed, so jobs still "
                 f"running {STOP_GRACE_SECONDS // 60} minutes or more after the first failure are cancelled. "
                 "Develop health treats this run as red.\n"]
    elif failed:
        lines = ["### Batch finished with failures\n\nThe batch was not stopped early: its jobs reported within "
                 f"{STOP_GRACE_SECONDS // 60} minutes of the first failure, that failure came at least "
                 f"{LATE_FAILURE_SECONDS // 60} minutes into the batch, no other batch was waiting, some "
                 "failure had no declared fix, or the watcher stopped watching.\n"]
    else:
        return "### No suite failed while watching\n"
    return "\n".join([*lines, *(f"- {name}" for name in failed)]) + "\n"


def attempt_identity(job: dict) -> tuple[str, str] | None:
    """Return the name and completion time that identify a job across run attempts.

    A re-run attempt copies each job it does not run under a new id, keeping the
    name and completion time but none of the original's annotations (observed in
    batch run 45203619841, where an unacquired job's copy had no annotations).
    """
    name = job.get("name")
    completed_at = job.get("completed_at")
    if not isinstance(name, str) or not isinstance(completed_at, str):
        return None
    return name, completed_at


# GitHub reports both acquisition loss and execution timeout as cancellation.
# Only the platform's full message with matching execution metadata is evidence.
ACQUISITION_MESSAGE = f"The job {ACQUISITION_FAILURE} of type hosted even after multiple attempts"
EXECUTION_TIMEOUT = re.compile(r"The job has exceeded the maximum execution time of (?:\d+h)?\d+m\d+s")
ANNOTATION_LIMIT = 50


@dataclass(frozen=True)
class BatchEvidence:
    """Observations from one attempt. Never a substitute for validate_results."""
    failures: tuple[dict, ...]
    aggregates: tuple[dict, ...]
    unacquired: tuple[dict, ...]
    interrupted: tuple[dict, ...]
    unknown: tuple[dict, ...]
    passed: bool
    stop_job_active: bool
    cut_short: bool

    @property
    def validation(self) -> str:
        if self.failures:
            return "rejected"
        if self.unknown:
            return "unknown"
        if self.interrupted or self.cut_short:
            return "interrupted"
        if self.aggregates and not any(job["name"].startswith("native / ") for job in self.unacquired):
            return "unknown"
        # Delivery and housekeeping jobs may need a runner retry too, but they
        # cannot change the validation result of suites that already ran.
        if any(is_suite_job(job["name"]) for job in self.unacquired):
            return "capacity"
        return "passed" if self.passed else "unvalidated"


def has_cancelled_step(job: dict) -> bool:
    return any(step.get("conclusion") == "cancelled" and step.get("started_at")
               for step in (job.get("steps") or ()) if isinstance(step, dict))


def has_stopped_batch(job: dict) -> bool:
    """Whether job is the watcher that cancelled its batch, or the separate job that used to."""
    entries = [job] if job.get("name") == STOP_JOB else []
    if job.get("name") == WATCH_JOB:
        entries = [step for step in (job.get("steps") or ()) if isinstance(step, dict) and step.get("name") == STOP_JOB]
    return any(entry.get("conclusion") not in {None, "skipped"} for entry in entries)


def cancellation_reason(job: dict, annotations: list[dict], copied: str | None) -> str:
    messages = {entry.get("message") for entry in annotations if entry.get("annotation_level") == "failure"}
    acquisition = ACQUISITION_MESSAGE in messages or copied == "capacity"
    timeout = any(EXECUTION_TIMEOUT.fullmatch(str(message)) for message in messages) or copied == "timeout"
    never_started = ("runner_name" in job and job["runner_name"] in (None, "")
                     and not job.get("runner_id") and not job.get("steps"))
    if acquisition and never_started and not timeout and messages <= {ACQUISITION_MESSAGE}:
        return "capacity"
    if timeout and not acquisition and job.get("runner_name") and has_cancelled_step(job):
        return "timeout"
    return "unknown" if acquisition or timeout else "interrupted"


def classify_evidence(jobs: list[dict], annotations: dict[int, list[dict]] | None = None,
                      copied: dict[tuple[str, str], str] | None = None, *,
                      conclusion: str | None = None) -> BatchEvidence:
    """Keep independent failures even beside a lost runner or a cancellation."""
    failures, aggregates, lost, interrupted, unknown = [], [], [], [], []
    passed = False
    stop_job_active = False
    for job in jobs:
        name, result = job.get("name"), job.get("conclusion")
        if has_stopped_batch(job):
            stop_job_active = True
        suite = is_suite_job(name)
        if result == "cancelled":
            reason = cancellation_reason(job, (annotations or {}).get(job.get("id"), []),
                                         (copied or {}).get(attempt_identity(job)))
            if reason == "capacity":
                lost.append(job)
            elif reason == "unknown":
                unknown.append(job)
            elif suite and reason == "timeout" and name not in AGGREGATE_JOBS:
                failures.append(job)
            elif suite:
                interrupted.append(job)
        elif suite and result in STOP_CONCLUSIONS:
            (aggregates if name in AGGREGATE_JOBS else failures).append(job)
        elif suite and result == "success":
            passed = True
        elif suite and result != "skipped":
            unknown.append(job)
    # A confirmed promotion acquisition loss explains a cancelled promotion
    # after the suites completed. An ordinary cancellation does not.
    promotion_lost = any(job["name"] == PROMOTION_JOB for job in lost)
    cut_short = (conclusion == "cancelled" and not has_run_to_end(jobs) and not promotion_lost
                 and (passed or bool(aggregates) or any(is_suite_job(job["name"]) for job in lost)))
    return BatchEvidence(tuple(failures), tuple(aggregates), tuple(lost), tuple(interrupted),
                         tuple(unknown), passed, stop_job_active, cut_short)


def read_evidence(read, jobs: list[dict], *, run_id: int | None = None, attempt: int = 1,
                  copied: dict[tuple[str, str], str] | None = None,
                  conclusion: str | None = None) -> BatchEvidence:
    """Read only cancellation annotations, following copies within this run."""
    if any(job.get("run_attempt", attempt) != attempt for job in jobs):
        raise BatchError("Job listing does not match the expected attempt. Refresh the run.")
    annotations = {}
    for job in jobs:
        if job.get("conclusion") != "cancelled" or not isinstance(job.get("id"), int):
            continue
        if "runner_name" not in job or (job["runner_name"] and not has_cancelled_step(job)):
            continue
        # Thanks to GitHub, "REST API endpoints for check runs", List check run
        # annotations: a workflow job's id is its check run id.
        # https://docs.github.com/en/rest/checks/runs#list-check-run-annotations
        entries = read(f"check-runs/{job['id']}/annotations?per_page={ANNOTATION_LIMIT}")
        if (not isinstance(entries, list) or len(entries) >= ANNOTATION_LIMIT
                or any(not isinstance(entry, dict) or not isinstance(entry.get("message"), str)
                       for entry in entries)):
            raise BatchError(f"Job {job['id']} returned incomplete annotations.")
        annotations[job["id"]] = entries
    if copied is None and run_id and attempt > 1 and annotations:
        copied = {}
        for number in range(attempt - 1, max(0, attempt - MAX_PRIOR_ATTEMPTS - 1), -1):
            missing = {attempt_identity(job) for job in jobs if job.get("id") in annotations
                       and not annotations[job["id"]] and attempt_identity(job) not in copied}
            if not missing:
                break
            previous = read_job_pages(read, run_id, attempt=number)
            matches = [job for job in previous if attempt_identity(job) in missing and attempt_identity(job)]
            copied.update(copy_reasons(read_evidence(read, matches, attempt=number)))
    return classify_evidence(jobs, annotations, copied, conclusion=conclusion)


def copy_reasons(evidence: BatchEvidence) -> dict[tuple[str, str], str]:
    return {key: reason for reason, group in (("capacity", evidence.unacquired), ("timeout", evidence.failures))
            for job in group if job.get("conclusion") == "cancelled"
            and (key := attempt_identity(job)) is not None}


def retry_candidates(client: GitHub, jobs: list[dict], *, run_id: int | None = None, attempt: int = 1,
                     copied: dict[tuple[str, str], str] | None = None) -> tuple[list[dict], str]:
    """Retry only confirmed acquisition losses, never other cancellations or failures."""
    evidence = read_evidence(client.request, jobs, run_id=run_id, attempt=attempt, copied=copied)
    if evidence.stop_job_active:
        return [], "The batch was stopped. Check its outcome before retrying."
    failed = sorted({job["name"] for job in evidence.failures} | {
        job["name"] for job in jobs if not is_suite_job(job["name"])
        and job.get("conclusion") in STOP_CONCLUSIONS and job["name"] != FOLLOW_UP_JOB})
    if failed:
        return [], "Jobs failed for reasons other than runner capacity: " + ", ".join(failed) + "."
    if not evidence.unacquired:
        return [], "No job was cancelled for lack of a runner."
    if evidence.validation in {"unknown", "interrupted"} or any(
            job.get("conclusion") == "cancelled" and job not in evidence.unacquired for job in jobs):
        return [], "Conflicting or interrupted jobs. Inspect the attempt before retrying."
    return sorted(evidence.unacquired, key=lambda job: job["id"]), ""


def list_batch_runs(client: GitHub) -> list[dict]:
    """Return the most recent coordinator runs on main."""
    listing = client.request(f"actions/workflows/{BATCH_WORKFLOW}/runs?branch=main&per_page=20")
    runs = listing.get("workflow_runs") if isinstance(listing, dict) else None
    if not isinstance(runs, list):
        raise BatchError("The batch run listing is unavailable.")
    return [run for run in runs if isinstance(run, dict) and isinstance(run.get("id"), int)]


def newer_batch_snapshot(client: GitHub, run_id: int) -> tuple[str, int]:
    """Return ("none" | "started" | "pending", highest listed run ID) for runs created after run_id.

    A newer tick that captured nothing runs only its capture job and cancels
    itself. A newer run with suite jobs validates a later develop commit, which
    contains this candidate, so retrying this run would only delay it.
    """
    state = "none"
    runs = list_batch_runs(client)
    known = max((run["id"] for run in runs), default=0)
    for run in runs:
        if run["id"] <= run_id:
            continue
        jobs = list_run_jobs(client, run["id"])
        if any(is_suite_job(job.get("name")) for job in jobs):
            return "started", known
        capture = [job for job in jobs if job.get("name") == CAPTURE_JOB]
        if run.get("status") != "completed" and (not capture or capture[0].get("status") != "completed"):
            state = "pending"
    return state, known


def newer_batch_state(client: GitHub, run_id: int) -> str:
    """Return "none", "started" or "pending" for batch runs created after run_id."""
    return newer_batch_snapshot(client, run_id)[0]


def wait_for_newer_batch(client: GitHub, run_id: int, *, clock, sleep, deadline: datetime,
                         interval_seconds: float) -> tuple[str | None, int]:
    """Wait while newer batches are pending; return (state or None on timeout, highest run ID)."""
    while True:
        state, known = newer_batch_snapshot(client, run_id)
        if state != "pending":
            return state, known
        if clock() >= deadline:
            return None, known
        sleep(interval_seconds)


def wait_for_batch_run(client: GitHub, known_id: int, *, sleep=None) -> int | None:
    """Wait until GitHub lists a batch run newer than known_id, or return None."""
    if sleep is None:
        sleep = time.sleep
    for _ in range(MAX_APPEARANCE_POLLS):
        sleep(APPEARANCE_INTERVAL_SECONDS)
        newest = max((run["id"] for run in list_batch_runs(client)), default=0)
        if newest > known_id:
            return newest
    return None


def has_retry_expired(client: GitHub, run_id: int, now: datetime) -> bool:
    """Whether the retry that started when run_id's first attempt completed has reached its time limit."""
    completions = [completed_at for job in list_run_jobs(client, run_id, attempt=1)
                   if (completed_at := parse_time(job.get("completed_at"))) is not None]
    return bool(completions) and (now - max(completions)).total_seconds() >= RETRY_LIMIT_SECONDS


def run_awaiting_retry(client: GitHub, current_run_id: int, *, now: datetime | None = None) -> int | None:
    """Return the previous batch run if the runner retry is about to re-run its jobs, else None.

    A batch that loses a job for lack of a runner releases the promotion slot when
    it completes, and a waiting tick takes the slot before the retry can. Only a run
    that completed within RETRY_DEFERRAL_SECONDS and has a retry left qualifies, and
    only while the retry job can still start one. The retry starts the next batch when
    it ends (start_held_batch()).
    """
    now = now or datetime.now(timezone.utc)
    earlier = [run for run in list_batch_runs(client) if run["id"] < current_run_id]
    for run in sorted(earlier, key=lambda run: run["id"], reverse=True):
        jobs = list_run_jobs(client, run["id"])
        if not any(is_suite_job(job.get("name")) for job in jobs):
            continue
        attempt = run.get("run_attempt")
        completed_at = parse_time(run.get("updated_at"))
        if (run.get("status") != "completed" or run.get("conclusion") == "success"
                or not isinstance(attempt, int) or attempt > MAX_ACQUISITION_RETRIES
                or completed_at is None or (now - completed_at).total_seconds() >= RETRY_DEFERRAL_SECONDS):
            return None
        candidates, _ = retry_candidates(client, jobs, run_id=run["id"], attempt=attempt)
        if not candidates or (attempt > 1 and has_retry_expired(client, run["id"], now)):
            return None
        return run["id"]
    return None


def wait_for_run(client: GitHub, run_id: int, *, clock, sleep, deadline: datetime,
                 interval_seconds: float, after_attempt: int = 0) -> dict | None:
    """Poll until the run has an attempt above after_attempt and that attempt completed."""
    while clock() < deadline:
        run = client.request(f"actions/runs/{int(run_id)}")
        if not isinstance(run, dict):
            raise BatchError(f"Run {run_id} returned no metadata.")
        attempt = run.get("run_attempt")
        if isinstance(attempt, int) and attempt > after_attempt and run.get("status") == "completed":
            return run
        sleep(interval_seconds)
    return None


def request_rerun(client: GitHub, run_id: int, candidates: list[dict], *, together: bool) -> bool:
    """Re-run candidates and their dependents; return whether all were asked for at once.

    GitHub has no request for a chosen set of jobs, and a run accepts no second
    request until the first attempt completes. Re-running the run's failed jobs
    covers several at once: retry_candidates() has already rejected a run in which
    anything but an aggregate gate failed. One job, or a run that refuses that
    request, is re-run by itself.
    """
    # Thanks to GitHub, "REST API endpoints for workflow runs", Re-run failed jobs
    # from a workflow run and Re-run a job from a workflow run:
    # https://docs.github.com/en/rest/actions/workflow-runs#re-run-failed-jobs-from-a-workflow-run
    if together and len(candidates) > 1:
        try:
            client.request(f"actions/runs/{int(run_id)}/rerun-failed-jobs", "POST", {})
            return True
        except BatchError as error:
            print(f"Batch CI: re-running one job instead: {error}", file=sys.stderr)
    client.request(f"actions/jobs/{candidates[0]['id']}/rerun", "POST", {})
    return False


def retry_unacquired(client: GitHub, run_id: int, *, clock=None, sleep=time.sleep,
                     retries: int = MAX_ACQUISITION_RETRIES, delay_seconds: float = RETRY_DELAY_SECONDS,
                     interval_seconds: float = WATCH_INTERVAL_SECONDS,
                     limit_seconds: float = RETRY_LIMIT_SECONDS) -> tuple[bool, list[str]]:
    """Re-run batch jobs GitHub cancelled before a hosted runner accepted them.

    GitHub re-runs jobs only in a completed run, so retried jobs start after every
    other job has finished. Each round re-runs every such job with its dependents,
    at most retries rounds in all, and none starts after the time limit. GitHub does not document whether re-running
    failed jobs includes cancelled ones: if an attempt re-ran none of them, that
    round is not counted and later rounds re-run one job each. Return whether the
    run still needs a person (capacity exhausted or time ran out) and the lines
    that report what happened.
    """
    clock = clock or (lambda: datetime.now(timezone.utc))
    deadline = clock() + timedelta(seconds=limit_seconds)
    lines: list[str] = []
    attempt = 0
    rounds = 0
    together = True
    requested: frozenset[tuple[str, str]] = frozenset()
    known: dict[tuple[str, str], str] = {}
    while True:
        run = wait_for_run(client, run_id, clock=clock, sleep=sleep, deadline=deadline,
                           interval_seconds=interval_seconds, after_attempt=attempt)
        if run is None:
            return True, [*lines, "Stopped waiting for the batch run within the retry time limit."]
        if run.get("id") != run_id or run["run_attempt"] != attempt + 1:
            return False, [*lines, "A different attempt superseded this retry."]
        attempt = run["run_attempt"]
        candidates, reason = retry_candidates(client, list_run_jobs(client, run_id), attempt=attempt, copied=known)
        if not candidates:
            return False, [*lines, reason]
        identities = frozenset(identity for job in candidates if (identity := attempt_identity(job)) is not None)
        if requested and requested <= identities:
            together = False
            rounds -= 1
            lines.append("GitHub re-ran none of those jobs; re-running one job per round instead.")
        requested = frozenset()
        known.update(dict.fromkeys(identities, "capacity"))
        names = ", ".join(job.get("name", "?") for job in candidates)
        if rounds == retries:
            return True, [*lines, f"GitHub could not supply a runner after {retries} retries: {names}. "
                                  "This is runner capacity, not a code failure; dispatch the batch with "
                                  "retry once capacity returns."]
        # Look for a newer batch after the delay: one that started meanwhile holds the
        # promotion slot, and a re-run would only queue behind it.
        sleep(delay_seconds)
        while (state := newer_batch_state(client, run_id)) == "pending":
            if clock() >= deadline:
                return True, [*lines, "A newer tick did not finish capturing within the retry time limit."]
            sleep(interval_seconds)
        if state == "started":
            return False, [*lines, "A newer batch already validates a later develop commit; not retrying."]
        if clock() >= deadline:
            return True, [*lines, f"The retry time limit passed without a runner for {names}. "
                                  "This is runner capacity, not a code failure; dispatch the batch with "
                                  "retry once capacity returns."]
        latest = client.request(f"actions/runs/{int(run_id)}")
        if (latest.get("id") != run_id or latest.get("run_attempt") != attempt
                or latest.get("status") != "completed"):
            return False, [*lines, "A different attempt superseded this retry."]
        rounds += 1
        if request_rerun(client, run_id, candidates, together=together):
            requested = identities
        else:
            names = candidates[0].get("name", "?")
        lines.append(f"Retry {rounds} of {retries}: re-running {names} and the jobs that depend on them.")


def held_tick(client: GitHub, run_id: int) -> int | None:
    """Return the scheduled run that captured nothing because run_id awaited its retry, if any."""
    for run in list_batch_runs(client):
        if run["id"] <= run_id:
            continue
        for job in list_run_jobs(client, run["id"]):
            if (job.get("name") != CAPTURE_JOB or job.get("status") != "completed"
                    or not isinstance(job.get("id"), int)):
                continue
            annotations = client.request(f"check-runs/{job['id']}/annotations?per_page=50")
            if not isinstance(annotations, list):
                raise BatchError(f"Job {job['id']} returned no annotation listing.")
            if any(isinstance(entry, dict) and describe_awaited_run(run_id) in str(entry.get("message", ""))
                   for entry in annotations):
                return run["id"]
    return None


def start_held_batch(client: GitHub, run_id: int, *, clock=None, sleep=None,
                     interval_seconds: float = WATCH_INTERVAL_SECONDS,
                     limit_seconds: float = HELD_BATCH_LIMIT_SECONDS) -> tuple[bool, list[str]]:
    """Dispatch one batch if a scheduled tick held back for run_id's retry.

    GitHub starts far fewer ticks than the schedule asks for, so a held tick is not
    soon followed by another. Only a tick whose notice names run_id qualifies, and a
    dispatched batch never holds back, so one retry starts at most one batch. That
    batch captures develop as a tick would, and captures nothing if develop has not
    changed since the last attempt. Return whether a person must start the batch and
    the lines that report what happened.
    """
    clock = clock or (lambda: datetime.now(timezone.utc))
    if sleep is None:
        sleep = time.sleep
    deadline = clock() + timedelta(seconds=limit_seconds)
    try:
        # A tick still capturing may start a batch or hold back itself; let it decide first.
        state, _ = wait_for_newer_batch(client, run_id, clock=clock, sleep=sleep, deadline=deadline,
                                        interval_seconds=interval_seconds)
        if state is None:
            return False, ["A newer tick is still waiting to capture develop; not starting another batch."]
        tick = held_tick(client, run_id) if state == "none" else None
        if tick is None:
            return False, []
        held = f"Scheduled run {tick} held back for this retry"
        if client.request(f"actions/runs/{int(run_id)}").get("status") != "completed":
            return True, [f"{held}, but this batch is still running; dispatch the next batch when it ends."]
        # held_tick() and the status read make several requests, during which the batch
        # starter may have dispatched a batch. Re-check immediately before POST.
        state, known = wait_for_newer_batch(client, run_id, clock=clock, sleep=sleep, deadline=deadline,
                                            interval_seconds=interval_seconds)
        if state is None:
            return False, ["A newer tick is still waiting to capture develop; not starting another batch."]
        if state != "none":
            return False, [f"{held}, but a newer batch already validates a later develop commit; "
                           "not starting another batch."]
        # Thanks to GitHub, "REST API endpoints for workflows", Create a workflow dispatch
        # event, and "Triggering a workflow": GITHUB_TOKEN may start a workflow this way.
        # https://docs.github.com/en/rest/actions/workflows#create-a-workflow-dispatch-event
        # https://docs.github.com/en/actions/how-tos/write-workflows/choose-when-workflows-run/trigger-a-workflow
        client.request(f"actions/workflows/{BATCH_WORKFLOW}/dispatches", "POST", {"ref": "main"})
    except BatchError as error:
        return True, [f"Could not start a batch that may have held back for this retry: {error} "
                      "Check the batch run list and dispatch one if none is running."]
    # Waiting after POST keeps a concurrent starter from missing the new run. A read
    # failure here must not report the accepted dispatch as failed.
    try:
        new_id = wait_for_batch_run(client, known, sleep=sleep)
    except BatchError as error:
        print(f"Batch CI: could not confirm listed batch run after dispatch: {error}", file=sys.stderr)
        new_id = None
    if new_id is not None:
        return False, [f"{held}; started the next batch in its place (run {new_id})."]
    return False, [f"{held}; started the next batch in its place; GitHub has not listed its run yet."]


def retry_and_start_held_batch(client: GitHub, run_id: int) -> tuple[bool, list[str]]:
    """Retry the run's lost jobs, then start the batch that waited, whatever the retry's outcome."""
    try:
        needs_attention, lines = retry_unacquired(client, run_id)
    except BatchError as error:
        needs_attention, lines = True, [f"The retry stopped: {error}"]
    held_needs_attention, held_lines = start_held_batch(client, run_id)
    return needs_attention or held_needs_attention, [*lines, *held_lines]


def start_follow_ups(client: GitHub, run_id: int, attempt: int) -> tuple[list[str], list[str]]:
    """Dispatch every workflow that acts on a completed batch; return the started and failed ones.

    GitHub raises no workflow_run event for a run that GITHUB_TOKEN started, so nothing
    else starts them for such a batch. The retry's own loop covers later attempts.
    """
    # Thanks to GitHub, "GITHUB_TOKEN", When GITHUB_TOKEN triggers workflow runs:
    # only workflow_dispatch and repository_dispatch events create further runs.
    # https://docs.github.com/en/actions/concepts/security/github_token
    started: list[str] = []
    failures: list[str] = []
    values = {"run_id": str(int(run_id)), "run_attempt": str(int(attempt))}
    for workflow, names in FOLLOW_UP_WORKFLOWS.items():
        if workflow == RETRY_WORKFLOW and attempt != 1:
            continue
        try:
            client.request(f"actions/workflows/{workflow}/dispatches", "POST",
                           {"ref": "main", "inputs": {name: values[name] for name in names}})
            started.append(workflow)
        except BatchError as error:
            failures.append(f"{workflow}: {error}")
    return started, failures


def await_attempt(client: GitHub, run_id: int, attempt: int, *, clock=None, sleep=time.sleep) -> None:
    """Wait until this attempt of the batch has completed; its last job starts the caller."""
    clock = clock or (lambda: datetime.now(timezone.utc))
    deadline = clock() + timedelta(seconds=FOLLOW_UP_WAIT_SECONDS)
    while clock() < deadline:
        run = client.request(f"actions/runs/{int(run_id)}")
        current = run.get("run_attempt") if isinstance(run, dict) else None
        if not isinstance(current, int):
            raise BatchError(f"Run {run_id} returned no metadata.")
        if current > attempt or (current == attempt and run.get("status") == "completed"):
            return
        sleep(FOLLOW_UP_INTERVAL_SECONDS)
    raise BatchError(f"Batch {run_id} attempt {attempt} did not complete within the waiting limit.")


def describe_retry(needs_attention: bool, lines: list[str]) -> str:
    title = "### Runner retry needs attention" if needs_attention else "### Runner retry"
    return "\n".join([title, "", *(f"- {line}" for line in lines)]) + "\n"


def scheduled_retry_check() -> int | None:
    """Return the batch run a scheduled capture must leave to the runner retry, if any.

    A dispatched batch is a person's decision and never waits. The check fails open:
    without an answer from GitHub the tick captures develop as usual.
    """
    if os.environ.get("GITHUB_EVENT_NAME") != "schedule":
        return None
    try:
        # The capture credential may write the marker but not read workflow runs.
        client = GitHub(os.environ["GITHUB_REPOSITORY"], os.environ["ACTIONS_TOKEN"])
        return run_awaiting_retry(client, int(os.environ["GITHUB_RUN_ID"]))
    except (BatchError, KeyError, ValueError) as error:
        print(f"Batch CI: cannot tell whether a batch awaits a runner retry: {error}", file=sys.stderr)
        return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("snapshot", "promote", "prune-caches", "watch", "retry-runners",
                                            "start-follow-ups", "await-attempt", "record-validation"))
    parser.add_argument("--retry", action="store_true")
    parser.add_argument("--base", default="")
    parser.add_argument("--candidate", default="")
    arguments = parser.parse_args()
    try:
        # The develop compiler-cache workflow prunes its own scope; every other
        # command controls the batch and runs only from trusted main.
        allowed = PRUNED_CACHE_REFS if arguments.command == "prune-caches" else ("refs/heads/main",)
        if os.environ.get("GITHUB_REF") not in allowed:
            raise BatchError("Batch control may run only from main." if arguments.command != "prune-caches"
                             else "Cache pruning may run only from main or develop.")
        client = GitHub(os.environ["GITHUB_REPOSITORY"], os.environ["GH_TOKEN"])
        if arguments.command == "snapshot":
            outputs = snapshot(client, Path.cwd(), os.environ["GITHUB_SHA"], retry=arguments.retry,
                               is_scheduled=os.environ.get("GITHUB_EVENT_NAME") == "schedule",
                               awaited_retry=scheduled_retry_check)
            with Path(os.environ["GITHUB_OUTPUT"]).open("a", encoding="utf-8") as stream:
                for name, value in outputs.items():
                    if name != "reason":
                        stream.write(f"{name}={value}\n")
            annotation, summary = describe_snapshot(outputs)
            print(annotation or outputs["reason"])
        elif arguments.command == "watch":
            should_stop, failed = watch(client, int(os.environ["GITHUB_RUN_ID"]),
                                        attempt=int(os.environ["GITHUB_RUN_ATTEMPT"]))
            with Path(os.environ["GITHUB_OUTPUT"]).open("a", encoding="utf-8") as stream:
                stream.write(f"should_stop={'true' if should_stop else 'false'}\n")
            summary = describe_watch(should_stop, failed)
            print(summary, end="")
        elif arguments.command == "retry-runners":
            needs_attention, lines = retry_and_start_held_batch(client, int(os.environ["BATCH_RUN_ID"]))
            summary = describe_retry(needs_attention, lines)
            print(summary, end="")
            if needs_attention:
                escaped = " ".join(lines).replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")
                print(f"::error title=Batch runner retry::{escaped}")
                if os.environ.get("GITHUB_STEP_SUMMARY"):
                    with Path(os.environ["GITHUB_STEP_SUMMARY"]).open("a", encoding="utf-8") as stream:
                        stream.write(summary)
                return 1
        elif arguments.command == "start-follow-ups":
            started, failures = start_follow_ups(client, int(os.environ["GITHUB_RUN_ID"]),
                                                 int(os.environ["GITHUB_RUN_ATTEMPT"]))
            summary = "### Follow-up workflows\n\n" + "".join(
                [*(f"- Started {name}\n" for name in started), *(f"- Not started: {line}\n" for line in failures)])
            print(summary, end="")
            if failures:
                raise BatchError("some follow-up workflows did not start; dispatch them on main by hand.")
        elif arguments.command == "await-attempt":
            await_attempt(client, int(os.environ["BATCH_RUN_ID"]), int(os.environ["BATCH_RUN_ATTEMPT"]))
            return 0
        elif arguments.command == "record-validation":
            record_validation(client, arguments.candidate, int(os.environ["GITHUB_RUN_ID"]))
            return 0
        elif arguments.command == "prune-caches":
            deleted, failures = prune_caches(client, os.environ["GITHUB_REF"])
            summary = describe_pruning(deleted, failures)
            print(summary, end="")
            for failure in failures:
                escaped = failure.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")
                print(f"::warning title=Cache not deleted::{escaped}")
        else:
            promote(client, Path.cwd(), arguments.base, arguments.candidate, json.loads(os.environ["BATCH_RESULTS"]))
            summary = f"Promoted exactly {arguments.candidate} to main.\n"
            print(summary, end="")
        if os.environ.get("GITHUB_STEP_SUMMARY"):
            with Path(os.environ["GITHUB_STEP_SUMMARY"]).open("a", encoding="utf-8") as stream:
                stream.write(summary)
        return 0
    except (BatchError, KeyError, TypeError, ValueError, OSError, subprocess.SubprocessError) as error:
        print(f"Batch CI: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
