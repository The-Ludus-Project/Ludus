#!/usr/bin/env python3
"""Run the native opacity oracle and balanced A/A, A/B and B/A comparisons."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import uuid

from compare_ray_opacity import compare, quality_failed
from opacity_evidence import POLICY, digest, inspect_run, plan, run_id


def invoke(executable, directory, layout, scene, identity):
    environment = {key: value for key, value in os.environ.items() if not key.startswith('LUDUS_OPACITY_')}
    if layout == 'A':
        environment['LUDUS_OPACITY_BASELINE'] = '1'
    if identity is not None:
        environment['LUDUS_OPACITY_RUN'] = identity
        environment['LUDUS_OPACITY_RECEIPTS'] = str(directory)
    if scene is not None or identity is None:
        environment['LUDUS_OPACITY_BENCHMARK_DIRECTORY'] = str(directory)
    if scene is not None:
        environment['LUDUS_OPACITY_SCENE'] = scene
    print(f'{directory.name} {scene or "all scenes"} layout {layout}', flush=True)
    subprocess.run([str(executable), '[opacity]', '--reporter', 'compact'], env=environment, check=True)


def capture(root, executable, runs):
    session = uuid.uuid4().hex
    metadata = {'session': session, 'executable_sha256': digest(executable),
                'runs': runs, 'policy': POLICY, 'records': {}}
    for directory, layout, scene in plan(runs):
        destination = root / directory
        destination.mkdir(exist_ok=True)
        identity = run_id(session, directory, scene)
        if digest(executable) != metadata['executable_sha256']:
            raise ValueError('Benchmark executable changed during capture')
        invoke(executable, destination, layout, scene, identity)
        adapter, hashes = inspect_run(root, session, directory, layout, scene)
        if metadata.setdefault('adapter', adapter) != adapter:
            raise ValueError(f'{identity}: the fixture changed adapters')
        metadata['records'][identity] = hashes
    (root / 'measurement.json').write_text(json.dumps(metadata, indent=2) + '\n', encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--executable', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True, help='New directory for this attempt')
    parser.add_argument('--baseline-executable', type=Path,
                        help='Legacy display-only comparison against a saved executable, without timing claims')
    parser.add_argument('--runs', type=int, default=4, help='Even number of paired runs per scene (default 4)')
    options = parser.parse_args()
    legacy = options.baseline_executable is not None
    if options.runs < 1 or (not legacy and options.runs % 2):
        parser.error('Use a positive even --runs value for balanced A/B and B/A measurements')
    root = options.output.absolute()
    before = [root / f'before-{n + 1}' for n in range(options.runs)]
    after = [root / f'after-{n + 1}' for n in range(options.runs)]
    try:
        root.mkdir(parents=True)
        executable = root / 'benchmark-tests'
        shutil.copy2(options.executable, executable)
        if legacy:
            baseline = root / 'baseline-tests'
            shutil.copy2(options.baseline_executable, baseline)
            for original, changed in zip(before, after):
                original.mkdir()
                changed.mkdir()
                invoke(baseline, original, 'A', None, None)
                invoke(executable, changed, 'B', None, None)
        else:
            capture(root, executable, options.runs)
        results = compare(before, after, legacy=legacy)
        report = root / 'comparison.json'
        report.write_text(json.dumps(results, indent=2, allow_nan=False) + '\n', encoding='utf-8')
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.error(f'{error}. Check the native fixture and retry in a new --output directory.')
    print(f'Report: {report}')
    print(results['decision'])
    return int(quality_failed(results))


if __name__ == '__main__':
    raise SystemExit(main())
