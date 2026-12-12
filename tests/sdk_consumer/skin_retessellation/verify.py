#!/usr/bin/env python3
"""Cook and compare RT1 skin retessellation captures from the native Editor and installed SDK."""

import argparse
from dataclasses import dataclass
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts" / "python"))
from capture_hdr import decode  # noqa: E402

EXTENT = 112
SAMPLES = 64
SEEDS = tuple(range(871, 877))
DEPTH = 4
PAIRED_STANDARD_ERRORS = 5
MAX_RELATIVE_PAIRED_UNCERTAINTY = 0.05
CAMERA_Z_WORLD = -0.25
VIEW_HALF_SPAN_WORLD = 0.55
SPOT_RADIUS_WORLD = 0.01
APERTURE_Z_WORLD = -0.5
LIGHT_Z_WORLD = -2
LIGHT_HALF_WIDTH_WORLD = 0.018
LIGHT_RADIANCE = 3 * (LIGHT_Z_WORLD / (2 * LIGHT_HALF_WIDTH_WORLD)) ** 2
SPOT_SUPPORT_WORLD = SPOT_RADIUS_WORLD + math.sqrt(2) * LIGHT_HALF_WIDTH_WORLD * (
    -APERTURE_Z_WORLD / (APERTURE_Z_WORLD - LIGHT_Z_WORLD)
)
REGION_GAP_WORLD = 0.001
REGION_EDGE_WORLD = 0.04
RADII_WORLD = (0.030, 0.05, 0.10, 0.20, 0.35, 0.50)
TRAVERSALS = {"cpu": "cpu_oracle", "gpu": "gpu_compute"}
FIXTURES = ("uniform", "unequal", "disconnected")
UNIFORM_CUTS_WORLD = (-3, -2, -1, 0, 1, 2, 3)
UNEQUAL_CUTS_WORLD = (-3, -0.5, -0.0625, -0.01, 0.015, 0.5, 3)


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


class Mesh:
    def __init__(self, name, material):
        self.name = name
        self.material = material
        self.positions = []
        self.polygons = []

    def quad(self, corners):
        first = len(self.positions)
        self.positions.extend(corners)
        self.polygons.append(list(range(first, first + len(corners))))

    def grid(self, first, second, position):
        for a, b in zip(first, first[1:]):
            for c, d in zip(second, second[1:]):
                self.quad((position(a, c), position(b, c), position(b, d), position(a, d)))

    def source(self):
        return dict(name=self.name, material=self.material, positions=self.positions, polygons=self.polygons)


def slab(x_cuts, y_cuts, *, disconnected=False):
    """Tile a closed 1 m thick slab, sharing all boundary cuts with its side faces."""
    skin = Mesh("Slab", "Skin")
    skin.grid(y_cuts, x_cuts, lambda y, x: (x, y, 0))
    skin.grid(x_cuts, y_cuts, lambda x, y: (x, y, 1))
    skin.grid((0, 1), y_cuts, lambda z, y: (x_cuts[0], y, z))
    skin.grid(y_cuts, (0, 1), lambda y, z: (x_cuts[-1], y, z))
    skin.grid(x_cuts, (0, 1), lambda x, z: (x, y_cuts[0], z))
    skin.grid((0, 1), x_cuts, lambda z, x: (x, y_cuts[-1], z))
    if disconnected:
        # Add the dark region to the very same mesh and slot. The gap leaves it
        # within diffusion reach without sharing any corners with the slab.
        skin.grid(y_cuts, (REGION_EDGE_WORLD, UNIFORM_CUTS_WORLD[-1]), lambda y, x: (x, y, 0))
    return skin.source()


def front_triangle_statistics(cuts):
    widths = [right - left for left, right in zip(cuts, cuts[1:])]
    areas = [0.5 * width * height for width in widths for height in widths]
    return dict(triangles=2 * len(areas), area_world=2 * math.fsum(areas),
                largest_to_smallest=max(areas) / min(areas))


def aperture():
    screen = Mesh("Spot aperture", "Black screen")
    sides = 64
    # Project the aperture from the emitter centre to the slab's z=0 face.
    radius = SPOT_RADIUS_WORLD * (APERTURE_Z_WORLD - LIGHT_Z_WORLD) / -LIGHT_Z_WORLD

    def corner(side, distance):
        angle = math.tau * (side % sides) / sides
        return (distance * math.cos(angle), distance * math.sin(angle), APERTURE_Z_WORLD)

    for side in range(sides):
        screen.quad((corner(side, radius), corner(side, 5),
                     corner(side + 1, 5), corner(side + 1, radius)))
    return screen.source()


