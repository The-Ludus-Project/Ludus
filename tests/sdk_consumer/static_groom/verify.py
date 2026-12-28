"""Compare the paired Hair Curls means. Run in the directory containing the saved World and both captures."""
from __future__ import annotations

import json
import math
import statistics
import struct
from pathlib import Path

WIDTH, HEIGHT = 32, 4
SEEDS = (7, 31, 73, 103)
PIXEL = struct.Struct("=12f")  # RGB triples for total, primary escape, one strand and multiple distinct strands
REGIONS = {"core": range(12, 20), "left rim": range(3, 12), "right rim": range(20, 29)}
CHANNELS = ("total", "escape", "single", "cross")
Frame = list[tuple[float, ...]]


def read(path: Path) -> Frame:
    data = path.read_bytes()
    if len(data) != WIDTH * HEIGHT * PIXEL.size:
        raise ValueError(f"{path}: recapture the complete {WIDTH} x {HEIGHT} image")
    pixels = list(PIXEL.iter_unpack(data))
    for index, pixel in enumerate(pixels):
        if any(not math.isfinite(value) or value < 0 for value in pixel):
            raise ValueError(f"{path}: invalid radiance at pixel {index}")
        for component in range(3):
            if abs(pixel[component] - sum(pixel[component + 3::3])) > 2e-6:
                raise ValueError(f"{path}: contributions do not sum to radiance at pixel {index}")
    return pixels


def average(frames: list[Frame]) -> Frame:
    return [tuple(map(statistics.fmean, zip(*pixel))) for pixel in zip(*frames)]


def profiles(frame: Frame, columns: range, component: int) -> list[float]:
    return [statistics.fmean(frame[y * WIDTH + x][component] for y in range(HEIGHT)) for x in columns]


def width(profile: list[float], pitch: float) -> float:
    """Equivalent rectangular width, less sensitive to separated peaks than an outermost crossing."""
    if max(profile) <= 0:
        raise ValueError("No distinct-strand highlight in the selected region")
    return pitch * sum(profile) / max(profile)


def compare(directory: Path) -> None:
    world = json.loads((directory / "lock.world.json").read_bytes())
    if world != json.loads(Path(__file__).with_name("lock.world.json").read_bytes()):
        raise ValueError("Restore the Hair Curls comparison World before measuring the locked profile")
    if json.loads((directory / "saved.world.json").read_bytes()) != world:
        raise ValueError("The reopened World differs from the SDK input")
    pitch = world["staticGroom"]["camera"]["span"] / HEIGHT
    frames: dict[str, list[Frame]] = {}
    for backend in ("cpu", "gpu"):
        frames[backend] = []
        for seed in SEEDS:
            suffix = f"-{backend}-{seed}.raw"
            editor = read(directory / ("editor" + suffix))
            sdk = read(directory / ("sdk" + suffix))
            if editor != sdk:
                raise ValueError(f"SDK and Editor disagree on {backend} seed {seed}")
            frames[backend].append(editor)
    cpu = average(frames["cpu"])
    gpu = average(frames["gpu"])
    for channel, name in enumerate(CHANNELS):
        differences = [abs(a[i] - b[i]) for a, b in zip(cpu, gpu) for i in range(3 * channel, 3 * channel + 3)]
        mean = statistics.fmean(differences)
        print(f"{name} absolute RGB difference, mean {mean:.6f}, maximum {max(differences):.6f}")
        if mean > 0.005 or max(differences) > 0.05:
            raise ValueError(f"CPU/GPU mismatch in {name}, inspect the per-seed means")
    for region, columns in REGIONS.items():
        for backend, runs in frames.items():
            frame = average(runs)
            single = statistics.fmean(profiles(frame, columns, 6))
            cross = profiles(frame, columns, 9)
            rgb = [statistics.fmean(profiles(frame, columns, i)) for i in range(9, 12)]
            if single <= 0 or min(rgb) <= 0:
                raise ValueError(f"Missing single- or multiple-strand signal for {backend} in {region}")
            per_seed = [statistics.fmean(profiles(run, columns, 9)) for run in runs]
            error = statistics.stdev(per_seed) / math.sqrt(len(runs))
            print(f"{region} {backend}: cross RGB {rgb}, single red {single:.6f}, "
                  f"cross share {rgb[0] / (single + rgb[0]):.3%}, red SE {error:.6f}, "
                  f"width {width(cross, pitch):.6f} m")
            for n in (1, 2, 4):
                profile = profiles(average(runs[:n]), columns, 9)
                print(f"  {64 * n} spp: red {statistics.fmean(profile):.6f}, width {width(profile, pitch):.6f} m")
        for i in range(6, 12):
            if abs(statistics.fmean(profiles(cpu, columns, i)) -
                   statistics.fmean(profiles(gpu, columns, i))) > 0.005:
                raise ValueError(f"CPU/GPU region mismatch in {region}, component {i}")


if __name__ == "__main__":
    compare(Path.cwd())
