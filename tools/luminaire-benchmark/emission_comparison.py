#!/usr/bin/env python3
"""Bounded CPU light-field comparators on the controlled room's panel and blocker.

Thanks to Heidrich, Kautz, Slusallek and Seidel, Canned Lightsources (RT '98,
pp. 293–300, §§1–3), for tabulating outgoing light independently of the room.
Thanks to Condor and Jarabo, A Learned Radiance-Field Representation for Complex
Luminaires (EGSR '22), for fitting spatial/angular emission on a shared proxy.
Here the proxy is the original plane and the fit uses sparse grid corrections.
Thanks to Atanasov and Koylazov, Wavelet Representation and Sampling of Complex
Luminaires (EGSR '25), for comparing reconstruction and proposal independently.
Here a separable Haar transform is used on a bounded regular slope lattice.
"""
import argparse
import json
import platform
import time
from pathlib import Path

import numpy as np

from benchmark import CENTER, HALF_EXTENT, Panel
from qualify_room import (DISTANCES, NORMAL, STRATA, blocker_visibility, evaluate_profile,
                          fingerprint, paired_report, penumbra)

SLOPE_LIMIT = .375
DARK_SLOPE = -.085
HOT_POSITION = (-.68, -.62)
HOT_POSITION_WIDTH = (.19, .15)
HOT_SLOPE = (.035, -.020)
HOT_SLOPE_WIDTH = (.018, .026)
HOT_INTENSITY = 14000
HOT_TINT = (1., .62, .37)
LOW_SHAPE = (2, 2, 8, 8)
HIGH_SHAPE = (4, 4, 16, 16)
CHANNELS = 3
TILE_WIDTH = 2 / 3
RECORD = np.dtype([('index', '<u4'), ('rgb', '<f4', (CHANNELS,))])
RECORD_BYTES = RECORD.itemsize
DEFENSIVE_FRACTION = .1
HELD_OUT_LIMITS = dict(joint_nrmse=.25, relative_flux_l2_error=.1)
WAVELET_SLOPE_SPAN = .2
WAVELET_WARP = np.dtype([('affine', '<f4', (2, 2)), ('offset', '<f4', (9, 2)),
                         ('span', '<f4'), ('cutoff', '<f4'), ('padding', 'V16')])


def unmasked_structured_emission(panel, area, slope):
    """Same panel plus one displaced lobe, before applying angular support."""
    hot_position = (area - HOT_POSITION) / HOT_POSITION_WIDTH
    hot_direction = (slope - HOT_SLOPE) / HOT_SLOPE_WIDTH
    intensity = HOT_INTENSITY * np.exp(-.5 * (np.sum(hot_position**2, axis=1) + np.sum(hot_direction**2, axis=1)))
    return panel.emission(area, slope) + intensity[:, None] * HOT_TINT


def structured_emission(panel, area, slope):
    """Apply the authored dark angular region to the structured panel."""
    return np.where(slope[:, :1] >= DARK_SLOPE, unmasked_structured_emission(panel, area, slope), 0.)


def grid_points(shape):
    centres = [(np.arange(size) + .5) / size for size in shape]
    return np.stack(np.meshgrid(*centres, indexing='ij'), axis=-1).reshape(-1, 4)


def grid(panel, emission, shape):
    positions, directions = np.split(grid_points(shape), [2], axis=1)
    slopes = (2 * directions - 1) * SLOPE_LIMIT
    return np.asarray([emission(lower + TILE_WIDTH * positions, slopes).reshape(*shape, CHANNELS)
                       for lower in panel.lower], dtype='<f4')


