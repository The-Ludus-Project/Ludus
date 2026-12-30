#!/usr/bin/env python3
"""Planetary terrain PC0 curvature-vs-planar measurement and decision tool.

Evaluates whether a named World, route and viewpoint need planetary curvature
or can retain Ludus's default planar terrain path, without modifying any engine
terrain code. Reads the pinned OW1 reference workloads and budgets from
modules/content/world_budget/src/world_budget.cpp, terrain format limits from
modules/content/terrain_format/include/ludus/content/terrain_format/limits.h
and the atmosphere ground radius from
modules/graphics/renderer/shaders/renderer_atmosphere_layout.h.

Mathematical references:
- Hillaire's SetupEarthAtmosphere ground radius (6,360 km) as pinned in
  modules/graphics/renderer/shaders/renderer_atmosphere_layout.h.
- PROJ geodetic/topocentric local-frame conventions mapped to Ludus right-handed
  +X east, +Y up, -Z north (+Z south):
  https://proj.org/en/stable/operations/conversions/cart.html
  https://proj.org/en/stable/operations/conversions/topocentric.html
- Cancellation-free inverse stereographic drop (-2 r^2 / (1 + r^2) * R),
  adapted from Winter & Giuffrida (GPC 2026) as documented in
  docs/architecture/planetary-terrain.md#view-anchored-detail.

See docs/architecture/planetary-terrain.md#when-to-use-curvature and issue #3497.
"""

from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import json
import math
from pathlib import Path
import re
import struct
import sys
from typing import Any

DEFAULT_REPO_ROOT = Path(__file__).resolve().parents[2]
ATMOSPHERE_HEADER_PATH = Path("modules/graphics/renderer/shaders/renderer_atmosphere_layout.h")
WORLD_BUDGET_SOURCE_PATH = Path("modules/content/world_budget/src/world_budget.cpp")
WORLD_BUDGET_HEADER_PATH = Path("modules/content/world_budget/include/ludus/content/world_budget/world_budget.h")
TERRAIN_LIMITS_PATH = Path("modules/content/terrain_format/include/ludus/content/terrain_format/limits.h")

METRES_PER_KILOMETRE = 1000.0
DEFAULT_VERTICAL_FOV_DEGREES = 60.0
BOUNDED_CURVATURE_MAX_EXTENT_RATIO = 0.25
BOUNDED_CURVATURE_MAX_SPAN_DEGREES = 30.0
UINT16_MAX_CODE = 65535.0
STEREOGRAPHIC_CHECK_DISTANCES_METRES = (2000.0, 10000.0, 50000.0, 100000.0)
REBASED_LOOK_AHEAD_METRES = 100.0
FLOAT32_ORIGIN_WARNING_METRES = 0.01
DECISION_RETAIN_FLAT = "retain-flat"
DECISION_BOUNDED_CURVATURE = "bounded-curvature"
DECISION_GLOBAL = "global"


@dataclass(frozen=True)
class Vec3:
    """Binary64 3D vector in body-fixed or local tangent coordinates."""

    x: float
    y: float
    z: float

    def dot(self, other: Vec3) -> float:
        return self.x * other.x + self.y * other.y + self.z * other.z

    def scale(self, factor: float) -> Vec3:
        return Vec3(self.x * factor, self.y * factor, self.z * factor)

    def add(self, other: Vec3) -> Vec3:
        return Vec3(self.x + other.x, self.y + other.y, self.z + other.z)

    def subtract(self, other: Vec3) -> Vec3:
        return Vec3(self.x - other.x, self.y - other.y, self.z - other.z)

    def length(self) -> float:
        return math.sqrt(self.dot(self))

    def normalize(self) -> Vec3:
        magnitude = self.length()
        if magnitude <= 0.0 or math.isfinite(magnitude) == False:
            raise ValueError("Cannot normalize a zero or non-finite vector.")
        return self.scale(1.0 / magnitude)


@dataclass(frozen=True)
class AnchorFrame:
    """Body-fixed spherical frame at a declared anchor mapped to Ludus axes."""

    latitude_degrees: float
    longitude_degrees: float
    reference_meridian_degrees: float
    east_body: Vec3
    up_body: Vec3
    south_body: Vec3


@dataclass(frozen=True)
class ErrorThresholds:
    """Pre-declared tolerances fixed before comparing flat and spherical surfaces."""

    vertical_drop_metres: float
    up_tilt_degrees: float
    horizon_occlusion_metres: float
    screen_displacement_pixels: float
    shoreline_height_error_metres: float
    landmark_displacement_metres: float


@dataclass(frozen=True)
class RepoConstants:
    """Authoritative values extracted from repository owner files."""

    ground_radius_metres: float
    output_width: int
    output_height: int
    frame_rate_hertz: float
    max_page_axis_cells: int
    default_patch_cells: int
    workloads: dict[str, dict[str, float]]
    limits: dict[str, dict[str, float]]


@dataclass(frozen=True)
class ScenarioSpec:
    """Complete PC0 study declaration for one named World and route."""

    name: str
    description: str
    route_description: str
    anchor_label: str
    latitude_degrees: float
    longitude_degrees: float
    reference_meridian_degrees: float
    body_radius_metres: float
    extent_x_metres: float
    extent_z_metres: float
    sample_spacing_metres: float
    cells_per_page: int
    cells_per_patch: int
    relief_range_metres: float
    highest_viewpoint_metres: float
    longest_sight_line_metres: float
    route_far_x_metres: float
    route_far_z_metres: float
    output_width: int
    output_height: int
    vertical_fov_degrees: float
    thresholds: ErrorThresholds
    ow1_scale_name: str | None
    survey_datum_uncertainty_metres: float | None = None
    is_contact_only_patch: bool = False


def round_to_float32(value: float) -> float:
    """Round a binary64 value to IEEE-754 binary32 and widen back to binary64."""
    if math.isfinite(value) == False:
        raise ValueError(f"Expected finite value for float32 rounding, got {value!r}.")
    return struct.unpack("<f", struct.pack("<f", value))[0]


def validate_positive_finite(name: str, value: float) -> None:
    if isinstance(value, bool) or math.isfinite(value) == False or value <= 0.0:
        raise ValueError(f"{name} must be positive and finite, got {value!r}.")


def validate_nonnegative_finite(name: str, value: float) -> None:
    if isinstance(value, bool) or math.isfinite(value) == False or value < 0.0:
        raise ValueError(f"{name} must be nonnegative and finite, got {value!r}.")


