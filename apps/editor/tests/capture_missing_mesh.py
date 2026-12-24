"""Record three selected-World controls and give reviewers only the shuffled native bundles."""

import argparse
import base64
import json
import os
from pathlib import Path
import secrets
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts/python"))
from ludus_tools import graphics_capture as capture
from ludus_tools.errors import ToolingError

WORLD = "panel.world.json"
CONTROLS = {"visible": 0.25, "rejected": 0.75, "omitted": None}


def make_panel(cutoff):
    """Keep the backing quad first. The only three-index draw has constant alpha 0.5."""
    data = bytearray()
    views = []
    accessors = []
    materials = []
    meshes = []
    nodes = []

    def vectors(values):
        start = len(data)
        for value in values:
            data.extend(struct.pack("<3f", *value))
        views.append(dict(buffer=0, byteOffset=start, byteLength=len(data) - start, target=34962))
        accessors.append(dict(bufferView=len(views) - 1, componentType=5126, count=len(values), type="VEC3",
                              min=list(map(min, zip(*values))), max=list(map(max, zip(*values)))))
        return len(accessors) - 1

    def surface(name, points, color, **coverage):
        index = len(nodes)
        attributes = {"POSITION": vectors(points), "NORMAL": vectors([(0, 0, 1)] * len(points))}
        materials.append(dict(name=name, emissiveFactor=color[:3],
                              pbrMetallicRoughness=dict(baseColorFactor=color, metallicFactor=0), **coverage))
        meshes.append(dict(primitives=[dict(attributes=attributes, material=index)]))
        nodes.append(dict(name=name, mesh=index))

    surface("Backing", [(-3, 0, -4), (3, 0, -4), (3, 4, -4),
                        (-3, 0, -4), (3, 4, -4), (-3, 4, -4)], [0, 1, 0, 1])
    if cutoff is not None:
        surface("Panel", [(-0.8, 0.9, -2), (0.8, 0.9, -2), (0, 2.4, -2)],
                [1, 0, 0, 0.5], alphaMode="MASK", alphaCutoff=cutoff)
    uri = "data:application/octet-stream;base64," + base64.b64encode(data).decode()
    return dict(asset=dict(version="2.0"), scene=0, scenes=[dict(nodes=list(range(len(nodes))))],
                nodes=nodes, meshes=meshes, materials=materials, buffers=[dict(uri=uri, byteLength=len(data))],
                bufferViews=views, accessors=accessors)


def write_project(project, cutoff):
    project.mkdir()
    world = json.loads((ROOT / "tests/fixtures/first_play/first-play.world.json").read_bytes())
    world["entities"] = [e for e in world["entities"] if e["id"] in ("floor", "sun", "entrance")]
    (project / WORLD).write_bytes(capture.encode(world))
    (project / "panel.gltf").write_bytes(capture.encode(make_panel(cutoff)))
    # The v1 CMake descriptor opens the project. Built-in Play uses the native player without a project build.
    descriptor = dict(version=1, name="panel", provider="cmake", source_dir=".", preset="linux-clang-development",
                      target="app", run=dict(cwd=".", args=[]))
    (project / "ludus.project.json").write_bytes(capture.encode(descriptor))


def record(executable, project, standalone):
    roles = {"EditorViewport", "Standalone" if standalone else "HostedProducer"}
    environment = dict(os.environ, QT_QPA_PLATFORM="cocoa", MTL_CAPTURE_ENABLED="1",
                       LUDUS_PLAY_CAPTURE_PROJECT=str(project), LUDUS_PLAY_CAPTURE_WORLD=WORLD,
                       LUDUS_PLAY_CAPTURE_SPAWN="entrance", LUDUS_MESH_CAPTURE_STANDALONE=str(int(standalone)))
    subprocess.run([executable, "[.missing-mesh-capture]"], cwd=project, env=environment, check=True, timeout=1800)
    results = {}
    producers = set()
    for path in (project / "out/captures").rglob("*.manifest.json"):
        _, manifest, _ = capture.read_native_manifest(path)
        role = manifest["targetRole"]
        if (role not in roles or role in results or manifest["world"] != WORLD or manifest["backend"] != "Metal"
                or not manifest["producerIdentity"] or not manifest["capturedFrame"]):
            raise ValueError(f"Unexpected capture in {path}. Check the World, producer and frame.")
        if manifest["producerIdentity"] in producers:
            raise ValueError(f"The Editor and player must be separate processes. Check {path}.")
        producers.add(manifest["producerIdentity"])
        results[role] = path
    if results.keys() != roles:
        raise ValueError(f"Missing captures for {roles - results.keys()}. Check the Editor test and Metal support.")
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("editor_tests", type=Path)
    parser.add_argument("output", type=Path, help="new directory, keep everything except review/ private")
    parser.add_argument("--standalone", action="store_true", help="use the standalone fallback for Play")
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("This capture requires a Mac with Metal and a display.")
    executable = args.editor_tests.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir()
    review = output / "review"
    review.mkdir()
    key = {}
    controls = list(CONTROLS.items())
    secrets.SystemRandom().shuffle(controls)
    for control, cutoff in controls:
        project = output / secrets.token_hex(6)
        write_project(project, cutoff)
        for role, manifest in record(executable, project, args.standalone).items():
            code = secrets.token_hex(4)
            capture.pack(manifest, review / code)
            bundle = capture.verify(review / code)
            key[code] = dict(control=control, role=role, project=project.name, id=bundle["id"])
        (output / "key.json").write_bytes(capture.encode(key))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, ToolingError, subprocess.SubprocessError) as error:
        sys.exit(str(error))
