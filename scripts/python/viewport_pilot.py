"""One report-only physical Metal pilot. Capture one independent job or audit its saved evidence."""
from __future__ import annotations

import argparse
from dataclasses import replace
from datetime import datetime, timezone
import hashlib
from itertools import combinations
import json
import math
from pathlib import Path
import platform
import re
import subprocess
import time

import runtime_profile as profile

SCENARIO = "editor-viewport-navigation"
WORKLOAD = "analytic-lights"
METRIC = f"EDVIEW/workload={WORKLOAD}/latency_p95_ns"
PRESET = "macos-clang-profile"
REGIMEN = "LUDUS_VIEWPORT_PILOT"
STEPS = 30
WARMUP_PAIRS = 4
SESSIONS = 10
BLOCKS = 3
QUIET = {"power_source": "ac", "low_power_mode": False, "cpu_boost": None, "cpu_frequency_governors": None}
FIXTURE = ("apps/editor/tests/viewport_performance_tests.cpp", "apps/editor/tests/viewport_fixture.h")


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def positive(value):
    return type(value) in (int, float) and math.isfinite(value) and value > 0


def read_plan(root):
    plan = json.loads((root / "plan.json").read_text())
    for field in ("base", "head"):
        require(re.fullmatch("[0-9a-f]{40}", plan[field]), f"Specify a full trusted {field} commit")
    require(plan["base"] != plan["head"], "Select distinct base and head commits")
    for field in ("minimum_percent", "maximum_load"):
        require(positive(plan[field]), f"Declare a positive {field} before collecting evidence")
    for field in ("device", "frequency_policy", "lane"):
        require(isinstance(plan[field], str) and plan[field].strip(), f"Declare {field}")
    require(profile.GPU_CLASS.fullmatch(plan["gpu_class"]) and "virtual" not in plan["gpu_class"],
            "Provide a physical GPU class")
    return plan


def read_orbits(text):
    rows = [row[1:] for row in profile.tagged_lines(text, "EDVIEW") if row[0] == WORKLOAD]
    ordinals = [row[0] for row in rows]
    missing = [i for i in range(STEPS) if str(i) not in ordinals]
    require(ordinals == list(map(str, range(STEPS))),
            f"Unresolved missing ordinals {missing} or wrong order ({ordinals}). Recapture all 30 steps")
    require(all(len(row) == 4 and positive(float(row[2])) and positive(int(row[3])) for row in rows),
            "Missing GPU or latency sample. Recapture the run")
    return [{"ordinal": int(row[0]), "gpu_ns": int(row[2]), "latency_ns": int(row[3])} for row in rows]


def read_log(path, regimen, reported, adapter):
    text = path.read_text()
    orbits = read_orbits(text)
    require(profile.percentile([step["latency_ns"] for step in orbits], .95) == reported,
            "Reported p95 differs from raw orbits")
    require(profile.tagged_lines(text, "R7ADAPTER") == [adapter], "Adapter log differs")
    route, = profile.tagged_lines(text, "EDVIEWROUTE")
    warmup = 15 if regimen.startswith("long") else 5
    require(route[:2] == [str(warmup), str(STEPS)] and re.fullmatch("[0-9a-f]{64}", route[2]),
            "Unexpected route or step count")
    frames = profile.tagged_lines(text, "EDVIEWSTEP")
    observed = [row[0] for row in frames]
    missing = [i for i in range(STEPS) if str(i) not in observed]
    require(len(frames) == STEPS and not missing,
            f"Unresolved frame identities at {missing}, {len(frames)}/{STEPS} records. Recapture the full orbit")
    previous = 0
    extents = set()
    for step, frame in zip(orbits, frames):
        ordinal, serial, width, height = map(int, frame)
        require(ordinal == step["ordinal"] and serial > previous,
                f"Unresolved frame identity or order at step {step['ordinal']}. Recapture the full orbit")
        previous = serial
        step["frame"] = serial
        extents.add((width, height))
    require(len(extents) == 1, "Drawable changed mid-orbit. Recapture at a fixed size")
    extent, = extents
    require(extent[0] > 0 and extent[0] * 3 == extent[1] * 4, "Expected a stable 4:3 drawable")
    return route[2], extent, orbits


def check_conditions(conditions, plan, *, preflight=False):
    for key, expected in QUIET.items():
        require(conditions[key] == expected and type(conditions[key]) is type(expected), f"{key} differs from the quiet declaration")
    for point in (("start",) if preflight else ("start", "end")):
        value = conditions["load_average_1m"][point]
        require(type(value) in (int, float) and 0 <= value <= plan["maximum_load"],
                f"Missing or excessive {point} load ({value})")