def parse_ground_radius_metres(header_text: str) -> float:
    """Extract LUDUS_ATMOSPHERE_GROUND_KILOMETRES and convert to metres."""
    match = re.search(
        r"^\s*#define\s+LUDUS_ATMOSPHERE_GROUND_KILOMETRES\s+([0-9]+(?:\.[0-9]+)?)\s*$",
        header_text,
        re.MULTILINE,
    )
    if match is None:
        raise ValueError(f"Missing LUDUS_ATMOSPHERE_GROUND_KILOMETRES in {ATMOSPHERE_HEADER_PATH}.")
    kilometres = float(match.group(1))
    validate_positive_finite("LUDUS_ATMOSPHERE_GROUND_KILOMETRES", kilometres)
    return kilometres * METRES_PER_KILOMETRE


def parse_named_constexpr_number(source_text: str, name: str) -> float:
    pattern = rf"\bconstexpr\s+(?:float64|uint32|int32)\s+{re.escape(name)}\s*=\s*([^;]+);"
    match = re.search(pattern, source_text)
    if match is None:
        raise ValueError(f"Missing constexpr {name}.")
    raw_value = match.group(1).strip().replace("'", "")
    if re.fullmatch(r"[0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?", raw_value) is None:
        raise ValueError(f"Unsupported literal for {name}: {raw_value!r}.")
    return float(raw_value)


def _extract_struct_block(source_text: str, symbol: str) -> str:
    match = re.search(rf"\b{re.escape(symbol)}\s*\{{([^}}]*)\}};", source_text, re.DOTALL)
    if match is None:
        raise ValueError(f"Missing struct initializer {symbol}.")
    return match.group(1)


def _parse_numeric_expression(expression: str) -> float:
    cleaned = expression.strip().replace("'", "")
    units = {
        "KIBIBYTE": 1024.0,
        "MEBIBYTE": 1024.0 * 1024.0,
        "GIBIBYTE": 1024.0 * 1024.0 * 1024.0,
        "MINUTE": 60.0,
    }
    product = 1.0
    for token in cleaned.split("*"):
        item = token.strip()
        if item in units:
            product *= units[item]
        else:
            if re.fullmatch(r"[0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?", item) is None:
                raise ValueError(f"Unsupported numeric expression: {expression!r}.")
            product *= float(item)
    return product


def _parse_designated_fields(block: str) -> dict[str, float]:
    fields: dict[str, float] = {}
    for match in re.finditer(r"\.([A-Za-z][A-Za-z0-9_]*)\s*=\s*([^,\n]+)", block):
        fields[match.group(1)] = _parse_numeric_expression(match.group(2))
    return fields


def load_repo_constants(repo_root: Path = DEFAULT_REPO_ROOT) -> RepoConstants:
    """Load pinned radius, terrain format limits and OW1 budgets from owner files."""
    atmosphere_text = (repo_root / ATMOSPHERE_HEADER_PATH).read_text(encoding="utf-8")
    world_budget_cpp = (repo_root / WORLD_BUDGET_SOURCE_PATH).read_text(encoding="utf-8")
    world_budget_h = (repo_root / WORLD_BUDGET_HEADER_PATH).read_text(encoding="utf-8")
    terrain_limits_h = (repo_root / TERRAIN_LIMITS_PATH).read_text(encoding="utf-8")

    ground_radius_metres = parse_ground_radius_metres(atmosphere_text)
    output_width = int(parse_named_constexpr_number(world_budget_cpp, "OUTPUT_WIDTH"))
    output_height = int(parse_named_constexpr_number(world_budget_cpp, "OUTPUT_HEIGHT"))
    frame_rate_hertz = parse_named_constexpr_number(world_budget_cpp, "FRAME_RATE_HERTZ")
    max_page_axis_cells = int(parse_named_constexpr_number(terrain_limits_h, "MAX_PAGE_AXIS_CELLS"))
    default_patch_cells = int(parse_named_constexpr_number(world_budget_h, "DEFAULT_WORLD_PATCH_CELLS"))

    workloads = {
        "resident": _parse_designated_fields(_extract_struct_block(world_budget_cpp, "RESIDENT_WORKLOAD")),
        "traversal": _parse_designated_fields(_extract_struct_block(world_budget_cpp, "TRAVERSAL_WORKLOAD")),
        "stress": _parse_designated_fields(_extract_struct_block(world_budget_cpp, "STRESS_WORKLOAD")),
    }
    limits = {
        "resident": _parse_designated_fields(_extract_struct_block(world_budget_cpp, "RESIDENT_LIMITS")),
        "traversal": _parse_designated_fields(_extract_struct_block(world_budget_cpp, "TRAVERSAL_LIMITS")),
        "stress": _parse_designated_fields(_extract_struct_block(world_budget_cpp, "STRESS_LIMITS")),
    }
    return RepoConstants(
        ground_radius_metres=ground_radius_metres,
        output_width=output_width,
        output_height=output_height,
        frame_rate_hertz=frame_rate_hertz,
        max_page_axis_cells=max_page_axis_cells,
        default_patch_cells=default_patch_cells,
        workloads=workloads,
        limits=limits,
    )


def build_anchor_frame(
    latitude_degrees: float,
    longitude_degrees: float,
    reference_meridian_degrees: float = 0.0,
) -> AnchorFrame:
    """Build a right-handed ENU frame mapped to Ludus (+X east, +Y up, -Z north)."""
    for label, value in (
        ("latitude_degrees", latitude_degrees),
        ("longitude_degrees", longitude_degrees),
        ("reference_meridian_degrees", reference_meridian_degrees),
    ):
        if math.isfinite(value) == False:
            raise ValueError(f"{label} must be finite, got {value!r}.")
    if latitude_degrees < -90.0 or latitude_degrees > 90.0:
        raise ValueError(f"latitude_degrees must be in [-90, 90], got {latitude_degrees!r}.")

    latitude = math.radians(latitude_degrees)
    longitude = math.radians(longitude_degrees)
    cos_lat = math.cos(latitude)
    sin_lat = math.sin(latitude)
    cos_lon = math.cos(longitude)
    sin_lon = math.sin(longitude)

    up_body = Vec3(cos_lat * cos_lon, cos_lat * sin_lon, sin_lat).normalize()
    if abs(latitude_degrees) == 90.0:
        meridian = math.radians(reference_meridian_degrees)
        # At the poles, declare the reference meridian explicitly so east/north remain defined.
        if latitude_degrees > 0.0:
            north_body = Vec3(-math.cos(meridian), -math.sin(meridian), 0.0).normalize()
        else:
            north_body = Vec3(math.cos(meridian), math.sin(meridian), 0.0).normalize()
        east_body = Vec3(
            north_body.y * up_body.z - north_body.z * up_body.y,
            north_body.z * up_body.x - north_body.x * up_body.z,
            north_body.x * up_body.y - north_body.y * up_body.x,
        ).normalize()
    else:
        east_body = Vec3(-sin_lon, cos_lon, 0.0).normalize()
        north_body = Vec3(-sin_lat * cos_lon, -sin_lat * sin_lon, cos_lat).normalize()

    south_body = north_body.scale(-1.0)
    return AnchorFrame(
        latitude_degrees=latitude_degrees,
        longitude_degrees=longitude_degrees,
        reference_meridian_degrees=reference_meridian_degrees,
        east_body=east_body,
        up_body=up_body,
        south_body=south_body,
    )


