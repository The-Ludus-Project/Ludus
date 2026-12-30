"""Measure A5 raster skinning against frozen geometry or renderer-owned compute."""

import argparse
import json
import math
from pathlib import Path
import platform
from statistics import median
import subprocess
import tempfile

TRIAL_RUNS = 3
MINIMUM_COST_NS = 100_000
MINIMUM_FRAME_SHARE = 0.05
FRAME_BUDGET_NS = 16_670_000
MEMORY_BUDGET_BYTES = 16 * 1024 * 1024


def duration(sample, key):
    value = sample[key]
    if type(value) not in (int, float) or not math.isfinite(value) or value < 0:
        raise ValueError(f"Invalid {key} GPU sample")
    if key == "frameNs" and value == 0:
        raise ValueError("A whole frame was below timestamp resolution")
    return value


def summarize(report, control="baked"):
    """Keep the frame probe independent of pass durations, which can overlap."""
    vertices = report["characterVertices"]
    if (report["tick"] != 300 or type(vertices) is not int or vertices <= 0
            or not isinstance(report["adapter"], str) or not report["adapter"].strip()):
        raise ValueError("Expected the A5 run pose and an identified adapter")
    results = {}
    for scenario in ("single", "multiple"):
        pairs = report[scenario]
        if len(pairs) != 32:
            raise ValueError(f"Incomplete {scenario} sample set")
        keys = ["frameNs", "litNs", "presentationNs"]
        if scenario == "multiple":
            keys.append("shadowNs")
        elif any("shadowNs" in pair[path] for pair in pairs for path in ("raster", control)):
            raise ValueError("Single-pass control included a shadow draw")
        if control == "compute":
            for pair in pairs:
                if duration(pair[control], "deformationNs") <= 0:
                    raise ValueError("Expected a timed deformation dispatch")
                for field in ("litVertexInvocations", "shadowVertexInvocations"):
                    if pair["raster"].get(field) != pair[control].get(field):
                        raise ValueError(f"Different draw workloads for {scenario} {field}")
        for key in keys:
            raster = [duration(pair["raster"], key) for pair in pairs]
            other = [duration(pair[control], key) for pair in pairs]
            deltas = [a - b for a, b in zip(raster, other)]
            results[scenario, key] = (median(raster), median(other), median(deltas))
    return results


def is_physical_vulkan_run(report):
    return report["linuxX64Release"] is True and report["vulkan"] is True and report["software"] is False


def shadow_path_cost(results):
    return results["multiple", "frameNs"][2] - results["single", "frameNs"][2]


def evaluate_trial(reports, control="baked"):
    """Require every run to clear both budgets and corroborate the estimate in the shadow pass."""
    if len(reports) != TRIAL_RUNS:
        raise ValueError(f"Run all {TRIAL_RUNS} measurements on the same adapter")
    estimates = []
    for report in reports:
        if not is_physical_vulkan_run(report):
            raise ValueError("Use Linux x64 Release with a physical Vulkan adapter for the trial")
        if type(report["driverVersion"]) is not int or report["driverVersion"] < 0:
            raise ValueError("Record the Vulkan driver version for every run")
        if report["warmupPairs"] != 8 or any(
            report[key] != reports[0][key] for key in ("adapter", "driverVersion", "characterVertices")
        ):
            raise ValueError("Use the same adapter, driver, mesh and eight warmup pairs for every run")
        if report.get("formation", False) != reports[0].get("formation", False):
            raise ValueError("Keep the same formation across runs")
        results = summarize(report, control)
        if control == "compute":
            peak = report["peakVertexHistoryBytes"]
            if (type(peak) is not int or peak <= 0 or peak != 3 * report["posedBytes"]
                    or report["residentVertexHistoryBytes"] != 2 * report["posedBytes"]):
                raise ValueError("Expected current, previous and overlapping candidate vertex bytes")
            raster, computed, delta = results["multiple", "frameNs"]
            frames = sorted(pair["compute"]["frameNs"] for pair in report["multiple"])
            p95 = frames[math.ceil(len(frames) * 0.95) - 1]
            estimates.append({
                "medianRasterNs": raster, "medianComputeNs": computed, "pairedSavingNs": delta,
                "p95ComputeNs": p95, "peakBytes": peak,
                "meetsThreshold": p95 <= FRAME_BUDGET_NS and peak <= MEMORY_BUDGET_BYTES
                and computed <= raster * (1 - MINIMUM_FRAME_SHARE) and delta >= raster * MINIMUM_FRAME_SHARE,
            })
            continue
        cost = shadow_path_cost(results)
        frame = results["multiple", "frameNs"][0]
        shadow = results["multiple", "shadowNs"][2]
        estimates.append({
            "additionalNs": cost,
            "multipassFrameNs": frame,
            "pairedShadowNs": shadow,
            "meetsThreshold": cost > MINIMUM_COST_NS and cost > MINIMUM_FRAME_SHARE * frame and shadow > 0,
        })
    decision = "meetsComputeBudgets" if control == "compute" else "investigateCompute"
    return {"estimates": estimates, decision: all(item["meetsThreshold"] for item in estimates)}


