"""Run the open-world OW1 resident baseline and collect its budget evaluation.

The hidden Catch2 cases in modules/graphics/terrain/tests/world_budget_baseline.cpp print WB* rows: the
estimate, the admission decision, each measured metric with its evidence, limit and verdict, the run record
and the calibration rates. This wrapper runs cold processes, each against an empty cache directory, then warm
processes against the cooked cache, then one process that alternates the terrain submission paths. It writes
the rows, the per-metric medians and spreads and the best calibration as JSON. The budget table itself is owned by
Ludus::WorldBudget; this script never restates a limit. See docs/architecture/world-budgets.md.
"""

import argparse
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile

COLD_TAG = "[.world-budget-cold]"
WARM_TAG = "[.world-budget-warm]"
OVER_TAG = "[.world-budget-over]"
SUBMISSION_TAG = "[.world-budget-submission]"

# Rows of name=value fields, and the record list each belongs to.
KEYED_ROWS = {"WBRUN": "run", "WBCALIBRATION": "calibration", "WBSUBMISSION": "submission"}


def parse_rows(output):
    """Return the WB* rows of one process as a dictionary of lists keyed by row kind."""
    record = {"metrics": [], "summary": [], "admission": [], "reduction": [], "run": [], "calibration": [],
              "adapter": [], "renderer": [], "submission": []}
    for line in output.splitlines():
        fields = line.strip().split(",")
        kind = fields[0]
        if kind == "WBMETRIC" and len(fields) == 7:
            record["metrics"].append({
                "run": fields[1],
                "metric": fields[2],
                "value": float(fields[3]),
                "evidence": fields[4],
                "limit": float(fields[5]),
                "verdict": fields[6],
            })
        elif kind == "WBSUMMARY" and len(fields) == 5:
            record["summary"].append({"run": fields[1], "over": int(fields[2]), "unverified": int(fields[3]),
                                      "limiting": fields[4] or None})
        elif kind == "WBADMISSION" and len(fields) == 2:
            record["admission"].append(fields[1])
        elif kind == "WBREDUCTION" and len(fields) == 6:
            record["reduction"].append({"kind": fields[1], "limiting": fields[2], "current": float(fields[3]),
                                        "proposed": float(fields[4]), "steps": int(fields[5])})
        elif kind in KEYED_ROWS and len(fields) >= 2:
            values = {}
            for field in fields[2:]:
                name, _, value = field.partition("=")
                values[name] = float(value)
            record[KEYED_ROWS[kind]].append({"run": fields[1], **values})
        elif kind == "WBADAPTER" and len(fields) >= 2:
            record["adapter"].append(",".join(fields[1:]))
        elif kind == "WBRENDERER" and len(fields) == 3:
            record["renderer"].append({"run": fields[1], "status": fields[2]})
    return record


def summarize_runs(records, run):
    """Return the median, minimum and maximum of each measured metric over the records' rows for one run."""
    values = {}
    for record in records:
        for row in record["metrics"]:
            if row["run"] == run and row["evidence"] == "measured":
                values.setdefault(row["metric"], []).append(row["value"])
    summary = {}
    for metric, samples in values.items():
        ordered = sorted(samples)
        middle = len(ordered) // 2
        median = ordered[middle] if len(ordered) % 2 == 1 else (ordered[middle - 1] + ordered[middle]) / 2
        summary[metric] = {"median": median, "minimum": ordered[0], "maximum": ordered[-1], "runs": len(ordered)}
    return summary


def calibrate(records):
    """Return the best calibration over runs: the largest rate and the shortest startup.

    Other processes on the host can only slow a run, so the fastest observation is the closest to the host's
    capability. A zero is a rate the run did not measure (warm runs do not cook) and is ignored.
    Ludus::WorldBudget rounds these down (rates) or up (startup) before using them.
    """
    values = {}
    for record in records:
        for row in record["calibration"]:
            for name, value in row.items():
                if name != "run" and value > 0:
                    values.setdefault(name, []).append(value)
    return {name: min(samples) if name.endswith("_seconds") else max(samples) for name, samples in values.items()}


def run_case(executable, tag, cache):
    environment = dict(os.environ, LUDUS_WORLD_BUDGET_CACHE=str(cache))
    load_before = os.getloadavg()
    completed = subprocess.run([str(executable), tag, "--allow-running-no-tests"], env=environment,
                               capture_output=True, text=True, check=False)
    if completed.returncode != 0:
        raise RuntimeError(f"{tag} failed with exit code {completed.returncode}:\n{completed.stdout}\n{completed.stderr}")
    record = parse_rows(completed.stdout)
    # The host's one-minute load around the run: other processes share the CPU and GPU.
    record["load_average"] = {"before": load_before[0], "after": os.getloadavg()[0]}
    if not record["summary"] and not record["submission"]:
        raise RuntimeError(f"{tag} printed no budget evaluation (skipped?):\n{completed.stdout}")
    return record


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--executable", required=True, type=Path,
                        help="ludus_graphics_terrain_gpu_tests from a macos-clang-release build")
    parser.add_argument("--cold-runs", type=int, default=3, help="cold processes, each from an empty cache")
    parser.add_argument("--warm-runs", type=int, default=5, help="warm processes after the cold runs")
    parser.add_argument("--output", required=True, type=Path, help="JSON record to write")
    parser.add_argument("--cache", type=Path, help="cache directory; a fresh temporary one by default")
    arguments = parser.parse_args(argv)
    if arguments.cold_runs < 1 or arguments.warm_runs < 1:
        raise SystemExit("--cold-runs and --warm-runs must be at least 1")
    cache = arguments.cache or Path(tempfile.mkdtemp(prefix="ludus-world-budget-"))

    def empty_cache():
        if cache.exists():
            shutil.rmtree(cache)
        cache.mkdir(parents=True)

    empty_cache()
    result = {
        "host": {"system": platform.system(), "release": platform.release(), "machine": platform.machine()},
        "over_budget": run_case(arguments.executable, OVER_TAG, cache),
        "cold": [],
    }
    for _ in range(arguments.cold_runs):
        empty_cache()
        result["cold"].append(run_case(arguments.executable, COLD_TAG, cache))
    result["warm"] = [run_case(arguments.executable, WARM_TAG, cache) for _ in range(arguments.warm_runs)]
    result["submission"] = run_case(arguments.executable, SUBMISSION_TAG, cache)
    result["cold_summary"] = summarize_runs(result["cold"], "cold")
    result["warm_summary"] = summarize_runs(result["warm"], "warm")
    result["calibration"] = calibrate(result["cold"] + result["warm"])
    arguments.output.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    for name, record in ([(f"cold {index + 1}", record) for index, record in enumerate(result["cold"])] +
                         [(f"warm {index + 1}", record) for index, record in enumerate(result["warm"])]):
        summary = record["summary"][-1]
        print(f"{name}: over={summary['over']} unverified={summary['unverified']} limiting={summary['limiting']}")
    for metric, values in result["warm_summary"].items():
        print(f"warm {metric}: median={values['median']:.6g} range={values['minimum']:.6g}..{values['maximum']:.6g}")
    for row in result["submission"]["submission"]:
        print(f"submission {row['run']}: draws<={row['maximum_draws']:.0f} "
              f"terrain CPU p50={row['terrain_cpu_p50'] * 1e3:.3f} ms p99={row['terrain_cpu_p99'] * 1e3:.3f} ms, "
              f"thread p99={row['terrain_thread_p99'] * 1e3:.3f} ms")
    print("calibration: " + ", ".join(f"{name}={value:.6g}" for name, value in result["calibration"].items()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
