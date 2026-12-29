"""Stage one shader package with three graphs that read the same host-published World Data."""
import json
from pathlib import Path
import shutil
import sys

CAPACITY = 4
WIDTH, HEIGHT = 8, 2
# One header row and three uint4 rows per record; see main_shaders/probe.lusl.
PROBE_BYTES = 16 * (1 + 3 * CAPACITY)
# Source file and function of each program. Every program but ProbeImage names a configuration.
PROGRAMS = {'Directions': ('directions', 'ShadeDirections'), 'Probe': ('probe', 'ProbeRecords'),
            'ProbeImage': ('probe', 'ShadeProbe'), 'Pair': ('pair', 'ShadePair')}


def external_buffer(name, kind):
    return {'kind': 'Buffer', 'id': name, 'shader_struct': {
        'source': 'main_shaders/records.luslh', 'type': kind, 'count': CAPACITY, 'world_data': True,
        'external_input': {'version': 1}}}


def configuration(name, externals, storage=None):
    """One scene compute pass that shades the image from each external Buffer.

    With storage, a pass without an image runs the program first and copies the records there. The image pass then
    reads both, so each of the two kinds of pass has to follow a new publication.
    """
    port = lambda identity, kind: {'id': identity, 'type': kind, 'required': True}
    buffers = [*externals, *([storage] if storage else [])]
    outputs = [{'id': 'color', 'type': 'ColorTexture', 'target': 'color', 'format': 'RGBA8Unorm',
                'load': 'Clear', 'store': 'Store'}]
    if storage:
        outputs.append({'id': storage['id'], 'type': 'Buffer', 'target': storage['id'], 'format': 'Bytes',
                        'load': 'Load', 'store': 'Store'})
    nodes = [
        {'id': 'scene', 'kind': 'Scene'},
        {'id': 'camera', 'kind': 'Camera', 'active': True, 'role': 'Offscreen', 'target_type': 'ColorTexture'},
        {'id': 'color', 'kind': 'Target', 'type': 'ColorTexture', 'format': 'RGBA8Unorm', 'extent': [WIDTH, HEIGHT],
         'samples': 1, 'imported': False, 'initialized': False, 'presentation': False},
        {'id': 'output', 'kind': 'Export', 'type': 'ColorTexture'},
        *buffers,
        {'id': 'shade', 'kind': 'ComputePipeline',
         'inputs': [port('scene', 'Scene'), port('view', 'View'), port('color', 'ColorTexture'),
                    *(port(buffer['id'], 'Buffer') for buffer in buffers)],
         'outputs': outputs, 'shaders': [{'id': 'compute', 'stage': 'compute', 'program': name + 'Image' if storage else name}],
         'state': {}, 'invocation': {'dimensions': 'ColorTarget', 'traversal': 'ComputeBvh'}}]
    edges = [('color.texture', 'camera.target'), ('scene.scene', 'shade.scene'), ('camera.view', 'shade.view'),
             ('color.texture', 'shade.color'), ('shade.color', 'output.texture'),
             *((buffer['id'] + '.buffer', 'shade.' + buffer['id']) for buffer in externals)]
    if storage:
        records = storage['id']
        nodes.append({
            'id': 'copy', 'kind': 'ComputePipeline',
            'inputs': [port('scene', 'Scene'), *(port(buffer['id'], 'Buffer') for buffer in buffers)],
            'outputs': [{'id': records, 'type': 'Buffer', 'target': records, 'format': 'Bytes', 'load': 'Load',
                         'store': 'Store'}],
            'shaders': [{'id': 'compute', 'stage': 'compute', 'program': name}], 'state': {'group_size': [8, 8, 1]},
            'invocation': {'work_items': CAPACITY, 'traversal': 'ComputeBvh'}})
        edges += [('scene.scene', 'copy.scene'), ('copy.' + records, 'shade.' + records),
                  *((buffer['id'] + '.buffer', 'copy.' + buffer['id']) for buffer in buffers)]
    return {'id': name, 'inputs': [], 'outputs': [], 'nodes': nodes,
            'edges': [{'from': source, 'to': destination} for source, destination in edges]}


def prepare(source, profiles, *, knife=False):
    here = Path(__file__).resolve().parent
    fixture = here.parent / 'rg2/native_edge_table'
    # A second external input exceeds the storage buffers that WebGPU guarantees per stage.
    programs = {name: program for name, program in PROGRAMS.items() if name != 'Pair' or 'wgsl' not in profiles}
    if knife:
        programs = {'Knife': ('knife', 'MeasureKnife'), 'KnifeImage': ('knife', 'DisplayKnife')}
    shaders = source / 'main_shaders'
    shaders.mkdir(parents=True, exist_ok=True)
    for name in ('closest.slang', 'color.slang', 'depth.slang', 'geometry.slang', 'miss.slang', 'payload.slang'):
        shutil.copyfile(fixture / 'main_shaders' / name, shaders / name)
    shutil.copyfile(here.parent / 'world_records/records.luslh', shaders / 'records.luslh')
    for file in {file for file, _ in programs.values()}:
        shutil.copyfile(here / f'{file}.lusl', shaders / f'{file}.lusl')
    manifest = json.loads((fixture / 'main.lushader.json.in').read_text().replace(
        '@RG2_TEST_PROFILES@', json.dumps(profiles)))
    manifest['programs'] = [program for program in manifest['programs'] if program['id'] not in ('Primary', 'Shade')]
    manifest['programs'] += [
        {'id': name, 'stage': 'compute', 'source': f'main_shaders/{file}.lusl', 'function': function,
         'input': 'RayLaunch', 'output': 'Radiance', 'bindings': []} for name, (file, function) in programs.items()]
    technique = next(item for item in manifest['techniques'] if item['configuration'] == 'RayTracing')
    for stage in ('ray_generation', 'miss', 'closest_hit'):
        del technique[stage]
    if knife:
        technique['scene_interface'] = dict(version=1, scene_query_providers=['TriangleBvh', 'Analytic'],
                                            surface_queries=1, visibility_queries=9)
    (source / 'main.lushader.json').write_text(json.dumps(manifest, indent=2))
    edges = external_buffer('edges', 'KnifeEdgeData')
    configurations = [configuration('Directions', [edges]),
                      configuration('Probe', [edges], {'kind': 'Buffer', 'id': 'records', 'bytes': PROBE_BYTES})]
    if 'Pair' in programs:
        configurations.append(configuration('Pair', [edges, external_buffer('samples', 'Measurement')]))
    graph = {'version': 2, 'id': 'Main', 'default': 'Directions', 'configurations': configurations}
    if knife:
        cells = {'kind': 'Buffer', 'id': 'cells', 'shader_struct': {
            'source': 'main_shaders/knife_cell.luslh', 'type': 'KnifeCell', 'count': 16384}}
        shutil.copyfile(here / 'knife_cell.luslh', shaders / 'knife_cell.luslh')
        measure = configuration('Knife', [edges], cells)
        for node in measure['nodes']:
            if node['id'] == 'copy':
                node['invocation']['work_items'] = cells['shader_struct']['count']
            elif node['id'] == 'color':
                node['extent'] = [256, 256]
        graph.update(default='Knife', configurations=[measure])
    (source / 'main.lurender.json').write_text(json.dumps(graph, indent=2))


if __name__ == '__main__':
    prepare(Path(sys.argv[1]), sys.argv[2:], knife=False)
    prepare(Path(sys.argv[1] + '-knife'), sys.argv[2:], knife=True)
