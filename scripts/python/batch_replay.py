#!/usr/bin/env python3
"""Compare starter, capture guards and a one-tick delay using only recorded observations."""
from __future__ import annotations

from dataclasses import dataclass
from datetime import datetime, timedelta
import json
import math
from pathlib import Path

import batch_ci as ci
import batch_start as starter
import develop_health


FIXTURES = Path(__file__).parent / "fixtures/batch_outcome"
EXPIRY = timedelta(hours=2)
UNKNOWN = "unknown"


def timestamp(value: str) -> datetime:
    result = ci.parse_time(value)
    if result is None:
        raise ValueError(f"Missing or invalid timestamp {value!r}. Check the capture record.")
    return result


class History:
    """Read-only view just before a capture. Never expose the current run or future rerun results."""

    def __init__(self, base, candidate, previous, runs, merges, now):
        self.heads = {"main": base, "develop": candidate, ci.ATTEMPT_BRANCH: previous}
        self.runs = {}
        for run in sorted(runs, key=lambda r: r["run_attempt"]):
            if timestamp(run["updated_at"]) <= now:
                self.runs[run["id"]] = run
        self.merges = [merge for merge in merges if timestamp(merge["merged_at"]) <= now]
        self.now = now

    def head(self, branch):
        return self.heads[branch]

    def is_ancestor(self, base, candidate):
        # The window verifies base and candidate offsets on one first-parent chain.
        return base == self.head("main") and any(m["sha"] == candidate for m in self.merges)

    def request(self, path):
        if path.startswith("actions/workflows/"):
            return {"workflow_runs": list(self.runs.values())}
        if path.startswith("actions/runs/"):
            jobs = self.runs[int(path.split("/")[2])]["jobs"]
            return {"total_count": len(jobs), "jobs": jobs}
        if path.startswith("check-runs/"):
            identifier = int(path.split("/")[1])
            for run in self.runs.values():
                for job in run["jobs"]:
                    if job["id"] == identifier:
                        return job.get("annotations", [])
        if path.startswith("pulls?"):
            page = int(path.rsplit("=", 1)[1])
            size = starter.PULL_REQUEST_PAGE_SIZE
            entries = self.merges[::-1][(page - 1) * size:page * size]
            return [dict(merged_at=m["merged_at"], updated_at=m["merged_at"],
                         body="\n".join(f"Batch-Fix: {job}" for job in m.get("fixes", ()))) for m in entries]
        raise ci.BatchError(f"Unrecorded request {path}. Supply complete replay evidence.")

    get = request


def repairs(history):
    """Use the same completed health transition and declaration window as the starter."""
    for run in sorted(history.runs.values(), key=lambda r: r["id"], reverse=True):
        health = develop_health.read_batch(history, run, run["jobs"])
        if health is None:
            continue
        since = starter.capture_time(run["jobs"])
        if since is None:
            raise ci.BatchError("Missing prior capture time.")
        recent = [m for m in history.merges if timestamp(m["merged_at"]) > since]
        failed = set(health.failed_jobs)
        changed = any(m.get("edited_at") and timestamp(m["edited_at"]) > history.now for m in recent)

        declared = None if changed else starter.declared_fixes(history, since)
        state = dict(source=run["id"], failed=sorted(failed), declarations=None,
                     outstanding=None, late_after_repair=None)
        if changed and failed:
            return state
        matching = [timestamp(m["merged_at"]) for m in recent if failed.intersection(m.get("fixes", ()))]
        late = []
        if matching:
            late = sorted(j["name"] for j in run["jobs"] if j["name"] in failed
                          and timestamp(j["completed_at"]) > min(matching))
        state.update(declarations=sorted(declared) if declared is not None else None,
                     outstanding=sorted(failed - (declared or set())), late_after_repair=late)
        return state
    raise ci.BatchError("No preceding validation in the window.")


@dataclass(frozen=True)
class Deferral:
    failures: frozenset[str]
    started: datetime