def compute_tangent_drop_closed_form(radius_metres: float, distance_metres: float) -> float:
    """Vertical drop where horizontal distance from the anchor axis is d = R sin(theta): d^2 / (R + sqrt(R^2 - d^2))."""
    validate_positive_finite("radius_metres", radius_metres)
    validate_nonnegative_finite("distance_metres", distance_metres)
    if distance_metres >= radius_metres:
        raise ValueError(
            f"Horizontal distance {distance_metres} must be strictly less than radius {radius_metres}."
        )
    return (distance_metres * distance_metres) / (
        radius_metres + math.sqrt(radius_metres * radius_metres - distance_metres * distance_metres)
    )


def compute_radial_projection_drop_closed_form(radius_metres: float, tangent_distance_metres: float) -> float:
    """Vertical drop when projecting tangent-plane distance d = R tan(theta) radially onto the sphere."""
    validate_positive_finite("radius_metres", radius_metres)
    validate_nonnegative_finite("tangent_distance_metres", tangent_distance_metres)
    hypot_radius = math.hypot(radius_metres, tangent_distance_metres)
    return radius_metres * (tangent_distance_metres * tangent_distance_metres) / (
        hypot_radius * (hypot_radius + radius_metres)
    )


def compute_float32_half_ulp_metres(coordinate_metres: float) -> float:
    """Worst-case IEEE-754 binary32 rounding error (0.5 ULP) at a coordinate magnitude."""
    if math.isfinite(coordinate_metres) == False:
        raise ValueError(f"Expected finite coordinate, got {coordinate_metres!r}.")
    # math.ulp gives the spacing in binary64; compute the exact binary32 spacing from the exponent.
    magnitude = abs(coordinate_metres)
    if magnitude == 0.0:
        return 0.0
    rounded = round_to_float32(magnitude)
    if rounded == 0.0:
        return 0.0
    # Step to the next representable binary32 value above |coordinate| to get the exact ULP.
    bits = struct.unpack("<I", struct.pack("<f", rounded))[0]
    next_value = struct.unpack("<f", struct.pack("<I", bits + 1))[0]
    return 0.5 * (next_value - rounded)


def compute_arc_drop_closed_form(radius_metres: float, arc_distance_metres: float) -> float:
    """Drop below tangent plane at geodesic arc distance s: 2 R sin^2(s / (2R))."""
    validate_positive_finite("radius_metres", radius_metres)
    validate_nonnegative_finite("arc_distance_metres", arc_distance_metres)
    half_angle = arc_distance_metres / (2.0 * radius_metres)
    sine_half = math.sin(half_angle)
    return 2.0 * radius_metres * sine_half * sine_half


def compute_horizon_dip_radians(radius_metres: float, eye_height_metres: float) -> float:
    """Geometric horizon dip below local horizontal for observer height h >= 0."""
    validate_positive_finite("radius_metres", radius_metres)
    validate_nonnegative_finite("eye_height_metres", eye_height_metres)
    return math.acos(min(1.0, radius_metres / (radius_metres + eye_height_metres)))


def compute_hidden_height_metres(
    radius_metres: float,
    eye_height_metres: float,
    arc_distance_metres: float,
) -> float:
    """Height above the smooth sphere hidden below the observer's geometric horizon."""
    validate_positive_finite("radius_metres", radius_metres)
    validate_nonnegative_finite("eye_height_metres", eye_height_metres)
    validate_nonnegative_finite("arc_distance_metres", arc_distance_metres)
    horizon_angle = compute_horizon_dip_radians(radius_metres, eye_height_metres)
    horizon_arc = radius_metres * horizon_angle
    if arc_distance_metres <= horizon_arc:
        return 0.0
    excess_angle = (arc_distance_metres - horizon_arc) / radius_metres
    if excess_angle >= math.pi / 2.0:
        raise ValueError("Distance exceeds one quarter-circumference past the horizon.")
    return radius_metres / math.cos(excess_angle) - radius_metres


def compute_patch_sagitta_metres(radius_metres: float, span_metres: float) -> float:
    """Maximum chord error of a flat span resting on a sphere of radius R."""
    validate_positive_finite("radius_metres", radius_metres)
    validate_nonnegative_finite("span_metres", span_metres)
    half_span = span_metres * 0.5
    if half_span >= radius_metres:
        raise ValueError(f"Span {span_metres} exceeds sphere diameter.")
    return (half_span * half_span) / (
        radius_metres + math.sqrt(radius_metres * radius_metres - half_span * half_span)
    )


def compute_screen_displacement_pixels(
    drop_metres: float,
    distance_metres: float,
    output_height: int,
    vertical_fov_degrees: float,
) -> float:
    """Apparent vertical pixel shift caused by vertical drop at distance d."""
    validate_nonnegative_finite("drop_metres", drop_metres)
    validate_nonnegative_finite("distance_metres", distance_metres)
    if distance_metres == 0.0:
        return 0.0
    focal_pixels = (output_height * 0.5) / math.tan(math.radians(vertical_fov_degrees) * 0.5)
    angle_radians = math.atan2(drop_metres, distance_metres)
    return math.tan(angle_radians) * focal_pixels


