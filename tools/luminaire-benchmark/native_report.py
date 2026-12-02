#!/usr/bin/env python3
"""Compare complete native World graph captures at predeclared raw-linear probes."""
import argparse
import json
import sys
from pathlib import Path

import numpy as np

from benchmark import ROOT
from qualify_room import DISTANCES, fingerprint, paired_report, penumbra

sys.path.insert(0, str(ROOT / 'scripts/python'))
from capture_hdr import decode  # noqa: E402

IDENTITY = ('sha256', 'scene_identity', 'package_identity', 'output_resource', 'accumulation_pass')
PAIR_MATCH = ('width', 'height', 'scene_identity', 'scene_revision', 'target_samples', 'world_to_clip',
              'camera_position', 'orthographic', 'reverse_depth', 'infinite_far')


def read_capture(root, spec):
    path = (root / spec['path']).resolve()
    metadata, pixels = decode(path.read_bytes())
    if metadata.get('kind') != 'render_graph' or metadata['partial'] or metadata['failed']:
        raise ValueError(f'{path}: expected a complete LURGCAP World graph capture.')
    if not all(int(metadata[field], 16) for field in ('package_identity', 'scene_identity')):
        raise ValueError(f'{path}: the graph package and frozen World must have known identities.')
    for field in IDENTITY:
        if metadata[field] != spec[field]:
            raise ValueError(f'{path}: capture {field} differs from its manifest.')
    if (metadata['minimum_samples'] != metadata['target_samples'] or
            metadata['maximum_samples'] != metadata['target_samples'] or
            metadata['submitted_samples'] != metadata['target_samples']):
        raise ValueError(f'{path}: sample budget differs from the committed pixels.')
    for field in ('world_to_clip', 'camera_position'):
        if not np.all(np.isfinite(metadata[field])):
            raise ValueError(f'{path}: camera contains nonfinite values.')
    image = np.asarray(pixels, dtype=np.float64).reshape(metadata['height'], metadata['width'], 4)[:, :, :3]
    return image, dict(path=str(path), **metadata)


def project(point, meta):
    matrix = np.array(meta['world_to_clip']).reshape(4, 4).T
    clip = matrix @ np.append(point, 1)
    if clip[3] <= 0 or not 0 <= clip[2] <= clip[3]:
        raise ValueError('Probe falls outside the front and back clipping planes.')
    ndc = clip[:2] / clip[3]
    pixel = (ndc * [.5, -.5] + .5) * [meta['width'], meta['height']]
    if not (0 <= pixel[0] < meta['width'] and 0 <= pixel[1] < meta['height']):
        raise ValueError('Probe falls outside the capture extent.')
    return np.floor(pixel).astype(int).tolist()


