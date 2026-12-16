"""Cook the two #1634 fragment callbacks and a defined unsigned compute case."""

import argparse
import pathlib
import shutil
import struct
import subprocess

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[5]
CALLBACKS = {
    "Original": ROOT / "tests/sdk_consumer/rg2/bound_lusl/main_shaders/color.lusl",
    "Variant": ROOT / "modules/graphics/renderer/tests/bound_color_variant.lusl",
}
EXTENT = 4
MASK = 0xFFFFFFFF


def integer(index):
    value = (index * 0x9E3779B9 + 0xDEADBEEF) & MASK
    return ((value << (index & 31)) ^ (value >> ((31 - index) & 31))) & MASK


def run(*command):
    subprocess.run(command, check=True)


def emit(name, values, kind="uint32"):
    words = ", ".join(hex(value) for value in values)
    return f"constexpr foundation::{kind} {name}[] = {{{words}}};\n"


def cook(options):
    output = options.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    for name in ("integer.lusl", "raster.lusl", "graph_schemas.luslh"):
        shutil.copyfile(HERE / name, output / name)
    # RGBA8: tint (1/2, 3/2, 2) times 1/2, with opaque alpha.
    pixel = bytes(round(channel * 255) for channel in (0.25, 0.75, 1, 1))
    data = f"constexpr uint32 SIDE = {EXTENT};\n"
    data += emit("REFERENCE", [int.from_bytes(pixel, "little")] * EXTENT**2)
    data += emit("INTEGERS", map(integer, range(EXTENT**2)))
    libraries = []
    for name, stage, entry, suffix in (
        ("Original", "fragment", "FragmentMain", "frag"),
        ("Variant", "fragment", "FragmentMain", "frag"),
        ("Vertex", "vertex", "VertexMain", "vert"),
        ("Integer", "compute", "ComputeMain", "comp"),
    ):
        if name in CALLBACKS:
            shutil.copyfile(CALLBACKS[name], output / "color.luslh")
        source = "integer.lusl" if name == "Integer" else "raster.lusl"
        lowered = output / f"{name}.slang"
        run(options.luslc, "lower", source, "--root", output, "--define",
            "LUDUS_USE_MATERIAL_TINT=1", "--output", lowered)
        spirv = output / f"{name}.spv"
        run(options.compiler, lowered, "-target", "spirv", "-profile", "spirv_1_3",
            "-entry", entry, "-stage", stage, "-o", spirv)
        if options.platform == "Android":
            data += emit(name.upper(), (word for word, in struct.iter_unpack("<I", spirv.read_bytes())))
        else:
            metal = output / f"{name}.metal"
            binary = output / f"{name}.air"
            run(options.cross, spirv, "--msl", "--msl-ios", "--rename-entry-point",
                "main", name + "Main", suffix, "--output", metal)
            run("xcrun", "--sdk", "iphoneos", "metal", "-mios-version-min=17.0",
                "-c", metal, "-o", binary)
            libraries.append(binary)
    if libraries:
        library = output / "qualification.metallib"
        run("xcrun", "--sdk", "iphoneos", "metallib", *libraries, "-o", library)
        data += emit("LIBRARY", library.read_bytes(), "uint8")
    (output / "driver.inc").write_text(data, encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--platform", choices=["Android", "iOS"], required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--luslc", required=True)
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--cross")
    arguments = parser.parse_args()
    if arguments.platform == "iOS" and not arguments.cross:
        parser.error("Supply --cross with the installed spirv-cross executable for Metal.")
    cook(arguments)
