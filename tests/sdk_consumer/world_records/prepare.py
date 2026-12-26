"""Reuse the ordered graph's setup and select two read-only records for its final pass."""
import json
from pathlib import Path
import shutil
import sys


def prepare(source, profiles):
    here = Path(__file__).resolve().parent
    fixture = here.parent / 'rg2/native_edge_table'
    shaders = source / 'main_shaders'
    shaders.mkdir(parents=True, exist_ok=True)
    for name in ('closest.slang', 'color.slang', 'depth.slang', 'geometry.slang', 'miss.slang', 'payload.slang'):
        shutil.copyfile(fixture / 'main_shaders' / name, shaders / name)
    for name in ('shade.lusl', 'records.luslh'):
        shutil.copyfile(here / name, shaders / name)
    manifest = json.loads((fixture / 'main.lushader.json.in').read_text().replace(
        '@RG2_TEST_PROFILES@', json.dumps(profiles)))
    manifest['programs'] = [p for p in manifest['programs'] if p['id'] != 'Primary']
    (source / 'main.lushader.json').write_text(json.dumps(manifest))
    graph = json.loads((fixture / 'main.lurender.json').read_text())
    config = graph['configurations'][0]
    config['nodes'] = [n for n in config['nodes'] if n['id'] not in ('primary', 'hits')]
    config['edges'] = [e for e in config['edges'] if not any(p.startswith('primary.') for p in e.values())]
    config['edges'].append({'from': 'color.texture', 'to': 'shade.color'})
    shade = next(n for n in config['nodes'] if n['id'] == 'shade')
    shade['inputs'].append({'id': 'samples', 'type': 'Buffer', 'required': True})
    for name, kind in [('hits', 'KnifeEdgeData'), ('samples', 'Measurement')]:
        config['nodes'].append({'kind': 'Buffer', 'id': name, 'shader_struct': {
            'source': 'main_shaders/records.luslh', 'type': kind, 'count': 2, 'world_data': True}})
        config['edges'].append({'from': name + '.buffer', 'to': 'shade.' + name})
    (source / 'main.lurender.json').write_text(json.dumps(graph))


if __name__ == '__main__':
    prepare(Path(sys.argv[1]), sys.argv[2:])