def scene_source(name):
    if name == "disconnected":
        skin = slab((-3, -2, -1, 0, REGION_EDGE_WORLD - REGION_GAP_WORLD), UNIFORM_CUTS_WORLD,
                    disconnected=True)
    else:
        cuts = UNIFORM_CUTS_WORLD if name == "uniform" else UNEQUAL_CUTS_WORLD
        skin = slab(cuts, cuts)
    fov = math.degrees(2 * math.atan(VIEW_HALF_SPAN_WORLD / -CAMERA_Z_WORLD))
    emitter = Mesh("Spot source", "Emitter")
    edge_world = LIGHT_HALF_WIDTH_WORLD
    emitter.quad(((-edge_world, -edge_world, LIGHT_Z_WORLD), (edge_world, -edge_world, LIGHT_Z_WORLD),
                  (edge_world, edge_world, LIGHT_Z_WORLD), (-edge_world, edge_world, LIGHT_Z_WORLD)))
    return {
        "format": "ludus.scene",
        "version": 1,
        "name": f"Skin retessellation ({name})",
        "camera": {"eye": [0, 0, CAMERA_Z_WORLD], "target": [0, 0, 0], "up": [0, 1, 0],
                   "vertical_fov_degrees": fov},
        "materials": [
            {"name": "Skin", "model": "skin", "base_color": [0.8, 0.6, 0.4],
             "roughness": 0.5, "scattering_distance": [0.04, 0.02, 0.01]},
            {"name": "Black screen", "model": "diffuse", "base_color": [0, 0, 0]},
            {"name": "Emitter", "model": "metallic_roughness", "base_color": [1, 1, 1], "roughness": 1,
             "emission": {"radiance": [LIGHT_RADIANCE] * 3, "two_sided": False}},
        ],
        "objects": [skin, aperture(), emitter.source()],
    }


@dataclass
class Capture:
    metadata: dict
    pixels: list


def read_capture(path, traversal, seed):
    metadata, pixels = decode(path.read_bytes())
    expected = dict(
        width=EXTENT, height=EXTENT, target_samples=SAMPLES, minimum_samples=SAMPLES, maximum_samples=SAMPLES,
        seed=seed, max_depth=DEPTH, roulette_depth=3, partial=False, center_rays=False,
        traversal=traversal, material_profile="single_scattering", light_sampling="uniform_area",
        camera_position=[0, 0, CAMERA_Z_WORLD], environment=[0, 0, 0], light_count=0,
        optical_wavelength_world=0, medium=None,
    )
    for key, value in expected.items():
        require(metadata.get(key) == value, f"{path}: expected {key}={value}, got {metadata.get(key)}")
    return Capture(metadata, pixels)


PIXEL_STEP_WORLD = 2 * VIEW_HALF_SPAN_WORLD / EXTENT
PIXEL_AREA_WORLD = PIXEL_STEP_WORLD ** 2


def surface_centres():
    """Pixel centres on the front plane, with camera right along negative world X."""
    for row in range(EXTENT):
        for column in range(EXTENT):
            yield ((EXTENT / 2 - column - 0.5) * PIXEL_STEP_WORLD,
                   (EXTENT / 2 - row - 0.5) * PIXEL_STEP_WORLD)


# Thanks to Nathan A. Carr, Jesse D. Hall and John C. Hart, GPU Algorithms for Radiosity and
# Subsurface Scattering (GH '03), §4, Eqs. 5–10 and §4.1.
# https://people.computing.clemson.edu/~geist/seminar/p51-carr.pdf
# Integrate over physical surface area. RT1 estimates normalized diffusion through its surface
# queries; the detector below uses identical world-space cells for both input triangulations.
def make_radial_bins():
    bins = [[] for _ in RADII_WORLD]
    for index, (x, y) in enumerate(surface_centres()):
        radius = math.hypot(x, y)
        for outer, indices in zip(RADII_WORLD, bins):
            if radius < outer:
                indices.append(index)
                break
    require(all(bins), "A radial bin has no detector cells")
    require(RADII_WORLD[0] > SPOT_SUPPORT_WORLD + PIXEL_STEP_WORLD / math.sqrt(2),
            "A spill bin can receive direct specular light")
    return bins


def measure(capture, bins, channel):
    sums = [math.fsum(capture.pixels[index][channel] for index in indices) for indices in bins]
    means = [value / len(indices) for value, indices in zip(sums, bins)]
    return [*means, math.fsum(sums) * PIXEL_AREA_WORLD, math.fsum(sums[1:]) * PIXEL_AREA_WORLD]


