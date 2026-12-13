"""Report matched first-room Metal Release counter and presentation captures."""
import argparse
from dataclasses import dataclass
import json
import math
from pathlib import Path
import re
from zipfile import ZipFile

from analyze import BUDGET_MS, FRAMES, SEGMENTS, SIZES, percentile

EVIDENCE = Path(__file__).resolve().parents[3] / "docs/development/gpu-budget-evidence/apple-m5-first-room.zip"
SETTINGS = ("full", "half")
HZ = 60
SECOND = 1_000_000_000


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def positive(value):
    return type(value) in (float, int) and math.isfinite(value) and value > 0


def is_count(value):
    return type(value) is int and value >= 0


def validate_plan(plan):
    with ZipFile(EVIDENCE) as archive:
        package = archive.read("archive.sha256").decode().split()[0]
    require(plan["package"] == package, "Use the qualified #1510 archive SHA-256")
    require(plan["scope"] in ("controlled", "fixture", "standalone"), "Identify the workload")
    require(plan["boundary"] in ("accepted present submission", "presented drawable"),
            "Use observed successful presentations or accepted present submissions")
    for key in ("device", "conditions", "replay", "instrument", "domain", "alignment", "trace", "quality"):
        require(isinstance(plan[key], str) and plan[key].strip(), f"Document {key}")
    for key in ("power_limit_w", "resolution_j", "error_j"):
        require(positive(plan[key]), f"Invalid {key}")
    require(plan["error_j"] >= plan["resolution_j"], "Include meter resolution in window error")
    require(is_count(plan["uncertainty_ns"]), "Specify clock uncertainty in ns")
    windows = plan["windows"]
    require(any(name in SEGMENTS for name in windows), "Select an active camera hold")
    for name, window in windows.items():
        require(name in (*SEGMENTS, "stationary"), f"Unknown camera hold {name}")
        require(window["start"] and window["end"] and window["start"] != window["end"],
                f"Name distinct checkpoints for {name}")
        require(is_count(window["ticks"]), "Specify completed ticks")
        if name == "stationary":
            require(is_count(window["duration_ns"]) and window["duration_ns"] > 0,
                    "Freeze stationary duration")
            tolerance = window.get("tolerance_ns", 0)
            require(is_count(tolerance) and tolerance <= plan["uncertainty_ns"],
                    "Stationary tolerance cannot exceed clock uncertainty")
        elif plan["scope"] != "fixture":
            require(window["ticks"] > 0, "Active gameplay requires simulation progress")
        if plan["scope"] == "fixture":
            require(window["ticks"] == 0 and name != "stationary", "Fixture freezes simulation")
    if plan["scope"] == "standalone":
        require(plan["qualification"] and re.fullmatch("[a-f0-9]{64}", plan["standalone_sha256"])
                and plan["standalone_sha256"] != package,
                "Archive independent standalone qualification and package identity")


# Thanks to Johnsson and Akenine-Möller, Measuring Per-Frame Energy Consumption
# of Real-Time Graphics Applications, JCGT 3(1), §§3.1 and 5.2,
# https://jcgt.org/published/0003/01/03/ for including idle gaps and checking
# forced completion. Only subtract counter readings at shared window markers.
def integrate(plan, capture):
    start, end = capture["range_ns"]
    before, after = capture["counter_j"]
    require(is_count(start) and is_count(end) and end - start > 2 * plan["uncertainty_ns"],
            "Unresolved meter interval")
    require(type(before) in (int, float) and before >= 0 and positive(after) and after - before > plan["error_j"],
            "Missing or unresolved energy counter delta")
    return after - before, (end - start) / SECOND


@dataclass
class Sample:
    joules: float
    seconds: float
    gpu_ns: list
    intervals_ns: list
    quality: bool
    ticks: int
    error: float

    @property
    def frames(self):
        return len(self.gpu_ns)

    @property
    def watts(self):
        return self.joules / self.seconds

    @property
    def per_frame(self):
        return self.joules / self.frames if self.frames else None

    @property
    def gpu_p95(self):
        return percentile(self.gpu_ns, .95) / 1e6 if self.frames else None

    def failures(self, plan):
        failures = []
        if self.watts > plan["power_limit_w"]:
            failures.append("power")
        if self.frames and self.gpu_p95 > BUDGET_MS:
            failures.append("GPU")
        if not self.quality:
            failures.append("quality")
        return failures


