#!/usr/bin/env python3
"""Run the offline Ludus retessellation and volume UV experiment."""

import argparse
from functools import partial
from itertools import product
import json
from pathlib import Path
from statistics import median
import time

import numpy as np
from PIL import Image

from geometry import (
    GEOMETRY_TOLERANCE_METRES,
    TEXTURE_PROBES,
    closest_on_pair,
    make_control,
    read_head,
    retessellate,
    seam_probes,
    write_head_pair,
)
from volume_grid import VolumeLimitError, blend, cook_volume, load_volume


ROOT = Path(__file__).resolve().parents[2]
PITCHES_METRES = (0.004, 0.002, 0.001)
CAPTURE_EXTENT = 768
HEAD_VIEW_WIDTH_METRES = 0.20
CONTROL_VIEW_WIDTH_METRES = 0.056
MAX_SILHOUETTE_PIXELS = 1
P95_TEXTURE_ERROR_PIXELS = 1.0
MAX_TEXTURE_ERROR_PIXELS = 2.0
MAX_SINGULAR_ERROR_TEXELS = 1.0
TIMING_RUNS = 7


def time_samples(sample, count):
    coordinates = sample()
    times = []
    for _ in range(TIMING_RUNS):
        start = time.perf_counter_ns()
        sample()
        times.append((time.perf_counter_ns() - start) / count)
    return coordinates, median(times)


def srgb_to_linear(colour):
    return np.where(colour <= 0.04045, colour / 12.92, ((colour + 0.055) / 1.055) ** 2.4)


def sample_colour(texture, uv):
    """Repeat and bilinearly sample level zero with texel centres at half pixels."""
    height, width = texture.shape[:2]
    position = np.where(np.isfinite(uv), uv, 0) * (width, height) - 0.5
    base = np.floor(position).astype(np.int64)
    x, y = base.T
    u, v = (position - base).T
    return ((1 - v[:, None]) * ((1 - u[:, None]) * texture[y % height, x % width]
                               + u[:, None] * texture[y % height, (x + 1) % width])
            + v[:, None] * ((1 - u[:, None]) * texture[(y + 1) % height, x % width]
                            + u[:, None] * texture[(y + 1) % height, (x + 1) % width]))


def screen_coordinates(positions, pixels_per_metre):
    return positions[..., :2] * (pixels_per_metre, -pixels_per_metre) + CAPTURE_EXTENT / 2


def raster_view(mesh, pixels_per_metre):
    """Produce visible face IDs and barycentrics with a fixed +Z orthographic view."""
    projected = screen_coordinates(mesh.triangles, pixels_per_metre)
    depths = np.full((CAPTURE_EXTENT, CAPTURE_EXTENT), -np.inf)
    face_ids = np.full(depths.shape, -1)
    weights = np.zeros((*depths.shape, 3))
    for face, points in enumerate(projected):
        lower = np.maximum(np.ceil(points.min(axis=0) - 0.5).astype(int), 0)
        upper = np.minimum(np.floor(points.max(axis=0) - 0.5).astype(int) + 1, CAPTURE_EXTENT)
        if np.any(upper <= lower):
            continue
        first, second = points[1:] - points[0]
        determinant = first[0] * second[1] - first[1] * second[0]
        if abs(determinant) < 1e-12:
            continue
        x, y = np.meshgrid(np.arange(lower[0], upper[0]) + 0.5, np.arange(lower[1], upper[1]) + 0.5)
        x -= points[0, 0]
        y -= points[0, 1]
        u = (x * second[1] - y * second[0]) / determinant
        v = (first[0] * y - first[1] * x) / determinant
        barycentrics = np.stack((1 - u - v, u, v), axis=-1)
        depth = barycentrics @ mesh.positions[mesh.faces[face], 2]
        view = np.s_[lower[1]:upper[1], lower[0]:upper[0]]
        is_visible = np.all(barycentrics >= -1e-10, axis=2) & (depth > depths[view])
        depths[view][is_visible] = depth[is_visible]
        face_ids[view][is_visible] = face
        weights[view][is_visible] = barycentrics[is_visible]
    return face_ids, weights


