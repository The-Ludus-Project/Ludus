"""Analyze private fixed-turn observations and matched participant runs, one launch path at a time."""
import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
from statistics import median

from input_qualification import choose_delay, comparable, verify_qualification
from input_response import CHECKPOINTS, FOLLOW_UP, distribution, read_run


def measure(run, optical):
    """Pair only independent observations of this exact light transition."""
    response = run["response"]
    if optical is None:
        return {}
    if not response or any(optical[key] != response[key] for key in ("input", "tick", "frame")):
        raise ValueError("Match the optical observation to the input, tick and marker frame")
    actuation, light = optical["actuation_ns"], optical["light_ns"]
    if actuation >= light:
        raise ValueError("Check the instrument's actuation and light readings")
    result = dict(display=light - actuation)
    if optical.get("aligned"):
        # Actuation and light must both have been mapped into the player clock externally.
        host = response["received_ns"]
        if not actuation <= host <= light:
            raise ValueError("Check host clock alignment")
        result.update(device=host - actuation, host_to_display=light - host)
    return result


def calibrate(runs, precision):
    """Each entry is (run, optional optical observation). Never pool locations."""
    groups = defaultdict(list)
    for run, observation in runs:
        identity = run["identity"]
        if (identity["mode"] != "turn" or run["missing"] or not comparable(runs[0][0], run)
                or identity["world_sha256"] != runs[0][0]["identity"]["world_sha256"]):
            raise ValueError("Repeat incomplete or unstable fixed-position calibration")
        groups[identity["location"], identity["delay_ticks"]].append(
            dict(app=run["response"]["app_ns"], queue=run["response"]["queue_ns"], **measure(run, observation)))
    baseline = groups["upper", 0]
    boundary = "display" if any("display" in r for r in baseline) else "app"
    samples = [r[boundary] for r in baseline if boundary in r]
    ticks = choose_delay(samples, precision)
    delayed = groups["upper", ticks]
    observed = [r[boundary] for r in delayed if boundary in r]
    separated = len(observed) >= 3 and min(observed) > max(samples) + precision
    earlier = [[r["device"] for r in rows if "device" in r] for rows in (baseline, delayed)]
    delivery = "unmeasured"
    if all(len(values) >= 3 for values in earlier):
        spread = max(earlier[0]) - min(earlier[0])
        delivery = ("comparable" if abs(median(earlier[1]) - median(earlier[0])) <= spread + 2 * precision
                    else "changed")
    summaries = {f"{site}-{delay}": {key: distribution([r[key] for r in rows if key in r])
                                      for key in ("display", "device", "host_to_display", "app", "queue")}
                 for (site, delay), rows in groups.items()}
    lower = summaries.get("lower-0", {}).get("display", {})
    location_delta = (lower["median_ns"] - median(samples)
                      if boundary == "display" and lower.get("count", 0) >= 3 else None)
    queue_shift = (bool(delayed) and min(r["queue"] for r in delayed) > max(r["queue"] for r in baseline))
    return dict(delay_ticks=ticks, boundary=boundary, separated=separated and queue_shift and delivery != "changed",
                delivery=delivery, lower_minus_upper_ns=location_delta, groups=summaries)


def difference(first, second):
    return None if first is None or second is None else second - first


def compare_pair(baseline, delayed, task, ticks):
    left, right = baseline["identity"], delayed["identity"]
    if left["source"] != right["source"]:
        raise ValueError("Keep controller and participant comparisons separate")
    if left["source"] == "agent":
        if task == "blind":
            raise ValueError("Only participants can report perceived delay")
        expected = "agent-route" if task == "route" else "agent-aim"
    else:
        expected = "route" if task == "route" else "turn"
    if (left["mode"] != expected or right["mode"] != expected or left["location"] != "upper"
            or right["location"] != "upper" or left["delay_ticks"] != 0 or right["delay_ticks"] != ticks
            or left["world_sha256"] != right["world_sha256"]):
        raise ValueError("Pair the same upper-marker task and World at baseline and calibrated delay")
    if baseline["missing"] or delayed["missing"] or not comparable(baseline, delayed):
        return {"excluded": "missing samples or unstable cadence"}
    response = difference(baseline["response"]["app_ns"], delayed["response"]["app_ns"])
    if response <= 0 or delayed["response"]["queue_ns"] <= baseline["response"]["queue_ns"]:
        return {"excluded": "no observed app response separation"}
    if task == "route":
        segments = {name: difference(baseline["segments"][name]["elapsed_ns"],
                                     delayed["segments"][name]["elapsed_ns"]) for name in CHECKPOINTS}
        primary = difference(baseline["steering"]["settling_ns"], delayed["steering"]["settling_ns"])
        return dict(app_ns=response, segments_ns=segments,
                    completion_ns=difference(baseline["completion_ns"], delayed["completion_ns"]),
                    primary_ns=primary if segments["doorway"] is not None else None)
    if task in ("wide", "narrow"):
        return dict(app_ns=response, primary_ns=difference(baseline[task]["acquisition_ns"],
                                                         delayed[task]["acquisition_ns"]),
                    reversal_change=delayed[task]["reversals"] - baseline[task]["reversals"])
    if task != "blind":
        raise ValueError("Expected route, wide, narrow or blind")
    return dict(app_ns=response)