def decisions(history, run_id, expected_main, *, scheduled, retry=False):
    """Compare the production paths at a single opportunity, before the marker can move."""
    def awaiting_retry():
        return ci.run_awaiting_retry(history, run_id, now=history.now) if scheduled else None

    result = {"starter": UNKNOWN, "snapshot": UNKNOWN, "repairs": None}
    try:
        plan = ci.plan_snapshot(history, expected_main, retry=retry, is_scheduled=scheduled,
                                awaited_retry=awaiting_retry)
        result["snapshot"] = "capture" if isinstance(plan, ci.CapturePlan) else (
            "replace" if plan.get("should_replace") == "true" else "skip")
        if isinstance(plan, dict):
            result["guard"] = plan["reason"]
        state = repairs(history)
        result["repairs"] = state
        if state["outstanding"] is None:
            raise ci.BatchError("PR body changed after this tick. Historical declarations unavailable.")
        start, reason = starter.decide(history, current_run_id=run_id, now=history.now)
        result.update(starter="start" if start else "wait", reason=reason)
    except (ci.BatchError, develop_health.HealthError, KeyError, ValueError, TypeError) as error:
        result["missing"] = str(error)
    return result


def compare(history, run_id, expected_main, *, scheduled=True, retry=False, deferred=None):
    """A delay suppresses only an eligible scheduled tick. It cannot authorize a capture."""
    result = decisions(history, run_id, expected_main, scheduled=scheduled, retry=retry)
    result["trial"] = "keep"
    if result["starter"] == UNKNOWN:
        return result, deferred
    state = result["repairs"]
    outstanding = frozenset(state["outstanding"])
    if not outstanding:
        deferred = None
    if (not scheduled or retry or result["starter"] != "wait" or result["snapshot"] != "capture" or not outstanding
            or outstanding != frozenset(state["failed"])):
        return result, deferred
    if deferred and deferred.failures == outstanding:
        result["trial"] = "expired" if history.now >= deferred.started + EXPIRY else "limit"
        return result, deferred
    result.update(trial="defer", expires=(history.now + EXPIRY).isoformat())
    return result, Deferral(outstanding, history.now)


def read_window(directory=FIXTURES):
    data = json.loads((directory / "schedule.json").read_text(encoding="utf-8"))
    records = json.loads((directory / "comparison.json").read_text(encoding="utf-8"))
    index = {(r["id"], r["run_attempt"]): r for r in records}
    attempts = [dict(data["previous"], status="completed")]
    for entry in data["attempts"]:
        record = index.pop((entry["id"], entry["attempt"]))
        attempts.append(dict(record, **entry, status="completed"))
    if index:
        raise ValueError("Missing attempt metadata. Match schedule.json to comparison.json.")
    return data["base"], data["merges"], attempts


def percentile(values):
    return sorted(values)[math.ceil(len(values) * 0.95) - 1] if values else None