def check_silhouette(first, second):
    def grow(mask):
        padded = np.pad(mask, MAX_SILHOUETTE_PIXELS)
        grown = np.zeros_like(mask)
        for row, column in product(range(2 * MAX_SILHOUETTE_PIXELS + 1), repeat=2):
            grown |= padded[row:row + mask.shape[0], column:column + mask.shape[1]]
        return grown

    first_coverage, second_coverage = first >= 0, second >= 0
    if (np.any(first_coverage & ~grow(second_coverage))
            or np.any(second_coverage & ~grow(first_coverage))):
        raise ValueError("geometry gate: projected silhouette exceeds the pixel tolerance")
    return {"silhouette_tolerance_pixels": MAX_SILHOUETTE_PIXELS,
            "silhouette_coverage_change_pixels": int(np.count_nonzero(first_coverage != second_coverage))}


def save_capture(path, texture, face_ids, coordinates):
    is_visible = face_ids >= 0
    is_valid = np.all(np.isfinite(coordinates), axis=1)
    linear = sample_colour(texture, coordinates)
    colour = np.where(linear <= 0.0031308, 12.92 * linear, 1.055 * linear ** (1 / 2.4) - 0.055)
    image = np.full((*face_ids.shape, 3), 32, dtype=np.uint8)
    image[is_visible] = np.where(is_valid[:, None], np.rint(colour * 255), (255, 0, 255))
    Image.fromarray(image).save(path)


def capture(output, variant, texture, mesh, view, volume=None, has_chart_layers=False):
    ids, weights = view
    is_visible = ids >= 0
    faces = ids[is_visible]
    barycentrics = weights[is_visible]
    if volume is None:
        coordinates = blend(barycentrics, mesh.uv[mesh.faces[faces]])
    else:
        points = blend(barycentrics, mesh.triangles[faces])
        charts = mesh.charts[faces] if has_chart_layers else np.zeros_like(faces)
        coordinates = volume.sample(points, charts)
    save_capture(output / f"{variant}.png", texture, ids, coordinates)


def projected_errors(delta_uv, reference_uv, reference_positions, pixels_per_metre):
    edges_uv = reference_uv[:, 1:] - reference_uv[:, :1]
    determinant = edges_uv[:, 0, 0] * edges_uv[:, 1, 1] - edges_uv[:, 0, 1] * edges_uv[:, 1, 0]
    is_projectable = np.abs(determinant) >= 1e-12
    safe = np.where(is_projectable, determinant, 1)
    u = (delta_uv[:, 0] * edges_uv[:, 1, 1] - delta_uv[:, 1] * edges_uv[:, 1, 0]) / safe
    v = (edges_uv[:, 0, 0] * delta_uv[:, 1] - edges_uv[:, 0, 1] * delta_uv[:, 0]) / safe
    edges_screen = (reference_positions[:, 1:, :2] - reference_positions[:, :1, :2]) * pixels_per_metre
    displacement = edges_screen[:, 0] * u[:, None] + edges_screen[:, 1] * v[:, None]
    return np.where(is_projectable, np.linalg.norm(displacement, axis=1), np.nan), is_projectable


def distribution(values):
    finite = values[np.isfinite(values)]
    if not len(finite):
        return None
    return {"count": len(finite), "p95": float(np.percentile(finite, 95)), "max": float(finite.max())}


def evaluate(reference, sampling, sampling_source, reference_uv, triangles, texture, regions, pixels_per_metre):
    delta = sampling - reference
    drift = sampling - sampling_source
    projected, is_projectable = projected_errors(delta, reference_uv, triangles, pixels_per_metre)
    projected_drift, _ = projected_errors(drift, reference_uv, triangles, pixels_per_metre)
    texels = np.linalg.norm(delta * texture.shape[:2][::-1], axis=1)
    colour_error = np.sqrt(np.mean((sample_colour(texture, sampling) - sample_colour(texture, reference)) ** 2, axis=1))
    is_covered = np.all(np.isfinite(sampling), axis=1)
    return {
        region: {
            "probes": int(mask.sum()),
            "missing": int(np.count_nonzero(mask & ~is_covered)),
            "projected_error_pixels": distribution(projected[mask]),
            "inter_tessellation_drift_pixels": distribution(projected_drift[mask]),
            "error_texels": distribution(texels[mask]),
            "singular_uv_error_texels": distribution(texels[mask & ~is_projectable]),
            "base_colour_linear_rgb_rmse": distribution(colour_error[mask & is_covered]),
        }
        for region, mask in regions.items()
    }


