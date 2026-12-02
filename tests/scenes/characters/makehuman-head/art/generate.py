"""Convert the pinned MakeHuman base OBJ and system assets ZIP into the Ludus head."""

import argparse
from io import BytesIO
import json
from pathlib import Path
from zipfile import ZipFile

import numpy as np
from PIL import Image


ART = Path(__file__).resolve().parent
BUST = ART.parents[1] / "open-eye-bust"
DECIMETRES_TO_METRES = .1
NECK_CROP_DECIMETRES = 5.45
EYE_RADIUS_DECIMETRES = .138
ASSETS = {
    "skin": "skins/young_caucasian_male/young_lightskinned_male_diffuse.png",
    "hair": "hair/short02/short02_diffuse.png",
    "hair_normal": "hair/short02/short02_normal.png",
    "hair_obj": "hair/short02/short02.obj",
    "hair_fit": "hair/short02/short02.mhclo",
    "iris": "eyes/materials/bluegreen_eye.png",
    "eyes_obj": "eyes/low-poly/low-poly.obj",
}


def read_obj(source):
    positions, texcoords, groups = [], [], {}
    group = ""
    for line in source.splitlines():
        words = line.split()
        if not words:
            continue
        if words[0] == "v":
            positions.append(tuple(map(float, words[1:4])))
        elif words[0] == "vt":
            u, v = map(float, words[1:3])
            texcoords.append((u, 1 - v))
        elif words[0] == "g":
            group = words[1]
        elif words[0] == "f":
            face = [tuple(int(index) - 1 for index in corner.split("/")[:2]) for corner in words[1:]]
            groups.setdefault(group, []).extend(
                (face[0], face[index], face[index + 1]) for index in range(1, len(face) - 1)
            )
    return np.array(positions), np.array(texcoords), groups


def place_mesh(positions):
    return (positions - (0, NECK_CROP_DECIMETRES, 0)) * DECIMETRES_TO_METRES


def fit_hair(source, base_positions):
    # Thanks to the MPFB team for the MHCLO format. Fit the published hair with
    # its vertex weights and axis-scaled offsets on the neutral hm08 base.
    # https://github.com/makehumancommunity/mpfb2/blob/d9648f3257a0b9712281d466245f30d656250154/docs/fileformats/mhclo.md
    scale = np.ones(3)
    positions = []
    is_reading_vertices = False
    for line in source.splitlines():
        words = line.split()
        if not words or words[0].startswith("#"):
            continue
        if words[0] in ("x_scale", "y_scale", "z_scale"):
            axis = "xyz".index(words[0][0])
            first, second = map(int, words[1:3])
            scale[axis] = abs(base_positions[first, axis] - base_positions[second, axis]) / float(words[3])
        elif words[0] == "verts":
            is_reading_vertices = True
        elif is_reading_vertices:
            if len(words) == 1:
                positions.append(base_positions[int(words[0])])
            else:
                first, second, third = map(int, words[:3])
                weights = np.array(tuple(map(float, words[3:6])))
                offset = np.array(tuple(map(float, words[6:9])))
                positions.append(weights @ base_positions[[first, second, third]] + scale * offset)
    return np.array(positions)


