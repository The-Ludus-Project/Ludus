#!/usr/bin/env python3
"""Replay the overhang and window route with an Editor build and an installed rain player. Requires Pillow."""
import argparse
from copy import deepcopy
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import subprocess

from PIL import Image, ImageChops, ImageStat

# Interior patches at the two fixed camera poses. Stay clear of projected silhouettes.
WINDOW_SKY = (270, 123, 461, 180)
DRY_CONTROL = (120, 208, 156, 247)
OPEN_CONTROL = (389, 210, 421, 244)
TOP_TO_FRONT = (389, 201, 421, 206)
MAX_EDGE_CHANGE = 8  # 8-bit linear RGB codes, slightly above 3% of full scale.
OPEN_GROUND = (365, 270, 595, 346)
COVERED_GROUND = (110, 270, 220, 339)

WIDTH, HEIGHT = 640, 360
TICKS = (0, 30, 45, 90, 105, 106, 120, 180, 195, 196, 210, 270, 510, 750)
ROOF = dict(west=-5, east=0, north=-4, south=3, height=3)
PATHS = ("editor", "play", "sdk")


def require(condition, reason):
    if not condition:
        raise RuntimeError(reason)


def make_world(template, tick, *, budget=1024, window=False, texture=False, wind=-4, porosity=1):
    world = deepcopy(template)
    world.pop("earth_observer")  # The fixed directional light replaces the animated Earth Sun.
    climate = world["climate"]
    # No gust or local sources. A constant crosswind makes the eave intersections analytic.
    climate.pop("wind")
    climate["version"] = 1
    for preset in climate["presets"]:
        preset["groundWind"] = [wind, 0, 0]
        preset["cloudWind"] = [0, 0, 0]
        # Identical cloud and photometry controls throughout the material comparison.
        preset.update(cloudCoverage=0.1, cloudType=0.5, cloudDensity=0.85,
                      humidity=0.65, temperature=18)
    valley = next(s for s in climate["schedules"] if s["id"] == 20)
    valley.update(loopStart=0, entries=[dict(preset=p, hold=h, blend=0)
                                      for p, h in ((1, 15), (2, 15), (4, 240), (1, 600))])
    world["weather_start"] = dict(version=1, tick=tick, preset=0, region=0)
    world["rain"] = dict(roof=ROOF, groundY=0, particles=budget, heightMap=texture, porosity=porosity)
    entities = {e["id"]: e for e in world["entities"]}
    sky = next(e for e in entities.values() if "atmosphere" in e["components"])
    sky["components"]["atmosphere"]["sun"] = "sun"
    # A low Sun shines through the open front onto both control cubes.
    entities["sun"]["components"]["transform"].update(rx=-17, ry=14)
    entities["sun"]["components"]["light"]["intensity"] = 5.5
    spawn = entities["entrance"]
    spawn["components"]["transform"].update(x=-2.5 if window else 0.75, z=1 if window else 3.8)
    world["entities"] = [entities["floor"], entities["sun"], sky, spawn]

    def box(name, x, y, z, sx, sy, sz, color=(0.45, 0.55, 0.65)):
        entity = deepcopy(entities["wall.left"])
        entity.update(id=name, name=name)
        entity["components"]["transform"].update(x=x, y=y, z=z, sx=sx, sy=sy, sz=sz)
        entity["components"]["renderable"].update(zip("rgb", color))
        world["entities"].append(entity)

    box("ridge", 0, 0.72, -9, 20, 1.44, 0.6, (0.19, 0.28, 0.36))
    box("roof", -2.5, 2.9, -0.5, 5, 0.2, 7)
    box("west", -4.9, 1.4, -3.9, 0.2, 2.8, 0.2)
    box("east", -0.1, 1.4, -3.9, 0.2, 2.8, 0.2)
    box("sill", -2.5, 0.35, -3.9, 5, 0.7, 0.2)
    box("lintel", -2.5, 2.65, -3.9, 5, 0.3, 0.2)
    box("mullion", -3.4, 1.6, -3.9, 0.12, 1.8, 0.2)
    x = 1 - 2 * max(0, min(30, tick - 90, 210 - tick)) / 30
    for name, position, depth in (("moving", x, -3), ("covered", -2.2, -2), ("open", 2.2, -2)):
        box(name, position, 0.8, depth, 0.8, 0.8, 0.8, (0.64, 0.38, 0.18))
    return world


