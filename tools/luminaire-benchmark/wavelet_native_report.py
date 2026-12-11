#!/usr/bin/env python3
"""Compare the structured fixture's World and installed-SDK native captures."""
import argparse
import json
from pathlib import Path

import numpy as np

from benchmark import CENTER, HALF_EXTENT, Panel
from emission_comparison import decode_wavelet, structured_emission, WarpedWaveletGrid
from export_wavelet import GUIDE_SIZE, ROUTES, make_area_cdf
from native_report import IDENTITY, PAIR_MATCH, decode, project, read_capture
from qualify_room import DISTANCES, STRATA, fingerprint, make_probes, penumbra, validate_room
from render_comparison import load_triangles

CAPTURE_NAMES = dict(uniform=ROUTES['output'], guided=ROUTES['sliceSamplingOutput'],
                     reference=ROUTES['uniformAreaOutput'])
IMAGE_PARITY_LIMIT = .01
PIXEL_ABSOLUTE_FLOOR = .005
PIXEL_STANDARD_ERRORS = 5
ORACLE_SEED = 19297
ORACLE_DRAWS = 65536
UNIFORM_AREA_DENSITY = .25


def read_routes(root, sidecar, distance, samples):
    resources = {item['name']: index for index, item in enumerate(sidecar['resources'])}
    exports = {item['id'].split('/')[-1]: resources[item['attachments']['texture']['resource']]
               for item in sidecar['operations'] if item['kind'] == 'Export'}
    routes = {}
    for name, export in CAPTURE_NAMES.items():
        path = root / distance / f'{name}.lurgcap'
        record, _ = decode(path.read_bytes(), keep_pixels=False)
        spec = {key: record[key] for key in IDENTITY}
        spec.update(path=str(path.relative_to(root)), package_identity=sidecar['runtime_sha256'],
                    output_resource=exports[export])
        image, metadata = read_capture(root, spec)
        if metadata['target_samples'] != samples:
            raise ValueError(f'{path}: expected {samples} completed samples per pixel.')
        if routes and any(metadata[key] != routes['uniform'][1][key] for key in PAIR_MATCH):
            raise ValueError(f'{path}: its three routes must share the same World and camera.')
        routes[name] = image, metadata
    return routes


def sample_receiver_plane(camera, pixel, plane_y, random):
    """Recover continuous receiver positions across the pixel in the recorded clip convention."""
    inverse = np.linalg.inv(np.asarray(camera['world_to_clip']).reshape(4, 4).T)
    ndc = (pixel + random) / [camera['width'], camera['height']] * [2, -2] + [-1, 1]
    first, last = (np.column_stack((ndc, np.full(len(ndc), depth), np.ones(len(ndc)))) @ inverse.T
                   for depth in (0., .99))
    first, last = first[:, :3] / first[:, 3:], last[:, :3] / last[:, 3:]
    if np.any(abs(last[:, 1] - first[:, 1]) < 1e-10):
        raise ValueError('The receiver plane is parallel to one of the pixel rays.')
    return first + (last - first) * ((plane_y - first[:, 1]) / (last[:, 1] - first[:, 1]))[:, None]


def sample_guide(cdf, selection, jitter):
    index = np.searchsorted(cdf, selection, side='right')
    cells = np.column_stack(np.divmod(index, GUIDE_SIZE))
    cell_width = 2 / GUIDE_SIZE
    probability = np.diff(cdf, prepend=0)[index]
    return (cells + jitter) * cell_width - 1, probability / cell_width**2


def evaluate_draws(receivers, area, pdf, model, lower, upper):
    panel_xz = CENTER[[0, 2]] + HALF_EXTENT * area
    receiver_xz = receivers[:, [0, 2]]
    height = CENTER[1] - receivers[:, 1]
    slopes = (receiver_xz - panel_xz) / height[:, None]
    incidence = HALF_EXTENT**2 / (np.pi * (height * (1 + np.sum(slopes**2, axis=1)))**2)
    contribution = model(area, slopes) * (incidence / pdf)[:, None]
    crossing = receiver_xz + (panel_xz - receiver_xz) * ((lower[1] - receivers[:, 1]) / height)[:, None]
    visible = ~np.all((crossing >= lower[[0, 2]]) & (crossing <= upper[[0, 2]]), axis=1)
    return contribution, contribution * visible[:, None]


