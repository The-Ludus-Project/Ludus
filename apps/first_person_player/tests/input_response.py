"""Reduce the native player's bounded frames. Times are monotonic nanoseconds throughout."""
import argparse
import json
import math
from pathlib import Path
from statistics import median

from input_fixture import digest

MS = 1_000_000
HOLD = 200 * MS
NARROW = .025
WIDE = .05
NOISE = 2
FOLLOW_UP = 100 * MS
DELIVERY_TOLERANCE = 25 * MS
CHECKPOINTS = ("turn", "doorway", "stop")


def distribution(values):
    samples = sorted(values)
    return dict(count=len(samples), samples_ns=samples, median_ns=median(samples) if samples else None,
                p95_ns=samples[math.ceil(.95 * len(samples)) - 1] if samples else None)


def steering(rows, start, tolerance):
    """The target is yaw zero. Keep the sign of the furthest excursion past it."""
    first = entered = settled = None
    previous = reversals = 0
    overshoot = 0.
    direction = -1 if rows and rows[0]["yaw"] > 0 else 1
    for row in rows:
        yaw, now, delta = row["yaw"], row["pose_ns"], row["delivered_dx"]
        if abs(delta) > NOISE:
            sign = 1 if delta > 0 else -1
            reversals += int(previous == -sign)
            previous = sign
        if yaw * direction > overshoot * direction:
            overshoot = yaw
        if abs(yaw) <= tolerance:
            if first is None:
                first = now
            if entered is None:
                entered = now
            if now - entered >= HOLD:
                settled = now
                break
        else:
            entered = None
    return dict(first_entry_ns=None if first is None else first - start,
                acquisition_ns=None if settled is None else settled - start,
                settling_ns=None if settled is None else settled - first,
                signed_overshoot_rad=overshoot, reversals=reversals,
                status="settled" if settled is not None else "never settled")


def route(rows, start, rate):
    """Assign a crossing sample only to the segment that it completes."""
    segments = {name: dict(elapsed_ns=None, contacts=0, overshoot_m=0., status="missed")
                for name in CHECKPOINTS}
    index = 0
    previous = None
    touching = False
    entered = None
    begin = start
    approach = []
    for row in rows:
        segment = segments[CHECKPOINTS[index]]
        segment["status"] = "incomplete"
        x, z, now = row["x"], row["z"], row["pose_ns"]
        if index <= 1:
            approach.append(row)
        # In this level fixture only the jambs can constrain horizontal motion.
        contact = (previous is not None and abs(z + 2) <= .26 and
                   math.hypot(x - previous["x"] - row["vx"] / rate,
                              z - previous["z"] - row["vz"] / rate) > .001)
        segment["contacts"] += int(contact and not touching)
        touching, previous = contact, row
        if index == 2:
            segment["overshoot_m"] = max(segment["overshoot_m"], -z - 4)
            if abs(z + 4) <= .1 and abs(x) <= 1 and row["vx"] == row["vz"] == 0:
                if entered is None:
                    entered = now
            else:
                entered = None
            complete = entered is not None and now - entered >= HOLD
        else:
            plane, bound = ((.5, 1), (2.5, .7))[index]
            if -z < plane:
                continue
            if abs(x) > bound:
                segment["status"] = "missed"
                break
            segment["overshoot_m"] = -z - plane
            complete = True
        if complete:
            segment.update(status="complete", elapsed_ns=now - begin, end_frame=row["frame"])
            index += 1
            begin = now
            if index == len(CHECKPOINTS):
                break
    return dict(segments=segments, completion_ns=begin - start if index == len(CHECKPOINTS) else None,
                steering=steering(approach, start, WIDE))


