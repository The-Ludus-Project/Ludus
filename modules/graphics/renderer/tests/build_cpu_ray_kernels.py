#!/usr/bin/env python3
"""Build the scene compute fixtures that ludus_renderer_cpu_ray_tests runs on the CPU.

Each package goes through the complete CPU builder, as an author's graph does. Every ray pass then gets one directory,
<output>/<package>/<node>, holding its kernel library, its layout and `launch.bin`: the callback program index and the
work item count that the package's plan records for the pass, as two little-endian uint32 values.
"""
import argparse
import json
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[4]
FIXTURES = ROOT / 'tests/sdk_consumer/rg2'
TEMPLATES = ROOT / 'modules/graphics/renderer/render_graphs'
# Directory name, authored package and configuration. A pair of configurations selects each portable traversal.
PACKAGES = (
    ('scene_query_bvh', FIXTURES / 'scene_query_v2', 'Bvh', 'ComputeBvh'),
    ('scene_query_loop', FIXTURES / 'scene_query_v2', 'Loop', 'TriangleLoop'),
    ('traversal_bvh', FIXTURES / 'traversal_parity', 'ComputeBvh', 'ComputeBvh'),
    ('traversal_loop', FIXTURES / 'traversal_parity', 'TriangleLoop', 'TriangleLoop'),
    ('environment_sampling', FIXTURES / 'environment_sampling', 'Bvh', 'ComputeBvh'),
    ('compute_ray_tracing', TEMPLATES / 'compute_ray_tracing', 'ComputeBvh', 'ComputeBvh'),
)
PROFILES_TOKEN = re.compile(r'@[A-Z0-9_]*PROFILES@')


def build_package(cpu, name, source, configuration, traversal, options):
    with tempfile.TemporaryDirectory(dir=options.output) as work:
        package = Path(work) / 'source'
        shutil.copytree(source, package)
        manifest = package / 'main.lushader.json'
        template = (package / 'main.lushader.json.in').read_text(encoding='utf-8')
        manifest.write_text(PROFILES_TOKEN.sub('["wgsl"]', template), encoding='utf-8')
        report = cpu.build_cpu_package(manifest, Path(work) / 'package', helper=options.helper,
                                       compiler=options.compiler, luslc=options.luslc, configuration=configuration)
        generation = Path(report['package'])
        plan = json.loads((generation / 'plan.json').read_text(encoding='utf-8'))
        for operation in plan['passes']:
            if 'ray' not in operation:
                continue
            launch = operation['ray']
            if launch['traversal'] != traversal:
                raise SystemExit(f"{name}/{operation['node']}: expected {traversal}, built {launch['traversal']}")
            directory = options.output / name / operation['node'].rsplit('/', 1)[-1]
            shutil.copytree(generation / 'programs' / operation['artifact_keys'][launch['kernel']], directory)
            (directory / 'launch.bin').write_bytes(
                struct.pack('<2I', launch['program'], launch['launch'].get('work_items', 0)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--compiler', type=Path, required=True)
    parser.add_argument('--luslc', type=Path, required=True)
    parser.add_argument('--helper', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    options = parser.parse_args()
    sys.path.insert(0, str(ROOT / 'scripts/python'))
    from ludus_tools import render_graph_cpu
    if options.output.exists():
        shutil.rmtree(options.output)
    options.output.mkdir(parents=True)
    for name, source, configuration, traversal in PACKAGES:
        build_package(render_graph_cpu, name, source, configuration, traversal, options)


if __name__ == '__main__':
    main()