def combine(samples):
    # Never form a frame interval across a camera change, readback or run boundary.
    return Sample(sum(s.joules for s in samples), sum(s.seconds for s in samples),
                  [t for s in samples for t in s.gpu_ns], [t for s in samples for t in s.intervals_ns],
                  all(s.quality for s in samples), sum(s.ticks for s in samples), sum(s.error for s in samples))


def measure(plan, name, capture):
    expected = plan["windows"][name]
    joules, seconds = integrate(plan, capture)
    start, end = capture["range_ns"]
    require(capture["markers"] == [expected["start"], expected["end"]], "Missing or mismatched checkpoint")
    ticks = capture["ticks"]
    require(is_count(ticks) and ticks == expected["ticks"], f"Completed {ticks} ticks, expected {expected['ticks']}")
    if name == "stationary":
        # Keep the observed time. Compare equal nominal durations only
        # within the predeclared clock uncertainty and never rescale joules.
        require(abs(end - start - expected["duration_ns"]) <= expected.get("tolerance_ns", 0) and capture["resumed"] is True,
                "Stationary duration or resumed endpoint mismatch")
    margin = plan["uncertainty_ns"]
    first, last = capture["coverage_ns"]
    require(is_count(first) and is_count(last) and first <= start - margin and last >= end + margin
            and is_count(capture["lost_events"]) and capture["lost_events"] == 0, "Incomplete presentation trace")
    times = []
    durations = []
    previous = None
    for timestamp, gpu_ns in capture["events"]:
        require(is_count(timestamp) and first <= timestamp <= last and (previous is None or previous < timestamp),
                "Invalid or duplicate presentation timestamp")
        previous = timestamp
        require(min(abs(timestamp - start), abs(timestamp - end)) > margin or margin == 0,
                "Presentation within clock uncertainty")
        if start <= timestamp < end:
            require(is_count(gpu_ns) and gpu_ns > 0, "Missing completed GPU timing")
            times.append(timestamp)
            durations.append(gpu_ns)
    require(times or name == "stationary", "No observed presentations")
    require(capture["screenshot"] and type(capture["quality"]) is bool, "Missing image check")
    return Sample(joules, seconds, durations, [b - a for a, b in zip(times, times[1:])],
                  capture["quality"], ticks, plan["error_j"])


def read_run(plan, run):
    require(run["conditions"] == plan["conditions"] and run["replay"] == plan["replay"],
            "Unmatched conditions or input replay")
    require(run["complete"] is True, "Missing route endpoint")
    if plan["scope"] != "controlled":
        identity = plan.get("standalone_sha256") if plan["scope"] == "standalone" else plan["package"]
        require(run["package"] == identity, "Mismatched Release package")
        # Use the complete analyze.py result. A short, cheap energy slice
        # cannot qualify a run with a missing or over-budget camera hold.
        for hold in SEGMENTS:
            summary = run["gpu_budget"]["segments"][hold]
            p95 = summary["gpu_ms"]["p95"]
            require(summary["available"] == summary["frames"] == FRAMES and positive(p95) and p95 <= BUDGET_MS,
                    f"Missing or failed GPU qualification for {hold}")
    windows = {}
    previous_end = 0
    for name in plan["windows"]:
        capture = run["windows"][name]
        require(capture["range_ns"][0] >= previous_end, "Overlapping or unordered windows")
        windows[name] = measure(plan, name, capture)
        previous_end = capture["range_ns"][1]
    active = [s for name, s in windows.items() if name != "stationary"]
    if active:
        windows["route"] = combine(active)
    return windows


def number(value):
    return "—" if value is None else f"{value:.7g}"


def describe(sample, plan, size, idle_w):
    # Thanks to Akenine-Möller and Johnsson, Performance per What?, JCGT
    # 1(1), §2, https://jcgt.org/published/0001/01/03/ for output normalization.
    width, height = SIZES["full"]
    pixel = sample.per_frame * SECOND / (width * height) if sample.frames else None
    intervals = sample.intervals_ns
    tails = [percentile(intervals, q) / 1e6 if intervals else None for q in (.95, .99)]
    missed = sum(t * HZ > SECOND for t in intervals)
    gaps = f"{missed}/{len(intervals)}" if intervals else "—"
    verdict = ", ".join(sample.failures(plan)) or "pass"
    values = [sample.seconds, sample.joules, sample.watts, sample.watts - idle_w, sample.ticks,
              sample.frames, sample.frames / sample.seconds, sample.per_frame, pixel, sample.gpu_p95, *tails]
    return " | ".join([size, *(number(v) for v in values), gaps,
                       "pass" if sample.quality else "fail", verdict])