def meets_error_budget(results):
    for region in results.values():
        if region["missing"] != 0:
            return False
        projected = region["projected_error_pixels"]
        if projected is not None and (projected["p95"] > P95_TEXTURE_ERROR_PIXELS
                                      or projected["max"] > MAX_TEXTURE_ERROR_PIXELS):
            return False
        singular = region["singular_uv_error_texels"]
        if singular is not None and singular["max"] > MAX_SINGULAR_ERROR_TEXELS:
            return False
    return True


def compare(output, name, source, texture, view_width, has_thin_control=False):
    output.mkdir()
    alternate, partners, geometry = retessellate(source, has_declared_quads=has_thin_control)
    pixels_per_metre = CAPTURE_EXTENT / view_width
    source_view = raster_view(source, pixels_per_metre)
    alternate_view = raster_view(alternate, pixels_per_metre)
    geometry.update(check_silhouette(source_view[0], alternate_view[0]))
    changed = partners != np.arange(len(partners))
    seam_faces, seam_weights, shares_chart = seam_probes(source)
    base_faces = np.repeat(np.arange(len(source.faces)), len(TEXTURE_PROBES))
    face_ids = np.concatenate((base_faces, seam_faces))
    barycentrics = np.concatenate((np.tile(TEXTURE_PROBES, (len(source.faces), 1)), seam_weights))
    reference_triangles = source.triangles[face_ids]
    reference_uv_triangles = source.uv[source.faces[face_ids]]
    reference_points = blend(barycentrics, reference_triangles)
    reference = blend(barycentrics, reference_uv_triangles)
    alternate_triangles = alternate.triangles
    alternate_weights, is_secondary = closest_on_pair(reference_points, alternate_triangles[face_ids],
                                                       alternate_triangles[partners[face_ids]])
    matching_faces = np.where(is_secondary, partners[face_ids], face_ids)
    alternate_points = blend(alternate_weights, alternate_triangles[matching_faces])
    alternate_uv = alternate.uv[alternate.faces[matching_faces]]
    chart_ids = source.charts[face_ids]
    is_seam = np.arange(len(face_ids)) >= len(base_faces)
    shares_chart = np.concatenate((np.zeros(len(base_faces), dtype=bool), shares_chart))
    regions = {"all": np.ones(len(face_ids), dtype=bool), "changed_interior": changed[face_ids] & ~is_seam,
               "unchanged_interior": ~changed[face_ids] & ~is_seam, "seam_sides": is_seam,
               "seam_within_chart": is_seam & shares_chart, "seam_between_charts": is_seam & ~shares_chart}
    if has_thin_control:
        regions.update({"thin_front": (chart_ids == 1) & ~is_seam,
                        "thin_back": chart_ids == 2,
                        "crease": (np.abs(reference_points[:, 1]) <= 0.002) & ~is_seam})
    regions = {region: mask for region, mask in regions.items() if np.any(mask)}

    # For the fixed-vertex diagonal flip, conventional reprojection at each
    # alternate vertex is exact and chart-preserving: source and target share
    # that vertex. At interior probes its UV is barycentric on the alternate.
    baseline, baseline_cost = time_samples(partial(blend, alternate_weights, alternate_uv), len(face_ids))
    baseline_results = evaluate(reference, baseline, reference, reference_uv_triangles,
                                reference_triangles, texture, regions, pixels_per_metre)
    def encode_conventional():
        return source.uv.astype("<f4").tobytes() + alternate.uv.astype("<f4").tobytes()

    conventional, conventional_cook_ns = time_samples(encode_conventional, 1)
    conventional_bytes = len(conventional)
    capture(output, "source-conventional", texture, source, source_view)
    capture(output, "retessellated-conventional", texture, alternate, alternate_view)

    results = {"name": name, "geometry": geometry, "charts": int(source.charts.max()) + 1,
               "pixels_per_metre": pixels_per_metre, "mapping_budget_bytes": conventional_bytes,
               "conventional_uv": {"mapping_bytes": conventional_bytes, "encode_ms": conventional_cook_ns / 1e6,
                                   "sample_ns_per_probe": baseline_cost,
                                   "alternate": baseline_results}, "volumes": {}}
    for pitch in PITCHES_METRES:
        for has_chart_layers in (False, True):
            variant = f"{pitch * 1000:g}mm-{'chart-layers' if has_chart_layers else 'position-only'}"
            face_charts = source.charts if has_chart_layers else np.zeros_like(source.charts)
            probe_charts = face_charts[face_ids]
            start = time.perf_counter_ns()
            try:
                volume = cook_volume(source.triangles, source.uv[source.faces], face_charts, pitch,
                                     GEOMETRY_TOLERANCE_METRES)
            except VolumeLimitError as error:
                results["volumes"][variant] = {"rejected": str(error),
                                              "attempt_ms": (time.perf_counter_ns() - start) / 1e6}
                continue
            path = output / f"{variant}.vuv"
            volume.write(path)
            cook_ms = (time.perf_counter_ns() - start) / 1e6
            volume = load_volume(path)
            source_uv = volume.sample(reference_points, probe_charts)
            alternate_uv, sampling_cost = time_samples(partial(volume.sample, alternate_points, probe_charts),
                                                        len(face_ids))
            source_error = evaluate(reference, source_uv, source_uv, reference_uv_triangles, reference_triangles,
                                    texture, regions, pixels_per_metre)
            alternate_error = evaluate(reference, alternate_uv, source_uv, reference_uv_triangles,
                                       reference_triangles, texture, regions, pixels_per_metre)
            selector_bytes = len(source.faces) + len(alternate.faces) if has_chart_layers else 0
            mapping_bytes = path.stat().st_size + selector_bytes
            results["volumes"][variant] = {
                "corners": len(volume.keys), "file_bytes": path.stat().st_size, "selector_bytes": selector_bytes,
                "mapping_bytes": mapping_bytes, "cook_ms": cook_ms, "sample_ns_per_probe": sampling_cost,
                "within_mapping_budget": mapping_bytes <= conventional_bytes,
                "within_error_budget": meets_error_budget(source_error) and meets_error_budget(alternate_error),
                "source": source_error, "alternate": alternate_error,
            }
            capture(output, f"source-{variant}", texture, source, source_view, volume, has_chart_layers)
            capture(output, f"retessellated-{variant}", texture, alternate, alternate_view, volume, has_chart_layers)
    return alternate, results


