"""Resolve captured GPU scope identities against exact cooked render-graph plans."""

import argparse
import csv
import json
from pathlib import Path
import re

SHA256 = re.compile(r"[a-f0-9]{64}")


def read_plan(path):
    document = json.loads(path.read_text(encoding="utf-8"))
    revision = document["runtime_sha256"]
    if not SHA256.fullmatch(revision):
        raise ValueError(f"{path}: invalid runtime SHA-256")
    entries = document.get("gpu_scopes")
    if entries is None:
        return revision, None
    scopes = {}
    for entry in entries:
        identity = entry["scope_identity"]
        operations = entry["operations"]
        if (type(identity) is not int or identity < 1 or identity in scopes
                or not isinstance(operations, list) or not operations
                or not all(isinstance(operation, str) and "/" in operation for operation in operations)
                or len(set(operations)) != len(operations)):
            raise ValueError(f"{path}: invalid or duplicate GPU scope mapping")
        scopes[identity] = operations
    return revision, scopes


class EditorFrames(dict):
    """Keep physical groups per submission. A recook is not required to change the execution mode."""

    def __init__(self):
        super().__init__()
        self.groups = {}

    def resolve(self, key, plan):
        groups = self.groups.get(key, [])
        if plan is None or not groups:
            return plan
        resolved = dict(plan)
        for group in groups:
            if (not isinstance(group, list) or len(group) < 2
                    or any(type(identity) is not int or identity < 1 for identity in group)
                    or group != list(range(group[0], group[0] + len(group)))
                    or any(len(resolved.get(identity, ())) != 1 for identity in group)):
                raise ValueError(f"Invalid physical group for frame {key}")
            resolved[group[0]] = [resolved.pop(identity)[0] for identity in group]
        return resolved


def read_editor_trace(path):
    trace = json.loads(path.read_text(encoding="utf-8"))
    frames = EditorFrames()
    for row in trace.get("ludusGpuGraphFrames", []):
        key = row["deviceSession"], row["frameId"]
        revision = row["runtime_sha256"]
        if not SHA256.fullmatch(revision) or (key in frames and frames[key] != revision):
            raise ValueError(f"{path}: invalid or conflicting cooked plan SHA-256 for frame {key}")
        groups = row.get("mergedScopes", [])
        if not isinstance(groups, list) or (key in frames and frames.groups[key] != groups):
            raise ValueError(f"{path}: invalid or conflicting physical groups for frame {key}")
        frames.groups[key] = groups
        frames[key] = revision
    samples = []
    events = trace["traceEvents"]
    for index, event in enumerate(events):
        if event.get("name") == "GPU sample identity" and event.get("pid") == 2 and event.get("ph") == "i":
            identity = event["args"]
            key = identity["deviceSession"], identity["frameId"]
            frames.setdefault(key, None)
            scope = identity["scopeIdentity"]
            if scope:
                # The duration can precede up to three raster statistics for the same physical pass.
                kind = "NativeRT" if identity.get("isRayTracing") else "Compute" if identity.get("isCompute") else "Raster"
                prefix = f"GPU/Pass/{identity['passName']} [{scope}:{identity['scopePassIndex']}:{kind}]/"
                duration = None
                for counter in reversed(events[max(0, index - 4):index]):
                    if (counter.get("ph") != "C" or counter.get("pid") != event["pid"]
                            or counter.get("tid") != event["tid"] or counter.get("ts") != event["ts"]
                            or not counter.get("name", "").startswith(prefix)):
                        break
                    if counter["name"] == prefix + "DurationNanoseconds":
                        duration = counter["args"]["value"]
                        break
                samples.append((key, scope, identity["scopePassIndex"], identity["logicalPassCount"],
                                identity["passName"], duration))
    # The Editor export omits passes without an available duration and reports drops only per recording.
    return frames, samples, None, {}