def read(path):
    return json.loads(path.read_text())


def report(folder):
    timing = read(folder / "timings.json")
    if "samples" in timing:
        frames = [sample["frameNs"] / 1e6 for sample in timing["samples"]]
        image = Image.frombytes("RGBA", (WIDTH, HEIGHT), (folder / "frame.rgba").read_bytes()).convert("RGB")
        image.save(folder / "frame.png")
    else:
        frames = timing["gpu_frame_ms"]
        image = Image.open(folder / "frame.png").convert("RGB")
    require(len(frames) >= 20 and min(frames) > 0, f"{folder} lacks valid GPU timestamps")
    require(image.size == (WIDTH, HEIGHT), f"Unexpected extent in {folder}")
    return dict(p95_ms=sorted(frames)[math.ceil(0.95 * len(frames)) - 1], frames=len(frames),
                sha256=hashlib.sha256(image.tobytes()).hexdigest(), **read(folder / "rain.json"))


def run_case(args, name, world):
    root = args.output / name
    project = root / "assets"
    project.mkdir(parents=True, exist_ok=True)
    source = project / "rain.world.json"
    data = json.dumps(world, indent=2)
    require(not source.exists() or source.read_text() == data, f"Use a new folder for the changed {name} World")
    source.write_text(data)
    snapshot = root / "world.luplay"
    graph = root / "linear.lurgrt"
    shutil.copyfile(args.package / "share/rain-world/linear.lurgrt", graph)
    results = {}
    for path in PATHS:
        folder = root / path
        timings = folder / "timings.json"
        if not timings.exists():
            folder.mkdir(exist_ok=True)
            print(name, path, flush=True)
            if path == "editor":
                env = dict(os.environ, LUDUS_RASTER_BENCHMARK_PROJECT=str(root),
                           LUDUS_RASTER_BENCHMARK_WORLD=source.name, LUDUS_RASTER_BENCHMARK_OUTPUT=str(timings),
                           LUDUS_RASTER_BENCHMARK_IMAGE=str(folder / "frame.png"),
                           LUDUS_RASTER_BENCHMARK_RAIN=str(snapshot), LUDUS_RASTER_BENCHMARK_RUNTIME=str(graph))
                command = [args.editor, "[.raster-mesh-light-benchmark]"]
            else:
                env = os.environ
                executable = args.play if path == "play" else args.package / "bin/rain_player"
                command = [executable, root, "--rain-trial", folder, str(WIDTH), str(HEIGHT)]
            subprocess.run(command, check=True, env=env)
        results[path] = report(folder)
    require(results["sdk"] == {**results["play"], "p95_ms": results["sdk"]["p95_ms"]},
            f"Installed player differs from Play at {name}")
    require(results["editor"]["sha256"] == results["play"]["sha256"], f"Editor RGB differs from Play at {name}")
    for key in read(root / "editor/rain.json"):
        require(results["editor"][key] == results["sdk"][key], f"{name} differs in {key}")
    return results


def compare_frames(output, first, second, path, patch=None):
    def frame(name):
        return Image.open(output / name / path / "frame.png").convert("RGB")
    image = ImageChops.difference(frame(first), frame(second))
    if patch:
        image = image.crop(patch)
    return ImageStat.Stat(image)


