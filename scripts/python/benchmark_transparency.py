#!/usr/bin/env python3
"""Crossing Sheets. Feed analytic planes to native raster and audit every pixel independently."""
import argparse
from dataclasses import dataclass
from functools import lru_cache
import json
import math
from pathlib import Path
import re
import struct
import subprocess
import tempfile
from statistics import fmean, pvariance

import transparency_controls as controls

LAYOUT = Path(__file__).resolve().parents[2] / 'modules/graphics/renderer/tests/transparency_layout.h'
WIRE = {key: int(value) for key, value in re.findall(r'#define TRIAL_(\w+) (\d+)', LAYOUT.read_text())}
WIDTH, HEIGHT = WIRE['WIDTH'], WIRE['HEIGHT']
BLACK = (0., 0., 0.)
BLOCKER = (44, 8, 52, 42)
OPAQUE = (0.125, 0.25, 0.125)
BLOCKER_DEPTH = 3
MAX_ERROR, MAX_MS, MAX_BYTES = 0.002, 1., 768 * 1024
COVERAGE = ('coverage', 'independent', 'shared', 'stratified')
DIRECT = ('object', *COVERAGE)
CAPS = tuple(range(1, WIRE['MAX_CAP'] + 1))
VECTOR = struct.Struct('<4f')


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


@dataclass(frozen=True)
class Sheet:
    rectangle: tuple
    z: float
    color: tuple  # premultiplied RGBA
    slope: float = 0.


def sheets(frame=0):
    # Stable array indices are front tie keys. Frame 1 moves the second pile by
    # one column and pulls the bright sheet forward. Frame 2 is a cut.
    shift = (0, 1, -42)[frame]
    result = [
        Sheet((8, 4, 88, 40), 2 - frame / 4, (.5, 0, 0, .5), 1/16),
        Sheet((8, 4, 88, 40), 8 + frame / 4, (0, 0, .5, .5), -1/16),
        Sheet((8, 44, 32, 52), 4, (.5, 0, 0, .5)),
        Sheet((20, 44, 40, 52), 4, (0, 0, .5, .5)),
    ]
    for left, top in ((17, 8), (70 + shift, 24)):
        for rank in range(8):
            color = ((.125, 0, 0, .125), (0, .25, 0, .25), (0, 0, .125, .125))[rank % 3]
            z = 2 + rank / 2
            if rank == 1:
                z = 2 + 1/1024
            if rank == 0 and top == 8:
                color = (0, 255/256, 0, 255/256)
            result.append(Sheet((left, top, left + 4, top + 8), z, color))
        result.append(Sheet((left + 1, top, left + 2, top + 8), (12, 3, 1)[frame], (4, 2, 0, .5)))
    # Equal-alpha RGB tails with identical near layers, opposite depth orders.
    pale = (1/16, 1/16, 1/16, 1/16)
    for z in (1, 2, 3):
        result.append(Sheet((56, 44, 72, 52), z, pale))
    for i, color in enumerate(((.5, 0, 0, .5), (0, .5, 0, .5), (0, 0, .5, .5))):
        result.append(Sheet((56, 44, 64, 52), 5 + 4*i, color))
        result.append(Sheet((64, 44, 72, 52), 13 - 4*i, color))
    return tuple(result)


def inside(rectangle, x, y):
    left, top, right, bottom = rectangle
    return left <= x < right and top <= y < bottom


def fragments(scene, x, y):
    # Gribble, Naveros and Kerzner, Multi-Hit Ray Traversal, JCGT 3(1), §3.2,
    # https://jcgt.org/published/0003/01/01/. Enumerate at the original center
    # to avoid stepping past a coplanar hit. The GPU does its own coverage test.
    x, y = x + .5, y + .5
    blocked = inside(BLOCKER, x, y)
    hits = []
    for identity, sheet in enumerate(scene):
        depth = sheet.z + sheet.slope * x
        if inside(sheet.rectangle, x, y) and (not blocked or depth < BLOCKER_DEPTH):
            hits.append((depth, identity, sheet.color))
    return sorted(hits), OPAQUE if blocked else BLACK


def over(colors, background=BLACK):
    rgb = [0., 0., 0.]
    transmission = 1.
    for color in colors:
        for channel in range(3):
            rgb[channel] += transmission * color[channel]
        transmission *= 1 - color[3]
    return tuple(value + transmission * base for value, base in zip(rgb, background)), transmission


