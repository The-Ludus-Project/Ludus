"""Deterministic plane-parallel comparator, sweep and calibration of the reference skin's finite-slab fit.

renderer-systems.md, "Finite-slab correction", declares the medium, the meaning of base colour and the tolerance.
Run without arguments to print the sweep as JSON, or with --calibrate to refit the constants of
renderer_reference_layout.h from the calibration cells.
"""

import argparse
import json
from math import ceil, copysign, cos, exp, expm1, inf, log2, pi, sqrt
from pathlib import Path
import re

# Radiance factors pi L / E. NORMAL_TRANSMISSION is Ludus's 1 - F0 on the diffuse exit. The tolerance is the paired
# slab fixture's 0.006 scene-linear radiance at E = 3.
NORMAL_TRANSMISSION = 0.96
TOLERANCE = 0.006 * pi / 3
ALBEDOS = (0.1, 0.3, 0.5, 0.7, 0.8, 0.9, 0.95, 0.98, 0.99)
DEPTHS = (0.25, 0.5, 1, 2, 3, 5, 10, 15, 20, 25, 32, 64)
BASE_COLOURS = (0.85, 0.9, 0.95, 1.0)
HELD_OUT_ALBEDOS = (0.9, 0.95, 0.99)
HELD_OUT_DEPTHS = (15, 20, 25)
CALIBRATION_ALBEDOS = (0.1, 0.3, 0.5, 0.7, 0.8, 0.86, 0.93, 0.97, 0.98, 0.995)
CALIBRATION_BASE_COLOURS = (0.95, 1.0)
# Each depth chain doubles its first layer, so one chain yields every power of two times its start.
CALIBRATION_CHAINS = (1, 1.25, 1.5, 1.875)
MINIMUM_CALIBRATION_DEPTH = 0.12
MAXIMUM_CALIBRATION_DEPTH = 64
FIRST_LAYER_DEPTH = 1e-6
ANGLES = 16
H_ANGLES = 64

LAYOUT = Path(__file__).resolve().parents[2] / "modules/graphics/renderer/shaders/renderer_reference_layout.h"
CONSTANT_PREFIX = "LUDUS_REFERENCE_SUBSURFACE_SLAB_"
# The constants that --calibrate varies, in the order of the parameter vector.
FITTED = (
    "DECAY_BASE", "DECAY_SLOPE", "INTERNAL_REFLECTION_RATE", "TRANSIENT_BASE", "TRANSIENT_SLOPE",
    "TRANSMITTANCE_BASE", "TRANSMITTANCE_SLOPE", "TRANSMITTANCE_CURVE",
    "REFLECTANCE_BASE", "REFLECTANCE_SLOPE", "REFLECTANCE_CURVE",
    "REFLECTION_RATE_BASE", "REFLECTION_RATE_SLOPE",
)  # fmt: skip


def gauss_legendre(count):
    """Nodes and weights on [0, 1]."""

    nodes, weights = [], []
    for index in range(count):
        x = cos(pi * (index + 0.75) / (count + 0.5))
        for _ in range(100):
            previous, value = 1.0, x
            for order in range(2, count + 1):
                previous, value = value, ((2 * order - 1) * x * value - (order - 1) * previous) / order
            derivative = count * (x * value - previous) / (x * x - 1)
            step = value / derivative
            x -= step
            if abs(step) < 1e-15:
                break
        nodes.append((x + 1) / 2)
        weights.append(1 / ((1 - x * x) * derivative * derivative))
    return nodes, weights


NODES, WEIGHTS = gauss_legendre(ANGLES)
# A zero-weight node carries the axial direction without joining the angular integrals.
COSINES = [*NODES, 1.0]
PROJECTED = [2 * cosine * weight for cosine, weight in zip(COSINES, [*WEIGHTS, 0.0])]
SIZE = len(COSINES)
AXIAL = SIZE - 1


def multiply(left, right):
    columns = list(zip(*right))
    return [[sum(map(float.__mul__, row, column)) for column in columns] for row in left]