def compare(manifest, output):
    plan = json.loads(manifest.read_text())
    profile_path = (manifest.parent / plan['quadrature_report']).resolve()
    if fingerprint(profile_path) != plan['quadrature_sha256']:
        raise ValueError('Quadrature report SHA-256 differs from the manifest.')
    profile = json.loads(profile_path.read_text())
    if not profile['reference_converged'] or profile['fixture_sha256'] != plan['fixture_sha256']:
        raise ValueError('Quadrature evidence must be converged and match the declared panel.')
    raw_path = profile_path.with_name('raw.npz')
    if fingerprint(raw_path) != profile['raw_sha256']:
        raise ValueError('Quadrature arrays differ from the quadrature report.')
    with np.load(raw_path, allow_pickle=False) as raw:
        reference, sensitivity, open_reference = (raw[key] for key in
                                                  ('reference', 'reference_sensitivity', 'open_reference'))
    probes = [dict(probe) for probe in profile['probes']]
    if set(plan['captures']) != DISTANCES.keys():
        raise ValueError('One matched native capture pair is required for each declared distance.')
    if plan['target_samples'] < 2:
        raise ValueError('Declare a native budget of at least two samples per pixel.')
    limit = plan['absolute_regression_limit']
    dark = plan['dark_reference_floor']
    if any(not np.isfinite(value) or value <= 0 for value in (limit, dark)):
        raise ValueError('Declare finite, positive thresholds for dark and regression error.')
    if not plan['uncertainty_source'].strip():
        raise ValueError('Explain the source of the per-probe uncertainty in the manifest.')
    results = {name: np.zeros_like(reference) for name in ('baseline', 'candidate')}
    all_uncertainty = np.array(sensitivity)
    identities = {}
    for distance, captures in plan['captures'].items():
        base, base_info = read_capture(manifest.parent, captures['baseline'])
        candidate, candidate_info = read_capture(manifest.parent, captures['candidate'])
        if any(base_info[field] != candidate_info[field] for field in PAIR_MATCH):
            raise ValueError(f'{distance}: captures differ in World, camera, extent or sampling budget.')
        if base_info['target_samples'] != plan['target_samples']:
            raise ValueError(f'{distance}: native budget differs from the manifest.')
        if base_info['sha256'] == candidate_info['sha256']:
            raise ValueError(f'{distance}: baseline and candidate use the same capture.')
        if (base_info['package_identity'], base_info['output_resource']) == (
                candidate_info['package_identity'], candidate_info['output_resource']):
            raise ValueError(f'{distance}: baseline and candidate use the same graph route.')
        identities[distance] = dict(baseline=base_info, candidate=candidate_info)
        seen_pixels = set()
        for index, probe in enumerate(probes):
            if probe['distance'] != distance:
                continue
            x, y = project(probe['point_world'], base_info)
            if (x, y) in seen_pixels:
                raise ValueError(f'{probe["id"]}: increase capture resolution to give each probe a distinct pixel.')
            seen_pixels.add((x, y))
            tolerance = np.asarray(plan['additional_uncertainty_rgb'][probe['id']], dtype=np.float64)
            if tolerance.shape != (3,) or not np.all(np.isfinite(tolerance) & (tolerance >= 0)):
                raise ValueError(f'{probe["id"]}: invalid uncertainty for subpixel or run-to-run variation.')
            all_uncertainty[index] += tolerance
            probe.update(pixel=[x, y], captures={name: info['sha256'] for name, info in identities[distance].items()})
            results['baseline'][index], results['candidate'][index] = base[y, x], candidate[y, x]
    pair = paired_report(probes, reference, all_uncertainty, results['baseline'], results['candidate'],
                         dark=dark, limit=limit)
    parity_relative = plan['parity_relative_limit']
    if not np.isfinite(parity_relative) or parity_relative <= 0:
        raise ValueError('Declare a finite, positive native parity tolerance.')
    parity_absolute = plan['parity_absolute_limit']
    if not np.isfinite(parity_absolute) or parity_absolute <= 0:
        raise ValueError('Declare a finite, positive native absolute parity tolerance.')
    reference_norm = np.linalg.norm(reference, axis=1)
    allowance = np.linalg.norm(all_uncertainty, axis=1) + np.where(reference_norm > dark,
                                                                   parity_relative * reference_norm,
                                                                   parity_absolute)
    for index, row in enumerate(pair['probes']):
        row['parity_allowance'] = float(allowance[index])
        row['parity_failed'] = [name for name in results if row[name + '_absolute_error'] > allowance[index]]
    profiles = {}
    for distance in DISTANCES:
        selected = np.array([probe['distance'] == distance for probe in probes])
        distance_probes = [p for p in probes if p['distance'] == distance]
        profiles[distance] = {
            name: penumbra(distance_probes, image[selected], open_reference[selected], dark)
            for name, image in dict(reference=reference, **results).items()}
    report = dict(schema=1, captures=identities, matched_spp=plan['target_samples'], **pair, profiles=profiles,
                  parity_failed_probes=[p['id'] for p in pair['probes'] if p['parity_failed']],
                  uncertainty_source=plan['uncertainty_source'],
                  quadrature_sensitivity_source=profile['reference_sensitivity_source'],
                  quadrature_report=str(profile_path), quadrature_sha256=plan['quadrature_sha256'],
                  manifest_sha256=fingerprint(manifest))
    output.mkdir(parents=True, exist_ok=False)
    (output / 'native-report.json').write_text(json.dumps(report, indent=2, allow_nan=False) + '\n')
    return not report['parity_failed_probes'] and not any(row['regressed_probes'] for row in pair['strata'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument('--manifest', type=Path)
    choice.add_argument('--describe', type=Path, metavar='CAPTURE')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    if args.describe is not None:
        metadata, _ = decode(args.describe.read_bytes(), keep_pixels=False)
        if metadata.get('kind') != 'render_graph':
            parser.error('Expected a LURGCAP World graph capture.')
        print(json.dumps(dict(path=str(args.describe), **metadata), indent=2))
        return
    if args.output is None:
        parser.error('--manifest requires --output.')
    if not compare(args.manifest, args.output):
        raise SystemExit('Some native probes failed parity or regressed. The raw report is preserved.')


if __name__ == '__main__':
    main()
