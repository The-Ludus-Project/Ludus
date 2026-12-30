"""Exercise the installed clear-glass package without a World export or build-tree assets."""

import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile


WIDTH, HEIGHT = 640, 360
ATTACHMENT_BYTES = WIDTH * HEIGHT * (8 + 4)  # RGBA16Float and Depth32Float


def check_captures(package: Path) -> None:
    baseline = (package / "baseline.rgba").read_bytes()
    glass = (package / "glass.rgba").read_bytes()
    if len(baseline) != WIDTH * HEIGHT * 4 or len(glass) != len(baseline):
        raise ValueError(f"Expected two {WIDTH} × {HEIGHT} RGBA8 captures")
    # The opaque pane hides the green step. The shared input shows one slab's shift
    # even where the rear pane overlaps. Test location independently of the tone curve.
    start = HEIGHT // 2 * WIDTH * 4 + 1
    green = glass[start:start + WIDTH * 4:4]
    opaque = baseline[start:start + WIDTH * 4:4]
    if max(green) <= max(opaque) or green[-1] <= green[0]:
        raise ValueError("Expected the glass to reveal the bright green right half of the backplate")
    midpoint = (green[0] + green[-1]) / 2
    column = next(index for index, value in enumerate(green) if value >= midpoint)
    # Parallel faces restore the incident angle. Project the 0.45 m slab's
    # lateral shift onto the 4 m wide orthographic view at 60 degrees.
    angle = math.radians(60)
    inside = math.asin(math.sin(angle) / 1.5)
    shift = 0.45 * (math.tan(angle) - math.tan(inside)) * math.cos(angle)
    expected = WIDTH * (0.5 - shift / 4)
    if abs(column - expected) > 1:
        raise ValueError(f"Expected the green edge within one pixel of {expected:.2f}, got {column}")
    print(f"Transmitted edge at column {column}, single slab predicts {expected:.2f}")


def check_measurements(package: Path) -> None:
    report = json.loads((package / "measurements.json").read_text(encoding="utf-8"))
    print(report)
    baseline, trial = report["baseline"], report["trial"]
    if baseline["attachmentBytes"] != 0 or trial["attachmentBytes"] != ATTACHMENT_BYTES:
        raise ValueError(f"Expected zero baseline and {ATTACHMENT_BYTES} trial attachment bytes")
    if report["warmFrames"] != 3:
        raise ValueError("Expected three warm frames per configuration")
    for row in (baseline, trial):
        duration = row["medianGpuNanoseconds"]
        count = row["timedFrames"]
        if not 0 <= count <= 11 or (duration is None) != (count < 11):
            raise ValueError("Only a complete eleven-frame sample can supply a median")
        if duration is not None and (not math.isfinite(duration) or duration < 0):
            raise ValueError("Invalid GPU frame median")
    if baseline["hasPassTimestamps"] is False or trial["hasPassTimestamps"] is False:
        print("[capability-unavailable:timestamp-queries] Pass timestamps unavailable")
    if baseline["medianGpuNanoseconds"] is None or trial["medianGpuNanoseconds"] is None:
        print("[capability-unavailable:timestamp-queries] GPU frame comparison unavailable")
    else:
        difference = trial["medianGpuNanoseconds"] - baseline["medianGpuNanoseconds"]
        print(f"GPU frame difference {difference / 1e6:+.3f} ms")


def main(cmake: str, build: str) -> None:
    with tempfile.TemporaryDirectory(dir=build) as temporary:
        package = Path(temporary)
        subprocess.run([cmake, "--install", build, "--prefix", package], check=True)
        subprocess.run([package / "clear_glass_scene", "--overlap-pane"], cwd=package, check=True)
        check_captures(package)
        check_measurements(package)


if __name__ == "__main__":
    main(*sys.argv[1:])
