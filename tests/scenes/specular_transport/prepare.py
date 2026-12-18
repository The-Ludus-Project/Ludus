"""Check bundled PBRT scenes or regenerate them from pinned sources. Only --download uses the network."""
import argparse
import concurrent.futures
import hashlib
import json
import math
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
from urllib.parse import quote
from urllib.request import urlopen
import zlib

# Thanks to Figueiredo et al., PureLight: Learning Complex Luminaires with Light Tracing,
# SIGGRAPH Asia 2026, https://arxiv.org/abs/2606.04319 (detailed Rough Flower), and
# Zeltner, Georgiev and Jakob, Specular Manifold Sampling for Rendering High-Frequency
# Caustics and Glints, SIGGRAPH 2020, Fig. 18, https://doi.org/10.1145/3386569.3392408.
# Each NOTES.txt describes the departures from the Mitsuba source.
ROOT = Path(__file__).resolve().parent
PLY_VERTEX_WITH_UV = struct.Struct("<8f")


def verify(data, expected, name):
    if hashlib.sha256(data).hexdigest() != expected:
        raise ValueError(f"Unexpected SHA-256 for {name}. Check the pinned revision and use a fresh cache.")


def convert_mesh(data, output, settings):
    """Convert these triangle-only OBJs, splitting vertices at UV seams and normal boundaries."""
    records = {"v": [], "vt": [], "vn": []}
    indices = {}
    faces = []
    reverse = settings.get("reverse", False)
    for line in data.decode().splitlines():
        fields = line.split()
        if not fields:
            continue
        if fields[0] in records:
            records[fields[0]].append(list(map(float, fields[1:])))
        elif fields[0] == "f":
            face = []
            for corner in fields[1:]:
                key = tuple(int(value) - 1 for value in corner.split("/"))
                face.append(indices.setdefault(key, len(indices)))
            if len(face) != 3:
                raise ValueError(f"Expected triangulated input for {output}")
            faces.append(face[::-1] if reverse or settings.get("flip_winding") else face)
    header = ["ply", "format binary_little_endian 1.0", f"element vertex {len(indices)}"]
    header.extend("property float " + field for field in "x y z nx ny nz u v".split())
    header.extend([f"element face {len(faces)}", "property list uchar int vertex_indices", "end_header", ""])
    with output.open("xb") as stream:
        stream.write("\n".join(header).encode())
        for position, texture, normal in indices:
            point = [v * settings.get("scale", 1) for v in records["v"][position]]
            direction = [-v if reverse else v for v in records["vn"][normal]]
            uv = [v * settings.get("uv_scale", 1) for v in records["vt"][texture]]
            stream.write(PLY_VERTEX_WITH_UV.pack(*point, *direction, *uv))
        for face in faces:
            stream.write(struct.pack("<B3i", 3, *face))


# Thanks to Yaoyi Bai for the Glass Chandelier meshes from Neural Complex Luminaires:
# Representation and Rendering, https://github.com/VElysianP/mitsuba_scenes/tree/main/glassChandelier_livingroom
# Only the three pinned, single-shape Mitsuba v4 files with float32 positions, normals and UVs are supported.
def convert_serialized(data, output, settings):
    if data[:4] != bytes.fromhex("1c040400"):
        raise ValueError("Expected Mitsuba serialized version 4")
    mesh = zlib.decompress(data[4:])
    start = mesh.index(b"\0", 4) + 1
    vertices, triangles = struct.unpack_from("<QQ", mesh, start)
    offset = start + 16
    if struct.unpack_from("<I", mesh)[0] != 0x1003 or len(mesh) != offset + 32 * vertices + 12 * triangles:
        raise ValueError("Unexpected chandelier mesh layout")
    points = list(struct.iter_unpack("<3f", mesh[offset:offset + 12 * vertices]))
    normals = list(struct.iter_unpack("<3f", mesh[offset + 12 * vertices:offset + 24 * vertices]))
    faces = []
    for i, j, k in struct.iter_unpack("<3I", mesh[offset + 32 * vertices:]):
        a, b, c = (x - y for x, y in zip(points[j], points[i]))
        x, y, z = (x - y for x, y in zip(points[k], points[i]))
        cross = (b * z - c * y, c * x - a * z, a * y - b * x)
        # Much of the original winding opposes the authored shading normals. Match them for dielectric entry.
        if sum(u * v for index in (i, j, k) for u, v in zip(cross, normals[index])) < 0:
            j, k = k, j
            cross = tuple(-v for v in cross)
        for index in (i, j, k):
            if normals[index] == (0, 0, 0):
                normals[index] = tuple(v / math.hypot(*cross) for v in cross)
        faces.append((i, j, k))
    header = ["ply", "format binary_little_endian 1.0", f"element vertex {vertices}"]
    header.extend("property float " + field for field in "x y z nx ny nz".split())
    header.extend([f"element face {triangles}", "property list uchar int vertex_indices", "end_header", ""])
    with output.open("xb") as stream:
        stream.write("\n".join(header).encode())
        for point, normal in zip(points, normals):
            stream.write(struct.pack("<6f", *(v * settings["scale"] for v in point), *normal))
        for face in faces:
            stream.write(struct.pack("<B3i", 3, *face))