def prepare_mesh(positions, texcoords, faces, should_crop=False):
    corners = np.array(faces)[:, :, 0]
    triangles = positions[corners]
    areas = np.cross(triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0])
    normals = np.zeros_like(positions)
    np.add.at(normals, corners.reshape(-1), np.repeat(areas, 3, axis=0))
    lengths = np.linalg.norm(normals, axis=1)[:, None]
    normals /= np.where(lengths > 0, lengths, 1)

    indices, vertices, basis, uv = [], [], [], []
    corners = {}

    def append_corner(corner):
        if corner not in corners:
            position, texcoord = corner
            corners[corner] = len(vertices)
            vertices.append(positions[position])
            basis.append(normals[position])
            uv.append(texcoords[texcoord])
        return corners[corner]

    def intersect_crop(first, second):
        edge = tuple(sorted((first, second)))
        if edge not in corners:
            start, end = positions[first[0]], positions[second[0]]
            weight = (NECK_CROP_DECIMETRES - start[1]) / (end[1] - start[1])
            normal = normals[first[0]] * (1 - weight) + normals[second[0]] * weight
            corners[edge] = len(vertices)
            vertices.append(start * (1 - weight) + end * weight)
            basis.append(normal / np.linalg.norm(normal))
            uv.append(texcoords[first[1]] * (1 - weight) + texcoords[second[1]] * weight)
        return corners[edge]

    for face in faces:
        polygon = []
        previous = face[-1]
        was_inside = not should_crop or positions[previous[0], 1] >= NECK_CROP_DECIMETRES
        for current in face:
            is_inside = not should_crop or positions[current[0], 1] >= NECK_CROP_DECIMETRES
            if is_inside != was_inside:
                polygon.append(intersect_crop(previous, current))
            if is_inside:
                polygon.append(append_corner(current))
            previous, was_inside = current, is_inside
        indices.extend((polygon[0], polygon[index], polygon[index + 1]) for index in range(1, len(polygon) - 1))
    return place_mesh(np.array(vertices)), np.array(basis), np.array(uv), np.array(indices)


def load_globe():
    """Reuse the 24 mm front-projected topology from the Ludus Open Eye Bust."""
    source = json.loads((BUST / "open-eye-bust.gltf").read_text())
    binary = (BUST / "open-eye-bust.bin").read_bytes()
    primitive = source["meshes"][1]["primitives"][0]

    def read(index, dtype, components):
        accessor = source["accessors"][index]
        view = source["bufferViews"][accessor["bufferView"]]
        offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
        return np.frombuffer(binary, dtype, accessor["count"] * components, offset).reshape(-1, components)

    normals = read(primitive["attributes"]["NORMAL"], "<f4", 3)
    uv = read(primitive["attributes"]["TEXCOORD_0"], "<f4", 2)
    faces = read(primitive["indices"], "<u4", 1).reshape(-1, 3)
    return normals, uv, faces


def write_images(archive):
    for key, target, size in (
        ("skin", "skin.jpg", 1024),
        ("hair", "hair.png", 512),
        ("hair_normal", "hair-normal.png", 512),
    ):
        with Image.open(BytesIO(archive.read(ASSETS[key]))) as image:
            image.resize((size, size), Image.Resampling.LANCZOS).save(ART / target)

    # MakeHuman's low-poly eye atlas places the two front irises on opposite quadrants.
    # Sample them into the frontal projection required by Ludus Eye, with a .52 limbus.
    with Image.open(BytesIO(archive.read(ASSETS["iris"]))) as image:
        image = image.convert("RGB")
        for name, (x, y) in (("left", (720, 283)), ("right", (302, 696))):
            image.resize((256, 256), Image.Resampling.LANCZOS, box=(x - 168, y - 168, x + 168, y + 168)).save(
                ART / f"eye-{name}.png"
            )


def light_rotation(direction):
    x, y, z = np.array(direction) / np.linalg.norm(direction)
    w = np.sqrt((1 - z) / 2)
    return [y / (2 * w), -x / (2 * w), 0, w]