def error(a, b):
    return max(abs(x - y) for x, y in zip(a, b, strict=True))


@lru_cache(maxsize=6)
def oracle(scene, width, height):
    result = []
    for y in range(height):
        for x in range(width):
            hits, background = fragments(scene, x, y)
            rgb, transmission = over((hit[2] for hit in hits), background)
            result.append((hits, background, rgb, transmission))
    return result


def submission(scene, permutation):
    order = sorted(range(len(scene)), key=lambda i: (scene[i].z + scene[i].slope * WIDTH/2, i), reverse=True)
    return (order, order[::-1], order[1::2] + order[::2])[permutation]


def encode(scene, width, height, method, cap, order, seed=0, samples=0):
    require(sorted(order) == list(range(len(scene))), 'submission is not a permutation')
    data = [VECTOR.pack(width, height, len(scene), cap), VECTOR.pack(WIRE[method.upper()], BLOCKER_DEPTH, seed, samples),
            VECTOR.pack(*BLOCKER), VECTOR.pack(*OPAQUE, 1)]
    for sheet, identity in zip(scene, order):
        data.extend((VECTOR.pack(*sheet.rectangle), VECTOR.pack(sheet.z, sheet.slope, 0, identity),
                     VECTOR.pack(*sheet.color)))
    return b''.join(data)


def allocate(counts, cap, method):
    """Independent tile allocation by sorting requests, including oversubscribed tiles."""
    if method in ('pool', 'variable'):
        requests = [(i, rank) for i, n in enumerate(counts) for rank in range(n)]
        if method == 'variable':
            requests.sort(key=lambda pair: pair[::-1])
        result = [0] * len(counts)
        for i, _ in requests[:len(counts) * cap]:
            result[i] += 1
        return result
    limit = cap - WIRE['AGGREGATE_WORDS'] if method in ('tail', 'weighted', 'moments') else cap
    return [min(n, limit) for n in counts]


def expected_ids(hits, order, method, keep):
    if method == 'pool':
        # A saturated tile takes the submitted prefix, then sorts the captured records.
        present = {hit[1] for hit in hits}
        prefix = set([i for i in order if i in present][:keep])
        return tuple(i for _, i, _ in hits if i in prefix)
    if method in DIRECT:
        present = {hit[1] for hit in hits}
        return tuple(i for i in reversed(order) if i in present)
    return tuple(hit[1] for hit in hits[:keep])


