"""Replay winter over the overhang, open slope and a tree line with the rain trial binaries."""
import argparse
from copy import deepcopy
import json
import math
import os
from pathlib import Path
import subprocess

from verify import COVERED_GROUND, PATHS, difference, make_world, read, require, run_case

# Water-equivalent micrometres/hour × ticks. One millimetre at 60 Hz.
CAPACITY = 216_000_000
SLOPE = (395, 236, 493, 296)


def winter_world(template, tick, *, trees=False, **options):
    world = make_world(template, tick, **options)
    climate = world["climate"]
    for preset in climate["presets"]:
        temperature, precipitation = {1: (21, 0), 2: (5, 40), 3: (0, 120), 4: (-5, 500)}[preset["id"]]
        preset.update(temperature=temperature, precipitation=precipitation, cloudCoverage=0)
    valley = next(s for s in climate["schedules"] if s["id"] == 20)
    valley.update(loopStart=3, entries=[dict(preset=p, hold=h, blend=0)
                                        for p, h in ((2, 30), (3, 60), (4, 450), (1, 1200))])
    objects = {e["id"]: e for e in world["entities"]}

    def box(name, x, y, z, sx, sy, sz, color, angle=0):
        item = deepcopy(objects["ridge"])
        item.update(id=name, name=name)
        item["components"]["transform"].update(x=x, y=y, z=z, sx=sx, sy=sy, sz=sz, rx=angle)
        item["components"]["renderable"].update(zip("rgb", color))
        world["entities"].append(item)

    # Tilt the upward face toward the camera. The right edge of the shelter is at X = 0.
    world["entities"].remove(objects["open"])
    box("slope", 3, 0.52, 0, 4, 0.2, 3.6, (0.22, 0.28, 0.19), 18)
    if trees:
        # A continuous row of crowns fills the same half-open footprint as the roof.
        for name in ("roof", "west", "east", "sill", "lintel", "mullion", "covered"):
            world["entities"].remove(objects[name])
        for index, x in enumerate((-4.5, -3.5, -2.5, -1.5, -0.5)):
            box(f"trunk{index}", x, 1.25, -2, 0.22, 2.5, 0.22, (0.23, 0.13, 0.08))
            box(f"crown{index}", x, 2.7, -0.5, 1, 0.6, 7, (0.09, 0.22, 0.11))
    return world


def check_weather(result):
    tick = result["tick"]
    rain, snow = ((40000, 0) if tick < 30 else (60000, 60000) if tick < 90
                  else (0, 500000) if tick < 540 else (0, 0))
    require((result["outdoor"], result["snowRate"]) == (rain, snow), f"Phase at {tick}")
    require(result["fraction"] == (snow / (rain + snow) if rain + snow else 0), f"Particle mix at {tick}")
    require((result["exposure"], result["exposedSnow"]) == ((0, 0) if result["x"] < 0 else (rain, snow)),
            f"Shelter at {tick}")
    mixed = 60000 * max(0, min(tick, 90) - 30)
    incoming = mixed + 500000 * max(0, min(tick, 540) - 90)
    thaw = 200000 * max(0, tick - 540)
    ground = max(0, min(CAPACITY, incoming) - thaw)
    require(result["snow"] == ground and abs(result["cover"] - ground / CAPACITY) < 1e-6,
            f"Ground water equivalent at {tick}")
    # The moving receiver is strictly under the eave during ticks [106, 195).
    received = incoming - 500000 * max(0, min(tick, 195) - 106)
    require(result["melted"] == min(received, CAPACITY, thaw), f"Thaw at {tick}")
    require(result["overflow"] == max(0, received - CAPACITY), f"Overflow at {tick}")
    require(result["carriedSnow"] + result["melted"] + result["overflow"] == received, f"Water balance at {tick}")


def pass_costs(root):
    # The players time the same ordered raster passes under the graph node's name.
    editor = read(root / "editor/timings.json")
    names = editor["pass_names"]
    costs = {}
    for path in PATHS:
        if path == "editor":
            rows = editor["pass_ms"]
        else:
            samples = read(root / path / "timings.json")["samples"]
            rows = [[ns / 1e6 for name, ns in sample["rasterNs"] if name != "Play composite"]
                    for sample in samples]
        require(all(len(row) == len(names) for row in rows), f"Unexpected pass order in {root / path}")
        costs[path] = {}
        for name in ("Deferred/Lighting", "Deferred/Overlays"):
            if name in names:
                values = sorted(row[names.index(name)] for row in rows)
                costs[path][name] = values[math.ceil(0.95 * len(values)) - 1]
    return costs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("editor", "play", "package", "output"):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    template = args.output / "template.json"
    if not template.exists():
        subprocess.run([args.editor, "[.rain-project]"], check=True,
                       env=dict(os.environ, LUDUS_RAIN_PROJECT=str(template)))
    cases = {f"{scene}-{tick}": (tick, dict(trees=scene == "trees", budget=0))
             for scene in ("roof", "trees") for tick in (0, 60, 120, 530, 1080, 1620)}
    cases.update(full=(530, {}), reduced=(530, dict(budget=64, texture=True)),
                 window=(530, dict(window=True)), still=(530, dict(wind=0)), mixed=(60, {}))
    results = {}
    for name, (tick, options) in cases.items():
        results[name] = run_case(args, name, winter_world(read(template), tick, **options))
        check_weather(results[name]["play"])
        (args.output / "results.json").write_text(json.dumps(results, indent=2))
    costs = {name: pass_costs(args.output / name) for name in cases}
    (args.output / "pass-p95-ms.json").write_text(json.dumps(costs, indent=2))
    for path in PATHS:
        reference = results["roof-530"][path]
        for name, count in (("full", 1024), ("reduced", 64), ("window", 1024), ("still", 1024)):
            require(results[name][path] == {**reference, "candidates": count,
                                            "sha256": results[name][path]["sha256"],
                                            "p95_ms": results[name][path]["p95_ms"]}, f"State changed for {name}")
        for name, control in (("full", "roof-530"), ("reduced", "roof-530"), ("still", "full"),
                              ("mixed", "roof-60")):
            require(difference(args.output, name, control, path) > 0, f"Missing particle response in {name}")
        for scene in ("roof", "trees"):
            dry, full, half, bare = (f"{scene}-{t}" for t in (0, 530, 1080, 1620))
            require(difference(args.output, full, dry, path, COVERED_GROUND) == 0, f"Snow under {scene}")
            require(difference(args.output, full, dry, path, SLOPE) >
                    difference(args.output, half, dry, path, SLOPE) > 0, f"Missing slope thaw beside {scene}")
            require(difference(args.output, bare, dry, path, SLOPE) == 0, f"Residual snow beside {scene}")


if __name__ == "__main__":
    main()
