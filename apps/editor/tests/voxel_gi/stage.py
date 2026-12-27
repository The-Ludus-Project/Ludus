"""Build a bounded voxel specialization of the production ReSTIR GI graph for the World replay."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SOURCE = ROOT / 'modules/graphics/renderer/render_graphs/restir_gi'
VARIANTS = ('baseline', 'history', 'guided', 'reference')
HISTORY_LENGTH = 32
RESERVOIR_BYTES = 128
WORD_BYTES = 16


def specialize(source, old, new):
    if old not in source:
        raise ValueError(f'ReSTIR GI changed. Review the voxel specialization of {old}.')
    return source.replace(old, new)


def stage(directory, variant, profile):
    """Keep the template's record codec, source distribution, MIS, Jacobian and production merge."""
    shaders = directory / 'main_shaders'
    shaders.mkdir(parents=True, exist_ok=True)
    manifest = json.loads((SOURCE / 'main.lushader.json.in').read_text().replace(
        '@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@', json.dumps([profile])))
    manifest['programs'] = [p for p in manifest['programs'] if p['stage'] != 'compute' or p['id'] == 'ProductionShade']
    interface, = [t['scene_interface'] for t in manifest['techniques'] if 'scene_interface' in t]
    interface.update(scene_query_providers=['TriangleBvh', 'Voxel'], surface_queries=256)
    for setting in manifest['settings']:
        if setting['id'] == 'RESTIR_GI_SOURCE_DISTRIBUTION':
            setting['value'] = 1  # cosine hemisphere
        if setting['id'] == 'RESTIR_GI_PATH_BOUNCES':
            setting['value'] = 0
    (directory / 'main.lushader.json').write_text(json.dumps(manifest, indent=2))
    length = HISTORY_LENGTH if variant in ('history', 'guided') else 0
    for name in ('main', 'library'):
        filename = name + '.lurender.json'
        graph = json.loads((SOURCE / filename).read_text())
        config, = [c for c in graph['configurations'] if c['id'] == 'Production']
        graph['configurations'] = [config]
        graph['default'] = 'Production'
        if name == 'main':
            config['nodes'] = [n for n in config['nodes'] if n['id'] != 'accumulate']
            config['edges'] = [e for e in config['edges'] if e['to'] != 'accumulate.color']
            for edge in config['edges']:
                if edge['from'] == 'accumulate.color':
                    edge['from'] = 'lighting.color'
        else:
            buffer, = [n for n in config['nodes'] if n['kind'] == 'Buffer']
            if buffer['bytes_per_pixel'] != RESERVOIR_BYTES:
                raise ValueError('Update the voxel replay reservoir layout.')
            buffer['bytes_per_pixel'] += (length + 1) * WORD_BYTES
        (directory / filename).write_text(json.dumps(graph, indent=2))

    # Specialize only the triangle endpoint operations in a private copy. No fixture coordinate
    # assumptions or benchmarking branches enter a graph copied into a user's project.
    for name in ('geometry.lusl', 'color.lusl', 'depth.lusl', 'transport.luslh'):
        shutil.copyfile(SOURCE / 'main_shaders' / name, shaders / name)
    for name in ('voxel.luslh', 'replay.luslh'):
        shutil.copyfile(HERE / name, shaders / name)
    reservoir = (SOURCE / 'main_shaders/reservoir.luslh').read_text()
    reservoir = specialize(reservoir, '#include "transport.luslh"', '#include "voxel.luslh"')
    reservoir = specialize(reservoir, 'GetSurfaceHit(scene,', 'RestoreVoxelFace(scene,')
    reservoir = specialize(reservoir, 'TestVisibility(', 'TestVoxelConnection(')
    (shaders / 'reservoir.luslh').write_text(reservoir)
    production = (SOURCE / 'main_shaders/production.lusl').read_text()
    production = specialize(production, '#include "initial_sampling.luslh"', '#include "reservoir.luslh"')
    production = specialize(production, '#include "shading.luslh"', '#include "replay.luslh"')
    for old, new in [('GetSurfaceHit', 'RestoreVoxelFace'), ('TryTraceReceiver', 'TraceVoxelReceiver'),
                     ('TryMakeShadingPoint', 'MakeDiffusePoint'), ('MakeInitialGiSample', 'SampleVoxelBounce'),
                     ('EvaluateEmission', 'ReadVoxelEmission'), ('EstimateDirectLighting', 'ShadeVoxelSun'),
                     ('EvaluateGiIndirectContribution', 'EvaluateVoxelBounce')]:
        production = specialize(production, old + '(', new + '(')
    production = specialize(production, 'float32x3 ShadeProductionGi(', 'float32x3 ResampleVoxelGi(')
    settings = (f'static const uint32 HISTORY_LENGTH = {HISTORY_LENGTH};\n'
                f'static const bool HAS_HISTORY = {str(bool(length)).lower()};\n'
                f'static const bool IS_GUIDED = {str(variant == "guided").lower()};\n'
                f'static const bool IS_REFERENCE = {str(variant == "reference").lower()};\n')
    (shaders / 'production.lusl').write_text(settings + production + '\n' + (HERE / 'measure.luslh').read_text())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('output', 'compiler', 'helper', 'luslc'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--profile', choices=('metal', 'spirv'), default='metal')
    parser.add_argument('--spirv-cross', type=Path)
    parser.add_argument('--validator', type=Path)
    parser.add_argument('--variant', choices=VARIANTS, action='append')
    args = parser.parse_args()
    tools = []
    if args.spirv_cross:
        tools.extend(['--spirv-cross', args.spirv_cross.resolve()])
    if args.validator:
        tools.extend(['--validator', args.validator.resolve()])
    for variant in args.variant or VARIANTS:
        output = args.output.resolve() / variant
        directory = output / 'graph'
        stage(directory, variant, args.profile)
        subprocess.run([sys.executable, ROOT / 'cmake/render_graph/build.py', '--name', 'voxel_gi',
                        '--configuration', 'Production', '--root', directory,
                        '--manifest', directory / 'main.lushader.json', '--output', output / 'package',
                        '--header', output / 'voxel_gi.h', '--runtime-package', output / 'voxel_gi.lurgrt',
                        '--helper', args.helper.resolve(), '--compiler', args.compiler.resolve(),
                        '--luslc', args.luslc.resolve(), '--lusl-style', 'strict', *tools], check=True)


if __name__ == '__main__':
    main()