def evaluate_sample_against_sphere(
    frame: AnchorFrame,
    radius_metres: float,
    local_x_metres: float,
    local_z_metres: float,
    height_metres: float,
    output_height: int,
    vertical_fov_degrees: float,
    label: str,
) -> dict[str, Any]:
    """Compare an equal-height planar sample against an independent 3D body-fixed sphere."""
    horizontal_distance = math.hypot(local_x_metres, local_z_metres)
    anchor_surface = frame.up_body.scale(radius_metres)

    if horizontal_distance == 0.0:
        sphere_unit = frame.up_body
        arc_unit = frame.up_body
        direction_body = frame.east_body
    else:
        if horizontal_distance >= radius_metres:
            raise ValueError(
                f"Sample {label!r} distance {horizontal_distance} must be less than radius {radius_metres}."
            )
        tangent_offset_body = frame.east_body.scale(local_x_metres).add(
            frame.south_body.scale(local_z_metres)
        )
        direction_body = tangent_offset_body.normalize()
        # Independent 3D tangent-plane projection onto the body-fixed sphere.
        sphere_unit = anchor_surface.add(tangent_offset_body).normalize()
        # Independent 3D geodesic arc-length point along the same bearing.
        theta = horizontal_distance / radius_metres
        arc_unit = frame.up_body.scale(math.cos(theta)).add(direction_body.scale(math.sin(theta))).normalize()

    sphere_position_body = sphere_unit.scale(radius_metres + height_metres)
    delta_from_anchor_body = sphere_position_body.subtract(anchor_surface)
    local_sphere_x = delta_from_anchor_body.dot(frame.east_body)
    local_sphere_y = delta_from_anchor_body.dot(frame.up_body)
    local_sphere_z = delta_from_anchor_body.dot(frame.south_body)

    # Vertical drop relative to the equal-height planar sample at (local_x, height_metres, local_z).
    drop_sphere_metres = height_metres - local_sphere_y
    drop_radial_closed_form_metres = compute_radial_projection_drop_closed_form(radius_metres, horizontal_distance)
    drop_cylinder_closed_form_metres = compute_tangent_drop_closed_form(radius_metres, horizontal_distance)
    drop_arc_closed_form_metres = compute_arc_drop_closed_form(radius_metres, horizontal_distance)

    arc_position_body = arc_unit.scale(radius_metres + height_metres)
    arc_delta_body = arc_position_body.subtract(anchor_surface)
    arc_local_y = arc_delta_body.dot(frame.up_body)
    arc_radial_horizontal = math.hypot(
        arc_delta_body.dot(frame.east_body),
        arc_delta_body.dot(frame.south_body),
    )

    cos_tilt = max(-1.0, min(1.0, sphere_unit.dot(frame.up_body)))
    up_tilt_degrees = math.degrees(math.acos(cos_tilt))
    # For radial tangent projection, tan(theta) = d / R, so theta = atan(d / R).
    up_tilt_closed_form_degrees = math.degrees(math.atan2(horizontal_distance, radius_metres))
    up_tilt_arc_degrees = math.degrees(horizontal_distance / radius_metres)

    landmark_horizontal_residual = math.hypot(
        local_sphere_x - local_x_metres,
        local_sphere_z - local_z_metres,
    )
    landmark_vertical_residual = abs(drop_sphere_metres)
    # In the tangent-plane ray projection, scaling by R / (R + h) shifts equal-height points inward;
    # compare gnomonic stretch against geodesic arc length separately from vertical drop.
    gnomonic_stretch_metres = (
        abs(radius_metres * math.tan(horizontal_distance / radius_metres) - horizontal_distance)
        if horizontal_distance > 0.0
        else 0.0
    )
    projection_horizontal_diff = abs(arc_radial_horizontal - horizontal_distance)
    projection_vertical_diff = abs(drop_radial_closed_form_metres - (height_metres - arc_local_y))

    screen_pixels = compute_screen_displacement_pixels(
        drop_sphere_metres,
        horizontal_distance,
        output_height,
        vertical_fov_degrees,
    )

    float32_world_x_error = compute_float32_half_ulp_metres(local_x_metres)
    float32_world_z_error = compute_float32_half_ulp_metres(local_z_metres)
    float32_world_error = math.hypot(float32_world_x_error, float32_world_z_error)

    return {
        "label": label,
        "local_x_metres": local_x_metres,
        "local_z_metres": local_z_metres,
        "distance_metres": horizontal_distance,
        "drop_sphere_metres": drop_sphere_metres,
        "drop_radial_closed_form_metres": drop_radial_closed_form_metres,
        "drop_tangent_closed_form_metres": drop_cylinder_closed_form_metres,
        "drop_arc_closed_form_metres": drop_arc_closed_form_metres,
        "up_tilt_degrees": up_tilt_degrees,
        "up_tilt_closed_form_degrees": up_tilt_closed_form_degrees,
        "up_tilt_arc_degrees": up_tilt_arc_degrees,
        "screen_displacement_pixels": screen_pixels,
        "shoreline_height_error_metres": abs(drop_sphere_metres),
        "landmark_horizontal_residual_metres": landmark_horizontal_residual,
        "landmark_vertical_residual_metres": landmark_vertical_residual,
        "projection_horizontal_diff_metres": projection_horizontal_diff,
        "projection_vertical_diff_metres": projection_vertical_diff,
        "gnomonic_stretch_metres": gnomonic_stretch_metres,
        "float32_world_origin_error_metres": float32_world_error,
    }


def evaluate_stereographic_float32(radius_metres: float) -> list[dict[str, float]]:
    """Compare cancellation-free vs naive inverse stereographic drop in binary32."""
    results: list[dict[str, float]] = []
    for distance in STEREOGRAPHIC_CHECK_DISTANCES_METRES:
        ratio = distance / (2.0 * radius_metres)
        exact_drop = -(2.0 * ratio * ratio) / (1.0 + ratio * ratio) * radius_metres

        ratio_f32 = round_to_float32(ratio)
        ratio_sq_f32 = round_to_float32(ratio_f32 * ratio_f32)
        denom_f32 = round_to_float32(1.0 + ratio_sq_f32)
        radius_f32 = round_to_float32(radius_metres)

        naive_unit_f32 = round_to_float32(
            round_to_float32(round_to_float32(1.0 - ratio_sq_f32) / denom_f32) - 1.0
        )
        naive_drop_f32 = round_to_float32(naive_unit_f32 * radius_f32)

        stable_unit_f32 = round_to_float32(round_to_float32(-2.0 * ratio_sq_f32) / denom_f32)
        stable_drop_f32 = round_to_float32(stable_unit_f32 * radius_f32)

        results.append(
            {
                "distance_metres": distance,
                "exact_drop_metres": exact_drop,
                "naive_float32_error_metres": abs(naive_drop_f32 - exact_drop),
                "stable_float32_error_metres": abs(stable_drop_f32 - exact_drop),
            }
        )
    return results