def read_run(directory, plan, revision, regimen, count):
    report = profile.load_report(directory / "report.json")
    scenario, = report["scenarios"]
    require(scenario["id"] == SCENARIO and scenario["status"] == "passed",
            scenario.get("reason", "Viewport scenario did not pass"))
    require(report["git"]["commit"] == plan[revision] and report["git"]["dirty"] is False,
            "Wrong or dirty revision")
    require(report["preset"] == PRESET and report["compiler"] not in ("", "unknown", None)
            and report["percentile_method"] == profile.PERCENTILE_METHOD and report["timing_policy"] == "report-only",
            "Profile, compiler or percentile method mismatch")
    check_conditions(report["host_conditions"], plan)
    host, device = report["host"], report["device"]
    adapter = scenario["observations"]["R7ADAPTER"]
    require(host["system"] == "Darwin" and host["release"] and host["processor"] not in ("", None, "unknown")
            and device["declared"] == plan["device"] and device["gpu_classes"] == [plan["gpu_class"]]
            and device["system_reported"] and device["engine_adapters"] == [profile.decode_adapter(adapter)]
            and scenario["adapter"] == device["engine_adapters"][0] and scenario["adapter"]["software"] is False
            and scenario["adapter"]["name"] and "virtual" not in json.dumps([device, host]).lower()
            and (report.get("ci") or {}).get("RUNNER_ENVIRONMENT") != "github-hosted",
            "Require the declared physical Metal adapter and host")
    require(scenario["warmup"] == 1 and scenario["repetitions"] == count
            and scenario["environment"] == {REGIMEN: regimen}, "Unexpected benchmark regimen")
    metric = scenario["metrics"][METRIC]
    samples = metric["samples"]
    require(len(samples) == count and all(map(positive, samples)) and metric == profile.summarize(samples),
            "Incomplete or inconsistent p95 repetitions")
    identity = {"host": host, "device": device, "compiler": report["compiler"], "command": scenario["command"]}
    runs = []
    for index, sample in enumerate(samples):
        log = f"logs/{SCENARIO}-run-{index}.log"
        require(log in scenario["logs"], "Missing run log")
        route, extent, orbits = read_log(directory / log, regimen, sample, adapter)
        if runs:
            require(identity["route"] == route and runs[0]["extent"] == extent, "Route or extent changed")
        identity["route"] = route
        runs.append({"revision": revision, "regimen": regimen, "extent": extent, "p95_ns": sample,
                     "log": str((directory / log).relative_to(directory.parent.parent)), "steps": orbits})
    return identity, runs, report["created_utc"]


def change(base, head):
    return 100 * (head - base) / base


def variation(medians):
    # Conservative in either direction. Pairs describe the observed spread, not independent trials.
    return profile.percentile([change(min(a, b), max(a, b)) for a, b in combinations(medians, 2)], .99)


def compare(base, head, threshold, repeat=None):
    before, after = profile.median(base), profile.median(head)
    effect = change(before, after)
    exceeds = effect > threshold
    signal = exceeds and min(head) > max(base)
    confirmed = signal and repeat is not None and repeat["signal"]
    action = "investigate" if confirmed else "rerun" if signal and repeat is None else "no follow-up"
    status = ("confirmed" if confirmed else "not reproduced" if repeat is not None else
              "awaiting repeat" if signal else "ranges overlap" if exceeds else "within threshold")
    return {"base_ns": before, "head_ns": after, "effect_percent": effect, "threshold_percent": threshold,
            "base_runs_ns": base, "head_runs_ns": head, "signal": signal, "confirmation": status, "action": action}


def schedule(phase, index, warmup):
    """One scenario invocation per entry. Alternate which revision runs first at each extent."""
    if phase == "warmup":
        order = ("ordinary", "long") if index % 2 == 0 else ("long", "ordinary")
        return [("base", mode, BLOCKS) for mode in order]
    if phase == "calibrate":
        return [("base", warmup, BLOCKS)]
    jobs = []
    for block in range(BLOCKS):
        forward = (block + index) % 2 == 0
        for size in (("", "-large") if forward else ("-large", "")):
            for role in (("base", "head", "control") if forward else ("head", "base", "control")):
                jobs.append((role, warmup + size, 1))
    return jobs


def paired_result(runs, threshold):
    result = {}
    for label, large in (("baseline", False), ("exploratory", True)):
        group = [run for run in runs if run["regimen"].endswith("-large") == large]
        values = {role: [run["p95_ns"] for run in group if run["role"] == role]
                  for role in ("base", "head", "control")}
        base, head, control = values["base"], values["head"], values["control"]
        if large:
            # No threshold or confirmation from the smaller drawable transfers here.
            effect = {"base_ns": profile.median(base), "head_ns": profile.median(head),
                      "effect_percent": change(profile.median(base), profile.median(head))}
        else:
            effect = compare(base, head, threshold)
        result[label] = dict(effect, extent=group[0]["extent"], runs_ns=values,
                             control_change_percent=change(profile.median(base), profile.median(control)),
                             control_range_ns=[min(base + control), max(base + control)])
    return result


