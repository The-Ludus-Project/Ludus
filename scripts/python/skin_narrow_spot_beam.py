"""Compare corrected photon beam diffusion with the narrow-spot skin fixture offline."""

import argparse
from concurrent.futures import ProcessPoolExecutor
from math import expm1, pi, sqrt, tau
from typing import NamedTuple

import numpy as np
from scipy.stats import qmc

from skin_narrow_spot_transport import (
    ANNULUS_EDGES,
    APERTURE_SIDES,
    APERTURE_VERTICES,
    CHANNELS,
    INCIDENCES,
    NORMAL_TRANSMISSION,
    OUTER_RADII_SQUARED,
    SLAB_HALF_EXTENT,
    SLAB_THICKNESS,
    SPOT_RADIUS,
    bulk_coefficients,
    exit_filter,
)

THIN_SLAB = 0.005
THICKNESSES = (SLAB_THICKNESS, THIN_SLAB)
APERTURE = np.array(APERTURE_VERTICES)
DISK_RADIUS_SQUARED = OUTER_RADII_SQUARED[-1]
BATCH_COUNT = 12
QUADRATURE_REPEATS = 6
THIN_PHOTON_MULTIPLIER = 4
FIRST_SEED = 2547
IMAGE_PAIRS = (4, 24)
SOBOL_BITS = 30

# Integrals are normalized by the incident power in each channel. Lengths are in metres.
HEMISPHERE_NAMES = tuple(f"{1000 * low:g}-{1000 * high:g} mm" for low, high in zip(ANNULUS_EDGES, ANNULUS_EDGES[1:]))
MEASUREMENT_NAMES = (*HEMISPHERE_NAMES, "disk fraction", "disk sr^-1", "centroid m", "along m", "across m")
# Absolute targets for three standard errors and for independent half-run drift.
# Small annuli are checked in absolute incident power, so near-zero returns remain meaningful.
TRANSPORT_LIMITS = np.array((*(0.001 for _ in HEMISPHERE_NAMES), 0.0015, 0.001, 0.0005, 0.0005, 0.0005))


class Profile(NamedTuple):
    annuli: np.ndarray
    normal_moments: np.ndarray


def sample_polygon(sector_and_edge, squared_radius):
    """Map unit samples to uniform incident power on the regular polygon."""
    sector_coordinate = sector_and_edge * APERTURE_SIDES
    sector = sector_coordinate.astype(int)
    lateral = (sector_coordinate - sector)[:, None]
    edge = (1 - lateral) * APERTURE[sector] + lateral * APERTURE[(sector + 1) % APERTURE_SIDES]
    return (np.sqrt(squared_radius)[:, None] * edge).T


def score_annuli(x, y, weight):
    bins = np.searchsorted(OUTER_RADII_SQUARED, x * x + y * y, side="right")
    return np.bincount(bins, weights=weight, minlength=len(ANNULUS_EDGES))[:-1]


def score_normal_view(x, y, weight):
    in_disk = x * x + y * y < DISK_RADIUS_SQUARED
    x, y, weight = x[in_disk], y[in_disk], weight[in_disk]
    return np.array((weight.sum(), (x * weight).sum(), ((x * x) * weight).sum(),
                     ((y * y) * weight).sum()))


