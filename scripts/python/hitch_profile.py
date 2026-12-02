"""Replay and inspect the opt-in World hitch qualification using exported Perfetto JSON."""

from __future__ import annotations

import argparse
from dataclasses import dataclass, field
from decimal import Decimal
import hashlib
import json
from pathlib import Path
import platform
from statistics import median
from time import perf_counter_ns
import subprocess
import sys

from runtime_profile import percentile


ANCHOR = 48
LAST_FRAME = 96
PRE_FRAMES = 6
BUDGET_NS = 3_000_000
DELAY_NS = 5_000_000
CLUSTER_BUDGET_NS = 20_000_000
SCRIPTED_STEADY_NS = 5_000_000
SCRIPTED_SPIKE_NS = 30_000_000
LIVE_SUMMARY_POST_FRAMES = 9
REPEAT_QUERIES = 2048
REPEAT_FRAMES = 24
LAG_QUERIES = 12
LAG_SEARCH = 3
ORDER_ONSET = 46
SUSTAINED_FRAMES = 3
CLUSTER_CASES = ("isolated", "cluster", "cluster-incomplete")
SHORT_WORKER_CASES = ("worker-short-before", "worker-short-after", "worker-short-missing")
CASES = (
    "control", "delay", "burst", "repeat", "repeat-control", "cooccurring", "distractor-only",
    *CLUSTER_CASES, "pressure", "incomplete", "frequent-path", "costlier-path",
    "action", "idle-action", "order-change", "order-reversal", "leading-burst",
    "following-burst", "caller-control", "caller-shift", "caller-one", "worker-delay", "worker-queue", "worker-undelayed",
    "worker-no-other", "worker-wrong-order", "worker-missing",
    *SHORT_WORKER_CASES,
)


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


@dataclass(frozen=True)
class Event:
    row: int
    thread: tuple[int, int]
    name: str
    time: int
    args: dict
    phase: str
    flow: int | None


@dataclass
class OpenScope:
    start: Event
    parent: str | None
    children: int = 0
    child_incomplete: bool = False


@dataclass(frozen=True)
class Scope:
    start: Event
    stop: Event
    parent: str | None
    exclusive: int | None

    @property
    def inclusive(self) -> int:
        return self.stop.time - self.start.time


@dataclass(frozen=True)
class Frame:
    start: Event
    stop: Event

    @property
    def duration(self) -> int:
        return self.stop.time - self.start.time


@dataclass
class Capture:
    coverage: dict
    boundaries: dict[int, Event] = field(default_factory=dict)
    scopes: dict[str, list[Scope]] = field(default_factory=dict)
    markers: list[Event] = field(default_factory=list)
    flows: list[Event] = field(default_factory=list)

    @classmethod
    def read(cls, path: Path) -> Capture:
        with path.open(encoding="utf-8") as source:
            data = json.load(source, parse_float=Decimal)
        capture = cls(data["ludusHitchCapture"])
        stacks: dict[tuple[int, int], list[OpenScope]] = {}
        for row, raw in enumerate(data["traceEvents"]):
            if raw["ph"] not in ("B", "E", "i", "s", "f"):
                continue
            event = Event(
                row, (raw["pid"], raw["tid"]), raw["name"], int(raw["ts"] * 1000),
                raw.get("args", {}), raw["ph"], raw.get("id"),
            )
            stack = stacks.setdefault(event.thread, [])
            if event.phase == "B":
                stack.append(OpenScope(event, stack[-1].start.name if stack else None))
            elif event.phase == "E":
                require(bool(stack) and event.args["siteId"] == stack[-1].start.args["siteId"],
                        f"{path}: scope identity mismatch at traceEvents[{row}]")
                scope = stack.pop()
                inclusive = event.time - scope.start.time
                require(inclusive >= 0, f"{path}: negative scope duration at traceEvents[{row}]")
                incomplete = event.args.get("incomplete", False)
                if stack:
                    stack[-1].children += inclusive
                    stack[-1].child_incomplete |= incomplete
                if not incomplete:
                    exclusive = inclusive - scope.children if not scope.child_incomplete else None
                    capture.scopes.setdefault(event.name, []).append(Scope(scope.start, event, scope.parent, exclusive))
                else:
                    capture.markers.append(event)
            elif event.phase == "i":
                if event.name == "FrameMark" and "frameId" in event.args:
                    frame_id = event.args["frameId"]
                    require(frame_id not in capture.boundaries, f"{path}: duplicate frame ID {frame_id}")
                    capture.boundaries[frame_id] = event
                else:
                    capture.markers.append(event)
            else:
                capture.flows.append(event)
        require(not any(stacks.values()), f"{path}: unclosed export scope")
        return capture

    def frame(self, frame_id: int) -> Frame | None:
        if not (self.coverage["firstCompleteBoundaryFrameId"] < frame_id <=
                self.coverage["lastCompleteBoundaryFrameId"]):
            return None
        start, stop = self.boundaries.get(frame_id - 1), self.boundaries.get(frame_id)
        if start is None or stop is None or start.thread != stop.thread:
            return None
        return Frame(start, stop)

    def complete_frames(self) -> dict[int, Frame]:
        return {frame_id: frame for frame_id in sorted(self.boundaries)
                if (frame := self.frame(frame_id)) is not None}

    def scopes_in(self, frame: Frame, name: str) -> list[Scope]:
        return [scope for scope in self.scopes.get(name, ())
                if frame.start.time <= scope.start.time <= scope.stop.time <= frame.stop.time
                and (scope.start.thread != frame.start.thread or
                     frame.start.row < scope.start.row <= scope.stop.row < frame.stop.row)]


def describe_frame(frame_id: int, frame: Frame) -> dict:
    return {
        "frame_id": frame_id, "duration_ns": frame.duration,
        "boundary_rows": [frame.start.row, frame.stop.row],
    }


