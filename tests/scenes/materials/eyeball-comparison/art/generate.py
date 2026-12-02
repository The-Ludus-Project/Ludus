"""Regenerate the glTF with Pillow and the pinned Cambridge ireye-light.png."""

import argparse
import json
import math
from pathlib import Path

from PIL import Image


ART = Path(__file__).resolve().parent
BUST = ART.parents[2] / "characters" / "open-eye-bust"
CAMERA_DISTANCE_METRES = .32


def rotate_light(direction):
    length = math.sqrt(sum(axis * axis for axis in direction))
    x, y, z = (axis / length for axis in direction)
    w = math.sqrt((1 - z) / 2)
    return [y / (2 * w), -x / (2 * w), 0, w]


def copy_globe():
    """Copy the existing 24 mm front-projected globe into a small standalone buffer."""
    bust = json.loads((BUST / "open-eye-bust.gltf").read_text())
    binary = (BUST / "open-eye-bust.bin").read_bytes()
    primitive = bust["meshes"][1]["primitives"][0]
    attributes = primitive["attributes"]
    payload = bytearray()
    views = []
    accessors = []
    for index in (*attributes.values(), primitive["indices"]):
        accessor = dict(bust["accessors"][index])
        view = dict(bust["bufferViews"][accessor["bufferView"]])
        start = view.get("byteOffset", 0)
        view["byteOffset"] = len(payload)
        payload.extend(binary[start:start + view["byteLength"]])
        accessor["bufferView"] = len(views)
        views.append(view)
        accessors.append(accessor)
    primitive = {
        "attributes": {name: index for index, name in enumerate(attributes)},
        "indices": len(accessors) - 1,
    }
    return primitive, payload, views, accessors


def write_scene(texture_path):
    primitive, payload, views, accessors = copy_globe()
    # Thanks to Lech Swirski and Neil Dodgson, "Rendering synthetic ground truth images
    # for eye tracker evaluation", ETRA 2014. This remaps their light-iris texture onto
    # Ludus's front projection, preserving the iris radius of about 0.48 globe radii.
    # https://www.cl.cam.ac.uk/research/rainbow/projects/eyerender/
    with Image.open(texture_path) as image:
        if image.size != (1024, 1024):
            raise ValueError("Use ireye-light.png from the pinned Cambridge eye model")
        image.convert("RGB").resize(
            (256, 256), Image.Resampling.LANCZOS, box=(158, 154, 854, 850)
        ).save(ART / "iris.png")

    nodes = [{"name": "Globe", "mesh": 0}]
    lights = [
        {"name": "Key", "type": "directional", "color": [1, .96, .91], "intensity": 3.1},
        {"name": "Fill", "type": "directional", "color": [.82, .9, 1], "intensity": 1.4},
    ]
    for index, direction in enumerate(((.24, -.55, -.8), (-.7, .14, -.7))):
        nodes.append({"name": lights[index]["name"], "rotation": rotate_light(direction),
                      "extensions": {"KHR_lights_punctual": {"light": index}}})
    nodes.append({"name": "Comparison camera", "camera": 0, "translation": [0, 0, CAMERA_DISTANCE_METRES]})
    scene = {
        "asset": {"version": "2.0", "generator": "Ludus eyeball comparison"},
        "scene": 0,
        "scenes": [{"nodes": list(range(len(nodes)))}],
        "extensionsUsed": ["KHR_lights_punctual"],
        "extensions": {"KHR_lights_punctual": {"lights": lights}},
        "nodes": nodes,
        "cameras": [{"type": "perspective", "perspective": {"yfov": .27, "znear": .01, "zfar": 2}}],
        "meshes": [{"primitives": [{**primitive, "material": 0}]}],
        "materials": [{"name": "Cambridge iris", "pbrMetallicRoughness": {
            "baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": .36,
        }}],
        "textures": [{"source": 0, "sampler": 0}],
        "samplers": [{"wrapS": 33071, "wrapT": 33071}],
        "images": [{"uri": "iris.png"}],
        "buffers": [{"byteLength": len(payload), "uri": "eyeball-comparison.bin"}],
        "bufferViews": views,
        "accessors": accessors,
    }
    (ART / "eyeball-comparison.bin").write_bytes(payload)
    (ART / "eyeball-comparison.gltf").write_text(json.dumps(scene, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("texture", type=Path, help="ireye-light.png from the revision in LICENSE.txt")
    write_scene(parser.parse_args().texture)
