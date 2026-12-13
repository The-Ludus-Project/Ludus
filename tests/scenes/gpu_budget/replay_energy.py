"""Audit first-room raw counters and presentation events before comparing matched replays."""
import argparse
import csv
import gzip
import hashlib
import json
from pathlib import Path

from analyze import FRAMES, SEGMENTS, percentile
from capture_energy import ACTIVE, HOLD, STOP
from energy import HZ, SECOND, report, require


def marker(event):
    return f"tick {event[2]} state {event[3]:016x}"


def interval(readings, uncertainty):
    require(len(readings) == 2, "Missing counter endpoint")
    for start, end, amount in readings:
        require(0 <= end - start <= 2 * uncertainty and amount >= 0, "Counter read exceeds uncertainty")
    require(readings[0][1] < readings[1][0] and readings[0][2] < readings[1][2], "Counter did not advance")
    return dict(range_ns=[(a + b) // 2 for a, b, _ in readings],
                counter_j=[amount / SECOND for _, _, amount in readings])


def check_trace(events, endpoint):
    require(len(events) == HOLD * len(SEGMENTS), "Incomplete trace")
    previous = 0
    for expected, (timestamp, presented, tick, state) in enumerate(events, 1):
        require(timestamp > previous and presented == tick == expected and state, "Lost event or invalid checkpoint")
        previous = timestamp
    require(marker(events[-1]) == endpoint, "Replay ended at a different state")


def read_window(name, raw, index, timings, uncertainty):
    readings = raw["readings"][name]
    window = interval(readings, uncertainty)
    start, end = window["range_ns"]
    events = raw["events"]
    base = index * HOLD
    first = sum(e[0] < start for e in events)
    last = sum(e[0] < end for e in events)
    if name == "stationary":
        require(first == STOP and last < 22 * HZ, "Unmatched stationary stop")
    else:
        require((first - base, last - base) == ACTIVE, "Meter missed the fixed gameplay checkpoints")
    hold = events[base + HOLD - FRAMES:base + HOLD]
    return dict(**window, markers=[marker(events[first - 1]), marker(events[last - 1])],
                ticks=last - first, coverage_ns=[hold[0][0], hold[-1][0]], lost_events=0,
                events=[[e[0], t] for e, t in zip(hold, timings)], quality=True,
                screenshot=f"run-{SEGMENTS[index]}.png", resumed=True)


def check_foreground(observations, bounds):
    # NSWorkspace is sampled every 100 ms. Allow one missed poll and
    # require bracketing observations on both sides of the stop.
    start, end = bounds
    before = [i for i, (time, _) in enumerate(observations) if time <= start]
    after = [i for i, (time, _) in enumerate(observations) if time >= end]
    require(before and after and before[-1] < after[0], "Missing foreground coverage")
    samples = observations[before[-1]:after[0] + 1]
    require(all(active for _, active in samples), "Game was outside the foreground")
    require(all(0 < b[0] - a[0] <= SECOND // 4 for a, b in zip(samples, samples[1:])),
            "Gap in foreground observations")


def read_capture(directory, config, mode):
    plan = config["plan"]
    with gzip.open(directory / "capture.json.gz", "rt") as stream:
        raw = json.load(stream)
    require(raw["mode"] == mode and raw["adapter"] == plan["device"] and
            raw["package"] == plan["standalone_sha256"], "Unmatched adapter, package or run mode")
    require(raw["setting"] == directory.name.split("-")[1], "Setting differs from the trial order")
    expected = config["conditions"]
    conditions = directory.with_suffix(".conditions").read_text().splitlines()
    require(expected and conditions[1:len(expected) + 1] == conditions[len(expected) + 2:] == expected,
            "Unmatched display, thermal or power observations")
    return raw


def load_run(directory, config, mode, *, stationary_only=False):
    plan = config["plan"]
    raw = read_capture(directory, config, mode)
    with gzip.open(directory / "run.csv.gz", "rt") as stream:
        rows = list(csv.DictReader(stream))
    require(len(rows) == FRAMES * len(SEGMENTS), "Missing timing rows")
    if mode == "replay":
        check_trace(raw["events"], plan["endpoint"])
    windows = {}
    summaries = {}
    for index, segment in enumerate(SEGMENTS):
        image = directory / f"run-{segment}.png"
        require(hashlib.sha256(image.read_bytes()).hexdigest() == config["images"][raw["setting"]][segment],
                f"Recheck {segment} image against the accepted control")
        hold = rows[index * FRAMES:(index + 1) * FRAMES]
        timings = []
        for frame, row in enumerate(hold):
            require(row["segment"] == segment and int(row["frame"]) == frame, "Timing rows out of order")
            if (row["timing_state"], row["arm_status"], row["query_status"]) == ("3", "0", "0"):
                timings.append(int(row["gpu_ns"]))
        if mode == "control":
            require(not timings, "Control must have GPU timing disabled")
            continue
        require(len(timings) == FRAMES, f"{segment} has {len(timings)}/{FRAMES} GPU samples")
        summaries[segment] = dict(available=len(timings), frames=FRAMES, gpu_ms=dict(p95=percentile(timings, .95) / 1e6))
        for name in ([segment, "stationary"] if index == 0 else [segment]):
            if name in plan["windows"] and (not stationary_only or name == "stationary"):
                windows[name] = read_window(name, raw, index, timings, plan["uncertainty_ns"])
    if stationary_only:
        log = config.get("foreground", {}).get(directory.name)
        require(log, "No foreground observations")
        records = (directory.parent / log).read_text().splitlines()
        observations = [(int(t), value == "true") for t, value in (line.split() for line in records)]
        check_foreground(observations, windows["stationary"]["range_ns"])
    return dict(windows=windows, setting=raw["setting"], complete=True, package=raw["package"],
                conditions=plan["conditions"], replay=plan["replay"], gpu_budget=dict(segments=summaries))


def assemble(root, *, stationary_only=False):
    config = json.loads((root / "trial.json").read_text())
    plan = config["plan"]
    if not stationary_only:
        plan["windows"].pop("stationary", None)
    controls = {load_run(root / name, config, "control")["setting"] for name in config["controls"]}
    require(controls == {"full", "half"}, "Check both matched pacing controls")
    blocks = []
    seen = set()
    order = config["order"] + (config.get("stop_only", []) if stationary_only else [])
    for block in order:
        runs = []
        for name in block:
            require(name not in seen, "Repeated run in block order")
            seen.add(name)
            try:
                runs.append(load_run(root / name, config, "replay", stationary_only=stationary_only))
            except (OSError, KeyError, ValueError, IndexError, TypeError) as error:
                runs.append(dict(setting=name.split("-")[1], excluded=str(error)))
        blocks.append(runs)
    require(config["idle_run"] in seen, "Use an idle reading from this trial")
    reference = read_capture(root / config["idle_run"], config, "replay")
    require(reference["idle"][-1][1] < reference["events"][0][0], "Idle overlaps the game")
    idle = interval(reference["idle"], plan["uncertainty_ns"])
    return dict(plan=plan, blocks=blocks, idle=dict(**idle, conditions=plan["conditions"], game_closed=True))


def render_trial(root):
    """Preserve the meter observations even where the pair cannot support a ratio."""
    data = assemble(root)
    config = json.loads((root / "trial.json").read_text())
    lines = [report(data)]
    if "stationary" in config["plan"]["windows"]:
        # Each trial needs the same complete replay, images and timing
        # qualification. Check its meter brackets independently.
        stop = report(assemble(root, stationary_only=True), stationary_only=True)
        lines.extend(["", stop])
        if config.get("stop_only"):
            first = len(config["order"]) + 1
            lines.append(f"Blocks from {first} onward measure stationary play only. They never enter the active comparison.")
    lines.extend(["", "Diagnostics including excluded runs. No presentation inference from return gaps.",
                  "Run | Return Hz | Gap p95 / p99 ms | Completed GPU samples and observed p95 ms per hold",
                  "--- | --- | --- | ---"])
    meters = ["Run | Window | Counter delta J | Elapsed s | Mean W | Longest read ms", "--- | --- | --- | --- | --- | ---"]
    order = config["order"] + config.get("stop_only", [])
    for name in config["controls"] + [run for block in order for run in block]:
        try:
            with gzip.open(root / name / "capture.json.gz", "rt") as stream:
                raw = json.load(stream)
            with gzip.open(root / name / "run.csv.gz", "rt") as stream:
                rows = list(csv.DictReader(stream))
        except OSError:
            lines.append(f"{name} | missing | — | —")
            continue
        gaps = [int(row["present_return_ns"]) for row in rows]
        holds = []
        for segment in SEGMENTS:
            samples = [int(row["gpu_ns"]) for row in rows if row["segment"] == segment and row["gpu_ns"]]
            if samples:
                holds.append(f"{segment} {len(samples)}/{FRAMES} at {percentile(samples, .95) / 1e6:.3f}")
        lines.append(f"{name} | {len(gaps) * SECOND / sum(gaps):.3f} | {percentile(gaps, .95)/1e6:.3f} / "
                     f"{percentile(gaps, .99)/1e6:.3f} | {', '.join(holds) or 'off'}")
        if raw["mode"] == "control":
            continue
        for window, readings in [("idle", raw["idle"]), *raw["readings"].items()]:
            if len(readings) != 2:
                meters.append(f"{name} | {window} | incomplete | — | — | —")
                continue
            first, last = readings
            joules = (last[2] - first[2]) / SECOND
            seconds = (sum(last[:2]) - sum(first[:2])) / (2 * SECOND)
            width = max(b - a for a, b, _ in readings) / 1e6
            if joules > 0 and seconds > 0:
                meters.append(f"{name} | {window} | {joules:.4f} | {seconds:.6f} | {joules/seconds:.4f} | {width:.3f}")
    return "\n".join([*lines, "", *meters])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    try:
        print(render_trial(parser.parse_args().directory))
    except (OSError, KeyError, ValueError, IndexError, TypeError) as error:
        parser.error(f"Check the raw capture, controls and trial plan ({error})")