def report(manifest, root):
    seen = set()
    controls = {}
    runs = {}

    def load(name):
        run = read_run(root / name)
        identity = run["identity"]
        if identity["trace_sha256"] in seen or identity["source"] != "participant":
            raise ValueError("Use each participant trace only once. Keep scripts separate")
        seen.add(identity["trace_sha256"])
        for key in ("path", "setup", "player_sha256", "width", "height", "rate"):
            if identity[key] != controls.setdefault(key, identity[key]):
                raise ValueError(f"Changed {key}. Analyze each configuration separately")
        runs[name] = run
        return run

    turns = [(load(item["run"]), item.get("optical")) for item in manifest["calibration"]]
    if not turns:
        raise ValueError("Provide at least three calibration turns")
    calibration = calibrate(turns, controls["setup"]["precision_ns"])
    qualification = None
    if manifest.get("players") or manifest.get("qualification"):
        if not manifest.get("qualification"):
            raise ValueError("Name the scripted qualification directory before comparing participants")
        qualification = verify_qualification(root / manifest["qualification"], turns[0][0], calibration["delay_ticks"])
    players = {}
    votes = Counter()
    for player in manifest.get("players", []):
        if not calibration["separated"]:
            raise ValueError("Verify a distinct calibrated delay before comparing participants")
        name = player["id"]
        if not name or name in players or not player["familiarity"]:
            raise ValueError("Record one anonymous ID and familiarity per participant")
        pairs = []
        by_task = defaultdict(list)
        last_order = {}
        previous_side = None
        recall_format = None
        for pair in player["pairs"]:
            first, second = (load(n) for n in pair["runs"])
            delayed_first = first["identity"]["delay_ticks"] != 0
            baseline, delayed = (second, first) if delayed_first else (first, second)
            task = pair["task"]
            if last_order.get(task) == delayed_first:
                raise ValueError(f"Alternate condition order for repeated {task} pairs")
            last_order[task] = delayed_first
            comparison = compare_pair(baseline, delayed, task, calibration["delay_ticks"])
            if task == "blind":
                answer = pair["slower"]
                if answer not in ("first", "second", "unsure"):
                    raise ValueError("Record first, second or unsure")
                if "excluded" not in comparison:
                    votes["unsure" if answer == "unsure" else
                          "delayed" if (answer == "first") == delayed_first else "baseline"] += 1
            elif task == "route":
                if previous_side == first["identity"]["side"]:
                    raise ValueError("Alternate route start sides between pairs")
                previous_side = first["identity"]["side"]
                accounts = pair["accounts"]
                if (len(accounts) != 2 or accounts[0]["format"] != accounts[1]["format"]
                        or recall_format not in (None, accounts[0]["format"])
                        or any(not a["initial"] or not a["prompted"] or a["elapsed_s"] < 0
                               or a["format"] not in ("clip", "description") for a in accounts)):
                    raise ValueError("Keep the same cue and separate initial and prompted accounts")
                recall_format = accounts[0]["format"]
            if comparison.get("primary_ns") is not None:
                by_task[task].append(comparison["primary_ns"])
            pairs.append(dict(pair, delayed_first=delayed_first, difference=comparison))
        medians = {task: median(values) for task, values in by_task.items()}
        players[name] = dict(familiarity=player["familiarity"], pairs=pairs, median_ns=medians,
                             narrow_minus_wide_ns=difference(medians.get("wide"), medians.get("narrow")),
                             complete_pairs={task: len(values) for task, values in by_task.items()},
                             repeated_cost=medians["route"] >= FOLLOW_UP if len(by_task["route"]) >= 2 else None)
    return dict(controls=controls, calibration=calibration, qualification=qualification,
                threshold_ns=FOLLOW_UP, players=players,
                blind_counts=dict(votes), observations=manifest["calibration"], runs=runs)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    path = parser.parse_args().manifest
    print(json.dumps(report(json.loads(path.read_text()), path.parent), indent=2))