def describe_scope(scope: Scope) -> dict:
    return {
        "scope": scope.start.name, "site_id": scope.start.args["siteId"], "caller": scope.parent,
        "inclusive_ns": scope.inclusive, "exclusive_ns": scope.exclusive,
        "rows": [scope.start.row, scope.stop.row],
    }


def summarize_scopes(capture: Capture, frame: Frame, name: str) -> dict:
    scopes = capture.scopes_in(frame, name)
    has_incomplete = any(marker.name == name and marker.args.get("incomplete", False)
                         and frame.start.time <= marker.time <= frame.stop.time for marker in capture.markers)
    if has_incomplete:
        return {"status": "unavailable"}
    if not scopes:
        exists_elsewhere = name in capture.scopes
        return {"status": "outside-range" if exists_elsewhere else "absent",
                "calls": 0, "inclusive_ns": 0, "exclusive_ns": 0}
    return {
        "status": "complete", "calls": len(scopes),
        "inclusive_ns": sum(scope.inclusive for scope in scopes),
        "exclusive_ns": (sum(scope.exclusive for scope in scopes)
                         if all(scope.exclusive is not None for scope in scopes) else None),
        "events": [describe_scope(scope) for scope in scopes],
    }


def compare(capture: Capture, control: Capture, anchor: int, control_anchor: int,
            before: int, after: int, name: str) -> dict:
    rows = []
    for offset in range(-before, after + 1):
        frame_id, control_id = anchor + offset, control_anchor + offset
        observed, baseline = capture.frame(frame_id), control.frame(control_id)
        row = {"offset": offset, "frame_id": frame_id, "control_frame_id": control_id}
        if observed is None or baseline is None:
            rows.append({**row, "status": "unavailable"})
            continue
        row.update({
            "status": "complete",
            "frame": describe_frame(frame_id, observed), "control_frame": describe_frame(control_id, baseline),
            "observed": summarize_scopes(capture, observed, name), "control": summarize_scopes(control, baseline, name),
        })
        for key in ("calls", "inclusive_ns", "exclusive_ns"):
            observed_value, control_value = row["observed"].get(key), row["control"].get(key)
            if observed_value is not None and control_value is not None:
                row[f"delta_{key}"] = observed_value - control_value
        rows.append(row)
    aggregates = {}
    for key in ("delta_calls", "delta_inclusive_ns", "delta_exclusive_ns"):
        values = [row[key] for row in rows if key in row]
        aggregates[key] = {"frames": len(values), "mean_per_frame": sum(values) / len(values) if values else None}
    return {"aggregate": aggregates, "schema": 1, "units": "ns", "scope": name, "anchor": anchor, "control_anchor": control_anchor,
            "before": before, "after": after, "complete_frames": sum(row["status"] == "complete" for row in rows),
            "rows": rows}


def over_budget(capture: Capture) -> list[dict]:
    budget = capture.coverage["frameBudgetNanoseconds"]
    return [describe_frame(frame_id, frame) for frame_id, frame in capture.complete_frames().items()
            if frame.duration > budget]


def sample_profile(values: list[int]) -> dict:
    return {"count": len(values), "median_ns": median(values), "p95_ns": percentile(values, 0.95),
            "max_ns": max(values)} if values else {"count": 0}


def compare_paths(capture: Capture) -> dict:
    paths = {"HitchCheapPath": [], "HitchExpensivePath": []}
    scope_costs = {name: [] for name in paths}
    missing = []
    combined = []
    for frame_id, frame in capture.complete_frames().items():
        scopes = capture.scopes_in(frame, "HitchPath")
        markers = [marker for marker in capture.markers
                   if marker.name in paths and frame.start.time <= marker.time < frame.stop.time]
        if len(scopes) != 1 or len(markers) != 1:
            missing.append(frame_id)
            continue
        marker = markers[0]
        paths[marker.name].append(frame.duration)
        scope_costs[marker.name].append(scopes[0].inclusive)
        combined.append(frame.duration)
    return {"paths": {name: {"frame": sample_profile(values), "scope": sample_profile(scope_costs[name])}
                      for name, values in paths.items()},
            "combined": sample_profile(combined), "unavailable_frame_ids": missing}


def query_callers(capture: Capture) -> dict:
    attributed = {}
    for frame_id, frame in capture.complete_frames().items():
        for scope in capture.scopes_in(frame, "HitchSharedWork"):
            attributed.setdefault(scope.parent, []).append({"frame_id": frame_id, **describe_scope(scope)})
    return {parent: {"inclusive": sample_profile([scope["inclusive_ns"] for scope in scopes]),
                     "events": scopes} for parent, scopes in attributed.items()}


def query_cohorts(observed: Capture, baseline: Capture) -> dict:
    def collect(capture: Capture) -> list[dict]:
        frames = []
        for frame_id, frame in capture.complete_frames().items():
            tags = [event.row for event in capture.markers
                    if event.name == "HitchBusyPhase" and frame.start.time <= event.time < frame.stop.time]
            calls = len(capture.scopes_in(frame, "HitchWorldQuery"))
            frames.append({**describe_frame(frame_id, frame), "busy_phase_rows": tags, "world_query_calls": calls})
        return frames

    observed_rows, baseline_rows = collect(observed), collect(baseline)
    selected = [frame for frame in observed_rows if frame["busy_phase_rows"] and frame["duration_ns"] > BUDGET_NS]
    other = [frame for frame in observed_rows if frame not in selected]
    baseline_in_phase = [frame for frame in baseline_rows if frame["busy_phase_rows"]]
    return {
        "selection": "complete frames in HitchBusyPhase over 3,000,000 ns",
        "baseline": "complete frames in HitchBusyPhase with matching World input and capture options",
        "selected": {"frame_count": len(selected), "frames": selected},
        "remaining": {"frame_count": len(other), "frames": other},
        "matched_phase": {"frame_count": len(baseline_in_phase), "frames": baseline_in_phase},
        "unavailable_observed_frame_ids": sorted(set(observed.boundaries) - set(observed.complete_frames())),
        "unavailable_baseline_frame_ids": sorted(set(baseline.boundaries) - set(baseline.complete_frames())),
    }