def summarize_performance_headroom(
    constants: RepoConstants,
    ow1_scale_name: str | None,
) -> dict[str, Any]:
    """Attach OW1 budget headroom with explicit measured/estimated/unknown provenance."""
    if ow1_scale_name is None or ow1_scale_name not in constants.limits:
        return {
            "profile": "native-desktop-1080p60",
            "status": "unknown",
            "note": "No matching OW1 reference workload row; qualify runtime cost independently.",
        }
    limits = constants.limits[ow1_scale_name]
    if ow1_scale_name == "resident":
        # Exact summary from docs/architecture/world-budgets.md#resident-baseline (15 Dec 2026).
        return {
            "profile": "native-desktop-1080p60",
            "ow1_scale": "resident",
            "gpu_bytes_limit": limits["GpuBytes"],
            "gpu_bytes_value": 124_200_000.0,
            "gpu_bytes_evidence": "measured",
            "gpu_bytes_headroom_fraction": 1.0 - (124_200_000.0 / limits["GpuBytes"]),
            "cpu_bytes_limit": limits["CpuBytes"],
            "cpu_bytes_value": 42_200_000.0,
            "cpu_bytes_evidence": "measured",
            "terrain_cpu_p99_note": (
                "Over 0.75 ms target on shared Apple M5 host due to 1,024 per-patch draws (#3597); "
                "detail selection itself is 0.12-0.14 ms."
            ),
        }
    if ow1_scale_name == "traversal":
        return {
            "profile": "native-desktop-1080p60",
            "ow1_scale": "traversal",
            "gpu_bytes_limit": limits["GpuBytes"],
            "gpu_bytes_value": 402_000_000.0,
            "gpu_bytes_evidence": "lower_bound",
            "gpu_bytes_headroom_fraction": 1.0 - (402_000_000.0 / limits["GpuBytes"]),
            "cpu_bytes_limit": limits["CpuBytes"],
            "cpu_bytes_value": None,
            "cpu_bytes_evidence": "unknown",
            "note": "OW1 estimates only (docs/architecture/world-budgets.md#resident-baseline); OV1 measurement pending.",
        }
    return {
        "profile": "native-desktop-1080p60",
        "ow1_scale": "stress",
        "gpu_bytes_limit": limits["GpuBytes"],
        "gpu_bytes_value": 402_000_000.0,
        "gpu_bytes_evidence": "lower_bound",
        "gpu_bytes_headroom_fraction": 1.0 - (402_000_000.0 / limits["GpuBytes"]),
        "cpu_bytes_limit": limits["CpuBytes"],
        "cpu_bytes_value": None,
        "cpu_bytes_evidence": "unknown",
        "note": "OW1 estimates only (docs/architecture/world-budgets.md#resident-baseline); OV2 (#3477) measurement pending.",
    }


def validate_scenario(spec: ScenarioSpec) -> None:
    validate_positive_finite("body_radius_metres", spec.body_radius_metres)
    validate_positive_finite("extent_x_metres", spec.extent_x_metres)
    validate_positive_finite("extent_z_metres", spec.extent_z_metres)
    validate_positive_finite("sample_spacing_metres", spec.sample_spacing_metres)
    validate_nonnegative_finite("relief_range_metres", spec.relief_range_metres)
    validate_nonnegative_finite("highest_viewpoint_metres", spec.highest_viewpoint_metres)
    validate_nonnegative_finite("longest_sight_line_metres", spec.longest_sight_line_metres)
    if spec.cells_per_page <= 0 or spec.cells_per_patch <= 0 or spec.cells_per_page % spec.cells_per_patch != 0:
        raise ValueError("cells_per_page must be positive and divisible by positive cells_per_patch.")
    if spec.output_width <= 0 or spec.output_height <= 0:
        raise ValueError("output_width and output_height must be positive integers.")
    if spec.vertical_fov_degrees <= 0.0 or spec.vertical_fov_degrees >= 180.0:
        raise ValueError("vertical_fov_degrees must be in (0, 180).")
    for field_name, value in asdict(spec.thresholds).items():
        validate_positive_finite(f"thresholds.{field_name}", value)


def decide_geometry_model(
    spec: ScenarioSpec,
    max_curvature_metrics: dict[str, float],
) -> tuple[str, list[str]]:
    """Apply pre-declared thresholds to choose retain-flat, bounded-curvature or global."""
    failures: list[str] = []
    checks = (
        ("vertical_drop_metres", max_curvature_metrics["vertical_drop_metres"], spec.thresholds.vertical_drop_metres),
        ("up_tilt_degrees", max_curvature_metrics["up_tilt_degrees"], spec.thresholds.up_tilt_degrees),
        (
            "horizon_occlusion_metres",
            max_curvature_metrics["horizon_occlusion_metres"],
            spec.thresholds.horizon_occlusion_metres,
        ),
        (
            "screen_displacement_pixels",
            max_curvature_metrics["screen_displacement_pixels"],
            spec.thresholds.screen_displacement_pixels,
        ),
        (
            "shoreline_height_error_metres",
            max_curvature_metrics["shoreline_height_error_metres"],
            spec.thresholds.shoreline_height_error_metres,
        ),
        (
            "landmark_displacement_metres",
            max_curvature_metrics["landmark_displacement_metres"],
            spec.thresholds.landmark_displacement_metres,
        ),
    )
    for name, value, limit in checks:
        if value > limit:
            failures.append(f"{name}={value:.4f} > {limit:.4f}")

    if len(failures) == 0:
        return DECISION_RETAIN_FLAT, failures

    max_extent = max(spec.extent_x_metres, spec.extent_z_metres)
    angular_span_degrees = math.degrees(max_extent / spec.body_radius_metres)
    if (
        max_extent <= spec.body_radius_metres * BOUNDED_CURVATURE_MAX_EXTENT_RATIO
        and angular_span_degrees <= BOUNDED_CURVATURE_MAX_SPAN_DEGREES
    ):
        return DECISION_BOUNDED_CURVATURE, failures
    return DECISION_GLOBAL, failures