def next_job(result):
    warmups = [s for s in result["sessions"] if s["phase"] == "warmup"]
    if len(warmups) < WARMUP_PAIRS:
        return "warmup", len(warmups), "ordinary"
    shifts = [change(s["medians"]["ordinary"], s["medians"]["long"]) for s in warmups]
    minimum = result["plan"]["minimum_percent"]
    magnitude = profile.median(list(map(abs, shifts)))
    material = magnitude >= minimum
    regimen = "long" if material else "ordinary"
    result["warmup"] = {"shifts_percent": shifts, "material": material, "selected": regimen,
                        "median_absolute_shift_percent": magnitude}
    # A material shift starts a new series. Never reuse the sensitivity sessions for that bound.
    medians = [s["medians"][regimen] for s in result["sessions"]
               if s["phase"] == "calibrate" or (s["phase"] == "warmup" and not material)]
    if len(medians) < SESSIONS:
        return "calibrate", len(medians), regimen
    bound = variation(medians)
    threshold = max(minimum, bound)
    result["calibration"] = {"medians_ns": medians, "bound_percent": bound, "threshold_percent": threshold,
                             "warmup_orbits": 15 if material else 5, "steps": STEPS}
    pairs = [s for s in result["sessions"] if s["phase"] == "pair"]
    if not pairs:
        return "pair", 0, regimen
    first = pairs[0]["comparison"]["baseline"]
    repeat = pairs[1]["comparison"]["baseline"] if len(pairs) > 1 else None
    result["advisory"] = compare(first["base_runs_ns"], first["head_runs_ns"], threshold, repeat)
    if first["signal"] and repeat is None:
        return "pair", 1, regimen
    return "done", 0, regimen


def audit_session(directory, result, job, last_time):
    phase = job[0]
    plan = result["plan"]
    record = json.loads((directory / "session.json").read_text())
    require(record["plan"] == plan and record["quiet"] == QUIET, "Declaration changed. Start a new calibration")
    require(phase != "done" and record["job"] == list(job), "Unexpected session or acquisition order")
    require(positive(record.get("seconds")), record.get("failure", "Incomplete job"))
    fixture = record["fixture"]
    require(re.fullmatch("[a-f0-9]{64}", fixture), "Missing fixture identity")
    identity = result.get("identity")
    extents = dict(result.get("extents", {}))
    runs = []
    for number, (role, mode, count) in enumerate(schedule(*job)):
        location = directory / str(number)
        revision = "base" if role == "control" else role
        try:
            observed, samples, created = read_run(location, plan, revision, mode, count)
        except (OSError, ValueError, KeyError, TypeError, IndexError) as error:
            raise ValueError(f"{role} {mode} run {number} ({location.name}/report.json): {error}") from error
        observed["fixture"] = fixture
        if identity is None:
            identity = observed
        for key in observed:
            require(identity[key] == observed[key], f"{key} changed. Recapture on the calibrated fixture and device")
        timestamp = datetime.strptime(created, "%Y-%m-%dT%H:%M:%SZ")
        require(last_time is None or timestamp > last_time, "Reused or out-of-order capture")
        last_time = timestamp
        size = "large" if mode.endswith("-large") else "baseline"
        for run in samples:
            require(extents.setdefault(size, run["extent"]) == run["extent"], "Drawable extent changed")
            runs.append(dict(run, role=role, created_utc=created))
    session = {"phase": phase, "directory": directory.name, "seconds": record["seconds"], "runs": runs}
    if phase == "pair":
        require(extents["large"][0] > extents["baseline"][0], "Second drawable is not larger")
        session["comparison"] = paired_result(runs, result["calibration"]["threshold_percent"])
    else:
        session["medians"] = {mode: profile.median([r["p95_ns"] for r in runs if r["regimen"] == mode])
                              for mode in dict.fromkeys(r["regimen"] for r in runs)}
    result.update(identity=identity, extents=extents)
    result["sessions"].append(session)
    return last_time