def measure_probe(panel, model, cdf, probe, camera, pixel, lower, upper, samples, index):
    rng = np.random.default_rng(np.random.SeedSequence([ORACLE_SEED, index]))
    receivers = sample_receiver_plane(camera, np.asarray(pixel), probe['point_world'][1],
                                      rng.random((ORACLE_DRAWS, 2)))
    jitter = rng.random((ORACLE_DRAWS, 2))
    guided_area, guided_pdf = sample_guide(cdf, rng.random(ORACLE_DRAWS), jitter)

    def reference(area, slopes):
        return structured_emission(panel, area, slopes)

    results = {}
    for name, area, pdf, emission in (('uniform', 2 * jitter - 1, UNIFORM_AREA_DENSITY, model),
                                       ('guided', guided_area, guided_pdf, model),
                                       ('reference', 2 * jitter - 1, UNIFORM_AREA_DENSITY, reference)):
        unoccluded, blocked = evaluate_draws(receivers, area, pdf, emission, lower, upper)
        error = blocked.std(axis=0, ddof=1) * np.sqrt(1 / ORACLE_DRAWS + 1 / samples)
        results[name] = dict(open_rgb=unoccluded.mean(axis=0).tolist(),
                             shadowed_rgb=blocked.mean(axis=0).tolist(), combined_standard_error_rgb=error.tolist())
    return results


def summarize_reconstruction(rows, dark):
    """Signed reconstruction differences and route error at each visibility stratum."""
    for row in rows:
        reference = np.asarray(row['cpu']['reference']['shadowed_rgb'])
        signal = np.linalg.norm(reference)
        reconstructed = np.asarray(row['cpu']['uniform']['shadowed_rgb'])
        delta = reconstructed - reference
        absolute = np.linalg.norm(delta)
        row['reconstruction'] = dict(signed_rgb_delta=delta.tolist(), absolute_rgb_l2_error=float(absolute),
                                     relative_rgb_l2_error=float(absolute / signal) if signal > dark else None)
    return [dict(distance=distance, stratum=stratum,
                 average_signed_rgb_delta=np.mean([row['reconstruction']['signed_rgb_delta'] for row in rows
                                                   if row['distance'] == distance and row['stratum'] == stratum],
                                                  axis=0).tolist())
            for distance in DISTANCES for stratum in STRATA]