def transport_batch(seed, count, mean_free_path, alpha, incident_x, thickness):
    """Analog flights with separate escape and normal-direction next-event detectors."""
    # Follow the analog and next-event detectors in skin_narrow_spot_transport.py
    # while scoring both in one finite-box walk and batching flights by order.
    rng = np.random.default_rng(seed)
    incident_z = sqrt(1 - incident_x**2)
    x, y = sample_polygon(*rng.random((2, count)))
    z = np.zeros(count)
    direction_x, direction_y, direction_z = incident_x, 0.0, incident_z
    normal_scale = NORMAL_TRANSMISSION * exit_filter(incident_z) / (4 * pi)
    annuli = np.zeros((2, len(HEMISPHERE_NAMES)))
    moments = np.zeros((2, 4))
    collisions = 0
    while z.size:
        step = rng.exponential(mean_free_path, z.size)
        end_z = z + step * direction_z
        if collisions:
            # Convex box: a segment reaching a point inside the front face has
            # not crossed another face first.
            leaves_front = end_z < 0
            front_distance = -z[leaves_front] / direction_z[leaves_front]
            front_x = x[leaves_front] + front_distance * direction_x[leaves_front]
            front_y = y[leaves_front] + front_distance * direction_y[leaves_front]
            in_face = (np.abs(front_x) < SLAB_HALF_EXTENT) & (np.abs(front_y) < SLAB_HALF_EXTENT)
            exit_weight = NORMAL_TRANSMISSION * exit_filter(-direction_z[leaves_front][in_face])
            annuli[min(collisions - 1, 1)] += score_annuli(front_x[in_face], front_y[in_face], exit_weight)

        end_x, end_y = x + step * direction_x, y + step * direction_y
        scatters = ((0 < end_z) & (end_z < thickness) &
                    (np.abs(end_x) < SLAB_HALF_EXTENT) & (np.abs(end_y) < SLAB_HALF_EXTENT) &
                    (rng.random(z.size) < alpha))
        x, y, z = end_x[scatters], end_y[scatters], end_z[scatters]
        moments[min(collisions, 1)] += score_normal_view(x, y, normal_scale * np.exp(-z / mean_free_path))
        collisions += 1
        direction_z = 2 * rng.random(z.size) - 1
        azimuth = tau * rng.random(z.size)
        horizontal = np.sqrt(1 - direction_z**2)
        direction_x, direction_y = horizontal * np.cos(azimuth), horizontal * np.sin(azimuth)

    return Profile(annuli / count, moments / count)


# Thanks to Ralf Habel, Per H. Christensen and Wojciech Jarosz, "Photon Beam
# Diffusion: A Hybrid Monte Carlo Method for Subsurface Scattering", EGSR 2013,
# Eqs. (4)–(6), (12)–(13), §3.3 and the July 2013 errata,
# https://cs.dartmouth.edu/~wjarosz/publications/habel13pbd.html.
# Use matched-index geometry, the fixture's effective interface, and numerical
# integration of the beam and the detector rather than the paper's per-point MIS.
def integrate_single(x, y, depth, mean_free_path, incident_z, cosine, azimuth, beam_mass):
    # Corrected Eq. (13): one un-reduced beam source. In outgoing solid angle
    # coordinates cos(theta)/distance^2 is the area-to-solid-angle Jacobian.
    flight = depth / cosine
    lateral = flight * np.sqrt(1 - cosine**2)
    x_exit, y_exit = x + lateral * np.cos(azimuth), y + lateral * np.sin(azimuth)
    hemispherical = beam_mass * NORMAL_TRANSMISSION * 0.5 * np.exp(-flight / mean_free_path) * exit_filter(cosine)
    normal = (beam_mass * NORMAL_TRANSMISSION * exit_filter(incident_z) / (4 * pi)
              * np.exp(-depth / mean_free_path))
    return Profile(score_annuli(x_exit, y_exit, hemispherical), score_normal_view(x, y, normal))


def monopole_exitance(radius_squared, depth, diffusion, transport_rate):
    distance = np.sqrt(radius_squared + depth**2)
    scaled_distance = transport_rate * distance
    # C_phi = 1/4 and C_E = 1/2 for the matched-index boundary.
    fluence = 0.25 / (diffusion * distance)
    flux = 0.5 * depth * (1 + scaled_distance) / distance**3
    return np.exp(-scaled_distance) * (fluence + flux)


