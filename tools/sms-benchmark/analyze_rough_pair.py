#!/usr/bin/env python3
"""Rebuild the RT1 offline comparison and matched reader exercise from saved --study runs."""
import argparse
from html import escape
import json
from pathlib import Path
import shutil
import time

import numpy as np

from rough_pair_analysis import PLAN, analyze, crop, measure, read_study

HERE = Path(__file__).resolve().parent
EXAMPLE = HERE / 'fixtures' / 'rt1'


def reader_sets(result):
    sets = []
    for method, summary in result['regions']['caustic']['methods'].items():
        sets.append((method, {name: row['p99'] for name, row in list(summary['runs'].items())[:4]}))
    control = {}
    for index, multiplier in enumerate((1, 1, 8, 2)):
        error = np.zeros((4, 4))
        error[1, 2] = multiplier * PLAN['primary_threshold']
        control[f'control-{index}'] = measure(error)['p99']
    sets.append(('synthetic', control))
    return [dict(name=name, named=list(data)[1], largest=max(data, key=data.get),
                 values={key: f'{value:.9g}' for key, value in data.items()}) for name, data in sets]


def table(headers, rows):
    head = ''.join(f'<th>{escape(key)}</th>' for key in headers)
    body = ''.join('<tr>' + ''.join(f'<td>{escape(str(v))}</td>' for v in row) + '</tr>' for row in rows)
    return f'<table><thead><tr>{head}</tr></thead><tbody>{body}</tbody></table>'


def heatmap(image, scale, signed=False):
    cells = []
    for value in image.flat:
        fraction = abs(value)/scale if scale else 0
        if signed:
            end = (178, 35, 14) if value > 0 else (18, 86, 163)
            color = tuple(round(255 + (v-255)*fraction) for v in end)
        else:
            color = (round(fraction*255),)*3
        cells.append(f'<span title="{value:.10g}" style="background:rgb{color}"></span>')
    return f'<div class="grid" style="--cols:{image.shape[1]}">' + ''.join(cells) + '</div>'


def number(value):
    return f'{value:.4g}'


def region_view(region, data, arrays, scales):
    bounds = data['bounds']
    reference = crop(arrays['reference'], bounds)
    html = [f'<h2>{region.title()} · {bounds}</h2>',
            f'<p>Reference drift ≤ {number(data["drift"])} in this crop. Mean ± one run-based SE. '
            'Δ = slice minus bdpt-mis. Smaller is better except for signed error, centered at zero.</p>']
    rows = []
    for method, summary in data['methods'].items():
        estimates = [f"{number(v['mean'])} ± {number(v['se'])}" for v in summary['metrics'].values()]
        rows.append([method, *estimates, number(summary['run_rms_sd']), number(summary['pooled']['rmse']),
                     'flag' if summary['offset'] else 'within'])
    html.append(table(['Method', 'Signed', 'RMSE', 'Low RMS', 'p99 |error|', 'RMS run SD', 'Pool RMSE', 'Offset'], rows))
    html.append(table(['Measure', 'Δ', 'Combined SE', 'Outcome'],
                      [[key, number(v['difference']), number(v['se']), v['outcome']]
                       for key, v in data['comparisons'].items()]))
    if region != 'whole':
        html.append('<div class="maps"><figure>reference · Q34' + heatmap(reference, scales[0]) + '</figure>')
        for method, summary in data['methods'].items():
            ids = list(summary['runs'])
            image = np.mean([crop(arrays[name], bounds) for name in ids], axis=0)
            html.append(f'<figure>{ids[0]} … {ids[-1]}{heatmap(image, scales[0])}</figure>'
                        f'<figure>{method} mean − Q34{heatmap(image-reference, scales[1], True)}</figure>')
        html.append('</div>')
    rows = [[name, *(number(row[key]) for key in ('signed', 'rmse', 'low_rms')),
             f"{row['p99']:.9g}", number(row['peak'])]
            for summary in data['methods'].values() for name, row in summary['runs'].items()]
    html.append('<details><summary>All run IDs and measurements</summary>' +
                table(['Archive key', 'Signed', 'RMSE', 'Low RMS', 'p99 |error|', 'Max signed'], rows) + '</details>')
    return ''.join(html)