def estimate(values):
    return dict(mean=statistics.mean(values), standard_error=statistics.stdev(values) / math.sqrt(len(values)))


def compare_metrics(left, right, label, bins):
    """Compare paired estimates with 5 SE and a floor for renderer rounding."""
    metrics = {}
    names = [f"radial_to_{radius:g}_m" for radius in RADII_WORLD] + ["integrated", "integrated_spill"]
    for channel, color in enumerate("rgb"):
        left_values = list(zip(*(measure(capture, bins, channel) for capture in left)))
        right_values = list(zip(*(measure(capture, bins, channel) for capture in right)))
        peak = statistics.mean(left_values[0])
        require(peak > 0, f"{label}/{color}: the central bin is unlit")
        for name, a, b in zip(names, left_values, right_values):
            left_stats, right_stats = estimate(a), estimate(b)
            delta = estimate([x - y for x, y in zip(a, b)])
            # Use one scale for the profile, and the corresponding disk integral
            # for the energy metrics. Preserve the measured seed error separately.
            scale = left_stats["mean"] if name.startswith("integrated") else peak
            floor = 1e-5 * scale
            limit = floor + PAIRED_STANDARD_ERRORS * delta["standard_error"]
            require(abs(delta["mean"]) <= limit, f"{label}/{color}/{name}: {delta}, limit {limit}")
            metrics[f"{color}/{name}"] = dict(left=left_stats, right=right_stats, difference=delta, floor=floor)
        for name in ("integrated", "integrated_spill"):
            result = metrics[f"{color}/{name}"]
            signal = min(result["left"]["mean"], result["right"]["mean"])
            require(signal > 0, f"{label}/{color}/{name}: no positive reflected signal")
            paired_uncertainty = PAIRED_STANDARD_ERRORS * result["difference"]["standard_error"]
            require(paired_uncertainty <= MAX_RELATIVE_PAIRED_UNCERTAINTY * signal,
                    f"{label}/{color}/{name}: paired uncertainty {paired_uncertainty} cannot resolve a 5% change")
    return metrics


def check_leak(disconnected, connected):
    """Check the same shadowed probe cells with and without a connected path to the spot."""
    half_pixel = PIXEL_STEP_WORLD / 2
    probes = [index for index, (x, y) in enumerate(surface_centres())
              if abs(y) < REGION_EDGE_WORLD
              and REGION_EDGE_WORLD + half_pixel < x < 2 * REGION_EDGE_WORLD]
    require(probes, "The disconnected region has no detector cells")
    require(all(disconnected.pixels[index][:3] == (0, 0, 0) for index in probes),
            "Light crossed the disconnected skin gap")
    require(all(max(connected.pixels[index][channel] for index in probes) > 0 for channel in range(3)),
            "No scattered light reached the same shadowed probes in the connected slab")
    return dict(black_pixels=len(probes), connected_pixels=len(probes))


def compare_replay(editor, sdk, name):
    require(sdk.metadata["world_to_clip"] == editor.metadata["world_to_clip"], f"{name}: camera changed")
    peak = max(max(pixel[:3]) for pixel in editor.pixels)
    require(peak > 0, f"{name}: replay of an unlit fixture")
    differences = [max(abs(x - y) for x, y in zip(a[:3], b[:3])) / peak
                   for a, b in zip(editor.pixels, sdk.pixels)]
    result = dict(mean=statistics.mean(differences), maximum=max(differences))
    # Leave room for rare binary32 path/triangle tie breaks between the two
    # consumers. Compare every raw pixel, including the pixels outside the disk.
    require(result["mean"] <= 1e-5 and result["maximum"] <= 0.005, f"{name}: SDK vs Editor {result}")
    return result


def run(command, log, **kwargs):
    with log.open("w") as stream:
        result = subprocess.run([str(part) for part in command], stdout=stream, stderr=subprocess.STDOUT,
                                timeout=900, **kwargs)
    require(result.returncode == 0, f"{command[0]} exited with {result.returncode}. See {log}")