def integrate_multiple(x, y, beam_distance, depth, mean_free_path, alpha, thickness,
                       incident_z, radial_sample, azimuth, beam_mass, image_pairs):
    # g=0 gives sigma_t' = sigma_t and alpha' = alpha. Use the Grosjean
    # coefficient of the companion report, Eq. (16).
    absorption = (1 - alpha) / mean_free_path
    diffusion = mean_free_path * (1 + 2 * (1 - alpha)) / 3
    transport_rate = sqrt(absorption / diffusion)
    extrapolation = 2 * diffusion

    # Half the samples follow the real source's fluence and half follow its
    # unattenuated normal flux. Both proposals are densities in radial distance.
    use_fluence = radial_sample < 0.5
    real_distance = np.empty_like(depth)
    real_distance[use_fluence] = depth[use_fluence] - np.log1p(-2 * radial_sample[use_fluence]) / transport_rate
    use_flux = ~use_fluence
    real_distance[use_flux] = depth[use_flux] / (2 * radial_sample[use_flux] - 1)
    radius_squared = (real_distance - depth) * (real_distance + depth)
    radius = np.sqrt(radius_squared)
    x_exit, y_exit = x + radius * np.cos(azimuth), y + radius * np.sin(azimuth)
    in_disk = x_exit * x_exit + y_exit * y_exit < DISK_RADIUS_SQUARED
    x_exit, y_exit = x_exit[in_disk], y_exit[in_disk]
    radius_squared, real_distance = radius_squared[in_disk], real_distance[in_disk]
    beam_distance, depth = beam_distance[in_disk], depth[in_disk]

    # The aperture and beam weight are uniform in the integration samples.
    # The common r cancels between the radial proposal and 2*pi*r dr.
    fluence_pdf_over_radius = transport_rate * np.exp(-transport_rate * (real_distance - depth)) / real_distance
    flux_pdf_over_radius = depth / real_distance**3
    radial_weight = 2 * tau / (fluence_pdf_over_radius + flux_pdf_over_radius)

    # Both extrapolated planes have zero fluence. Repeat the dipole with period
    # twice their separation and give each reflected image the opposite sign.
    period = 2 * (thickness + 2 * extrapolation)
    response = np.zeros_like(depth)
    for image in range(-image_pairs, image_pairs + 1):
        response += (
            monopole_exitance(radius_squared, depth + image * period, diffusion, transport_rate)
            - monopole_exitance(radius_squared, -depth - 2 * extrapolation + image * period, diffusion, transport_rate)
        )

    correction = -np.expm1(-2 * (real_distance + beam_distance) / mean_free_path)
    # The other alpha comes from the improved Green's function, Eq. (5)–(6).
    exitance = response * (alpha / (4 * pi)) * radial_weight * beam_mass * correction * NORMAL_TRANSMISSION
    hemispherical = exitance * DIFFUSE_HEMISPHERE_FILTER
    normal = exitance * exit_filter(incident_z) / pi
    return Profile(score_annuli(x_exit, y_exit, hemispherical), score_normal_view(x_exit, y_exit, normal))


# Hemispherical mean of the effective Schlick factor under a Lambertian lobe.
EXIT_COSINES = (np.arange(1024) + 0.5) / 1024
DIFFUSE_HEMISPHERE_FILTER = float(np.mean(2 * EXIT_COSINES * exit_filter(EXIT_COSINES)))


def integrate_diffusion(x, y, albedo, distance, incident_z, radial_sample, azimuth):
    # Sample the existing radial kernel conditional on its 20d support.
    scales = np.array((distance, 3 * distance))
    included = -np.expm1(-20 * distance / scales)
    component = np.array((0.25, 0.75)) * included
    cutoff = component[0] / sum(component)
    is_short = radial_sample < cutoff
    cdf = np.where(is_short, radial_sample / cutoff, (radial_sample - cutoff) / (1 - cutoff))
    radius = np.where(is_short, scales[0], scales[1]) * -np.log1p(-cdf * np.where(is_short, included[0], included[1]))
    x_exit, y_exit = x + radius * np.cos(azimuth), y + radius * np.sin(azimuth)
    weight = np.full_like(x_exit, albedo * NORMAL_TRANSMISSION)
    return Profile(score_annuli(x_exit, y_exit, weight * DIFFUSE_HEMISPHERE_FILTER),
                   score_normal_view(x_exit, y_exit, weight * exit_filter(incident_z) / pi))


def quadrature(seed, power, mean_free_path, alpha, albedo, distance, incident_x, thickness, image_pairs):
    engine = qmc.Sobol(d=5, bits=SOBOL_BITS, rng=seed)
    # Center the fixed-point samples in their cells to avoid zero depth or cosine.
    sector, squared_radius, beam_sample, radial_sample, azimuth = (
        engine.random_base2(power) + 0.5 / 2**SOBOL_BITS
    ).T
    azimuth *= tau
    x, y = sample_polygon(sector, squared_radius)
    incident_z = sqrt(1 - incident_x**2)
    included_beam = -expm1(-thickness / (mean_free_path * incident_z))
    beam_distance = -mean_free_path * np.log1p(-beam_sample * included_beam)
    depth = beam_distance * incident_z
    beam_mass = alpha * included_beam
    projections = (
        integrate_single(x + beam_distance * incident_x, y, depth, mean_free_path, incident_z,
                         radial_sample, azimuth, beam_mass),
        integrate_multiple(x + beam_distance * incident_x, y, beam_distance, depth, mean_free_path, alpha,
                           thickness, incident_z, radial_sample, azimuth, beam_mass, image_pairs),
        integrate_diffusion(x, y, albedo, distance, incident_z, radial_sample, azimuth),
    )
    return Profile(*(np.stack(values) / (2**power) for values in zip(*projections)))