def render(report, arrays, result, command, related):
    # Thanks to Segel and Heer, Narrative Visualization: Telling Stories with Data,
    # IEEE TVCG 16(6), https://vis.stanford.edu/papers/narrative.html, for pairing a
    # guided comparison with direct inspection of the underlying observations.
    reference = arrays['reference']
    means = [np.mean([arrays[r['id']] for r in report['runs'] if r['method'] == method], axis=0)
             for method in PLAN['methods']]
    scales = (np.max([reference, *means]), np.max(np.abs(means - reference)))
    times = {method: [r['wall_seconds'] for r in report['runs'] if r['method'] == method]
             for method in PLAN['methods']}
    mismatch = abs(np.mean(times['slice']) - np.mean(times['bdpt-mis']))
    html = ['''<!doctype html><meta charset="utf-8"><title>RT1 · Equal wall time</title>
<style>
body {font:16px/1.55 system-ui;color:#192f41;max-width:76rem;margin:3rem auto;padding:0 2rem}
h1,h2 {line-height:1.2} h2 {border-top:2px solid #bed1d8;padding-top:1rem;margin-top:2rem}
table {font:14px/1.45 ui-monospace,monospace;width:100%;border-collapse:collapse;margin:1rem 0}
td,th {text-align:right;padding:.38rem;border-bottom:1px solid #dbe5ea} td:first-child,th:first-child {text-align:left}
th {background:#e8f1f3} summary,a {color:#036461;cursor:pointer} code {overflow-wrap:anywhere}
.maps {display:flex;flex-wrap:wrap;gap:1rem;margin:1rem 0} figure {width:12rem;margin:0;font-size:14px}
.grid {display:grid;grid-template-columns:repeat(var(--cols),1fr)} span {aspect-ratio:1}
</style>''', f"<h1>{'Exploratory · ' if 'exploratory' in report['plan'] else ''}{result['decision']}</h1>", f"<p>{PLAN['fixture']}. "
            f"{escape(report['adapter']['device'])} · {escape(report['adapter']['backend_type'])} · "
            f"{report['plan']['wall_seconds']} s completed loop wall target per independent run. "
            'Both methods start fresh. Setup, warm-up and final image readback are outside the budget.</p>',
            f"<p>Mean wall time differs by {mismatch*1000:.2f} ms. The allowed overrun is "
            f"{PLAN['max_overrun_fraction']:.0%} per run. {PLAN['decision']}</p>", related,
            '<p><a href="report.json">Plan, settings and ledger</a> · <a href="linear.npz">Raw frames</a> · '
            '<a href="analysis.json">Full precision measurements, counts and patch coordinates</a></p>',
            f'<p>Rebuild every view from the repository root with <code>{escape(command)}</code>.</p>',
            '<p>All views use linear.npz run keys and reference (Q34). Bounds are [x0,y0,x1,y1), '
            'origin top left. Hover for values. Raw scalar scene-linear units throughout. '
            f'Black to white 0 … {number(scales[0])}. Blue to white to red −{number(scales[1])} … 0 … '
            f'+{number(scales[1])}. No clipping. Both scales span all pooled images and Q34.</p>',
            '<p>Rectangular window, DC removed. Low RMS sums squared forward-normalized Fourier magnitudes '
            'through 0.25 cycles/pixel then takes the square root. Linear p99 uses all absolute errors. '
            'RMS run SD uses sample variance across whole renders. Pool averages images before scoring. '
            'Q30–Q34 maximum drift estimates numerical sensitivity, without a certified bound.</p>']
    for key in ('smooth', 'caustic', 'whole'):
        html.append(region_view(key, result['regions'][key], arrays, scales))
    control = result['frequency_control']
    html.append('<h2>What RMSE misses</h2><p>Exploratory synthetic 8 × 8 controls. '
                f"A cosine stripe and checkerboard both have RMSE {number(control['stripes']['rmse'])}. "
                f"Their low-band RMS values are {number(control['stripes']['low_rms'])} "
                f"and {number(control['checker']['low_rms'])}. Only the stripe concentrates error at low frequency.</p>")
    html.append('<h2>Bright patches</h2><p>' + PLAN['hotspots'] + ' Primary threshold '
                + str(PLAN['primary_threshold']) + '. Each run key maps to linear.npz minus reference.</p>')
    rows = []
    for method, cases in result['hotspots'].items():
        for case in cases:
            rows.append([method, case['threshold'], case['exceedances'], case['any'], case['multiple'], case['largest']])
    for name, case in result['controls'].items():
        rows.append([name, case['threshold'], case['exceedances'], case['any'], case['multiple'], case['largest']])
    html.append(table(['Set', 'Above', 'Pixel hits', 'Runs hit', 'Runs with ≥2', 'Largest area'], rows))
    html.append('<p>Alternating and together have identical fixed counts (two hits at each patch pixel). '
                'Only together has simultaneous patches. Inspect analysis.json → hotspots → method → threshold '
                'record → runs → ID for every component and counts_yx for fixed locations.</p>')
    for method, cases in result['hotspots'].items():
        hits = ', '.join(str(c['any']) for c in cases)
        html.append(f'<p>{method} has hits in {hits} of 8 runs as the threshold increases. '
                    'Patch counts describe spatial risk and do not override the decision rule.</p>')
    html.append('<h2>Run ledger</h2>')
    html.append(table(['Archive key', 'Seed', 'Status', 'Loop wall s', 'GPU s', 'Total wall s', 'Samples/receiver'],
                      [[r['id'], r['seed'], r['status'], f"{r['wall_seconds']:.6f}", f"{r['gpu_seconds']:.6f}",
                        f"{r['total_wall_seconds']:.6f}" if 'total_wall_seconds' in r else 'unrecorded',
                        r['samples_per_receiver']] for r in report['runs']]))
    return '\n'.join(html)


