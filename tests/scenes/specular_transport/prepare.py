"""Check bundled PBRT scenes or regenerate them from pinned sources. Only --download uses the network."""
import argparse
import concurrent.futures
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
from urllib.parse import quote
from urllib.request import urlopen

# Thanks to Figueiredo et al., PureLight: Learning Complex Luminaires with Light Tracing,
# SIGGRAPH Asia 2026, https://arxiv.org/abs/2606.04319 (detailed Rough Flower), and
# Zeltner, Georgiev and Jakob, Specular Manifold Sampling for Rendering High-Frequency
# Caustics and Glints, SIGGRAPH 2020, Fig. 18, https://doi.org/10.1145/3386569.3392408.
# Each NOTES.txt describes the departures from the Mitsuba source.
ROOT = Path(__file__).resolve().parent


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
            faces.append(face[::-1] if reverse else face)
    header = ["ply", "format binary_little_endian 1.0", f"element vertex {len(indices)}"]
    header.extend("property float " + field for field in "x y z nx ny nz u v".split())
    header.extend([f"element face {len(faces)}", "property list uchar int vertex_indices", "end_header", ""])
    with output.open("xb") as stream:
        stream.write("\n".join(header).encode())
        for position, texture, normal in indices:
            point = [v * settings.get("scale", 1) for v in records["v"][position]]
            direction = [-v if reverse else v for v in records["vn"][normal]]
            uv = [v * settings.get("uv_scale", 1) for v in records["vt"][texture]]
            stream.write(struct.pack("<8f", *point, *direction, *uv))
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
    if path.suffix == ".obj":
        convert_mesh(data, output, settings)
    else:
        output.write_bytes(data)
    verify(output.read_bytes(), settings["output_sha256"], output)


def check_import(cooker, entry, work):
    result = subprocess.run([cooker, "pbrt", entry, work / entry.stem], check=True, stdout=subprocess.PIPE)
    report = json.loads(result.stdout)
    expected = {"SMS-Figure18": (135172, 6250), "PureLight-Flower": (114724, 7812.5)}
    triangles, radiance = expected[entry.parent.name]
    if entry.name == "with-receivers.pbrt":
        triangles += 4
    cooked = report["cooked"]
    lights = [m["emission"] for m in report["materials"] if m["emissive"]]
    widths = sorted(m["roughness"] ** 2 for m in report["materials"]
                    if "dielectric" in m["sources"] and m["roughness"] > 0.05)
    expected_widths = [0.12, 0.3, 0.3, 0.3, 0.3, 0.6] if entry.parent.name == "PureLight-Flower" else []
    if (report["status"] != "ok" or report["warnings"] or report["errors"]
            or cooked["dropped_vertices"] or cooked["dropped_placements"]
            or len(widths) != len(expected_widths)
            or any(abs(x - y) > 1e-6 for x, y in zip(widths, expected_widths))
            or cooked["indices"] != 3 * triangles or lights != [[radiance] * 3]
            or report["camera"]["source"] != "scene"):
        raise ValueError(f"Unexpected import for {entry}. Inspect the ludus-cook report:\n{result.stdout.decode()}")
    print(f"{entry.parent.name}/{entry.name} passed with {triangles} triangles and no warnings")


def check_entries(cooker, directory, work):
    work.mkdir()
    check_import(cooker, directory / "scene-v4.pbrt", work)
    if directory.name == "PureLight-Flower":
        check_import(cooker, directory / "with-receivers.pbrt", work)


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
