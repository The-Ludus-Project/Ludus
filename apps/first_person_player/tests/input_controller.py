"""Measure the fixture feedback controller on both paths. Never collect participant judgments."""
import argparse
import json
from pathlib import Path

from input_fixture import digest, record
from input_pairs import compare_pair
from input_qualification import verify_qualification
from input_response import read_run


def schedule():
    for index, (mode, side) in enumerate((("agent-aim", "left"),) * 3 +
                                         (("agent-route", "left"), ("agent-route", "right"))):
        for path in ("native", "supervised"):
            delayed_first = (index % 2 == 1) != (path == "supervised")
            yield path, f"pair-{index + 1}", mode, side, delayed_first


def collect(player, calibration, output):
    output.mkdir(parents=True)
    controls = {}
    reference = None
    player_hash = digest(player)
    for path in ("native", "supervised"):
        baseline = read_run(calibration / path / "base0")
        delay = read_run(calibration / path / "delay0")["identity"]["delay_ticks"]
        try:
            controls[path] = verify_qualification(calibration, baseline, delay)
        except ValueError as error:
            # Keep a rejection on one launch path independent of the other.
            controls[path] = {"excluded": str(error)}
            continue
        identity = baseline["identity"]
        if player_hash != identity["player_sha256"]:
            raise ValueError("Use the executable that passed scripted qualification")
        if reference is None:
            reference = identity
            ticks = delay
        elif ticks != delay or any(reference[key] != identity[key] for key in
                                   ("setup", "world_sha256", "width", "height", "rate")):
            raise ValueError("Qualify both paths with one setup, World, drawable, tick rate and delay")

    result = dict(participants=0, source="agent", display="unmeasured", qualification=controls, pairs=[])
    summary = output / "controller.json"
    summary.write_text(json.dumps(result, indent=2) + "\n")
    for path, name, mode, side, delayed_first in schedule():
        if "excluded" in controls[path]:
            continue
        runs = {}
        for delay in ((ticks, 0) if delayed_first else (0, ticks)):
            directory = output / path / name / str(delay)
            record(player, directory, mode, delay, path, side=side, setup=reference["setup"])
            run = read_run(directory)
            identity = run["identity"]
            if (identity["source"] != "agent" or identity["path"] != path or identity["side"] != side
                    or any(identity[key] != reference[key] for key in
                           ("setup", "player_sha256", "width", "height", "rate"))
                    or (side == "left" and identity["world_sha256"] != reference["world_sha256"])):
                raise ValueError(f"Configuration changed during {directory}. Requalify before comparing")
            runs[delay] = run
        tasks = ("route",) if mode == "agent-route" else ("wide", "narrow")
        differences = {task: compare_pair(runs[0], runs[ticks], task, ticks) for task in tasks}
        result["pairs"].append(dict(path=path, name=name, mode=mode, side=side, delayed_first=delayed_first,
                                    runs=runs, differences=differences))
        summary.write_text(json.dumps(result, indent=2) + "\n")
        print(path, name, differences, flush=True)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("player", type=Path)
    parser.add_argument("calibration", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    report = collect(args.player, args.calibration, args.output)
    if (any("excluded" in path for path in report["qualification"].values())
            or any("excluded" in diff or diff["primary_ns"] is None or (task == "route" and diff["completion_ns"] is None)
                   for pair in report["pairs"] for task, diff in pair["differences"].items())):
        raise SystemExit("Missing or excluded controller observations. Inspect controller.json before comparing.")
