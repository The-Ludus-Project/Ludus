#!/usr/bin/env python3
"""Measure near/far shadow profiles and report paired raw-linear error by stratum.

The shadow probes follow Deville and Paul's near-field motivation and Collins'
penumbra analysis (Rendering Techniques '95, pp. 147–159 and 274–283). Here the
existing room blocker and analytic panel define the visibility discontinuity.
Thanks to Andrew Gelman, Jessica Hullman and Lauren Kennedy, Causal Quartets
(The American Statistician, 2024, pp. 267–272, doi:10.1080/00031305.2023.2267597),
for the reporting idea of equal pooled results that hide different local changes.
"""
import argparse
import hashlib
import json
import math
import platform
import subprocess
import sys
import time
from pathlib import Path

import numpy as np

from benchmark import CENTER, HALF_EXTENT, LUMINAIRE_SOURCE, ROOT, TEMPLATE, Panel
from check_room_reference import quadrature
from render_comparison import load_triangles

DISTANCES = {'near': 1.47, 'far': 1.97}
NORMAL = np.array([0., 1., 0.])
STRATA = ('lit', 'penumbra', 'blocked')
DARK_FRACTION = .001
REGRESSION_LIMIT = .02
REFERENCE_LIMIT = .001


def fingerprint(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def validate_room(room, panel):
    manifest = json.loads((room / 'comparison.json').read_text())
    shader = LUMINAIRE_SOURCE
    if (manifest['fixture_sha256'] != panel.identity() or
            fingerprint(room / 'graph' / shader) != fingerprint(TEMPLATE / shader)):
        raise ValueError('Prepare the room again with the current analytic panel.')
    pbrt = room / 'scene-v4.pbrt'
    meshes = sorted(room.glob('receiver-*.obj'))
    if len(meshes) != 5:
        raise ValueError('Expected the four room surfaces and one rectangular blocker.')
    files = {path.name: fingerprint(path) for path in (pbrt, *meshes)}
    if 'source_files' in manifest and manifest['source_files'] != files:
        raise ValueError('The prepared room geometry changed after its manifest was written.')
    return files


def blocker_visibility(area, point, lower, upper):
    """Independent analytic segment/rectangle test for the fixed horizontal blocker."""
    fraction = (lower[1] - point[1]) / (CENTER[1] - point[1])
    crossing = point[[0, 2]] * (1 - fraction) + area * (HALF_EXTENT * fraction)
    return ~np.all((crossing >= lower[[0, 2]]) & (crossing <= upper[[0, 2]]), axis=1)


def make_probes(lower, upper, count):
    # Center the projected panel along the blocker Z interval at each distance.
    # Sweep the left X edge entirely through the projected panel.
    for distance_name, distance in DISTANCES.items():
        fraction = (lower[1] - (CENTER[1] - distance)) / distance
        z = (lower[2] + upper[2]) / (2 * (1 - fraction))
        edge = lower[0] / (1 - fraction)
        radius = fraction * HALF_EXTENT / (1 - fraction)
        for index, x in enumerate(np.linspace(edge - 1.25 * radius, edge + 1.25 * radius, count)):
            point = np.array([x, CENTER[1] - distance, z])
            visible = blocker_visibility(np.array([[1, 0], [-1, 0], [1, 1], [-1, -1]]),
                                         point, lower, upper)
            stratum = 'lit' if np.all(visible) else 'penumbra' if np.any(visible) else 'blocked'
            yield dict(id=f'{distance_name}-{index:03}', distance=distance_name,
                       distance_metres=distance, distance_panel_widths=distance / (2 * HALF_EXTENT),
                       stratum=stratum, point_world=point.tolist())


def penumbra(probes, raw, open_reference, dark):
    """First descending edge through 90/50/10% of the unoccluded profile."""
    x = np.array([p['point_world'][0] for p in probes])
    reference = np.linalg.norm(open_reference, axis=1)
    values = np.divide(np.linalg.norm(raw, axis=1), reference, out=np.full(len(x), np.nan),
                       where=reference > dark)
    crossings = []
    for level in (.9, .5, .1):
        matches = np.flatnonzero((values[:-1] >= level) & (values[1:] < level))
        if len(matches) != 1:
            return dict(status='unresolved', reason=f'{len(matches)} resolved crossings at {level:.0%}')
        index = matches[0]
        crossings.append(float(np.interp(level, values[index:index+2][::-1], x[index:index+2][::-1])))
    if crossings != sorted(crossings):
        return dict(status='unresolved', reason='crossings do not occur in descending order')
    return dict(status='resolved', edge_90_metres=crossings[0], centre_50_metres=crossings[1],
                edge_10_metres=crossings[2], width_90_to_10_metres=crossings[2] - crossings[0])


def paired_report(probes, reference, uncertainty, baseline, candidate, *, dark, limit=REGRESSION_LIMIT):
    """Mean change in RGB absolute error, with uncertainty and raw row provenance."""
    baseline_error = np.linalg.norm(baseline - reference, axis=1)
    candidate_error = np.linalg.norm(candidate - reference, axis=1)
    reference_norm = np.linalg.norm(reference, axis=1)
    bounds = np.linalg.norm(uncertainty, axis=1)
    changes = candidate_error - baseline_error
    rows = []
    for index, probe in enumerate(probes):
        signal = reference_norm[index]
        rows.append(dict(probe, reference_rgb=reference[index].tolist(),
                         reference_sensitivity_rgb=uncertainty[index].tolist(),
                         baseline_rgb=baseline[index].tolist(), candidate_rgb=candidate[index].tolist(),
                         baseline_absolute_error=float(baseline_error[index]),
                         candidate_absolute_error=float(candidate_error[index]),
                         baseline_relative_error=float(baseline_error[index] / signal) if signal > dark else None,
                         candidate_relative_error=float(candidate_error[index] / signal) if signal > dark else None,
                         signed_change=float(changes[index]),
                         regression=bool(changes[index] - 2 * bounds[index] > limit)))
    strata = []
    for distance in DISTANCES:
        for stratum in STRATA:
            indices = [i for i, p in enumerate(probes) if p['distance'] == distance and p['stratum'] == stratum]
            if not indices:
                raise ValueError(f'Missing probes for {distance}/{stratum}.')
            strata.append(dict(distance=distance, stratum=stratum, probe_count=len(indices),
                               signed_mean_change=float(np.mean(changes[indices])),
                               mean_reference_sensitivity=float(np.mean(bounds[indices])),
                               regressed_probes=[rows[i]['id'] for i in indices if rows[i]['regression']]))
    return dict(signed_pooled_mean_change=float(np.mean(changes)), absolute_regression_limit=limit,
                dark_reference_floor=dark, strata=strata, probes=rows)


def prepare_native(room, output):
    """Generate the matched downward probe views from the same PBRT geometry."""
    panel = Panel()
    identity = validate_room(room, panel)
    original = (room / 'scene-v4.pbrt').read_text().splitlines()
    floor = next(index for index, line in enumerate(original) if line.startswith('"point3 P"'))
    blocker = load_triangles(room).reshape(-1, 4, 4)[-2:, :3, :3]
    lower, upper = blocker.min(axis=(0, 1)), blocker.max(axis=(0, 1))
    output.mkdir(parents=True, exist_ok=False)
    centres = list(make_probes(lower, upper, 3))
    variants = {}
    for name in DISTANCES:
        first, middle, last = [probe['point_world'] for probe in centres if probe['distance'] == name]
        half_span = (last[0] - first[0]) * .58
        # Keep the whole row inside the view after the Editor applies its lens limits.
        max_fov = math.radians(80)
        height = max(.1, half_span / math.tan(max_fov / 2))
        side = math.degrees(2 * math.atan(half_span / height))
        x, y, z = middle
        variant = original.copy()
        variant[0] = f'LookAt {x} {y+height} {z}  {x} {y} {z}  0 0 1'
        variant[1] = f'Camera "perspective" "float fov" [{side}]'
        corners = ' '.join(f'{a} {y} {b}' for a, b in ((-1,-1), (-1,1), (1,1), (1,-1)))
        variant[floor] = f'"point3 P" [{corners}] "normal N" [0 1 0  0 1 0  0 1 0  0 1 0]'
        directory = output / name
        directory.mkdir()
        (directory / 'scene-v4.pbrt').write_text('\n'.join(variant) + '\n')
        variants[name] = fingerprint(directory / 'scene-v4.pbrt')
        (directory / 'LICENSE.txt').write_text('Synthetic Ludus benchmark fixture. Distributed under the Ludus license.\n')
    (output / 'source.json').write_text(json.dumps(dict(fixture_sha256=panel.identity(), source_files=identity,
                                                        distances_metres=DISTANCES, variants=variants), indent=2) + '\n')


def evaluate_profile(room, count, orders):
    panel = Panel()
    identity = validate_room(room, panel)
    triangles = load_triangles(room).astype(np.float64).reshape(-1, 4, 4)
    # The fifth quad in the frozen fixture consists of the final two triangles.
    open_room, blocker = triangles[:-2], triangles[-2:]
    lower, upper = blocker[:, :3, :3].min(axis=(0, 1)), blocker[:, :3, :3].max(axis=(0, 1))
    probes = list(make_probes(lower, upper, count))
    references, sensitivity, open_refined = [], [], []
    beginning = time.perf_counter()
    for probe in probes:
        point = np.array(probe['point_world'])
        rough, refined = (quadrature(panel, triangles, point, NORMAL, None, order) for order in orders)
        open_rough, open_fine = (quadrature(panel, open_room, point, NORMAL, None, order) for order in orders)
        references.append(refined)
        sensitivity.append(abs(refined - rough))
        open_refined.append(open_fine)
        probe['open_quadrature_sensitivity_rgb'] = abs(open_fine - open_rough).tolist()
    return (probes, np.array(references), np.array(sensitivity), np.array(open_refined),
            dict(fixture_sha256=panel.identity(), files=identity, quadrature_orders=orders,
                 quadrature_seconds=time.perf_counter() - beginning, blocker_lower_world=lower.tolist(),
                 blocker_upper_world=upper.tolist()))


def training_sweep(room, upstream, destination, steps, samples, seeds):
    # Both estimators evaluate identical analytic RGB emission and use the same
    # physical draws budget. Shapes and checkpoints remain in each training directory.
    from export_compute import export
    from portable_flow import train

    destination.mkdir(parents=True, exist_ok=False)
    records = []
    scripts = Path(__file__).resolve().parent
    for seed in seeds:
        for budget in steps:
            trial = destination / f'seed-{seed}-steps-{budget}'
            trial.mkdir()
            start = time.perf_counter()
            model = train(upstream, trial / 'train', budget, seed)
            total_train = time.perf_counter() - start
            start = time.perf_counter()
            export(model, room, trial / 'graph')
            export_seconds = time.perf_counter() - start
            training = json.loads((trial / 'train' / 'training.json').read_text())
            for count in samples:
                subprocess.run([sys.executable, str(scripts / 'benchmark.py'), 'run',
                                '--room', str(room), '--output', str(trial / f'samples-{count}'),
                                '--portable', str(trial / 'graph' / 'portable-model.npz'),
                                '--samples', str(count), '--seed', str(seed)], check=True)
                report = trial / f'samples-{count}' / 'report.json'
                rows = json.loads(report.read_text())['results']
                error = {}
                for method in sorted({row['method'] for row in rows}):
                    selected = [row for row in rows if row['method'] == method]
                    reference = np.array([row['reference'] for row in selected])
                    estimates = np.array([row['mean'] for row in selected])
                    error[method] = float(np.linalg.norm(estimates - reference) / np.linalg.norm(reference))
                records.append(dict(training, all_train_seconds=total_train, export_seconds=export_seconds,
                                    checkpoint_sha256=fingerprint(model), samples=count,
                                    pooled_rgb_nrmse=error, cpu_report=str(report.relative_to(destination)),
                                    cpu_report_sha256=fingerprint(report)))
                complete = len(records) == len(steps) * len(samples) * len(seeds)
                temporary = destination / '.sweep.tmp'
                temporary.write_text(json.dumps(dict(host=platform.platform(), complete=complete, trials=records),
                                               indent=2, allow_nan=False) + '\n')
                temporary.replace(destination / 'sweep.json')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subcommands = parser.add_subparsers(dest='command', required=True)
    native = subcommands.add_parser('prepare-native', help='Write native near/far probe views.')
    native.add_argument('--room', type=Path, required=True)
    native.add_argument('--output', type=Path, required=True)
    profile = subcommands.add_parser('profile', help='Run the CPU shadow reference and retained estimator profiles.')
    profile.add_argument('--room', type=Path, required=True)
    profile.add_argument('--output', type=Path, required=True)
    profile.add_argument('--probes', type=int, default=33)
    profile.add_argument('--samples', type=int, nargs='+', default=[1024, 8192])
    profile.add_argument('--seeds', type=int, nargs='+', default=[871, 872, 873])
    training = subcommands.add_parser('train', help='Run the matched portable CPU training and sample sweeps.')
    training.add_argument('--room', type=Path, required=True)
    training.add_argument('--upstream', type=Path, required=True)
    training.add_argument('--output', type=Path, required=True)
    training.add_argument('--steps', type=int, nargs='+', default=[32, 128, 512])
    training.add_argument('--samples', type=int, nargs='+', default=[1024, 8192])
    training.add_argument('--seeds', type=int, nargs='+', default=[871, 872, 873])
    args = parser.parse_args()
    if args.command == 'prepare-native':
        prepare_native(args.room, args.output)
        return
    if min(args.samples) < 2 or min(args.seeds) < 0 or len(set(args.seeds)) != len(args.seeds) or len(set(args.samples)) != len(args.samples):
        parser.error('Use distinct sample counts of at least two and distinct nonnegative seeds.')
    if args.command == 'train':
        if min(args.steps) < 1 or len(set(args.steps)) != len(args.steps):
            parser.error('Use distinct positive training budgets.')
        training_sweep(args.room, args.upstream, args.output, args.steps, args.samples, args.seeds)
        return
    if args.probes < 11 or args.probes % 2 != 1:
        parser.error('Use an odd probe count of at least 11.')
    run_profile(args.room, args.output, args.probes, args.samples, args.seeds)


def run_profile(room, output, count, samples, seeds):
    probes, reference, sensitivity, open_reference, identity = evaluate_profile(room, count, (48, 96))
    scale = float(np.max(np.linalg.norm(open_reference, axis=1)))
    dark = DARK_FRACTION * scale
    lower = np.array(identity['blocker_lower_world'])
    upper = np.array(identity['blocker_upper_world'])
    estimates, errors, timings, pairs = [], [], [], []
    panel = Panel()
    for sample_count in samples:
        for seed in seeds:
            results = {}
            for method in ('area', 'slice'):
                start = time.perf_counter()
                means, standard_errors = [], []
                for index, probe in enumerate(probes):
                    point = np.array(probe['point_world'])
                    rng = np.random.default_rng(np.random.SeedSequence([seed, index]))
                    area, density, valid = panel.sample(point, sample_count, rng, method)
                    valid &= blocker_visibility(area, point, lower, upper)
                    values = panel.contribution(point, NORMAL, area, density, valid)
                    means.append(np.mean(values, axis=0))
                    standard_errors.append(np.std(values, axis=0, ddof=1) / np.sqrt(sample_count))
                results[method] = np.array(means)
                estimates.append(means)
                errors.append(standard_errors)
                timings.append(dict(samples=sample_count, seed=seed, method=method,
                                    seconds=time.perf_counter()-start))
            pair = paired_report(probes, reference, sensitivity, results['area'], results['slice'],
                                 dark=dark, limit=REGRESSION_LIMIT * scale)
            pairs.append(dict(samples=sample_count, seed=seed, **pair))
    profiles = {name: penumbra(probes[index:index+count], reference[index:index+count],
                               open_reference[index:index+count], dark)
                for index, name in zip(range(0, len(probes), count), DISTANCES)}
    output.mkdir(parents=True, exist_ok=False)
    np.savez(output / 'raw.npz', reference=reference, reference_sensitivity=sensitivity, open_reference=open_reference,
             estimates=np.asarray(estimates), standard_errors=np.asarray(errors))
    summary = dict(schema=1, scope='CPU point probes with the frozen room blocker; raw outgoing linear RGB',
                   host=platform.platform(), **identity, probes=probes, raw_sha256=fingerprint(output / 'raw.npz'),
                   reference_converged=bool(np.max(np.linalg.norm(sensitivity, axis=1)) <= REFERENCE_LIMIT * scale),
                   reference_sensitivity_source='absolute per-channel change between the two Gauss orders',
                   sampling_uncertainty_source='within-run Monte Carlo standard error per probe and channel',
                   profiles=profiles, measurement_order=timings, comparisons=pairs)
    (output / 'report.json').write_text(json.dumps(summary, indent=2, allow_nan=False) + '\n')
    if not summary['reference_converged']:
        raise ValueError('Shadow quadrature did not converge. Retained the raw measurements.')


if __name__ == '__main__':
    main()
