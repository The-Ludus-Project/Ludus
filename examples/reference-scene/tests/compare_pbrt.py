"""Manual whole-image comparison of the installed RT1 CPU oracle with pbrt-v4."""
import argparse
import json
import math
from pathlib import Path
import shutil
import statistics
import struct
import subprocess
import tempfile

from acceptance import digest, hdr_decoder

# Thanks to Aras Pranckevičius, Daily Pathtracer Part 4: Fixes & Mitsuba,
# https://aras-p.info/blog/2018/03/31/Daily-Pathtracer-Part-4-Fixes-Mitsuba/
# for the matched independent-renderer check. Here both renderers contribute
# repeat variance and the comparison is on raw radiance at two depths.
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
REVISION = "b0bdf461ba5dd6504b70ebf0932acc0fe7aa744f"
SIZE = 24
SAMPLES = 512
SEEDS = range(871, 903)
DEPTHS = (1, 4)
STANDARD_ERRORS = 6
MEAN_LIMIT = 0.01


def read_pfm(path, size=SIZE):
    """Read pbrt's unit-scale float RGB, reversing bottom-up scanlines only."""
    with path.open("rb") as stream:
        if stream.readline().strip() != b"PF" or stream.readline().split() != [str(size).encode()] * 2:
            raise ValueError(f"{path}: expected {size}x{size} RGB PFM")
        scale = float(stream.readline())
        data = stream.read()
    if abs(scale) != 1 or len(data) != size * size * 12:
        raise ValueError(f"{path}: unexpected PFM scale or length")
    pixels = list(struct.iter_unpack("<fff" if scale < 0 else ">fff", data))
    if not all(math.isfinite(value) for pixel in pixels for value in pixel):
        raise ValueError(f"{path}: nonfinite radiance")
    return [pixels[y * size + x] for y in reversed(range(size)) for x in range(size)]


def region(x, y):
    """Classify by pixel centre in the projected room, including mixed edge pixels."""
    # Centre before dividing so points on either diagonal tie exactly.
    u = (x + 0.5 - SIZE / 2) / SIZE
    v = (SIZE / 2 - y - 0.5) / SIZE
    if max(abs(u), abs(v)) < 0.25:
        return "back"
    if abs(u) > abs(v):
        return "diffuse" if u < 0 else "conductor"
    if v < 0:
        return "floor"
    distance = 0.98 / v
    if abs(distance - 3) <= 0.45 and abs(distance * u) <= 0.45:
        return "lamp"
    return "ceiling"


def measure(rt1, pbrt):
    """Estimate difference variance for independent sample means, including exact zeros."""
    variance = statistics.variance(rt1) / len(rt1) + statistics.variance(pbrt) / len(pbrt)
    return statistics.fmean(rt1), statistics.fmean(pbrt), variance


def summarize(values):
    # Each sampler addresses pixels independently. Propagate each pixel's
    # variance through the spatial mean, retaining all pixels in the region.
    count = len(values)
    rt1, pbrt, variance = (math.fsum(column) for column in zip(*values))
    error = abs(rt1 - pbrt) / count
    se = math.sqrt(variance) / count
    return dict(rt1=rt1 / count, pbrt=pbrt / count, error=error, standard_error=se,
                difference_interval=[(rt1 - pbrt) / count + sign * STANDARD_ERRORS * se for sign in (-1, 1)],
                score=error / se if se else (None if error else 0),
                passed=error <= STANDARD_ERRORS * se)


def compare(rt1, pbrt):
    if min(len(rt1), len(pbrt)) < 2 or any(len(image) != SIZE**2 for image in rt1 + pbrt):
        raise ValueError("Need at least two complete images from each renderer")
    pixels = []
    regions = {}
    for index in range(SIZE**2):
        x, y = index % SIZE, index // SIZE
        name = region(x, y)
        for channel, label in enumerate("RGB"):
            values = measure([image[index][channel] for image in rt1],
                             [image[index][channel] for image in pbrt])
            pixels.append(dict(x=x, y=y, region=name, channel=label, **summarize([values])))
            for area in (name, "whole"):
                regions.setdefault(area, {}).setdefault(label, []).append(values)
    results = {name: {label: summarize(values) for label, values in channels.items()}
               for name, channels in regions.items()}
    for result in results["whole"].values():
        if result["pbrt"] <= 0:
            raise ValueError("Expected a lit room in each channel")
        result["relative_error"] = result["error"] / result["pbrt"]
        result["passed"] &= result["relative_error"] <= MEAN_LIMIT
    failures = [pixel for pixel in pixels if not pixel["passed"]]
    return dict(passed=not failures and all(row["passed"] for area in results.values() for row in area.values()),
                regions=results, failed_pixel_channels=len(failures),
                largest_standardized=sorted(pixels, key=lambda p: math.inf if p["score"] is None else p["score"],
                                            reverse=True)[:3],
                largest_absolute=sorted(pixels, key=lambda p: p["error"], reverse=True)[:3])