def summarize(trace):
    frames = trace["frames"]
    delay = trace["delay_ticks"]
    start = trace["start_ns"]
    if not frames or not start or trace["rate"] != 60 or not 0 <= delay <= 30:
        raise ValueError("Missing start, empty trace or unsupported timing settings")
    previous = 0
    response = None
    active = []
    events = []
    fields = {"tick", "frame", "input", "intended_ns", "received_ns", "consumed_ns", "pose_ns",
              "present_return_ns", "dx", "dy", "yaw", "pitch", "x", "z", "vx", "vz", "forward", "right"}
    # Retain compatibility with traces recorded before the pacer was instrumented.
    has_pacing = any("target_ns" in row or "wake_ns" in row for row in frames)
    if has_pacing:
        fields.update(("target_ns", "wake_ns"))
    for i, row in enumerate(frames, 1):
        if (not fields.issubset(row) or row["tick"] != i or row["frame"] != i or row["input"] != max(0, i - delay)
                or not previous <= row["received_ns"] <= row["consumed_ns"] <= row["pose_ns"] <= row["present_return_ns"]
                or not all(math.isfinite(row[key]) for key in ("dx", "dy", "yaw", "pitch", "x", "z", "vx", "vz"))):
            raise ValueError(f"Missing or invalid input, pose or presentation at frame {i}")
        if has_pacing and not (row["target_ns"] <= row["wake_ns"] <= row["received_ns"]
                               and previous <= row["wake_ns"]):
            raise ValueError(f"Invalid pacing timestamps at frame {i}")
        previous = row["present_return_ns"]
        source = frames[row["input"] - 1] if row["input"] else None
        if row["received_ns"] < start:
            continue
        active.append(dict(row, delivered_dx=source["dx"] if source else 0))
        if source is None:
            continue
        if source["intended_ns"]:
            events.append(dict(input=row["input"], intended_ns=source["intended_ns"],
                               delivered_ns=source["received_ns"], dx=source["dx"], tick=i,
                               lateness_ns=source["received_ns"] - source["intended_ns"],
                               pose_ns=row["pose_ns"], yaw=row["yaw"]))
        if i == trace["marker_frame"]:
            response = dict(input=row["input"], tick=row["tick"], frame=i, received_ns=source["received_ns"],
                            consumed_ns=row["consumed_ns"], pose_ns=row["pose_ns"],
                            present_return_ns=previous, queue_ns=row["consumed_ns"] - source["received_ns"],
                            app_ns=previous - source["received_ns"])
    intervals = [b["present_return_ns"] - a["present_return_ns"] for a, b in zip(active, active[1:])]
    first_input = next((r["received_ns"] for r in active if r["dx"] or r["dy"] or r["forward"] or r["right"]), None)
    missing = []
    if not response or not first_input:
        missing.append("no response")
    elif response["received_ns"] != first_input:
        missing.append("first sample did not change pose")
    pending = [r["frame"] for r in frames[len(frames) - delay:] if r["dx"] or r["dy"] or r["forward"] or r["right"]]
    if pending:
        missing.append("unconsumed input")
    result = dict(response=response, cadence=distribution(intervals), missing=missing, pending=pending,
                  display_ns=None, events=events)
    if has_pacing:
        result["timing"] = {
            name: distribution([r[end] - r[begin] for r in active])
            for name, begin, end in (("lateness", "target_ns", "wake_ns"),
                                     ("wake_to_receipt", "wake_ns", "received_ns"),
                                     ("pose_to_return", "pose_ns", "present_return_ns"))
        }
    if trace["mode"] in ("walk", "script"):
        expected = [(250 * MS, 100), (450 * MS, 100), (650 * MS, 0)]
        if [(e["intended_ns"] - start, e["dx"]) for e in events] != expected:
            missing.append("incomplete turn or release")
        elif any(not 0 <= e["lateness_ns"] <= DELIVERY_TOLERANCE for e in events):
            missing.append("late delivery")
        elif (not response or response["tick"] != events[0]["tick"]
              or any(abs(event["yaw"] - target) > 1e-5 for event, target in zip(events, (.25, 0, 0)))):
            missing.append("unexpected scripted pose")
        if trace["mode"] == "walk":
            # 30 warm-up ticks, 60 stationary ticks and 60 forward ticks at 4 m/s.
            # Check both motion onset and release, including delayed history.
            for row in frames:
                steps = min(60, max(0, row["input"] - 90))
                if (abs(row["z"] + steps / 15) > 1e-4 or abs(row["x"]) > 1e-4
                        or row["forward"] != int(90 < row["frame"] <= 150)):
                    missing.append("unexpected scripted movement")
                    break
    if trace["mode"] in ("walk", "route", "agent-route"):
        result.update(route(active, first_input or start, trace["rate"]))
    else:
        for label, tolerance in (("narrow", NARROW), ("wide", WIDE)):
            result[label] = steering(active, first_input or start, tolerance)
    return result


def read_run(directory):
    identity = json.loads((directory / "identity.json").read_text())
    if (digest(directory / "frames.json") != identity["trace_sha256"]
            or digest(directory / "doorway.luplay") != identity["world_sha256"]):
        raise ValueError("Trace or World does not match its recorded identity")
    trace = json.loads((directory / "frames.json").read_text())
    summary = summarize(trace)
    for key in ("mode", "width", "height", "rate", "location", "delay_ticks"):
        identity[key] = trace[key]
    summary["identity"] = identity
    return summary


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    print(json.dumps(read_run(parser.parse_args().directory), indent=2))
