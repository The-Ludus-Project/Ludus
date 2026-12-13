"""Single-material LUSCN v14 inputs for the installed RT1 skin study. All lengths are metres."""

from functools import cache
import json
import math
from pathlib import Path
import struct
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "examples/reference-scene/tests"))
from check_medium import material  # noqa: E402

BUST = ROOT / "tests/scenes/characters/infinite-head"
SKIN = 12
BLACK = (0, 0, 0)
ALBEDO = (.7, .5, .4)
DISTANCE = (.0016, .00125, .001)
ROUGHNESS = .23
CONTROLS = {
    "base": (ALBEDO, DISTANCE, ROUGHNESS),
    "far": (ALBEDO, tuple(d * 1.5 for d in DISTANCE), ROUGHNESS),
    "dim": (tuple(a / 2 for a in ALBEDO), DISTANCE, ROUGHNESS),
    "rough": (ALBEDO, DISTANCE, .46),
}
RADII = {"small": .006, "large": .012, "flat": 0}
# Original position and normal accessor indices in Lee Perry-Smith's Infinite, 3D Head Scan
# (CC BY 3.0, see tests/scenes/characters/infinite-head/LICENSE.txt). Keep the lit glTF's
# geometry and scale. Replace the maps and directional rig for the two held-out crops.
MARKS = {"forehead": 4300, "cheek": 8404}
HEIGHT = .020
INNER = .995
OUTER = .980
SPOT_SPAN = .020
POLE_SPAN = .0004
EYE_DISTANCE = .2


@cache
def head():
    scene = json.loads((BUST / "infinite-head-lit.gltf").read_text())
    data = (BUST / "infinite-head.bin").read_bytes()
    primitive = scene["meshes"][0]["primitives"][0]

    def read(index, layout):
        accessor = scene["accessors"][index]
        view = scene["bufferViews"][accessor["bufferView"]]
        start = view["byteOffset"]
        return list(struct.iter_unpack(layout, data[start:start + view["byteLength"]]))

    node = scene["nodes"][0]
    positions = [tuple(a * b + c for a, b, c in zip(v, node["scale"], node["translation"]))
                 for v in read(primitive["attributes"]["POSITION"], "<3f")]
    normals = read(primitive["attributes"]["NORMAL"], "<3f")
    indices = [i for (i,) in read(primitive["indices"], "<H")]
    return positions, normals, indices


@cache
def patch(radius):
    """An open hemisphere with connected rings, pole at zero, or a disk beyond the profile cutoff."""
    sectors = 96
    rings = 32 if radius else 1
    positions = [BLACK]
    normals = [(0, 1, 0)]
    indices = []
    for ring in range(1, rings + 1):
        angle = math.pi * ring / (2 * rings)
        start = len(positions)
        for sector in range(sectors):
            azimuth = math.tau * sector / sectors
            x = math.sin(angle) * math.cos(azimuth)
            z = -math.sin(angle) * math.sin(azimuth)
            y = math.cos(angle)
            positions.append((radius * x, radius * (y - 1), radius * z) if radius else (.1 * x, 0, .1 * z))
            normals.append((x, y, z) if radius else (0, 1, 0))
            current = start + sector
            following = start + (sector + 1) % sectors
            if ring == 1:
                indices.extend((0, current, following))
            else:
                indices.extend((current - sectors, current, following, current - sectors, following, following - sectors))
    return positions, normals, indices


@cache
def geometry(region):
    if region in MARKS:
        positions, normals, indices = head()
        anchor = positions[MARKS[region]]
        normal = normals[MARKS[region]]
        axis = tuple(v / math.hypot(*normal) for v in normal)
        up = (0, 1, 0)
    else:
        positions, normals, indices = patch(RADII[region])
        anchor, axis, up = BLACK, (0, 1, 0), (0, 0, -1)
    mesh = bytearray(struct.pack("<2I", len(positions), len(indices)))
    for position, normal in zip(positions, normals):
        mesh.extend(struct.pack("<3f3f2f4f", *position, *normal, 0, 0, 0, 0, 0, 0))
    mesh.extend(struct.pack(f"<{len(indices)}I", *indices))
    mesh.extend(struct.pack("<2I12fQ", 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1))
    return anchor, axis, up, mesh


def make_scene(region, light, control, surface_only):
    color, distances, roughness = CONTROLS[control]
    anchor, axis, up, mesh = geometry(region)

    def offset(distance):
        return tuple(x + distance * n for x, n in zip(anchor, axis))

    span = SPOT_SPAN if light == "spot" else POLE_SPAN
    fov = 2 * math.atan(span / (2 * EYE_DISTANCE))
    data = bytearray(b"LUSCN01\0")
    data += struct.pack("<5I10f", 14, 1, 1, 0, 1, *offset(EYE_DISTANCE), *anchor, *up, fov)
    data += material("Skin", BLACK, 0, 0, SKIN, BLACK if surface_only else color, distances, roughness=roughness)
    data += mesh
    if light == "spot":
        data += struct.pack("<4I3f", 1, 1, 0, 0, *BLACK)
        data += struct.pack("<Q2I12f", 1, 2, 1, .001, .001, .001, *offset(HEIGHT),
                            *(-v for v in axis), 1, INNER, OUTER)
    else:
        width, height = 128, 64
        data += struct.pack("<4I3f", 1, 0, width, height, 1, 1, 1)
        for y in range(height):
            cosine = math.cos(math.pi * (y + .5) / height)
            value = 1 + cosine if light == "gradient" else 1
            data += struct.pack("<3f", value, value, value) * width
    return data
