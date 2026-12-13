"""Offline transport for the reference-compute [skin-narrow-spot] fixture."""

import argparse
from bisect import bisect_right
from concurrent.futures import ProcessPoolExecutor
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
OBLIQUE_DIRECTION_X = 1 / sqrt(2)
INCIDENCES = (("normal", 0.0), ("positive", OBLIQUE_DIRECTION_X), ("negative", -OBLIQUE_DIRECTION_X))
# Predeclared absolute convergence targets: metres, normalized imbalance, sr⁻¹.
ODD_MOMENT_LIMITS = (0.0005, 0.005)
# Walk and walk-minus-hybrid odd moments share limits. Both use one raw return.
DIRECTIONAL_LIMITS = ODD_MOMENT_LIMITS * 2 + (0.001,)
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
    """Schlick transmission relative to its normal value with one direction along the normal."""
    return 1 - (1 - ((1 + cosine) / 2) ** 0.5) ** 5


def diffusion_annuli(albedo, distance, source_radius, radial_step, normal_view=False):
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

    if normal_view:
        exitance = 1 / pi
    else:
        exit_nodes = 1024
        cosines = ((index + 0.5) / exit_nodes for index in range(exit_nodes))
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


def sample_aperture(rng):
    # Equal-area triangles fan out from the centre of the regular aperture.
    sector = rng.randrange(APERTURE_SIDES)
    first, second = APERTURE_VERTICES[sector], APERTURE_VERTICES[(sector + 1) % APERTURE_SIDES]
    radial, lateral = sqrt(rng.random()), rng.random()
    return (
        radial * ((1 - lateral) * first[0] + lateral * second[0]),
        radial * ((1 - lateral) * first[1] + lateral * second[1]),
    )


def bulk_coefficients(albedo, distance):
    # Thanks to Per H. Christensen and Brent Burley, "Approximate Reflectance Profiles for
    # Efficient Subsurface Scattering", Pixar memo 15-04 (perpendicular illumination),
    # https://www.seanet.com/~myandper/abstract/memo1504.htm. Use its distance mapping to choose
    # optical coefficients. The walks themselves sample free flights and collisions.
    return distance * (1.85 - albedo + 7 * abs(albedo - 0.8) ** 3), invert_surface_albedo(albedo)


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
        x, y = sample_aperture(rng)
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


def run_directional_batch(seed, photon_count, mean_free_path, alpha, incident_x):
    # Thanks to Shiyu Liang et al., "Efficient Photon Beam Diffusion for Directional
    # Subsurface Scattering", TVCG 31(9), pp. 5348–5363, doi:10.1109/TVCG.2024.3447668.
    # Their in-medium beams motivate retaining the entry direction. This walk uses the
    # slab's index-matched effective interface and samples individual bulk collisions.
    rng = Random(seed)
    draw = rng.random
    incident_z = sqrt(1 - incident_x**2)
    # The normal-view detector sees the same single Schlick factor as the paired capture.
    score_scale = NORMAL_TRANSMISSION * exit_filter(incident_z) / (4 * pi)
    radius_squared = OUTER_RADII_SQUARED[-1]
    energy = moment = half_difference = first_order = 0.0
    higher_moment = higher_difference = 0.0
    for _ in range(photon_count):
        x, y = sample_aperture(rng)
        z = 0.0
        direction_x, direction_y, direction_z = incident_x, 0.0, incident_z
        is_first = True
        while True:
            step = -mean_free_path * log1p(-draw())
            x += step * direction_x
            y += step * direction_y
            z += step * direction_z
            if not 0 < z < SLAB_THICKNESS or max(abs(x), abs(y)) >= SLAB_HALF_EXTENT or draw() >= alpha:
                break
            # Next-event estimate to the front along -z. The exit projects to (x,y),
            # and the probability of reaching it without another event is exp(-z/ℓ).
            score = score_scale * exp(-z / mean_free_path)
            if x * x + y * y < radius_squared:
                energy += score
                moment += x * score
                signed_score = score if x > 0 else -score
                half_difference += signed_score
                if not is_first:
                    higher_moment += x * score
                    higher_difference += signed_score
            if is_first:
                first_order += score
                is_first = False
            direction_z = 2 * draw() - 1
            azimuth = tau * draw()
            horizontal = sqrt(1 - direction_z**2)
            direction_x = horizontal * cos(azimuth)
            direction_y = horizontal * sin(azimuth)

    # The analytic first-order check covers the entire front, including scores
    # outside the disk. Only in-disk scores enter the order comparison.
    return tuple(value / photon_count for value in (
        moment, half_difference, energy, first_order, higher_moment, higher_difference
    ))


def normalize_measurement(numerators, energies):
    # The ratio uses the pooled profile. Linearized residuals retain batch-level uncertainty.
    denominator = mean(energies)
    if denominator <= 0:
        raise ValueError("No scattered return; increase photons per batch")
    ratio = mean(numerators) / denominator
    return tuple(ratio + (numerator - ratio * energy) / denominator for numerator, energy in zip(numerators, energies))