# Thanks to Lou et al., Energy Profiling in Games: Introducing a Frame-Based
# Power Consumption Metric (IEEE Software 43(2),
# https://doi.org/10.1109/MS.2025.3646195), for the frame metric. Pool by
# counted events. Keep individual matched outcomes visible beside the estimate.
def compare(plan, name, pairs):
    stationary = name == "stationary"
    groups = [[pair[size][name] for pair in pairs] for size in SETTINGS]
    totals = [combine(group) for group in groups]
    values = [[s.joules if stationary else s.per_frame for s in group] for group in groups]
    spreads = [max(group) - min(group) for group in values]
    errors = [max(s.error if stationary else s.error / s.frames for s in group) for group in groups]
    estimates = [s.joules / len(pairs) if stationary else s.per_frame for s in totals]
    delta = estimates[1] - estimates[0]
    threshold = max(spreads) + sum(errors)
    unit = "J/stop" if stationary else "J/frame"
    result = (f"{name} full / half {unit} {number(estimates[0])} / {number(estimates[1])}, "
              f"ranges {number(spreads[0])} / {number(spreads[1])}, half − full {number(delta)}, "
              f"threshold {number(threshold)}")
    if all(s.frames for s in totals):
        result += f", pooled GPU p95 ms {number(totals[0].gpu_p95)} / {number(totals[1].gpu_p95)}"
    if len({tuple(pair) for pair in pairs}) < 2:
        return result + ". Inconclusive. Repeat in reverse order."
    if abs(delta) <= threshold:
        return result + ". Inconclusive. Repeat matched blocks or improve resolution."
    better, other = ("half", "full") if delta < 0 else ("full", "half")
    if not stationary and any(pair[better][name].joules >= pair[other][name].joules for pair in pairs):
        return result + ". Inconclusive for total energy over equal work."
    if any(s.failures(plan) for group in groups for s in group):
        return result + ". Budget or quality failure. No equal-budget choice."
    if name == "route" and any(s.failures(plan) for pair in pairs for run in pair.values()
                               for hold, s in run.items() if hold != "stationary"):
        return result + ". A window failed. No route-wide choice."
    return result + f". Lower observed energy for {better}."


def window_candidates(plan, pairs):
    active = [name for name in plan["windows"] if name != "stationary"]
    feasible = {name: [size for size in SETTINGS
                       if all(not pair[size][name].failures(plan) for pair in pairs)] for name in active}
    common = [size for size in SETTINGS if all(size in options for options in feasible.values())]
    if len({tuple(pair) for pair in pairs}) >= 2 and all(feasible.values()) and not common:
        choices = ", ".join(f"{name} {' or '.join(options)}" for name, options in feasible.items())
        return [f"No common setting meets every window budget. Candidates by window {choices}. "
                "Confirm separately in another interleaved replay before testing any policy."]
    return []