def query_order(capture: Capture, anchor: int) -> dict:
    # Baseline is the first complete frame before the declared search window.
    baseline = capture.frame(anchor - PRE_FRAMES - 1)
    interval = range(anchor - PRE_FRAMES, anchor + 1)
    observations = {}
    for frame_id in interval:
        frame = capture.frame(frame_id)
        if frame is None:
            continue
        scopes = capture.scopes_in(frame, "HitchPhaseFirst") + capture.scopes_in(frame, "HitchPhaseSecond")
        if len(scopes) == 2:
            observations[frame_id] = [describe_scope(scope) for scope in sorted(scopes, key=lambda scope: scope.start.row)]
    onset = None
    if baseline is None or len(observations) != len(interval):
        return {"status": "unavailable", "observations": observations}
    run_start = None
    for frame_id, scopes in observations.items():
        if scopes[0]["scope"] == "HitchPhaseSecond":
            run_start = frame_id if run_start is None else run_start
            if frame_id - run_start + 1 >= SUSTAINED_FRAMES and onset is None:
                onset = run_start
        else:
            run_start = None
    return {"status": "complete", "onset_frame_id": onset, "observations": observations}


def query_lag(capture: Capture, anchor: int) -> dict:
    interval = range(anchor - LAG_SEARCH, anchor + LAG_SEARCH + 1)
    if any(capture.frame(frame_id) is None for frame_id in interval):
        return {"status": "unavailable"}
    hitch = capture.frame(anchor)
    if hitch.duration <= capture.coverage["frameBudgetNanoseconds"]:
        return {"status": "no-hitch"}
    matches = []
    for frame_id in interval:
        burst = capture.scopes_in(capture.frame(frame_id), "HitchWorldQuery")
        if len(burst) >= LAG_QUERIES:
            matches.append({"burst_frame_id": frame_id, "hitch_frame_id": anchor,
                            "lag_frames": frame_id - anchor,
                            "burst_rows": [scope.start.row for scope in burst],
                            "hitch_rows": [hitch.start.row, hitch.stop.row]})
    return {"status": "complete", "matches": matches}


def event_within_scope(event: Event, scope: Scope) -> bool:
    return (scope.start.thread == event.thread and scope.start.row < event.row < scope.stop.row
            and scope.start.time <= event.time <= scope.stop.time)


def query_worker(capture: Capture, anchor: int) -> dict:
    frame = capture.frame(anchor)
    if frame is None:
        return {"status": "unavailable"}
    required = capture.scopes_in(frame, "HitchRequiredJob")
    publish = capture.scopes_in(frame, "HitchPublishForFrame")
    waits = capture.scopes_in(frame, "JobSystem::Wait")
    if len(required) != 1 or len(publish) != 1 or len(waits) != 1:
        return {"status": "unavailable"}
    required, publish, wait = required[0], publish[0], waits[0]

    starts = {flow.flow: flow for flow in capture.flows if flow.phase == "s"}
    incoming = [flow for flow in capture.flows if flow.phase == "f"]
    dispatches = [(starts[flow.flow], flow) for flow in incoming if flow.flow in starts and event_within_scope(flow, required)]
    dependencies = [(starts[flow.flow], flow) for flow in incoming if flow.flow in starts
                    and event_within_scope(flow, publish) and event_within_scope(starts[flow.flow], required)]
    if len(dispatches) != 1 or len(dependencies) != 1 or publish.stop.time > wait.stop.time:
        return {"status": "unavailable"}
    dispatch, started = dispatches[0]
    signal, received = dependencies[0]
    independent = [scope for scope in capture.scopes.get("HitchIndependentJob", ())
                   if scope.start.time < frame.stop.time and scope.stop.time > frame.start.time]
    blockers = capture.scopes_in(frame, "HitchQueueBlocker")
    return {"status": "complete", "frame_id": anchor, "frame_rows": [frame.start.row, frame.stop.row],
            "frame_ns": frame.duration, "queue_ns": required.start.time - dispatch.time,
            "execution_ns": required.inclusive, "wait_ns": wait.inclusive,
            "required": describe_scope(required), "publish": describe_scope(publish), "wait": describe_scope(wait),
            "independent": [describe_scope(scope) for scope in independent],
            "worker_occupancy": [describe_scope(scope) for scope in blockers],
            "dispatch_flow": {"id": started.flow, "rows": [dispatch.row, started.row]},
            "dependency_flow": {"id": received.flow, "rows": [signal.row, received.row]}}


