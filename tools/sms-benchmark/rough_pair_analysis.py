"""Offline estimates on complete images of the predeclared two-reflection fixture.

Thanks to Celarek et al., Quantifying the Error of Light Transport Algorithms,
EGSR 2019, https://www.cg.tuwien.ac.at/research/publications/2019/celarek_adam-2019-qelta/
for independent short renders, spectra and tails. Here the full-image sample
variance estimates run variation and independent patch quadrature anchors bias.
"""

import hashlib
import json
from pathlib import Path

import numpy as np

PLAN = json.loads(Path(__file__).with_name('rough_pair_plan.json').read_text())
PRIMARY = Path(__file__).with_name('fixtures') / 'rt1' / 'primary'
# The primary series missed its timing tolerance. Prespecify a separate longer
# budget before repeating every run. Never mix these images with the first set.
EXPLORATORY = dict(PLAN, wall_seconds=2.5, exploratory='Longer budget after primary timing overruns')
SCORES = ('rmse', 'low_rms', 'p99')


def read_study(directory):
    report = json.loads((directory / 'report.json').read_text())
    path = directory / 'linear.npz'
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    if report.get('plan') not in (PLAN, EXPLORATORY) or digest != report['linear_sha256']:
        raise ValueError('Plan or raw archive mismatch. Restore the original --study files together.')
    extent = PLAN['extent']
    expected = dict(extent=extent, batch=PLAN['batch'], budget='wall', seconds=report['plan']['wall_seconds'],
                    methods=PLAN['methods'], light=np.float32(PLAN['light']).tolist(),
                    **{key: float(np.float32(PLAN[key])) for key in ('width', 'curvature', 'half_extent')})
    # Neither direct estimator uses the pool added after the primary capture.
    settings = report['settings'].copy()
    settings.pop('connection_pool_size', None)
    runs = report['runs']
    if settings != expected or [[r['id'], r['seed']] for r in runs] != PLAN['runs']:
        raise ValueError('Settings or run schedule changed. Repeat --study without overrides.')
    axis = np.linspace(*PLAN['receiver_axis'], extent, dtype=np.float32)
    arrays = {}
    with np.load(path, allow_pickle=False) as archive:
        if not np.array_equal(archive['receivers'], np.stack(np.meshgrid(axis, axis), axis=-1).reshape(-1, 2)):
            raise ValueError('Receiver grid differs from plan. Restore the original archive.')
        for row in runs:
            name = row['id']
            if row['status'] != 'completed':
                raise ValueError(f"{name} {row['status']}: {row['reason']}. Retain log and repeat entire study.")
            if (row['method'] != name.rsplit('-', 1)[0] or row['samples_per_receiver'] <= 0
                    or not expected['seconds'] <= row['wall_seconds'] < np.inf):
                raise ValueError(f'Invalid completed run {name}. Restore the original report.')
        for key in ['reference', 'coarse', *(row['id'] for row in runs)]:
            values = archive[key]
            if values.shape != (extent**2,) or not np.isfinite(values).all():
                raise ValueError(f'Invalid image {key}. Restore the original archive.')
            arrays[key] = values.reshape(extent, extent)
    for row in runs:
        error = arrays[row['id']] - arrays['reference']
        if not np.allclose([rms(error), error.mean()], [row['rmse'], row['mean_error']], rtol=1e-10, atol=1e-15):
            raise ValueError(f"Image and statistics differ for {row['id']}. Restore the original report.")
    if np.max(np.abs(arrays['reference'] - arrays['coarse'])) > 1e-7:
        raise ValueError('Reference orders disagree. Check quadrature convergence before ranking.')
    return report, arrays


def crop(images, bounds):
    x0, y0, x1, y1 = bounds
    return images[..., y0:y1, x0:x1]


def rms(values):
    return float(np.sqrt(np.mean(values**2)))


def measure(error):
    y, x = error.shape
    radius = np.hypot(np.fft.fftfreq(y)[:, None], np.fft.fftfreq(x))
    spectrum = np.fft.fft2(error - error.mean(), norm='forward')
    power = np.abs(spectrum[(radius > 0) & (radius <= 0.25)])**2
    return dict(signed=float(error.mean()), rmse=rms(error), low_rms=float(np.sqrt(power.sum())),
                p99=float(np.quantile(np.abs(error), 0.99)), peak=float(error.max()))


def summarize(errors, drift):
    rows = {name: measure(error) for name, error in errors.items()}
    means = {}
    for key in ('signed', *SCORES):
        values = np.array([row[key] for row in rows.values()])
        means[key] = dict(mean=float(values.mean()), se=float(values.std(ddof=1)/np.sqrt(len(values))))
    signed = means['signed']
    stack = np.stack(list(errors.values()))
    return dict(runs=rows, metrics=means, pooled=measure(stack.mean(axis=0)),
                run_rms_sd=rms(stack.std(axis=0, ddof=1)),
                offset=abs(signed['mean']) > 2*signed['se'] + drift)


