"""Regenerate the original Ludus eye bust with NumPy, scikit-image and Pillow."""

import json
from pathlib import Path

import numpy as np
from PIL import Image
from skimage.measure import marching_cubes


ROOT = Path(__file__).resolve().parent
EYE_X = 32
EYE_Y = 246
EYE_Z = 62
EYE_RADIUS = 12
SKIN_X = 125
SKIN_HEIGHT = 325
STEP = 2


def smooth_union(left, right, blend):
    overlap = np.maximum(blend - np.abs(left - right), 0) / blend
    return np.minimum(left, right) - overlap * overlap * blend / 4


def ellipsoid(x, y, z, center, radii):
    return (np.sqrt(
        ((x - center[0]) / radii[0]) ** 2
        + ((y - center[1]) / radii[1]) ** 2
        + ((z - center[2]) / radii[2]) ** 2
    ) - 1) * min(radii)


def lid_radius(x, y):
    """Projected aperture in eye-local millimetres, including the upper arch."""
    vertical = y - .085 * x
    return np.sqrt((x / 13) ** 2 + (vertical / np.where(vertical >= 0, 6.0, 4.5)) ** 2)


def sculpt(x, y, z):
    field = ellipsoid(x, y, z, (0, 236, -5), (72, 85, 76))
    for center, radii, blend in [
        ((0, 205, 11), (61, 57, 64), 17),   # jaw
        ((0, 172, 37), (31, 24, 28), 12),   # chin
        ((0, 122, -10), (39, 64, 43), 19),  # neck
        ((0, 42, -10), (117, 57, 59), 19),  # shoulders and chest
        ((0, 219, 65), (34, 29, 9), 9),     # muzzle
        ((0, 236, 75), (12, 31, 14), 8),    # nose bridge
        ((0, 223, 89), (13, 10, 10), 6),    # nose tip
    ]:
        field = smooth_union(field, ellipsoid(x, y, z, center, radii), blend)
    for side in (-1, 1):
        for center, radii, blend in [
            ((side * 68, 231, -1), (13, 25, 12), 7),  # outer ear
            ((side * 40, 221, 37), (24, 24, 29), 9),  # cheek
            ((side * 30, 255, 59), (23, 11, 16), 8),  # brow
            ((side * 12, 220, 79), (9, 8, 10), 5),   # nostril wing
        ]:
            field = smooth_union(field, ellipsoid(x, y, z, center, radii), blend)
        opening = np.maximum((lid_radius(side * x - EYE_X, y - EYE_Y) - 1) * 5, EYE_Z - 7 - z)
        field = -smooth_union(-field, opening, 1.4)
        ear_inner = ellipsoid(x, y, z, (side * 74, 232, 9), (5, 15, 5))
        field = -smooth_union(-field, ear_inner, 1.6)
        nostril = ellipsoid(x, y, z, (side * 10, 215, 86), (4, 2.3, 5))
        field = -smooth_union(-field, nostril, 1.0)
    lip_height = 197 + 2.6 * np.exp(-((np.abs(x) - 12) / 11) ** 2)
    mouth = ellipsoid(x, y - lip_height, z, (0, 0, 68), (26, 1.3, 11))
    field = -smooth_union(-field, mouth, 1.1)
    return np.maximum(field, 4 - y)


def skin_mesh():
    origin = np.array([-128, 0, -94])
    xs, ys, zs = np.ogrid[-128:130:STEP, 0:330:STEP, -94:106:STEP]
    field = sculpt(xs.astype(np.float32), ys.astype(np.float32), zs.astype(np.float32))
    vertices, faces, _, _ = marching_cubes(field, level=0, spacing=(STEP,) * 3, allow_degenerate=False)
    vertices += origin
    gradients = []
    for axis in range(3):
        offset = np.zeros(3)
        offset[axis] = .1
        gradients.append(sculpt(*(vertices + offset).T) - sculpt(*(vertices - offset).T))
    normals = np.stack(gradients, axis=1)
    normals /= np.linalg.norm(normals, axis=1)[:, None]
    triangles = vertices[faces]
    winding = np.cross(triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0])
    if np.sum(winding * normals[faces[:, 0]]) < 0:
        faces = faces[:, ::-1]
    uv = np.stack((.5 + vertices[:, 0] / (2 * SKIN_X), 1 - vertices[:, 1] / SKIN_HEIGHT), axis=1)
    return vertices * .001, normals, uv, faces


