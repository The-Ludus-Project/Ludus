"""Offline transport for the reference-compute [skin-narrow-spot] fixture."""

import argparse
from bisect import bisect_right
from math import acos, cos, exp, log1p, pi, sin, sqrt, tan, tau
from random import Random
from statistics import mean, stdev

# Match the normally illuminated slab in reference_compute_tests.cpp, in world metres.
SPOT_RADIUS = 0.01
APERTURE_SIDES = 64
SLAB_HALF_EXTENT = 3.0
SLAB_THICKNESS = 1.0
ANNULUS_EDGES = (0.0, 0.01, 0.025, 0.05, 0.1, 0.2, 0.35, 0.5)
OUTER_RADII_SQUARED = tuple(radius**2 for radius in ANNULUS_EDGES[1:])
CHANNELS = (("R", 0.8, 0.04), ("G", 0.6, 0.02), ("B", 0.4, 0.01))
NORMAL_TRANSMISSION = 0.96
BATCH_COUNT = 6
FIRST_SEED = 2542
APERTURE_VERTICES = tuple(
    (SPOT_RADIUS * cos(tau * side / APERTURE_SIDES), SPOT_RADIUS * sin(tau * side / APERTURE_SIDES))
    for side in range(APERTURE_SIDES)
)


def invert_surface_albedo(albedo):
    # Thanks to Kiyoshi Kawabata, "15-Digit Accuracy Calculations of Chandrasekhar's H-function
    # for Isotropic Scattering by Means of the Double Exponential Formula", §2, Eqs. 2–3,
    # https://arxiv.org/abs/1611.10197. At normal incidence its second integrand factor is 1.
    # Integrate with a midpoint rule and invert R(1) = 1 - sqrt(1 - alpha) * H(alpha, 1).
    node_count = 4096
    angles = ((index + 0.5) * (pi / 2) / node_count for index in range(node_count))
    terms = tuple(angle / tan(angle) for angle in angles)
    low, high = 0.0, 1.0
    for _ in range(40):
        alpha = (low + high) / 2
        h = exp(-sum(log1p(-alpha * term) for term in terms) / (2 * node_count))
        reflectance = 1 - sqrt(1 - alpha) * h
        if reflectance < albedo:
            low = alpha
        else:
            high = alpha
    return (low + high) / 2


def exit_filter(cosine):
    """Schlick transmission relative to its normal value, with normal incidence."""
    return 1 - (1 - sqrt((1 + cosine) / 2)) ** 5


def diffusion_annuli(albedo, distance, source_radius, radial_step):
    """Integrate the declared diffusion kernel for a circular source."""
    captured = 1 - 0.25 * exp(-20) - 0.75 * exp(-20 / 3)
    support = 20 * distance
    azimuth_nodes = 256
    angles = tuple((index + 0.5) * pi / azimuth_nodes for index in range(azimuth_nodes))
    nodes = tuple((cos(angle), sin(angle)) for angle in angles)

    def lit_fraction(radius):
        lower = abs(radius - source_radius)
        upper = min(radius + source_radius, support)
        overlap = 0.0
        if radius < source_radius:
            full = min(lower, support) / distance
            overlap = 1 - 0.25 * exp(-full) - 0.75 * exp(-full / 3)
        if upper > lower:
            # At each displacement from the probe, integrate the arc covered by the source.
            # Cosine substitution in displacement smooths the endpoints of the covered arc.
            middle = (lower + upper) / 2
            half_width = (upper - lower) / 2
            for cosine, sine in nodes:
                displacement = middle + half_width * cosine
                arc_cosine = (radius**2 + displacement**2 - source_radius**2) / (2 * radius * displacement)
                lit_arc_fraction = acos(max(-1.0, min(1.0, arc_cosine))) / pi
                scaled = displacement / distance
                density = (exp(-scaled) + exp(-scaled / 3)) / (4 * distance)
                overlap += lit_arc_fraction * density * half_width * sine * pi / azimuth_nodes
        return overlap / captured

    exit_nodes = 1024
    cosines = tuple((index + 0.5) / exit_nodes for index in range(exit_nodes))
    exitance = sum(2 * cosine * exit_filter(cosine) for cosine in cosines) / exit_nodes
    incident_area = APERTURE_SIDES * sin(tau / APERTURE_SIDES) * SPOT_RADIUS**2 / 2
    scale = albedo * NORMAL_TRANSMISSION * exitance / incident_area

    annuli = []
    for lower, upper in zip(ANNULUS_EDGES, ANNULUS_EDGES[1:]):
        nodes_per_annulus = round((upper - lower) / radial_step)
        radii = (lower + (index + 0.5) * radial_step for index in range(nodes_per_annulus))
        annuli.append(scale * sum(tau * radius * radial_step * lit_fraction(radius) for radius in radii))
    return annuli


def print_diffusion_bounds():
    # The inscribed and circumscribed disks bound the regular polygon's illumination
    # pointwise. Both use the polygon's incident power for normalization.
    inradius = SPOT_RADIUS * cos(pi / APERTURE_SIDES)
    print("Deterministic diffusion annuli, inscribed/circumscribed source and 0.25 mm radial spacing.")
    for name, albedo, distance in CHANNELS:
        lower = diffusion_annuli(albedo, distance, inradius, 0.00025)
        upper = diffusion_annuli(albedo, distance, SPOT_RADIUS, 0.00025)
        coarse = diffusion_annuli(albedo, distance, SPOT_RADIUS, 0.001)
        print(f"Diffusion {name}:")
        print("    Radius mm         Lower bound   Upper bound")
        for inner, outer, low, high in zip(ANNULUS_EDGES, ANNULUS_EDGES[1:], lower, upper):
            print(f"{inner * 1000:5g}-{outer * 1000:<5g}     {low:.8f}    {high:.8f}")
        print(f"   Disk 0-500        {sum(lower):.8f}    {sum(upper):.8f}")
        print(f"Max radial refinement difference: {max(abs(fine - rough) for fine, rough in zip(upper, coarse)):.8f}")


