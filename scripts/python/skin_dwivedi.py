"""Offline light escape from the 5 mm slab. Independent of both runtime tracers."""

import json
from math import atanh, cos, exp, expm1, hypot, log1p, pi, sin, sqrt
from random import Random
from statistics import mean, stdev
from time import process_time

from skin_slab_walks import ALBEDO, CHUNK, IRRADIANCE, NEAR_PROBABILITY, REPLICATES, SLABS


SLAB = next(slab for slab in SLABS if slab.name == "back")
METHODS = ("ordinary", "nearest", "dwivedi")
GUIDE_SHARE = 2 * NEAR_PROBABILITY - 1
REFERENCE_WALKS = 131072
SECONDS = 0.3
# In optical lengths, one unit is 5 mm. Rings exclude the ballistic beam.
RADIUS = (0.5, 1.5)
SCORES = ("escape", "front", "rear", "core", "middle", "outer")


# Thanks to Eugene d'Eon and Jaroslav Krivanek, "Zero-Variance Theory for Efficient
# Subsurface Scattering", SIGGRAPH 2020 course notes, §6.6, equations 65–69,
# https://eugenedeon.com/pdfs/zv2020.pdf#page=23. Use their asymptotic half-space
# law as one proposal component in a finite slab. Positive cosine points out.
def solve_stretch(albedo):
    """Find mean free path / diffusion length for isotropic exponential flights."""
    lower, upper = 0.0, 1.0
    for _ in range(52):
        beta = (lower + upper) / 2
        if albedo * atanh(beta) < beta:
            lower = beta
        else:
            upper = beta
    return (lower + upper) / 2


def guided_cosine(unit, beta):
    """Invert the CDF proportional to 1/(1-beta*mu) on [-1,1]."""
    return -1 - (1 + beta) * expm1(-2 * unit * atanh(beta)) / beta


def phase_cosine(unit, slope):
    """Inverse cosine CDF for a linear phase function about the incident ray."""
    if unit == 0:
        return -1.0
    signed = 2 * unit - 1
    return (2 * signed + slope) / (1 + sqrt(1 + slope * (2 * signed + slope)))


def polar(cosine, azimuth):
    sine = sqrt(max(0.0, 1 - cosine * cosine))
    return sine * cos(azimuth), sine * sin(azimuth), cosine


def turn(direction, cosine, azimuth):
    """Map a local sample to an orthonormal frame around the incoming direction."""
    x, y, z = direction
    a, b, c = polar(cosine, azimuth)
    radial = hypot(x, y)
    if radial == 0:
        return a, b, c * z
    return ((a * z * x - b * y) / radial + c * x,
            (a * z * y + b * x) / radial + c * y,
            c * z - a * radial)


def relative_density(method, cosine, length, escapes, beta):
    """Guide joint density / ordinary isotropic density, integrating the terminal tail."""
    if method == "nearest":
        return 2.0 if cosine >= 0 else 0.0
    rate = 1 - beta * cosine
    ratio = ALBEDO * exp(beta * cosine * length)
    return ratio / rate if escapes else ratio


def sample_step(draw, method, slope, beta, incoming, depth):
    """Return the sampled direction, clipped flight, escape flag and likelihood ratio."""
    near = -1 if depth <= SLAB.thickness / 2 else 1
    guided = method != "ordinary" and draw() < GUIDE_SHARE
    if guided:
        cosine = draw() if method == "nearest" else guided_cosine(draw(), beta)
        outgoing = polar(near * cosine, 2 * pi * draw())
        rate = 1 - beta * cosine if method == "dwivedi" else 1
    else:
        outgoing = turn(incoming, phase_cosine(draw(), slope), 2 * pi * draw())
        rate = 1
    z = outgoing[2]
    length = -log1p(-draw()) / rate
    plane_distance = SLAB.thickness - depth if z > 0 else depth
    distance = plane_distance / abs(z) if z else float("inf")
    escapes = length >= distance
    length = min(length, distance)
    if method == "ordinary":
        return outgoing, length, escapes, 1.0
    # Both branches are evaluated at the same direction and collision/exit event.
    physical = 1 + slope * sum(a * b for a, b in zip(incoming, outgoing))
    guide = relative_density(method, near * z, length, escapes, beta)
    return outgoing, length, escapes, physical / ((1 - GUIDE_SHARE) * physical + GUIDE_SHARE * guide)