def eye_mesh():
    """Join two hemispheres using the eyeball’s frontal projection."""
    rings = 26
    segments = 96
    vertices = [(0, 0, 1)]
    for ring in range(1, rings):
        latitude = np.pi * ring / rings
        for segment in range(segments):
            longitude = 2 * np.pi * segment / segments
            vertices.append((np.sin(latitude) * np.cos(longitude),
                             np.sin(latitude) * np.sin(longitude), np.cos(latitude)))
    vertices.append((0, 0, -1))
    faces = []
    for segment in range(segments):
        next_segment = (segment + 1) % segments
        faces.append((0, 1 + segment, 1 + next_segment))
        for ring in range(rings - 2):
            index = 1 + ring * segments
            first, second = index + segment, index + next_segment
            faces.extend(((first, first + segments, second), (first + segments, second + segments, second)))
        last = 1 + (rings - 2) * segments
        faces.append((last + segment, len(vertices) - 1, last + next_segment))
    normals = np.array(vertices)
    uv = .5 + normals[:, :2] * (.5, -.5)
    return normals * EYE_RADIUS * .001, normals, uv, np.array(faces)


def write_maps():
    rng = np.random.default_rng(1610)
    size = 512
    yy, xx = np.mgrid[0:size, 0:size]
    x = (2 * (xx + .5) / size - 1) * SKIN_X
    y = (1 - (yy + .5) / size) * SKIN_HEIGHT
    noise = rng.normal(0, .9, x.shape)
    cheeks = np.exp(-((np.abs(x) - 38) / 26) ** 2 - ((y - 219) / 26) ** 2)
    lips = np.exp(-(x / 22) ** 6 - ((y - 196) / 5.5) ** 2)
    brows = np.exp(-((np.abs(x) - 31) / 18) ** 6 - ((y - (258 - .008 * (np.abs(x) - 27) ** 2)) / 2.0) ** 2)
    skin = np.stack((177 + 7 * cheeks - 25 * brows + noise,
                     119 - 11 * lips - 27 * brows + noise,
                     94 - 8 * lips - 20 * brows + noise), axis=-1)
    Image.fromarray(np.uint8(np.clip(skin, 0, 255))).save(ROOT / "skin.png")
    normal = np.stack((128 + noise, 128 + rng.normal(0, 1, x.shape), np.full_like(x, 255)), axis=-1)
    Image.fromarray(np.uint8(np.rint(normal))).save(ROOT / "skin-normal.png")

    size = 256
    yy, xx = np.mgrid[0:size, 0:size]
    x = 2 * (xx + .5) / size - 1
    y = 1 - 2 * (yy + .5) / size
    radius = np.hypot(x, y)
    angle = np.arctan2(y, x)
    strands = 7 * np.sin(43 * angle + 32 * radius) + 11 * np.cos(81 * angle + 49 * radius)
    amber = 23 * np.exp(-((radius - .22) / .11) ** 2)
    color = np.stack((46 + strands + amber, 101 + strands + amber, 114 + strands), axis=-1)
    pupil = np.clip((radius - .155) / .021, 0, 1)[..., None]
    color = 12 + pupil * (color - 12)
    limbus = np.clip((radius - .43) / .09, 0, 1)[..., None]
    sclera = np.stack((236 + 8 * radius, 229 - 19 * radius, 217 - 12 * radius), axis=-1)
    color = (1 - limbus) * color + limbus * sclera
    # A small asymmetric inferior iris fleck gives an unambiguous orientation witness.
    fleck = np.exp(-((x - .21) / .035) ** 2 - ((y + .24) / .038) ** 2)[..., None]
    color += fleck * (106, 35, -15)
    aperture = lid_radius(x * EYE_RADIUS, y * EYE_RADIUS)
    lid_line = np.exp(-((aperture - .93) / .09) ** 2) * np.where(y < 0, 1.0, .63)
    eye = np.concatenate((color, 255 * (1 - lid_line[..., None])), axis=-1)
    Image.fromarray(np.uint8(np.clip(eye, 0, 255))).save(ROOT / "eye.png")
    normal = np.stack((128 + .6 * np.sin(22 * x), 128 + .6 * np.cos(23 * y), np.full_like(x, 255)), axis=-1)
    Image.fromarray(np.uint8(np.rint(normal))).save(ROOT / "eye-normal.png")


