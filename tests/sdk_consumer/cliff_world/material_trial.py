"""Qualify the Lagazuoi rule cook against the game's winter atlas. See docs/modules/content/terrain.md."""
import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
import zlib

from verify import capture

# Thanks to Tarquini et al., TINITALY 1.1, INGV 2023, https://doi.org/10.13127/tinitaly/1.1
# (CC BY 4.0). Crop both inputs at the summit and subtract the local elevation datum.
SIDE = 1801
START = 888
COUNT = 25
DATUM = 2636


def prepare(assets, output):
    dem = zlib.decompress((assets / "lagazuoi-region.f32le.zlib").read_bytes())
    if len(dem) != SIDE * SIDE * 4:
        raise ValueError("Expected the 1801-square Lagazuoi region DEM")
    rows = [[sample - DATUM for sample in struct.unpack_from(f"<{COUNT}f", dem, 4 * (row * SIDE + START))]
            for row in range(START, START + COUNT)]
    source = dict(rows=rows, spacingMetres=10, cellsPerPage=6, quantumMetres=1 / 1024)
    (output / "dem.json").write_text(json.dumps(source))
    scene = json.loads((assets / "lagazuoi-winter-environment.gltf").read_bytes())
    view = scene["bufferViews"][scene["images"][0]["bufferView"]]
    buffer = assets / scene["buffers"][view["buffer"]]["uri"]
    with buffer.open("rb") as data:
        data.seek(view.get("byteOffset", 0))
        (output / "atlas.png").write_bytes(data.read(view["byteLength"]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("assets", type=Path)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True)
    prepare(args.assets, output)
    apps = args.build.resolve() / "apps"
    editor = apps / "editor/ludus_editor_tests"
    player = apps / "first_person_player/ludus_terrain_player_trial"
    subprocess.run([editor, "[.terrain-material-trial]"], check=True, cwd=output,
                   env=dict(os.environ, QT_QPA_PLATFORM="offscreen", LUDUS_TERRAIN_TRIAL=str(output)))
    print((output / "metrics.json").read_text())
    for mode in ("baked", "rules"):
        capture([player, output / mode], output / f"run-{mode}")
    for first, second in (("editor-baked.png", "editor-rules.png"), ("run-baked/frame.png", "run-rules/frame.png")):
        if (output / first).read_bytes() == (output / second).read_bytes():
            raise ValueError(f"Identical captures at {first} and {second}")


if __name__ == "__main__":
    main()