def query_short_worker(capture: Capture, anchor: int) -> dict:
    frame = capture.frame(anchor)
    if frame is None:
        return {"status": "unavailable"}
    names = ("HitchRequiredJob", "HitchPublishForFrame", "HitchIndependentJob", "HitchPublishIndependent",
             "JobSystem::Wait", "HitchWaitForFrame")
    scopes = {name: capture.scopes_in(frame, name) for name in names}
    if any(len(matches) != 1 for matches in scopes.values()):
        return {"status": "unavailable"}
    required, publish, independent, independent_publish, wait, frame_wait = (scopes[name][0] for name in names)
    if not (event_within_scope(wait.start, frame_wait) and event_within_scope(wait.stop, frame_wait)):
        return {"status": "unavailable"}

    starts = {event.flow: event for event in capture.flows if event.phase == "s" and event.name == "JobDispatch"}
    ends = [event for event in capture.flows if event.phase == "f" and event.name == "JobDispatch"]
    submits = capture.scopes_in(frame, "JobSystem::Submit")

    def trace_row(event: Event) -> dict:
        return {"row": event.row, "nanoseconds_from_frame_start": event.time - frame.start.time}

    def task_path(job: Scope, completion: Scope) -> dict:
        dispatch_ends = [event for event in ends if event_within_scope(event, job)]
        completion_ends = [event for event in ends if event_within_scope(event, completion)]
        if len(dispatch_ends) != 1 or len(completion_ends) != 1:
            return {"status": "unresolved"}
        dispatch, received = dispatch_ends[0], completion_ends[0]
        submitted, signalled = starts.get(dispatch.flow), starts.get(received.flow)
        path = {
            "dispatch_flow_id": dispatch.flow, "dispatch_end": trace_row(dispatch),
            "completion_flow_id": received.flow, "completion_end": trace_row(received),
            "job_start": trace_row(job.start), "job_end": trace_row(job.stop),
            "completion": trace_row(completion.stop),
        }
        if submitted is None or signalled is None:
            return {"status": "unresolved", **path,
                    "missing_start_flow_ids": [event.flow for event in (dispatch, received) if event.flow not in starts]}
        if not (any(event_within_scope(submitted, submit) for submit in submits)
                and event_within_scope(signalled, job)
                and submitted.time <= dispatch.time and signalled.time <= received.time):
            return {"status": "unresolved", **path}
        return {"status": "complete", **path, "dispatch_start": trace_row(submitted),
                "completion_start": trace_row(signalled)}

    tasks = {job.start.name: task_path(job, completion) for job, completion in
             ((required, publish), (independent, independent_publish))}
    has_dependency = (all(path["status"] == "complete" for path in tasks.values())
                      and wait.start.time <= publish.stop.time <= wait.stop.time)
    return {
        "status": "complete" if has_dependency else "unresolved",
        "frame": describe_frame(anchor, frame),
        "frame_bucket": {"candidate_tasks": list(tasks), "status": "ambiguous"},
        "wait": {"start": trace_row(wait.start), "end": trace_row(wait.stop)},
        "tasks": tasks,
        "waited_for": required.start.name if has_dependency else None,
    }


def validate_short_workers(captures: dict[str, Capture]) -> dict:
    start = perf_counter_ns()
    results = {name: query_short_worker(captures[name], ANCHOR) for name in SHORT_WORKER_CASES}
    analysis_time = perf_counter_ns() - start
    before, after, missing = results.values()
    required, independent = "HitchRequiredJob", "HitchIndependentJob"
    for result, should_be_before in ((before, True), (after, False)):
        require(result["status"] == "complete" and result["waited_for"] == required,
                "short worker wait did not resolve to the required flow")
        paths = result["tasks"]
        wait_ns = result["wait"]["start"]["nanoseconds_from_frame_start"]
        completion_ns = paths[independent]["completion"]["nanoseconds_from_frame_start"]
        require(completion_ns < wait_ns if should_be_before else wait_ns < completion_ns,
                "unrelated completion did not reverse across Wait entry")
        require(result["frame_bucket"]["candidate_tasks"] == [required, independent],
                "the two completions were not in the same frame")
        require(result["frame"]["duration_ns"] > BUDGET_NS, "short-worker frame was not over budget")
        require(all(0 <= path["completion"]["nanoseconds_from_frame_start"] <= result["frame"]["duration_ns"]
                    for path in paths.values()), "short completion fell outside frame 48")
    require(before["tasks"][required]["completion_flow_id"] == after["tasks"][required]["completion_flow_id"],
            "the required dependency identity changed between runs")
    require(missing["status"] == "unresolved" and missing["waited_for"] is None,
            "missing flow endpoint was attributed")
    missing_tasks = missing["tasks"]
    missing_required = missing_tasks[required]
    require(missing_required["completion_flow_id"] == before["tasks"][required]["completion_flow_id"]
            and missing_required["missing_start_flow_ids"] == [missing_required["completion_flow_id"]]
            and missing_tasks[independent]["status"] == "complete"
            and missing["frame_bucket"]["candidate_tasks"] == before["frame_bucket"]["candidate_tasks"],
            "the missing-endpoint trial did not preserve both tasks and exactly one known missing start")
    for case in SHORT_WORKER_CASES:
        capture = captures[case]
        require(capture.coverage["eventsDropped"] == capture.coverage["eventsEvicted"] == 0,
                f"{case}: fixture endpoint omission was confounded by recorder loss")
        flow_starts = {event.flow for event in capture.flows if event.name == "JobDispatch" and event.phase == "s"}
        flow_ends = {event.flow for event in capture.flows if event.name == "JobDispatch" and event.phase == "f"}
        expected_missing = {missing_required["completion_flow_id"]} if case == SHORT_WORKER_CASES[-1] else set()
        require(flow_starts <= flow_ends and flow_ends - flow_starts == expected_missing,
                f"{case}: unexpected unmatched worker flows")
    resolved = (before, after)
    return {
        "cases": results,
        "analysis_ns": analysis_time,
        "resolved_trials": sum(result["status"] == "complete" for result in resolved),
        "false_bucket_candidates_if_both_are_attributed": sum(
            task != required for result in resolved for task in result["frame_bucket"]["candidate_tasks"]
        ),
        "false_exact_dependencies": sum(result["waited_for"] not in (required, None) for result in results.values()),
        "missed_complete_flows": sum(
            path["status"] != "complete" for result in resolved for path in result["tasks"].values()
        ),
    }


def query_sequence(capture: Capture, anchor: int, worker: dict) -> dict:
    # The burst must end within 2 ms before Wait starts, and the same
    # dependency's Wait must end within 2 ms before the over-budget boundary.
    max_gap_ns = 2_000_000
    if worker["status"] != "complete":
        return {"status": "unavailable"}
    frame = capture.frame(anchor)
    burst = capture.scopes_in(frame, "HitchWorldQuery")
    if frame.duration <= capture.coverage["frameBudgetNanoseconds"] or len(burst) < LAG_QUERIES:
        return {"status": "no-match"}
    wait, = capture.scopes_in(frame, "JobSystem::Wait")
    last_query = max(burst, key=lambda scope: scope.stop.row)
    if not (0 <= wait.start.time - last_query.stop.time <= max_gap_ns and
            0 <= frame.stop.time - wait.stop.time <= max_gap_ns):
        return {"status": "no-match"}
    return {"status": "match", "frame_id": anchor, "burst_rows": [scope.start.row for scope in burst],
            "wait_rows": worker["wait"]["rows"], "frame_rows": worker["frame_rows"],
            "dependency_flow": worker["dependency_flow"]}