def solve(matrix, right):
    size = len(matrix)
    rows = [[*matrix[i], *right[i]] for i in range(size)]
    for i in range(size):
        pivot = max(range(i, size), key=lambda row: abs(rows[row][i]))
        rows[i], rows[pivot] = rows[pivot], rows[i]
        scale = 1 / rows[i][i]
        rows[i] = [value * scale for value in rows[i]]
        for row in range(size):
            factor = rows[row][i]
            if row != i and factor != 0:
                rows[row] = [value - factor * other for value, other in zip(rows[row], rows[i])]
    return [row[size:] for row in rows]


# Thanks to James E. Hansen and Larry D. Travis, "Light scattering in planetary atmospheres", Space Science Reviews
# 16(4), 1974, pp. 527-610, https://doi.org/10.1007/BF00168069, for the doubling method: two identical layers combine
# through the light that bounces between them. The first layer scatters once, which is exact to its squared depth.
def double_layers(albedo, first_depth, maximum_depth):
    """Yield (depth, reflected, transmitted, escaped power) while doubling a layer up to maximum_depth.

    Reflected and transmitted are axial radiance factors for normal incidence, without the unscattered beam. The
    power is the fraction of the incident beam that leaves through either face, the unscattered beam included.
    """
    depth = first_depth
    reflection = [[albedo / (4 * (a + b)) * -expm1(-depth * (1 / a + 1 / b)) for b in COSINES] for a in COSINES]
    transmission = [
        [
            albedo / 4 * (depth / (a * a) * exp(-depth / a) if a == b
                          else (exp(-depth / a) - exp(-depth / b)) / (a - b))
            for b in COSINES
        ]
        for a in COSINES
    ]  # fmt: skip
    beam = [exp(-depth / a) for a in COSINES]
    while True:
        power = beam[AXIAL] + sum(
            (reflection[i][AXIAL] + transmission[i][AXIAL]) * PROJECTED[i] for i in range(SIZE)
        )
        yield depth, reflection[AXIAL][AXIAL], transmission[AXIAL][AXIAL], power
        if depth >= maximum_depth:
            return
        bounce = [[value * weight for value, weight in zip(row, PROJECTED)] for row in reflection]
        cross = [[value * weight for value, weight in zip(row, PROJECTED)] for row in transmission]
        repeated = multiply(bounce, bounce)
        returned = multiply(bounce, reflection)
        system = [[float(i == j) - repeated[i][j] for j in range(SIZE)] for i in range(SIZE)]
        down = solve(
            system,
            [[transmission[i][j] + returned[i][j] * beam[j] for j in range(SIZE)] for i in range(SIZE)],
        )
        up = multiply(bounce, down)
        up = [[reflection[i][j] * beam[j] + up[i][j] for j in range(SIZE)] for i in range(SIZE)]
        cross_up, cross_down = multiply(cross, up), multiply(cross, down)
        reflection = [
            [reflection[i][j] + beam[i] * up[i][j] + cross_up[i][j] for j in range(SIZE)] for i in range(SIZE)
        ]
        transmission = [
            [beam[i] * down[i][j] + transmission[i][j] * beam[j] + cross_down[i][j] for j in range(SIZE)]
            for i in range(SIZE)
        ]
        beam = [value * value for value in beam]
        depth *= 2


def measure_slab(albedo, depth):
    """Axial reflected and transmitted radiance factors, and the escaped power, of one slab."""
    doublings = ceil(log2(depth / FIRST_LAYER_DEPTH))
    *_, last = double_layers(albedo, depth / 2**doublings, depth * 0.75)
    return last[1:]


H_NODES, H_WEIGHTS = gauss_legendre(H_ANGLES)


def compute_axial_h(albedo):
    """Chandrasekhar's H(1) for isotropic scattering, from the nonlinear equation's stable reciprocal form."""
    root = sqrt(1 - albedo)
    values = [1.0] * H_ANGLES

    def evaluate(cosine):
        integral = sum(w * x * h / (cosine + x) for x, w, h in zip(H_NODES, H_WEIGHTS, values))
        return 1 / (root + albedo / 2 * integral)

    while True:
        updated = [evaluate(x) for x in H_NODES]
        change = max(abs(a - b) for a, b in zip(values, updated))
        values = [(a + b) / 2 for a, b in zip(values, updated)]
        if change < 1e-12:
            return evaluate(1.0)


