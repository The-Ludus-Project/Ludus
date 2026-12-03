#!/usr/bin/env python3
"""Test a flux-matched polygonal substitute for the bounded analytic panel.

Thanks to Christian Luksch, Lukas Prost and Michael Wimmer, Real-time
Approximation of Photometric Polygonal Lights (I3D '20, doi:10.1145/3384537),
for the triangle-based lighting comparison and separate diffuse/specular
tests. This CPU control fits one angular Gaussian to each triangle and uses
its centroid as the quadrature node.
"""
import argparse
import json
from pathlib import Path

import numpy as np

from benchmark import HALF_EXTENT, Panel
from emission_comparison import SLOPE_LIMIT, TILE_WIDTH, grid_points, integrate_receiver
from qualify_room import DISTANCES, NORMAL, STRATA, blocker_visibility, evaluate_profile, fingerprint, paired_report

ROUGHNESS = .38
F0 = .04
VIEW = np.array([.12, 1., -.17])
VIEW /= np.linalg.norm(VIEW)
AREA_PER_TRIANGLE = TILE_WIDTH**2 / 2
TRIANGLES = np.array([[[0., 0.], [1., 0.], [1., 1.]],
                      [[0., 0.], [1., 1.], [0., 1.]]]) * TILE_WIDTH


class Substitute:
    def __init__(self, panel):
        vertices = (panel.lower[:, None, None, :] + TRIANGLES).reshape(-1, 3, 2)
        self.centres = vertices.mean(axis=1)
        offset = vertices - self.centres[:, None]
        # Uniform triangle covariance comes from its barycentric second moments.
        covariance = np.einsum('nvi,nvj->nij', offset, offset) / 12
        angular = np.repeat(panel.cholesky, 2, axis=0)
        spread = panel.matrix
        self.cholesky = np.linalg.cholesky(angular @ angular.transpose(0, 2, 1)
                                          + spread @ covariance @ spread.T)
        self.slope_centres = self.centres @ spread.T + np.repeat(panel.offset, 2, axis=0)
        self.amplitude = 6 * np.repeat(panel.tables['strength'][:, None] * panel.tables['tint'], 2, axis=0)
        self.scale = np.ones(3)

    def exponential(self, slopes, triangle):
        delta = slopes - self.slope_centres[triangle]
        standard = np.linalg.solve(self.cholesky[triangle], delta[..., None])[..., 0]
        denominator = 2 * np.pi * np.linalg.det(self.cholesky[triangle])
        return np.exp(-.5 * np.sum(standard**2, axis=-1)) / denominator

    def radiance(self, slopes, triangle):
        return self.exponential(slopes, triangle)[:, None] * self.amplitude[triangle] * self.scale

    def angular_profile(self, slopes):
        return sum(self.radiance(slopes, triangle) * AREA_PER_TRIANGLE for triangle in range(len(self.centres)))


def slopes_and_weights(order):
    scalar, weights = np.polynomial.legendre.leggauss(order)
    x, z = np.meshgrid(scalar * SLOPE_LIMIT, scalar * SLOPE_LIMIT)
    slopes = np.column_stack((x.ravel(), z.ravel()))
    cosine_jacobian = (1 + np.sum(slopes**2, axis=1))**-2
    return slopes, (np.outer(weights, weights) * SLOPE_LIMIT**2).ravel() * cosine_jacobian


def analytic_flux(panel, area_order, slope_order):
    slopes, weights = slopes_and_weights(slope_order)
    nodes, position_weights = np.polynomial.legendre.leggauss(area_order)
    x, z = np.meshgrid((nodes + 1) * TILE_WIDTH / 2, (nodes + 1) * TILE_WIDTH / 2)
    offsets = np.column_stack((x.ravel(), z.ravel()))
    area_weights = (np.outer(position_weights, position_weights) * (TILE_WIDTH / 2)**2).ravel()
    flux = np.zeros(3)
    for corner in panel.lower:
        for offset, area_weight in zip(offsets, area_weights):
            radiance = panel.emission(np.broadcast_to(corner + offset, slopes.shape), slopes)
            flux += area_weight * (weights @ radiance)
    return flux * HALF_EXTENT**2