def measure(profile):
    annuli, (energy, first_x, second_x, second_y) = profile
    if energy <= 0:
        raise ValueError("No reflected radiance in the measurement disk")
    centroid = first_x / energy
    along = sqrt(max(0, second_x / energy - centroid**2))
    across = sqrt(max(0, second_y / energy))
    return np.array((*annuli, annuli.sum(), energy, centroid, along, across))


def estimate(profiles):
    """Measure pooled raw integrals, with leave-one-batch-out standard errors."""
    annuli, moments = (np.stack(values) for values in zip(*profiles))
    total = Profile(annuli.sum(axis=0), moments.sum(axis=0))
    count = len(profiles)
    pooled = measure(Profile(total.annuli / count, total.normal_moments / count))
    replicas = np.array([measure(Profile((total.annuli - row) / (count - 1), (total.normal_moments - raw) / (count - 1)))
                         for row, raw in zip(annuli, moments)])
    error = replicas.std(axis=0) * sqrt(count - 1)
    return pooled, error


def select_order(profiles, order):
    if order == "total":
        return [Profile(profile.annuli[:2].sum(axis=0), profile.normal_moments[:2].sum(axis=0)) for profile in profiles]
    return [Profile(profile.annuli[order], profile.normal_moments[order]) for profile in profiles]


def measure_terms(profiles, orders):
    return np.array([estimate(select_order(profiles, order)) for order in orders])


def require_limits(label, error, limits):
    relative_to_limit = np.abs(error) / limits
    worst = np.unravel_index(np.argmax(relative_to_limit), relative_to_limit.shape)
    if not np.isfinite(relative_to_limit).all() or relative_to_limit[worst] > 1:
        metric = worst[-1]
        raise ValueError(f"{label}, {MEASUREMENT_NAMES[metric]}: {error[worst]:.6g} exceeds {limits[metric]:.6g}")


def compare_condition(job):
    channel, incidence, slab, photon_count, quadrature_power = job
    name, albedo, distance = CHANNELS[channel]
    incidence_name, incident_x = INCIDENCES[incidence]
    incident_z = sqrt(1 - incident_x**2)
    thickness = THICKNESSES[slab]
    label = f"{thickness:g} m {name} {incidence_name}"
    mean_free_path, alpha = bulk_coefficients(albedo, distance)
    seed = FIRST_SEED + (channel * len(INCIDENCES) + incidence + slab * len(CHANNELS) * len(INCIDENCES)) * BATCH_COUNT
    control = [transport_batch(seed + batch, photon_count, mean_free_path, alpha, incident_x, thickness)
               for batch in range(BATCH_COUNT)]
    coarse = [quadrature(seed + trial, quadrature_power - 1, mean_free_path, alpha, albedo,
                         distance, incident_x, thickness, IMAGE_PAIRS[slab])
              for trial in range(QUADRATURE_REPEATS)]
    fine = [quadrature(seed + trial, quadrature_power, mean_free_path, alpha, albedo,
                       distance, incident_x, thickness, 2 * IMAGE_PAIRS[slab])
            for trial in range(QUADRATURE_REPEATS)]

    orders = (0, 1, "total")
    walk = measure_terms(control, orders)
    beam = measure_terms(fine, (*orders, 2))
    size = BATCH_COUNT // 2
    drift = measure_terms(control[:size], orders)[:, 0, :] - measure_terms(control[size:], orders)[:, 0, :]
    refinement = beam[:, 0, :] - measure_terms(coarse, (*orders, 2))[:, 0, :]
    require_limits(f"{label} walk half-run drift", drift, TRANSPORT_LIMITS)
    require_limits(f"{label} walk 3 SE", 3 * walk[:, 1, :], TRANSPORT_LIMITS)
    require_limits(f"{label} beam/diffusion refinement", refinement, TRANSPORT_LIMITS)
    require_limits(f"{label} beam/diffusion 3 SE", 3 * beam[:, 1, :], TRANSPORT_LIMITS)

    # The unobstructed normal detector integrates the first-order exponential
    # analytically. The disk can omit only beam projections past 500 mm.
    max_beam_depth = thickness if incident_x == 0 else min(
        thickness, (ANNULUS_EDGES[-1] - SPOT_RADIUS) * incident_z / abs(incident_x))
    expected = (-expm1(-max_beam_depth * (1 + 1 / incident_z) / mean_free_path)
                * alpha * NORMAL_TRANSMISSION * exit_filter(incident_z) / (4 * pi * (1 + incident_z)))
    detector = len(HEMISPHERE_NAMES) + 1
    for method, values in (("walk", walk), ("beam", beam)):
        observed, error = values[0, :, detector]
        if abs(observed - expected) > 6 * error + 1e-7:
            raise ValueError(f"{label} {method} first-order detector: {observed:g} versus analytic {expected:g}")

    # Eq. (13) is exact for these isotropic, index-matched single-scatter paths.
    difference = abs(walk[0, 0, :detector] - beam[0, 0, :detector])
    errors = np.hypot(walk[0, 1, :detector], beam[0, 1, :detector])
    if np.any(difference > 6 * errors + 1e-5):
        raise ValueError(f"{label}: corrected single-scattering annuli disagree with the photon walk")

    checks = np.array([np.abs(drift).max(axis=0), 3 * walk[:, 1, :].max(axis=0),
                       np.abs(refinement).max(axis=0), 3 * beam[:, 1, :].max(axis=0)])
    return label, walk, beam, checks