class LinearGrid:
    def __init__(self, values):
        self.values = values
        self.shape = np.asarray(values.shape[1:-1])
        self.use_tile = values.shape[0] != 1
        self.corners = np.stack(np.meshgrid(*([[0, 1]] * 4), indexing='ij'), axis=-1).reshape(16, 4)

    def __call__(self, area, slopes):
        tiled = (area + 1) / TILE_WIDTH
        tile = np.clip(np.floor(tiled).astype(int), 0, 2)
        tile_index = tile[:, 0] + 3 * tile[:, 1] if self.use_tile else np.zeros(len(area), dtype=int)
        position = tiled - tile
        coordinates = np.column_stack((position, (slopes / SLOPE_LIMIT + 1) * .5))
        scaled = np.clip(coordinates * self.shape - .5, 0, self.shape - 1)
        lower = scaled.astype(int)
        fraction = scaled - lower
        rgb = np.zeros((len(area), CHANNELS))
        # Tile boundaries are preserved. Coordinates outside admitted slopes have zero support.
        for corner in self.corners:
            index = np.minimum(lower + corner, self.shape - 1).T
            weight = np.prod(np.where(corner, fraction, 1 - fraction), axis=1)
            rgb += self.values[(tile_index, *index)] * weight[:, None]
        inside = (np.max(abs(slopes), axis=1) <= SLOPE_LIMIT) & (np.max(abs(area), axis=1) <= 1)
        return np.where(inside[:, None], rgb, 0.)


def wavelet_slope_centre(warp, area):
    tile = np.clip(np.floor((area + 1) / TILE_WIDTH).astype(int), 0, 2)
    return area @ warp['affine'].T + warp['offset'][tile[:, 0] + 3 * tile[:, 1]]


class WarpedWaveletGrid(LinearGrid):
    """Decoded radiance on tile-local slopes centred on the analytic carrier."""
    def __init__(self, values, warp):
        super().__init__(values)
        self.warp = warp

    def __call__(self, area, slopes):
        local_slopes = (slopes - wavelet_slope_centre(self.warp, area)) * (SLOPE_LIMIT / self.warp['span'])
        rgb = super().__call__(area, local_slopes)
        inside = (np.max(abs(slopes), axis=1) <= SLOPE_LIMIT) & (slopes[:, 0] >= self.warp['cutoff'])
        return np.where(inside[:, None], rgb, 0.)


def haar_axis(values, axis, inverse=False):
    packed = np.swapaxes(values, axis, 0).copy()
    sizes = [2**level for level in range(1, int(np.log2(len(packed))) + 1)]
    for size in sizes if inverse else reversed(sizes):
        first = packed[:size].copy()
        half = size // 2
        if inverse:
            packed[:size:2] = (first[:half] + first[half:]) / np.sqrt(2)
            packed[1:size:2] = (first[:half] - first[half:]) / np.sqrt(2)
        else:
            packed[:half] = (first[::2] + first[1::2]) / np.sqrt(2)
            packed[half:size] = (first[::2] - first[1::2]) / np.sqrt(2)
    return np.swapaxes(packed, 0, axis)


def retain(values, count):
    flat = values.reshape(-1, CHANNELS)
    # Stable order provides a deterministic tie break by lattice index.
    selected = np.sort(np.argsort(-np.linalg.norm(flat, axis=1), kind='stable')[:count]).astype('<u4')
    records = np.empty(len(selected), dtype=RECORD)
    records['index'] = selected
    records['rgb'] = flat[selected]
    decoded = np.zeros_like(flat)
    decoded[selected] = records['rgb']
    return records, decoded.reshape(values.shape)


def decode_wavelet(payload):
    """Decode the warp and the ordered sparse Haar coefficients from their byte representation."""
    budget = 9 * int(np.prod(LOW_SHAPE)) * CHANNELS * np.dtype('<f4').itemsize
    if len(payload) != budget:
        raise ValueError('Wavelet payload must match the dense table byte budget.')
    warp = np.frombuffer(payload, dtype=WAVELET_WARP, count=1)[0]
    records = np.frombuffer(payload, dtype=RECORD, offset=WAVELET_WARP.itemsize)
    values = np.zeros((len(warp['offset']), *HIGH_SHAPE, CHANNELS), dtype='<f4')
    indices = records['index']
    if (not np.all(indices[1:] > indices[:-1]) or indices[-1] >= values.size // CHANNELS or
            not all(np.all(np.isfinite(warp[name])) for name in ('affine', 'offset', 'span', 'cutoff')) or
            warp['span'] <= 0 or abs(warp['cutoff']) > SLOPE_LIMIT or not np.all(np.isfinite(records['rgb']))):
        raise ValueError('Invalid wavelet warp or coefficient records.')
    values.reshape(-1, CHANNELS)[indices] = records['rgb']
    for axis in reversed(range(1, len(HIGH_SHAPE) + 1)):
        values = haar_axis(values, axis, inverse=True)
    if not np.all(np.isfinite(values)):
        raise ValueError('Wavelet reconstruction overflows its decoded lattice.')
    return WarpedWaveletGrid(np.maximum(values, 0), warp)


