"""Produce a detached Editor Metal trace using a graph from a verified SDK capture."""

import argparse
import base64
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

from verify_exposure import CAMERAS, OUTPUT, capture, evidence, require, ToolingError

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
    paths = sorted(paths)
    require(len(paths) == 1, f'Expected one {label}, found {len(paths)}.')
    return paths[0]


def check_native_shader(request, native, stage, artifact):
    require(native['backend'] == 'Metal', 'This fixture checks generated source payloads in a Metal trace.')
    # Metal's runtime source payload may retain the C string terminator.
    hashes = {stage['artifactSha256'], capture.digest(artifact.read_bytes() + bytes(1))}
    inventory, _ = capture.scan_native(request / native['artifact'], native['tool'])
    matches = sorted(name for name, entry in inventory.entries.items() if entry and entry.get('sha256') in hashes)
    require(matches, 'The selected World trace does not contain the exact SDK resolve shader.')
    return matches


def check_viewport_sample(still, observation, sdk):
    width, height = observation['viewportWidth'], observation['viewportHeight']
    require(width > 0 and height > 0 and width * height <= evidence.MAX_PIXELS, 'Invalid Editor still extent.')
    header = f'P6\n{width} {height}\n255\n'.encode()
    with still.open('rb') as stream:
        require(stream.read(len(header)) == header, 'The Editor still does not match the recorded extent or encoding.')
        pixels = stream.read(width * height * 3 + 1)
    require(len(pixels) == width * height * 3, 'The Editor still is incomplete or has trailing bytes.')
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
    require(capture.digest(runtime.read_bytes()) == observation['runtimeSha256'],
            'The Editor did not submit the verified SDK runtime graph.')
    require(native['targetRole'] == 'EditorViewport' and native['world'] == observation['world'] and
            native['capturedFrame'] == observation['capturedFrame'], 'The native World or frame identity differs.')
    matches = [shader for shader in sdk.capture['shaders'] if shader['program'] == 'DeferredLighting']
    require(len(matches) == 1, 'Expected one DeferredLighting program in the SDK capture.')
    stage, = matches
    payloads = check_native_shader(request, native, stage, sdk.file(stage['artifact'], 'artifact'))
    sample = check_viewport_sample(request / 'viewport.ppm', observation, sdk)
    files = []

    def attach(relative, kind, original):
        if original != request / relative:
            target = request / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(original, target)
        files.append(dict(path=relative, kind=kind, sha256=capture.digest(original.read_bytes())))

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
                world=observation['world'], frame=native['capturedFrame'], bundleBytes=verified['fileBytes'], sample=sample,
                captureMilliseconds=observation['captureMilliseconds'], nativeViewerReplay='unverified')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('editor_tests', type=Path)
    parser.add_argument('sdk_bundle', type=Path)
    parser.add_argument('output', type=Path, help='fresh directory for a detached Editor capture')
    parser.add_argument('--emission', type=float, default=0.5, choices=[0.5, 0.75])
    args = parser.parse_args()
    require(sys.platform == 'darwin', 'Run this fixture on macOS with Metal capture support.')
    sdk = evidence.Output(args.sdk_bundle.resolve(), OUTPUT)
    executable = args.editor_tests.resolve()
    output = args.output.resolve()
    output.mkdir()
    with tempfile.TemporaryDirectory(prefix='ludus-editor-g5-') as directory:
        project = Path(directory)
        write_world(project, args.emission)
        runtime = project / 'fixture.lurgrt'
        shutil.copyfile(sdk.file(sdk.metadata['graph'], 'graph'), runtime)
        shutil.copyfile(sdk.file('graph-resources.json', 'graph'), runtime.with_suffix('.lurgrt.resources.json'))
        environment = dict(os.environ, QT_QPA_PLATFORM='offscreen', MTL_CAPTURE_ENABLED='1',
                           LUDUS_G5_WORLD_PROJECT=str(project), LUDUS_G5_RUNTIME_PACKAGE=str(runtime))
        subprocess.run([str(executable), '[.world-graphics-capture]'], cwd=project, env=environment,
                       timeout=240, check=True)
        request = select_one((project / 'out/captures').iterdir(), 'Editor capture directory')
        report = pack_case(sdk, executable, project, request, output / 'bundle')
    require(capture.verify(output / 'bundle')['id'] == report['editorCapture'], 'A wrong bundle reopened off-tree.')
    (output / 'result.json').write_bytes(capture.encode(report))


if __name__ == '__main__':
    try:
        main()
    except (OSError, RuntimeError, ToolingError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(str(error))