def evaluate_scenario(spec: ScenarioSpec, constants: RepoConstants) -> dict[str, Any]:
    """Run the full PC0 curvature, occlusion and error-separation analysis for one scenario."""
    validate_scenario(spec)
    frame = build_anchor_frame(
        latitude_degrees=spec.latitude_degrees,
        longitude_degrees=spec.longitude_degrees,
        reference_meridian_degrees=spec.reference_meridian_degrees,
    )
    half_x = spec.extent_x_metres * 0.5
    half_z = spec.extent_z_metres * 0.5
    sample_points = [
        ("center", 0.0, 0.0),
        ("side_x", half_x, 0.0),
    ]
    if abs(half_z - half_x) > 0.0:
        sample_points.append(("side_z", 0.0, half_z))
    sample_points.append(("corner", half_x, half_z))
    if math.hypot(spec.route_far_x_metres, spec.route_far_z_metres) > 0.0:
        sample_points.append(("route_far", spec.route_far_x_metres, spec.route_far_z_metres))

    samples = [
        evaluate_sample_against_sphere(
            frame=frame,
            radius_metres=spec.body_radius_metres,
            local_x_metres=x,
            local_z_metres=z,
            height_metres=0.0,
            output_height=spec.output_height,
            vertical_fov_degrees=spec.vertical_fov_degrees,
            label=label,
        )
        for label, x, z in sample_points
    ]

    horizon_dip_degrees = math.degrees(
        compute_horizon_dip_radians(spec.body_radius_metres, spec.highest_viewpoint_metres)
    )
    horizon_arc_metres = spec.body_radius_metres * math.radians(horizon_dip_degrees)
    hidden_height_metres = compute_hidden_height_metres(
        spec.body_radius_metres,
        spec.highest_viewpoint_metres,
        spec.longest_sight_line_metres,
    )
    is_falsely_visible_on_flat = hidden_height_metres > 0.0

    # Separate non-curvature errors explicitly.
    quantization_step_metres = spec.relief_range_metres / UINT16_MAX_CODE if spec.relief_range_metres > 0.0 else 0.0
    patch_span_metres = spec.cells_per_patch * spec.sample_spacing_metres
    page_span_metres = spec.cells_per_page * spec.sample_spacing_metres
    patch_chord_error_metres = compute_patch_sagitta_metres(spec.body_radius_metres, patch_span_metres)
    page_chord_error_metres = compute_patch_sagitta_metres(spec.body_radius_metres, page_span_metres)
    rebased_float32_error_metres = compute_float32_half_ulp_metres(REBASED_LOOK_AHEAD_METRES)

    max_drop = max(sample["drop_sphere_metres"] for sample in samples)
    max_tilt = max(sample["up_tilt_degrees"] for sample in samples)
    max_pixels = max(sample["screen_displacement_pixels"] for sample in samples)
    max_shoreline = max(sample["shoreline_height_error_metres"] for sample in samples)
    max_landmark = max(
        math.hypot(sample["landmark_horizontal_residual_metres"], sample["landmark_vertical_residual_metres"])
        for sample in samples
    )
    max_projection_horizontal = max(sample["projection_horizontal_diff_metres"] for sample in samples)
    max_projection_vertical = max(sample["projection_vertical_diff_metres"] for sample in samples)
    max_gnomonic_stretch = max(sample["gnomonic_stretch_metres"] for sample in samples)
    max_float32_world_origin = max(sample["float32_world_origin_error_metres"] for sample in samples)

    max_curvature_metrics = {
        "vertical_drop_metres": max_drop,
        "up_tilt_degrees": max_tilt,
        "horizon_occlusion_metres": hidden_height_metres,
        "screen_displacement_pixels": max_pixels,
        "shoreline_height_error_metres": max_shoreline,
        "landmark_displacement_metres": max_landmark,
    }
    decision, failures = decide_geometry_model(spec, max_curvature_metrics)

    return {
        "scenario": {
            "name": spec.name,
            "description": spec.description,
            "route_description": spec.route_description,
            "anchor_label": spec.anchor_label,
            "latitude_degrees": spec.latitude_degrees,
            "longitude_degrees": spec.longitude_degrees,
            "body_radius_metres": spec.body_radius_metres,
            "extent_x_metres": spec.extent_x_metres,
            "extent_z_metres": spec.extent_z_metres,
            "sample_spacing_metres": spec.sample_spacing_metres,
            "highest_viewpoint_metres": spec.highest_viewpoint_metres,
            "longest_sight_line_metres": spec.longest_sight_line_metres,
            "output_width": spec.output_width,
            "output_height": spec.output_height,
            "vertical_fov_degrees": spec.vertical_fov_degrees,
            "thresholds": asdict(spec.thresholds),
        },
        "samples": samples,
        "horizon": {
            "dip_degrees": horizon_dip_degrees,
            "distance_metres": horizon_arc_metres,
            "hidden_height_at_longest_sight_line_metres": hidden_height_metres,
            "is_falsely_visible_on_flat": is_falsely_visible_on_flat,
        },
        "separated_errors": {
            "projection_horizontal_diff_metres": max_projection_horizontal,
            "projection_vertical_diff_metres": max_projection_vertical,
            "gnomonic_stretch_metres": max_gnomonic_stretch,
            "source_uint16_step_metres": quantization_step_metres,
            "source_uint16_max_rounding_metres": quantization_step_metres * 0.5,
            "survey_datum_uncertainty_metres": spec.survey_datum_uncertainty_metres,
            "lod_patch_span_metres": patch_span_metres,
            "lod_patch_chord_error_metres": patch_chord_error_metres,
            "lod_page_span_metres": page_span_metres,
            "lod_page_chord_error_metres": page_chord_error_metres,
            "float32_world_origin_max_error_metres": max_float32_world_origin,
            "float32_rebased_look_ahead_error_metres": rebased_float32_error_metres,
            "float32_origin_rebase_needed": max_float32_world_origin > FLOAT32_ORIGIN_WARNING_METRES,
        },
        "performance_headroom": summarize_performance_headroom(constants, spec.ow1_scale_name),
        "max_curvature_metrics": max_curvature_metrics,
        "decision": decision,
        "failing_checks": failures,
    }


