"""Check U4 trial exports and print per-run observations. Never infer device or participant identity."""

import argparse
import csv
import math
import statistics
from pathlib import Path


def summarize(path: Path) -> str:
    host, device, condition, task, source, _ = path.stem.split("-", 5)
    if device not in ("Wheel", "Trackpad") or source not in ("synthetic", "session"):
        raise ValueError("use the original export name with device and input source")
    if task not in ("0", "1", "2", "3") or condition not in ("Trace", "Baseline", "Slowdown", "Overview"):
        raise ValueError("unrecognized task or condition")
    scales = {"web": {0: 1, 1: 16, 2: 360}, "native": {0: -1, 3: -0.5}}[host]
    frames, inputs = [], []
    elapsed = 0
    last_offset = None
    # float32 offsets near the end of the menu have a spacing of 1/256 pixel.
    tolerance = 1 / 128
    with path.open(encoding="utf-8") as stream:
        for number, record in enumerate(csv.DictReader(stream), 2):
            row = {key: float(value) for key, value in record.items()}
            if not all(map(math.isfinite, row.values())) or row["elapsed_ms"] < elapsed:
                raise ValueError(f"invalid value or clock regression at line {number}")
            elapsed = row["elapsed_ms"]
            if row["frame"] != len(frames) + 1:
                raise ValueError(f"missing or reordered frame at line {number}")
            if condition == "Trace" and last_offset is not None and row["previous_px"] != last_offset:
                raise ValueError(f"discontinuous offset at line {number}")
            last_offset = row["offset_px"]
            if row["kind"] == 1:
                if condition == "Trace" and inputs and inputs[-1]["offset_px"] != row["offset_px"]:
                    raise ValueError(f"drawn offset differs from last input at line {number}")
                frames.append(row)
            elif row["kind"] == 0:
                pixels = row["raw_y"] * scales[row["unit"]]
                if not math.isclose(pixels, row["logical_px"], abs_tol=1e-6):
                    raise ValueError(f"unit conversion mismatch at line {number}")
                if condition == "Trace":
                    distance = row["offset_px"] - row["previous_px"]
                    if row["clamped"]:
                        if abs(distance) > abs(pixels) + tolerance or distance * pixels < 0:
                            raise ValueError(f"invalid clamp at line {number}")
                    elif abs(distance - pixels) > tolerance:
                        raise ValueError(f"displacement mismatch at line {number}")
                inputs.append(row)
            else:
                raise ValueError(f"unknown sample at line {number}")
    motion = [row for row in inputs if row["logical_px"]]
    if not frames or not motion or inputs[-1]["frame"] > len(frames):
        raise ValueError("repeat the run with vertical input and a final rendered frame")
    changes = [(a, b) for a, b in zip(motion, motion[1:]) if a["logical_px"] * b["logical_px"] < 0]
    prefix = f"{host} {device} {condition} task={task} {source} inputs={len(motion)} frames={len(frames)}"
    if condition == "Trace":
        pause = max((b["input_ms"] - a["input_ms"] for a, b in changes), default=0)
        return (f"{prefix} reversals={len(changes)} longest_pause_before_reversal_ms={pause:.1f} "
                f"clamped={sum(int(row['clamped']) for row in inputs)}")
    target = frames[0]["target_px"]
    direction = 1 if target > motion[0]["previous_px"] else -1
    errors = [direction * (frame["offset_px"] - target) for frame in frames]
    costs = sorted(frame["update_us"] for frame in frames)
    return (f"{prefix} elapsed_ms={elapsed:.1f} max_past_target_px={max(0, max(errors)):.1f} "
            f"final_error_px={abs(errors[-1]):.1f} reversals={len(changes)} "
            f"slowdown_steps={int(frames[-1]['slowdown_steps'])} "
            f"overview_frames={sum(int(frame['overview']) for frame in frames)} "
            f"update_median_us={statistics.median(costs):.2f} update_p95_us={costs[math.ceil(.95 * len(costs))-1]:.2f} "
            f"retained_bytes={int(frames[-1]['retained_bytes'])}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", type=Path, nargs="+")
    failed = False
    for path in parser.parse_args().files:
        try:
            print(path.name, summarize(path))
        except (OSError, ValueError, TypeError, KeyError, csv.Error) as error:
            print(path.name, "Invalid trial export.", error)
            failed = True
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
