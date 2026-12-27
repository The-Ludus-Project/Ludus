"""Read-only batch records. Combine downloaded reports with python batch_telemetry.py FILE ..."""
from __future__ import annotations

from collections import Counter
import json
from pathlib import Path
import sys

from batch_ci import BatchError, BatchEvidence, attempt_identity, parse_time, validate_sha


MAX_CHANGES = 100
UNKNOWN = "unknown"


def first_parent_changes(read, base: str, candidate: str) -> list[str]:
    """Identify each integration once, even when many later captures carry it."""
    changes = []
    current = validate_sha(candidate)
    while current != base:
        if len(changes) >= MAX_CHANGES:
            raise BatchError("First-parent history exceeds the reporting limit.")
        commit = read(f"git/commits/{current}")
        if commit.get("sha") != current or not commit.get("parents"):
            raise BatchError("First-parent history unavailable.")
        changes.append(current)
        current = validate_sha(commit["parents"][0].get("sha"))
    return changes


def first_failure(facts: BatchEvidence) -> dict:
    if any(parse_time(job.get("completed_at")) is None for job in facts.failures):
        return {}
    return min(facts.failures, key=lambda job: (parse_time(job["completed_at"]), job["id"]), default={})


def job_records(url: str, attempt: int, jobs: list[dict], facts: BatchEvidence, origins: dict) -> list[dict]:
    reasons = {}
    for reason, group in (("aggregate", facts.aggregates), ("capacity", facts.unacquired),
                          ("interrupted", facts.interrupted), (UNKNOWN, facts.unknown)):
        reasons.update((job["id"], reason) for job in group)
    for job in facts.failures:
        reasons[job["id"]] = "timeout" if job["conclusion"] in {"cancelled", "timed_out"} else "failure"
    records = []
    for job in jobs:
        result = job.get("conclusion")
        identity = attempt_identity(job)
        origin = (attempt, job["id"])
        if identity:
            origin = origins.setdefault((identity, result), origin)
        start, end = parse_time(job.get("started_at")), parse_time(job.get("completed_at"))
        reason = reasons.get(job["id"], result or UNKNOWN)
        runtime = None
        if origin[0] != attempt or result == "skipped" or reason == "capacity":
            runtime = 0
        elif start and end and start <= end and (job.get("runner_name") or job.get("steps")):
            runtime = int((end - start).total_seconds())
        record = {key: job.get(key) for key in ("id", "name", "conclusion", "started_at", "completed_at")}
        record.update(reason=reason, runner_class=job.get("labels") or None, runtime_seconds=runtime,
                      url=f"{url}/job/{job['id']}", origin_attempt=origin[0], origin_url=f"{url}/job/{origin[1]}")
        record["missing"] = [key for key, value in record.items() if value is None]
        records.append(record)
    return records


def totals(records: list[dict]) -> dict:
    counts = Counter(row["validation"] for row in records)
    return {"total": len(records), "unknown": counts[UNKNOWN], "validation": dict(counts),
            "promotion": dict(Counter(row["promotion"] for row in records)),
            "publication": dict(Counter(row["publication"] for row in records))}


def summarize(records: list[dict]) -> dict:
    """Deduplicate overlapping report windows. A rerun belongs to its original run."""
    by_attempt = {(r["repository"], r["run_id"], r["attempt"]): r for r in records}
    attempts = [by_attempt[key] for key in sorted(by_attempt)]
    candidates = {}
    changes = Counter()
    missing = 0
    for row in attempts:
        if not row["candidate"] or not row["base"]:
            missing += row["validation"] != "unvalidated"
            continue
        key = row["repository"], row["base"], row["candidate"]
        previous = candidates.get(key, {})
        latest = {field: row[field] for field in ("repository", "base", "candidate", "run_id", "attempt",
                                                  "validation", "promotion", "publication", "changes")}
        latest["first_actionable_job"] = previous.get("first_actionable_job") or row["first_actionable_job"]
        if previous.get("promotion") == "success":
            latest["promotion"] = "success"
        if row["changes"] is None:
            latest["changes"] = previous.get("changes")
        candidates[key] = latest
    for row in candidates.values():
        changes.update((row["repository"], sha) for sha in set(row["changes"] or []))
    jobs = [job for row in attempts for job in row["jobs"]]
    return {"attempts": totals(attempts), "candidates": totals(list(candidates.values())),
            "unknown_captures": missing, "candidate_results": list(candidates.values()),
            "unique_changes": len(changes), "carried_changes": sum(count > 1 for count in changes.values()),
            "unknown_change_sets": sum(row["changes"] is None for row in candidates.values()),
            "known_runtime_seconds": sum(job["runtime_seconds"] or 0 for job in jobs),
            "unknown_runtimes": sum(job["runtime_seconds"] is None for job in jobs)}


if __name__ == "__main__":
    rows = []
    for filename in sys.argv[1:]:
        report = json.loads(Path(filename).read_text(encoding="utf-8"))
        if report["version"] != 1:
            raise SystemExit("Unsupported batch report version.")
        rows.extend(report["records"])
    print(json.dumps(summarize(rows), indent=2))