def compute_base_colour(albedo):
    """The base colour whose half-space has this medium's axial radiance factor, alpha H(1)^2 / 8."""
    return albedo * compute_axial_h(albedo) ** 2 / (8 * NORMAL_TRANSMISSION)


def compute_albedo(base_colour):
    """The single-scattering albedo of a base colour in [0, 1], by bisection."""
    low, high = 0.0, 1.0
    for _ in range(50):
        middle = (low + high) / 2
        if compute_base_colour(middle) < base_colour:
            low = middle
        else:
            high = middle
    return (low + high) / 2


def read_constants(path=LAYOUT):
    pattern = re.compile(rf"^#define {CONSTANT_PREFIX}(\w+) \(?(-?[\d.]+)f\)?$", re.MULTILINE)
    return {name: float(value) for name, value in pattern.findall(path.read_text(encoding="utf-8"))}


def evaluate_unbounded(constants, base_colour, depth):
    """The fitted fractions of base colour before the energy bound and the solid blend."""
    c = constants
    axial = c["CONSERVATIVE_H"]
    slope = axial - 1
    scaled = c["ALBEDO_SCALE"] * base_colour
    root = (axial * sqrt(axial**2 + scaled * (slope**2 - 1)) - scaled * slope) / (axial**2 + scaled * slope**2)
    s = root * (1 + c["ABSORPTION_CORRECTION"] * (1 - root) ** 2)
    k = min(1, s * sqrt(3 - s * s * (c["DECAY_BASE"] + c["DECAY_SLOPE"] * s * s)))
    internal = exp(-c["INTERNAL_REFLECTION_RATE"] * s)
    decay = exp(-k * depth)
    crossing = decay / (1 - internal * decay * decay)
    excess = c["TRANSIENT_MINIMUM"] + (1 - k) * (c["TRANSIENT_BASE"] + c["TRANSIENT_SLOPE"] * k)
    amplitude = k * (
        c["TRANSMITTANCE_BASE"] + k * (c["TRANSMITTANCE_SLOPE"] + c["TRANSMITTANCE_CURVE"] * k)
    ) / excess  # fmt: skip
    transmitted = amplitude * (crossing - exp(-(k + excess) * depth) / (1 - internal))
    loss = k * (c["REFLECTANCE_BASE"] + k * (c["REFLECTANCE_SLOPE"] + c["REFLECTANCE_CURVE"] * k))
    rate = c["REFLECTION_RATE_BASE"] + c["REFLECTION_RATE_SLOPE"] * k
    reflected = 1 - loss * decay * crossing - (1 - loss / (1 - internal)) * exp(-rate * depth)
    return reflected, transmitted


def evaluate_fit(constants, base_colour, depth):
    """EvaluateReferenceSubsurfaceSlab in binary64."""
    reflected, transmitted = evaluate_unbounded(constants, base_colour, depth)
    if base_colour * (reflected + transmitted) > 1:
        transmitted = 1 / base_colour - reflected
    thin = constants["THIN_SCALE"]
    blend = (depth / constants["OPTICAL_DEPTH_SCALE"] - thin) / (constants["SOLID_SCALE"] - thin)
    blend = min(max(blend, 0), 1)
    weight = 1 - blend * blend * (3 - 2 * blend)
    return 1 - weight * (1 - reflected), weight * transmitted


def sweep(constants):
    media = [(albedo, compute_base_colour(albedo)) for albedo in ALBEDOS]
    media += [(compute_albedo(colour), colour) for colour in BASE_COLOURS]
    rows = []
    for albedo, colour in media:
        for depth in DEPTHS:
            reflected, transmitted, _ = measure_slab(albedo, depth)
            fit = [NORMAL_TRANSMISSION * colour * value for value in evaluate_fit(constants, colour, depth)]
            is_bounded = colour * sum(evaluate_unbounded(constants, colour, depth)) > 1
            rows.append([
                round(albedo, 6), round(colour, 6), depth, round(reflected, 6), round(transmitted, 6),
                round(fit[0] - reflected, 6), round(fit[1] - transmitted, 6),
                albedo in HELD_OUT_ALBEDOS or depth in HELD_OUT_DEPTHS, is_bounded,
            ])  # fmt: skip
    return {
        "quantity": "axial radiance factor pi L / E at normal incidence; errors are fit minus comparator",
        "medium": "index-matched, homogeneous, isotropic",
        "tolerance": round(TOLERANCE, 6),
        "constants": constants,
        "columns": [
            "singleScatteringAlbedo", "baseColour", "opticalDepth", "reflected", "transmitted",
            "reflectedError", "transmittedError", "heldOut", "energyBounded",
        ],
        "cells": rows,
    }  # fmt: skip