def difference(output, first, second, path, patch=None):
    return sum(compare_frames(output, first, second, path, patch).mean) / 3


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("editor", "play", "package", "output"):
        parser.add_argument(arg, type=Path)
    parser.add_argument("--case", action="append", help="Run a subset for diagnosis")
    args = parser.parse_args()
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    template = args.output / "template.json"
    if not template.exists():
        subprocess.run([args.editor, "[.rain-project]"], check=True,
                       env=dict(os.environ, LUDUS_RAIN_PROJECT=str(template)))
    cases = {f"{tick}-{budget}": (tick, dict(budget=budget)) for tick in TICKS for budget in (0, 1024)}
    for window in (False, True):
        for wind in (0, -4):
            for texture in (False, True):
                cases[f"eave-{int(window)}-{wind}-{int(texture)}"] = (90, dict(window=window, wind=wind, texture=texture))
    cases["window-off"] = (90, dict(window=True, budget=0))
    cases["hard"] = (90, dict(porosity=0, budget=0))
    results = {}
    for name in args.case or cases:
        tick, options = cases[name]
        results[name] = run_case(args, name, make_world(read(template), tick, **options))
        (args.output / "results.json").write_text(json.dumps(results, indent=2))
    if args.case:
        return
    for path in PATHS:
        for tick in TICKS:
            off, on = (results[f"{tick}-{budget}"][path] for budget in (0, 1024))
            for key in ("x", "outdoor", "exposure", "film", "material", "ground"):
                require(off[key] == on[key], f"Particles changed {key} at {tick}")
            require(off["candidates"] == 0 and on["candidates"] == (1024 if 30 <= tick < 270 else 0),
                    f"Unexpected particle count at {tick}")
            require(on["outdoor"] == (40000 if 30 <= tick < 270 else 0), f"Unexpected outdoor rate at {tick}")
            require(on["exposure"] == (0 if on["x"] < 0 else on["outdoor"]), "Eave mismatch")
            require(abs(on["material"] - on["film"] / 1e9) < 1e-6, "Material did not receive the stored film")
        trace = {t: results[f"{t}-0"][path] for t in TICKS}
        require(trace[105]["film"] == trace[106]["film"] > trace[180]["film"] > trace[195]["film"] > 0,
                "Expected retained wetness and then drainage under cover")
        require(trace[196]["film"] > trace[195]["film"], "Re-exposure did not resume accumulation")
        require(trace[270]["ground"] > trace[510]["ground"] > trace[750]["ground"] == 0, "Drying failed")
        require(difference(args.output, "0-0", "30-0", path) == 0, "Dry material changed on the first rainy tick")
        require(difference(args.output, "90-0", "90-1024", path) > 0, "Missing rain ribbons")
        require(difference(args.output, "90-0", "hard", path) > 0, "Missing porous response")
        require(difference(args.output, "750-0", "0-0", path) == 0, "Drying did not restore the original frame")
        for patch in (OPEN_GROUND, OPEN_CONTROL):
            require(difference(args.output, "90-0", "270-0", path, patch) > 0, "Missing ripple or streak response")
            require(difference(args.output, "270-0", "750-0", path, patch) > 0, "Missing wet film at cessation")
        # Both frames are saturated. Subtract the static edge so an ordinary change of face normal is not a seam.
        edge = compare_frames(args.output, "90-0", "270-0", path, TOP_TO_FRONT)
        require(max(high for _, high in edge.extrema) <= MAX_EDGE_CHANGE, "Visible discontinuity at the top edge")
        for patch in (COVERED_GROUND, DRY_CONTROL):
            require(difference(args.output, "0-0", "90-0", path, patch) == 0, "Rain reached a sheltered control")
        sky = Image.open(args.output / "window-off" / path / "frame.png").convert("RGB").crop(WINDOW_SKY)
        red, _, blue = ImageStat.Stat(sky).mean
        require(blue > red > 0, "Missing blue sky through the window")
        require(difference(args.output, "window-off", "eave-1--4-0", path, WINDOW_SKY) > 0,
                "No outdoor rain through the window")
        for name in (key for key in cases if key.startswith("eave-") or key == "window-off"):
            for key in ("exposure", "film", "ground", "material"):
                require(results[name][path][key] == trace[90][key], f"{name} changed {key} at the same position")
        require(difference(args.output, "270-0", "270-1024", path) == 0, "Residual drops at cessation")


if __name__ == "__main__":
    main()