def print_summary(report, control="baked"):
    results = summarize(report, control)
    print(
        f"{report['adapter']}, Vulkan={report['vulkan']}, software={report['software']}, "
        f"{report['characterVertices']} character vertices"
    )
    if not is_physical_vulkan_run(report):
        print("Diagnostic run only. Use Linux x64 Release with a physical Vulkan adapter for #1715.")
    print(f"Median GPU microseconds          raster     {control:>7}     paired delta")
    for (scenario, key), (raster, baked, delta) in results.items():
        print(f"{scenario:9} {key[:-2]:16} {raster / 1000:10.2f} {baked / 1000:11.2f} {delta / 1000:14.2f}")
    if control == "compute":
        for scenario in ("single", "multiple"):
            deformation = median(pair[control]["deformationNs"] for pair in report[scenario])
            print(f"{scenario} median GPU deformation {deformation / 1000:.2f} us")
        print(f'Vertex and history bytes {report["residentVertexHistoryBytes"]} resident, '
              f'{report["peakVertexHistoryBytes"]} peak')
        return
    frame = results["multiple", "frameNs"][0]
    repeated = shadow_path_cost(results)
    print(
        f"Additional shadow-path cost estimate {repeated / 1000:.2f} us "
        f"({100 * repeated / frame:.2f}% of multipass frame)"
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--output", type=Path, help="Keep the complete sample set at this path")
    parser.add_argument("--trial", metavar="REVISION", help="Run three fresh processes and record the SDK revision")
    parser.add_argument("--formation", action="store_true", help="Use the synchronized 128-character drill")
    parser.add_argument("--compute", action="store_true", help="Compare raster with compute instead of baked")
    options = parser.parse_args()
    control = "compute" if options.compute else "baked"
    flags = ["--formation"] if options.formation else []
    if options.compute:
        flags.append("--compute-skinning")
    if options.trial is not None and (not options.trial.strip() or not options.output):
        parser.error("Supply --trial REVISION and --output FILE to record the three runs")
    reports = []
    try:
        for index in range(TRIAL_RUNS if options.trial else 1):
            with tempfile.TemporaryDirectory() as directory:
                result = subprocess.run([options.binary.resolve(), *flags, "--profile-skinning", directory], timeout=290)
                if result.returncode != 0:
                    return result.returncode
                raw = (Path(directory) / "skinning.json").read_bytes()
            report = json.loads(raw)
            if options.trial:
                print(f"Run {index + 1}/{TRIAL_RUNS}")
            if report.get("formation", False) != options.formation:
                raise ValueError("Unexpected character count")
            print_summary(report, control)
            reports.append(report)
        if options.trial:
            trial = evaluate_trial(reports, control)
            trial.update(revision=options.trial, os=platform.platform(), runs=reports)
            options.output.write_text(json.dumps(trial, indent=2) + "\n", encoding="utf-8")
            if options.compute:
                print("Compute meets budgets." if trial["meetsComputeBudgets"] else "Keep A5 raster skinning.")
            else:
                print("Investigate compute skinning." if trial["investigateCompute"] else "Keep A5 raster skinning.")
        elif options.output:
            options.output.write_bytes(raw)
    except (KeyError, TypeError, ValueError, OverflowError, OSError, subprocess.TimeoutExpired) as error:
        parser.error(f"Cannot complete A5 measurement ({error}). Check the demo build and output path, then rerun.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
