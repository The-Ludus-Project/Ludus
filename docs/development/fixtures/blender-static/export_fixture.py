"""Recreate the Ludus static Blender fixture using Blender's glTF exporter."""

import argparse
from math import pi
from pathlib import Path
import shutil
import struct
import sys
from time import perf_counter
import zlib

import bpy


PALETTES = {
    "initial": [(232, 86, 26), (250, 191, 42), (40, 65, 84)],
    "revision": [(24, 133, 191), (73, 202, 161), (38, 47, 96)],
    "variant": [(151, 48, 150), (229, 112, 171), (57, 33, 82)],
}


def write_texture(path, palette):
    """Write an original sRGB PNG with an asymmetric stripe and corner mark."""
    size = 16
    rows = bytearray()
    for y in range(size):
        rows.append(0)  # PNG row filter: None.
        for x in range(size):
            index = 2 if x < 4 and y < 5 else int((x + 2 * y) % 12 < 4)
            rows.extend(palette[index])

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0))
        + chunk(b"sRGB", b"\x00")
        + chunk(b"IDAT", zlib.compress(rows))
        + chunk(b"IEND", b"")
    )


def make_material(texture_path):
    material = bpy.data.materials.new("Enamel")
    material.use_nodes = True
    nodes = material.node_tree.nodes
    shader = nodes.get("Principled BSDF")
    shader.inputs["Metallic"].default_value = 0.35
    shader.inputs["Roughness"].default_value = 0.55
    texture = nodes.new("ShaderNodeTexImage")
    texture.image = bpy.data.images.load(str(texture_path))
    texture.image.pack()
    material.node_tree.links.new(texture.outputs["Color"], shader.inputs["Base Color"])
    return material


def make_bracket(name, material, width, depth, height):
    # An asymmetric triangular prism with visible texture orientation from each side.
    vertices = [(0, 0, 0), (width, 0, 0), (0, depth, 0),
                (0, 0, height), (width, 0, height), (0, depth, height)]
    faces = [(2, 1, 0), (3, 4, 5), (0, 1, 4, 3), (1, 2, 5, 4), (2, 0, 3, 5)]
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(vertices, [], faces)
    mesh.update()
    mesh.materials.append(material)
    coordinates = [(0, 0), (1, 0), (1, 1), (0, 1)]
    uv_layer = mesh.uv_layers.new(name="UVMap")
    for polygon in mesh.polygons:
        for corner, loop_index in enumerate(polygon.loop_indices):
            uv_layer.data[loop_index].uv = coordinates[corner]
    return mesh


def place(name, data, position, parent=None):
    item = bpy.data.objects.new(name, data)
    bpy.context.collection.objects.link(item)
    item.parent = parent
    item.location = position
    return item


def create_source(output, revision):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.unit_settings.system = "METRIC"
    scene.unit_settings.scale_length = 1.0
    asset_dir = output / "source"
    asset_dir.mkdir(parents=True, exist_ok=True)
    texture = asset_dir / "enamel.png"
    write_texture(texture, PALETTES[revision])
    material = make_material(texture)
    parent = place("Rotated Stand", None, (1, -2, 0.5))
    parent.empty_display_type = "PLAIN_AXES"
    parent.rotation_euler.z = pi / 2
    parent.scale = (1.5, 1.5, 1.5)

    is_variant = revision == "variant"
    dimensions = (1.4, 0.35, 0.65) if is_variant else (1.0, 0.6, 0.4)
    mesh = make_bracket("Bracket", material, *dimensions)
    if revision == "revision":
        sibling = make_bracket("Small Bracket", material, 0.35, 0.25, 0.25)
        place("A Added Bracket", sibling, (0, -0.8, 0), parent)
        place("Z Nested Bracket", mesh, (1, 0.5, 0.5), parent)
        place("Renamed Bracket", mesh, (-1.5, 0.5, 0.25))
    else:
        place("Z Nested Bracket", mesh, (1, 0, 0), parent)
        place("Root Bracket", mesh, (-1.5, 0.5, 0.25))
    bpy.ops.wm.save_as_mainfile(filepath=str(asset_dir / "scene.blend"), relative_remap=False)


def export_scene(output, form, extension):
    directory = output / form
    directory.mkdir(parents=True, exist_ok=True)
    entry = directory / f"scene.{extension}"
    start = perf_counter()
    result = bpy.ops.export_scene.gltf(
        filepath=str(entry),
        export_format=form,
        export_texture_dir="textures" if form == "GLTF_SEPARATE" else "",
        export_image_format="AUTO",
        export_yup=True,
        export_texcoords=True,
        export_normals=True,
        export_materials="EXPORT",
        export_draco_mesh_compression_enable=False,
        export_gpu_instances=False,
        export_animations=False,
        export_skins=False,
        export_morph=False,
    )
    if result != {"FINISHED"} or not entry.is_file():
        raise RuntimeError(f"Blender did not export {entry}: {result}")
    print(f"Exported {entry} in {perf_counter() - start:.3f} s", flush=True)
    shutil.copyfile(Path(__file__).with_name("LICENSE.txt"), directory / "LICENSE.txt")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("revision", choices=PALETTES)
    arguments = parser.parse_args(sys.argv[sys.argv.index("--") + 1 :])
    output = arguments.output.resolve()
    create_source(output, arguments.revision)
    export_scene(output, "GLB", "glb")
    export_scene(output, "GLTF_SEPARATE", "gltf")


if __name__ == "__main__":
    main()