def run_directional_condition(job):
    channel, incidence, photon_count = job
    name, albedo, distance = CHANNELS[channel]
    label, incident_x = INCIDENCES[incidence]
    mean_free_path, alpha = bulk_coefficients(albedo, distance)
    first_seed = 2546 + (channel * len(INCIDENCES) + incidence) * (2 * BATCH_COUNT)
    batches = [
        run_directional_batch(first_seed + batch, photon_count, mean_free_path, alpha, incident_x)
        for batch in range(2 * BATCH_COUNT)
    ]
    cosine = sqrt(1 - incident_x**2)
    decay = (1 + 1 / cosine) / mean_free_path
    # dz density is 1/(ℓ cosθ); the normal detector adds a second exponential in z.
    expected_first = (
        NORMAL_TRANSMISSION * exit_filter(cosine) / (4 * pi) * alpha
        * (1 - exp(-SLAB_THICKNESS * decay)) / (1 + cosine)
    )
    # Thanks to Tianyi Zhang and Eugene d’Eon, "Real-Time Subsurface Scattering
    # via Hybrid ReSTIR-Path-Tracing and Diffusion", SIGGRAPH 2025 Advances,
    # slides 44–46 and 71–78.
    # https://advances.realtimerendering.com/s2025/content/sss-siggraph-2025-advances-published.pdf#page=67
    # Keep the walk's first scatter and give a symmetric higher-order profile
    # the exact remaining disk energy. Its odd moments vanish, so the paired
    # walk-minus-hybrid differences are the higher orders divided by total disk energy.
    moment, half_difference, energy, first, higher_moment, higher_difference = zip(*batches)
    numerators = (moment, half_difference, higher_moment, higher_difference)
    results = tuple(normalize_measurement(values, energy) for values in numerators) + (energy,)
    first_error = stdev(first) / sqrt(len(first))
    if abs(mean(first) - expected_first) > 6 * first_error:
        raise ValueError(f"{name} {label}: first-order estimate {estimate(first)} versus {expected_first}")
    refinements = []

    def summarize_half(half):
        power = mean(energy[half])
        if power <= 0:
            raise ValueError("No scattered return in one replicate; increase photons per batch")
        return tuple(mean(values[half]) / power for values in numerators) + (power,)

    initial = summarize_half(slice(BATCH_COUNT))
    repeat = summarize_half(slice(BATCH_COUNT, None))
    for samples, limit, left, right in zip(results, DIRECTIONAL_LIMITS, initial, repeat):
        error = stdev(samples) / sqrt(len(samples))
        # Compare independent halves and require a tight final uncertainty as well.
        drift = abs(left - right)
        if drift > limit or 3 * error > limit:
            raise ValueError(f"{name} {label}: drift {drift:g}, 3 SE {3 * error:g}, limit {limit:g}; increase photons")
        refinements.append(drift)
    return name, label, results, tuple(refinements)


def print_directional_study(photon_count):
    jobs = [(channel, incidence, photon_count)
            for channel in range(len(CHANNELS)) for incidence in range(len(INCIDENCES))]
    print(f"Oblique study: {2 * BATCH_COUNT} independent batches of {photon_count} photons per channel and angle.",
          flush=True)
    print("RGB incidence   walk centroid m / imbalance, walk minus hybrid centroid m / "
          "imbalance, shared raw sr^-1 (all +/- SE), repeat drift in the same order")
    with ProcessPoolExecutor(max_workers=len(jobs)) as pool:
        results = list(pool.map(run_directional_condition, jobs))
    for name, label, metrics, drift in results:
        print(f"{name}   {label:<8}  " + "   ".join(estimate(metric) for metric in metrics)
              + "   " + ", ".join(f"{change:.6g}" for change in drift))
    print("Deterministic diffusion (centroid and imbalance both zero), normal-view raw sr^-1 and relative error:")
    for channel, (name, albedo, distance) in enumerate(CHANNELS):
        offset = channel * len(INCIDENCES)
        normal, positive, negative = (result[2] for result in results[offset:offset + len(INCIDENCES)])
        for index, limit in enumerate(DIRECTIONAL_LIMITS):
            if index < len(DIRECTIONAL_LIMITS) - 1:
                disagreement = max(abs(mean(normal[index])), abs(mean(positive[index]) + mean(negative[index])))
            else:
                disagreement = abs(mean(positive[index]) - mean(negative[index]))
            if disagreement > limit:
                raise ValueError(f"{name}: normal or mirrored control disagrees for metric {index}")

        inradius = SPOT_RADIUS * cos(pi / APERTURE_SIDES)
        lower = sum(diffusion_annuli(albedo, distance, inradius, 0.00025, normal_view=True))
        upper = sum(diffusion_annuli(albedo, distance, SPOT_RADIUS, 0.00025, normal_view=True))
        for (label, incident_x), (_, _, metrics, _) in zip(INCIDENCES, results[offset:offset + len(INCIDENCES)]):
            fresnel = exit_filter(sqrt(1 - incident_x**2))
            transport = mean(metrics[-1])
            midpoint = (lower + upper) / 2 * fresnel
            print(f"{name} {label:<8} [{lower * fresnel:.8f}, {upper * fresnel:.8f}] "
                  f"error {(midpoint / transport - 1):+.4%}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--photons-per-batch", type=int, default=262144)
    parser.add_argument("--oblique", action="store_true", help="run the directional normal-view comparison")
    args = parser.parse_args()
    if args.photons_per_batch <= 0:
        parser.error("--photons-per-batch must be positive")
    if args.oblique:
        print_directional_study(args.photons_per_batch)
        return
    print(f"{BATCH_COUNT} batches of {args.photons_per_batch} photons per channel. Fractions of incident power, +/- SE.")
    for index, (name, albedo, distance) in enumerate(CHANNELS):
        mean_free_path, alpha = bulk_coefficients(albedo, distance)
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