def run_case(executable: Path, output: Path, case: str, mode: str, repetition: int = 0) -> dict:
    name = case if mode == "export" and repetition == 0 else f"{case}-{mode}-{repetition}"
    trace = output / f"{name}.json"
    process = subprocess.run([str(executable), case, mode, str(trace)], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, timeout=45, check=False)
    (output / f"{name}.log").write_text(process.stdout, encoding="utf-8")
    require(process.returncode == 0, f"{name}: fixture exited {process.returncode}; see {name}.log")
    return read_run_log(case, process.stdout)


def read_run_log(case: str, output: str) -> dict:
    frames = [line.split()[1:] for line in output.splitlines() if line.startswith("HITCH_FRAME ")]
    frame_ids = [int(frame[0]) for frame in frames]
    frame_count = REPEAT_FRAMES if case in ("repeat", "repeat-control") else LAST_FRAME
    require(frame_ids == list(range(1, frame_count + 1)), f"{case}: frame IDs are incomplete")
    boundaries = [int(frame[1]) for frame in frames]
    queries = [int(frame[2]) for frame in frames]
    results = [line.split()[1:] for line in output.splitlines() if line.startswith("HITCH_RESULT ")]
    require(len(results) == 1 and len(results[0]) == 7, f"{case}: malformed result")
    tick, replay_hash, slab, recorded, evicted, dropped, export_time = map(int, results[0])
    require(tick == frame_count, f"{case}: wrong tick count")
    values = [b - a for a, b in zip(boundaries, boundaries[1:])]
    summary_lines = [line.split()[1:] for line in output.splitlines() if line.startswith("HITCH_SUMMARY ")]
    result = {"tick": tick, "world_hash": replay_hash, "reserved_bytes": slab, "events_recorded": recorded,
              "events_evicted": evicted, "events_dropped": dropped, "export_ns": export_time, "queries": queries,
              "all_frame_intervals": sample_profile(values), "boundaries_ns": boundaries}
    if summary_lines:
        require(len(summary_lines) == 1 and len(summary_lines[0]) == 6, f"{case}: malformed live summary")
        result["live_summary"] = dict(zip(
            ("observations", "dropped", "peak_frame_id", "peak_calls", "peak_queued_bytes", "analysis_ns"),
            map(int, summary_lines[0]),
        ))
    return result


def dump(path: Path, value: dict) -> None:
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def validate_cluster(captures: dict[str, Capture], runs: dict) -> dict:
    schedules = {"isolated": [ANCHOR], "cluster": [ANCHOR, ANCHOR + 1, ANCHOR + 2],
                 "cluster-incomplete": [ANCHOR, ANCHOR + 1, ANCHOR + 2]}
    first_comparable = {"isolated": 2, "cluster": 2, "cluster-incomplete": ANCHOR + 2}
    results = {}
    for case, spikes in schedules.items():
        capture = captures[case]
        complete = capture.complete_frames()
        frame_ids = list(range(first_comparable[case], LAST_FRAME + 1))
        require(capture.coverage["frameBudgetNanoseconds"] == CLUSTER_BUDGET_NS, f"{case}: wrong shared budget")
        require(capture.scopes == {}, f"{case}: live scope timestamps were mixed with the scripted clock")
        require(list(complete) == frame_ids, f"{case}: wrong set of complete intervals")
        expected = {frame: SCRIPTED_SPIKE_NS if frame in spikes else SCRIPTED_STEADY_NS for frame in frame_ids}
        observed = {frame: interval.duration for frame, interval in complete.items()}
        require(observed == expected, f"{case}: raw frame timestamps disagree with the schedule")
        above = over_budget(capture)
        require([row["frame_id"] for row in above] == [frame for frame in spikes if frame in complete],
                f"{case}: exact over-budget frames disagree with the schedule")
        require(runs[case]["world_hash"] == runs["control"]["world_hash"]
                and runs[case]["queries"] == runs["control"]["queries"], f"{case}: World workload differed")
        results[case] = {"raw_statistics": sample_profile(list(observed.values())),
                         "over_budget": above, "over_budget_count": len(above),
                         "unavailable_intervals": sorted(set(range(2, LAST_FRAME + 1)) - set(complete))}
    require(results["isolated"]["raw_statistics"] == results["cluster"]["raw_statistics"],
            "raw isolated and clustered summary distributions differ")
    require(captures["cluster-incomplete"].coverage["preTriggerCoverage"] == "unavailable",
            "partial cluster was reported as complete pre-trigger coverage")
    return {"timestamp_source": "scripted frame-marker-only Perfetto capture",
            "frame_budget_ns": CLUSTER_BUDGET_NS, "cases": results}