def cook_room(cook, room, directory):
    # The staircase cooker requires this synthetic texture even though no
    # material references it. Leave pbrt's input free of unused textures.
    source = directory / "source"
    source.mkdir()
    shutil.copyfile(ROOT / "tests/goldens/scene_pipeline/source/textures/Wallpaper.tga", source / "Wallpaper.tga")
    shutil.copyfile(ROOT / "LICENSE", source / "LICENSE.txt")
    texture = 'Texture "Unused" "spectrum" "imagemap" "string filename" ["Wallpaper.tga"]'
    (source / "scene-v4.pbrt").write_text(room.replace("WorldBegin", "WorldBegin\n" + texture))
    cooked = directory / "cooked"
    subprocess.run([cook, "cook-materials", source, cooked], check=True, stdout=subprocess.DEVNULL)
    return cooked


def render_depth(args, directory, room, cooked, depth):
    # Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, pbrt-v4 Input
    # File Format, https://pbrt.org/fileformat-v4 (Film, Samplers, Filters,
    # Integrators). Match uniform pixel jitter and avoid half-float rounding.
    scene = directory / "render.pbrt"
    scene.write_text(f'Film "rgb" "integer xresolution" [{SIZE}] "integer yresolution" [{SIZE}] '
                     '"bool savefp16" false\nPixelFilter "box"\nSampler "independent"\n'
                     f'Integrator "path" "integer maxdepth" [{depth}]\n' + room)
    decode = hdr_decoder()
    rt1 = []
    pbrt = []
    fingerprint = None
    for seed in SEEDS:
        destination = directory / f"{depth}-{seed}"
        destination.mkdir()
        subprocess.run([args.binary, cooked, destination, str(SIZE), str(SAMPLES), "cpu", str(depth), str(seed)],
                       check=True, stdout=subprocess.DEVNULL)
        metadata, pixels = decode((destination / "capture.luhdr").read_bytes())
        expected = dict(width=SIZE, height=SIZE, seed=seed, max_depth=depth, roulette_depth=3,
                        traversal="cpu_oracle", center_rays=False, partial=False, target_samples=SAMPLES,
                        minimum_samples=SAMPLES, maximum_samples=SAMPLES, camera_position=[0, 0, -3],
                        environment=[0, 0, 0], light_count=0)
        if any(metadata[key] != value for key, value in expected.items()):
            raise ValueError(f"Unexpected RT1 capture settings: {metadata}")
        if fingerprint is not None and fingerprint != metadata["scene_fingerprint"]:
            raise ValueError("Scene changed between seeds")
        fingerprint = metadata["scene_fingerprint"]
        rt1.append([pixel[:3] for pixel in pixels])
        image = destination / "pbrt.pfm"
        subprocess.run([args.pbrt, "--quiet", "--seed", str(seed), "--spp", str(SAMPLES),
                        "--outfile", image, scene], check=True)
        pbrt.append(read_pfm(image))
    if len(set(map(tuple, rt1))) != len(SEEDS) or len(set(map(tuple, pbrt))) != len(SEEDS):
        raise ValueError("Repeated image across seeds, check sampler and seed support")
    return dict(scene_fingerprint=fingerprint, profile=metadata["profile"], **compare(rt1, pbrt))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("cook", "binary", "pbrt", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    room = (HERE / "room.pbrt").read_text()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as scratch:
        directory = Path(scratch).resolve()
        cooked = cook_room(args.cook, room, directory)
        results = {}
        for depth in DEPTHS:
            print(f"Comparing depth {depth} over {len(SEEDS)} seeds", flush=True)
            results[depth] = render_depth(args, directory, room, cooked, depth)
    report = dict(required_pbrt_revision=REVISION, pbrt_binary_sha256=digest(args.pbrt.read_bytes()),
                  room_sha256=digest(room.encode()), size=SIZE, spp=SAMPLES, seeds=list(SEEDS),
                  standard_errors=STANDARD_ERRORS, relative_limit=MEAN_LIMIT, depths=results)
    args.output.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n")
    if not all(result["passed"] for result in results.values()):
        raise SystemExit(f"Radiance disagreement. Inspect the regions and largest errors in {args.output}")


if __name__ == "__main__":
    main()