def walk(draw, method, slope, beta):
    depth = -log1p(-draw())
    if depth >= SLAB.thickness:
        return 1, 1.0, 1, None
    direction = (0, 0, 1)
    x = y = 0.0
    weight = 1.0
    flights = 1
    while draw() < ALBEDO:
        direction, length, escapes, ratio = sample_step(draw, method, slope, beta, direction, depth)
        flights += 1
        weight *= ratio
        x += length * direction[0]
        y += length * direction[1]
        if escapes:
            return flights, weight, direction[2], hypot(x, y)
        depth += length * direction[2]
    return flights, 0.0, 0, None


def reference_walk(draw, slope):
    """Implicit capture and rejection from the global sphere, with no guiding."""
    x = y = depth = 0.0
    dx, dy, dz = 0, 0, 1
    weight = 1.0
    flights = 0
    while True:
        flights += 1
        length = -log1p(-draw())
        endpoint = depth + length * dz
        if (dz < 0 and endpoint <= 0) or endpoint >= SLAB.thickness:
            plane = 0 if dz < 0 else SLAB.thickness
            travel = (plane - depth) / dz
            radius = hypot(x + travel * dx, y + travel * dy) if flights > 1 else None
            return flights, weight, dz, radius
        x += length * dx
        y += length * dy
        depth = endpoint
        weight *= ALBEDO
        while True:
            a, b, c = polar(2 * draw() - 1, 2 * pi * draw())
            if (1 + slope) * draw() <= 1 + slope * (a * dx + b * dy + c * dz):
                dx, dy, dz = a, b, c
                break


def trial(method, slope, seed):
    draw = Random(seed).random
    start = process_time()
    beta = solve_stretch(ALBEDO) if method == "dwivedi" else 0
    prepared = process_time() - start if method == "dwivedi" else 0.0
    scores = dict.fromkeys(SCORES, 0.0)
    counts = {}
    paths = 0
    while True:
        for _ in range(CHUNK):
            if method == "reference":
                flights, weight, z, radius = reference_walk(draw, slope)
            else:
                flights, weight, z, radius = walk(draw, method, slope, beta)
            counts[flights] = counts.get(flights, 0) + 1
            if weight:
                scores["escape"] += weight
                energy = weight * IRRADIANCE
                scores["front" if z < 0 else "rear"] += energy
                if radius is not None:
                    ring = "core" if radius < RADIUS[0] else "middle" if radius < RADIUS[1] else "outer"
                    scores[ring] += energy
        paths += CHUNK
        elapsed = process_time() - start
        done = paths >= REFERENCE_WALKS if method == "reference" else elapsed >= SECONDS
        if done:
            break
    below = 0
    for tail in sorted(counts):
        below += counts[tail]
        if 100 * below >= 99 * paths:
            break
    return dict(seed=seed, paths=paths, seconds=elapsed, preparation=prepared,
                p99Flights=tail, maxFlights=max(counts), sums=scores)


def report(rows, reference=None):
    result = dict(paths=sum(row["paths"] for row in rows), seconds=sum(row["seconds"] for row in rows),
                  preparation=mean(row["preparation"] for row in rows),
                  meanP99=mean(row["p99Flights"] for row in rows), maximum=max(row["maxFlights"] for row in rows))
    for score in SCORES:
        values = [row["sums"][score] / row["paths"] for row in rows]
        average = mean(values)
        error = stdev(values) / sqrt(len(values))
        measurement = dict(mean=average, se=error, variance=stdev(values)**2)
        if reference is None:
            if not 0 < error < 0.005 * average:
                raise ValueError(f"Reference {score} SE above 0.5%, increase the number of reference paths")
        else:
            baseline = reference[score]
            delta = (average - baseline["mean"]) / hypot(error, baseline["se"])
            if not abs(delta) <= 4:
                raise ValueError(f"{score} differs by {delta} combined SEs, check the sampling densities")
            measurement.update(combinedSEs=delta)
        result[score] = measurement
    return result


def compare(slope, seed):
    rows = {"reference": [trial("reference", slope, seed + i) for i in range(REPLICATES)]}
    reference = report(rows["reference"])
    for i in range(REPLICATES):
        offset = i % len(METHODS)
        for j, method in enumerate(METHODS[offset:] + METHODS[:offset]):
            stream = seed + REPLICATES + i * len(METHODS) + j
            rows.setdefault(method, []).append(trial(method, slope, stream))
    return dict(slope=slope, reference=reference, **{k: report(rows[k], reference) for k in METHODS}, batches=rows)


if __name__ == "__main__":
    print(json.dumps(dict(albedo=ALBEDO, thickness=SLAB.thickness, irradiance=IRRADIANCE,
                          secondsPerTrial=SECONDS, guideShare=GUIDE_SHARE, radii=RADIUS,
                          cases=[compare(0, 2550), compare(0.9, 3550)]), indent=2, allow_nan=False))
