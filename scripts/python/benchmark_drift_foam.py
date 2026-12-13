#!/usr/bin/env python3
"""Compare transported foam appearances on one captured River Mouth wake. No engine writes."""

import argparse
import hashlib
import json
import math
import tracemalloc
from array import array
from functools import cache
from pathlib import Path
from statistics import fmean, pstdev
from time import perf_counter_ns, process_time_ns

from drift_foam import FRAMES, HEIGHT, UPLOAD, WIDTH, patch, read_frames

# Thanks to Ruizeng Li, Xinyang Liu, Runze Wang, Pengfei Shen, Ligang Liu and
# Beibei Wang, Bidirectional Plateau-Border Scattering Distribution Function
# for Realistic and Efficient Foam Rendering, EGSR 2025, project abstract
# https://wangningbei.github.io/2025/BPSDF.html for aggregating light paths
# within liquid channels. This trial uses round chords and a two-flux split,
# not the paper's geometry, trained BPSDF or a reference path tracer.
RADIUS_MM = .5
EXTINCTION_PER_MM = 1.3
ELEVATION = math.radians(12)
STATIC_FRAME = 30
ORDER = 32
MAX_BALANCE_ERROR = .02
MAX_RELATIVE_SHAPE_ERROR = .2
PIXELS = WIDTH * HEIGHT


def backlight(angle):
    return (math.cos(angle)*math.cos(ELEVATION), math.sin(angle)*math.cos(ELEVATION), math.sin(ELEVATION))


def mean_path(sample, light):
    # One exponential. Replace the chord by its width mean, and the sine
    # between ray and channel axis by its RMS over the three border directions.
    if light is None:
        sine_squared = .75  # cosine-weighted hemisphere
    else:
        x, y, z = light
        sx, sy = sample.slope_x, sample.slope_y
        cosine = (z - sx*x - sy*y) / math.sqrt(1 + sx*sx + sy*sy)
        sine_squared = (1 + cosine*cosine)/2
    return math.exp(-EXTINCTION_PER_MM * math.pi*RADIUS_MM / (2*math.sqrt(sine_squared)))


@cache
def quadrature(order):
    # b/r = sin(theta) for uniform impact parameter. Integrate both halves
    # by symmetry. Normalizing weights makes a transparent channel exact.
    cosines = [math.cos((i+.5)*math.pi/(2*order)) for i in range(order)]
    total = sum(cosines)
    return tuple((2*RADIUS_MM*c, c/total) for c in cosines)


def chord_integral(sine, order):
    if sine == 0:
        return 0.
    return sum(weight * math.exp(-EXTINCTION_PER_MM*length/sine)
               for length, weight in quadrature(order))


@cache
def diffuse_integral(order):
    # Cosine-weighted incidence projects to a uniform disk. Its marginal
    # along any one tangent has density proportional to sqrt(1 - x*x).
    weights = [math.cos((i+.5)*math.pi/(2*order)) for i in range(order)]
    return sum(c*c*chord_integral(c, order) for c in weights)/sum(c*c for c in weights)


def integrate(sample, light, order=ORDER):
    if light is None:
        return diffuse_integral(order)
    x, y, z = light
    sx, sy = sample.slope_x, sample.slope_y
    # Project onto orthonormal tangents (1,0,sx) and normal cross tangent.
    length = math.hypot(1, sx)
    u = (x + sx*z)/length
    v = (-sx*sy*x + (1+sx*sx)*y + sy*z)/(length*math.hypot(1, sx, sy))
    axes = (u, (.5*u + math.sqrt(.75)*v), (.5*u - math.sqrt(.75)*v))
    return sum(chord_integral(math.sqrt(max(0., 1-dot*dot)), order) for dot in axes)/3


def authored(sample, light):
    # Effective ink return and straight-through fraction on the covered area.
    return sample.ink, 0.


def scatter(sample, direct):
    # Isotropic escape into the two hemispheres. Missing energy is absorption.
    return .5*sample.ink*(1-direct), direct


def candidate(sample, light):
    return scatter(sample, mean_path(sample, light))


def reference(sample, light):
    return scatter(sample, integrate(sample, light))


def shade(samples, light, model, output):
    for index, sample in enumerate(samples):
        base = sample.ordinary
        if sample.coverage == 0:
            output[index] = base
            continue
        scattered, direct = model(sample, light)
        output[index] = base + sample.coverage*(scattered + (direct-1)*sample.water)


def rms(values):
    return math.sqrt(fmean(x*x for x in values))


def difference(left, right):
    return [a-b for a, b in zip(left, right, strict=True)]


def boundary(samples, image):
    # Signed contrast across each inside/outside crossing, once per grid edge.
    jumps = []
    for i, sample in enumerate(samples):
        if sample.coverage > 0:
            x, y = i % WIDTH, i // WIDTH
            for j, valid in ((i-1, x>0), (i+1, x+1<WIDTH), (i-WIDTH, y>0), (i+WIDTH, y+1<HEIGHT)):
                if valid and samples[j].coverage == 0:
                    jumps.append(image[i]-image[j])
    return fmean(jumps) if jumps else None