def write_scene():
    payload = bytearray()
    views = []
    accessors = []

    def append(values, value_type, component, dtype, target, is_position=False):
        payload.extend(b"\0" * (-len(payload) % 4))
        data = np.ascontiguousarray(values, dtype=dtype).tobytes()
        views.append({"buffer": 0, "byteOffset": len(payload), "byteLength": len(data), "target": target})
        payload.extend(data)
        accessor = {"bufferView": len(views) - 1, "componentType": component,
                    "count": values.size if value_type == "SCALAR" else len(values), "type": value_type}
        if is_position:
            accessor.update(min=values.min(axis=0).tolist(), max=values.max(axis=0).tolist())
        accessors.append(accessor)
        return len(accessors) - 1

    def primitive(mesh, material):
        vertices, normals, uv, faces = mesh
        return {
            "attributes": {
                "POSITION": append(vertices, "VEC3", 5126, "<f4", 34962, True),
                "NORMAL": append(normals, "VEC3", 5126, "<f4", 34962),
                "TEXCOORD_0": append(uv, "VEC2", 5126, "<f4", 34962),
            },
            "indices": append(faces, "SCALAR", 5125, "<u4", 34963),
            "material": material,
        }

    skin = primitive(skin_mesh(), 0)
    eye = primitive(eye_mesh(), 1)
    scene = {
        "asset": {"version": "2.0", "generator": "Ludus open eye bust", "copyright": "2026 The Ludus Project (MIT)"},
        "scene": 0,
        "scenes": [{"nodes": [0, 1, 2, 3, 4]}],
        "extensionsUsed": ["KHR_lights_punctual"],
        "extensions": {"KHR_lights_punctual": {"lights": [
            {"type": "directional", "name": "Key", "color": [1, .91, .80], "intensity": 2.5},
            {"type": "point", "name": "Fill", "color": [.72, .83, 1], "intensity": .4, "range": 2},
        ]}},
        "nodes": [
            {"name": "Skin", "mesh": 0},
            {"name": "Eye left", "mesh": 1, "translation": [-EYE_X * .001, EYE_Y * .001, EYE_Z * .001]},
            {"name": "Eye right", "mesh": 2, "translation": [EYE_X * .001, EYE_Y * .001, EYE_Z * .001]},
            # Steep directional key visibly separates the upper lid shadow from the corneal highlight.
            {"name": "Key", "translation": [-.14, .43, .17],
             "rotation": [-0.5483064593311009, -0.15352580861270826, 0, 0.8220643847933117],
             "extensions": {"KHR_lights_punctual": {"light": 0}}},
            {"name": "Fill", "translation": [.24, .22, .22], "extensions": {"KHR_lights_punctual": {"light": 1}}},
        ],
        "meshes": [{"primitives": [primitive_record]} for primitive_record in (skin, eye, {**eye, "material": 2})],
        "materials": [
            {"name": "Skin", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0},
             "metallicFactor": 0, "roughnessFactor": .52}, "normalTexture": {"index": 1}},
            *({"name": name, "pbrMetallicRoughness": {"baseColorTexture": {"index": 2},
               "metallicFactor": 0, "roughnessFactor": .36}, "normalTexture": {"index": 3}}
              for name in ("Eye left", "Eye right")),
        ],
        "samplers": [{"wrapS": 33071, "wrapT": 33071}],
        "textures": [{"source": index, "sampler": 0} for index in range(4)],
        "images": [{"uri": name + ".png"} for name in ("skin", "skin-normal", "eye", "eye-normal")],
        "buffers": [{"byteLength": len(payload), "uri": "open-eye-bust.bin"}],
        "bufferViews": views,
        "accessors": accessors,
    }
    (ROOT / "open-eye-bust.bin").write_bytes(payload)
    (ROOT / "open-eye-bust.gltf").write_text(json.dumps(scene, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    write_maps()
    write_scene()
