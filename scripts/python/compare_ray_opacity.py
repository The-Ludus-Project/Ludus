#!/usr/bin/env python3
"""Recheck all before/after pairs from one native opacity benchmark."""
import argparse
import json
import math
from pathlib import Path
import statistics
import struct

from opacity_evidence import EXTENT, POLICY, SAMPLES, SCENES, TIMING_SAMPLES, read_panel, validate
from runtime_profile import percentile

PIXEL_BYTES = EXTENT * EXTENT * 4
# Mean RGB and committed count followed by compensation and an opaque history tag.
PIXEL = struct.Struct('<4f16x')


def read_values(directory, scene, suffix, encoding, count, hashes):
    path = directory / f'{scene}.{suffix}.bin'
    data = read_panel(path, hashes)
    record = struct.Struct(f'<{count}{encoding}')
    if len(data) != record.size:
        raise ValueError(f'{path}: expected {record.size} bytes, got {len(data)}')
    values = record.unpack(data)
    if any(not math.isfinite(value) or value / 1e6 <= 0 for value in values):
        raise ValueError(f'{path}: expected finite positive nanoseconds')
    return values


def summarize(directories, scene, suffix, encoding, count, hashes):
    runs = [read_values(directory, scene, suffix, encoding, count, hashes) for directory in directories]
    pooled = [value for run in runs for value in run]
    summary = {
        'median_ms': statistics.median(pooled) / 1e6,
        'run_medians_ms': [statistics.median(run) / 1e6 for run in runs],
    }
    # Thanks to Billy Khan and Matt Stack, A Beautiful Hell: Path Tracing in DOOM The Dark Ages,
    # GPC 2025, slides 44–51 (https://graphicsprogrammingconference.com/archive/2025/).
    # Check the warm frame budget with Ludus's nearest-rank p95. Setup has just one interval per scene per run.
    if suffix in ('gpu', 'wall'):
        summary['p95_ms'] = percentile(pooled, 0.95) / 1e6
        summary['run_p95_ms'] = [percentile(run, 0.95) / 1e6 for run in runs]
    return summary


def pixels(directory, scene, hashes):
    path = directory / f'{scene}.linear.bin'
    data = read_panel(path, hashes)
    if len(data) != PIXEL_BYTES // 4 * PIXEL.size:
        raise ValueError(f'{path}: invalid raw accumulation extent')
    for index, (red, green, blue, count) in enumerate(PIXEL.iter_unpack(data)):
        if count != SAMPLES:
            raise ValueError(f'{path}: expected {SAMPLES} committed samples at pixel {index}, got {count}')
        if not (math.isfinite(red) and math.isfinite(green) and math.isfinite(blue)):
            raise ValueError(f'{path}: nonfinite raw RGB at pixel {index}')
        yield red, green, blue


def differences(original, changed, scene, hashes):
    first, second = [read_panel(directory / f'{scene}.rgba', hashes) for directory in (original, changed)]
    if len(first) != PIXEL_BYTES or len(second) != PIXEL_BYTES:
        raise ValueError(f'{scene}: images must contain {PIXEL_BYTES} RGBA8 bytes')
    result = {'maximum_channel_difference': 0, 'changed_channels': 0}
    if first != second:
        result['maximum_channel_difference'] = max(abs(a - b) for a, b in zip(first, second))
        result['changed_channels'] = sum(a != b for a, b in zip(first, second))
    if hashes is None:
        return result
    squared = signed = maximum = 0.0
    outside = 0
    for left, right in zip(pixels(original, scene, hashes), pixels(changed, scene, hashes), strict=True):
        for a, b in zip(left, right):
            delta = b - a
            squared += delta * delta
            signed += delta
            maximum = max(maximum, abs(delta))
            if abs(delta) > POLICY['linear_absolute'] + POLICY['linear_relative'] * abs(a):
                outside += 1
    channels = PIXEL_BYTES // 4 * 3
    result['linear'] = {'maximum_absolute_error': maximum, 'rmse': math.sqrt(squared / channels),
                        'mean_signed_error': signed / channels, 'outside_tolerance': outside}
    return result


def quality_failed(report):
    return any(pair['maximum_channel_difference'] > POLICY['max_display_delta']
               or pair.get('linear', {}).get('outside_tolerance', 0)
               for scene in SCENES for pair in report[scene]['quality'])


def decide(report):
    if quality_failed(report):
        return 'Retain baseline: display or linear quality failed.'
    # Use independent runs, not the 40 correlated frames, as repetitions.
    # Both the typical and tail gain must clear the worst control variation.
    passed = True
    mixed = report['mixed']['gpu']
    controls = {}
    report['mixed']['controls'] = controls
    for metric in ('run_medians_ms', 'run_p95_ms'):
        threshold = POLICY['minimum_gpu_ratio']
        for scene in SCENES:
            gpu = report[scene]['gpu']
            for other in ('control', 'after') if scene in ('empty', 'masked') else ('control',):
                for a, b in zip(gpu['before'][metric], gpu[other][metric]):
                    threshold = max(threshold, a / b, b / a)
        ratios = [a / b for a, b in zip(mixed['before'][metric], mixed['after'][metric])]
        controls[metric] = {
            'required_ratio_exclusive': threshold, 'paired_ratios': ratios,
        }
        if min(ratios) <= threshold:
            passed = False
    if not passed:
        return 'Retain baseline: mixed gain did not clear the threshold and control noise in both orders.'
    mixed['speedup'] = statistics.median(controls['run_medians_ms']['paired_ratios'])
    return 'Mixed GPU gain cleared the declared quality, order and noise checks.'


def compare(before, after, *, legacy=False):
    if not before or len(before) != len(after):
        raise ValueError('Supply the same positive number of before and after runs')
    groups = {'before': before, 'after': after}
    hashes = None if legacy else validate(before, after)
    if not legacy:
        groups['control'] = [path.with_name(f'control-{n}') for n, path in enumerate(before, start=1)]
    results = {}
    for scene in SCENES:
        quality = []
        for index, original in enumerate(before):
            for name in ('after',) if legacy else ('after', 'control'):
                quality.append({'run': index + 1, 'against': name,
                                **differences(original, groups[name][index], scene, hashes)})
        entry = {'quality': quality}
        if not legacy:
            for suffix, encoding, count in (('gpu', 'd', TIMING_SAMPLES), ('wall', 'Q', TIMING_SAMPLES),
                                            ('setup', 'Q', 1)):
                entry[suffix] = {name: summarize(paths, scene, suffix, encoding, count, hashes)
                                 for name, paths in groups.items()}
        results[scene] = entry
    results['decision'] = ('Legacy display only: no raw equivalence or timing claim.' if legacy else decide(results))
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--before', nargs='+', type=Path, required=True)
    parser.add_argument('--after', nargs='+', type=Path, required=True)
    parser.add_argument('--legacy-display-only', action='store_true', help='Compare only historical RGBA8 panels')
    options = parser.parse_args()
    try:
        results = compare(options.before, options.after, legacy=options.legacy_display_only)
        print(json.dumps(results, indent=2, allow_nan=False))
    except (ValueError, OSError) as error:
        parser.error(f'{error}. Recapture a complete measurement or use --legacy-display-only for historical images.')
    return int(quality_failed(results))


if __name__ == '__main__':
    raise SystemExit(main())
