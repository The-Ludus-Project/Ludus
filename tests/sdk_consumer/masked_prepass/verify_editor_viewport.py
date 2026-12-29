"""Produce a detached Editor Metal or Vulkan trace using a graph from a verified SDK capture."""

import argparse
import base64
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

from verify_exposure import CAMERAS, OUTPUT, capture, encode_display, evidence, require, ToolingError

TRIALS = {
    'exposure': ('center-low', 'center-high'),
    'material': ('baseline', 'capture-a', 'capture-b', 'restore-1', 'restore-2'),
    'revisions': ('first', 'second'),
}

ROOT = Path(__file__).resolve().parents[3]


def write_world(project, emission):
    authoring = ROOT / 'examples/live-edit-game/authoring'
    (project / 'authoring').mkdir()
    shutil.copyfile(authoring / 'world.schema.json', project / 'authoring/world.schema.json')
    world = evidence.document(authoring / 'starter.world.json')
    (project / 'patch.world.json').write_bytes(capture.encode({**world, 'entities': []}))
    geometry = struct.pack('<18f', -.5, -.5, 0, .5, -.5, 0, 0, .5, 0, *(0, 0, 1) * 3)
    data_uri = 'data:application/octet-stream;base64,' + base64.b64encode(geometry).decode()
    asset = {'version': '2.0'}
    material = {'name': 'Patch', 'pbrMetallicRoughness': {'baseColorFactor': [0, 0, 0, 1], 'metallicFactor': 0},
                'emissiveFactor': [0, emission, 0]}
    scene = dict(asset=asset, scene=0, scenes=[{'nodes': [0]}], nodes=[{'name': 'Emissive patch', 'mesh': 0}],
                 buffers=[dict(uri=data_uri, byteLength=len(geometry))], materials=[material],
                 meshes=[{'primitives': [{'attributes': {'POSITION': 0, 'NORMAL': 1}, 'material': 0}]}],
                 bufferViews=[dict(buffer=0, byteOffset=offset, byteLength=36, target=34962) for offset in (0, 36)],
                 accessors=[dict(bufferView=0, componentType=5126, count=3, type='VEC3',
                                 min=[-.5, -.5, 0], max=[.5, .5, 0]),
                            dict(bufferView=1, componentType=5126, count=3, type='VEC3')])
    (project / 'patch.gltf').write_bytes(capture.encode(scene))


def select_one(paths, label):
    paths = list(paths)
    require(len(paths) == 1, f'Expected one {label}, found {len(paths)}.')
    return paths[0]


def check_metal_shader(request, native, stage, artifact):
    # Metal's runtime source payload may retain the C string terminator.
    hashes = {stage['artifactSha256'], capture.digest(artifact.read_bytes() + bytes(1))}
    inventory, _ = capture.scan_native(request / native['artifact'], native['tool'])
    matches = sorted(name for name, entry in inventory.entries.items() if entry and entry.get('sha256') in hashes)
    require(matches, 'The selected World trace does not contain the exact SDK resolve shader.')
    return matches


def check_identity(native, observation, graph, runtime_sha256):
    require(native['targetRole'] == 'EditorViewport' and native['world'] == 'patch.world.json' and
            all(native[key] == observation[key] for key in ('world', 'producerIdentity', 'surfaceGeneration', 'capturedFrame'))
            and native['producerIdentity'] > 0 and native['surfaceGeneration'] > 0,
            'The selected World, viewport producer, surface or frame differs from the native capture.')
    require(observation['runtimeSha256'] == runtime_sha256 == graph['runtime_sha256'] and
            observation['graphGeneration'] == graph['generation'], 'The submitted SDK graph or generation differs.')


def viewport_pixels(still, observation):
    width, height = observation['viewportWidth'], observation['viewportHeight']
    require(type(width) is int and type(height) is int and width > 0 and height > 0 and
            width * height <= evidence.MAX_PIXELS, 'Invalid Editor still extent.')
    header = f'P6\n{width} {height}\n255\n'.encode()
    with still.open('rb') as stream:
        require(stream.read(len(header)) == header, 'The Editor still does not match the recorded extent or encoding.')
        pixels = stream.read(width * height * 3 + 1)
    require(len(pixels) == width * height * 3, 'The Editor still is incomplete or has trailing bytes.')
    return pixels