def prepare_asset(scene, relative, settings, cache, destination, download):
    path = cache / relative
    if not path.exists() and download:
        upstream = relative if relative == "LICENSE" else scene["directory"] + "/" + relative
        url = f"https://raw.githubusercontent.com/{scene['repository']}/{scene['revision']}/{quote(upstream)}"
        with urlopen(url, timeout=60) as response:
            data = response.read()
        verify(data, settings["sha256"], url)
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as stream:
            stream.write(data)
    if not path.is_file():
        raise FileNotFoundError(f"Missing {path}. Run prepare.py with --download to populate the cache.")
    data = path.read_bytes()
    verify(data, settings["sha256"], path)
    output = destination / settings["output"]
    if path.suffix == ".serialized":
        convert_serialized(data, output, settings)
    elif path.suffix == ".obj":
        convert_mesh(data, output, settings)
    else:
        output.write_bytes(data)
    verify(output.read_bytes(), settings["output_sha256"], output)


def check_import(cooker, entry, work):
    result = subprocess.run([cooker, "pbrt", entry, work / entry.stem], check=True, stdout=subprocess.PIPE)
    report = json.loads(result.stdout)
    expected = {
        ("SMS-Figure18", "scene-v4.pbrt"): (135172, [6250] * 3, []),
        ("PureLight-Flower", "scene-v4.pbrt"): (114724, [7812.5] * 3, [0.12, 0.3, 0.3, 0.3, 0.3, 0.6]),
        ("PureLight-Flower", "with-receivers.pbrt"): (114728, [7812.5] * 3, [0.12, 0.3, 0.3, 0.3, 0.3, 0.6]),
        ("GlassChandelier", "scene-v4.pbrt"): (278610, [382.5, 370.5, 345], [0.3]),
        ("GlassChandelier", "direct.pbrt"): (162426, [382.5, 370.5, 345], []),
    }
    triangles, radiance, expected_widths = expected[entry.parent.name, entry.name]
    cooked = report["cooked"]
    lights = [m["emission"] for m in report["materials"] if m["emissive"]]
    widths = sorted(m["roughness"] ** 2 for m in report["materials"]
                    if "dielectric" in m["sources"] and m["roughness"] > 0.05)
    if (report["status"] != "ok" or report["warnings"] or report["errors"]
            or cooked["dropped_vertices"] or cooked["dropped_placements"]
            or len(widths) != len(expected_widths)
            or any(abs(x - y) > 1e-6 for x, y in zip(widths, expected_widths))
            or cooked["indices"] != 3 * triangles or lights != [radiance]
            or report["camera"]["source"] != "scene"):
        raise ValueError(f"Unexpected import for {entry}. Inspect the ludus-cook report:\n{result.stdout.decode()}")
    print(f"{entry.parent.name}/{entry.name} passed with {triangles} triangles and no warnings")