def read_sdk_timing(path):
    revision = None
    frame_ids = set()
    samples = []
    dropped = {}
    preparation_nanoseconds = None
    with path.open(newline="", encoding="utf-8") as capture:
        for row in csv.reader(capture):
            if not row:
                continue
            if row[0] == "plan_sha256":
                if revision is not None or not SHA256.fullmatch(row[1]):
                    raise ValueError(f"{path}: expected one valid cooked plan SHA-256")
                revision = row[1]
            elif row[0] == "frame":
                # frame,<index>,<frame GPU ns>,<CPU ns>,<physical passes dropped for query capacity>
                frame_ids.add(int(row[1]))
                if len(row) > 4 and row[4]:
                    dropped[int(row[1])] = int(row[4])
            elif row[0] == "scope":
                _, frame, scope, index, count, name, duration = row
                key = (None, int(frame))
                frame_ids.add(key[1])
                samples.append((key, int(scope), int(index), int(count), name,
                                int(duration) if duration else None))
            elif row[0] == "prepare_ns":
                preparation_nanoseconds = int(row[1])
    frames = {(None, frame): revision for frame in sorted(frame_ids)}
    return frames, samples, preparation_nanoseconds, {(None, frame): count for frame, count in dropped.items()}


def short(revision):
    return revision[:12] if revision else "unknown"


def describe_frame(frame, plan, operation):
    """Explain a frame's status from its captured plan identity."""
    revision = frame["runtime_sha256"]
    if plan is None:
        return f"no sidecar was supplied for captured runtime {short(revision)}"
    if frame["status"] == "operation_not_in_plan":
        return f"captured plan {short(revision)} maps no GPU scope to {operation}"
    if frame["status"] == "matched":
        return f"captured plan {short(revision)} resolves at least one measured scope"
    return f"captured plan {short(revision)} resolves, but the frame has no measured scope"