def check_viewport_sample(still, observation, sdk):
    pixels = viewport_pixels(still, observation)
    width, height = observation['viewportWidth'], observation['viewportHeight']
    position = (height // 2 * width + width // 2) * 3
    _, (x, y) = CAMERAS[sdk.metadata['camera']]
    sdk_position = (y * sdk.width + x) * 3
    observed, reference = pixels[position:position + 3], sdk.display[sdk_position:sdk_position + 3]
    require(all(abs(value - expected) <= 2 for value, expected in zip(observed, reference)),
            f'Editor patch {list(observed)} differs from SDK patch {list(reference)}.')
    return dict(editorCenter=list(observed), sdkPatch=list(reference), extent=[width, height])


def pack_case(sdk, executable, project, request, destination):
    manifest = select_one(request.glob('*.manifest.json'), 'Editor capture manifest')
    native = evidence.document(manifest)
    observer = request / 'viewport-observation.json'
    observation = evidence.document(observer)
    runtime = sdk.file(sdk.metadata['graph'], 'graph')
    backend = 'Vulkan' if sys.platform == 'linux' else 'Metal'
    require(sdk.capture['producer']['role'] == 'Standalone', 'Select a standalone SDK capture for the viewport input.')
    require(native['backend'] == sdk.capture['capture']['backend'] == backend,
            f'Use an SDK capture and an Editor viewport from the same {backend} backend.')
    check_identity(native, observation, sdk.read_document('graph-resources.json', 'graph'),
                   capture.digest(runtime.read_bytes()))
    stage = select_one((shader for shader in sdk.capture['shaders'] if shader['program'] == 'DeferredLighting'),
                       'DeferredLighting program in the SDK capture')
    # A compressed RDC must be replayed to identify the fragment module actually bound at the resolve.
    payloads = None
    if backend == 'Metal':
        payloads = check_metal_shader(request, native, stage, sdk.file(stage['artifact'], 'artifact'))
    else:
        require(stage['debug'] is not None, 'Recreate the SDK capture with the DeferredLighting stage map for Vulkan replay.')
    sample = check_viewport_sample(request / 'viewport.ppm', observation, sdk)
    files = []

    def attach(relative, kind, original):
        if original != request / relative:
            target = request / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(original, target)
        files.append(dict(path=relative, kind=kind, sha256=capture.digest(original.read_bytes())))

    reference = request / 'sdk-reference.json'
    reference.write_bytes(capture.encode(dict(captureId=sdk.capture['id'], exposure=sdk.metadata['exposure'],
                                              patch=sample['sdkPatch'], artifactSha256=stage['artifactSha256'])))
    attach(reference.name, 'diagnostic', reference)
    attach(observer.name, 'diagnostic', observer)
    attach('viewport.ppm', 'output', request / 'viewport.ppm')
    attach('world.json', 'world', project / 'patch.world.json')
    attach('patch.gltf', 'world', project / 'patch.gltf')
    attach('runtime.lurgrt', 'graph', runtime)
    attach('graph-resources.json', 'graph', sdk.file('graph-resources.json', 'graph'))
    for kind in ('artifact', 'source', 'debug'):
        relative = stage[kind]
        if relative is not None:
            attach(relative, kind, sdk.file(relative, kind))
    if stage['debug'] is not None:
        if stage['source'] and stage['source'].endswith('.lusl.slang'):
            original = str(Path(stage['debug']).parent / Path(stage['source']).with_suffix('').name)
            attach(original, 'source', sdk.file(original, 'source'))
        wrapper = sdk.read_document(stage['debug'], 'debug')['source_map']['wrapper']
        relative = str(Path(stage['debug']).parent / wrapper)
        attach(relative, 'source', sdk.file(relative, 'source'))
    receipt = request / 'producer.json'
    receipt.write_bytes(capture.encode(dict(format=capture.RECEIPT_FORMAT, version=1,
        capture=capture.capture_binding(manifest),
        producer=dict(role='EditorViewport', revision=capture.digest(executable.read_bytes())),
        files=files, shaders=[{key: stage[key] for key in ('program', 'stage', 'entry', 'artifact', 'source', 'debug')}])))

    capture.pack(manifest, destination, receipt_path=receipt)
    verified = capture.verify(destination)
    return dict(editorCapture=verified['id'], sdkCapture=sdk.capture['id'], nativeShaderPayloads=payloads,
                artifactSha256=stage['artifactSha256'], graphSha256=observation['runtimeSha256'],
                producer=native['producerIdentity'], surface=native['surfaceGeneration'],
                world=observation['world'], frame=native['capturedFrame'], bundleBytes=verified['fileBytes'], sample=sample,
                captureMilliseconds=observation['captureMilliseconds'], nativeViewerReplay='unverified')


class EditorOutput(evidence.Bundle):
    """Read only the detached Editor bundle, after its project and SDK inputs have gone away."""

    def __init__(self, bundle):
        super().__init__(bundle)
        self.native = self.capture['capture']
        require(self.native['backend'] == 'Vulkan' and self.native['tool'] == 'RenderDoc' and
                self.capture['producer']['role'] == 'EditorViewport',
                'Open a Vulkan Editor capture made under RenderDoc.')
        self.observation = self.read_document('viewport-observation.json', 'diagnostic')
        check_identity(self.native, self.observation, self.read_document('graph-resources.json', 'graph'),
                       self.files['runtime.lurgrt']['sha256'])
        self.metadata = self.read_document('sdk-reference.json', 'diagnostic')
        self.emission = self.read_document('patch.gltf', 'world')['materials'][0]['emissiveFactor']
        self.width, self.height = self.observation['viewportWidth'], self.observation['viewportHeight']
        self.display = viewport_pixels(self.file('viewport.ppm', 'output'), self.observation)
        self.point = (self.width // 2, self.height // 2)
        stage = select_one(self.capture['shaders'], 'Editor resolve stage')
        descriptor = self.read_document(stage['debug'], 'debug')
        require(stage['program'] == 'DeferredLighting' and stage['stage'] == 'fragment' and
                self.metadata['artifactSha256'] == stage['artifactSha256'] == descriptor['sha256'] and
                descriptor['entry'] == stage['entry'] and
                self.file(stage['debug'], 'debug').parent / descriptor['source_map']['function'] ==
                self.file(stage['source'], 'source'), 'The SDK shader, stage map or source differs.')

    def check_replay(self, result):
        require(result['materialSamples'] == [self.emission, [0, 0, 0]] and
                0 < result['depthSamples'][0][0] <= 1 and result['depthSamples'][1] == [0],
                'Expected the imported emissive patch at the viewport centre and clear reverse-Z background.')
        require(len(result['displaySample']) == len(self.metadata['patch']) == 3 and
                all(abs(actual - expected) <= 2 for actual, expected in zip(result['displaySample'], self.metadata['patch'])),
                'Native viewport sample differs from the SDK patch.')
        result.update(sdkCapture=self.metadata['captureId'], producer=self.native['producerIdentity'],
                      executableSha256=self.capture['producer']['revision'],
                      world=self.native['world'], surface=self.native['surfaceGeneration'], frame=self.native['capturedFrame'],
                      generation=self.observation['graphGeneration'], graphSha256=self.observation['runtimeSha256'],
                      captureMilliseconds=self.observation['captureMilliseconds'], bundleBytes=self.capture['fileBytes'],
                      extent=[self.width, self.height], sample=self.point, adapter=self.native['adapter'],
                      driver=self.native['driverInfo'])


def check_trial(trial, results):
    names = TRIALS[trial]
    require(len({results[name]['captureId'] for name in names}) == len(names), 'Repeated Editor frame bundle.')
    baseline = results[names[0]]
    for name in names:
        result = results[name]
        parameters = result['resolveParameters']
        emission = result['materialSamples'][0]
        exposure = parameters['exposure']
        require(all(result[key] == baseline[key] for key in ('executableSha256', 'extent', 'depthSamples')),
                'Unexpected Editor build, viewport or depth change across the trial.')
        if trial == 'material' and name.startswith('capture-'):
            require((emission, exposure) in (([0, .75, 0], 1), ([0, .5, 0], 2)),
                    'Each brighter capture must isolate material or exposure.')
        else:
            require(emission == [0, .5, 0] and exposure == (2 if name == 'center-high' else 1),
                    f'{name} has the wrong patch emission or bound exposure.')
        channel = {'first': 0, 'second': 2}.get(name, 1)
        expected = [0, 0, 0]
        expected[channel] = encode_display(emission[1] * exposure)
        require(len(result['displaySample']) == 3 and
                all(abs(actual - target) <= 2 for actual, target in zip(result['displaySample'], expected)),
                f'{name} has the wrong native patch colour.')
        if trial != 'revisions':
            require(parameters['shaderSha256'] == baseline['resolveParameters']['shaderSha256'] and
                    (result['graphSha256'] == baseline['graphSha256']) == (exposure == 1),
                    'The resolve or graph changed independently of the exposure.')
        if name.startswith('restore-'):
            require(result['displaySha256'] == baseline['displaySha256'], 'Restored display differs from baseline.')
    if trial == 'material':
        require(results['capture-a']['materialSamples'] != results['capture-b']['materialSamples'],
                'Expected both an emission edit and an exposure edit.')
    if trial == 'revisions':
        second = results['second']
        require(baseline['generation'] != second['generation'] and
                baseline['resolveParameters']['shaderSha256'] != second['resolveParameters']['shaderSha256'],
                'The two shader revisions must execute different SPIR-V modules.')


def run_case(executable, sdk, output, emission, launcher):
    expected = sdk.read_document(sdk.metadata['world'], 'world')['emission'][1]
    require(expected in ([0, 0.5, 0], [0, 0.75, 0]) and (emission is None or expected[1] == emission),
            'Use the matching SDK material emission or omit --emission to read it from the SDK World.')
    output.mkdir()
    with tempfile.TemporaryDirectory(prefix='ludus-editor-g5-') as directory:
        project = Path(directory)
        write_world(project, expected[1])
        runtime = project / 'fixture.lurgrt'
        shutil.copyfile(sdk.file(sdk.metadata['graph'], 'graph'), runtime)
        shutil.copyfile(sdk.file('graph-resources.json', 'graph'), runtime.with_suffix('.lurgrt.resources.json'))
        environment = dict(os.environ, QT_QPA_PLATFORM='offscreen',
                           LUDUS_G5_WORLD_PROJECT=str(project), LUDUS_G5_RUNTIME_PACKAGE=str(runtime))
        if sys.platform == 'darwin':
            environment['MTL_CAPTURE_ENABLED'] = '1'
        subprocess.run([*launcher, str(executable), '[.world-graphics-capture]'], cwd=project, env=environment,
                       timeout=240, check=True)
        request = select_one((project / 'out/captures').iterdir(), 'Editor capture directory')
        report = pack_case(sdk, executable, project, request, output / 'bundle')
    require(capture.verify(output / 'bundle')['id'] == report['editorCapture'], 'A wrong bundle reopened off-tree.')
    (output / 'result.json').write_bytes(capture.encode(report))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('editor_tests', type=Path)
    parser.add_argument('sdk_bundle', type=Path, help='verified SDK bundle or directory of bundles for --trial')
    parser.add_argument('output', type=Path, help='fresh directory for detached Editor evidence')
    parser.add_argument('--emission', type=float, choices=[0.5, 0.75], help='require this SDK material emission')
    parser.add_argument('--trial', choices=TRIALS)
    parser.add_argument('--launcher', action='append', default=[], help='native launcher argument, given in order')
    args = parser.parse_args()
    require(sys.platform in ('darwin', 'linux'), 'Use macOS with Metal or Linux with Vulkan under RenderDoc.')
    executable = args.editor_tests.resolve()
    root = args.sdk_bundle.resolve()
    output = args.output.resolve()
    if args.trial:
        output.mkdir()
        for name in TRIALS[args.trial]:
            run_case(executable, evidence.Output(root / name, OUTPUT), output / name, args.emission, args.launcher)
    else:
        run_case(executable, evidence.Output(root, OUTPUT), output, args.emission, args.launcher)


if __name__ == '__main__':
    try:
        main()
    except (OSError, RuntimeError, ToolingError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(str(error))