def fit_wavelet(panel, budget):
    warp = np.zeros((), dtype=WAVELET_WARP)
    warp['affine'], warp['offset'] = panel.matrix, panel.offset
    warp['span'], warp['cutoff'] = WAVELET_SLOPE_SPAN, DARK_SLOPE

    def unmasked_in_local_slopes(area, slopes):
        physical_slopes = slopes * (warp['span'] / SLOPE_LIMIT) + wavelet_slope_centre(warp, area)
        return unmasked_structured_emission(panel, area, physical_slopes)

    values = grid(panel, unmasked_in_local_slopes, HIGH_SHAPE)
    for axis in range(1, len(HIGH_SHAPE) + 1):
        values = haar_axis(values, axis)
    records, _ = retain(values, (budget - WAVELET_WARP.itemsize) // RECORD_BYTES)
    return warp.tobytes() + records.tobytes()


def fit_structured(panel, emission, output):
    timings, payloads, evaluators = {}, {}, {}
    start = time.perf_counter()
    table = grid(panel, emission, LOW_SHAPE)
    payloads['table'] = table
    evaluators['table'] = LinearGrid(table)
    timings['table'] = dict(fit_seconds=time.perf_counter()-start, decode_seconds=0.)
    start = time.perf_counter()
    high = grid(panel, emission, HIGH_SHAPE)
    high_seconds = time.perf_counter()-start

    # A half-budget coarse ancestor plus sparse corrections in the fine lattice.
    start = time.perf_counter()
    ancestor = grid(panel, emission, (2, 2, 4, 8))
    expanded = ancestor
    for axis, (parent, child) in enumerate(zip(ancestor.shape[1:-1], HIGH_SHAPE), start=1):
        expanded = np.repeat(expanded, child // parent, axis=axis)
    sparse, sparse_decode = retain(high - expanded, (table.nbytes - ancestor.nbytes) // RECORD_BYTES)
    fit_seconds = time.perf_counter()-start + high_seconds
    start = time.perf_counter()
    evaluators['sparse'] = LinearGrid(np.maximum(expanded + sparse_decode, 0))
    timings['sparse'] = dict(fit_seconds=fit_seconds, decode_seconds=time.perf_counter()-start)
    payloads['sparse'] = np.frombuffer(ancestor.tobytes() + sparse.tobytes(), dtype=np.uint8)

    start = time.perf_counter()
    wavelet = fit_wavelet(panel, table.nbytes)
    fit_seconds = time.perf_counter()-start
    start = time.perf_counter()
    evaluators['wavelet'] = decode_wavelet(wavelet)
    timings['wavelet'] = dict(fit_seconds=fit_seconds, decode_seconds=time.perf_counter()-start)
    payloads['wavelet'] = np.frombuffer(wavelet, dtype=np.uint8)
    for method, payload in payloads.items():
        path = output / f'{method}.bin'
        path.write_bytes(payload.tobytes())
        timings[method].update(serialized_bytes=path.stat().st_size, sha256=fingerprint(path),
                               decoded_lattice_bytes=evaluators[method].values.nbytes)
    return evaluators, timings


def measure_emission(emission, evaluators, seed):
    """Separate held-out spatial and angular interpolation from joint flux."""
    rng = np.random.default_rng(seed)
    count = 65536
    area = rng.uniform(-1, 1, (count, 2))
    slopes = rng.uniform(-SLOPE_LIMIT, SLOPE_LIMIT, (count, 2))
    # Test interpolation along one pair of axes with the other pair at table knots.
    tile = np.floor((area + 1) / TILE_WIDTH)
    positions = ((np.floor((area + 1 - tile * TILE_WIDTH) / TILE_WIDTH * LOW_SHAPE[0]) + .5)
                 / LOW_SHAPE[0] + tile) * TILE_WIDTH - 1
    directions = ((np.floor((slopes / SLOPE_LIMIT + 1) * LOW_SHAPE[2] / 2) + .5)
                  / LOW_SHAPE[2] * 2 - 1) * SLOPE_LIMIT
    weight = ((2 * HALF_EXTENT)**2 * (2 * SLOPE_LIMIT)**2 / (1 + np.sum(slopes**2, axis=1))**2)
    views = {'held_out_joint': (area, slopes), 'held_out_position': (area, directions),
             'held_out_direction': (positions, slopes)}
    reference = {name: emission(*points) for name, points in views.items()}
    flux = np.mean(reference['held_out_joint'] * weight[:, None], axis=0)
    dark = np.linalg.norm(reference['held_out_joint'], axis=1) <= np.linalg.norm(flux) * .001
    sharp = abs(slopes[:, 0] - DARK_SLOPE) <= .025
    records = {}
    for name, model in evaluators.items():
        start = time.perf_counter()
        reconstruction = model(area, slopes)
        seconds = time.perf_counter() - start
        delta = (reconstruction - reference['held_out_joint']) * weight[:, None]
        records[name] = dict(cpu_lookup_seconds=seconds, lookup_count=count, flux_rgb=(flux + delta.mean(axis=0)).tolist(),
                             signed_flux_error_rgb=delta.mean(axis=0).tolist(),
                             paired_flux_standard_error_rgb=(delta.std(axis=0, ddof=1) / np.sqrt(count)).tolist(),
                             dark_rgb_absolute_rmse=float(np.sqrt(np.mean(reconstruction[dark]**2))),
                             boundary_rgb_rmse=float(np.sqrt(np.mean((reconstruction[sharp] - reference['held_out_joint'][sharp])**2))))
        for view, points in views.items():
            candidate = reconstruction if view == 'held_out_joint' else model(*points)
            records[name][view + '_nrmse'] = float(np.linalg.norm(candidate - reference[view]) / np.linalg.norm(reference[view]))
    return dict(reference_flux_rgb=flux.tolist(), flux_support_slopes=[-SLOPE_LIMIT, SLOPE_LIMIT],
                flux_source='uniform independent 4D Monte Carlo with cosine and slope Jacobian',
                held_out_seed=seed, samples=count, comparisons=records)


def record_held_out_budget(report):
    reference_flux = np.linalg.norm(report['reference_flux_rgb'])
    for trial in report['comparisons'].values():
        flux_error = np.linalg.norm(trial['signed_flux_error_rgb'])
        trial['held_out_budget_passed'] = bool(
            trial['held_out_joint_nrmse'] <= HELD_OUT_LIMITS['joint_nrmse'] and
            flux_error <= HELD_OUT_LIMITS['relative_flux_l2_error'] * reference_flux)


def integrate_receiver(panel, emission, point, lower, upper, order):
    """Product rule split at the geometry edge and the structured emission cutoff."""
    nodes, weights = np.polynomial.legendre.leggauss(order)
    tangent, height = panel.receiver(point)
    fraction = (lower[1] - point[1]) / (CENTER[1] - point[1])
    minimum, maximum = ((bound[[0, 2]] - point[[0, 2]] * (1 - fraction)) /
                        (HALF_EXTENT * fraction) for bound in (lower, upper))
    splits = ([minimum[0], maximum[0], tangent[0] - height * DARK_SLOPE,
               tangent[0] - height * SLOPE_LIMIT, tangent[0] + height * SLOPE_LIMIT],
              [minimum[1], maximum[1], tangent[1] - height * SLOPE_LIMIT, tangent[1] + height * SLOPE_LIMIT])
    open_result, blocked_result = np.zeros(CHANNELS), np.zeros(CHANNELS)
    for tile in panel.lower:
        edges = [sorted(set([lo, lo + TILE_WIDTH] + [v for v in axis if lo < v < lo + TILE_WIDTH]))
                 for lo, axis in zip(tile, splits)]
        for left, right in zip(edges[0][:-1], edges[0][1:]):
            for bottom, top in zip(edges[1][:-1], edges[1][1:]):
                x, z = np.meshgrid(left + (nodes + 1) * (right - left) / 2,
                                   bottom + (nodes + 1) * (top - bottom) / 2)
                area = np.column_stack((x.ravel(), z.ravel()))
                weight = np.outer(weights, weights).ravel() * (right - left) * (top - bottom) / 4
                radiance = panel.contribution(point, NORMAL, area, np.ones(len(area)),
                                              np.ones(len(area), dtype=bool), emission)
                visible = blocker_visibility(area, point, lower, upper)
                open_result += weight @ radiance
                blocked_result += weight[visible] @ radiance[visible]
    return np.stack((open_result, blocked_result))


class AreaProposal:
    """Piecewise-constant area PDF, normalized over the unchanged panel."""
    def __init__(self, weights):
        self.size = len(weights)
        if weights.shape != (self.size, self.size) or self.size == 0 or not np.all(np.isfinite(weights) & (weights >= 0)):
            raise ValueError('The proposal requires a nonempty square grid of finite nonnegative weights.')
        total = weights.sum()
        uniform = 1 / weights.size
        self.mass = np.full(weights.size, uniform) if total == 0 else (
            (1 - DEFENSIVE_FRACTION) * weights.ravel() / total + DEFENSIVE_FRACTION * uniform)
        self.cell_area = (2 / self.size)**2

    def pdf(self, area):
        cell = np.clip(np.floor((area + 1) * self.size / 2).astype(int), 0, self.size - 1)
        inside = np.all((area >= -1) & (area < 1), axis=1)
        return np.where(inside, self.mass[cell[:, 0] * self.size + cell[:, 1]] / self.cell_area, 0.)

    def sample(self, rng, count):
        index = rng.choice(len(self.mass), size=count, p=self.mass)
        cell = np.column_stack(np.divmod(index, self.size))
        area = (cell + rng.random((count, 2))) * (2 / self.size) - 1
        return area, self.mass[index] / self.cell_area


def compare_proposals(panel, emission, probes, lower, upper, seed, decode_seconds):
    """Measure two proposals against one reconstructed function at paired wall budgets."""
    grid_size = 24
    batch_size = 512
    budget_seconds = .25
    area_grid = 2 * grid_points((grid_size, grid_size, 1, 1))[:, :2] - 1
    rows = []
    for index, probe in enumerate(probes):
        point = np.array(probe['point_world'])
        start = time.perf_counter()
        weight = panel.evaluate(point, area_grid, emission)[0].mean(axis=1)
        proposal = AreaProposal(weight.reshape(grid_size, grid_size))
        build_seconds = time.perf_counter() - start
        verification_rng = np.random.default_rng(np.random.SeedSequence([seed, index, 1]))
        positions, sampled = proposal.sample(verification_rng, batch_size)
        evaluated = proposal.pdf(positions)
        visible = blocker_visibility(positions, point, lower, upper)
        expected = panel.contribution(point, NORMAL, positions, evaluated, visible, emission)
        observed = panel.contribution(point, NORMAL, positions, sampled, visible, emission)
        if (abs(proposal.mass.sum() - 1) > 1e-14 or not np.array_equal(sampled, evaluated) or
                not np.array_equal(expected, observed)):
            raise ValueError('The wavelet area proposal did not normalize or reproduce its sample weights.')
        for name in ('uniform', 'wavelet'):
            rng = np.random.default_rng(np.random.SeedSequence([seed, index]))
            setup_seconds = decode_seconds / len(probes) + (build_seconds if name == 'wavelet' else 0.)
            draw_seconds = 0.
            sums, squares = np.zeros(CHANNELS), np.zeros(CHANNELS)
            count = 0
            start = time.perf_counter()
            while count == 0 or setup_seconds + (time.perf_counter() - start) < budget_seconds:
                sampling = time.perf_counter()
                if name == 'wavelet':
                    draws, pdf = proposal.sample(rng, batch_size)
                else:
                    draws = rng.uniform(-1, 1, (batch_size, 2))
                    pdf = np.full(batch_size, .25)
                draw_seconds += time.perf_counter() - sampling
                visibility = blocker_visibility(draws, point, lower, upper)
                values = panel.contribution(point, NORMAL, draws, pdf, visibility, emission)
                sums += values.sum(axis=0)
                squares += (values**2).sum(axis=0)
                count += batch_size
            elapsed = time.perf_counter() - start
            variance = np.maximum(squares - sums**2 / count, 0) / (count - 1)
            rows.append(dict(probe=probe['id'], proposal=name, samples=count, estimate_rgb=(sums / count).tolist(),
                             variance_rgb=variance.tolist(), estimator_variance_rgb=(variance / count).tolist(),
                             wall_with_setup_seconds=setup_seconds + elapsed, sample_seconds=draw_seconds,
                             evaluation_and_loop_seconds=elapsed - draw_seconds,
                             build_seconds=build_seconds if name == 'wavelet' else 0.,
                             amortized_decode_seconds=decode_seconds / len(probes),
                             budget_seconds=budget_seconds))
    for uniform, wavelet in zip(rows[::2], rows[1::2]):
        wall = max(uniform['wall_with_setup_seconds'], wavelet['wall_with_setup_seconds'])
        mismatch = abs(uniform['wall_with_setup_seconds'] - wavelet['wall_with_setup_seconds']) / wall
        for row in (uniform, wavelet):
            row['paired_wall_mismatch_fraction'] = mismatch
            row['paired_budget_passed'] = bool(mismatch <= .05)
    return rows


def verify_joint_proposal(emission, seed):
    """Independently check the joint table's area and slope marginals and replay."""
    rng = np.random.default_rng(seed)
    axis_size = 16
    positions, directions = np.split(grid_points((axis_size,) * 4), [2], axis=1)
    values = emission(2 * positions - 1, (2 * directions - 1) * SLOPE_LIMIT).mean(axis=1)
    total = values.sum()
    if total <= 0:
        raise ValueError('Cannot derive an emission proposal from an empty reconstruction.')
    masses = ((1 - DEFENSIVE_FRACTION) * values / total + DEFENSIVE_FRACTION / len(values)).reshape(
        axis_size**2, axis_size**2)
    area_mass = masses.sum(axis=1)
    slope_mass = masses.sum(axis=0)
    directional_mass = (masses / area_mass[:, None]).sum(axis=1)
    if not np.allclose(np.r_[area_mass.sum(), slope_mass.sum(), directional_mass], 1., rtol=0., atol=1e-12):
        raise ValueError('Joint emitter proposal position or slope marginal failed normalization.')
    flat = masses.ravel()
    samples = rng.choice(len(flat), 8192, p=flat)
    area, slope = np.divmod(samples, axis_size**2)
    combined_cell_volume = (2 / axis_size)**2 * (2 * SLOPE_LIMIT / axis_size)**2
    sampled = flat[samples] / combined_cell_volume
    replayed = area_mass[area] * (masses[area, slope] / area_mass[area]) / combined_cell_volume
    if not np.allclose(sampled, replayed, rtol=1e-14, atol=0.):
        raise ValueError('Joint emitter proposal PDF replay mismatch.')
    return dict(samples=len(samples), area_marginal_mass=float(area_mass.sum()),
                slope_marginal_mass=float(slope_mass.sum()), pdf_measure='normalized panel area × outgoing slope area',
                max_pdf_replay_error=float(np.max(abs(replayed - sampled))))


def run(room, output, count, seed):
    probes, plain_reference, _, _, identity = evaluate_profile(room, count, (48, 96))
    panel = Panel()
    lower, upper = (np.array(identity[f'blocker_{bound}_world']) for bound in ('lower', 'upper'))
    output.mkdir(parents=True, exist_ok=False)
    plain_path = output / 'analytic-table.bin'
    start = time.perf_counter()
    plain_grid = grid(panel, panel.emission, LOW_SHAPE)
    plain_path.write_bytes(plain_grid.tobytes())
    plain_fit_seconds = time.perf_counter() - start
    plain_table = LinearGrid(plain_grid)
    angular_only = LinearGrid(plain_grid.mean(axis=(0, 1, 2), keepdims=True))
    angular_path = output / 'analytic-angular-only.bin'
    angular_path.write_bytes(angular_only.values.tobytes())

    def structured(area, slope):
        return structured_emission(panel, area, slope)

    evaluators, costs = fit_structured(panel, structured, output)
    fits = dict(analytic_table=plain_table, angular_only=angular_only, **evaluators)
    references, uncertainty = {}, {}
    for name, emission in [('analytic', panel.emission), ('structured', structured), *fits.items()]:
        coarse, refined = (np.array([integrate_receiver(panel, emission, np.array(probe['point_world']),
                                                        lower, upper, order) for probe in probes])
                           for order in (32, 64))
        references[name], uncertainty[name] = refined, abs(refined - coarse)
    if not np.allclose(references['analytic'][:, 1], plain_reference, atol=.001, rtol=.001):
        raise ValueError('Independent triangle and rectangle quadrature disagree.')
    report = dict(schema=1, scope='CPU proxy of analytic and structured panel emission in the controlled room',
                  host=platform.platform(), **identity, probes=probes, reference_orders=[32, 64],
                  reference_sensitivity_source='absolute difference between deterministic quadrature orders',
                  grid=dict(low_shape=LOW_SHAPE, high_shape=HIGH_SHAPE, slope_limit=SLOPE_LIMIT,
                            reconstruction='tile-local multilinear; zero beyond admitted slopes'),
                  analytic_table_cost=dict(fit_seconds=plain_fit_seconds, serialized_bytes=plain_path.stat().st_size,
                                           sha256=fingerprint(plain_path)),
                  angular_only_cost=dict(serialized_bytes=angular_path.stat().st_size, sha256=fingerprint(angular_path)),
                  costs=costs, analytic=measure_emission(panel.emission,
                                                         {'table': plain_table, 'angular_only': angular_only}, seed),
                  structured=measure_emission(structured, evaluators, seed), strata={})
    for reference_name, candidates in [('analytic', ('analytic_table', 'angular_only')), ('structured', evaluators)]:
        reference = references[reference_name]
        dark = np.max(np.linalg.norm(reference[:, 0], axis=1)) * .001
        for method in candidates:
            with_blocker = paired_report(probes, reference[:, 1], uncertainty[reference_name][:, 1],
                                         reference[:, 1], references[method][:, 1], dark=dark)
            without_blocker = paired_report(probes, reference[:, 0], uncertainty[reference_name][:, 0],
                                            reference[:, 0], references[method][:, 0], dark=dark)
            profiles = {}
            for index, distance in enumerate(DISTANCES):
                extent = slice(index * count, (index + 1) * count)
                profiles[distance] = {name: penumbra(probes[extent], references[name][extent, 1],
                                                    references[name][extent, 0], dark)
                                      for name in (reference_name, method)}
            report['strata'][method] = dict(with_blocker=with_blocker, without_blocker=without_blocker,
                                            profiles=profiles)
    report['fixed_proposal'] = 'Same tensor-product area quadrature for every reconstruction'
    record_held_out_budget(report['structured'])
    report['held_out_limits'] = HELD_OUT_LIMITS
    selected = [next(p for p in probes if p['distance'] == distance and p['stratum'] == stratum)
                for distance in DISTANCES for stratum in STRATA]
    report['joint_emission_proposal'] = verify_joint_proposal(evaluators['wavelet'], seed)
    report['receiver_proposals'] = compare_proposals(panel, evaluators['wavelet'], selected, lower, upper, seed,
                                                     costs['wavelet']['decode_seconds'])
    np.savez(output / 'raw.npz', **references, **{f'{key}_sensitivity': value for key, value in uncertainty.items()})
    report['raw_sha256'] = fingerprint(output / 'raw.npz')
    (output / 'report.json').write_text(json.dumps(report, indent=2, allow_nan=False) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--room', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--probes', type=int, default=33)
    parser.add_argument('--seed', type=int, default=7201)
    args = parser.parse_args()
    if args.probes < 11 or args.probes % 2 != 1 or args.seed < 0:
        parser.error('Use an odd probe count of at least 11 and a nonnegative seed.')
    run(args.room, args.output, args.probes, args.seed)


if __name__ == '__main__':
    main()