def validate(output: Path, runs: dict) -> dict:
    required_cases = ("control", "delay", "incomplete", "pressure", "burst", "cooccurring", "distractor-only",
                      *SHORT_WORKER_CASES)
    captures = {case: Capture.read(output / f"{case}.json") for case in CASES}
    for case in CASES:
        capture = captures[case]
        for frame_id, marker in capture.boundaries.items():
            require(marker.time == runs[case]["boundaries_ns"][frame_id - 1], f"{case}: boundary mismatch {frame_id}")
    control, delayed = captures["control"], captures["delay"]
    require(delayed.coverage["triggerFrameId"] == ANCHOR, "fixed delay did not trigger on frame 48")
    require(delayed.boundaries[ANCHOR].args.get("hitchTrigger") is True, "trace trigger marker is missing")
    for case in required_cases:
        require(runs[case]["world_hash"] == runs["control"]["world_hash"], f"{case}: World outcome changed")
    paired = compare(delayed, control, ANCHOR, ANCHOR, PRE_FRAMES, 2, "HitchFixedCall")
    anchor_row = paired["rows"][PRE_FRAMES]
    require(paired["complete_frames"] == PRE_FRAMES + 3 and anchor_row["delta_calls"] == 0,
            "matched fixed-delay windows have unequal coverage or call counts")
    for metric in ("delta_inclusive_ns", "delta_exclusive_ns"):
        require(DELAY_NS - 250_000 <= anchor_row[metric] <= DELAY_NS + 500_000, f"{metric} disagrees with injection")
    require(anchor_row["observed"]["events"][0]["site_id"] == anchor_row["control"]["events"][0]["site_id"],
            "matched scope sites differ")
    for key, capture in (("trace", delayed), ("control", control)):
        anchor = capture.frame(ANCHOR)
        marks = [event.row for event in capture.markers if event.name == "HitchComparisonAnchor"
                 and anchor.start.time <= event.time <= anchor.stop.time]
        require(len(marks) == 1, f"{key}: named anchor is missing or duplicated")
    incomplete = compare(captures["incomplete"], control, ANCHOR, ANCHOR, PRE_FRAMES, 2, "HitchFixedCall")
    require(captures["incomplete"].coverage["preTriggerCoverage"] == "unavailable" and
            0 < incomplete["complete_frames"] < paired["complete_frames"], "incomplete prefix was not excluded")
    pressure = captures["pressure"].coverage
    require(pressure["eventsEvicted"] > 0 and pressure["eventsDropped"] == 0 and
            pressure["preTriggerCoverage"] == "complete", "rolling capture did not retain the requested loaded window")
    require(runs["pressure"]["reserved_bytes"] == runs["incomplete"]["reserved_bytes"], "pressure slabs differ")

    dump(output / "matched.json", paired)
    dump(output / "matched-incomplete.json", incomplete)
    for case in ("burst", "repeat", "repeat-control", "cooccurring", "distractor-only", "control"):
        captured = captures[case]
        for frame_id, frame in captured.complete_frames().items():
            observed = len(captured.scopes_in(frame, "HitchWorldQuery"))
            expected = REPEAT_QUERIES if (case == "repeat" or case in ("burst", "cooccurring") and frame_id == ANCHOR) else 1
            require(observed == runs[case]["queries"][frame_id - 1] == expected,
                    f"{case}: wrong query count on frame {frame_id}")
    require(len(captures["repeat"].complete_frames()) == REPEAT_FRAMES - 1
            and len(captures["repeat-control"].complete_frames()) == REPEAT_FRAMES - 1,
            "repeat mode or its baseline lost measured frames")
    require(runs["repeat"]["world_hash"] == runs["repeat-control"]["world_hash"], "repeat changed the World outcome")
    repeated = [{"frame_id": frame_id, "observed_calls": runs["repeat"]["queries"][frame_id - 1],
                 "control_calls": runs["repeat-control"]["queries"][frame_id - 1]}
                for frame_id in captures["repeat"].complete_frames()]
    intervention = {name: describe_frame(ANCHOR, captures[name].frame(ANCHOR))
                    for name in ("cooccurring", "burst", "distractor-only", "control")}
    require(all(intervention[name]["duration_ns"] > BUDGET_NS for name in ("cooccurring", "burst")) and
            all(intervention[name]["duration_ns"] < BUDGET_NS for name in ("distractor-only", "control")),
            "interventions did not isolate the over-budget World workload")

    cluster = validate_cluster(captures, runs)
    short_workers = validate_short_workers(captures)

    paths = {name: compare_paths(captures[name]) for name in ("control", "frequent-path", "costlier-path")}
    require(all(not result["unavailable_frame_ids"] for result in paths.values()), "missing path markers")
    path_name = "HitchExpensivePath"
    control_path, frequent_path, costlier_path = (paths[name]["paths"][path_name]["scope"]
                                                 for name in ("control", "frequent-path", "costlier-path"))
    require(frequent_path["count"] > control_path["count"] == costlier_path["count"], "path frequency mismatch")
    require(costlier_path["median_ns"] > control_path["median_ns"] + 50_000 and
            abs(frequent_path["median_ns"] - control_path["median_ns"]) < 50_000,
            "controlled path scope cost changed unexpectedly")

    lag = {name: query_lag(captures[name], ANCHOR) for name in ("leading-burst", "following-burst", "incomplete")}
    for name, expected in (("leading-burst", -2), ("following-burst", 2)):
        require([match["lag_frames"] for match in lag[name].get("matches", [])] == [expected], f"{name}: wrong lag")
    require(lag["incomplete"]["status"] == "unavailable", "lag query accepted incomplete continuity")
    order = {name: query_order(captures[name], ANCHOR) for name in ("order-change", "order-reversal", "control", "incomplete")}
    require(order["order-change"]["onset_frame_id"] == ORDER_ONSET and
            order["order-reversal"]["onset_frame_id"] is None and order["control"]["onset_frame_id"] is None,
            "order change detection disagrees with the schedule")
    require(order["incomplete"]["status"] == "unavailable", "incomplete order was attributed")

    callers = {name: query_callers(captures[name]) for name in ("caller-control", "caller-shift", "caller-one")}
    old, shifted, single = callers.values()
    first, second = "HitchCallerFirst", "HitchCallerSecond"
    median_ns = "median_ns"
    require(old[first]["inclusive"][median_ns] > shifted[first]["inclusive"][median_ns] + 100_000 and
            shifted[second]["inclusive"][median_ns] > old[second]["inclusive"][median_ns] + 100_000 and
            old[first]["inclusive"]["count"] == shifted[first]["inclusive"]["count"] and
            old[second]["inclusive"]["count"] == shifted[second]["inclusive"]["count"] and second not in single,
            "same-site work was not attributed to its scheduled caller")
    for name in (first, second):
        require(old[name]["events"][0]["site_id"] == shifted[name]["events"][0]["site_id"], "caller site changed")
    control_cost = sum(old[name]["inclusive"][median_ns] for name in (first, second))
    shifted_cost = sum(shifted[name]["inclusive"][median_ns] for name in (first, second))
    require(abs(control_cost - shifted_cost) < 75_000, "moving the caller changed the median combined child cost")

    cohorts = query_cohorts(captures["cooccurring"], captures["distractor-only"])
    require([frame["frame_id"] for frame in cohorts["selected"]["frames"]] == [ANCHOR] and
            any(frame["busy_phase_rows"] for frame in cohorts["remaining"]["frames"]) and
            any(frame["frame_id"] == ANCHOR and frame["world_query_calls"] == 1
                for frame in cohorts["matched_phase"]["frames"]),
            "the matched phase baseline did not retain the harmless phase tag")

    action = {name: {"over_budget": over_budget(captures[name]),
                     "input_rows": [event.row for event in captures[name].markers if event.name == "HitchInputTurn"],
                     "distribution": runs[name]["all_frame_intervals"]}
              for name in ("action", "idle-action")}
    require(runs["action"]["world_hash"] == runs["idle-action"]["world_hash"] and
            [row["frame_id"] for row in action["action"]["over_budget"]] == [ANCHOR] and
            [row["frame_id"] for row in action["idle-action"]["over_budget"]] == [ANCHOR - 4],
            "action-aligned and idle injections did not replay with the same input")

    workers = {name: query_worker(captures[name], ANCHOR) for name in
               ("worker-delay", "worker-queue", "worker-undelayed", "worker-no-other", "worker-wrong-order", "worker-missing")}
    delayed_job, queued_job = workers["worker-delay"], workers["worker-queue"]
    require(all(workers[name]["status"] == "complete" for name in workers if name != "worker-missing"),
            "complete worker capture omitted a required flow")
    require(delayed_job["execution_ns"] >= DELAY_NS and delayed_job["queue_ns"] < BUDGET_NS and
            queued_job["execution_ns"] < BUDGET_NS and queued_job["queue_ns"] >= DELAY_NS,
            "worker flow did not distinguish queue delay from slow execution")
    require(delayed_job["independent"] and workers["worker-undelayed"]["frame_ns"] < BUDGET_NS and
            workers["worker-no-other"]["frame_ns"] > BUDGET_NS and workers["worker-missing"]["status"] == "unavailable",
            "worker intervention or incomplete coverage disagrees with the job graph")

    sequence = {name: query_sequence(captures[name], ANCHOR, workers[name]) for name in
                ("worker-delay", "worker-queue", "worker-undelayed", "worker-wrong-order", "worker-missing")}
    require([sequence[name]["status"] for name in sequence] ==
            ["match", "match", "no-match", "no-match", "unavailable"], "worker sequence witnesses disagree with schedules")

    missing_scope = {
        "absent": summarize_scopes(control, control.frame(ANCHOR), "HitchDistractor"),
        "outside_range": summarize_scopes(captures["distractor-only"],
                                          captures["distractor-only"].frame(ANCHOR - 1), "HitchDistractor"),
        "range_widened": summarize_scopes(captures["distractor-only"],
                                          captures["distractor-only"].frame(ANCHOR), "HitchDistractor"),
        "unavailable": incomplete["rows"][0]["status"],
    }
    require(missing_scope["absent"]["status"] == "absent" and missing_scope["outside_range"]["status"] == "outside-range"
            and missing_scope["range_widened"]["calls"] == 1 and missing_scope["unavailable"] == "unavailable",
            "empty scope results did not distinguish range from absence and lost evidence")
    return {"scheduled_cases_passed": True, "frame_budget_ns": BUDGET_NS, "anchor_frame": ANCHOR,
            "fixed_delay_ns": DELAY_NS,
            "cluster": {name: case["over_budget"] for name, case in cluster["cases"].items()},
            "cluster_raw_distributions": {name: case["raw_statistics"] for name, case in cluster["cases"].items()},
            "cluster_frame_budget_ns": cluster["frame_budget_ns"], "cluster_timestamp_source": cluster["timestamp_source"],
            "cluster_unavailable_intervals": {name: case["unavailable_intervals"] for name, case in cluster["cases"].items()},
            "short_workers": short_workers,
            "intervention": intervention, "repeated_work": repeated, "path_frequency_and_cost": paths, "lag": lag, "order": order,
            "action": action, "callers": callers, "cohorts": cohorts, "workers": workers, "worker_sequence": sequence, "empty_scope": missing_scope,
            "coverage": {name: capture.coverage for name, capture in captures.items()}}


