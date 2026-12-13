"""Build a self-contained, offline weekly walkthrough from a complete trusted orbit log."""
from __future__ import annotations

import argparse
import json
from pathlib import Path

import runtime_profile as profile
from viewport_pilot import METRIC, SCENARIO, STEPS, analyze, change, compare, read_orbits, require


def coverage(steps, removed):
    """Never substitute an adjacent frame, duration or zero for an omitted observation."""
    missing = [{"ordinal": i, "reason": removed[i] or "unresolved"} for i in sorted(removed)]
    return {"available": len(steps) - len(missing), "order": "".join("-" if i in removed else "+" for i in range(STEPS)),
            "missing": missing, "observations": [step for step in steps if step["ordinal"] not in removed]}


def answer_key(report_path):
    report = profile.load_report(report_path)
    scenario, = [s for s in report["scenarios"] if s["id"] == SCENARIO]
    require(scenario["status"] == "passed" and report["git"]["dirty"] is False, "Supply a complete clean run")
    log = f"logs/{SCENARIO}-run-0.log"
    require(log in scenario["logs"], "Missing first run")
    steps = read_orbits((report_path.parent / log).read_text())
    require(profile.percentile([step["latency_ns"] for step in steps], .95) == scenario["metrics"][METRIC]["samples"][0],
            "Trusted orbit and p95 disagree")
    return {"revision": report["git"]["commit"], "device": report["device"], "log": log,
            "ci": report.get("ci"), "steps": steps}


def examples(key, pilot=None):
    # These are exercises, never a fallback calibration.
    bound, minimum = 4, 10
    source = "Constructed bound and minimum"
    if pilot and "calibration" in pilot:
        bound = pilot["calibration"]["bound_percent"]
        minimum = pilot["plan"]["minimum_percent"]
        source = f"Measured bound for {pilot['plan']['lane']} at {pilot['plan']['base']}"
    threshold = max(bound, minimum)
    cases = []

    def pair(description, changes, *, same=False, confirmed=False, chart="relative", interval=False):
        base = [50_000_000] * len(changes)
        head = [round(value * (1 + percent / 100)) for value, percent in zip(base, changes)]
        repeat = compare(base, [value + 100_000 for value in head], threshold) if confirmed else None
        decision = compare(base, head, threshold, repeat)
        raw = {"revisions": ["example-A", "example-A" if same else "example-B"],
               "base_ns": base, "head_ns": head, "repeat_session": repeat}
        uncertainty = None
        if interval:
            # Six independent continuous paired effects miss their population median
            # on the same side with probability 2*(1/2)^6. This is an exercise only.
            effects = [change(a, b) for a, b in zip(base, head)]
            require(len(effects) == 6, "Use six independent constructed blocks")
            uncertainty = [min(effects), max(effects)]
        cases.append({"description": description, "chart": chart, "decision": decision,
                      "interval": uncertainty, "raw": raw})

    pair("Repeat the same revision without edits.", [0, 0, 0], same=True, chart="text")
    pair("Add bookkeeping to every viewport orbit.", [threshold * .6] * 3, chart="tight")
    pair("Change the viewport update queue.", [threshold * 1.5] * 3, chart="text")
    pair("Add bookkeeping to every viewport orbit.", [threshold * .6] * 3)
    pair("Change the viewport update queue.", [threshold * 1.5] * 3, confirmed=True)
    for factors in ([.6, .9, 1.1, 1.2, 1.3, 1.4], [1.1, 1.2, 1.3, 1.4, 1.5, 1.6]):
        pair("Change how the viewport schedules draws.", [threshold * f for f in factors], interval=True)

    def incomparable(reason, raw, chart="relative"):
        cases.append({"description": "Review a new capture of the orbit.", "chart": chart,
                      "decision": {"action": "incomparable", "reason": reason}, "raw": raw})

    incomparable("Device changed. Recapture both revisions on the calibrated device.",
                 {"base_device": "example-M5", "head_device": "example-M4"}, "text")
    steps = key["steps"]
    peak = max(steps, key=lambda step: step["latency_ns"])["ordinal"]
    start = min(max(0, peak - 1), STEPS - 3)
    scattered = {i: "constructed omission" for i in (2, 12, 25)}
    cluster = {i: "constructed omission" for i in range(start, start + 3)}
    for left, right in (({}, scattered), ({}, cluster), ({1: None}, cluster)):
        raw = {"base": coverage(steps, left), "head": coverage(steps, right)}
        incomplete = [side for side, data in raw.items() if data["missing"]]
        incomparable("Incomplete orbit. Recapture all 30 steps for " + " and ".join(incomplete)
                     + " in a fresh interleaved job. Frame identities unresolved.", raw)
    if pilot and "advisory" in pilot:
        cases.append({"description": "Measured physical Metal comparison.", "chart": "relative",
                      "decision": pilot["advisory"], "raw": pilot, "measured": True})
    return {"bound": bound, "minimum": minimum, "source": source, "key": key, "cases": cases}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path, help="trusted report.json with adjacent logs")
    parser.add_argument("output", type=Path)
    parser.add_argument("--pilot", type=Path, help="use an audited physical evidence directory")
    args = parser.parse_args()
    try:
        data = examples(answer_key(args.report), analyze(args.pilot) if args.pilot else None)
        template = Path(__file__).with_suffix(".html").read_text()
        args.output.write_text(template.replace("/*EVIDENCE*/", json.dumps(data).replace("<", r"\u003c")))
    except (OSError, KeyError, TypeError, ValueError, IndexError) as error:
        parser.error(f"Check the input report and adjacent logs: {error}")


if __name__ == "__main__":
    main()
