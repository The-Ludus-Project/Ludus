"""Matched Lagazuoi captures through Editor Play and a separately installed Release player."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import zlib

SIDE = 256
REPEAT = 8
FRAME_MS = 1000 / 60
ADDED_RASTER_MS = 1
CHANNEL_TOLERANCE = 1
EDITOR_CASE = "World saves cliff projection and prepares the reopened pages for Play"


def png(width, height, pixels):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
    stride = width * 4
    rows = b"".join(b"\0" + pixels[i:i + stride] for i in range(0, len(pixels), stride))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def texture(normal):
    # First scanline is v=0. A red left edge, blue top edge and unequal signed slopes expose flips.
    pixels = bytearray()
    for y in range(SIDE):
        for x in range(SIDE):
            u, v = math.tau * x / SIDE, math.tau * y / SIDE
            dx, dy = .52 * math.sin(u + 2 * v), .24 * math.cos(3 * u - v)
            if normal:
                pixels.extend(round(127.5 * (1 + c)) for c in (dx, dy, math.sqrt(1 - dx*dx - dy*dy)))
            else:
                pixels.extend((215, 80, 40) if x < 14 else (40, 80, 215) if y < 9 else (160, 152, 143))
            pixels.append(255)
    return png(SIDE, SIDE, pixels)


def make_scene(directory, distance, split=True, strength=1, offset=0):
    # Thanks to S. Tarquini et al., TINITALY 1.1, INGV 2023, https://doi.org/10.13127/tinitaly/1.1
    # (CC BY 4.0). Use the attributed 600 m crop and its 1/64 m cooking precision.
    mesh_path = directory.parents[1] / ("pages.json" if split else "continuous.json")
    terrain = json.loads(mesh_path.read_text())
    indices = terrain["indices"]
    data = bytearray()
    views, accessors, meshes = [], [], []

    def accessor(values, count, kind, component=5126):
        offset = len(data)
        data.extend(struct.pack("<" + ("f" if component == 5126 else "I") * len(values), *values))
        views.append(dict(buffer=0, byteOffset=offset, byteLength=len(data)-offset))
        accessors.append(dict(bufferView=len(views)-1, componentType=component, count=count, type=kind))
        return len(accessors)-1

    for page in terrain["pages"]:
        positions, normals, uv = [], [], []
        for x, y, z, nx, ny, nz in page:
            positions.extend((x - offset, y, z - distance))
            normals.extend((nx, ny, nz))
            uv.extend(((x - offset) / REPEAT, (distance - z) / REPEAT))
        count = len(page)
        attributes = dict(POSITION=accessor(positions, count, "VEC3"), NORMAL=accessor(normals, count, "VEC3"),
                          TEXCOORD_0=accessor(uv, count, "VEC2"))
        position = accessors[attributes["POSITION"]]
        for key, operation in (("min", min), ("max", max)):
            position[key] = [operation(positions[i::3]) for i in range(3)]
        meshes.append(dict(primitives=[dict(attributes=attributes, material=0,
                                            indices=accessor(indices, len(indices), "SCALAR", 5125))]))
    directory.mkdir(parents=True)
    yaw = math.degrees(math.atan2(offset, distance))
    (directory.parent / "view.json").write_text(json.dumps(dict(yaw=yaw)))
    (directory / "pages.bin").write_bytes(data)
    for i in range(2):
        (directory / f"{i}.png").write_bytes(texture(i == 1))
    scene = dict(asset=dict(version="2.0"), scene=0, scenes=[dict(nodes=list(range(len(meshes))))],
                 nodes=[dict(mesh=i, name=f"Page {i}") for i in range(len(meshes))], meshes=meshes,
                 buffers=[dict(byteLength=len(data), uri="pages.bin")], bufferViews=views, accessors=accessors,
                 images=[dict(uri=f"{i}.png") for i in range(2)], textures=[dict(source=i) for i in range(2)],
                 materials=[dict(name="Lagazuoi", normalTexture=dict(index=1, scale=strength),
                                 pbrMetallicRoughness=dict(baseColorTexture=dict(index=0),
                                                          metallicFactor=0, roughnessFactor=.7))])
    (directory / "scene.gltf").write_text(json.dumps(scene))


def capture(command, output, extent=()):
    output.mkdir()
    subprocess.run([*command, "--raster-trial", output, *map(str, extent)], cwd=output, timeout=180, check=True)
    report = json.loads((output / "timings.json").read_bytes())
    width, height = report["width"], report["height"]
    frame = (output / "frame.rgba").read_bytes()
    if len(frame) != width * height * 4 or len(set(frame[::4])) < 8:
        raise RuntimeError(f"Missing or flat frame at {output}")
    (output / "frame.png").write_bytes(png(width, height, frame))
    return frame, summarize(report)


def summarize(report):
    """Use complete GPU frames and sum raster intervals within each frame before taking p95."""
    samples = report["samples"]

    def p95(values):
        if len(values) != 100 or not all(math.isfinite(v) and v > 0 for v in values):
            raise ValueError("Expected 100 positive GPU durations")
        return sorted(values)[94] / 1e6

    frame_ms = p95([s["frameNs"] for s in samples])
    passes = [name for name, _ in samples[0]["rasterNs"]]
    count = samples[0]["passCount"]
    for sample in samples:
        if sample["passCount"] != count or [name for name, _ in sample["rasterNs"]] != passes:
            raise ValueError("GPU passes changed within a trial")
        if any(not math.isfinite(t) or t <= 0 for _, t in sample["rasterNs"]):
            raise ValueError("Missing raster pass duration")
    return dict(width=report["width"], height=report["height"], frameMs=frame_ms,
                rasterMs=p95([sum(t for _, t in s["rasterNs"]) for s in samples]),
                passes=passes, passCount=count, checkedReplacement=report.get("checkedReplacement"))


def grid_aspect(frame, width, height):
    """Measure one cell away from the central red stripe on the steep face."""
    x, y = width * 35 // 64, height // 2

    def spacing(start, stride, count, centre, channel):
        edges = []
        previous = False
        for i in range(count):
            index = 4 * (start + stride * i)
            stripe = frame[index + channel] - frame[index + 2 - channel] > 55
            if stripe and not previous:
                edges.append(i)
            previous = stripe
        return min(i for i in edges if i > centre) - max(i for i in edges if i <= centre)

    return spacing(x, width, height, y, 2) / spacing(y * width, 1, width, x, 0)


def compare(a, b):
    if len(a) != len(b):
        raise ValueError("Capture extent changed")
    residual = max(abs(x-y) for x, y in zip(a, b))
    if residual > CHANNEL_TOLERANCE:
        raise ValueError(f"Peak channel difference {residual} exceeds {CHANNEL_TOLERANCE}")
    return residual


def run(editor, play, package, output):
    output.mkdir(parents=True)
    subprocess.run([package / "bin/cliff_pages"], cwd=output, check=True)
    results = {}
    frames = {}
    # Move in whole tiles along a grazing ray so the projected pattern retains its phase.
    cases = [("pages", 80, 0), ("continuous", 80, 0), ("flat", 80, 0)]
    cases.extend((f"grazing-{depth}", depth, 3 * depth) for depth in (24, 48, 96, 192))
    for name, distance, offset in cases:
        case = output / name
        make_scene(case / "source", distance, split=name != "continuous", strength=0 if name == "flat" else 1,
                   offset=offset)
        subprocess.run([editor, EDITOR_CASE], env=dict(os.environ, LUDUS_CLIFF_TRIAL=str(case)), check=True)
        for mode in (["planar", "projected"] if name == "pages" else ["projected"]):
            key = f"{name}-{mode}"
            snapshot = case / f"{mode}.luplay"
            spawn = case / "spawn.txt"
            frame, timing = capture([play, snapshot, spawn.read_text()], case / f"play-{mode}")
            if not name.startswith("grazing"):
                frames[key] = frame
            result = dict(play=timing, snapshot=hashlib.sha256(snapshot.read_bytes()).hexdigest())
            if name == "pages":
                contents = case / f"{mode}.app/Contents"
                shutil.copytree(package / "Cliff.app/Contents", contents)
                assets = contents / "Resources"
                assets.mkdir(exist_ok=True)
                shutil.copyfile(snapshot, assets / "world.luplay")
                release, result["release"] = capture([contents / "MacOS/cliff_player", assets],
                                                     case / f"release-{mode}")
                if any(timing[k] != result["release"][k] for k in ("width", "height")):
                    raise ValueError("Play and Release captures have different dimensions")
                result["maxCode"] = compare(frame, release)
                result["cellAspect"] = grid_aspect(frame, timing["width"], timing["height"])
            results[key] = result
            print(key, result, flush=True)
    if abs(results["pages-projected"]["cellAspect"] - 1) >= abs(results["pages-planar"]["cellAspect"] - 1):
        raise ValueError("The projected grid did not reduce stretch on the south face")
    projected = frames["pages-projected"]
    results["pageResidual"] = compare(projected, frames["continuous-projected"])
    for control in ("pages-planar", "flat-projected"):
        if projected == frames[control]:
            raise ValueError(f"No response against {control}")
    before, after = (results[f"pages-{mode}"]["release"] for mode in ("planar", "projected"))
    results["withinBudget"] = (after["frameMs"] <= FRAME_MS and
                               after["rasterMs"] - before["rasterMs"] <= ADDED_RASTER_MS)
    (output / "results.json").write_text(json.dumps(results, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("editor", "play", "package", "output"):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    run(args.editor.resolve(), args.play.resolve(), args.package.resolve(), args.output.resolve())
