"""Run one fixed A5 benchmark and summarize paired GPU times without selecting a renderer."""

import argparse
import json
import math
from pathlib import Path
from statistics import median
import subprocess
import tempfile


def duration(sample, key):
    value = sample[key]
    if type(value) not in (int, float) or not math.isfinite(value) or value < 0:
        raise ValueError(f"Invalid {key} GPU sample")
    if key == "frameNs" and value == 0:
        raise ValueError("A whole frame was below timestamp resolution")
    return value


def summarize(report):
    """Keep the frame probe independent of pass durations, which can overlap."""
    if report["tick"] != 300 or report["characterVertices"] <= 0 or not report["adapter"]:
        raise ValueError("Expected the A5 run pose and an identified adapter")
    results = {}
    for scenario in ("single", "multiple"):
        pairs = report[scenario]
        if len(pairs) != 32:
            raise ValueError(f"Incomplete {scenario} sample set")
        keys = ["frameNs", "litNs", "presentationNs"]
        if scenario == "multiple":
            keys.append("shadowNs")
        elif any("shadowNs" in pair[path] for pair in pairs for path in ("raster", "baked")):
            raise ValueError("Single-pass control included a shadow draw")
        for key in keys:
            raster = [duration(pair["raster"], key) for pair in pairs]
            baked = [duration(pair["baked"], key) for pair in pairs]
            deltas = [a - b for a, b in zip(raster, baked)]
            results[scenario, key] = (median(raster), median(baked), median(deltas))
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--output", type=Path, help="Keep the complete sample set at this path")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        result = subprocess.run([options.binary.resolve(), "--profile-skinning", directory], timeout=290)
        if result.returncode != 0:
            return result.returncode
        raw = (Path(directory) / "skinning.json").read_bytes()
    report = json.loads(raw)
    results = summarize(report)
    if options.output:
        options.output.write_bytes(raw)
    print(
        f"{report['adapter']}, Vulkan={report['vulkan']}, software={report['software']}, "
        f"{report['characterVertices']} character vertices"
    )
    if not (report["linuxX64Release"] and report["vulkan"] and report["software"] is False):
        print("Diagnostic run only. Use Linux x64 Release with a physical Vulkan adapter for #1715.")
    print("Median GPU microseconds          raster       baked     paired delta")
    for (scenario, key), (raster, baked, delta) in results.items():
        print(f"{scenario:9} {key[:-2]:16} {raster / 1000:10.2f} {baked / 1000:11.2f} {delta / 1000:14.2f}")
    frame, _, multiple = results["multiple", "frameNs"]
    repeated = multiple - results["single", "frameNs"][2]
    print(
        f"Additional shadow-path cost estimate {repeated / 1000:.2f} us "
        f"({100 * repeated / frame:.2f}% of multipass frame)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
