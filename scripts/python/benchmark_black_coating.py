#!/usr/bin/env python3
"""Reproduce #1377 with the reference benchmark executables from PR #1364."""
import argparse
from array import array
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import re
import statistics
import subprocess
import sys

EXTENT = 256
STRIP_COUNT = 128
SAMPLES = 32
DEPTH = 1
SEED = 871  # The historical reference benchmark's fixed seed.
WARMUP_CAPTURES = 2
MEASURED_CAPTURES = 3
WORKLOADS = ("coherent", "interleaved", "colored")
RADIANCE_RMS_LIMIT = 1e-3
MAX_BOUNDARY_PIXEL_FRACTION = 1e-3
CAPTURE = re.compile(
    r"^run (\d+): (\d+)-(\d+) spp, .*?GPU transport ([\d.]+) ms in (\d+) timed "
    r"dispatches, .*?\((\d+) closest, (\d+) visibility\), .*?checksum ([0-9a-f]{16})$",
    re.MULTILINE,
)


def is_black(workload, strip):
    mirrored_strip = min(strip, STRIP_COUNT - 1 - strip)
    return ((workload == "coherent" and mirrored_strip >= STRIP_COUNT // 4)
            or (workload == "interleaved" and mirrored_strip % 2 == 0))


def write_scene(path, workload):
    lines = [
        'LookAt 0 0 1  0 0 0  0 1 0',
        'Camera "perspective" "float fov" [90]',
        'WorldBegin',
        'LightSource "infinite" "rgb L" [0.2 0.2 0.2]',
    ]
    for material, reflectance in (("Black", "0 0 0"), ("Colored", "0.5 0.3 0.1")):
        lines.append(
            f'MakeNamedMaterial "{material}" "string type" "coateddiffuse" '
            f'"rgb reflectance" [{reflectance}] "float roughness" [0.1] '
            '"bool remaproughness" [false] "float eta" [1.5] "float thickness" [0.01]'
        )
    for strip in range(STRIP_COUNT):
        # At z=0 the square camera spans [-1, 1]. Extend only the outer edges.
        left = -2 if strip == 0 else 2 * strip / STRIP_COUNT - 1
        right = 2 if strip + 1 == STRIP_COUNT else 2 * (strip + 1) / STRIP_COUNT - 1
        material = "Black" if is_black(workload, strip) else "Colored"
        lines.extend((
            f'NamedMaterial "{material}"',
            f'Shape "trianglemesh" "point3 P" [{left} -2 0 {right} -2 0 {right} 2 0 {left} 2 0] '
            '"integer indices" [0 1 2 0 2 3]',
        ))
    path.write_text("\n".join((*lines, "WorldEnd", "")), encoding="utf-8")


def run_logged(command, log, **kwargs):
    with log.open("w", encoding="utf-8") as output:
        result = subprocess.run(command, stdout=output, stderr=subprocess.STDOUT, **kwargs)
    if result.returncode:
        raise ValueError(f"{command[0]} exited with {result.returncode}; see {log}")


def capture(executable, scene, destination):
    destination.mkdir()
    log = destination / "capture.log"
    run_count = WARMUP_CAPTURES + MEASURED_CAPTURES
    run_logged(
        [executable, scene, str(EXTENT), str(EXTENT), str(SAMPLES), str(DEPTH), "gpu", str(run_count)],
        log, env={**os.environ, "LUDUS_REFERENCE_BENCHMARK_OUTPUT": str(destination)},
    )
    timings = []
    signatures = set()
    for index, (run, low, high, elapsed, timed, closest, visibility, checksum) in enumerate(
        CAPTURE.findall(log.read_text(encoding="utf-8"))
    ):
        if (int(run), int(low), int(high), int(timed)) != (index, SAMPLES, SAMPLES, SAMPLES):
            raise ValueError(f"{log}: incomplete samples or GPU timestamps")
        elapsed_ms = float(elapsed)
        if elapsed_ms <= 0 or not math.isfinite(elapsed_ms):
            raise ValueError(f"{log}: missing transport time")
        if index >= WARMUP_CAPTURES:
            timings.append(elapsed_ms / SAMPLES)
        signatures.add((closest, visibility, checksum))
    if len(timings) != MEASURED_CAPTURES or len(signatures) != 1:
        raise ValueError(f"{log}: missing captures or inconsistent replay")
    return timings, signatures.pop()


def read_image(destination, workload):
    pixels = array("f")
    pixels.frombytes((destination / "reference-gpu.rgb32f").read_bytes())
    if len(pixels) != EXTENT * EXTENT * 3:
        raise ValueError(f"{destination}: wrong RGB image size")
    boundary_pixels = 0
    for index in range(0, len(pixels), 3):
        red, green, blue = pixels[index:index + 3]
        if not all(math.isfinite(channel) and channel >= 0 for channel in (red, green, blue)):
            raise ValueError(f"{destination}: invalid radiance at pixel {index // 3}")
        column = index // 3 % EXTENT
        strip = column * STRIP_COUNT // EXTENT
        if is_black(workload, strip) != (red == green == blue):
            # Jittered rays close to a shared edge can round onto the neighboring strip.
            if not any(
                is_black(workload, neighbor * STRIP_COUNT // EXTENT) != is_black(workload, strip)
                for neighbor in (column - 1, column + 1) if 0 <= neighbor < EXTENT
            ):
                raise ValueError(f"{destination}: unexpected substrate at pixel {index // 3}")
            boundary_pixels += 1
    if boundary_pixels > EXTENT * EXTENT * MAX_BOUNDARY_PIXEL_FRACTION:
        raise ValueError(f"{destination}: too many pixels have ambiguous substrate at strip boundaries")
    return pixels, boundary_pixels


def compare(base, head):
    # The typed reference comparison uses Euclidean RGB distance per pixel.
    rms = math.sqrt(math.fsum((a - b) ** 2 for a, b in zip(base, head)) / (EXTENT * EXTENT))
    if rms > RADIANCE_RMS_LIMIT:
        raise ValueError(f"raw radiance RMS {rms:g} exceeds {RADIANCE_RMS_LIMIT:g}")
    return rms


def measure(args):
    args.output.mkdir(parents=True)
    executables = {"base": args.base.resolve(), "head": args.head.resolve()}
    summaries = {}
    for workload in WORKLOADS:
        directory = args.output / workload
        directory.mkdir()
        source = directory / "scene.pbrt"
        write_scene(source, workload)
        scene = directory / "cooked"
        run_logged([args.cook.resolve(), "pbrt", source, scene], directory / "cook.log")
        summaries[workload] = {
            "black_hit_proportion": sum(is_black(workload, strip) for strip in range(STRIP_COUNT)) / STRIP_COUNT,
            "cooked_sha256": hashlib.sha256((scene / "scene.luscn").read_bytes()).hexdigest(),
            "pairs": [],
        }

    for block in range(args.blocks):
        # Rotate workload order across blocks and alternate each pair's version order.
        workloads = WORKLOADS[block % len(WORKLOADS):] + WORKLOADS[:block % len(WORKLOADS)]
        for workload in workloads:
            directory = args.output / workload
            order = ("base", "head") if block % 2 == 0 else ("head", "base")
            timings, signatures, images, boundary_pixels = {}, {}, {}, {}
            for variant in order:
                destination = directory / f"{block + 1:02d}-{variant}"
                timings[variant], signatures[variant] = capture(executables[variant], directory / "cooked", destination)
                images[variant], boundary_pixels[variant] = read_image(destination, workload)
            if signatures["base"][:2] != signatures["head"][:2]:
                raise ValueError(f"{directory}: base and head traced different query counts")
            medians = {variant: statistics.median(values) for variant, values in timings.items()}
            reduction = 100 * (medians["base"] - medians["head"]) / medians["base"]
            rms = compare(images["base"], images["head"])
            summaries[workload]["pairs"].append({
                "order": order, "milliseconds_per_transport_dispatch": timings, "medians": medians,
                "paired_reduction_percent": reduction, "radiance_rms": rms,
                "closest_visibility_and_checksum": signatures, "ambiguous_boundary_pixels": boundary_pixels,
            })
            print(f"{workload} pair {block + 1} ({'/'.join(order)}): {medians} ms, "
                  f"{reduction:+.2f}% reduction, RGB RMS {rms:.3g}", flush=True)

    return {
        "target": args.target, "os": platform.platform(), "extent": EXTENT, "samples": SAMPLES,
        "seed": SEED, "depth": DEPTH, "warmup_captures_per_process": WARMUP_CAPTURES,
        "radiance_rms_limit": RADIANCE_RMS_LIMIT, "workloads": summaries,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("base", "head", "cook", "output"):
        parser.add_argument(f"--{name}", required=True, type=Path)
    parser.add_argument("--target", required=True, help="GPU and backend recorded in the results")
    parser.add_argument("--blocks", type=int, default=6)
    args = parser.parse_args()
    if args.blocks < 2:
        parser.error("--blocks must be at least two to measure both version orders")
    args.output = args.output.resolve()
    try:
        report = measure(args)
        (args.output / "results.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