def analyze(root):
    result = {"schema": 1, "metric": METRIC, "timing_policy": "report-only", "plan": read_plan(root),
              "quiet": QUIET, "preset": PRESET, "sessions": [], "excluded": []}
    last_time = None
    for directory in sorted(root.glob("job-*")):
        try:
            last_time = audit_session(directory, result, next_job(result), last_time)
        except (ValueError, OSError, KeyError, TypeError, IndexError, AttributeError, OverflowError) as error:
            result["excluded"].append({"directory": directory.name, "reason": str(error),
                                       "action": "incomparable — recapture the complete job under the original plan"})
    result["next"] = next_job(result)
    result["accepted_seconds"] = sum(s["seconds"] for s in result["sessions"])
    if "advisory" in result:
        result["advisory"].update(base=result["plan"]["base"], head=result["plan"]["head"],
                                  bound_percent=result["calibration"]["bound_percent"],
                                  evidence=[s["directory"] for s in result["sessions"] if s["phase"] == "pair"])
    return result


def trusted_build(root, commit):
    # The operator supplies trusted, isolated main builds. This catches checkout mistakes,
    # it cannot attest a binary or establish the provenance of a remote.
    require(profile.git_identity(root) == {"commit": commit, "dirty": False}, f"Prepare a clean {commit} build")
    subprocess.run(["git", "merge-base", "--is-ancestor", commit, "origin/main"], cwd=root, check=True)
    scenario, = [s for s in profile.load_manifest(root / profile.MANIFEST_PATH) if s.id == SCENARIO]
    digest = hashlib.sha256(repr(scenario).encode())
    for name in FIXTURE:
        digest.update((root / name).read_bytes())
    compiler = subprocess.check_output([root / "out/host-tools/bin/clang++", "--version"], text=True).splitlines()[0]
    return scenario, digest.hexdigest(), compiler


def capture(root, result, base, head):
    plan, job = result["plan"], result["next"]
    require(job[0] != "done", "Pilot finished. See the advisory")
    require(platform.system() == "Darwin", "Use a qualified physical Mac")
    builds = {"base": base}
    if job[0] == "pair":
        require(head is not None, "Provide the trusted --head build for this comparison")
        builds["head"] = head
    directory = root / datetime.now(timezone.utc).strftime("job-%Y%m%dT%H%M%S%fZ")
    directory.mkdir()
    record = {"job": job, "plan": plan, "quiet": QUIET}
    started = time.monotonic()
    try:
        prepared = {role: trusted_build(path, plan[role]) for role, path in builds.items()}
        record["fixture"] = prepared["base"][1]
        require(all(data[1] == record["fixture"] for data in prepared.values()), "Workload changed between revisions")
        if "identity" in result:
            require(record["fixture"] == result["identity"]["fixture"], "Fixture changed. Start a new calibration")
        for number, (role, mode, count) in enumerate(schedule(*job)):
            key = "base" if role == "control" else role
            path = builds[key]
            scenario, _, compiler = prepared[key]
            scenario = replace(scenario, environment=((REGIMEN, mode),))
            conditions = profile.observe_host_conditions("Darwin")
            load = profile.read_load_average()
            preflight = dict(conditions, load_average_1m={"start": load})
            record.setdefault("preflight", []).append(preflight)
            check_conditions(preflight, plan, preflight=True)
            report = profile.run_scenarios(
                path, PRESET, path / "out/build" / PRESET, directory / str(number), [(scenario, None)],
                {"editor", "shader-tools", "presentation", "gpu", plan["gpu_class"]},
                compiler=compiler, repetitions=count, device=plan["device"])
            entry, = report["scenarios"]
            require(entry["status"] == "passed", entry.get("reason", "Capture failed"))
            check_conditions(report["host_conditions"], plan)
        record["seconds"] = time.monotonic() - started
    except (OSError, ValueError, subprocess.CalledProcessError, IndexError) as error:
        record["failure"] = str(error)
    finally:
        if "failure" in record:
            record["failed_seconds"] = time.monotonic() - started
        (directory / "session.json").write_text(json.dumps(record, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="evidence directory containing plan.json")
    parser.add_argument("--capture", action="store_true", help="run one separate job on an operator-qualified quiet lane")
    parser.add_argument("--base", type=Path, help="trusted clean base with a fresh Profile build")
    parser.add_argument("--head", type=Path, help="trusted clean head with a fresh Profile build")
    args = parser.parse_args()
    root = args.directory.resolve()
    try:
        result = analyze(root)
        if args.capture:
            require(args.base is not None, "Provide --base")
            capture(root, result, args.base.resolve(), args.head.resolve() if args.head else None)
            result = analyze(root)
        (root / "pilot.json").write_text(json.dumps(result, indent=2, allow_nan=False) + "\n")
        print(json.dumps({key: value for key, value in result.items() if key != "sessions"}, indent=2))
    except (KeyError, OSError, ValueError, TypeError) as error:
        parser.error(f"Check plan.json and evidence: {error}")


if __name__ == "__main__":
    main()