def report_header(plan, idle):
    idle_j, idle_s = integrate(plan, idle)
    idle_w = idle_j / idle_s
    require(idle["conditions"] == plan["conditions"] and idle["game_closed"] is True,
            "Repeat idle with the same setup and game closed")
    lines = [
        {"controlled": "CONTROLLED EXAMPLE ONLY. No device finding.",
         "fixture": "MetalBudget completion-polled fixture ONLY. Frozen scene, no gameplay claim.",
         "standalone": "Standalone Metal Release replay. Only complete pairs enter the comparison."}[plan["scope"]],
        f"First room, #1510 {plan['package']}. {plan['device']}. {plan['conditions']}.",
        f"Replay {plan['replay']}. Image test {plan['quality']}.",
        f"{plan['instrument']} ({plan['domain']}). Resolution {plan['resolution_j']} J, "
        f"window error ±{plan['error_j']} J. {plan['alignment']} ±{plan['uncertainty_ns']} ns.",
        f"Count {plan['boundary']} via {plan['trace']}. Game closed {idle['range_ns']} ns, "
        f"{number(idle_j)} J / {number(idle_s)} s = {number(idle_w)} W. Gross energy throughout.",
        f"Internal and drawable full {SIZES['full']}, half {SIZES['half']}. Output {SIZES['full']}. "
        f"Target {HZ} Hz, GPU p95 ≤ {BUDGET_MS} ms, mean ≤ {plan['power_limit_w']} W.",
        "The route verdict covers the aggregate of active windows only. Check each window for budget failures.",
        f"{HZ} Hz is a pacing target. The pass criteria are GPU p95, mean power and image quality.",
        "Long gaps exceed one target period using unrounded event times in ns. They cannot establish dropped display frames.",
    ]
    if plan["scope"] == "standalone":
        lines.append("The #1510 hash identifies the reference only. The measured package follows.")
        lines.append(f"Standalone SHA-256 {plan['standalone_sha256']}. Qualification {plan['qualification']}.")
    for name, window in plan["windows"].items():
        lines.append(f"{name} from {window['start']} to {window['end']}, {window['ticks']} expected ticks.")
    return lines, idle_w


def report(data, *, stationary_only=False):
    plan = data["plan"]
    validate_plan(plan)
    if stationary_only:
        plan = dict(plan, windows={"stationary": plan["windows"]["stationary"]})
    lines, idle_w = report_header(plan, data["idle"])
    if stationary_only:
        stop = plan["windows"]["stationary"]
        lines = ["Stationary trial with the same qualification and endpoint checks",
                 f"Stationary from {stop['start']} to {stop['end']}, {stop['ticks']} expected ticks, "
                 f"{stop['duration_ns']} ±{stop.get('tolerance_ns', 0)} ns."]
    header = ("Block | Window | Setting | s | J | W | W above idle | Ticks | Frames | Hz | J/frame | "
              "nJ/output pixel | GPU p95 ms | Gap p95 ms | Gap p99 ms | Long gaps/gaps | Image | Budget failures or pass")
    lines.extend(["", header, " | ".join("---" for _ in header.split("|"))])
    pairs = []
    comparisons = ["Block | Window | Order | Full J / frames / verdict | Half J / frames / verdict | Half − full J/frame",
                   "--- | --- | --- | --- | --- | ---"]
    names = ["stationary"] if stationary_only else [*plan["windows"], "route"]
    for index, block in enumerate(data["blocks"], 1):
        pair = {}
        reasons = []
        order = " then ".join(run["setting"] for run in block)
        for run in block:
            size = run["setting"]
            if "excluded" in run:
                reasons.append(f"{size} {run['excluded']}")
                continue
            try:
                require(size in SETTINGS and size not in pair, "Unexpected setting or repeated run")
                pair[size] = read_run(plan, run)
                for name, sample in pair[size].items():
                    lines.append(f"{index} | {name} | " + describe(sample, plan, size, idle_w))
            except (KeyError, TypeError, IndexError, ValueError) as error:
                reasons.append(f"{size} {error}")
        if reasons or len(pair) != 2:
            comparisons.append(f"{index} | excluded | {order} | "
                               f"{', '.join(reasons) or 'missing partner'} | — | —")
            continue
        pairs.append(pair)
        for name in names:
            full, half = (pair[size][name] for size in SETTINGS)
            delta = half.per_frame - full.per_frame if full.frames and half.frames else None
            cells = [f"{number(s.joules)} / {s.frames} / {', '.join(s.failures(plan)) or 'pass'}"
                     for s in (full, half)]
            comparisons.append(f"{index} | {name} | {order} | {' | '.join(cells)} | {number(delta)}")
    lines.extend(["", *comparisons, "", f"{len(pairs)} complete pair{'s' if len(pairs) != 1 else ''}."])
    if not pairs:
        lines.append("Inconclusive. Repair the excluded runs and repeat both orders.")
    else:
        for name in names:
            lines.append(compare(plan, name, pairs))
        if not stationary_only:
            lines.extend(window_candidates(plan, pairs))
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    args = parser.parse_args()
    try:
        print(report(json.loads(args.capture.read_text())))
    except (OSError, KeyError, TypeError, ValueError, IndexError) as error:
        parser.error(f"Check the capture plan and idle evidence before comparing runs ({error})")


if __name__ == "__main__":
    main()