def make_control_texture():
    x, y = np.meshgrid(np.arange(256), np.arange(256))
    return srgb_to_linear(np.stack((x / x.max(), y / y.max(), (x // 8 + y // 8) % 2), axis=2))


def run(output):
    output.mkdir(parents=True)
    head, texture_path = read_head(ROOT)
    with Image.open(texture_path) as image:
        head_texture = srgb_to_linear(np.asarray(image.convert("RGB")) / 255)
    alternate, head_results = compare(output / "infinite-head", "Infinite head", head, head_texture,
                                      HEAD_VIEW_WIDTH_METRES)
    write_head_pair(ROOT, output / "infinite-head", alternate)
    _, control_results = compare(output / "control", "Folded panels", make_control(), make_control_texture(),
                                 CONTROL_VIEW_WIDTH_METRES, has_thin_control=True)
    results = {"capture_extent_pixels": CAPTURE_EXTENT,
               "texture_budget_pixels": {"p95": P95_TEXTURE_ERROR_PIXELS, "max": MAX_TEXTURE_ERROR_PIXELS},
               "singular_texture_budget_texels": MAX_SINGULAR_ERROR_TEXELS,
               "thin_control_spacing_mm": 0.4, "assets": [head_results, control_results]}
    (output / "results.json").write_text(json.dumps(results, indent=2, allow_nan=False) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="new directory for volumes, glTF, captures, and results")
    args = parser.parse_args()
    run(args.output)


if __name__ == "__main__":
    main()
