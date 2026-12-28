"""Replay the equal-width rectangle from the anisotropic LTC trial through the Metal World fixture."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import subprocess

from fixture import rectangle

# Odd extent places one pixel exactly on the reference ray. Scale the unit panel
# to resolve the dim grazing control in the linear RGBA8 export, then undo it.
EXTENT = 161
RADIANCE = 32
# Frozen CPU LookupSpecularLtc + FoundationMath polygon integrals (table v2).
# Comparing only the two GPU callers would miss a simultaneous table change.
EXPECTED = {0: 0.0222683, 45: 0.00647092, 75: 0.00238051}


def write_scene(directory, degrees):
    source = directory / "source"
    source.mkdir(parents=True)
    theta = math.radians(degrees)
    scene = dict(
        format="ludus.scene",
        version=1,
        name=f"Metal limit {degrees}",
        camera=dict(
            eye=[0, 0.5 * math.sin(theta), 0.5 * math.cos(theta)],
            target=[0, 0, 0],
            up=[0, 1, 0],
            vertical_fov_degrees=40,
        ),
        materials=[
            dict(name="White", model="metallic_roughness", base_color=[1] * 3, metallic=1, roughness=0.5),
            dict(name="Panel", model="diffuse", base_color=[0] * 3,
                 emission=dict(radiance=[RADIANCE] * 3, two_sided=False)),
        ],
        objects=[
            rectangle("Receiver", "White", -2, 2, -2, 2, lambda y: 0),
            rectangle("Emitter", "Panel", 0.5, 0.9, -0.2, 0.2, lambda y: 1, True),
        ],
    )
    (source / "shadow.luscene.json").write_text(json.dumps(scene, indent=2) + "\n")


def compare(directory, expected):
    world = (directory / "viewport.rgba").read_bytes()
    standalone = (directory / "sdk.rgba").read_bytes()
    if len(world) != EXTENT * EXTENT * 4 or standalone != world:
        raise ValueError(f"{directory}: incomplete or different SDK and World pixels")
    center = (EXTENT * EXTENT // 2) * 4
    rgb = list(world[center:center + 3])
    if any(abs(channel - expected * RADIANCE * 255) > 1 for channel in rgb):
        raise ValueError(f"{directory}: center {rgb} differs from CPU table prediction {expected * RADIANCE * 255}")
    return dict(expected=expected, rgb=rgb, unit_response=rgb[0] / (RADIANCE * 255),
                scene_sha256=hashlib.sha256((directory / "scene.luscn").read_bytes()).hexdigest(),
                frame_sha256=hashlib.sha256(world).hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("graph", type=Path)
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--sdk", type=Path, required=True)
    arguments = parser.parse_args()
    output = arguments.output.resolve()
    output.mkdir(parents=True)
    cases = output / "worlds"
    for degrees in EXPECTED:
        write_scene(cases / str(degrees), degrees)
    graph = shutil.copy2(arguments.graph, output / "linear.lurgrt")
    app = shutil.copy2(arguments.sdk, output / "capture")
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen", LUDUS_SHADOW_CASES=str(cases),
               LUDUS_SHADOW_GRAPH=str(graph), LUDUS_SHADOW_EXTENT=str(EXTENT))
    subprocess.run([arguments.editor.resolve(), "[.mesh-shadow-world]"], env=env, cwd=output, check=True)
    report = {}
    for degrees, expected in EXPECTED.items():
        directory = cases / str(degrees)
        subprocess.run([app, graph, str(EXTENT)], cwd=directory, check=True)
        report[degrees] = compare(directory, expected)
    (output / "results.json").write_text(json.dumps(report, indent=2) + "\n")
    print(report)


if __name__ == "__main__":
    main()