def check_live_summary(executable: Path, output: Path, recorded: dict) -> dict:
    expected = Capture.read(output / "burst.json")
    selected = range(ANCHOR - PRE_FRAMES, ANCHOR + LIVE_SUMMARY_POST_FRAMES + 1)
    raw = {frame_id: len(expected.scopes_in(expected.frame(frame_id), "HitchWorldQuery"))
           for frame_id in selected}
    peak_frame = max(raw, key=raw.get)
    report = {"offline": {"complete_frames": len(raw), "peak_calls": raw[peak_frame], "peak_frame_id": peak_frame}}
    for mode in ("off", "record", "live", "slow-live"):
        observed = run_case(executable, output, "burst", mode)
        require(observed["world_hash"] == recorded["world_hash"], f"{mode}: summary changed World outcome")
        if mode in ("live", "slow-live"):
            capture = Capture.read(output / f"burst-{mode}-0.json")
            for key in ("eventsDropped", "eventsEvicted", "reservedBytes", "firstCompleteBoundaryFrameId",
                        "lastCompleteBoundaryFrameId"):
                require(capture.coverage[key] == expected.coverage[key], f"{mode}: summary changed raw {key}")
            summary = observed["live_summary"]
            require(summary["observations"] + summary["dropped"] == len(raw), f"{mode}: summary lost uncounted data")
            require(summary["peak_calls"] == raw[summary["peak_frame_id"]], f"{mode}: summary peak disagrees with raw")
            if mode == "slow-live":
                require(summary["dropped"] > 0, "deliberately stalled optional summary did not overflow")
            if summary["dropped"] == 0:
                require(summary["peak_frame_id"] == peak_frame, f"{mode}: complete summary selected the wrong peak")
            summary["coverage"] = "complete" if summary["dropped"] == 0 else "incomplete"
        report[mode] = observed
    return report


