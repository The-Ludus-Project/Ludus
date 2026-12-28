"""Repeat RT3 replays, retain raw samples and compare the same accepted revisions."""

import argparse
import csv
import math
import statistics
import subprocess
from pathlib import Path

ROUTES = ("full", "refit", "threshold", "grouped", "actor")
METHODS = ("build", "refit", "rotate")
STEPS = ("initial", "static", "move", "small", "fold", "rest", "separate", "heldout",
         "return", "insert", "teleport", "back", "remove", "topology", "mask", "reveal",
         "mirror", "rebase")
POSES = STEPS[3:9]
FRAME = "build update reuse tlas_build tlas_update prepare_ns trace_ns total_ns resident scratch peak"
TREE = "rotations sah epo prepare_ns repair_ns publish_ns trace_ns total_ns resident scratch"
RAYS = "nodes tests lcv trace_ns"
CLASSES = ("closest", "visibility", "scattered")
MARGIN = 0.90


def capture(command, software):
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        raise SystemExit(f"{command[0]} exited with {result.returncode}\n{result.stdout[-2000:]}")
    routes = METHODS if software else ROUTES
    steps = ("initial", *POSES) if software else STEPS
    expected = {(route, step) for route in routes for step in steps}
    rows = {}
    probes = {}
    for line in result.stdout.splitlines():
        if "[RT3" not in line:
            continue
        kind, *values = line.split("] ")[-1].split()
        if kind == "rays":
            group = CLASSES[int(values.pop(0))]
            if group in probes:
                raise ValueError(f"duplicate probes for {group}")
            probes[group] = dict(zip(RAYS.split(), map(float, values), strict=True))
        if kind != ("tree" if software else "frame"):
            continue
        key = routes[int(values[0])], STEPS[int(values[1])]
        expected.remove(key)
        fields = TREE if software else FRAME
        row = dict(zip(fields.split(), map(float, values[2:]), strict=True))
        if software:
            for group in CLASSES:
                for name, value in probes.pop(group).items():
                    row[f"{group}_{name}"] = value
        rows[key] = row
    if expected or probes:
        raise ValueError(f"incomplete replay, missing {expected}")
    return rows


def summarize(command, software, count, output):
    samples = []
    capture(command, software)  # Warm up the device and file caches.
    with output.open("w", newline="", encoding="utf-8") as stream:
        writer = csv.writer(stream)
        for run in range(count):
            rows = capture(command, software)
            if not samples:
                writer.writerow(["run", "route", "step", *next(iter(rows.values()))])
            for (route, step), row in rows.items():
                writer.writerow([run, route, step, *row.values()])
            samples.append(rows)
    medians = {}
    for key, row in samples[0].items():
        medians[key] = {name: statistics.median(sample[key][name] for sample in samples)
                        for name in row}
    for route in METHODS if software else ROUTES:
        # Keep the initial build in the CSV. Compare edits after publication.
        edits = [row for sample in samples for (name, step), row in sample.items()
                 if name == route and step != "initial"]
        p95 = sorted(row["total_ns"] for row in edits)[math.ceil(0.95 * len(edits)) - 1]
        peaks = [max(row[name] for row in edits) for name in ("resident", "scratch")]
        if not software:
            peaks.append(max(row["peak"] for row in edits))
        print(route, "p95 us", round(p95 / 1000, 2), "peak bytes", *map(int, peaks))
    return medians


def compare(native, software):
    for route in ("refit", "threshold", "actor"):
        avoidable = []
        missed = []
        for step in POSES:
            refit = native["refit", step]
            fresh = native["actor", step]
            costly = all(fresh[name] < MARGIN * refit[name] for name in ("trace_ns", "total_ns"))
            rebuilt = native[route, step]["build"] > 0
            if rebuilt and not costly:
                avoidable.append(step)
            if costly and not rebuilt:
                missed.append(step)
        print(route, "avoidable", avoidable, "missed", missed)
    times = [native["refit", step]["trace_ns"] for step in POSES]
    for metric in ("sah", "epo", "closest_nodes"):
        values = [software["refit", step][metric] for step in POSES]
        coefficient = statistics.correlation(values, times) if min(times) != max(times) else None
        print(metric, "Pearson r against native trace", coefficient)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("native", type=Path)
    parser.add_argument("software", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--world", type=Path)
    parser.add_argument("--runs", type=int, default=11)
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("need at least one measured run")
    args.output.mkdir(parents=True, exist_ok=True)
    command = [args.native.resolve()]
    if args.world:
        command.append(args.world.resolve())
    native = summarize(command, False, args.runs, args.output / "native.csv")
    software = summarize([args.software.resolve()], True, args.runs, args.output / "software.csv")
    compare(native, software)


if __name__ == "__main__":
    main()