def analytic_angular_profile(panel, directions, count):
    areas = grid_points((count, count, 1, 1))[:, :2] * TILE_WIDTH
    return np.array([sum(panel.emission(areas + tile, np.broadcast_to(slope, areas.shape)).mean(axis=0)
                         * TILE_WIDTH**2 for tile in panel.lower) for slope in directions])


def specular(directions, exact=True):
    cosine_in = np.maximum(directions @ NORMAL, 0)
    cosine_out = float(VIEW @ NORMAL)
    half = directions + VIEW
    half /= np.linalg.norm(half, axis=1)[:, None]
    alpha_squared = ROUGHNESS**4
    cosine_half = half @ NORMAL
    distribution = alpha_squared / (np.pi * (cosine_half**2 * (alpha_squared - 1) + 1)**2)

    def visibility(cosine):
        return 2 * cosine / (cosine + np.sqrt(alpha_squared + (1 - alpha_squared) * cosine**2))

    fresnel = F0 + (1 - F0) * np.maximum(1 - half @ VIEW, 0)**5
    masking = visibility(cosine_in) * visibility(cosine_out)
    throughput = fresnel * masking if exact else F0
    # The contribution already needs the incident cosine. It cancels the microfacet denominator.
    return distribution * throughput / (4 * cosine_out)


def analytic_specular(panel, point, order):
    nodes, weights = np.polynomial.legendre.leggauss(order)
    x, z = np.meshgrid((nodes + 1) * TILE_WIDTH / 2, (nodes + 1) * TILE_WIDTH / 2)
    offset = np.column_stack((x.ravel(), z.ravel()))
    product = (np.outer(weights, weights) * (TILE_WIDTH / 2)**2).ravel()
    result = np.zeros(3)
    for tile in panel.lower:
        emission, jacobian, directions = panel.evaluate(point, tile + offset)
        result += (product * jacobian * specular(directions)) @ emission
    return result


def shade(panel, model, point, lower, upper):
    tangent, height = panel.receiver(point)
    slopes = (tangent - model.centres) / height
    emission = model.radiance(slopes, np.arange(len(slopes)))
    _, jacobian, directions = panel.evaluate(point, model.centres)
    weight = AREA_PER_TRIANGLE * jacobian
    diffuse = weight * np.maximum(directions @ NORMAL, 0) / np.pi
    visible = blocker_visibility(model.centres, point, lower, upper)
    return np.array([diffuse @ emission, diffuse[visible] @ emission[visible],
                     (weight * specular(directions)) @ emission, (weight * specular(directions, False)) @ emission])