def run_batch(seed, photon_count, mean_free_path, single_scatter_albedo):
    # Thanks to Matt Pharr and Pat Hanrahan, "Monte Carlo Evaluation of Non-Linear
    # Scattering Equations for Subsurface Reflection", SIGGRAPH 2000, §§3–4,
    # https://www.graphics.stanford.edu/papers/scatteringeqns/. Their separation by
    # scattering order motivates scoring an analog walk by its number of collisions.
    rng = Random(seed)
    draw = rng.random
    single = [0.0] * len(ANNULUS_EDGES)  # final bin is outside the capture
    higher = single.copy()
    escaped_other_faces = 0
    for _ in range(photon_count):
        # Equal-area triangles fan out from the centre of the regular aperture.
        sector = rng.randrange(APERTURE_SIDES)
        first, second = APERTURE_VERTICES[sector], APERTURE_VERTICES[(sector + 1) % APERTURE_SIDES]
        radial, lateral = sqrt(draw()), draw()
        x = radial * ((1 - lateral) * first[0] + lateral * second[0])
        y = radial * ((1 - lateral) * first[1] + lateral * second[1])
        z = 0.0
        direction_x, direction_y, direction_z = 0.0, 0.0, 1.0
        order = 0
        while True:
            step = -mean_free_path * log1p(-draw())
            end_z = z + step * direction_z
            if end_z < 0:
                distance_to_front = -z / direction_z
                exit_x = x + distance_to_front * direction_x
                exit_y = y + distance_to_front * direction_y
                if max(abs(exit_x), abs(exit_y)) < SLAB_HALF_EXTENT:
                    annulus = bisect_right(OUTER_RADII_SQUARED, exit_x**2 + exit_y**2)
                    energies = single if order == 1 else higher
                    energies[annulus] += NORMAL_TRANSMISSION * exit_filter(-direction_z)
                else:
                    escaped_other_faces += 1
                break

            x += step * direction_x
            y += step * direction_y
            z = end_z
            if z > SLAB_THICKNESS or max(abs(x), abs(y)) > SLAB_HALF_EXTENT:
                escaped_other_faces += 1
                break
            if draw() >= single_scatter_albedo:
                break

            order += 1
            direction_z = 2 * draw() - 1
            azimuth = tau * draw()
            horizontal = sqrt(1 - direction_z**2)
            direction_x, direction_y = horizontal * cos(azimuth), horizontal * sin(azimuth)

    return [energy / photon_count for energy in single], [energy / photon_count for energy in higher], (
        escaped_other_faces / photon_count
    )


def estimate(samples):
    return f"{mean(samples):.8f} +/- {stdev(samples) / sqrt(len(samples)):.8f}"


def print_energy(label, batches, bins):
    single = [sum(batch[0][index] for index in bins) for batch in batches]
    higher = [sum(batch[1][index] for index in bins) for batch in batches]
    total = [first + rest for first, rest in zip(single, higher)]
    print(f"{label:>13}  {estimate(single)}  {estimate(higher)}  {estimate(total)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--photons-per-batch", type=int, default=262144)
    args = parser.parse_args()
    if args.photons_per_batch <= 0:
        parser.error("--photons-per-batch must be positive")
    print(f"{BATCH_COUNT} batches of {args.photons_per_batch} photons per channel. Fractions of incident power, +/- SE.")
    for index, (name, albedo, distance) in enumerate(CHANNELS):
        # Thanks to Per H. Christensen and Brent Burley, "Approximate Reflectance Profiles for
        # Efficient Subsurface Scattering", Pixar memo 15-04 (perpendicular illumination),
        # https://www.seanet.com/~myandper/abstract/memo1504.htm. Use its distance mapping to choose
        # optical coefficients. The walks themselves sample free flights and collisions.
        mean_free_path = distance * (1.85 - albedo + 7 * abs(albedo - 0.8) ** 3)
        alpha = invert_surface_albedo(albedo)
        print(f"{name}: mfp {mean_free_path:.6f} m, sigma_a {(1 - alpha) / mean_free_path:.8f} /m, "
              f"sigma_s {alpha / mean_free_path:.8f} /m", flush=True)
        batches = [
            run_batch(FIRST_SEED + index * BATCH_COUNT + batch, args.photons_per_batch, mean_free_path, alpha)
            for batch in range(BATCH_COUNT)
        ]
        print("    Radius mm        Single scattering          Higher scattering           Total")
        for annulus, (inner, outer) in enumerate(zip(ANNULUS_EDGES, ANNULUS_EDGES[1:])):
            print_energy(f"{inner * 1000:g}-{outer * 1000:g}", batches, range(annulus, annulus + 1))
        end = len(ANNULUS_EDGES) - 1
        print_energy("Near (0-25)", batches, range(2))
        print_energy("Far (25-500)", batches, range(2, end))
        print_energy("Disk (0-500)", batches, range(end))
        print_energy("Beyond 500", batches, range(end, end + 1))
        print_energy("Entire front", batches, range(end + 1))
        print(f"Other-face escape probability: {estimate([batch[2] for batch in batches])}", flush=True)
    print_diffusion_bounds()


if __name__ == "__main__":
    main()