def build_report(capture, frames, samples, preparation_nanoseconds, dropped_passes, plans, first, last, operation):
    """Resolve samples through each frame's captured plan.

    Every row states pass membership and duration separately. Membership comes only from the plan whose
    runtime SHA-256 the frame recorded; duration comes only from the captured sample. A planned scope
    without a sample in a frame keeps its members and receives no duration.
    """
    frame_rows = {
        key: {"device_session": key[0], "frame": key[1], "runtime_sha256": revision,
              "dropped_passes": dropped_passes.get(key),
              "status": "plan_unavailable" if revision not in plans else "timing_unavailable"}
        for key, revision in frames.items() if first <= key[1] <= last
    }
    frame_plans = {key: frames.resolve(key, plans.get(frame["runtime_sha256"])) if isinstance(frames, EditorFrames)
                   else plans.get(frame["runtime_sha256"]) for key, frame in frame_rows.items()}
    scopes = []
    seen = set()
    sampled_scopes = set()
    for key, scope, index, count, name, duration in samples:
        if key not in frame_rows:
            continue
        sample_key = (key, scope, index)
        if sample_key in seen:
            raise ValueError(f"Duplicate physical scope sample {sample_key}")
        seen.add(sample_key)
        sampled_scopes.add((key, scope))
        frame = frame_rows[key]
        revision = frame["runtime_sha256"]
        plan = frame_plans[key]
        declared_members = plan.get(scope, []) if plan is not None else []
        if operation is not None and operation not in declared_members:
            continue
        members = declared_members if len(declared_members) == count and declared_members[:1] == [name] else []
        if plan is None:
            status = "plan_unavailable"
            membership = "unresolved"
            membership_reason = f"no sidecar was supplied for captured runtime {short(revision)}"
        elif not members:
            status = "scope_unmapped"
            membership = "unresolved"
            if not declared_members:
                membership_reason = f"captured plan {short(revision)} has no GPU scope {scope}"
            else:
                membership_reason = (f"captured plan {short(revision)} maps scope {scope} to "
                                     f"{len(declared_members)} operations starting {declared_members[0]}, but the "
                                     f"sample reports {count} starting {name}")
        else:
            status = None
            membership = "resolved"
            membership_reason = f"captured plan {short(revision)} maps scope {scope} to {len(members)} operations"
        if duration is None:
            duration_status = "not_observed"
            duration_reason = "the captured sample has no available duration"
            if status is None:
                status = "timing_unavailable"
        else:
            duration_status = "group_wide" if count > 1 else "measured"
            duration_reason = (f"one physical sample covers {count} logical operations" if count > 1
                               else "one physical sample covers this operation")
            if frame["dropped_passes"]:
                # The query buffer drops whole physical passes, so the scope's other passes may be missing.
                duration_reason += (f"; the frame dropped {frame['dropped_passes']} physical passes for query "
                                    "capacity, so other passes of this scope may be missing")
            if status is None:
                status = "group_only" if count > 1 else "measured"
        if status in ("measured", "group_only"):
            frame["status"] = "matched"
        scopes.append({"device_session": key[0], "frame": key[1], "runtime_sha256": revision,
                       "scope_identity": scope, "scope_pass_index": index, "scope_name": name,
                       "logical_pass_count": count, "operations": members,
                       "gpu_duration_nanoseconds": duration, "status": status,
                       "membership": membership, "membership_reason": membership_reason,
                       "duration": duration_status, "duration_reason": duration_reason})

    # A planned scope with no captured sample is a known member set without a measurement.
    for key, frame in frame_rows.items():
        revision = frame["runtime_sha256"]
        plan = frame_plans[key]
        if plan is None:
            continue
        for scope, members in sorted(plan.items()):
            if (key, scope) in sampled_scopes or (operation is not None and operation not in members):
                continue
            dropped = frame["dropped_passes"]
            if dropped is None:
                duration_reason = "the capture recorded no sample for this planned scope in the frame"
            else:
                duration_reason = (f"the capture recorded no sample for this planned scope in the frame; "
                                   f"it dropped {dropped} physical passes for query capacity")
            scopes.append({"device_session": key[0], "frame": key[1], "runtime_sha256": revision,
                           "scope_identity": scope, "scope_pass_index": None, "scope_name": None,
                           "logical_pass_count": len(members), "operations": members,
                           "gpu_duration_nanoseconds": None, "status": "timing_unavailable",
                           "membership": "resolved",
                           "membership_reason": (f"captured plan {short(revision)} maps scope {scope} to "
                                                 f"{len(members)} operations"),
                           "duration": "not_observed", "duration_reason": duration_reason})

    if operation is not None:
        for key, frame in frame_rows.items():
            plan = frame_plans[key]
            if plan is not None and not any(operation in members for members in plan.values()):
                frame["status"] = "operation_not_in_plan"
    for key, frame in frame_rows.items():
        frame["reason"] = describe_frame(frame, frame_plans[key], operation)
    scopes.sort(key=lambda row: (row["frame"], row["device_session"] or 0, row["scope_identity"],
                                 -1 if row["scope_pass_index"] is None else row["scope_pass_index"]))

    return {"capture": str(capture), "first_frame": first, "last_frame": last, "operation": operation,
            "plans": sorted(plans), "gpu_duration_unit": "nanoseconds",
            "cpu_preparation_nanoseconds": preparation_nanoseconds,
            "frames": list(frame_rows.values()), "scopes": scopes}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sources = parser.add_mutually_exclusive_group(required=True)
    sources.add_argument("--editor-trace", type=Path, help="Raw Editor Perfetto JSON export")
    sources.add_argument("--sdk-timing", type=Path, help="Installed SDK skylight timing CSV")
    parser.add_argument("--plan", action="append", default=[], type=Path, help="Saved .lurgrt.resources.json sidecar")
    parser.add_argument("--first-frame", required=True, type=int)
    parser.add_argument("--last-frame", required=True, type=int)
    parser.add_argument("--operation", help="Qualified authored operation ID for the reverse lookup")
    options = parser.parse_args()
    if not 0 <= options.first_frame <= options.last_frame:
        parser.error("expected a nonnegative inclusive frame range")
    try:
        plans = {}
        for path in options.plan:
            revision, scopes = read_plan(path)
            if scopes is None:
                continue
            if revision in plans and scopes != plans[revision]:
                raise ValueError(f"{path}: conflicting mappings for runtime {revision}")
            plans[revision] = scopes
        capture = options.editor_trace or options.sdk_timing
        reader = read_editor_trace if options.editor_trace else read_sdk_timing
        frames, samples, preparation, dropped = reader(capture)
        report = build_report(capture, frames, samples, preparation, dropped, plans,
                              options.first_frame, options.last_frame, options.operation)
    except (OSError, KeyError, IndexError, TypeError, ValueError) as error:
        parser.error(str(error))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
