"""Qualify a live Vulkan texture declaration conflict through the shared graph build."""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import shutil
import subprocess

from verify_sampled_resource_limit import FIXTURE, PROFILE, SHADER, require

GRAPH = Path('main.lurender.json')
MANIFEST = Path('main.lushader.json')
FORWARD = Path('forward.lurender.json')
CONSUMER = Path('main_shaders/resource_contract.slang')
CONTROL = Path('main_shaders/resource_contract_control.slang')
CONTROL_PRODUCER = Path('main_shaders/resource_contract_control_producer.slang')
CONFIGURATION = 'NamedColorInputs'
CONTROL_CONFIGURATION = 'Control'
VALID_DECLARATION = '#define Weights GraphColorInput'
CONFLICT = '[[vk::binding(12, 0)]] Texture2D<float> Weights;'
ACCESS_CONFLICT = '[[vk::binding(12, 0)]] [format("rgba8")] RWTexture2D<float4> Weights;'
CONTROL_DECLARATION = '#define Mask GraphSampledTexture1'
EXPECTED_PIXELS = {'0,0': [0, 255, 255], '95,63': [0, 0, 0]}
CHANGED_PIXELS = {'0,0': [0, 0, 255], '95,63': [0, 0, 0]}


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + '\n')


def prepare(destination):
    shutil.copytree(FIXTURE, destination, ignore=shutil.ignore_patterns('*.json.in'))
    graph = json.loads((FIXTURE / GRAPH).read_text())
    configuration, = [item for item in graph['configurations'] if item['id'] == CONFIGURATION]
    consumer, = [node for node in configuration['nodes'] if node['id'] == 'shade']
    consumer['inputs'] = [port for port in consumer['inputs'] if port['id'] != 'diffraction']
    configuration['nodes'].insert(-2, {'id': 'forward', 'kind': 'Subgraph', 'asset': FORWARD.as_posix(),
                                       'configuration': 'PassThrough'})
    configuration['edges'] = [edge for edge in configuration['edges']
                              if edge['to'] not in ('shade.diffraction', 'shade.weights')]
    configuration['edges'].extend([{'from': 'write.weights', 'to': 'forward.weights'},
                                   {'from': 'forward.weights', 'to': 'shade.weights'}])
    control = deepcopy(configuration)
    control['id'] = CONTROL_CONFIGURATION
    next(node for node in control['nodes'] if node['id'] == 'write')['shaders'][0]['program'] = 'ControlProducer'
    next(node for node in control['nodes'] if node['id'] == 'shade')['shaders'][0]['program'] = 'ControlSampledColors'
    graph.update(configurations=[configuration, control], default=CONFIGURATION)
    write_json(destination / GRAPH, graph)
    write_json(destination / FORWARD, {'version': 2, 'id': 'Forward', 'default': 'PassThrough',
        'configurations': [{'id': 'PassThrough', 'inputs': [{'id': 'weights', 'type': 'ColorTexture'}], 'nodes': [],
                            'edges': [], 'outputs': [{'id': 'weights', 'type': 'ColorTexture', 'required': True,
                                                     'source': 'input.weights'}]}]})

    manifest = json.loads((FIXTURE / 'main.lushader.json.in').read_text().replace('@RG2_TEST_PROFILES@', '["spirv", "wgsl"]'))
    manifest['budgets']['sampled_textures_per_stage'] = {PROFILE: 2}
    manifest['techniques'][-1]['scene_interface']['kernel_linking'] = 'PerProgram'
    program, = [item for item in manifest['programs'] if item['id'] == 'ReadSampledColors']
    program['source'] = CONSUMER.as_posix()
    producer_program, = [item for item in manifest['programs'] if item['id'] == 'WriteSampledColors']
    manifest['programs'].extend([{**program, 'id': 'ControlSampledColors', 'source': CONTROL.as_posix()},
                                 {**producer_program, 'id': 'ControlProducer', 'source': CONTROL_PRODUCER.as_posix()}])
    write_json(destination / MANIFEST, manifest)
    producer = (FIXTURE / SHADER).read_text().split('float3 ReadSampledColors', 1)[0]
    producer = producer.replace('resources.Weights[launch.PositionPixel] = float4(0, 1, 0, 1)',
                                'resources.Weights[launch.PositionPixel] = float4(1, 0, 0, 1)')
    (destination / SHADER).write_text(producer)
    (destination / CONTROL_PRODUCER).write_text(producer)
    source = f"""\
{VALID_DECLARATION}
{CONTROL_DECLARATION}

float3 ReadSampledColors(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries,
                         ReadSampledColorsResources resources)
{{
    return float3(0, Weights[launch.PositionPixel].r, Mask[launch.PositionPixel].b);
}}
"""
    (destination / CONSUMER).write_text(source)
    (destination / CONTROL).write_text(source)