def audit(scene, width, height, order, method, cap, raw, display, scratch, samples=0):
    reference = oracle(scene, width, height)
    tile = WIRE['TILE_WIDTH']
    control_words = len(reference) * WIRE['CONTROL_WORDS']
    require(len(raw) == len(reference) and len(display) == len(reference) * 4, 'incomplete image')
    if method not in DIRECT:
        require(len(scratch) == control_words + len(reference) * cap, 'scratch size mismatch')
    regions = {name: [0, 0, 0.] for name in ('pile1', 'pile2', 'elsewhere')}
    ids = []
    residuals = []
    max_moment_error = max_transmission_error = 0.
    background_error = 0.
    reconstruction = quantization = 0.
    overflow = 0
    for start in range(0, len(reference), tile):
        lengths = allocate([len(row[0]) for row in reference[start:start + tile]], cap - samples, method)
        offset = control_words + start * cap
        for lane, keep in enumerate(lengths):
            pixel = start + lane
            hits, background, exact, transmission = reference[pixel]
            selected = expected_ids(hits, order, method, keep)
            ids.append(selected)
            rgb = raw[pixel][:3]
            require(all(math.isfinite(v) for v in rgb) and raw[pixel][3] == 1, f'invalid pixel {pixel}')
            mapped = tuple(v / (1 + v) for v in rgb)
            require(error(mapped, [v/255 for v in display[pixel*4:pixel*4+3]]) <= 1/255,
                    f'display differs from one tone map at {pixel}')
            if method not in DIRECT:
                index = pixel * WIRE['CONTROL_WORDS']
                require(scratch[index:index+3] == (len(hits), offset, keep), f'count/range mismatch at {pixel}')
                require(scratch[offset:offset+keep] == selected, f'wrong retained IDs at {pixel}')
                if method in ('moments', 'weighted', 'tail'):
                    aggregate = offset + cap - WIRE['AGGREGATE_WORDS']
                    values = struct.unpack('<5f', struct.pack('<5I', *scratch[aggregate:aggregate+5]))
                    require(all(math.isfinite(v) for v in values), f'invalid aggregate at {pixel}')
                    if method == 'moments':
                        moments = controls.power_moments(hits)
                        front, storage = controls.transmittance_errors(hits, moments, values)
                        reconstruction = max(reconstruction, front)
                        quantization = max(quantization, storage)
                        max_moment_error = max(max_moment_error, error(values, moments))
                        estimated = math.exp(-values[-1])
                    else:
                        tail = hits[keep:]
                        sums = [math.fsum(color[c] * (2 - depth/16) for depth, _, color in tail)
                                for c in range(4)]
                        require(error(sums, values[:4]) < 1e-5, f'weighted sum differs at {pixel}')
                        estimated = values[-1] * math.prod(1 - scene[i].color[3] for i in selected)
                    max_transmission_error = max(max_transmission_error, abs(estimated - transmission))
                offset += keep if method in ('pool', 'variable') else cap
            lost = len(hits) - len(selected) if method not in ('weighted', 'moments') else 0
            overflow += lost
            if method in ('fixed', 'pool', 'variable'):
                background_error = max(background_error, abs(transmission - math.prod(
                    1 - scene[i].color[3] for i in selected)))
            if method == 'layered':
                # Each stochastic slot stores the closest covered tail ID or the background sentinel.
                end = offset
                winners = scratch[end-samples:end]
                allowed = {identity for _, identity, _ in hits[keep:]} | {len(scene)}
                require(set(winners) <= allowed, f'non-tail winner at {pixel}')
                def radiance(identity, channel):
                    if identity == len(scene):
                        return background[channel]
                    color = scene[identity].color
                    return color[channel] / color[3]
                background = tuple(fmean(radiance(i, c) for i in winners) for c in range(3))
                ids[-1] += winners
            if method not in ('weighted', 'moments', 'tail', *COVERAGE) or not hits or (method == 'tail' and not lost):
                expected, _ = over((scene[i].color for i in selected), background)
                # Vulkan FP16 attachment conversion can truncate one ULP. Keep the qualification
                # metric against unrounded RGB separate from this storage consistency check.
                tolerance = 0.008 if method == 'object' else max(2**-24, 2**(math.frexp(max(expected))[1] - 11))
                require(error(rgb, expected) <= tolerance,
                        f'{method} pixel {pixel} got {rgb}, expected {expected} from {selected}')
            region = regions[('pile1' if pixel // width < 20 else 'pile2') if len(hits) > 6 else 'elsewhere']
            region[0] += 1
            region[1] += int(lost > 0)
            region[2] = max(region[2], error(rgb, exact))
            residuals.append(tuple(v - e for v, e in zip(rgb, exact)))
        require(offset <= control_words + (start + tile) * cap, 'tile exhausted its allocation')
    require(max_transmission_error < 1e-5 and max_moment_error < 1e-4, 'aggregate differs from oracle')
    return dict(front_reconstruction=reconstruction, front_quantization=quantization,
                max_rgb=max(r[2] for r in regions.values()), overflow=overflow, regions=regions,
                energy_bias=math.fsum(sum(row) for row in residuals) / (3 * len(reference)),
                transmittance_error=max(background_error, max_transmission_error), moment_storage_error=max_moment_error), ids, residuals


def run(executable, method, cap, frame=0, permutation=0, width=WIDTH, height=HEIGHT, empty=False, seed=0, custom=None, samples=0):
    scene = custom if custom is not None else (() if empty else sheets(frame))
    order = submission(scene, permutation)
    with tempfile.TemporaryDirectory(dir=executable.parent) as directory:
        root = Path(directory)
        (root / 'scene.bin').write_bytes(encode(scene, width, height, method, cap, order, seed, samples))
        process = subprocess.run([executable, '[.transparency]'], cwd=root, text=True,
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
        require(process.returncode == 0 and (root / 'raw.bin').exists(), process.stdout)
        raw = list(VECTOR.iter_unpack((root / 'raw.bin').read_bytes()))
        display = (root / 'display.bin').read_bytes()
        scratch = ()
        if method not in DIRECT:
            data = (root / 'scratch.bin').read_bytes()
            scratch = struct.unpack(f'<{len(data)//4}I', data)
        result, ids, residuals = audit(scene, width, height, order, method, cap, raw, display, scratch, samples)
        result['adapter'] = (root / 'adapter.bin').read_bytes().partition(b'\0')[0].decode()
        result['peak_bytes'], = struct.unpack('<Q', (root / 'peak.bin').read_bytes())
        timings = list(struct.iter_unpack(f"<{WIRE['MAX_PASSES'] + 1}d", (root / 'times.bin').read_bytes()))
        stages = ['frame']
        if method in ('pool', 'variable'):
            stages.append('count')
        stages.append(method if method in DIRECT else 'build')
        if method == 'pool':
            stages.append('sort')
        if method not in DIRECT:
            stages.append('resolve')
        stages.append('display')
        require(len(timings) == WIRE['FRAMES'] and all(math.isfinite(v) and v > 0 for row in timings
                                            for v in row[:len(stages)]), 'missing GPU timestamps')
        result['p95_ms'] = {name: sorted(row[i] for row in timings)[math.ceil(.95 * len(timings))-1] / 1e6
                            for i, name in enumerate(stages)}
        result['passes'] = (result['max_rgb'] <= MAX_ERROR and result['peak_bytes'] <= MAX_BYTES
                            and result['p95_ms']['frame'] <= MAX_MS)
        return result, ids, residuals


def difference(first, second):
    return max(error(a, b) for a, b in zip(first, second, strict=True))


def measure_coverage(executable):
    # Same pixel addresses for all seeds and permutations. Separate exact ties from
    # the sloping sheets. Native A2C is a deterministic backend-mask control.
    groups = {'crossing': [18 * WIDTH + x for x in range(8, 88) if not 44 <= x < 52],
              'tie': [46 * WIDTH + x for x in range(20, 32)],
              'deep': [y * WIDTH + x for y in range(24, 32) for x in range(70, 74)]}
    results = {}
    for method in COVERAGE:
        print(method, flush=True)
        baseline, _, first = run(executable, method, 4)
        reverse = run(executable, method, 4, permutation=1)[2]
        moved = run(executable, method, 4, frame=1)[2]
        seeded = [first]
        if method != 'coverage':
            for seed in range(1, 16):
                seeded.append(run(executable, method, 4, seed=seed)[2])
        baseline['seeds'] = len(seeded)
        for name, pixels in groups.items():
            channels = [[values[p][c] for values in seeded] for p in pixels for c in range(3)]
            baseline[name] = dict(max_mean_bias=max(abs(fmean(row)) for row in channels),
                                  mean_variance=fmean(pvariance(row) for row in channels),
                                  motion=max(error(first[p], moved[p]) for p in pixels),
                                  reversal=max(error(first[p], reverse[p]) for p in pixels))
        results[method] = baseline
        # Stair-stepped diagonal with a smooth eight-column alpha ramp over
        # constant-alpha sheets. Keep the same 4x sample positions across variants.
        previous = {}
        for step in (0, 1):
            ramp = [Sheet((8, 4, 24, 32), z, (0, .25, 0, .25)) for z in (3, 5)]
            for i in range(8):
                alpha = (i+1)/8
                ramp.append(Sheet((8+i, 4+i+step, 9+i, 32), 2, (alpha, 0, 0, alpha)))
            errors = [run(executable, method, 4, custom=tuple(ramp), seed=seed)[2] for seed in range(8)]
            for region, row in [('edge', None), ('interior', 20)]:
                columns = [[values[(row or 4+i)*WIDTH + 8+i][channel] for values in errors]
                           for i in range(8) for channel in range(2)]
                baseline[f'{region}{step}'] = dict(mean_variance=fmean(pvariance(c) for c in columns),
                                                    max_mean_bias=max(abs(fmean(c)) for c in columns))
                if step:
                    baseline[f'{region}{step}']['motion'] = max(
                        abs(a-b) for c, d in zip(columns, previous[region]) for a, b in zip(c, d))
                else:
                    previous[region] = columns
    require(results['shared']['crossing']['max_mean_bias'] >= .25, 'shared-mask control lost its bias')
    for name in ('independent', 'shared', 'stratified'):
        require(results[name]['crossing']['reversal'] == 0, f'{name}: distinct depths changed on reversal')
    return results


def measure_layered(executable):
    """Compare four total IDs and, separately, two stochastic slots at different near caps."""
    results = {}
    for near, samples in [(0, 4), (1, 3), (2, 2), (3, 1), (0, 2), (1, 2), (3, 2)]:
        def replay(**options):
            return run(executable, 'layered', near + samples, samples=samples, **options)

        baseline, ids, first = replay()
        _, reversed_ids, reverse = replay(permutation=1)
        require(ids == reversed_ids and first == reverse, 'layered winner changed on reversal')
        baseline['boundary_motion'] = difference(first, replay(frame=1)[2])
        seeded = [first] + [replay(seed=seed)[2] for seed in range(1, 8)]
        channels = [[values[p][c] for values in seeded] for p in range(len(first)) for c in range(3)]
        baseline['max_mean_bias'] = max(abs(fmean(row)) for row in channels)
        baseline['mean_variance'] = fmean(pvariance(row) for row in channels)
        results[f'{near}+{samples}'] = baseline
    return results


def benchmark(executable):
    records = {}
    for method, caps in [('object', (1,)), ('fixed', CAPS), ('pool', CAPS),
                         ('variable', CAPS), ('tail', (8,)), ('weighted', (5,)), ('moments', (5,))]:
        for cap in caps:
            label = f'{method}-{cap}'
            print(label, flush=True)
            baseline, ids, residuals = run(executable, method, cap)
            records[label] = baseline
            if label == 'fixed-2':
                original = residuals
            for permutation in (1, 2):
                other, other_ids, other_errors = run(executable, method, cap, permutation=permutation)
                other['order_delta'] = difference(residuals, other_errors)
                other['changed_ids'] = sum(a != b for a, b in zip(ids, other_ids))
                if method not in ('object', 'pool'):
                    require(other['changed_ids'] == 0, f'{label}: order-dependent retained IDs')
                if method in ('fixed', 'variable') or (method == 'pool' and not baseline['overflow']):
                    require(other['order_delta'] == 0, f'{label}: order-dependent resolve')
                records[f'{label}-order{permutation}'] = other
            if cap in (4, 5, 8) or method == 'object':
                for frame in (1, 2):
                    other, _, current = run(executable, method, cap, frame)
                    other['temporal_error'] = difference(residuals, current)
                    records[f'{label}-frame{frame}'] = other
                    residuals = current
    require(records['object-1']['max_rgb'] >= .25, 'object ordering no longer exposes the crossing')
    require(records['fixed-1']['overflow'] > 0, 'missing forced overflow')
    require(records['pool-8']['overflow'] == 0, 'missing complete pooled capture control')
    for cap in CAPS:
        require(len({records[f'{name}-{cap}']['peak_bytes'] for name in ('fixed', 'pool', 'variable')}) == 1,
                'unequal allocation at matched cap')
    for label, kwargs in [('empty', dict(empty=True)), ('resize', dict(width=64, height=40)), ('restart', {})]:
        result, _, values = run(executable, 'fixed', 2, **kwargs)
        records[label] = result
        if label == 'restart':
            require(difference(values, original) == 0, 'restart mismatch')
    # Revealage precision stress, from sparse overlap to 2^-160 in FP32.
    for layers in (1, 8, 16, 32):
        stack = (Sheet((0, 0, 8, 8), 4, (31/32, 0, 0, 31/32)),) * layers
        records[f'precision-{layers}'] = run(executable, 'weighted', 5, custom=stack)[0]
    records['msaa'] = measure_coverage(executable)
    print('layered', flush=True)
    records['layered'] = measure_layered(executable)
    for split, result in records['layered'].items():
        cap = sum(map(int, split.split('+')))
        require(result['peak_bytes'] == records[f'fixed-{cap}']['peak_bytes'], 'unequal layered bytes')
    records['batch'] = controls.batch_comparison(over, error)
    records['bounded'] = controls.bounded_controls([sheets(i) for i in range(3)], fragments, over, error)
    records['fitted'] = controls.fitted_control([sheets(i) for i in range(3)], fragments, over, error)
    records['offline'] = controls.stochastic(over, error)
    return records


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('executable', type=Path)
    parser.add_argument('output', type=Path)
    arguments = parser.parse_args()
    report = benchmark(arguments.executable.resolve())
    arguments.output.write_text(json.dumps(report, indent=2, allow_nan=False) + '\n')
