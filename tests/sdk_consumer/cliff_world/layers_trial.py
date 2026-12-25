"""Time layered terrain against its baked surface on Vulkan. See docs/modules/graphics/terrain.md."""
import argparse
import json
import os
from pathlib import Path
import subprocess

from verify import capture, compare

WORLDS = ("baked", "planar", "cliff", "layers", "layers-wide")
EXTENT = (1280, 720)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--platform", default=os.environ.get("QT_QPA_PLATFORM", "offscreen"),
                        help="xcb or wayland also captures the live viewport")
    parser.add_argument("--packaged-player", type=Path,
                        help="cliff_player built from this directory against an installed SDK")
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True)
    apps = args.build.resolve() / "apps"
    player = apps / "first_person_player/ludus_terrain_player_trial"
    subprocess.run([apps / "editor/ludus_editor_tests", "[.terrain-layers-trial]"], check=True, cwd=output,
                   env=dict(os.environ, QT_QPA_PLATFORM=args.platform, LUDUS_TERRAIN_LAYERS_TRIAL=str(output)))
    results = []
    frames = {}
    # Interleave the Worlds, so a slow clock or thermal change affects each of them.
    for run in range(args.runs):
        for world in WORLDS:
            frame, report = capture([player, output / world], output / f"run-{run}-{world}", EXTENT)
            if frames.setdefault(world, frame) != frame:
                raise RuntimeError(f"{world} drew different pixels in run {run}")
            results.append(dict(run=run, world=world, **report))
            if run == 0 and args.packaged_player is not None:
                packaged, _ = capture([args.packaged_player.resolve(), output / world], output / f"packaged-{world}",
                                      EXTENT)
                print(f"packaged player {world}: peak channel difference {compare(frame, packaged)}")
            print(f"run {run} {world:12} frame {report['frameMs']:.3f} ms  raster {report['rasterMs']:.3f} ms")
    if len({tuple(result["passes"]) for result in results}) != 1:
        raise RuntimeError("A World added or removed a raster pass")
    if len(set(frames.values())) < len(WORLDS) - 1:
        raise RuntimeError("Two terrain profiles drew identical frames")
    (output / "results.json").write_text(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