def run(room, output, count):
    probes, blocked, sensitivity, open_diffuse, identity = evaluate_profile(room, count, (48, 96))
    panel = Panel(width=.014)

    # Reference and surrogate for the narrower lobe use exactly the same slope support.
    def emission(area, slope):
        return np.where((np.max(abs(slope), axis=1) <= SLOPE_LIMIT)[:, None], panel.emission(area, slope), 0.)

    model = Substitute(panel)
    lower, upper = (np.array(identity[f'blocker_{bound}_world']) for bound in ('lower', 'upper'))
    flux_coarse = analytic_flux(panel, 6, 64)
    flux = analytic_flux(panel, 8, 96)
    slopes, weights = slopes_and_weights(96)
    model_flux = (weights @ model.angular_profile(slopes)) * HALF_EXTENT**2
    model.scale = flux / model_flux
    fitted_flux = (weights @ model.angular_profile(slopes)) * HALF_EXTENT**2
    angles = np.linspace(-.25, .25, 101) + .00041
    held_out = np.column_stack((angles, np.full(len(angles), -.0173)))
    expected_angular = analytic_angular_profile(panel, held_out, 32)
    fitted_angular = model.angular_profile(held_out)
    positions = [np.asarray(probe['point_world']) for probe in probes]
    rough, diffuse = (np.array([integrate_receiver(panel, emission, point, lower, upper, order)
                                for point in positions]) for order in (32, 64))
    # Receiver specular integration uses the analytic Gaussian on the full hemisphere.
    # At the declared probes, any tail outside the admitted slopes is negligible.
    selected = [next(index for index, p in enumerate(probes) if p['distance'] == distance and p['stratum'] == stratum)
                for distance in DISTANCES for stratum in STRATA]
    specular_coarse, specular_reference = (
        np.array([analytic_specular(panel, positions[index], order) for index in selected]) for order in (48, 96))
    approximation = np.array([shade(panel, model, point, lower, upper) for point in positions])
    dark = .001 * np.max(np.linalg.norm(diffuse[:, 0], axis=1))
    with_blocker = paired_report(probes, diffuse[:, 1], abs(diffuse[:, 1] - rough[:, 1]), diffuse[:, 1],
                                 approximation[:, 1], dark=dark)
    without_blocker = paired_report(probes, diffuse[:, 0], abs(diffuse[:, 0] - rough[:, 0]), diffuse[:, 0],
                                    approximation[:, 0], dark=dark)
    output.mkdir(parents=True, exist_ok=False)
    np.savez(output / 'raw.npz', analytic_default_blocked=blocked, analytic_default_open=open_diffuse,
             analytic_default_sensitivity=sensitivity, analytic_angular=expected_angular, fitted_angular=fitted_angular,
             held_out_slopes=held_out, diffuse=diffuse, diffuse_order_difference=abs(diffuse - rough),
             specular=specular_reference, specular_order_difference=abs(specular_reference - specular_coarse),
             approximation=approximation)
    diffuse_error = np.linalg.norm(approximation[:, 0] - diffuse[:, 0]) / np.linalg.norm(diffuse[:, 0])
    specular_surrogate = approximation[selected, 2]
    specular_approximation = approximation[selected, 3]
    error = np.linalg.norm(specular_surrogate - specular_reference) / np.linalg.norm(specular_reference)
    shading_error = np.linalg.norm(specular_approximation - specular_surrogate) / np.linalg.norm(specular_reference)
    report = dict(schema=1, **identity, fixture_sha256_narrow_lobe=panel.identity(), admitted_slope_limit=SLOPE_LIMIT,
                  beam_width=panel.profile['width'], triangle_count=len(model.centres), roughness=ROUGHNESS, f0=F0,
                  view_world=VIEW.tolist(), panel_flux_rgb=flux.tolist(), fitted_flux_rgb=fitted_flux.tolist(),
                  flux_order_difference_rgb=abs(flux - flux_coarse).tolist(),
                  angular_nrmse=float(np.linalg.norm(fitted_angular-expected_angular)/np.linalg.norm(expected_angular)),
                  unoccluded_diffuse_nrmse=float(diffuse_error), unoccluded_specular_emitter_nrmse=float(error),
                  unoccluded_specular_shading_nrmse=float(shading_error),
                  qualification_limit=.1,
                  supported_raster_benchmark=bool(max(diffuse_error, error) <= .1),

                  raw_sha256=fingerprint(output / 'raw.npz'), specular_probes=[probes[index]['id'] for index in selected],
                  with_blocker=with_blocker, without_blocker=without_blocker,
                  raster_timed=False, raster_status='CPU comparator; no native raster implementation evaluated')
    (output / 'report.json').write_text(json.dumps(report, indent=2, allow_nan=False) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--room', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--probes', type=int, default=33)
    args = parser.parse_args()
    if args.probes < 11 or args.probes % 2 != 1:
        parser.error('Use an odd probe count of at least 11.')
    run(args.room, args.output, args.probes)


if __name__ == '__main__':
    main()
