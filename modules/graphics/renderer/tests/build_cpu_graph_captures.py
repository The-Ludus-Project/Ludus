#!/usr/bin/env python3
"""Build the unchanged render graphs that ludus_render_graph_cpu_parity_tests runs on the CPU and on the GPU.

Each package goes through the complete CPU builder, as `ludus render-graph run --executor cpu` sends it. The output is
<output>/<capture>/<program>/ with each program's library and layout, and <output>/<capture>/<width>x<height>.json
with the resources and passes that the CLI's planner selects for that view (render_graph_cpu_run.select_frame).
"""
import argparse
import json
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import shutil
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[4]
TEMPLATES = ROOT / 'modules/graphics/renderer/render_graphs'
# A comparison view, and one with the same aspect ratio for the timings.
COMPARED_VIEW = (96, 64)
TIMED_VIEW = (960, 640)
# Capture name, authored manifest template, configuration and view sizes.
CAPTURES = (
    ('visibility', TEMPLATES / 'visibility_buffer/main.lushader.json.in', 'Default', (COMPARED_VIEW,)),
    ('starter', TEMPLATES / 'visibility_buffer/starter.lushader.json.in', 'Default', (COMPARED_VIEW, TIMED_VIEW)),
    ('virtual_detector', TEMPLATES / 'virtual_detector/main.lushader.json.in', 'Default', (COMPARED_VIEW,)),
    ('compute_ray_tracing', TEMPLATES / 'compute_ray_tracing/main.lushader.json.in', 'ComputeBvh', (COMPARED_VIEW,)),
    ('optical_path', ROOT / 'tests/sdk_consumer/rg2/optical_path/main.lushader.json.in', 'Default',
     (COMPARED_VIEW,)),
)
PARALLEL_CAPTURES = 3
PROFILES_TOKEN = re.compile(r'@[A-Z0-9_]*PROFILES@')
RASTER_STATE = ('cull', 'front', 'depth_compare', 'blend', 'depth_write')


def describe_frame(plan, selection):
    """Return the frame that CpuGraphCapture (cpu_graph_capture.h) reads, with table indices as in the plan."""
    resources, operations, outputs = selection
    frame = {'resources': [], 'operations': [], 'outputs': [output['index'] for output in outputs]}
    for name, resource in zip(plan['resources'], resources, strict=True):
        frame['resources'].append({'name': name, **resource})
    for operation in operations:
        described = {'node': operation['node']}
        for aspect in ('color', 'depth'):
            if aspect in operation:
                described[aspect] = operation[aspect]
                described[f'{aspect}_load'] = operation[f'{aspect}_load']
        if operation['kind'] == 'Raster':
            described['stages'] = operation['stages']
            described['raster'] = {key: operation['recipe'][key] for key in RASTER_STATE}
        else:
            ray = operation['ray']
            described.update(
                kernel=operation['kernel'], scene_data=ray['scene_data'], program=ray['program'],
                work_items=ray['launch'].get('work_items', 0), accumulation_samples=ray['accumulation_samples'],
                exposure=ray['tone_mapping_exposure'], neutral=operation['neutral'],
                bindings=[{'name': name, 'resource': resource, 'writable': writable}
                          for name, resource, writable in operation['bindings']])
        frame['operations'].append(described)
    return frame


def build_capture(cpu, runner, capture, options):
    name, template, configuration, views = capture
    output = options.output / name
    output.mkdir()
    with tempfile.TemporaryDirectory(dir=options.output) as work:
        source = Path(work) / 'source'
        shutil.copytree(template.parent, source)
        manifest = source / template.name.removesuffix('.in')
        # The profile list names the GPU targets, which the CPU builder ignores.
        manifest.write_text(PROFILES_TOKEN.sub('["wgsl"]', template.read_text(encoding='utf-8')), encoding='utf-8')
        report = cpu.build_cpu_package(manifest, Path(work) / 'package', helper=options.helper,
                                       compiler=options.compiler, luslc=options.luslc, configuration=configuration)
        package = Path(report['package'])
        plan = cpu.verify_cpu_package(package)
        programs = []
        for program in plan['programs']:
            directory = package / 'programs' / program['key']
            shutil.copytree(directory, output / program['id'])
            stage = json.loads((directory / 'stage.json').read_text(encoding='utf-8'))
            programs.append({'id': program['id'], 'entry': stage['entry']})
        for width, height in views:
            frame = {'programs': programs, **describe_frame(plan, runner.select_frame(plan, width, height))}
            (output / f'{width}x{height}.json').write_text(json.dumps(frame, indent=1) + '\n', encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--compiler', type=Path, required=True)
    parser.add_argument('--luslc', type=Path, required=True)
    parser.add_argument('--helper', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    options = parser.parse_args()
    sys.path.insert(0, str(ROOT / 'scripts/python'))
    from ludus_tools import render_graph_cpu, render_graph_cpu_run
    if options.output.exists():
        shutil.rmtree(options.output)
    options.output.mkdir(parents=True)
    # Most of the time goes to one host compiler process per stage, so a second capture fills the other cores.
    with ThreadPoolExecutor(max_workers=PARALLEL_CAPTURES) as pool:
        for finished in [pool.submit(build_capture, render_graph_cpu, render_graph_cpu_run, capture, options)
                         for capture in CAPTURES]:
            finished.result()


if __name__ == '__main__':
    main()
