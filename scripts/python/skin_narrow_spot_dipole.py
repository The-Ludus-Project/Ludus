"""Evaluate Jensen's single scattering and dipole on Ludus's narrow-spot fixture."""

from math import cos, exp, expm1, hypot, pi, sin, sqrt

from skin_narrow_spot_transport import (
    ANNULUS_EDGES,
    APERTURE_SIDES,
    CHANNELS,
    NORMAL_TRANSMISSION,
    SPOT_RADIUS,
    bulk_coefficients,
    exit_filter,
)

# Thanks to Henrik Wann Jensen, Stephen R. Marschner, Marc Levoy and Pat Hanrahan,
# "A Practical Model for Subsurface Light Transport", SIGGRAPH 2001, §§2.1–2.4,
# https://graphics.stanford.edu/papers/bssrdf/. Use their separated scattering
# terms with the fixture's index-matched geometry and effective transmission.


def midpoints(count):
    return ((index + 0.5) / count for index in range(count))


def aperture_radii(edge_nodes, radial_nodes):
    """Equal-weight samples of the radius of a uniform point in the polygon."""
    half_sector = pi / APERTURE_SIDES
    inradius = SPOT_RADIUS * cos(half_sector)
    half_edge = SPOT_RADIUS * sin(half_sector)
    # Uniform edge position and squared radial fraction sample an equal-area
    # triangle fan. Only half of one triangle is needed by radial symmetry.
    return tuple(
        hypot(inradius, lateral * half_edge) * sqrt(fraction)
        for lateral in midpoints(edge_nodes)
        for fraction in midpoints(radial_nodes)
    )


def jensen_annuli(mean_free_path, alpha, resolution):
    edge_nodes, radial_nodes, azimuth_nodes, exit_nodes = resolution
    source_radii = aperture_radii(edge_nodes, radial_nodes)
    azimuth_cosines = tuple(cos(pi * fraction) for fraction in midpoints(azimuth_nodes))
    # Equation 6 with normal incidence and g = 0. For each exit cosine mu,
    # the depth integral has rate (1 + 1/mu) / ℓ. Converting depth to lateral
    # displacement gives the rates below. The exitance integral weights
    # Equation 6's radiance by mu, the projected surface area factor.
    single_exit = tuple(
        (sqrt((1 + mu) / (1 - mu)) / mean_free_path,
         alpha * NORMAL_TRANSMISSION * exit_filter(mu) * mu / (2 * (1 + mu) * exit_nodes))
        for mu in midpoints(exit_nodes)
    )

    # The index-matched bulk has diffuse Fresnel reflectance zero (A = 1).
    # Integrate the normal gradient of the dipole fluence over a disk. Each
    # source at depth z contributes [exp(-σtr z) - z exp(-σtr d) / d].
    effective_extinction = sqrt(3 * (1 - alpha)) / mean_free_path
    real_depth = mean_free_path
    virtual_depth = real_depth + 4 * mean_free_path / 3
    dipole_sources = tuple((depth, exp(-effective_extinction * depth)) for depth in (real_depth, virtual_depth))
    diffuse_exit = sum(2 * mu * exit_filter(mu) for mu in midpoints(exit_nodes)) / exit_nodes
    dipole_scale = alpha * NORMAL_TRANSMISSION * diffuse_exit / 2

    cumulative = [(0.0, 0.0)]
    sample_count = len(source_radii) * azimuth_nodes
    for radius in ANNULUS_EDGES[1:]:
        single = dipole = 0.0
        for source_radius in source_radii:
            for cosine in azimuth_cosines:
                # Every nonempty disk contains the whole source polygon. The
                # integral along each azimuth stops at its positive disk crossing.
                offset = source_radius * cosine
                limit = sqrt(radius**2 - source_radius**2 + offset**2) - offset
                single += sum(-weight * expm1(-rate * limit) for rate, weight in single_exit)
                for depth, source_decay in dipole_sources:
                    distance = hypot(limit, depth)
                    dipole += source_decay - depth * exp(-effective_extinction * distance) / distance
        cumulative.append((single / sample_count, dipole * dipole_scale / sample_count))

    return tuple(
        (upper_single - lower_single, upper_dipole - lower_dipole)
        for (lower_single, lower_dipole), (upper_single, upper_dipole) in zip(cumulative, cumulative[1:])
    )


def print_annulus(label, annuli):
    single, dipole = map(sum, zip(*annuli))
    print(f"{label:>14}  {single:.8f}  {dipole:.8f}  {single + dipole:.8f}")


def main():
    print("Jensen single scattering and multiple-scattering dipole. Fractions of incident power.")
    for name, albedo, distance in CHANNELS:
        mean_free_path, alpha = bulk_coefficients(albedo, distance)
        resolution = (4, 16, 32, 32)
        coarse = jensen_annuli(mean_free_path, alpha, resolution)
        fine = jensen_annuli(mean_free_path, alpha, tuple(2 * count for count in resolution))
        max_change = max(
            abs(refined - initial)
            for fine_annulus, coarse_annulus in zip(fine, coarse)
            for refined, initial in zip(fine_annulus, coarse_annulus)
        )
        print(f"{name}: radius mm       Single      Dipole         Sum")
        for lower, upper, annulus in zip(ANNULUS_EDGES, ANNULUS_EDGES[1:], fine):
            print_annulus(f"{lower * 1000:g}-{upper * 1000:g}", (annulus,))
        print_annulus("Near (0-25)", fine[:2])
        print_annulus("Far (25-500)", fine[2:])
        print_annulus("Disk (0-500)", fine)
        print(f"Max per-term annulus change under quadrature refinement: {max_change:.8f}", flush=True)


if __name__ == "__main__":
    main()