def print_condition(result):
    label, walk, beam, _ = result
    print(f"\n{label}: walk 1 / 2+ / total, PBD 1 / 2+ / total, normalized diffusion")
    rows = np.concatenate((walk, beam))
    for index, name in enumerate(MEASUREMENT_NAMES):
        if name.endswith(" mm") or name == "disk fraction":
            scale, unit = 100, "%"
        elif name.endswith(" m"):
            name, scale, unit = name[:-2], 1000, "mm"
        else:
            scale, unit = 1, "sr^-1"
        print(f"{name:>13} ({unit:<5}) " + " ".join(f"{value*scale:.5f} +/- {error*scale:.5f}"
                                                   for value, error in rows[:, :, index]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--photons-per-batch", type=int, default=262144)
    parser.add_argument("--quadrature-power", type=int, default=18, help="log2 of Sobol points per replicate")
    parser.add_argument("--workers", type=int, default=4)
    args = parser.parse_args()
    if args.photons_per_batch <= 0 or not 2 <= args.quadrature_power <= 24 or args.workers <= 0:
        parser.error("use positive photon and worker counts and a quadrature power between 2 and 24")
    jobs = [(channel, incidence, slab, args.photons_per_batch * (THIN_PHOTON_MULTIPLIER if slab else 1),
             args.quadrature_power)
            for slab in range(len(THICKNESSES)) for channel in range(len(CHANNELS))
            for incidence in range(len(INCIDENCES))]
    print(f"{BATCH_COUNT} batches of {args.photons_per_batch} photons for the 1 m slab and "
          f"{args.photons_per_batch * THIN_PHOTON_MULTIPLIER} for the 5 mm slab, with {QUADRATURE_REPEATS} x "
          f"{2**args.quadrature_power} Sobol points per condition. Errors are one standard error.", flush=True)
    with ProcessPoolExecutor(max_workers=args.workers) as pool:
        results = list(pool.map(compare_condition, jobs))

    # The normal centroid vanishes and the two tilted profiles mirror each other.
    signs = np.ones(len(MEASUREMENT_NAMES))
    signs[MEASUREMENT_NAMES.index("centroid m")] = -1
    for offset in range(0, len(results), len(INCIDENCES)):
        (normal_label, normal_walk, normal_beam, _), (_, positive_walk, positive_beam, _), (
            _, negative_walk, negative_beam, _
        ) = results[offset:offset + len(INCIDENCES)]
        for method, normal, positive, negative in (("walk", normal_walk, positive_walk, negative_walk),
                                                   ("beam", normal_beam, positive_beam, negative_beam)):
            require_limits(f"{normal_label} {method} angle symmetry",
                           positive[:, 0] - signs * negative[:, 0], TRANSPORT_LIMITS)
            require_limits(f"{normal_label} {method} normal symmetry",
                           normal[:, 0] * (signs < 0), TRANSPORT_LIMITS)

    for result in results:
        print_condition(result)
    print("\nMaximum absolute convergence differences (annuli/energy in fractions, lengths in m):")
    for name, row in zip(("walk drift", "walk 3 SE", "beam refinement", "beam 3 SE"),
                         np.max([result[3] for result in results], axis=0)):
        print(f"{name:>15}: " + ", ".join(f"{metric}={value:.6g}" for metric, value in zip(MEASUREMENT_NAMES, row)))


if __name__ == "__main__":
    main()
