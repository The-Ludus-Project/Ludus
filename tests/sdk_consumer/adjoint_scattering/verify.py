#!/usr/bin/env python3
"""Check the saved World's raw RT1 captures and replay it on an installed SDK."""
import argparse
from collections import Counter
from functools import cache
from math import radians, sqrt, tan
import os
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts" / "python"))
from capture_hdr import decode  # noqa: E402

EXTENT = 96
SAMPLES = 256
SEED = 871
DEPTH = 4
EYE = (0.0, 0.0, -80.0)
HALF_VIEW = tan(radians(6.0))
SHARED_NORMAL = (0.992546152, 0.0, 0.121869343)
REFLECTANCE = 0.043894736003448245
EDGE_MARGIN = 0.02
BLACK = (0, 0, 0)
COLORS = ((1, 0, 0), (0, 1, 0), (0, 0, 1))


def require(condition, message):
    if not condition:
        raise ValueError(message)


def add(a, b):
    return tuple(x + y for x, y in zip(a, b))


def subtract(a, b):
    return tuple(x - y for x, y in zip(a, b))


def scale(vector, factor):
    return tuple(component * factor for component in vector)


def dot(a, b):
    return sum(x * y for x, y in zip(a, b))


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def unit(vector):
    return scale(vector, 1.0 / sqrt(dot(vector, vector)))


def camera_ray(column, row):
    return unit(((1 - 2 * column / EXTENT) * HALF_VIEW, (1 - 2 * row / EXTENT) * HALF_VIEW, 1))


def intersect(direction, vertices):
    a, b, c = vertices
    first = subtract(b, a)
    second = subtract(c, a)
    normal = unit(cross(first, second))
    point = add(EYE, scale(direction, dot(subtract(a, EYE), normal) / dot(direction, normal)))
    offset = subtract(point, a)
    first_square = dot(first, first)
    second_square = dot(second, second)
    mixed = dot(first, second)
    det = first_square * second_square - mixed * mixed
    u = (second_square * dot(offset, first) - mixed * dot(offset, second)) / det
    v = (first_square * dot(offset, second) - mixed * dot(offset, first)) / det
    return point, normal, (1 - u - v, u, v)


# Thanks to Alexander Reshetov, Alexei Soupikov and William R. Mark, Consistent
# Normal Interpolation (SIGGRAPH Asia 2010), https://doi.org/10.1145/1882261.1866168.
# Check the existing side rule with ordinary interpolation and mirror reflection.
def predict_edge(column, row, center, face_normals):
    """Intersect each convex ridge face and classify the independent escaped ray."""
    direction = camera_ray(column, row)
    lower, upper = (4, center - 1.65, 0), (4, center + 1.65, 0)
    triangles = (((3, center, 4), lower, upper), ((5, center, -2), upper, lower))
    for face, triangle in enumerate(triangles):
        point, geometric, barycentric = intersect(direction, triangle)
        if min(barycentric) < EDGE_MARGIN:
            continue
        outer = barycentric[0]
        shading = geometric if face_normals else unit(add(scale(geometric, outer), scale(SHARED_NORMAL, 1 - outer)))
        # Authored normals point out of glass. The eye is on the inside on both
        # faces, so a geometrically admitted reflected ray has a negative dot.
        cosine = dot(direction, shading)
        require(0 < cosine < sqrt(1 - (1 / 1.5) ** 2), "ridge left the total-internal-reflection fixture")
        reflected = subtract(direction, scale(shading, 2 * cosine))
        side = dot(reflected, geometric)
        if abs(side) < EDGE_MARGIN:
            return None
        if side > 0:
            return face, BLACK
        endpoint = add(point, scale(reflected, (6 - point[2]) / reflected[2]))
        x, y, _ = endpoint
        if abs(y - center) >= 0.60 or x <= -5.9 or x >= 5.9 or min(abs(x), abs(x - 1.55)) < 0.05:
            return None
        band = 0 if x < 0 else 1 if x < 1.55 else 2
        return face, COLORS[band]
    return None


@cache
def interface_probes(center):
    half_span = HALF_VIEW * -EYE[2]
    columns = [column for column in range(EXTENT) if abs((1 - (2 * column + 1) / EXTENT) * half_span) < 0.28]
    rows = [row for row in range(EXTENT) if abs((1 - (2 * row + 1) / EXTENT) * half_span - center) < 0.35]
    return tuple(row * EXTENT + column for row in rows for column in columns)


INTERFACES = ((5, REFLECTANCE, 4 / 9), (2, REFLECTANCE, 9 / 4), (-1, 0, 1), (-4, 1, 0))