def build(directory, output, related=''):
    start = time.perf_counter()
    report, arrays = read_study(directory)
    result = analyze(report, arrays)
    output.mkdir(parents=True, exist_ok=False)
    for name in ('linear.npz', 'report.json'):
        shutil.copyfile(directory / name, output / name)
    command = f'python tools/sms-benchmark/analyze_rough_pair.py --runs "{directory}" --output out/replay'
    (output / 'index.html').write_text(render(report, arrays, result, command, related), encoding='utf-8')
    sets = json.dumps(reader_sets(result), indent=2)
    (output / 'answer-key.json').write_text(sets + '\n')
    template = (HERE / 'rough_pair_reader.html').read_text(encoding='utf-8')
    (output / 'reader.html').write_text(template.replace('__SETS__', sets), encoding='utf-8')
    (output / 'analysis.json').write_text(json.dumps(result, indent=2, allow_nan=False) + '\n')
    print(f"{result['decision']} Analysis and export: {time.perf_counter()-start:.4f} s.")


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--runs', type=Path, help='Replay one capture instead of all saved schedules.')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if args.runs:
        build(args.runs, args.output)
    else:
        example = EXAMPLE.relative_to(HERE.parents[1])
        earlier = ['primary', 'overrun']
        links = ' · '.join(f'<a href="{name}/index.html">{name}</a>' for name in earlier)
        build(example, args.output,
              f'<p>Earlier series outside timing tolerance · {links}. Both flagged a negative slice caustic '
              'offset. The matched repeat remains close to two SEs. Seeds recur across schedules. '
              'The first full repeat within tolerance determines this exploratory comparison.</p>')
        for name in earlier:
            build(example / name, args.output / name)
