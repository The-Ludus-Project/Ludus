"""Summarize one uninterrupted M5 Release surface. Times in the input are nanoseconds."""
from __future__ import annotations

import argparse
from collections import Counter
import json
import math
from pathlib import Path
import re


def tails(values):
    samples = sorted(values)
    result = {"samples": len(samples)}
    if samples:
        for percentile in (50, 95, 99):
            result[f"p{percentile}Ms"] = samples[math.ceil(len(samples) * percentile / 100) - 1] / 1e6
    return result


def summarize(events, fps, display=None):
    gpu, times, draws, prepare, record, submit, acquire, thermal = [], [], [], [], [], [], [], []
    if display is not None:
        # SurfaceFlinger latency snapshots overlap. Only the actual presentation
        # column counts. Pending fence sentinels and empty slots are not samples.
        times = sorted({row[2] for line in display if len(row := list(map(int, line.split()))) == 4
                        and 0 < row[2] < 2**63 - 1})
    frames = set()
    surfaces = set()
    submissions = []
    memory, screens = [], set()
    for line in events:
        if display is None and line.startswith("M5 "):
            _, event, *fields = line.split()
            window, chain, first, second, third, fourth = map(int, fields)
        else:
            if "LudusM2" not in line:
                continue
            data = dict(re.findall(r"(\w+)=(\S+)", line))
            event = data.get("event")
            if event not in (("screen", "memory") if display is None else ("cpu", "work", "gpu")):
                continue
            window, chain, first, second, third, fourth = (int(data[key]) for key in
                ("window", "swapchain", "first", "second", "third", "fourth"))
        if chain:
            surfaces.add((window, chain))
        if event == "memory":
            memory.append((first, second, third, fourth))
        elif event == "screen":
            screens.add((first, second, third, fourth))
        elif event == "display" and second:
            times.append(second)
        elif event == "gpu":
            if second:
                gpu.append(second)
            if display is None:
                draws.append(third)
                frames.add((window, chain, first))
        elif event == "cpu":
            prepare.append(second)
            if display is None:
                thermal.append(third)
            else:
                record.append(third)
                submit.append(fourth)
        elif event == "work":
            submissions.append(fourth)
            acquire.append(second)
            draws.append(third)
            frames.add((window, chain, first))
    times = sorted(set(times))
    if len(surfaces) != 1:
        raise ValueError("Select one surface and swapchain generation before summarizing.")
    if len(times) < 2 or not frames:
        raise ValueError("Capture at least two actual presentations and one submission for this surface.")
    intervals = [end - start for start, end in zip(times, times[1:])]
    # A bounded SurfaceFlinger history may roll over between polls. Keep long
    # intervals in the distribution and report coverage rather than imputing them.
    window = sum(times[0] <= stamp <= times[-1] for stamp in submissions)
    profile = {}
    if memory:
        profile["memoryBytes"] = {"samples": len(memory), "initialResident": memory[0][0],
                                  "finalResident": memory[-1][0], "peakResident": max(row[1] for row in memory),
                                  "maxFootprint": max(row[2] for row in memory),
                                  "maxMetalAllocated": max(row[3] for row in memory)}
    if screens:
        profile["screens"] = [{"nativeWidth": width, "nativeHeight": height, "brightnessPermille": brightness,
                               "lowPower": bool(low_power)} for width, height, brightness, low_power in sorted(screens)]
    return {**profile, "maxIntervalMs": max(intervals) / 1e6,
            "submissionsDuringDisplayCapture": window if submissions else None,
            "durationSeconds": (times[-1] - times[0]) / 1e9, "presented": len(times),
            "targetFps": fps, "overTarget": sum(value * fps > 1e9 for value in intervals),
            "display": tails(intervals), "submissions": len(frames), "drawCounts": dict(Counter(draws)),
            "gpu": tails(gpu), "cpuFrame" if display is None else "preparation": tails(prepare),
            "record": tails(record), "submit": tails(submit), "acquireAndPoll": tails(acquire),
            "thermalStates": dict(Counter(thermal))}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("events", type=Path)
    parser.add_argument("--display", type=Path, help="Android period, desired, actual, ready columns")
    parser.add_argument("--fps", required=True, type=int)
    options = parser.parse_args()
    if options.fps <= 0:
        parser.error("Choose a positive target FPS.")
    with options.events.open() as source:
        rows = options.display.read_text().splitlines() if options.display else None
        print(json.dumps(summarize(source, options.fps, rows), indent=2))
