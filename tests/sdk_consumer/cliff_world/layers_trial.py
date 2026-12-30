"""Time layered terrain against its baked surface on Metal or Vulkan. See docs/modules/graphics/terrain.md."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

from verify import ADDED_RASTER_MS, capture, compare, summarize

WORLDS = ("baked", "planar", "cliff", "layers", "layers-wide")
METAL_EXTENT = (1280, 960)
VULKAN_EXTENT = (1280, 720)
MAX_LAYER_BYTES = 10 * 1024 * 1024
MAX_AREA_INCREASE = 0.10
METAL_FRAME_MS = 16.67


def play_command(apps, snapshot, metal):
    if metal:
        player = apps / "editor/ludus_editor.app/Contents/MacOS/ludus_first_person_player"
        return [player, snapshot / "world.luplay", (snapshot / "spawn.txt").read_text()]
    return [apps / "first_person_player/ludus_terrain_player_trial", snapshot]


def package_command(player, snapshot, metal):
    if not metal:
        return [player, snapshot]
    # Stage a self-contained application, as in the Lagazuoi trial.
    contents = snapshot / "Cliff.app/Contents"
    shutil.copytree(player / "Contents", contents)
    assets = contents / "Resources"
    assets.mkdir(exist_ok=True)
    shutil.copyfile(snapshot / "world.luplay", assets / "world.luplay")
    return [contents / "MacOS/cliff_player", assets]


def check_run(reports, residency, metal):
    """Compare like-for-like GPU submissions. Keep timing misses in the evidence."""
    expected = METAL_EXTENT if metal else VULKAN_EXTENT
    baked = reports["baked"]
    for world in WORLDS:
        report = reports[world]
        if (report["width"], report["height"]) != expected:
            raise ValueError(f"{world}: expected {expected} physical pixels, got {report['width']}x{report['height']}")
        if any(report[key] != baked[key] for key in ("passes", "passCount")):
            raise ValueError(f"{world}: GPU passes differ from baked")
        if world != "baked":
            report["layerBytes"] = sum(residency[world][key] for key in
                                       ("colorAtlasBytes", "surfaceAtlasBytes", "controlBytes"))
            if not 0 < report["layerBytes"] <= MAX_LAYER_BYTES:
                raise ValueError(f"{world}: layer residency or replacement exceeds 10 MiB")
        report["addedRasterMs"] = report["rasterMs"] - baked["rasterMs"]
        if metal:
            report["withinFrameLimit"] = report["frameMs"] <= METAL_FRAME_MS
            if world not in ("baked", "layers-wide"):
                report["withinAddedLimit"] = report["addedRasterMs"] <= ADDED_RASTER_MS
    wide = reports["layers-wide"]
    wide["areaIncrease"] = wide["rasterMs"] / reports["layers"]["rasterMs"] - 1
    wide["withinAreaLimit"] = wide["rasterMs"] <= (1 + MAX_AREA_INCREASE) * reports["layers"]["rasterMs"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--platform", default="cocoa" if sys.platform == "darwin" else
                        os.environ.get("QT_QPA_PLATFORM", "offscreen"),
                        help="cocoa measures the Metal viewport, xcb or wayland captures the Vulkan viewport")
    parser.add_argument("--packaged-player", type=Path,
                        help="installed Cliff.app on macOS or cliff_player on Linux")
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")
    metal = args.platform == "cocoa"
    output = args.output.resolve()
    output.mkdir(parents=True)
    apps = args.build.resolve() / "apps"
    results = []
    frames = {}
    # Interleave the Worlds, so a slow clock or thermal change affects each of them.
    for run in range(args.runs):
        root = output / f"viewport-{run}" if metal else output
        reports = {"play": {}}
        if metal or run == 0:
            root.mkdir(exist_ok=True)
            subprocess.run([apps / "editor/ludus_editor_tests", "[.terrain-layers-trial]"], check=True, cwd=root,
                           env=dict(os.environ, QT_QPA_PLATFORM=args.platform, LUDUS_TERRAIN_LAYERS_TRIAL=str(root)))
        residency = json.loads((root / "residency.json").read_bytes())
        if metal:
            reports["viewport"] = {world: summarize(json.loads((root / f"viewport-{world}-project.json").read_bytes()))
                                   for world in WORLDS}
        for world in WORLDS:
            snapshot = root / world
            extent = () if metal else VULKAN_EXTENT
            frame, report = capture(play_command(apps, snapshot, metal), output / f"run-{run}-{world}", extent)
            if frames.setdefault(world, frame) != frame:
                raise RuntimeError(f"{world} drew different pixels in run {run}")
            reports["play"][world] = report
            if args.packaged_player is not None and (metal or run == 0):
                command = package_command(args.packaged_player.resolve(), snapshot, metal)
                packaged, release = capture(command, output / f"packaged-{run}-{world}", extent)
                release["maxCode"] = compare(frame, packaged)
                reports.setdefault("packaged", {})[world] = release
        if len({frames[world] for world in WORLDS[:-1]}) != len(WORLDS) - 1:
            raise RuntimeError("Two terrain profiles drew identical frames")
        for mode, measurements in reports.items():
            check_run(measurements, residency, metal)
            for world, report in measurements.items():
                if mode != "viewport" and report["checkedReplacement"] is not (world != "baked"):
                    raise RuntimeError(f"{mode} {world}: missing or unexpected replacement check")
                results.append(dict(run=run, mode=mode, world=world, **report))
                print(f"run {run} {mode} {world:12} frame {report['frameMs']:.3f} ms  "
                      f"raster {report['rasterMs']:.3f} ms  added {report['addedRasterMs']:+.3f} ms", flush=True)
        (output / "results.json").write_text(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