def check_diagnostic(error, kind, access, declaration, direction):
    issue, = error['diagnostics']
    contract = issue['resource_contract']
    require(error['code'] == issue['code'] == 'RenderGraphBuildResourceContract', str(error))
    require(issue['target'] == PROFILE and issue['location'] == {
        'source': GRAPH.as_posix(), 'configuration': CONFIGURATION, 'node': 'shade',
        'instance': 'Main/shade', 'direction': 'input', 'port': 'weights'}, str(issue))
    require((contract['root_configuration'], contract['pass'], contract['stage'], contract['binding']) ==
            (CONFIGURATION, 'Main/shade', 'compute', 12), str(contract))
    require(contract['expected'] == {
        'kind': 'Texture2D', 'access': 'read', 'name': 'GraphColorInput', 'type': 'Texture2D<float4>'}, str(contract))
    require(contract['actual'] == {
        'kind': kind, 'access': access, 'name': 'Weights', 'type': declaration}, str(contract))
    require(contract['route'] == [
        {'pass': 'Main/write', 'output': 'weights'},
        {'instance': 'Main/forward', 'configuration': 'PassThrough', 'input': 'weights', 'output': 'weights'}],
        str(contract))
    require(contract['shader_location']['source'] == CONSUMER.as_posix() and
            contract['shader_location']['line'] == direction, str(contract))
    require('GraphColorInput' in issue['repair'] and 'Mask' not in issue['message'], str(issue))
    return issue


def qualify(cli, flags, output, *, sdk):
    """Run the installed CLI from an independent destination and preserve replay evidence."""
    source = output / 'source'
    prepare(source)
    manifest = source / MANIFEST
    build = output / 'build'
    runtime = output / 'published.lurgrt'
    invocation = [cli, '--json', 'render-graph', 'build', str(manifest), str(build),
                  '--runtime-package', str(runtime), '--configuration', CONFIGURATION, *flags]
    evidence = {'invocation': invocation, 'target': PROFILE, 'runs': [],
                'expected_pixels': EXPECTED_PIXELS, 'changed_expected_pixels': CHANGED_PIXELS}
    identity = sdk / 'share/Ludus/LudusSdkManifest.json'
    evidence['sdk_revision'] = json.loads(identity.read_text())['source_revision']

    def run(label, status, command=None):
        completed = subprocess.run(command or invocation, text=True, capture_output=True, timeout=180)
        require(completed.returncode == status, completed.stdout + completed.stderr)
        evidence['runs'].append({'variant': label, 'exit_status': completed.returncode})
        payload = json.loads(completed.stdout)
        if status == 0:
            require(all(item.get('code') != 'RenderGraphBuildResourceContract'
                        for item in payload.get('build', {}).get('diagnostics', [])), str(payload))
        return payload

    shader = source / CONSUMER
    valid = shader.read_text()
    initial = run('valid', 0)['build']
    publication = (build / 'current.json', build / 'build-report.json', runtime,
                   runtime.with_suffix('.lurgrt.resources.json'))
    saved = {path: path.read_bytes() for path in publication}
    control_source = (source / CONTROL).read_bytes()
    producer_source = (source / SHADER).read_bytes()

    for label, declaration_line, kind, access, declaration, order in (
            ('kind', CONFLICT, 'TextureDepth2D', 'read', 'Texture2D<float>', 1),
            ('kind-reordered', CONFLICT, 'TextureDepth2D', 'read', 'Texture2D<float>', 2),
            ('access', ACCESS_CONFLICT, 'Texture2D', 'readWrite', 'RWTexture2D<float4>', 1)):
        mutated = valid.replace(VALID_DECLARATION, declaration_line)
        if order == 2:
            mutated = mutated.replace(f'{declaration_line}\n{CONTROL_DECLARATION}',
                                      f'{CONTROL_DECLARATION}\n{declaration_line}')
        shader.write_text(mutated)
        error = run(label, 1)['error']
        evidence['runs'][-1]['diagnostic'] = check_diagnostic(error, kind, access, declaration, order)
        require(all(path.read_bytes() == content for path, content in saved.items()),
                f'{label} changed the published package or report')
        run(f'{label}-verify-retained', 0, [cli, '--json', 'render-graph', 'verify-package', initial['package']])
        repaired = mutated.replace(declaration_line, VALID_DECLARATION)
        shader.write_text(repaired)
        run(f'{label}-repaired', 0)
        require((source / CONTROL).read_bytes() == control_source and
                (source / SHADER).read_bytes() == producer_source, 'Repair changed a control or producer input')
        shader.write_text(valid)
        run(f'{label}-restored', 0)
        saved = {path: path.read_bytes() for path in publication}

    control_command = invocation.copy()
    control_command[control_command.index('--configuration') + 1] = CONTROL_CONFIGURATION
    run('control', 0, control_command)
    (source / SHADER).write_bytes(producer_source.replace(
        b'resources.Weights[launch.PositionPixel] = float4(1, 0, 0, 1)',
        b'resources.Weights[launch.PositionPixel] = float4(0, 0, 0, 1)'))
    run('changed-producer', 0)
    run('control-after-producer-edit', 0, control_command)
    write_json(output / 'acceptance.json', evidence)
    print('Vulkan resource contract rejection, repair, attribution and installed package retention passed.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--prepare', type=Path)
    parser.add_argument('--cli')
    parser.add_argument('--sdk', type=Path)
    parser.add_argument('--compiler')
    parser.add_argument('--validator')
    parser.add_argument('--output', type=Path)
    options = parser.parse_args()
    if options.prepare:
        prepare(options.prepare)
    else:
        if any(value is None for value in (options.cli, options.sdk, options.compiler, options.validator, options.output)):
            parser.error('provide --prepare or --cli, --sdk, --compiler, --validator, and --output')
        qualify(options.cli, ['--helper', str(options.sdk / 'lib/cmake/Ludus/shaders'),
                              '--compiler', options.compiler, '--validator', options.validator],
                options.output, sdk=options.sdk)
