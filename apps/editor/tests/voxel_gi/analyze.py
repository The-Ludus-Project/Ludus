"""Check the V7 replay against the predeclared voxel-worlds.md contract. Requires NumPy."""

import argparse
import json
from pathlib import Path

import numpy as np

WIDTH, HEIGHT = 160, 96
HOLDS = (40, 1, 1, 1, 40, 40, 40)
FRAME_MS = 8.33
HISTORY_BYTES = 8 * 1024**2
BIAS_LIMIT = 0.05
CONVERGENCE_LIMIT = 0.05
VARIANTS = ('baseline', 'history', 'guided')
PIXEL = np.dtype([('rgb', '<f4', 3), ('flags', '<u4')])


def read(directory, variant, surface):
    prefix = directory / variant / surface
    report = json.loads(prefix.with_suffix('.json').read_text())
    records = report['frames']
    states = [r['state'] for r in records]
    holds = (128,) * len(HOLDS) if variant == 'reference' else HOLDS
    if states != np.repeat(np.arange(len(holds)), holds).tolist():
        raise ValueError(f'{prefix}: incomplete or out-of-order replay')
    if (report['width'], report['height']) != (WIDTH, HEIGHT):
        raise ValueError(f'{prefix}: unexpected extent')
    pixels = np.memmap(prefix.with_suffix('.bin'), dtype=PIXEL, mode='r').reshape(len(states), HEIGHT, WIDTH)
    if not np.isfinite(pixels['rgb']).all() or not np.isin(pixels['flags'], [0, 1, 2, 5, 6]).all():
        raise ValueError(f'{prefix}: nonfinite radiance or failed shader query')
    if np.any(pixels['rgb'] < -1e-6):
        raise ValueError(f'{prefix}: negative radiance')
    return report, pixels


def rms(values):
    return float(np.sqrt(np.mean(np.square(values), dtype=np.float64)))


def reference(directory):
    report, pixels = read(directory, 'reference', 'world')
    blocks = pixels.reshape(len(HOLDS), 2, -1, HEIGHT, WIDTH)
    means = blocks['rgb'].mean(axis=2, dtype=np.float64)
    expected = means.mean(axis=1)
    convergence = []
    parity = []
    for state, (first, second) in enumerate(means):
        if not np.all(blocks['flags'][state] == blocks['flags'][state, 0, 0]):
            raise ValueError(f'State {state}: unstable reference coverage or shadow mask')
        if np.array_equal(first, second):
            raise ValueError(f'State {state}: reference sequence repeated')
        scale = rms(expected[state])
        if scale == 0 or rms(first - second) > CONVERGENCE_LIMIT * scale:
            raise ValueError(f'State {state} needs more reference samples. Half RMS {rms(first-second)}, scale {scale}')
        probes = np.array(report['oracle'][state])
        cpu = probes[:, 2:]
        gpu = expected[state, probes[:, 1].astype(int), probes[:, 0].astype(int)]
        if rms(cpu) == 0 or rms(cpu - gpu) > CONVERGENCE_LIMIT * rms(cpu):
            raise ValueError(f'State {state}: CPU/GPU mismatch {rms(cpu - gpu)} against {rms(cpu)}')
        parity.append(rms(cpu - gpu) / rms(cpu))
        convergence.append(rms(first - second) / scale)
    if any(np.array_equal(a, b) for a, b in zip(expected, expected[1:])):
        raise ValueError('Camera, sun or grid edit left the reference unchanged')
    return report['adapter'], expected, blocks['flags'][:, 0, 0], convergence, parity


def measure(rgb, expected, shadow):
    error = rgb - expected
    squared = np.sum(error**2, axis=(0, 1, 2))
    if squared.sum() <= 0 or expected.sum() <= 0 or expected[shadow].sum() <= 0:
        raise ValueError('Replay has no signal, error or shadow region')
    return dict(rmse=rms(error), flicker=rms(np.diff(error, axis=0)),
                bias=float(error.sum() / expected.sum()),
                shadow_bias=float(error[shadow].sum() / expected[shadow].sum()),
                emitter_fraction=float(squared[2] / squared.sum()))


def timing(records):
    names = records[0]['names']
    if not names or any(r['names'] != names or len(r['passes_ns']) != len(names) for r in records):
        raise ValueError('Physical passes differ across frames')
    samples = np.array([[r['frame_ns'], *r['passes_ns']] for r in records]) / 1e6
    if not np.isfinite(samples).all() or np.any(samples < 0) or np.any(samples[:, 0] <= 0):
        raise ValueError('Invalid GPU timing')
    return [dict(name=name, median_ms=float(np.median(column)), p95_ms=float(np.percentile(column, 95)))
            for name, column in zip(['frame', *names], samples.T)]


def improves(candidate, control):
    return (candidate['history_bytes'] <= HISTORY_BYTES and candidate['timings'][0]['p95_ms'] <= FRAME_MS
            and candidate['rmse'] < control['rmse'] and candidate['flicker'] < control['flicker']
            and max(abs(candidate['bias']), abs(candidate['shadow_bias'])) < BIAS_LIMIT)


def analyze(directory):
    adapter, expected, flags, convergence, parity = reference(directory)
    states = np.repeat(np.arange(len(HOLDS)), HOLDS)
    result = dict(adapter=adapter, relative_half_error=convergence, relative_cpu_error=parity)
    for surface in ('world', 'play'):
        rows = {}
        for variant in VARIANTS:
            report, pixels = read(directory, variant, surface)
            if report['adapter'] != adapter or not np.array_equal(pixels['flags'] & 4, flags[states] & 4):
                raise ValueError(f'{surface}/{variant}: adapter or shadow mask changed')
            if not np.array_equal(pixels['flags'] != 0, flags[states] != 0):
                raise ValueError(f'{surface}/{variant}: primary coverage changed')
            generated = np.count_nonzero(pixels['flags'] & 1)
            visible = np.count_nonzero(pixels['flags'])
            if generated == 0 or (generated < visible) != (variant == 'guided'):
                raise ValueError(f'{surface}/{variant}: sample gate did not run as expected')
            row = measure(pixels['rgb'], expected[states], (pixels['flags'] & 4) != 0)
            row.update(history_bytes=report['history_bytes'], generated_fraction=generated / visible,
                       timings=timing(report['frames']))
            if surface == 'play' and not any(t['name'] == 'Play composite' for t in row['timings']):
                raise ValueError(f'{surface}/{variant}: missing presentation timing')
            rows[variant] = row
        result[surface] = rows
    result['needs_emitter_proposals'] = any(result[s]['baseline']['emitter_fraction'] > 0.5 for s in ('world', 'play'))
    result['adopt'] = 'baseline'
    for candidate, control in (('history', 'baseline'), ('guided', 'history')):
        if not all(improves(result[s][candidate], result[s][control]) for s in ('world', 'play')):
            break
        result['adopt'] = candidate
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    print(json.dumps(analyze(parser.parse_args().directory), indent=2, allow_nan=False))
