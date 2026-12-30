"""Expose the Virtual detector's Measure pass on the canvas and feed it evaluated World boundaries."""
import json
from pathlib import Path
import shutil
import sys

from prepare import external_buffer


def prepare_slits(destination, template, profiles):
    here = Path(__file__).resolve().parent
    shaders = destination / 'main_shaders'
    shutil.copytree(template / 'main_shaders', shaders, dirs_exist_ok=True)
    shutil.copyfile(here / 'slits.lusl', shaders / 'measure.lusl')
    shutil.copyfile(here.parent / 'world_records/records.luslh', shaders / 'records.luslh')
    manifest = (template / 'main.lushader.json.in').read_text(encoding='utf-8')
    (destination / 'main.lushader.json').write_text(
        manifest.replace('@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@', json.dumps(profiles)), encoding='utf-8')

    def load(name):
        return json.loads((template / f'{name}.lurender.json').read_text(encoding='utf-8'))

    graph = load('main')
    root = next(item for item in graph['configurations'] if item['id'] == graph['default'])
    transport = next(node for node in root['nodes'] if node['id'] == 'transport')
    library = next(item for item in load('library')['configurations'] if item['id'] == transport['configuration'])
    # Keep the template's per-sample query budget, footprint resolve, display and tone mapping.
    sources = {edge['to'].removeprefix('transport.'): edge['from'] for edge in root['edges']
               if edge['to'].startswith('transport.')}
    root['nodes'].remove(transport)
    root['nodes'].extend(library['nodes'])
    root['edges'] = [edge for edge in root['edges'] if not edge['to'].startswith('transport.')]
    for edge in root['edges']:
        if edge['from'] == 'transport.color':
            edge['from'] = next(port['source'] for port in library['outputs'] if port['id'] == 'color')
    for edge in library['edges']:
        if edge['from'].startswith('input.'):
            edge['from'] = sources[edge['from'].removeprefix('input.')]
        root['edges'].append(edge)
    measure = next(node for node in root['nodes'] if node['id'] == 'measure')
    boundaries = external_buffer('diffractionEdges', 'KnifeEdgeData')
    boundaries['shader_struct']['count'] = 8
    root['nodes'].append(boundaries)
    measure['inputs'].append({'id': 'diffractionEdges', 'type': 'Buffer', 'required': True})
    root['edges'].append({'from': 'diffractionEdges.buffer', 'to': 'measure.diffractionEdges'})
    (destination / 'main.lurender.json').write_text(json.dumps(graph, indent=2), encoding='utf-8')


if __name__ == '__main__':
    prepare_slits(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3:])