def compute_flower_mesh_radius(path):
    """Read the baked positions written by convert_mesh, in the fixture's local frame."""
    header, data = path.read_bytes().split(b"end_header\n", 1)
    count = int(next(line.split()[-1] for line in header.splitlines() if line.startswith(b"element vertex ")))
    vertices = PLY_VERTEX_WITH_UV.iter_unpack(data[:count * PLY_VERTEX_WITH_UV.size])
    return max(math.hypot(x, y, z) for x, y, z, *_ in vertices)


def check_flower_receivers(directory):
    # Thanks to Figueiredo et al., PureLight: Learning Complex Luminaires with Light Tracing,
    # SIGGRAPH Asia 2026, §§3.4 and 4.6, https://arxiv.org/pdf/2606.04319v3#page=9.
    # Apply their exterior shading-point assumption to our two quads without a learned model.
    fixture = (directory / "fixture.pbrtinc").read_text()
    meshes = re.findall(r'"string filename"\s*\[\s*"([^"]+\.ply)"\s*\]', fixture)
    if not meshes:
        raise ValueError("No Flower meshes found. Check the PLY references in fixture.pbrtinc.")
    radius = max(compute_flower_mesh_radius(directory / name) for name in meshes)
    entry = directory / "with-receivers.pbrt"
    positions = re.findall(r'"point3 P"\s*\[([^]]+)\]', entry.read_text())
    if len(positions) != 2:
        raise ValueError(f"Expected the floor and back wall in {entry}. Restore both receiver quads.")
    corners = []
    for points in positions:
        coordinates = list(map(float, points.split()))
        if len(coordinates) != 12:
            raise ValueError(f"Restore four XYZ positions per receiver quad in {entry}.")
        corners.append([coordinates[i:i + 3] for i in range(0, len(coordinates), 3)])
    floor, wall = corners
    # Keeping every corner in the exterior half-space also keeps both triangle interiors clear.
    if not all(y < -radius for _, y, _ in floor) or not all(z > radius for _, _, z in wall):
        raise ValueError(f"Move the floor below y = {-radius:.6f} and the wall beyond z = {radius:.6f} "
                         f"in {entry} to clear the Flower bounding sphere.")
    if floor[1:3] != [wall[0], wall[3]]:
        raise ValueError(f"Join the bottom edge of the wall to the back edge of the floor in {entry}.")


def check_entries(cooker, directory, work):
    work.mkdir()
    check_import(cooker, directory / "scene-v4.pbrt", work)
    if directory.name == "PureLight-Flower":
        check_flower_receivers(directory)
        check_import(cooker, directory / "with-receivers.pbrt", work)
    if directory.name == "GlassChandelier":
        check_import(cooker, directory / "direct.pbrt", work)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--download", action="store_true")
    parser.add_argument("--cook", type=Path, help="Verify all imports with this ludus-cook executable")
    args = parser.parse_args()
    manifest = json.loads((ROOT / "assets.json").read_text())
    if args.output is None and args.cache is None and not args.download and args.cook:
        with tempfile.TemporaryDirectory(dir=Path.cwd()) as temporary:
            for name, scene in manifest.items():
                for spec in scene["files"].values():
                    path = ROOT / name / spec["output"]
                    verify(path.read_bytes(), spec["output_sha256"], path)
                check_entries(args.cook.resolve(), ROOT / name, Path(temporary) / name)
        return
    if args.cache is None or args.output is None:
        parser.error("Use --cook to check bundled scenes or supply both --cache and --output to regenerate them.")
    if args.output.exists():
        parser.error("Choose a new output directory to preserve previous runs.")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as temporary:
        root = Path(temporary) / "scenes"
        for name, scene in manifest.items():
            destination = root / name
            generated = {spec["output"] for spec in scene["files"].values()}
            shutil.copytree(ROOT / name, destination, ignore=lambda directory, names: generated)
            with concurrent.futures.ThreadPoolExecutor(4) as pool:
                jobs = [pool.submit(prepare_asset, scene, path, spec, args.cache / name, destination, args.download)
                        for path, spec in scene["files"].items()]
                for job in jobs:
                    job.result()
            if args.cook:
                check_entries(args.cook.resolve(), destination, Path(temporary) / name)
        root.rename(args.output)


if __name__ == "__main__":
    main()