def build_default_scenarios(constants: RepoConstants) -> list[ScenarioSpec]:
    """Construct the named PC0 reference scenarios anchored on OW1 and docs/architecture/planetary-terrain.md."""
    radius = constants.ground_radius_metres
    resident = constants.workloads["resident"]
    traversal = constants.workloads["traversal"]
    stress = constants.workloads["stress"]

    walking_thresholds = ErrorThresholds(
        vertical_drop_metres=0.10,
        up_tilt_degrees=0.05,
        horizon_occlusion_metres=0.50,
        screen_displacement_pixels=2.0,
        shoreline_height_error_metres=0.05,
        landmark_displacement_metres=0.10,
    )
    backdrop_thresholds = ErrorThresholds(
        vertical_drop_metres=15.0,
        up_tilt_degrees=0.25,
        horizon_occlusion_metres=10.0,
        screen_displacement_pixels=5.0,
        shoreline_height_error_metres=15.0,
        landmark_displacement_metres=15.0,
    )
    stress_thresholds = ErrorThresholds(
        vertical_drop_metres=1.0,
        up_tilt_degrees=0.25,
        horizon_occlusion_metres=10.0,
        screen_displacement_pixels=5.0,
        shoreline_height_error_metres=1.0,
        landmark_displacement_metres=1.0,
    )

    return [
        ScenarioSpec(
            name="dolomites-control-600m",
            description="Dolomites-Survival playable patch (planar control).",
            route_description="Playable patch interior walk, center to corner (424 m).",
            anchor_label="Lagazuoi reference anchor (46.528 N, 12.008 E)",
            latitude_degrees=46.528,
            longitude_degrees=12.008,
            reference_meridian_degrees=0.0,
            body_radius_metres=radius,
            extent_x_metres=600.0,
            extent_z_metres=600.0,
            sample_spacing_metres=2.0,
            cells_per_page=constants.max_page_axis_cells,
            cells_per_patch=constants.default_patch_cells,
            relief_range_metres=200.0,
            highest_viewpoint_metres=1.7,
            longest_sight_line_metres=math.hypot(300.0, 300.0),
            route_far_x_metres=300.0,
            route_far_z_metres=300.0,
            output_width=constants.output_width,
            output_height=constants.output_height,
            vertical_fov_degrees=DEFAULT_VERTICAL_FOV_DEGREES,
            thresholds=walking_thresholds,
            ow1_scale_name=None,
            is_contact_only_patch=True,
        ),
        ScenarioSpec(
            name="ow1-resident-1024m",
            description="OW1 Resident reference workload (#3453, planar control).",
            route_description="Along Z=512 m from X=64 m to 960 m, back to 704 m at 6 m/s (1.7 m eye, 100 m look-ahead).",
            anchor_label="Mid-latitude reference anchor (45.0 N, 0.0 E)",
            latitude_degrees=45.0,
            longitude_degrees=0.0,
            reference_meridian_degrees=0.0,
            body_radius_metres=radius,
            extent_x_metres=resident["ExtentXMetres"],
            extent_z_metres=resident["ExtentZMetres"],
            sample_spacing_metres=resident["SampleSpacingMetres"],
            cells_per_page=constants.max_page_axis_cells,
            cells_per_patch=constants.default_patch_cells,
            relief_range_metres=120.0,
            highest_viewpoint_metres=121.7,
            longest_sight_line_metres=math.hypot(resident["ExtentXMetres"], resident["ExtentZMetres"]),
            route_far_x_metres=448.0,
            route_far_z_metres=0.0,
            output_width=constants.output_width,
            output_height=constants.output_height,
            vertical_fov_degrees=DEFAULT_VERTICAL_FOV_DEGREES,
            thresholds=walking_thresholds,
            ow1_scale_name="resident",
        ),
        ScenarioSpec(
            name="lagazuoi-backdrop-18km",
            description="18 km Lagazuoi mountain backdrop surrounding the 600 m playable patch (skyline profile).",
            route_description="Static distant skyline sight line from playable center to 12.7 km corner.",
            anchor_label="Lagazuoi reference anchor (46.528 N, 12.008 E)",
            latitude_degrees=46.528,
            longitude_degrees=12.008,
            reference_meridian_degrees=0.0,
            body_radius_metres=radius,
            extent_x_metres=18_000.0,
            extent_z_metres=18_000.0,
            sample_spacing_metres=10.0,
            cells_per_page=constants.max_page_axis_cells,
            cells_per_patch=constants.default_patch_cells,
            relief_range_metres=1500.0,
            highest_viewpoint_metres=1501.7,
            longest_sight_line_metres=math.hypot(9_000.0, 9_000.0),
            route_far_x_metres=9_000.0,
            route_far_z_metres=9_000.0,
            output_width=constants.output_width,
            output_height=constants.output_height,
            vertical_fov_degrees=DEFAULT_VERTICAL_FOV_DEGREES,
            thresholds=backdrop_thresholds,
            ow1_scale_name=None,
        ),
        ScenarioSpec(
            name="ow1-traversal-16km",
            description="OW1 Traversal streamed workload (#3453 / OV1 #3476, backdrop/ride profile).",
            route_description="(-4 km, 0) 8 km east across X=0, 180 deg turn, 6 km diagonal, teleport to (-6 km, -6 km) at 20 m/s.",
            anchor_label="Mid-latitude reference anchor (45.0 N, 0.0 E)",
            latitude_degrees=45.0,
            longitude_degrees=0.0,
            reference_meridian_degrees=0.0,
            body_radius_metres=radius,
            extent_x_metres=traversal["ExtentXMetres"],
            extent_z_metres=traversal["ExtentZMetres"],
            sample_spacing_metres=traversal["SampleSpacingMetres"],
            cells_per_page=constants.max_page_axis_cells,
            cells_per_patch=constants.default_patch_cells,
            relief_range_metres=400.0,
            highest_viewpoint_metres=401.7,
            longest_sight_line_metres=8_000.0,
            route_far_x_metres=-6_000.0,
            route_far_z_metres=-6_000.0,
            output_width=constants.output_width,
            output_height=constants.output_height,
            vertical_fov_degrees=DEFAULT_VERTICAL_FOV_DEGREES,
            thresholds=backdrop_thresholds,
            ow1_scale_name="traversal",
        ),
        ScenarioSpec(
            name="ow1-stress-ov2-64km",
            description="OW1 Stress sparse desert workload (#3477 / OV2, planetary-accuracy test).",
            route_description="(-20 km, 0) 40 km east, then teleports to (+/-30 km, +/-30 km) at 60 m/s flight.",
            anchor_label="Mid-latitude reference anchor (45.0 N, 0.0 E)",
            latitude_degrees=45.0,
            longitude_degrees=0.0,
            reference_meridian_degrees=0.0,
            body_radius_metres=radius,
            extent_x_metres=stress["ExtentXMetres"],
            extent_z_metres=stress["ExtentZMetres"],
            sample_spacing_metres=stress["SampleSpacingMetres"],
            cells_per_page=constants.max_page_axis_cells,
            cells_per_patch=constants.default_patch_cells,
            relief_range_metres=250.0,
            highest_viewpoint_metres=120.0,
            longest_sight_line_metres=40_000.0,
            route_far_x_metres=30_000.0,
            route_far_z_metres=30_000.0,
            output_width=constants.output_width,
            output_height=constants.output_height,
            vertical_fov_degrees=DEFAULT_VERTICAL_FOV_DEGREES,
            thresholds=stress_thresholds,
            ow1_scale_name="stress",
        ),
    ]