def write_scene(base, archive):
    # Thanks to the MakeHuman Community for the hm08 base, short02 hair, skin and
    # low-poly eyes. Preserve the reference placement and use the same visible
    # front extent when fitting a sphere with Ludus's projected UVs.
    # https://static.makehumancommunity.org/assets/assetpacks/makehuman_system_assets.html
    base_positions, base_uv, base_groups = read_obj(base)
    skin = prepare_mesh(base_positions, base_uv, base_groups["body"], should_crop=True)
    hair_positions, hair_uv, hair_groups = read_obj(archive.read(ASSETS["hair_obj"]).decode())
    fitted_hair = fit_hair(archive.read(ASSETS["hair_fit"]).decode(), base_positions)
    if len(fitted_hair) != len(hair_positions):
        raise ValueError("The short02 fit and topology must have the same vertex count")
    hair = prepare_mesh(fitted_hair, hair_uv, hair_groups[""])
    placement, _, _ = read_obj(archive.read(ASSETS["eyes_obj"]).decode())
    normals, uv, faces = load_globe()
    eyes = []
    for side in (1, -1):
        half = placement[placement[:, 0] * side > 0]
        center = (half.min(axis=0) + half.max(axis=0)) / 2
        center[2] = half[:, 2].max() - EYE_RADIUS_DECIMETRES
        points = place_mesh(center + normals * EYE_RADIUS_DECIMETRES)
        eyes.append((points, normals, uv, faces))

    payload = bytearray()
    views, accessors = [], []

    def append(values, shape, dtype, component, target, bounds=False):
        payload.extend(b"\0" * (-len(payload) % 4))
        blob = np.ascontiguousarray(values, dtype=dtype).tobytes()
        views.append({"buffer": 0, "byteOffset": len(payload), "byteLength": len(blob), "target": target})
        payload.extend(blob)
        accessor = {"bufferView": len(views) - 1, "componentType": component,
                    "count": values.size if shape == "SCALAR" else len(values), "type": shape}
        if bounds:
            stored = np.asarray(values, dtype=dtype)
            accessor.update(min=stored.min(axis=0).tolist(), max=stored.max(axis=0).tolist())
        accessors.append(accessor)
        return len(accessors) - 1

    def mesh(data, material):
        vertices, normals, uv, faces = data
        return {"primitives": [{
            "attributes": {
                "POSITION": append(vertices, "VEC3", "<f4", 5126, 34962, bounds=True),
                "NORMAL": append(normals, "VEC3", "<f4", 5126, 34962),
                "TEXCOORD_0": append(uv, "VEC2", "<f4", 5126, 34962),
            },
            "indices": append(faces, "SCALAR", "<u4", 5125, 34963),
            "material": material,
        }]}

    names = ("Skin", "Hair", "Eye left", "Eye right")
    nodes = [{"name": name, "mesh": index} for index, name in enumerate(names)]
    materials = [
        {"name": name, "pbrMetallicRoughness": {
            "baseColorTexture": {"index": index}, "metallicFactor": 0, "roughnessFactor": roughness,
        }}
        for index, (name, roughness) in enumerate(zip(names, (.54, .5, .36, .36), strict=True))
    ]
    materials[1].update(alphaMode="MASK", alphaCutoff=.5, doubleSided=True, normalTexture={"index": 4})
    lights = [
        {"name": "Key", "type": "directional", "color": [1, .91, .81], "intensity": 3.6},
        {"name": "Fill", "type": "directional", "color": [.78, .88, 1], "intensity": 1.4},
    ]
    for index, direction in enumerate(((.40, -.83, -.39), (-.77, -.12, -.63))):
        nodes.append({"name": lights[index]["name"], "rotation": light_rotation(direction),
                      "extensions": {"KHR_lights_punctual": {"light": index}}})
    nodes.append({"name": "Portrait camera", "camera": 0, "translation": [0, .17, .72]})

    meshes = [mesh(data, index) for index, data in enumerate((skin, hair, *eyes))]
    images = ("skin.jpg", "hair.png", "eye-left.png", "eye-right.png", "hair-normal.png")
    scene = {
        "asset": {"version": "2.0", "generator": "Ludus MakeHuman head fixture"},
        "scene": 0,
        "scenes": [{"nodes": list(range(len(nodes)))}],
        "extensionsUsed": ["KHR_lights_punctual"],
        "extensions": {"KHR_lights_punctual": {"lights": lights}},
        "nodes": nodes,
        "cameras": [{"type": "perspective", "perspective": {"yfov": .56, "znear": .01, "zfar": 3}}],
        "meshes": meshes,
        "materials": materials,
        "samplers": [{"wrapS": 33071, "wrapT": 33071}],
        "textures": [{"source": index, "sampler": 0} for index in range(len(images))],
        "images": [{"uri": uri} for uri in images],
        "buffers": [{"byteLength": len(payload), "uri": "makehuman-head.bin"}],
        "bufferViews": views,
        "accessors": accessors,
    }
    (ART / "makehuman-head.bin").write_bytes(payload)
    (ART / "makehuman-head.gltf").write_text(json.dumps(scene, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base_obj", type=Path)
    parser.add_argument("system_assets", type=Path)
    arguments = parser.parse_args()
    with ZipFile(arguments.system_assets) as archive:
        write_images(archive)
        write_scene(arguments.base_obj.read_text(), archive)