def qualify(cooker, editor, sdk, output):
    bins = make_radial_bins()
    uniform = front_triangle_statistics(UNIFORM_CUTS_WORLD)
    unequal = front_triangle_statistics(UNEQUAL_CUTS_WORLD)
    require(uniform["triangles"] == unequal["triangles"] and uniform["area_world"] == unequal["area_world"],
            "The slab triangulations must cover the same area with the same triangle count")
    require(uniform["largest_to_smallest"] == 1 and unequal["largest_to_smallest"] >= 1000,
            "The study needs both uniform and strongly unequal front-face triangle areas")
    records = dict(
        front_faces=dict(uniform=uniform, unequal=unequal),
        bins=[dict(outer_radius_world=radius, cells=len(indices))
              for radius, indices in zip(RADII_WORLD, bins)],
        cell_area_world=PIXEL_AREA_WORLD,
        fixtures={},
        comparisons={},
    )
    captures = {}
    for name in FIXTURES:
        root = output / name
        root.mkdir()
        source = root / "slab.luscene.json"
        source.write_text(json.dumps(scene_source(name)) + "\n")
        run([cooker, "import", source, root], root / "cook.log")
        report = json.loads((root / "import-report.json").read_text())
        require(report["source"]["lights"]["area"] == 1 and report["cooked"]["dropped_placements"] == 0
                and report["cooked"]["indices"] == report["source"]["indices"],
                f"{name}: cooker did not retain the complete lit fixture")
        cooked = root / "scene.luscn"
        scene_sha256 = hashlib.sha256(cooked.read_bytes()).hexdigest()
        environment = {**os.environ, "QT_QPA_PLATFORM": "offscreen", "LUDUS_SKIN_RETESS_CAPTURE": str(root)}
        run([editor, "[.skin-retessellation]"], root / "editor.log", env=environment)
        seeds = SEEDS if name != "disconnected" else SEEDS[:1]
        captures[name] = {
            mode: [read_capture(root / f"editor-{mode}-{seed}.luhdr", traversal, seed) for seed in seeds]
            for mode, traversal in TRAVERSALS.items()
        }
        sdk_captures = {}
        comparisons = {}
        for mode, traversal in TRAVERSALS.items():
            destination = root / f"sdk-{mode}"
            destination.mkdir()
            arguments = [sdk, root, destination, EXTENT, SAMPLES]
            if mode == "gpu":
                arguments.append("gpu-compute")
            run(arguments, destination / "capture.log", cwd=destination)
            sdk_captures[mode] = read_capture(destination / "capture.luhdr", traversal, SEEDS[0])
            comparisons[mode] = compare_replay(captures[name][mode][0], sdk_captures[mode], f"{name}/{mode}")
        require(hashlib.sha256(cooked.read_bytes()).hexdigest() == scene_sha256, f"{name}: cooked input changed")
        evidence = dict(scene_sha256=scene_sha256,
                        editor={mode: [capture.metadata for capture in images]
                                for mode, images in captures[name].items()},
                        sdk={mode: capture.metadata for mode, capture in sdk_captures.items()},
                        replay_difference_relative_to_peak=comparisons)
        if name == "disconnected":
            evidence["leak"] = {
                f"{consumer}/{mode}": check_leak(capture, captures["uniform"][mode][0])
                for consumer, variants in (("editor", {m: images[0] for m, images in captures[name].items()}),
                                           ("sdk", sdk_captures))
                for mode, capture in variants.items()
            }
        records["fixtures"][name] = evidence

    for name in FIXTURES[:2]:
        key = f"{name}/gpu_vs_cpu"
        records["comparisons"][key] = compare_metrics(captures[name]["gpu"], captures[name]["cpu"], key, bins)
    for mode in TRAVERSALS:
        key = f"{mode}/unequal_vs_uniform"
        records["comparisons"][key] = compare_metrics(captures["unequal"][mode], captures["uniform"][mode], key, bins)
    (output / "evidence.json").write_text(json.dumps(records, indent=2) + "\n")
    for name, evidence in records["fixtures"].items():
        print(f"{name} {evidence['scene_sha256']}: Editor and SDK admitted both RT1 modes. "
              f"Raw RGB differences relative to peak {evidence['replay_difference_relative_to_peak']}")
        if name == "disconnected":
            print(f"Disconnected control {evidence['leak']}")
    for name, metrics in records["comparisons"].items():
        for key, result in metrics.items():
            print(f"{name}/{key}: {result['left']['mean']:.8g} vs {result['right']['mean']:.8g}, "
                  f"paired difference {result['difference']['mean']:.3g} "
                  f"+/- {result['difference']['standard_error']:.3g} (SE)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cook", type=Path, required=True)
    parser.add_argument("--editor-tests", type=Path, required=True)
    parser.add_argument("--sdk-capture", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    evidence = Path(tempfile.mkdtemp(prefix="run-", dir=output))
    print(f"Capture evidence directory {evidence}", flush=True)
    qualify(args.cook.resolve(), args.editor_tests.resolve(), args.sdk_capture.resolve(), evidence)
    print(evidence / "evidence.json")


if __name__ == "__main__":
    main()
