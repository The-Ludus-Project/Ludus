"""Check local turn timing and the known walk on the two native-window launch paths."""
import argparse
import json
from pathlib import Path

from input_fixture import record
from input_response import DELIVERY_TOLERANCE, MS, distribution, read_run


def comparable(first, second):
    # Exclude large cadence drift and tails even when both medians agree.
    medians = [run["cadence"]["median_ns"] for run in (first, second)]
    tails = [run["cadence"]["p95_ns"] for run in (first, second)]
    return (None not in medians + tails and abs(medians[0] - medians[1]) <= 2 * MS
            and max(tails) <= 25 * MS and abs(tails[0] - tails[1]) <= 5 * MS)


def choose_delay(samples, resolution):
    if len(samples) < 3 or resolution <= 0:
        raise ValueError("Collect at least three fixed turns and record instrument precision")
    # One full tick above baseline range plus two instrument bins, also above delivery tolerance.
    ticks = 1 + int(max(max(samples) - min(samples) + 2 * resolution, DELIVERY_TOLERANCE) * 60 // (1000 * MS))
    if ticks > 30:
        raise ValueError("Baseline variation exceeds the fixture range. Inspect cadence before repeating")
    return ticks


def qualify(runs, delay):
    reasons = []
    baseline = runs["base0"]
    for name, run in runs.items():
        reasons.extend(f"{name}: {cause}" for cause in run["missing"])
        reference = runs["walk0"] if name.startswith("walk") else baseline
        if not comparable(reference, run):
            reasons.append(f"{name}: cadence")
        expected_delay = delay if name.startswith("delay") or name == "walk1" else 0
        if run["identity"]["delay_ticks"] != expected_delay:
            reasons.append(f"{name}: wrong delay")
        for key in ("player_sha256", "world_sha256", "path", "width", "height", "rate", "setup"):
            if run["identity"][key] != baseline["identity"][key]:
                reasons.append(f"{name}: changed {key}")
        if name.startswith("walk"):
            if (run["completion_ns"] is None or run["segments"]["doorway"]["contacts"]
                    or run["segments"]["stop"]["overshoot_m"] > .001):
                reasons.append(f"{name}: unexpected walk")
    normal, paused = baseline["events"], runs["pause"]["events"]
    if len(normal) == len(paused) == 3:
        for left, right in zip(normal, paused):
            if abs(left["lateness_ns"] - right["lateness_ns"]) > DELIVERY_TOLERANCE:
                reasons.append("launcher spacing")
        for series in (normal, paused):
            spacing = [b["delivered_ns"] - a["delivered_ns"] for a, b in zip(series, series[1:])]
            if any(abs(interval - 200 * MS) > DELIVERY_TOLERANCE for interval in spacing):
                reasons.append("event spacing")
    pauses = runs["pause"]["identity"]["launcher_pause_ns"]
    if len(pauses) != 1 or pauses[0][1] - pauses[0][0] < 800 * MS:
        reasons.append("missing or short launcher pause")
    times = [[run["response"]["app_ns"] for name, run in runs.items()
              if name.startswith(prefix) and run["response"]] for prefix in ("base", "delay")]
    if any(len(series) < 3 for series in times) or min(times[1]) <= max(times[0]):
        reasons.append("overlapping app response")
    for name, run in runs.items():
        if run["response"] and run["identity"]["delay_ticks"] == delay:
            if run["response"]["queue_ns"] < delay * 1_000_000_000 // 60 - MS:
                reasons.append(f"{name}: delay not observed after receipt")
    return dict(rejected=reasons, baseline_app=distribution(times[0]), delayed_app=distribution(times[1]),
                runs=runs)


def verify_qualification(directory, turn, ticks):
    """Recheck the underlying local runs before using a participant comparison."""
    identity = turn["identity"]
    path = identity["path"]
    names = ("base0", "base1", "base2", "pause", "lower", "delay0", "delay1", "delay2", "walk0", "walk1")
    runs = {name: read_run(directory / path / name) for name in names}
    if len({run["identity"]["trace_sha256"] for run in runs.values()}) != len(names):
        raise ValueError("Use independent traces for every qualification run")
    for name, run in runs.items():
        metadata = run["identity"]
        mode = "walk" if name.startswith("walk") else "script"
        site = "lower" if name == "lower" else "upper"
        if (metadata["source"] != "local" or metadata["mode"] != mode or metadata["location"] != site
                or bool(metadata["launcher_pause_ns"]) != (name == "pause")):
            raise ValueError(f"Repeat qualification with the expected local control for {name}")
    baseline = runs["base0"]
    local = baseline["identity"]
    for key in ("path", "player_sha256", "world_sha256", "width", "height", "rate"):
        if local[key] != identity[key]:
            raise ValueError(f"Repeat qualification with the same {key} as calibration")
    for key in ("display", "display_mode"):
        if (not local["setup"] or not local["setup"].get(key)
                or local["setup"][key] != identity["setup"].get(key)):
            raise ValueError(f"Record the same {key} for qualification and calibration")
    challenge = runs["delay0"]["identity"]["delay_ticks"]
    if challenge > ticks or challenge * 1_000_000_000 // 60 <= DELIVERY_TOLERANCE:
        raise ValueError("Use a qualified delay above delivery uncertainty and within the calibrated delay")
    rejected = qualify(runs, challenge)["rejected"]
    if rejected or not comparable(baseline, turn):
        raise ValueError(f"Unqualified delivery or cadence on {path}. Inspect the scripted series {rejected}")
    return dict(delay_ticks=challenge, traces={name: run["identity"]["trace_sha256"] for name, run in runs.items()})


def collect(player, output, setup):
    output.mkdir(parents=True)
    paths = ("native", "supervised")
    groups = {path: {} for path in paths}

    def run(path, name, delay=0):
        directory = output / path / name
        record(player, directory, "walk" if name.startswith("walk") else "script",
               delay, path, "lower" if name == "lower" else "upper", name == "pause", setup=setup)
        groups[path][name] = read_run(directory)

    for index in range(3):
        for path in paths[::(-1 if index % 2 else 1)]:
            run(path, f"base{index}")
    for path in paths:
        run(path, "pause")
        run(path, "lower")
    # This is a provisional app-side challenge only. Physical calibration uses independent samples.
    if any(not run["response"] for runs in groups.values() for run in runs.values()):
        raise ValueError("Missing response in fixed-turn calibration. Inspect the retained frames before repeating")
    delay = max(choose_delay([runs[f"base{i}"]["response"]["app_ns"] for i in range(3)], MS)
                for runs in groups.values())
    for index, path in enumerate(paths):
        run(path, "delay0", delay)
        for name, ticks in [("walk0", 0), ("walk1", delay)][::(-1 if index else 1)]:
            run(path, name, ticks)
        run(path, "delay1", delay)
        run(path, "delay2", delay)
    report = dict(delay_ticks=delay, display="unmeasured", participants=0,
                  paths={path: qualify(runs, delay) for path, runs in groups.items()})
    (output / "qualification.json").write_text(json.dumps(report, indent=2) + "\n")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("player", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--setup", type=Path)
    args = parser.parse_args()
    result = collect(args.player, args.output, json.loads(args.setup.read_text()) if args.setup else None)
    for launch, group in result["paths"].items():
        print(launch, group["baseline_app"], group["delayed_app"], group["rejected"])
    if any(group["rejected"] for group in result["paths"].values()):
        raise SystemExit("Unqualified trials. Inspect qualification.json before comparing routes.")
