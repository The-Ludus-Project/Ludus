"""Exercise the Vulkan sampled-binding budget with the existing named-color graph."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess

FIXTURE = Path(__file__).resolve().parent / 'rg2/scene_compute'
CONFIGURATION = 'NamedColorInputs'
# This is the fixture's authored budget. Admission and diagnostic read it from the same manifest.
PROFILE = 'spirv'
BUDGET = 'sampled_textures_per_stage'
LIMIT = 2
AT_LIMIT = {12: 'GraphColorInput', 16: 'GraphSampledTexture1'}
OVER_LIMIT = {**AT_LIMIT, 17: 'GraphSampledTexture2'}
SHADER = Path('main_shaders/named_sampled_colors.slang')


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def replace_read(shader, original, replacement):
    require(shader.count(original) == 1, f'Expected one {original!r} in the shared shader fixture')
    return shader.replace(original, replacement)


def write_variant(source, variant, *, enforce_budget=True):
    root_graph = json.loads((FIXTURE / 'main.lurender.json').read_text())
    configuration = next(item for item in root_graph['configurations'] if item['id'] == CONFIGURATION)
    root_graph.update(configurations=[configuration], default=CONFIGURATION)
    # The Editor's host vertex layout includes both of its raster target interfaces.
    # Only SPIR-V carries and exercises this scene-compute kernel.
    manifest = json.loads((FIXTURE / 'main.lushader.json.in').read_text().replace(
        '@RG2_TEST_PROFILES@', json.dumps([PROFILE, 'wgsl'])))
    if enforce_budget:
        manifest['budgets'][BUDGET] = {PROFILE: LIMIT}

    shader = (FIXTURE / SHADER).read_text()
    # The writer has no sampled ports. It reads the shared layout's black fallback
    # to write the blue mask, which the reader uses in all three variants.
    shader = replace_read(shader, 'float4(0, 0, 1, 1)', 'float4(0, 0, 1 - GraphSampledTexture1.Load(int3(0)).r, 1)')
    if variant != 'over':
        reader = next(node for node in configuration['nodes'] if node['id'] == 'shade')
        reader['inputs'] = [port for port in reader['inputs'] if port['id'] != 'diffraction']
        configuration['edges'] = [edge for edge in configuration['edges'] if edge['to'] != 'shade.diffraction']
        shader = replace_read(shader, 'resources.Diffraction.Load(texelPixel).r', '0')
    if variant == 'repeat':
        # The weight buffer covers 8x8. Flipping the lowest X bit stays in the same coverage region,
        # giving a separate load address while retaining the independently expected image.
        shader = replace_read(shader, 'resources.Weights.Load(texelPixel).g',
                              '(resources.Weights.Load(texelPixel).g + '
                              'resources.Weights.Load(texelPixel ^ int3(1, 0, 0)).g) * 0.5')
    (source / SHADER).write_text(shader)
    (source / 'main.lurender.json').write_text(json.dumps(root_graph, indent=2))
    path = source / 'main.lushader.json'
    path.write_text(json.dumps(manifest, indent=2))
    return path


def prepare(destination):
    for variant in ('at', 'over', 'repeat'):
        source = destination / variant
        shutil.copytree(FIXTURE, source, ignore=shutil.ignore_patterns('*.json.in'))
        write_variant(source, variant)


def check_breakdown(report, expected):
    require(report['target'] == PROFILE and report['stage'] == 'compute' and
            report['owner'] == f'budgets.{BUDGET}.{PROFILE}', f'Wrong limit owner: {report}')
    require(report['actual'] == len(expected) and report['allowed'] == LIMIT, f'Wrong reflected total: {report}')
    require({b['binding']: b['name'] for b in report['bindings']} == expected and
            all(b['kind'] == 'Texture2D' and b['count'] == 1 for b in report['bindings']),
            f'Bad sampled reflection: {report}')
    ports = ('weights', 'mask', 'diffraction')
    for binding, port in zip(report['bindings'], ports):
        authored, generated = binding['sources']
        require(authored['origin'] == 'authored' and authored['resource'].endswith('/' + port) and
                authored['location'] == {'source': 'main.lurender.json', 'configuration': CONFIGURATION, 'node': 'shade',
                                         'port': port, 'direction': 'input'}, f'Wrong authored route: {binding}')
        require(generated['origin'] == 'generated' and 'black fallback' in generated['feature'] and
                generated['location']['node'] == 'write', f'Wrong generated route: {binding}')


def check_compiler_reflection(build, artifact, expected):
    package = Path(build['package'])
    data = json.loads((package / 'programs' / artifact / 'reflection.json').read_text())
    compute, = [stage for stage in data['entryPoints'] if stage['stage'] == 'compute']
    live = {entry['name'] for entry in compute['bindings'] if entry['binding']['used']}
    reflected = {}
    for parameter in data['parameters']:
        resource = parameter['type']
        if (parameter['name'] in live and resource.get('baseShape') == 'texture2D' and resource.get('access', 'read') == 'read' and
                resource['kind'] == 'resource'):
            reflected[parameter['binding']['index']] = parameter['name']
    require(reflected == expected, f'Compiler reflection {reflected} differs from expected {expected}')


def qualify(cli, flags, output, *, luslc):
    """Use the installed CLI's ordinary build/cook/publication command for every edit."""
    prepare(output / 'variants')
    variants = output / 'variants'
    source = output / 'source'
    shutil.copytree(variants / 'at', source)
    manifest = source / 'main.lushader.json'
    runtime = output / 'published.lurgrt'
    build_directory = output / 'build'

    def cook(directory=build_directory, destination=runtime, *, should_succeed=True):
        result = subprocess.run([cli, '--json', 'render-graph', 'build', str(manifest), str(directory),
                                 '--runtime-package', str(destination), '--configuration', CONFIGURATION, *flags],
                                text=True, capture_output=True, timeout=180, env={**os.environ, 'LUDUS_LUSLC': str(luslc)})
        require((result.returncode == 0) == should_succeed, result.stdout + result.stderr)
        return json.loads(result.stdout)

    def edit(variant):
        for relative in ('main.lurender.json', SHADER):
            shutil.copyfile(variants / variant / relative, source / relative)

    def evidence(build):
        report, = [stage for stage in build['sampled_resources'] if stage['stage'] == 'compute']
        check_breakdown(report, AT_LIMIT)
        check_compiler_reflection(build, report['artifact'], AT_LIMIT)
        recipe, = [item for item in build['inventory']['recipes'] if item['key'] in report['recipes']]
        require(recipe['stages']['compute'] == report['artifact'], 'The counted stage must be the published recipe stage')
        return report

    at_limit = cook()['build']
    first = evidence(at_limit)
    published = (build_directory / 'current.json', build_directory / 'build-report.json',
                 runtime, runtime.with_suffix('.lurgrt.resources.json'))
    saved = {path: path.read_bytes() for path in published}
    edit('over')
    error = cook(should_succeed=False)['error']
    require(error['code'] == 'RenderGraphBuildSampledResourceLimit', str(error))
    summary, *notes = error['diagnostics']
    rejected = summary['sampled_resources']
    check_breakdown(rejected, OVER_LIMIT)
    require(summary['location']['node'] == 'shade' and summary['repair'] and
            any(note['location'].get('port') == 'diffraction' and 'black fallback' in note['message'] for note in notes),
            f'Missing actionable graph diagnostic: {error}')
    require(all(path.read_bytes() == saved[path] for path in published),
            'Rejection replaced the last published package or its reports')

    # Independently retain Slang's reflection of the exact rejected artifact by cooking
    # with no budget in a separate destination. The budget must leave artifact identity alone.
    write_variant(source, 'over', enforce_budget=False)
    independent = cook(output / 'reflection', output / 'reflection.lurgrt')['build']
    check_compiler_reflection(independent, rejected['artifact'], OVER_LIMIT)
    shutil.copyfile(variants / 'at' / manifest.name, manifest)
    edit('at')
    repaired = cook()['build']
    require(repaired['generation'] == at_limit['generation'] and evidence(repaired) == first,
            'Removing diffraction must restore the prior stage and its generated fallback')
    edit('repeat')
    repeated = evidence(cook(destination=output / 'repeated.lurgrt')['build'])
    require(repeated['artifact'] != first['artifact'] and repeated['bindings'] == first['bindings'],
            'A distinct shader with repeated loads must retain its binding count and provenance')
    print('Vulkan cook admitted 2 sampled descriptors, rejected 3, preserved publication, and admitted the repair and repeated read.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--prepare', type=Path, required=True)
    prepare(parser.parse_args().prepare)
