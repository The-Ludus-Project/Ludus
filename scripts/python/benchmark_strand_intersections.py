#!/usr/bin/env python3
"""Compare flat-capped cubic strand intersections offline for Ludus #1374.

Thanks to Alexander Reshetov, Exploiting Budan-Fourier and Vincent's Theorems
for Ray Tracing 3D Bézier Curves (HPG 2017, §§3–5),
https://doi.org/10.1145/3105762.3105783. We use its ray projection and
polynomial interval rejection idea. The polynomial below describes a sweep
of discs perpendicular to the local tangent. Exact rational Bernstein
bounds are an offline control; they are not a proposed GPU implementation.

Thanks to Cem Yuksel, High-Performance Polynomial Root Finding for Graphics
(HPG 2022, §3), https://www.cemyuksel.com/research/polynomials/. The scalar
comparator partitions at derivative roots and uses Decimal bisection.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
from decimal import Decimal, localcontext
from fractions import Fraction
import json
import math
import time


COEFFICIENT_DIGITS = 80
ROOT_RESIDUAL = Decimal("1e-48")
PARAMETER_TOLERANCE = Decimal("1e-58")
# Decimal recovery tolerances in fixture length units and their square.
AXIS_SPEED_TOLERANCE = Decimal("1e-26")
SURFACE_SQUARED_TOLERANCE = Decimal("1e-26")
MAX_BISECTIONS = 200
MAX_INTERVAL_NODES = 4096
PARAMETER_BITS = 18
MAX_PROXY_DEPTH = 12
CHORD_ERROR_IN_RADII = 0.25


@dataclass(frozen=True)
class Strand:
    # Coordinates projected into the ray frame, origin at (0,0,0), direction +Z.
    controls: tuple[tuple[Fraction, Fraction, Fraction], ...]
    start_radius: Fraction
    end_radius: Fraction


@dataclass(frozen=True)
class Probe:
    name: str
    strand: Strand
    near: Fraction = Fraction(0)
    far: Fraction = Fraction(10)
    expected: float | None = None
    should_hit: bool = True


@dataclass(frozen=True)
class Hit:
    distance: float
    parameter: float
    tangent: tuple[float, float, float]
    normal: tuple[float, float, float]
    signed_offset: float
    residual: float
    is_cap: bool


def add_polynomials(first, second):
    return tuple((first[i] if i < len(first) else 0) + (second[i] if i < len(second) else 0)
                 for i in range(max(len(first), len(second))))


def multiply_polynomials(first, second):
    result = [0] * (len(first) + len(second) - 1)
    for i, coefficient in enumerate(first):
        for j, other in enumerate(second):
            result[i + j] += coefficient * other
    return tuple(result)


def derivative(polynomial):
    return tuple(i * polynomial[i] for i in range(1, len(polynomial)))


def evaluate(polynomial, parameter):
    value = 0
    for coefficient in reversed(polynomial):
        value = value * parameter + coefficient
    return value


def add(first, second):
    return tuple(a + b for a, b in zip(first, second, strict=True))


def subtract(first, second):
    return tuple(a - b for a, b in zip(first, second, strict=True))


def scale(vector, factor):
    return tuple(value * factor for value in vector)


def dot(first, second):
    return sum(a * b for a, b in zip(first, second, strict=True))


def cross(first, second):
    x, y, z = first
    a, b, c = second
    return y * c - z * b, z * a - x * c, x * b - y * a


def normalize(vector):
    length = math.sqrt(dot(vector, vector))
    if length == 0:
        raise ValueError("Cannot normalize a degenerate vector")
    return scale(vector, 1 / length)


def power_coordinates(controls):
    return tuple((a, 3 * (b - a), 3 * (a - 2 * b + c), d - a + 3 * (b - c))
                 for a, b, c, d in zip(*controls, strict=True))


def as_bernstein(polynomial, degree):
    return tuple(sum(coefficient * Fraction(math.comb(i, j), math.comb(degree, j))
                     for j, coefficient in enumerate(polynomial[:i + 1]))
                 for i in range(degree + 1))


def split_controls(controls, midpoint):
    row = tuple(controls)
    left, right = [row[0]], [row[-1]]
    while len(row) > 1:
        row = tuple(midpoint(a, b) for a, b in zip(row, row[1:]))
        left.append(row[0])
        right.append(row[-1])
    return tuple(left), tuple(reversed(right))


def trim_polynomial(polynomial):
    coefficients = list(polynomial)
    while len(coefficients) > 1 and coefficients[-1] == 0:
        coefficients.pop()
    return tuple(coefficients)


def project_strand(strand):
    x, y, z = power_coordinates(strand.controls)
    radius = strand.start_radius, strand.end_radius - strand.start_radius
    axis_speed = derivative(z)
    transverse_speed = add_polynomials(multiply_polynomials(x, derivative(x)),
                                       multiply_polynomials(y, derivative(y)))
    negative_radius_squared = tuple(-coefficient for coefficient in multiply_polynomials(radius, radius))
    separation = add_polynomials(add_polynomials(multiply_polynomials(x, x), multiply_polynomials(y, y)),
                                 negative_radius_squared)
    # The disc plane gives (t - z) * z' = x*x' + y*y'. Substitute into
    # x² + y² + (t-z)² = r², then separately handle z' = 0 and filter spurious roots.
    polynomial = add_polynomials(multiply_polynomials(separation, multiply_polynomials(axis_speed, axis_speed)),
                                 multiply_polynomials(transverse_speed, transverse_speed))
    return (x, y, z), radius, trim_polynomial(polynomial)


def retain_intervals(polynomial, max_nodes=MAX_INTERVAL_NODES):
    """Return exact dyadic intervals covering all possible distinct roots."""
    width = Fraction(1, 1 << PARAMETER_BITS)
    if not any(polynomial):
        return (), 0, False  # A continuum of solutions needs a different query.
    pending = [(Fraction(0), Fraction(1), as_bernstein(polynomial, len(polynomial) - 1))]
    retained = set()
    tested = 0
    while pending:
        if tested == max_nodes:
            return (), tested, False
        lower, upper, controls = pending.pop()
        tested += 1
        if controls[0] == 0:
            retained.add((lower, lower))
        if controls[-1] == 0:
            retained.add((upper, upper))
        # Every Bernstein basis function is strictly positive in the interior.
        if min(controls) >= 0 or max(controls) <= 0:
            continue
        if upper - lower <= width:
            retained.add((lower, upper))
            continue
        midpoint = (lower + upper) / 2
        left, right = split_controls(controls, lambda a, b: (a + b) / 2)
        pending.append((midpoint, upper, right))
        pending.append((lower, midpoint, left))
    return tuple(sorted(retained)), tested, True


def decimal(value):
    return Decimal(value.numerator) / Decimal(value.denominator)


def refine_monotone(coefficients, slope, start, end, is_negative, counters, residual_tolerance):
    """Keep the sign bracket and accept a Newton proposal only inside it."""
    point = (start + end) / 2
    for _ in range(MAX_BISECTIONS):
        counters[0] += 1
        value = evaluate(coefficients, point)
        if value == 0 or end - start <= PARAMETER_TOLERANCE:
            return point
        if (value < 0) == is_negative:
            start = point
        else:
            end = point
        trial = (start + end) / 2
        if slope:
            counters[1] += 1
            gradient = evaluate(slope, point)
            if gradient:
                correction = value / gradient
                if abs(correction) <= PARAMETER_TOLERANCE and abs(value) <= residual_tolerance:
                    return point
                proposal = point - correction
                if start < proposal < end:
                    trial = proposal
        point = trial
    raise RuntimeError("Decimal root refinement exhausted its iteration budget")


def scalar_roots(polynomial, lower, upper, counters, *, should_use_newton=False):
    """Find distinct roots by derivative partition and bounded refinement."""
    coefficients = trim_polynomial(polynomial)
    degree = len(coefficients) - 1
    if degree == 0:
        return ()
    if degree == 1:
        root = -coefficients[0] / coefficients[1]
        return (min(upper, max(lower, root)),) if lower - PARAMETER_TOLERANCE <= root <= upper + PARAMETER_TOLERANCE else ()
    slope = derivative(coefficients)
    critical = scalar_roots(slope, lower, upper, counters, should_use_newton=should_use_newton)
    points = sorted({lower, upper, *critical})
    scale_value = max(abs(coefficient) for coefficient in coefficients)
    values = [evaluate(coefficients, point) for point in points]
    near_zero = [abs(value) <= scale_value * ROOT_RESIDUAL for value in values]
    roots = [point for point, is_zero in zip(points, near_zero, strict=True) if is_zero]
    for i in range(len(points) - 1):
        if near_zero[i] or near_zero[i + 1] or (values[i] < 0) == (values[i + 1] < 0):
            continue
        roots.append(refine_monotone(coefficients, slope if should_use_newton else (), points[i], points[i + 1],
                                     values[i] < 0, counters, scale_value * ROOT_RESIDUAL))
    return tuple(sorted(set(roots)))


def make_hit(distance, parameter, center, speed, acceleration, radius, radius_speed, is_cap):
    radial = (-center[0], -center[1], distance - center[2])
    distance_to_axis = dot(radial, radial).sqrt()
    speed_length = dot(speed, speed).sqrt()
    if speed_length == 0:
        return None
    tangent = tuple(component / speed_length for component in speed)
    if is_cap:
        normal = scale(tangent, -1 if parameter == 0 else 1)
        residual = max(Decimal(0), distance_to_axis - radius)
    else:
        radial_normal = tuple(component / distance_to_axis for component in radial)
        # The longitudinal derivative of a normal-plane disc has axial
        # component |C'| - r (T' · N). Its radial component is r'.
        axial_speed = speed_length - radius * dot(acceleration, radial_normal) / speed_length
        if axial_speed <= 0:
            return None  # Degenerate or folded parameterization.
        normal = normalize(tuple(float(value) for value in
                                 subtract(radial_normal, scale(tangent, radius_speed / axial_speed))))
        residual = abs(distance_to_axis - radius)
    transverse_length = (tangent[0] ** 2 + tangent[1] ** 2).sqrt()
    offset = dot(radial, (tangent[1], -tangent[0], Decimal(0))) / (radius * transverse_length) if transverse_length else 0
    return Hit(float(distance), float(parameter), tuple(map(float, tangent)), tuple(map(float, normal)),
               float(offset), float(residual), is_cap)


def recover_hits(probe, coordinates, radius_polynomial, parameters):
    near, far = decimal(probe.near), decimal(probe.far)
    first_derivatives = tuple(derivative(coordinate) for coordinate in coordinates)
    second_derivatives = tuple(derivative(coordinate) for coordinate in first_derivatives)
    hits = []
    for parameter, is_cap in [(value, False) for value in parameters] + [(Decimal(0), True), (Decimal(1), True)]:
        x, y, z = center = tuple(evaluate(coordinate, parameter) for coordinate in coordinates)
        x_speed, y_speed, z_speed = speed = tuple(evaluate(item, parameter) for item in first_derivatives)
        acceleration = tuple(evaluate(item, parameter) for item in second_derivatives)
        radius = evaluate(radius_polynomial, parameter)
        transverse_speed = x * x_speed + y * y_speed
        separation = radius * radius - x * x - y * y
        if abs(z_speed) > AXIS_SPEED_TOLERANCE:
            candidates = (z + transverse_speed / z_speed,)
        elif is_cap or abs(transverse_speed) > SURFACE_SQUARED_TOLERANCE or separation < -SURFACE_SQUARED_TOLERANCE:
            continue
        else:
            # A perpendicular ray lies in this cross section. Its two disc
            # edge points are admissible; coplanar caps own neither point.
            extent = max(Decimal(0), separation).sqrt()
            candidates = (z - extent, z + extent) if extent else (z,)
        for distance in candidates:
            radial_squared = x * x + y * y + (distance - z) ** 2
            radius_squared = radius * radius
            residual = radial_squared - radius_squared
            if not near <= distance <= far:
                continue
            if residual > SURFACE_SQUARED_TOLERANCE or (not is_cap and abs(residual) > SURFACE_SQUARED_TOLERANCE):
                continue
            hit = make_hit(distance, parameter, center, speed, acceleration, radius, radius_polynomial[1], is_cap)
            if hit is not None:
                hits.append(hit)
    return sorted(hits, key=lambda hit: (hit.distance, hit.parameter, not hit.is_cap))


def compare_intervals(probe):
    with localcontext() as context:
        context.prec = COEFFICIENT_DIGITS
        coordinates, radius, polynomial = project_strand(probe.strand)
        coordinates = tuple(tuple(map(decimal, coordinate)) for coordinate in coordinates)
        radius = tuple(map(decimal, radius))
        projected = tuple(map(decimal, polynomial))
        oracle_counters, candidate_counters, newton_counters = [0], [0], [0, 0]
        oracle_roots = scalar_roots(projected, Decimal(0), Decimal(1), oracle_counters)
        intervals, nodes, is_resolved = retain_intervals(polynomial)
        if not is_resolved:
            raise RuntimeError(f"{probe.name}: interval rejection did not resolve the query")
        missed = sum(not any(decimal(lower) - PARAMETER_TOLERANCE <= root <= decimal(upper) + PARAMETER_TOLERANCE
                             for lower, upper in intervals) for root in oracle_roots)
        candidate_roots = tuple(sorted({root for lower, upper in intervals
                                       for root in scalar_roots(projected, decimal(lower), decimal(upper),
                                                                candidate_counters)}))
        newton_roots = tuple(sorted({root for lower, upper in intervals
                                    for root in scalar_roots(projected, decimal(lower), decimal(upper),
                                                             newton_counters, should_use_newton=True)}))
        if len(candidate_roots) != len(newton_roots) or any(
                abs(bisection - refined) > 4 * PARAMETER_TOLERANCE
                for bisection, refined in zip(candidate_roots, newton_roots, strict=True)):
            raise RuntimeError(f"{probe.name}: safeguarded refinement changed the accepted roots")
        oracle = recover_hits(probe, coordinates, radius, oracle_roots)
        candidate = recover_hits(probe, coordinates, radius, candidate_roots)
        refined = recover_hits(probe, coordinates, radius, newton_roots)
        if len(candidate) != len(refined) or any(abs(first.distance - second.distance) > 1e-10
                                                 for first, second in zip(candidate, refined, strict=True)):
            raise RuntimeError(f"{probe.name}: safeguarded refinement changed accepted hits")
        return oracle, candidate, {
            "oracle_roots": len(oracle_roots),
            "retained_intervals": len(intervals),
            "interval_nodes": nodes,
            "missed_intervals": missed,
            "candidate_bisections": candidate_counters[0],
            "oracle_bisections": oracle_counters[0],
            "newton_value_evaluations": newton_counters[0],
            "newton_slope_evaluations": newton_counters[1],
            "max_newton_side_residual": max((hit.residual for hit in refined if not hit.is_cap), default=0),
            "max_side_residual": max((hit.residual for hit in candidate if not hit.is_cap), default=0),
        }


def proxy_rings(strand, sides):
    controls = tuple(tuple(map(float, point)) for point in strand.controls)
    start_radius, end_radius = float(strand.start_radius), float(strand.end_radius)
    tolerance = CHORD_ERROR_IN_RADII * min(start_radius, end_radius)
    parameters = [0.0]

    def split(span, lower, upper, depth):
        start, first, second, end = span
        chord = subtract(end, start)
        deviations = (subtract(first, add(start, scale(chord, 1 / 3))),
                      subtract(second, add(start, scale(chord, 2 / 3))))
        if max(dot(value, value) for value in deviations) <= tolerance * tolerance:
            parameters.append(upper)
        elif depth == MAX_PROXY_DEPTH:
            raise RuntimeError("Triangle proxy subdivision exhausted its depth budget")
        else:
            left, right = split_controls(span, lambda a, b: scale(add(a, b), 0.5))
            midpoint = (lower + upper) / 2
            split(left, lower, midpoint, depth + 1)
            split(right, midpoint, upper, depth + 1)

    split(controls, 0.0, 1.0, 0)
    rings = []
    coordinates = power_coordinates(controls)
    for parameter in parameters:
        center = tuple(evaluate(coordinate, parameter) for coordinate in coordinates)
        tangent = normalize(tuple(evaluate(derivative(coordinate), parameter) for coordinate in coordinates))
        axis = (1, 0, 0) if abs(tangent[0]) < 0.9 else (0, 1, 0)
        normal = normalize(cross(tangent, axis))
        binormal = cross(tangent, normal)
        radius = start_radius + parameter * (end_radius - start_radius)
        rings.append(tuple(add(center, scale(add(scale(normal, math.cos(math.tau * side / sides)),
                                                 scale(binormal, math.sin(math.tau * side / sides))), radius))
                           for side in range(sides)))
    return rings


def trace_proxy(probe, sides):
    rings = proxy_rings(probe.strand, sides)
    triangles = []
    for first, second in zip(rings, rings[1:]):
        for i in range(sides):
            j = (i + 1) % sides
            triangles.extend(((first[i], first[j], second[j]), (first[i], second[j], second[i])))
    for i in range(1, sides - 1):
        triangles.extend(((rings[0][0], rings[0][i + 1], rings[0][i]),
                          (rings[-1][0], rings[-1][i], rings[-1][i + 1])))
    closest = None
    for a, b, c in triangles:
        # Ray origin is the 2D origin and its axis is +Z. Projected area
        # weights yield the distance directly, including triangles hit at edges.
        weights = cross((a[0], b[0], c[0]), (a[1], b[1], c[1]))
        if min(weights) < 0 < max(weights):
            continue
        denominator = sum(weights)
        if denominator == 0:
            continue
        distance = dot(weights, (a[2], b[2], c[2])) / denominator
        if probe.near <= distance <= probe.far and (closest is None or distance < closest[0]):
            closest = distance, normalize(cross(subtract(b, a), subtract(c, a)))
    return closest, len(triangles)


def make_strand(x, y, z, radius, end_radius=None):
    controls = tuple(zip(*(as_bernstein(tuple(map(Fraction, coordinate)), 3) for coordinate in (x, y, z)), strict=True))
    return Strand(controls, Fraction(radius), Fraction(radius if end_radius is None else end_radius))


def rotate_probe(strand):
    # Apply a rigid transform to the curve and ray, then express it in the
    # rotated ray frame. Fractions make the 3-4-5 rotation exact.
    axes = ((Fraction(3, 5), 0, Fraction(-4, 5)),
            (0, 1, 0),
            (Fraction(4, 5), 0, Fraction(3, 5)))
    origin = (Fraction(7, 5), Fraction(-2, 5), Fraction(3, 10))
    controls = []
    for point in strand.controls:
        world = tuple(base + sum(value * axis[i] for value, axis in zip(point, axes, strict=True))
                      for i, base in enumerate(origin))
        controls.append(tuple(dot(subtract(world, origin), axis) for axis in axes))
    return Strand(tuple(controls), strand.start_radius, strand.end_radius)


def controls():
    # All coordinates and radii are rational in the ray frame. Polynomial x
    # controls place the two projected crossings without relying on a mesh.
    def straight(offset):
        return make_strand((offset,), (-1, 2), (2,), "0.1")

    crossing = make_strand(("0.1875", -1, 1), (0,), (2, 4), "0.005")
    close = make_strand(("1.9992", -8, 8), (0,), (2, 4), "0.0004")
    tapered_cubic = make_strand(
        ("0.22", -1, 1, "0.1"), ("0.002", "0.001", "-0.005", "0.003"),
        (2, 3, "0.5", "-0.1"), "0.015", "0.009")
    return (
        Probe("tapered_cubic", tapered_cubic),
        Probe("straight_side", straight("0.06"), expected=1.92),
        Probe("inside_tangency", straight("0.099999"), expected=2 - math.sqrt(0.1 ** 2 - 0.099999 ** 2)),
        Probe("tangent", straight("0.1"), expected=2),
        Probe("outside_tangency", straight("0.100001"), should_hit=False),
        Probe("axial_cap", make_strand(("0.06",), (0,), (2, 1), "0.1"), expected=2),
        Probe("grazing_along_axis", make_strand(("0.11", "-0.025"), (0,), (2, 3), "0.1"),
              expected=15.2 - math.hypot(120, 1) * 0.1),
        Probe("straight_side_rotated", rotate_probe(straight("0.06")), expected=1.92),
        Probe("tapered_side", make_strand(("0.02",), (-1, 2), (2,), "0.04", "0.12"),
              expected=2 - math.sqrt(0.08 ** 2 - 0.02 ** 2)),
        Probe("double_crossing", crossing),
        Probe("double_crossing_after_near", crossing, near=Fraction(4)),
        Probe("double_crossing_before_far", crossing, far=Fraction(2), should_hit=False),
        Probe("close_projected_crossings", close),
    )


def run():
    results = []
    for probe in controls():
        start = time.perf_counter_ns()
        oracle, candidate, metrics = compare_intervals(probe)
        comparison_ns = time.perf_counter_ns() - start
        if metrics["missed_intervals"] or bool(oracle) != probe.should_hit or len(oracle) != len(candidate):
            raise RuntimeError(f"{probe.name}: oracle/candidate domain mismatch: {metrics}, {oracle}, {candidate}")
        if any(abs(first.distance - second.distance) > 1e-10 or abs(first.parameter - second.parameter) > 1e-10
               for first, second in zip(oracle, candidate, strict=True)):
            raise RuntimeError(f"{probe.name}: compact candidate differs from the independent scalar solver")
        if probe.expected is not None and abs(oracle[0].distance - probe.expected) > 1e-10:
            raise RuntimeError(f"{probe.name}: analytic hit distance differs from the scalar solver")
        row = {"probe": probe.name, "geometry_comparison_ns": comparison_ns, **metrics,
               "all_hit_distances": [hit.distance for hit in oracle]}
        if oracle:
            row["closest_hit"] = vars(oracle[0])
        for sides in (4, 8):
            start = time.perf_counter_ns()
            hit, count = trace_proxy(probe, sides)
            proxy_ns = time.perf_counter_ns() - start
            entry = {"build_and_trace_ns": proxy_ns, "triangle_count": count,
                     "distance": hit[0] if hit else None}
            if hit and oracle:
                entry["distance_error"] = abs(hit[0] - oracle[0].distance)
                cosine = min(1, max(-1, dot(hit[1], oracle[0].normal)))
                entry["normal_error_degrees"] = math.degrees(math.acos(cosine))
            row[f"proxy_{sides}_sides"] = entry
        results.append(row)
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.parse_args()
    print(json.dumps(run(), indent=2))


if __name__ == "__main__":
    main()