def load_scenario_from_json(path: Path, constants: RepoConstants) -> ScenarioSpec:
    """Load one custom project scenario JSON with explicit pre-declared thresholds."""
    raw = json.loads(path.read_text(encoding="utf-8"))
    thresholds_raw = raw["thresholds"]
    thresholds = ErrorThresholds(
        vertical_drop_metres=float(thresholds_raw["vertical_drop_metres"]),
        up_tilt_degrees=float(thresholds_raw["up_tilt_degrees"]),
        horizon_occlusion_metres=float(thresholds_raw["horizon_occlusion_metres"]),
        screen_displacement_pixels=float(thresholds_raw["screen_displacement_pixels"]),
        shoreline_height_error_metres=float(thresholds_raw["shoreline_height_error_metres"]),
        landmark_displacement_metres=float(thresholds_raw["landmark_displacement_metres"]),
    )
    return ScenarioSpec(
        name=str(raw["name"]),
        description=str(raw["description"]),
        route_description=str(raw["route_description"]),
        anchor_label=str(raw["anchor_label"]),
        latitude_degrees=float(raw["latitude_degrees"]),
        longitude_degrees=float(raw["longitude_degrees"]),
        reference_meridian_degrees=float(raw.get("reference_meridian_degrees", 0.0)),
        body_radius_metres=float(raw.get("body_radius_metres", constants.ground_radius_metres)),
        extent_x_metres=float(raw["extent_x_metres"]),
        extent_z_metres=float(raw["extent_z_metres"]),
        sample_spacing_metres=float(raw["sample_spacing_metres"]),
        cells_per_page=int(raw.get("cells_per_page", constants.max_page_axis_cells)),
        cells_per_patch=int(raw.get("cells_per_patch", constants.default_patch_cells)),
        relief_range_metres=float(raw["relief_range_metres"]),
        highest_viewpoint_metres=float(raw["highest_viewpoint_metres"]),
        longest_sight_line_metres=float(raw["longest_sight_line_metres"]),
        route_far_x_metres=float(raw.get("route_far_x_metres", 0.0)),
        route_far_z_metres=float(raw.get("route_far_z_metres", 0.0)),
        output_width=int(raw.get("output_width", constants.output_width)),
        output_height=int(raw.get("output_height", constants.output_height)),
        vertical_fov_degrees=float(raw.get("vertical_fov_degrees", DEFAULT_VERTICAL_FOV_DEGREES)),
        thresholds=thresholds,
        ow1_scale_name=raw.get("ow1_scale_name"),
        survey_datum_uncertainty_metres=(
            None
            if raw.get("survey_datum_uncertainty_metres") is None
            else float(raw["survey_datum_uncertainty_metres"])
        ),
    )


def run_study(repo_root: Path = DEFAULT_REPO_ROOT, config_path: Path | None = None) -> dict[str, Any]:
    """Run PC0 evaluation across default scenarios (or one custom JSON scenario)."""
    constants = load_repo_constants(repo_root)
    is_custom_config = config_path is not None
    scenarios = (
        [load_scenario_from_json(config_path, constants)]
        if is_custom_config
        else build_default_scenarios(constants)
    )
    results = [evaluate_scenario(spec, constants) for spec in scenarios]
    primary = scenarios[0]
    body_radius_metres = primary.body_radius_metres
    body_radius_source = (
        "renderer_atmosphere_layout.h"
        if is_custom_config == False or body_radius_metres == constants.ground_radius_metres
        else "custom scenario"
    )
    output_resolution = f"{primary.output_width}x{primary.output_height}"
    vertical_fov_degrees = primary.vertical_fov_degrees
    stereographic_checks = evaluate_stereographic_float32(body_radius_metres)
    return {
        "body_radius_metres": body_radius_metres,
        "body_radius_source": body_radius_source,
        "output_resolution": output_resolution,
        "frame_rate_hertz": constants.frame_rate_hertz,
        "vertical_fov_degrees": vertical_fov_degrees,
        "stereographic_radius_metres": body_radius_metres,
        "scenarios": results,
        "stereographic_float32_check": stereographic_checks,
    }


def render_markdown(report: dict[str, Any]) -> str:
    """Format the PC0 study report as concise Markdown tables."""
    radius_source = report.get("body_radius_source", "renderer_atmosphere_layout.h")
    lines = [
        f"Body radius: `{report['body_radius_metres']:.0f} m` (`{radius_source}`); "
        f"profile: `{report['output_resolution']}` at `{report['frame_rate_hertz']:g} Hz`, "
        f"vFOV `{report['vertical_fov_degrees']:g}°`.",
        "",
        "| Scenario | Side drop | Corner drop | Corner up tilt | Horizon hidden | Screen shift | Decision |",
        "| --- | ---: | ---: | ---: | ---: | ---: | --- |",
    ]
    for entry in report["scenarios"]:
        samples = {sample["label"]: sample for sample in entry["samples"]}
        side = samples["side_x"]
        corner = samples["corner"]
        hidden = entry["horizon"]["hidden_height_at_longest_sight_line_metres"]
        max_px = entry["max_curvature_metrics"]["screen_displacement_pixels"]
        lines.append(
            f"| `{entry['scenario']['name']}` | {side['drop_sphere_metres']:.4f} m | "
            f"{corner['drop_sphere_metres']:.4f} m | {corner['up_tilt_degrees']:.4f}° | "
            f"{hidden:.3f} m | {max_px:.2f} px | `{entry['decision']}` |"
        )
    lines.extend(
        [
            "",
            "| Scenario | Proj. horiz / vert | `Unsigned16` step | Patch / page chord | Float32 origin (max) | Rebased Float32 (100 m) |",
            "| --- | ---: | ---: | ---: | ---: | ---: |",
        ]
    )
    for entry in report["scenarios"]:
        errors = entry["separated_errors"]
        lines.append(
            f"| `{entry['scenario']['name']}` | "
            f"{errors['projection_horizontal_diff_metres']:.4f} m / {errors['projection_vertical_diff_metres']:.4f} m | "
            f"{errors['source_uint16_step_metres']:.5f} m | "
            f"{errors['lod_patch_chord_error_metres']:.5f} m / {errors['lod_page_chord_error_metres']:.4f} m | "
            f"{errors['float32_world_origin_max_error_metres']:.6f} m | "
            f"{errors['float32_rebased_look_ahead_error_metres']:.6f} m |"
        )
    return "\n".join(lines) + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Run planetary terrain PC0 curvature measurements.")
    parser.add_argument("--repo-root", type=Path, default=DEFAULT_REPO_ROOT)
    parser.add_argument("--config", type=Path, default=None, help="Optional custom scenario JSON file.")
    parser.add_argument("--json", action="store_true", help="Emit full JSON report to stdout.")
    parser.add_argument("--output", type=Path, default=None, help="Optional path to write the report.")
    options = parser.parse_args(argv)

    report = run_study(repo_root=options.repo_root, config_path=options.config)
    text = json.dumps(report, indent=2) + "\n" if options.json else render_markdown(report)
    if options.output is not None:
        options.output.parent.mkdir(parents=True, exist_ok=True)
        options.output.write_text(text, encoding="utf-8")
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