def report_observer_effect(runs: dict, modes: tuple[str, ...]) -> dict:
    report = {}
    for case, observations in runs.items():
        grouped = {mode: [sample for sample in observations if sample["mode"] == mode] for mode in modes}
        for sample in observations:
            require(sample["world_hash"] == observations[0]["world_hash"], f"{case}: recording changed the World")
        reference = grouped["off"]
        report[case] = {
            "samples": observations,
            "mode_summary": {
                mode: {
                    "frame_count_per_run": samples[0]["all_frame_intervals"]["count"],
                    "median_frame_p95_ns": median(sample["all_frame_intervals"]["p95_ns"] for sample in samples),
                    "largest_frame_interval_ns": max(sample["all_frame_intervals"]["max_ns"] for sample in samples),
                    "median_paired_p95_delta_ns": median(
                        sample["all_frame_intervals"]["p95_ns"] - off["all_frame_intervals"]["p95_ns"]
                        for sample, off in zip(samples, reference)
                    ),
                    "median_export_ns": median(sample["export_ns"] for sample in samples),
                } for mode, samples in grouped.items()
            },
        }
    return report


def check_scheduled(root: Path, runs: dict) -> dict:
    captures = {case: Capture.read(root / f"{case}.json") for case in (*CLUSTER_CASES, *SHORT_WORKER_CASES)}
    return {"cluster": validate_cluster(captures, runs), "short_workers": validate_short_workers(captures)}


def capture_identity(executable: Path, output: Path, build_id: str) -> dict:
    return {
        "schema": 1, "units": "ns", "build_id": build_id,
        "executable_sha256": hashlib.sha256(executable.read_bytes()).hexdigest(),
        "host": platform.platform(), "trace_reader": f"Python {platform.python_version()} Chrome JSON",
        "trace_sha256": {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
                         for path in sorted(output.glob("*.json")) if path.stem not in ("matched", "matched-incomplete")},
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    run = commands.add_parser("run", help="generate the captures and verify the scripted schedules")
    run.add_argument("--repetitions", type=int, default=5)
    focused = commands.add_parser("run-scheduled", help="record and verify only the cluster and short worker cases")
    for capture_command in (run, focused):
        capture_command.add_argument("executable", type=Path)
        capture_command.add_argument("output", type=Path)
        capture_command.add_argument("--build-id", required=True, help="commit and build profile, or installed SDK identity")
    offline = commands.add_parser("check-scheduled", help="verify the exact cluster and short worker cases offline")
    offline.add_argument("captures", type=Path)
    inspect = commands.add_parser("compare", help="recompute a trigger-aligned scope comparison from saved traces")
    inspect.add_argument("trace", type=Path)
    inspect.add_argument("control", type=Path)
    inspect.add_argument("--anchor", type=int, default=ANCHOR)
    inspect.add_argument("--control-anchor", type=int, default=ANCHOR)
    inspect.add_argument("--before", type=int, default=PRE_FRAMES)
    inspect.add_argument("--after", type=int, default=2)
    inspect.add_argument("--scope", default="HitchFixedCall")
    inspect.add_argument("--expect", type=Path, help="fail if the recomputed comparison differs from this report")
    args = parser.parse_args()
    try:
        if args.command == "compare":
            require(args.before >= 0 and args.after >= 0, "window sizes must be nonnegative")
            result = compare(Capture.read(args.trace), Capture.read(args.control),
                             args.anchor, args.control_anchor, args.before, args.after, args.scope)
            if args.expect is not None:
                require(result == json.loads(args.expect.read_text(encoding="utf-8")), "saved summary is stale")
            print(json.dumps(result, indent=2))
        elif args.command == "check-scheduled":
            root = args.captures
            runs = {case: read_run_log(case, (root / f"{case}.log").read_text(encoding="utf-8"))
                    for case in ("control", *CLUSTER_CASES)}
            print(json.dumps(check_scheduled(root, runs), indent=2))
        elif args.command == "run-scheduled":
            args.output.mkdir(parents=True)
            executable = args.executable.resolve()
            runs = {case: run_case(executable, args.output, case, "export")
                    for case in ("control", *CLUSTER_CASES, *SHORT_WORKER_CASES)}
            report = check_scheduled(args.output, runs)
            report.update(capture_identity(executable, args.output, args.build_id))
            dump(args.output / "report.json", report)
            print(args.output / "report.json")
        else:
            require(1 <= args.repetitions <= 25, "repetitions must be between 1 and 25")
            args.output.mkdir(parents=True)
            executable = args.executable.resolve()
            runs = {case: run_case(executable, args.output, case, "export") for case in CASES}
            observer_runs = {"control": [], "worker-delay": []}
            modes = ("off", "record", "export")
            for repetition in range(1, args.repetitions + 1):
                for case, observations in observer_runs.items():
                    for offset in range(len(modes)):
                        mode = modes[(repetition + offset) % len(modes)]
                        observed = run_case(executable, args.output, case, mode, repetition)
                        observations.append({"mode": mode, "repetition": repetition, **observed})
            report = {}
            errors = []
            try:
                report.update(validate(args.output, runs))
            except (KeyError, ValueError) as error:
                errors.append(str(error))
            try:
                report["live_analysis"] = check_live_summary(executable, args.output, runs["burst"])
            except (KeyError, ValueError) as error:
                errors.append(str(error))
            report.update(capture_identity(executable, args.output, args.build_id))
            report.update({"runs": runs, "observer_effect": report_observer_effect(observer_runs, modes),
                           "validation_errors": errors})
            dump(args.output / "report.json", report)
            print(args.output / "report.json")
            require(not errors, " | ".join(errors))
    except (KeyError, OSError, ValueError, subprocess.SubprocessError) as error:
        parser.exit(1, f"hitch profiling: {error}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