def compare(room, wavelet, package, editor, sdk, output, samples):
    panel = Panel()
    validate_room(room, panel)
    sidecar = json.loads(package.with_suffix(package.suffix + '.resources.json').read_text())
    if sidecar['runtime_sha256'] != fingerprint(package):
        raise ValueError('The resource sidecar differs from the recorded render graph package.')
    source_model = decode_wavelet(wavelet.read_bytes())
    model = WarpedWaveletGrid(source_model.values.astype('<f2').astype('<f4'), source_model.warp)
    cdf = make_area_cdf(model).astype(np.float64)
    blocker = load_triangles(room).reshape(-1, 4, 4)[-2:, :3, :3].astype(np.float64)
    lower, upper = blocker.min(axis=(0, 1)), blocker.max(axis=(0, 1))
    probes = list(make_probes(lower, upper, 33))
    captures, host_checks, rows = {}, [], []
    for distance in DISTANCES:
        inputs = {name: read_routes(root, sidecar, distance, samples)
                  for name, root in (('editor', editor), ('sdk', sdk))}
        captures[distance] = {host: {name: entry[1] for name, entry in records.items()}
                              for host, records in inputs.items()}
        camera = inputs['editor']['uniform'][1]
        for name in CAPTURE_NAMES:
            left, first = inputs['editor'][name]
            right, second = inputs['sdk'][name]
            common_fields = [key for key in (*PAIR_MATCH, 'output_resource', 'accumulation_pass')
                             if key != 'scene_identity']
            if any(first[key] != second[key] for key in common_fields):
                raise ValueError(f'{distance}/{name}: Editor and SDK did not replay the same camera and route.')
            norm = np.linalg.norm(left)
            if norm == 0:
                raise ValueError(f'{distance}/{name}: unexpected black capture.')
            host_checks.append(dict(distance=distance, route=name,
                                    normalized_rgb_rmse=float(np.linalg.norm(left - right) / norm)))
        seen = set()
        for index, probe in enumerate(probes):
            if probe['distance'] != distance:
                continue
            x, y = project(probe['point_world'], camera)
            if (x, y) in seen:
                raise ValueError(f'{probe["id"]}: increase the capture size for distinct probes.')
            seen.add((x, y))
            measured = measure_probe(panel, model, cdf, probe, camera, (x, y), lower, upper, samples, index)
            rows.append(dict(probe, pixel=[x, y], cpu=measured,
                             native={host: {name: image[y, x].tolist() for name, (image, _) in entries.items()}
                                     for host, entries in inputs.items()}))
    peak = max(np.linalg.norm(row['cpu']['reference']['open_rgb']) for row in rows)
    failures, profiles, native_profiles = [], {}, {}
    strata = summarize_reconstruction(rows, peak * .001)
    for row in rows:
        for host, entries in row['native'].items():
            for name, rgb in entries.items():
                expected = row['cpu'][name]
                allowance = PIXEL_ABSOLUTE_FLOOR * peak + PIXEL_STANDARD_ERRORS * np.linalg.norm(
                    expected['combined_standard_error_rgb'])
                error = np.linalg.norm(np.asarray(rgb) - expected['shadowed_rgb'])
                if error > allowance:
                    failures.append(dict(host=host, route=name, probe=row['id'], error=float(error),
                                         allowance=float(allowance)))
    for distance in DISTANCES:
        selected = [row for row in rows if row['distance'] == distance]
        open_profiles = {name: np.array([row['cpu'][name]['open_rgb'] for row in selected])
                         for name in CAPTURE_NAMES}
        profiles[distance] = {name: penumbra(selected, np.array([row['cpu'][name]['shadowed_rgb']
                                                               for row in selected]), open_rgb, peak * .001)
                              for name, open_rgb in open_profiles.items()}
        native_profiles[distance] = {
            host: {name: penumbra(selected, np.array([row['native'][host][name] for row in selected]),
                                  open_rgb, peak * .001) for name, open_rgb in open_profiles.items()}
            for host in ('editor', 'sdk')}
    passed = not failures and all(check['normalized_rgb_rmse'] <= IMAGE_PARITY_LIMIT for check in host_checks)
    output.mkdir(parents=True, exist_ok=False)
    report = dict(passed=passed, fixture_sha256=panel.identity(), wavelet_sha256=fingerprint(wavelet),
                  samples=samples, captures=captures, probes=rows, strata=strata, profiles=profiles,
                  native_profiles=native_profiles,
                  host_checks=host_checks,
                  image_parity_limit=IMAGE_PARITY_LIMIT, pixel_parity_failures=failures,
                  uncertainty=dict(draws=ORACLE_DRAWS, seed=ORACLE_SEED, standard_errors=PIXEL_STANDARD_ERRORS,
                                   absolute_floor_peak_fraction=PIXEL_ABSOLUTE_FLOOR,
                                   scope='Independent CPU pixel jitter, area samples and rectangle visibility'))
    (output / 'report.json').write_text(json.dumps(report, indent=2, allow_nan=False) + '\n')
    return passed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('room', 'wavelet', 'package', 'editor', 'sdk', 'output'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--samples', type=int, default=512)
    args = parser.parse_args()
    if args.samples < 2:
        parser.error('--samples must be at least two')
    if not compare(args.room, args.wavelet, args.package, args.editor, args.sdk, args.output, args.samples):
        raise SystemExit('Native parity check failed. See the retained report.')


if __name__ == '__main__':
    main()