def static_trial(samples, light):
    covered = [s for s in samples if s.coverage > 0]
    result = {'coverage': fmean(s.coverage for s in samples)}
    responses = {}
    for model in (reference, authored, candidate):
        image = [0.]*PIXELS
        shade(samples, light, model, image)
        if not covered and image != [s.ordinary for s in samples]:
            raise ValueError('Clean control changed ordinary water')
        # Hold coverage at unity and divide out the paper grain for shape.
        values = [model(s, light) for s in covered]
        responses[model] = [scatter_light/s.ink for s, (scatter_light, _) in zip(covered, values)]
        reflection = fmean(r for r, d in values) if values else 0.
        transmission = 1.
        if values:
            transmission = 0. if model == authored else fmean(r+d for r, d in values)
        result[model.__name__] = dict(reflection=reflection, transmission=transmission,
                                      boundary=boundary(samples, image), mean_y=fmean(image),
                                      shape=pstdev(responses[model]) if covered else 0.)
    result['convergence'] = max((abs(integrate(s, light, ORDER//2)-integrate(s, light))
                                 for s in covered), default=0.)
    for model in (authored, candidate):
        error = difference(responses[model], responses[reference])
        result[model.__name__]['shape_error'] = pstdev(error) if error else 0.
    return result


def measure_scratch(samples, light, model, output):
    # Separate warm pass. Measure transient allocations of the material alone,
    # excluding the preallocated input and destination and any reference work.
    tracemalloc.start()
    try:
        shade(samples, light, model, output)
        return tracemalloc.get_traced_memory()[1]
    finally:
        tracemalloc.stop()


def p95(values):
    return sorted(values)[math.ceil(.95*len(values))-1]


def replay(frames):
    models = (authored, candidate)
    images = {model: array('d', [0.])*PIXELS for model in (*models, reference)}
    timings = {model: [] for model in models}
    frame_times = {model: [] for model in models}
    spatial = {model: [] for model in models}
    temporal = {model: [] for model in models}
    previous = {}
    coverage = []
    peak = convergence = 0.
    for index, frame in enumerate(frames):
        begin = process_time_ns()
        samples = list(patch(frame))
        reconstruction = process_time_ns() - begin
        coverage.append(fmean(s.coverage for s in samples))
        peak = max(peak, max(s.coverage for s in samples))
        light = backlight(math.tau*index/FRAMES)
        order = models if index % 2 else reversed(models)
        for model in order:
            begin = process_time_ns()
            start = perf_counter_ns()
            shade(samples, light, model, images[model])
            timings[model].append((perf_counter_ns()-start)/1e6)
            frame_times[model].append((reconstruction + process_time_ns()-begin)/1e6)
        shade(samples, light, reference, images[reference])
        for model in models:
            residual = difference(images[model], images[reference])
            spatial[model].append(rms(residual))
            if model in previous:
                temporal[model].append(rms(difference(residual, previous[model])))
            previous[model] = residual
        coarse = [0.]*PIXELS
        shade(samples, light, lambda s, l: scatter(s, integrate(s, l, ORDER//2)), coarse)
        convergence = max(convergence, max(map(abs, difference(coarse, images[reference]))))
    if peak == 0 or frames[0][15] == frames[-1][15]:
        raise ValueError('Replay needs both transported foam and follow-camera motion')
    result = dict(mean_coverage=fmean(coverage), peak_coverage=peak, convergence=convergence,
                  upload_bytes=UPLOAD.size, output_bytes=images[reference].itemsize*PIXELS)
    # Trace after all timed passes, on the same continuous control.
    dense = list(patch(frames[STATIC_FRAME], .45))
    for model in models:
        scratch = measure_scratch(dense, light, model, images[model])
        result[model.__name__] = dict(spatial=rms(spatial[model]), temporal=rms(temporal[model]),
                                      material_wall_p95_ms=p95(timings[model]),
                                      frame_cpu_p95_ms=p95(frame_times[model]),
                                      peak_traced_bytes=scratch)
    return result


def benchmark(data):
    frames = list(read_frames(data))
    trials = {}
    failures = []
    for name, field in [('clean', 0.), ('sparse', .15), ('continuous', .45)]:
        samples = list(patch(frames[STATIC_FRAME], field))
        for source, light in [('diffuse', None), ('grazing', backlight(0.))]:
            key = f'{name}_{source}'
            trial = trials[key] = static_trial(samples, light)
            if (trial['coverage'] == 0) != (field == 0):
                raise ValueError(f'Unexpected coverage for {key}, check the captured foam settings')
            target, test = trial['reference'], trial['candidate']
            for metric in ('reflection', 'transmission'):
                if abs(test[metric]-target[metric]) > MAX_BALANCE_ERROR:
                    failures.append(f'{key} {metric}')
            if target['shape'] > 1e-8 and test['shape_error'] > MAX_RELATIVE_SHAPE_ERROR*target['shape']:
                failures.append(f'{key} shape')
    wake = replay(frames)
    if max(t['convergence'] for t in [*trials.values(), wake]) > .001:
        raise ValueError('Increase the chord quadrature order before interpreting this trial')
    for metric in ('spatial', 'temporal'):
        if wake['candidate'][metric] >= wake['authored'][metric]:
            failures.append(f'wake {metric}')
    return dict(radius_mm=RADIUS_MM, extinction_per_mm=EXTINCTION_PER_MM,
                elevation_degrees=math.degrees(ELEVATION), foam_amount=frames[0][11],
                foam_rgb=frames[0][32:35], camera_y=[frames[0][15], frames[-1][15]],
                sha256=hashlib.sha256(data).hexdigest(), static=trials, wake=wake, failed_gates=failures)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', type=Path)
    print(json.dumps(benchmark(parser.parse_args().capture.read_bytes()), indent=2, allow_nan=False))