def minimize(residuals, parameters, iterations=60):
    """Levenberg-Marquardt with forward differences."""
    damping = 1e-3
    values = residuals(parameters)
    cost = sum(value * value for value in values)
    count = len(parameters)
    for _ in range(iterations):
        jacobian = []
        for index in range(count):
            step = 1e-6 * max(1, abs(parameters[index]))
            moved = list(parameters)
            moved[index] += step
            jacobian.append([(a - b) / step for a, b in zip(residuals(moved), values)])
        normal = [[sum(map(float.__mul__, a, b)) for b in jacobian] for a in jacobian]
        gradient = [[-sum(map(float.__mul__, a, values))] for a in jacobian]
        while damping < 1e12:
            damped = [[v * (1 + damping) if i == j else v for j, v in enumerate(row)] for i, row in enumerate(normal)]
            candidate = [p + d[0] for p, d in zip(parameters, solve(damped, gradient))]
            try:
                trial = residuals(candidate)
                trial_cost = sum(value * value for value in trial)
            except (ValueError, OverflowError, ZeroDivisionError):
                trial_cost = inf
            if trial_cost < cost:
                has_converged = cost - trial_cost < 1e-12 * cost
                parameters, values, cost = candidate, trial, trial_cost
                damping /= 5
                break
            damping *= 4
        else:
            return parameters
        if has_converged:
            return parameters
    return parameters


def calibrate(constants):
    """Refit FITTED by rising powers of the error, which approaches the smallest maximum error."""
    media = [(albedo, compute_base_colour(albedo)) for albedo in CALIBRATION_ALBEDOS]
    media += [(compute_albedo(colour), colour) for colour in CALIBRATION_BASE_COLOURS]
    cells = []
    for albedo, colour in media:
        for start in CALIBRATION_CHAINS:
            first = start * 2.0 ** -ceil(log2(start / FIRST_LAYER_DEPTH))
            for depth, reflected, transmitted, _ in double_layers(albedo, first, MAXIMUM_CALIBRATION_DEPTH):
                is_held_out = any(abs(depth - other) < 1e-6 for other in HELD_OUT_DEPTHS)
                if MINIMUM_CALIBRATION_DEPTH <= depth <= MAXIMUM_CALIBRATION_DEPTH and not is_held_out:
                    cells.append((colour, depth, reflected, transmitted))

    def errors(parameters):
        trial = constants | dict(zip(FITTED, parameters))
        result = []
        for colour, depth, *measured in cells:
            fit = evaluate_unbounded(trial, colour, depth)
            result += [NORMAL_TRANSMISSION * colour * value - other for value, other in zip(fit, measured)]
        return result

    parameters = minimize(errors, [constants[name] for name in FITTED])
    for power in (4, 6, 10, 16):
        for _ in range(3):
            scale = max(map(abs, errors(parameters)))
            parameters = minimize(
                lambda trial: [copysign(abs(value / scale) ** (power / 2), value) for value in errors(trial)],
                parameters,
            )
    rounded = [round(value, 3) for value in parameters]
    return {
        "constants": dict(zip(FITTED, rounded)),
        "cells": len(cells),
        "largestCalibrationError": max(map(abs, errors(rounded))),
    }


def format_report(report):
    """JSON with one sweep cell per line."""
    rows = report.get("cells")
    if not isinstance(rows, list):
        return json.dumps(report, indent=2, allow_nan=False)
    text = json.dumps(report | {"cells": []}, indent=2, allow_nan=False)
    lines = ",\n    ".join(json.dumps(row, allow_nan=False) for row in rows)
    return text.replace('"cells": []', f'"cells": [\n    {lines}\n  ]')


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--calibrate", action="store_true", help="refit the constants (several minutes)")
    arguments = parser.parse_args()
    shared = read_constants()
    print(format_report(calibrate(shared) if arguments.calibrate else sweep(shared)))
