#!/usr/bin/env python3
"""Run and judge the frozen difficult-lighting study (REF5).

config/reference_targets.json owns the scenes, seeds, regions and tolerances. `run` cooks each scene, checks its
digest and calls ludus_reference_target_study once per run; `analyze` turns the raw batches into evidence JSON.
docs/development/benchmark-scenes.md#difficult-lighting-targets publishes the result.
"""
import argparse
import array
import hashlib
import json
import math
from pathlib import Path
import random
import re
from statistics import NormalDist, fmean, median, variance
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
CONFIG = ROOT / 'config/reference_targets.json'
LUMINANCE = (0.2126, 0.7152, 0.0722)
EMPTY_PIXEL = 0xFFFFFFFF
STATISTICS_PER_PIXEL = 4  # Nonzero count, sum, square sum and maximum of the luminance contributions.
SUM, MAXIMUM = 1, 3
# Every loss that closes the launched flux. The unbalanced escape is part of `escaped`.
FLUX_TERMS = ('escaped', 'diffuse', 'conductor', 'dielectric', 'geometric_side', 'shading_normal', 'depth_limit',
              'invalid')
BOOTSTRAP_RESAMPLES = 4000


class TargetError(ValueError):
    """The recorded study does not match its frozen definition."""


def require(condition, reason):
    if not condition:
        raise TargetError(reason)


def luminance(rgb):
    return sum(weight * channel for weight, channel in zip(LUMINANCE, rgb))


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def load_config(path=CONFIG):
    config = json.loads(Path(path).read_text(encoding='utf-8'))
    seeds = []
    for name, run in config['runs'].items():
        require(run['scene'] in config['scenes'], f'{name}: unknown scene')
        require(run['batches'] >= 2, f'{name}: one batch has no uncertainty')
        seeds.append((run['seed'], run['seed'] + run['batches'], name))
    seeds.sort()
    for (_, end, first), (start, _, second) in zip(seeds, seeds[1:]):
        require(end <= start, f'{first} and {second} share seeds, so their batches are not independent')
    for comparison in config['comparisons']:
        require(comparison['first'] in config['runs'] and comparison['second'] in config['runs'],
                f"{comparison['name']}: unknown run")
    pairs = {frozenset((comparison['first'], comparison['second'])) for comparison in config['comparisons']}
    for target in config['targets']:
        require(frozenset((target['run'], target['confirmed_by'])) in pairs,
                f"{target['name']}: no comparison covers its two strategies")
    return config


def get_objects(run):
    return run.get('objects', 'all')


def regions_directory(output, run):
    return Path(output) / f"regions-{run['scene']}-{get_objects(run)}"


def student_quantile(confidence, degrees):
    """Two-sided Student t quantile by the Cornish-Fisher expansion, within 1e-3 from ten degrees of freedom."""
    z = NormalDist().inv_cdf(0.5 + confidence / 2)
    return (z + (z**3 + z) / (4 * degrees) + (5 * z**5 + 16 * z**3 + 3 * z) / (96 * degrees**2)
            + (3 * z**7 + 19 * z**5 + 17 * z**3 - 15 * z) / (384 * degrees**3))


def summarize(values):
    """Mean, standard error, 95% half width and the largest leave-one-batch-out shift in half widths."""
    count = len(values)
    mean = fmean(values)
    error = math.sqrt(variance(values, mean) / count)
    half_width = student_quantile(0.95, count - 1) * error
    shift = max(abs(value - mean) for value in values) / (count - 1)
    return {'mean': mean, 'standard_error': error, 'half_width': half_width,
            'relative_half_width': half_width / mean if mean > 0 else None,
            'leave_one_out': shift / half_width if half_width > 0 else 0.0}