def replay(base, merges, attempts):
    """Keep observed opportunities fixed. Only retained runs may inform subsequent trial decisions."""
    chain = [base] + [m["sha"] for m in merges]
    positions = {sha: i for i, sha in enumerate(chain)}
    if len(positions) != len(chain):
        raise ValueError("Duplicate merge in first-parent history.")
    attempts = sorted(attempts, key=lambda r: (r["id"], r["run_attempt"]))
    captures = [r for r in attempts[1:] if r["run_attempt"] == 1]
    # The seed provides health and carry-in, but its changes may have been
    # captured even earlier. Only new merges have observable first waits.
    carried_in = set(chain[1:positions[attempts[0]["candidate"]] + 1])
    observed, trial, promoted = {}, {}, {}
    skipped = set()
    deferred = None
    results = []
    for run in captures:
        now = starter.capture_time(run["jobs"])
        if now is None:
            raise ValueError(f"Missing capture time in {run['id']}.")
        start, end = positions[run["base"]], positions[run["candidate"]]
        if not start < end or timestamp(merges[end - 1]["merged_at"]) > now:
            raise ValueError(f"Inconsistent first-parent history for {run['id']}.")
        changes = merges[start:end]

        def history(excluded):
            available = [r for r in attempts if r["id"] < run["id"] and r["id"] not in excluded]
            marker = next((r["candidate"] for r in reversed(available) if r["run_attempt"] == 1), None)
            return History(run["base"], run["candidate"], marker, available, merges[:end], now)

        scheduled = run["event"] == "schedule"
        actual = decisions(history(set()), run["id"], run["head_sha"], scheduled=scheduled)
        model, deferred = compare(history(skipped), run["id"], run["head_sha"],
                                  scheduled=scheduled, deferred=deferred)
        # Current capacity guards can also differ from historical captures. Attribute
        # only the incremental change from the proposed delay to this experiment.
        omit = model["trial"] == "defer"
        if omit:
            skipped.add(run["id"])
        facts = ci.classify_evidence(run["jobs"], {j["id"]: j.get("annotations", []) for j in run["jobs"]},
                                     conclusion=run["conclusion"])
        findings = sorted({j["name"] for j in facts.failures})
        state = model["repairs"]
        new = sorted(set(findings) - set(state["failed"])) if state else None
        carried = sum(m["sha"] in observed or m["sha"] in carried_in for m in changes)
        results.append(dict(run=run["id"], event=run["event"], candidate=run["candidate"], at=now.isoformat(),
                            baseline=actual, model=model, findings=findings, new_jobs=new,
                            changes=len(changes), carried=carried,
                            oldest_pr=changes[0]["number"], oldest_seconds=int(
                                (now - timestamp(changes[0]["merged_at"])).total_seconds()),
                            avoided_suite_seconds=run["suite_seconds"] if omit else 0,
                            unknown_runtimes=run["unknown_runtimes"] if omit else 0))
        for merge in changes:
            if merge["sha"] in carried_in:
                continue
            observed.setdefault(merge["sha"], now)
            if not omit:
                trial.setdefault(merge["sha"], now)

    for run in attempts[1:]:
        for job in run["jobs"]:
            if job["name"] == ci.PROMOTION_JOB and job["conclusion"] == "success":
                for merge in merges[positions[run["base"]]:positions[run["candidate"]]]:
                    promoted.setdefault(merge["sha"], timestamp(job["completed_at"]))

    return summarize(results, merges, observed, trial, promoted, len(carried_in))


def summarize(results, merges, observed, trial, promoted, carry_in):
    def waits(events):
        return [int((events[m["sha"]] - timestamp(m["merged_at"])).total_seconds())
                for m in merges if m["sha"] in events]

    delays = [(trial[sha] - first).total_seconds() for sha, first in observed.items() if sha in trial]
    omitted = [r for r in results if r["model"]["trial"] == "defer"]
    for row in omitted:
        next_capture = trial.get(row["candidate"])
        elapsed = next_capture - timestamp(row["at"]) if next_capture else None
        row["delay_seconds"] = int(elapsed.total_seconds()) if elapsed is not None else None
    return dict(captures=results, totals=dict(
        captures=len(results), scheduled=sum(r["event"] == "schedule" for r in results),
        deferred=len(omitted), delayed_findings=sum(len(r["findings"]) for r in omitted),
        delayed_new_jobs=sum(len(r["new_jobs"]) for r in omitted),
        avoided_suite_seconds=sum(r["avoided_suite_seconds"] for r in results),
        unknown_runtimes=sum(r["unknown_runtimes"] for r in results),
        carry_in=carry_in, new_merges=len(observed), delayed_merges=sum(delay > 0 for delay in delays),
        missing_next_capture=len(observed) - len(trial), promoted=len(promoted),
        first_capture_p95_seconds=percentile(waits(observed)), trial_capture_p95_seconds=percentile(waits(trial)),
        promotion_p95_seconds=percentile(waits(promoted)), trial_promotion_p95_seconds=None))


if __name__ == "__main__":
    print(json.dumps(replay(*read_window()), indent=2))