def compare(methods):
    first, second = methods
    result = {}
    for key in SCORES:
        left, right = (method['metrics'][key] for method in methods.values())
        difference = left['mean'] - right['mean']
        uncertainty = float(np.hypot(left['se'], right['se']))
        outcome = 'unresolved' if abs(difference) <= 2*uncertainty else (first if difference < 0 else second)
        result[key] = dict(difference=difference, se=uncertainty, outcome=outcome)
    return result


# Thanks to Obermaier and Joy, Future Challenges for Ensemble Visualization,
# IEEE CG&A 34(3), pp. 8–11, https://doi.org/10.1109/MCG.2014.52, for separating
# features of individual members from counts at fixed locations.
def components(error, threshold):
    remaining = set(zip(*np.nonzero(error > threshold)))
    patches = []
    while remaining:
        pending = [min(remaining)]
        remaining.remove(pending[0])
        pixels = []
        while pending:
            y, x = pending.pop()
            pixels.append([int(x), int(y)])
            for neighbor in ((y-1, x), (y+1, x), (y, x-1), (y, x+1)):
                if neighbor in remaining:
                    remaining.remove(neighbor)
                    pending.append(neighbor)
        patches.append(dict(area=len(pixels), pixels_xy=pixels,
                            peak=float(max(error[y, x] for x, y in pixels))))
    return patches


def hotspots(errors, threshold):
    runs = {key: components(error, threshold) for key, error in errors.items()}
    counts = (np.stack(list(errors.values())) > threshold).sum(axis=0)
    return dict(threshold=threshold, counts_yx=counts.tolist(), runs=runs,
                exceedances=int(counts.sum()), any=sum(bool(v) for v in runs.values()),
                multiple=sum(len(v) > 1 for v in runs.values()),
                largest=max((p['area'] for v in runs.values() for p in v), default=0))


def controls():
    threshold = PLAN['primary_threshold']
    cases = {}
    for case, sides in [('alternating', ('L', 'R', 'L', 'R')), ('together', ('LR', '', 'LR', ''))]:
        errors = {}
        for index, side in enumerate(sides):
            image = np.zeros((4, 6))
            if 'L' in side:
                image[1:3, :2] = 3*threshold
            if 'R' in side:
                image[1:3, 3:5] = 3*threshold
            errors[f'{case}-{index}'] = image
        cases[case] = hotspots(errors, threshold)
    return cases


def frequency_control():
    y, x = np.indices((8, 8))
    return dict(stripes=measure(np.cos(2*np.pi*x/8)), checker=measure((-1.)**(x+y)/np.sqrt(2)))


def analyze(report, arrays):
    reference = arrays['reference']
    drift = np.abs(arrays['coarse'] - reference)
    errors = {method: {r['id']: arrays[r['id']] - reference for r in report['runs'] if r['method'] == method}
              for method in PLAN['methods']}
    regions = {}
    for region, bounds in PLAN['regions_xyxy_half_open'].items():
        delta = float(crop(drift, bounds).max())
        methods = {method: summarize({k: crop(v, bounds) for k, v in images.items()}, delta)
                   for method, images in errors.items()}
        regions[region] = dict(bounds=bounds, drift=delta, methods=methods, comparisons=compare(methods))
    over = [r['id'] for r in report['runs']
            if r['wall_seconds'] > report['plan']['wall_seconds'] * (1 + PLAN['max_overrun_fraction'])]
    crops = [regions[key] for key in ('smooth', 'caustic')]
    winners = {c['outcome'] for region in crops for c in region['comparisons'].values()}
    decision = 'Limit conclusions to the resolved metrics in each region.'
    if over:
        decision = 'No matched-time ranking. Budget exceeded by ' + ', '.join(over) + '.'
        for region in regions.values():
            for comparison in region['comparisons'].values():
                comparison['outcome'] = 'unmatched'
    elif len(winners) == 1 and 'unresolved' not in winners:
        winner = winners.pop()
        if not any(region['methods'][winner]['offset'] for region in crops):
            decision = f'Prefer {winner} on both crops at this budget for this fixture only.'
    tails = {method: [hotspots(images, t) for t in PLAN['thresholds']] for method, images in errors.items()}
    return dict(decision=decision, regions=regions, hotspots=tails, controls=controls(),
                frequency_control=frequency_control(), over_budget=over,
                reference='linear.npz#reference', archive_sha256=report['linear_sha256'])