def select_pixels(spec, objects, width, exclude=()):
    rows = spec.get('rows', (0, len(objects) // width))
    columns = spec.get('columns', (0, width))
    return [index for index, value in enumerate(objects)
            if ('object' not in spec or value == spec['object']) and index not in exclude
            and rows[0] <= index // width < rows[1] and columns[0] <= index % width < columns[1]]


def make_regions(scene, objects, variant):
    """Pixel lists of the frozen regions, plus every remaining pixel that sees the fixture (none in `bare`)."""
    width = scene['width']
    specs = {name: spec for name, spec in scene['regions'].items() if variant in spec.get('objects', (variant,))}
    regions = {}
    for name, spec in specs.items():
        other = specs.get(spec.get('except'))
        exclude = set(select_pixels(other, objects, width)) if other is not None else ()
        regions[name] = select_pixels(spec, objects, width, exclude)
    if variant == 'bare':
        return regions
    named = {index for pixels in regions.values() for index in pixels}
    regions[scene['fixture_region']] = [index for index, value in enumerate(objects)
                                        if value != EMPTY_PIXEL and index not in named]
    return {name: pixels for name, pixels in regions.items() if pixels}


def read_array(path, kind, count):
    values = array.array(kind, Path(path).read_bytes())
    require(len(values) == count, f'{path}: expected {count} values, found {len(values)}')
    return values


def measure_region(images, statistics, pixels, batches, pixel_count):
    channels = [[], [], []]
    for batch in range(batches):
        base = batch * pixel_count
        for channel in range(3):
            channels[channel].append(
                math.fsum(images[3 * (base + pixel) + channel] for pixel in pixels) / len(pixels))
    values = [luminance(rgb) for rgb in zip(*channels)]
    total = math.fsum(statistics[STATISTICS_PER_PIXEL * pixel + SUM] for pixel in pixels)
    largest = max(statistics[STATISTICS_PER_PIXEL * pixel + MAXIMUM] for pixel in pixels)
    result = summarize(values)
    result.update(pixels=len(pixels), rgb=[fmean(channel) for channel in channels],
                  largest_contribution_share=largest / total if total > 0 else None,
                  batch_luminance=values)
    return result


def measure_flux(batches, tolerance):
    """Fractions of the launched luminance per outcome, after checking that every batch closes."""
    fractions = {name: [] for name in (*FLUX_TERMS, 'unbalanced_escape', 'first_receiver_arrivals')}
    escaped_rgb, bins, closure = [], [], 0.0
    for batch in batches:
        flux = batch['flux']
        launched = luminance(flux['launched'])
        require(launched > 0, 'a light batch launched no flux')
        for channel in range(3):
            total = math.fsum(flux[name][channel] for name in FLUX_TERMS)
            closure = max(closure, abs(total / flux['launched'][channel] - 1))
        for name in (*FLUX_TERMS, 'unbalanced_escape'):
            fractions[name].append(luminance(flux[name]) / launched)
        fractions['first_receiver_arrivals'].append(math.fsum(flux['first_diffuse_arrivals']) / launched)
        escaped_rgb.append([out / into for out, into in zip(flux['escaped'], flux['launched'])])
        bins.append([value / launched for value in flux['escape_bins']])
    require(closure <= tolerance, f'flux closes to {closure:.3g}, above the declared {tolerance:.3g}')
    return {'launched_rgb': batches[0]['flux']['launched'], 'closure': closure,
            'fractions': {name: summarize(values) for name, values in fractions.items()},
            # One path's share of a batch's escaped flux, and of the whole run's.
            'largest_batch_escape_share': max(batch['flux']['largest_escape_share'] for batch in batches),
            'largest_escape_share': max(batch['flux']['largest_escape_share'] * luminance(batch['flux']['escaped'])
                                        for batch in batches)
            / math.fsum(luminance(batch['flux']['escaped']) for batch in batches),
            'escaped_rgb': [summarize(list(values)) for values in zip(*escaped_rgb)],
            'escape_bins': [summarize(list(values)) for values in zip(*bins)]}


def check_settings(name, run, scene, settings):
    expected = {'strategy': run['strategy'], 'objects': get_objects(run), 'emitter': run.get('emitter', 'cooked'),
                'width': scene['width'], 'height': scene['height'], 'depth': scene['depth'],
                'roulette': run.get('roulette', 3), 'samples': run['samples'], 'batches': run['batches'],
                'seed': run['seed']}
    for key, value in expected.items():
        require(settings.get(key) == value, f'{name}: recorded {key} {settings.get(key)!r}, frozen {value!r}')


def analyze_run(config, name, output):
    run = config['runs'][name]
    scene = config['scenes'][run['scene']]
    directory = Path(output) / name
    report = json.loads((directory / 'report.json').read_text(encoding='utf-8'))
    check_settings(name, run, scene, report['settings'])
    pixel_count = scene['width'] * scene['height']
    images = read_array(directory / 'batches.rgb32f', 'f', 3 * pixel_count * run['batches'])
    statistics = read_array(directory / 'pixels.f64', 'd', STATISTICS_PER_PIXEL * pixel_count)
    objects = read_array(regions_directory(output, run) / 'objects.u32', 'I', pixel_count)
    regions = make_regions(scene, objects, get_objects(run))
    result = {'settings': report['settings'], 'scene': run['scene'],
              # The median, because other programs on the machine slow some batches down.
              'seconds_per_batch': median(batch['seconds'] for batch in report['batches']),
              'seconds_range': [pick(batch['seconds'] for batch in report['batches']) for pick in (min, max)],
              'raw_sha256': {file: digest(directory / file) for file in ('batches.rgb32f', 'pixels.f64')},
              'regions': {region: measure_region(images, statistics, pixels, run['batches'], pixel_count)
                          for region, pixels in regions.items()}}
    if run['strategy'] == 'light':
        # The light tracer cannot connect a vertex on glass to the camera, so it leaves the fixture unestimated.
        if any(instance['model'] in (4, 5) for instance in report['scene']['instances']):
            result['regions'].pop(scene['fixture_region'], None)
        result['flux'] = measure_flux(report['batches'], config['tolerances']['flux_closure'])
    else:
        result['paths'] = {key: sum(batch['paths'][key] for batch in report['batches'])
                           for key in report['batches'][0]['paths']}
    return result


def compare_efficiency(first, second, seconds, confidence):
    """Variance times time of the first run over the second, with a bootstrap interval over batches."""
    def cost(values, time):
        mean = fmean(values)
        return variance(values, mean) / mean**2 * time if mean > 0 else math.inf

    generator = random.Random(3842)
    ratios = []
    for _ in range(BOOTSTRAP_RESAMPLES):
        denominator = cost(generator.choices(second, k=len(second)), seconds[1])
        ratios.append(cost(generator.choices(first, k=len(first)), seconds[0]) / denominator
                      if denominator > 0 else math.inf)
    ratios.sort()
    tail = (1 - confidence) / 2
    low, high = (ratios[round(position * (len(ratios) - 1))] for position in (tail, 1 - tail))
    return {'ratio': cost(first, seconds[0]) / cost(second, seconds[1]), 'low': low, 'high': high}


def compare_runs(config, comparison, runs):
    tolerances = config['tolerances']
    first, second = runs[comparison['first']], runs[comparison['second']]
    regions = {}
    for name in first['regions'].keys() & second['regions'].keys():
        a, b = first['regions'][name], second['regions'][name]
        if a['mean'] <= 0 or b['mean'] <= 0:
            regions[name] = {'agrees': False, 'is_comparable': False, 'reason': 'one strategy found no light'}
            continue
        difference = b['mean'] - a['mean']
        z = difference / math.hypot(a['standard_error'], b['standard_error'])
        agrees = abs(z) <= tolerances['agreement_z'] and abs(difference / b['mean']) <= tolerances['agreement_relative']
        regions[name] = {'relative_difference': difference / b['mean'], 'z': z, 'agrees': agrees, 'is_comparable': True}
        if agrees:
            speed = compare_efficiency(a['batch_luminance'], b['batch_luminance'],
                                       (first['seconds_per_batch'], second['seconds_per_batch']),
                                       tolerances['equal_time_confidence'])
            speed['conclusive'] = speed['low'] > 1 or speed['high'] < 1
            regions[name]['equal_time_cost_ratio'] = speed
        else:
            regions[name]['reason'] = 'the strategies disagree, so equal-time variance decides nothing'
    return {**comparison, 'regions': dict(sorted(regions.items()))}


def is_precise(region, tolerances):
    """Whether one run meets the uncertainty and rare-contribution tolerances.

    Precision is not convergence: paths that no batch sampled leave no trace here. decide_target adds the second
    strategy."""
    return (region['relative_half_width'] is not None
            and region['relative_half_width'] <= tolerances['target_half_width']
            and region['largest_contribution_share'] <= tolerances['largest_contribution_share']
            and region['leave_one_out'] <= tolerances['leave_one_out_half_widths'])


def decide_target(target, runs, comparisons):
    """Per region: `target` needs a precise mean that the other strategy confirms."""
    pair = {target['run'], target['confirmed_by']}
    checked = next(item['regions'] for item in comparisons if {item['first'], item['second']} == pair)
    decisions = {}
    for name, region in runs[target['run']]['regions'].items():
        if name not in checked or not checked[name]['is_comparable']:
            decisions[name] = 'unconfirmed' if region['precise'] else 'unresolved'
        elif not checked[name]['agrees']:
            decisions[name] = 'rejected'
        else:
            decisions[name] = 'target' if region['precise'] else 'unresolved'
    return {**target, 'regions': decisions}


def analyze(config, output, provenance):
    runs = {name: analyze_run(config, name, output) for name in config['runs']}
    for run in runs.values():
        for region in run['regions'].values():
            region['precise'] = is_precise(region, config['tolerances'])
        if 'flux' in run:
            escaped = {**run['flux']['fractions']['escaped'],
                       'largest_contribution_share': run['flux']['largest_escape_share']}
            run['flux']['is_escape_precise'] = is_precise(escaped, config['tolerances'])
    comparisons = [compare_runs(config, comparison, runs) for comparison in config['comparisons']]
    return {'schema': 1, 'issue': 3842, 'provenance': provenance, 'tolerances': config['tolerances'],
            'scenes': {name: scene['sha256'] for name, scene in config['scenes'].items()}, 'runs': runs, 'comparisons': comparisons,
            'targets': [decide_target(target, runs, comparisons) for target in config['targets']]}


def call(command):
    print('+', ' '.join(map(str, command)), flush=True)
    subprocess.run([str(part) for part in command], check=True, stdout=subprocess.DEVNULL)


def run_study(config, tool, cook, output, threads, only):
    output = Path(output)
    for name, run in config['runs'].items():
        if only and name not in only:
            continue
        scene = config['scenes'][run['scene']]
        cooked = output / 'scenes' / run['scene']
        if not (cooked / 'scene.luscn').exists():
            cooked.parent.mkdir(parents=True, exist_ok=True)
            call([cook, 'pbrt', ROOT / scene['source'], cooked])
        require(digest(cooked / 'scene.luscn') == scene['sha256'],
                f"{run['scene']}: the cooked scene differs from the frozen conversion")
        size = [f"width={scene['width']}", f"height={scene['height']}", f"depth={scene['depth']}"]
        regions = regions_directory(output, run)
        if not (regions / 'objects.u32').exists():
            regions.mkdir(parents=True, exist_ok=True)
            call([tool, cooked, regions, 'regions', *size, f"samples={config['region_samples']}",
                  f'objects={get_objects(run)}'])
        directory = output / name
        if (directory / 'report.json').exists():
            continue
        directory.mkdir(parents=True, exist_ok=True)
        call([tool, cooked, directory, run['strategy'], *size, f'threads={threads}', f'objects={get_objects(run)}',
              *(f'{key}={run[key]}' for key in ('samples', 'batches', 'seed', 'roulette', 'emitter') if key in run)])


def print_summary(evidence):
    for name, run in evidence['runs'].items():
        print(f"{name} ({run['seconds_per_batch']:.2f} s/batch)")
        for region, value in run['regions'].items():
            share, width = value['largest_contribution_share'], value['relative_half_width']
            print(f"  {region:14} {value['mean']:.6g} +-{100 * (width or 0):.3f}% largest {100 * (share or 0):.3f}% "
                  f"leave-one-out {value['leave_one_out']:.2f} {'precise' if value['precise'] else 'IMPRECISE'}")
        if 'flux' in run:
            print(f"    escaped flux {'precise' if run['flux']['is_escape_precise'] else 'IMPRECISE'}, largest path "
                  f"{100 * run['flux']['largest_escape_share']:.3f}% of the run and "
                  f"{100 * run['flux']['largest_batch_escape_share']:.3f}% of a batch")
        for term, value in run.get('flux', {}).get('fractions', {}).items():
            print(f"    {term:24} {100 * value['mean']:.3f}% +-{100 * value['half_width']:.3f}")
    for comparison in evidence['comparisons']:
        print(comparison['name'], f"({comparison['first']} vs {comparison['second']})")
        for region, value in comparison['regions'].items():
            speed = value.get('equal_time_cost_ratio')
            print(f"  {region:14} difference {100 * value.get('relative_difference', math.nan):+.2f}% "
                  f"z {value.get('z', math.nan):+.2f} {'agrees' if value['agrees'] else 'DISAGREES'}"
                  + (f" cost ratio {speed['ratio']:.3g} [{speed['low']:.3g}, {speed['high']:.3g}]" if speed else ''))
    for target in evidence['targets']:
        print(target['name'], ', '.join(f'{region}: {state}' for region, state in target['regions'].items()))


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='command', required=True)
    run = commands.add_parser('run', help='cook the scenes and record every missing run')
    run.add_argument('--tool', type=Path, required=True, help='ludus_reference_target_study')
    run.add_argument('--cook', type=Path, required=True, help='ludus-cook')
    run.add_argument('--threads', type=int, default=8)
    run.add_argument('--only', nargs='*', default=[], help='run names; all by default')
    judge = commands.add_parser('analyze', help='judge the recorded runs')
    judge.add_argument('--evidence', type=Path, help='evidence JSON to write')
    judge.add_argument('--provenance', type=json.loads, default={},
                       help='JSON object with the revision, device, compiler and date')
    for command in (run, judge):
        command.add_argument('--output', type=Path, required=True, help='directory of the raw runs')
    options = parser.parse_args(arguments)
    try:
        config = load_config()
        if options.command == 'run':
            run_study(config, options.tool, options.cook, options.output, options.threads, options.only)
            return 0
        evidence = analyze(config, options.output, options.provenance)
    except (TargetError, OSError, subprocess.CalledProcessError) as error:
        print(f'reference_targets: {error}', file=sys.stderr)
        return 1
    print_summary(evidence)
    if options.evidence is not None:
        # One line per list of numbers, so that a changed batch is one changed line.
        text = re.sub(r'\[\s+([^\[\]{}]*?)\s+\]', lambda match: '[' + re.sub(r'\s+', ' ', match[1]) + ']',
                      json.dumps(evidence, indent=1))
        options.evidence.write_text(text + '\n', encoding='utf-8')
    return 0


if __name__ == '__main__':
    sys.exit(main())