def check_interfaces(label, pixels):
    for center, reflectance, weight in INTERFACES:
        region = [pixels[index] for index in interface_probes(center)]
        require(len(region) >= 8, "insufficient interface samples")
        for red, green, blue, samples in region:
            # Each unit reflected path adds one red count. Every remaining draw
            # must carry the conditional transmission weight to the green window.
            reflected = round(red * samples)
            require(0 <= reflected <= samples and abs(red * samples - reflected) <= 0.001,
                    f"{label} y={center}: reflection is not a count of unit red weights ({red=})")
            require(abs(green - (1 - reflected / samples) * weight) <= 0.002 and blue == 0,
                    f"{label} y={center}: directional markers or per-branch throughput disagree ({red=}, {green=}, {blue=})")
        red, green, blue = (sum(pixel[channel] for pixel in region) / len(region) for channel in range(3))
        tolerance = 5 * sqrt(reflectance * (1 - reflectance) / (len(region) * SAMPLES)) + 0.003
        require(abs(red - reflectance) <= tolerance, f"{label} y={center}: R={red}, expected {reflectance}")
        if weight > 0:
            transmitted_weight = green / (1 - red)
            require(abs(transmitted_weight - weight) <= 0.002,
                    f"{label} y={center}: conditional T weight {transmitted_weight}, expected {weight}")
        else:
            require(green == 0, f"{label} y={center}: total internal reflection transmitted {green}")
        print(f"{label} y={center}: R={red:.6f}, T={1-red:.6f}, linear RGB=({red:.6f}, {green:.6f}, {blue:.6f})")


@cache
def edge_probes():
    probes = []
    for center, control in ((0, False), (-6.5, True)):
        for row in range(EXTENT):
            for column in range(EXTENT):
                # All corners and the centre must agree. Leave triangle edges,
                # the geometric-side threshold and catch-screen seams out of
                # the comparison, since the SDK and Editor sample pixel areas.
                outcomes = [predict_edge(column + dx, row + dy, center, control)
                            for dx, dy in ((0, 0), (0, 1), (1, 0), (1, 1), (0.5, 0.5))]
                predicted = outcomes[-1]
                if predicted is not None and all(outcome == predicted for outcome in outcomes):
                    face, color = predicted
                    probes.append((row, column, control, face, color))
    return probes


def check_edges(label, pixels):
    counts = Counter()
    colors = set()
    for row, column, control, face, color in edge_probes():
        actual = pixels[row * EXTENT + column][:3]
        require(all(abs(a - b) <= 0.002 for a, b in zip(actual, color)),
                f"{label} ridge control={control} face={face} pixel=({column},{row}): {actual}, expected {color}")
        counts[control, face, color != BLACK] += 1
        if color != BLACK:
            colors.add(color)
    for key in ((False, 0, True), (False, 1, True), (False, 1, False), (True, 0, True), (True, 1, True)):
        require(counts[key] > 0, f"no stable samples for ridge (face-normal control, face, admitted) {key}")
    require(len(colors) >= 2, "catch-screen bands did not discriminate outgoing directions")
    print(f"{label} ridge counts (face-normal control, face, admitted): {dict(sorted(counts.items()))}")


def check_capture(capture, expected_traversal):
    metadata, pixels = decode(capture.read_bytes())
    print(capture)
    require(metadata["width"] == metadata["height"] == EXTENT, f"unexpected extent: {metadata}")
    require(metadata["traversal"] == expected_traversal, f"unexpected traversal: {metadata}")
    require(metadata["target_samples"] == SAMPLES and metadata["seed"] == SEED and metadata["max_depth"] == DEPTH,
            f"unexpected sampling settings: {metadata}")
    require(not metadata["center_rays"] and not metadata["partial"] and tuple(metadata["camera_position"]) == EYE,
            f"unexpected camera or capture state: {metadata}")
    require(metadata["material_profile"] == "single_scattering" and metadata["optical_wavelength_world"] == 0,
            f"unexpected scattering profile: {metadata}")
    require(all(pixel[3] == SAMPLES for pixel in pixels), "unfinished capture")
    check_interfaces(capture.stem, pixels)
    check_edges(capture.stem, pixels)
    return pixels


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor-tests", required=True, type=Path)
    parser.add_argument("--sdk-capture", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    subprocess.run([str(args.editor_tests.resolve()), "[adjoint-world]"], check=True,
                   env={**os.environ, "QT_QPA_PLATFORM": "offscreen", "LUDUS_ADJOINT_CAPTURE_OUTPUT": str(output)})
    oracle = check_capture(output / "editor-cpu.luhdr", "cpu_oracle")
    metal = check_capture(output / "editor-gpu.luhdr", "gpu_compute")
    standalone = output / "sdk"
    standalone.mkdir(exist_ok=True)
    subprocess.run([str(args.sdk_capture.resolve()), str(output), str(standalone),
                    str(EXTENT), str(SAMPLES), "gpu-compute"], check=True, cwd=standalone)
    installed = check_capture(standalone / "capture.luhdr", "gpu_compute")
    for label, pixels in (("Editor Metal", metal), ("SDK Metal", installed)):
        for center, _, _ in INTERFACES:
            largest = max(abs(oracle[index][channel] - pixels[index][channel])
                          for index in interface_probes(center) for channel in range(3))
            # Float32 ray setup can move a draw across the branch threshold. Allow
            # one sample's largest conditional weight and a rounding allowance.
            require(largest <= (9 / 4) / SAMPLES + 0.002,
                    f"{label} y={center}: raw RGB difference from CPU oracle {largest}")



if __name__ == "__main__":
    main()
