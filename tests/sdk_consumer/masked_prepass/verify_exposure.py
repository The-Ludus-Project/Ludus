#!/usr/bin/env python3
"""Capture and independently check the installed clustered-deferred exposure fixture."""

import argparse
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'scripts/python'))
from ludus_tools import capture_evidence as evidence
from ludus_tools import graphics_capture as capture
from ludus_tools import render_graph_build
from ludus_tools.errors import ToolingError

WIDTH, HEIGHT = 96, 64
TOLERANCE = 0.025  # Absolute scene-linear error across the two 8-bit readbacks.
SHARED_RANGE = 4 * TOLERANCE
CAMERAS = {'center': (0, (40, 32)), 'shifted': (0.125, (46, 32))}
EXPOSURES = {'low': 1, 'high': 2}
DISPLAY_TRANSFORM = 'Reinhard then sRGB'
OUTPUT = 'output.json'
WORLD = {
    'fixture': 'SDK masked overlap', 'depth': 'reverse-Z',
    'triangle': [[-0.5, -0.5, 0.5], [0.5, -0.5, 0.5], [0, 0.5, 0.5]],
    'uv': [[0, 0], [1, 0], [0.5, 1]], 'normal': [0, 0, 1], 'meshZOffsets': [-0.25, 0, 0.25],
    'emission': [[0.25, 0, 0], [0, 0.5, 0], [0, 0, 0.75]], 'maskedAlpha': [0, 255],
}
MASK_TEXTURES = {'original': bytes((21, 77, 138, 0, 21, 77, 138, 255)),
                 'updated': bytes((21, 77, 138, 255, 21, 77, 138, 0))}
SHADER_MARKER = b'synthetic-g5-shader-comment-marker'


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def encode_display(value):
    tone_mapped = value / (1 + value)
    encoded = 12.92 * tone_mapped if tone_mapped <= 0.0031308 else 1.055 * tone_mapped ** (1 / 2.4) - 0.055
    return round(255 * encoded)


def decode_display(value):
    encoded = value / 255
    tone_mapped = encoded / 12.92 if encoded <= 0.04045 else ((encoded + 0.055) / 1.055) ** 2.4
    # A saturated byte cannot establish a finite pre-curve sample.
    return tone_mapped / (1 - tone_mapped) if value < 255 else math.nan


def read_fixture(directory, camera, exposure, display_file, texture, patch_emission, patch_channel):
    display = evidence.take_file(directory / display_file, WIDTH * HEIGHT * 4)
    bypass = evidence.take_file(directory / 'linear-control.rgba8', WIDTH * HEIGHT * 4)
    _, (x, y) = CAMERAS[camera]
    sample = (y * WIDTH + x) * 4
    expected = [0, 0, 0]
    expected[patch_channel] = encode_display(patch_emission * exposure)
    if texture == 'updated':
        expected = [0, 0, encode_display(0.75 * exposure)]
    require(all(abs(actual - wanted) <= 2 for actual, wanted in zip(display[sample:sample + 3], expected)),
            f'{camera} at exposure {exposure}: displayed emissive patch differs from the independent calculation')
    require(abs(bypass[sample + 1] / 255 - patch_emission) <= 1 / 255, 'Tone-map bypass does not match the known patch')
    require(display[:3] == b'\0\0\0' and bypass[:3] == b'\0\0\0', 'Background pixel changed')
    rgb = bytes(channel for pixel in range(0, len(display), 4) for channel in display[pixel:pixel + 3])
    scene_linear = b''.join(struct.pack('<f', decode_display(value)) for value in display[patch_channel::4])
    tone_bypass = b''.join(struct.pack('<f', value / 255) for value in bypass[1::4])
    return rgb, scene_linear, tone_bypass


def capture_run(executable, directory, variant, camera, launcher, resource_trial=None, *, saved_world=None):
    directory.mkdir()
    environment = os.environ.copy()
    if sys.platform == 'darwin':
        environment['MTL_CAPTURE_ENABLED'] = '1'
    command = [*launcher, str(executable), '--capture-exposure', str(directory), variant, camera]
    if saved_world is not None:
        (directory / 'world.json').write_bytes(saved_world)
        command.append('saved-world')
    elif resource_trial is not None:
        command.append(resource_trial)
    started = time.perf_counter()
    subprocess.run(command, cwd=executable.parent, env=environment, check=True, timeout=240)
    seconds = time.perf_counter() - started
    manifests = sorted(directory.glob('*.manifest.json'), key=lambda path: evidence.document(path)['request'])
    require(len(manifests) == (2 if resource_trial in ('updated', 'unchanged') else 1), f'Unexpected completed capture count in {directory}')
    return manifests, seconds


def record_capture(build, directory, manifest, variant, camera, sdk, elapsed, destination, *,
                   display_file='display.rgba8', texture='original', scene_revision=1, patch_emission=0.5, patch_channel=1,
                   retain_resolve_map=False):
    graph_name = 'ExposureLow' if variant == 'low' else 'ExposureHigh'
    generated = build / 'ludus-graphs/ludus_sdk_masked_prepass' / graph_name
    graph_package = generated / f'{graph_name}.lurgrt'
    build_report = evidence.document(generated / 'package/build-report.json')
    generation = generated / 'package/generations' / build_report['generation']
    package = render_graph_build.verify_package(generation)
    metadata = evidence.document(generated / f'{graph_name}.lurgrt.resources.json')
    require(metadata['generation'] == build_report['generation'] and
            metadata['runtime_sha256'] == capture.digest(graph_package.read_bytes()), 'Cooked graph identity differs')
    exposure = EXPOSURES[variant]
    rgb, linear, bypass = read_fixture(directory, camera, exposure, display_file, texture, patch_emission, patch_channel)
    attachments = directory / f'inputs-{scene_revision}'
    attachments.mkdir()
    files = []

    def record(name, kind, data):
        path = attachments / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        files.append(dict(path=name, kind=kind, sha256=capture.digest(data)))
        return name

    emission = [WORLD['emission'][0], [0, patch_emission, 0], WORLD['emission'][2]]
    world_bytes = capture.encode({**WORLD, 'emission': emission})
    if (directory / 'world.json').is_file():
        saved_world = (directory / 'world.json').read_bytes()
        require(saved_world == world_bytes, 'The executed World differs from the expected fixture edit.')
        world_bytes = saved_world
    world = record('world.json', 'world', world_bytes)
    graph = record('executed.lurgrt', 'graph', graph_package.read_bytes())
    record('graph-resources.json', 'graph', capture.encode(metadata))
    authored_graph = build / graph_name / 'main.lurender.json'
    record('main.lurender.json', 'graph', authored_graph.read_bytes())
    graph_family = evidence.document(authored_graph)
    default = next(configuration for configuration in graph_family['configurations'] if configuration['id'] == 'Default')
    for node in default['nodes']:
        if node['kind'] == 'ToneMap':
            require(node.pop('exposure') == exposure, 'Saved authored exposure differs from the fixture setting')
    family = record('graph-family.json', 'graph', capture.encode(graph_family))
    record('rasterize.lurender.json', 'graph', (build / graph_name / 'rasterize.lurender.json').read_bytes())
    record('sdk.json', 'recipe', sdk.read_bytes())
    camera_input = record('camera.json', 'recipe', capture.encode({'clipOffsetX': CAMERAS[camera][0], 'depth': 'reverse-Z'}))
    display = record('display.rgb8', 'output', rgb)
    channel = ('red', 'green', 'blue')[patch_channel]
    linear_file = record(f'post-exposure-{channel}.f32le', 'output', linear)
    control = record('tone-map-bypass-green.f32le', 'resource', bypass)
    recipe_data = {'tolerance': TOLERANCE, 'exposure': exposure, 'camera': camera, 'sample': CAMERAS[camera][1]}
    if texture == 'original':
        recipe_data.update(intermediate=control, intermediateKind='separate tone-map bypass frame')
    recipe = record('recipe.json', 'recipe', capture.encode(recipe_data))
    mask_bytes = MASK_TEXTURES[texture]
    if scene_revision == 2:
        require((directory / 'mask.rgba8').read_bytes() == mask_bytes, 'Produced mask differs from the expected version')
    mask = record('mask.rgba8', 'resource', mask_bytes)
    record('texture-version.json', 'resource', capture.encode({'asset': 'masked triangle albedo', 'path': mask,
                    'sha256': capture.digest(mask_bytes), 'version': 2 if texture == 'updated' else 1,
                    'sceneRevision': scene_revision}))
    record('timing.json', 'diagnostic', capture.encode({'captureProcessSeconds': elapsed}))
    record(OUTPUT, 'output', capture.encode({'format': evidence.OUTPUT_FORMAT, 'version': 1,
           'stage': f'clustered-deferred display export, inverse sRGB and Reinhard, {channel} channel',
           'encoding': evidence.LINEAR, 'colorTransform': DISPLAY_TRANSFORM, 'extent': [WIDTH, HEIGHT],
           'world': world, 'graph': graph, 'graphFamily': family, 'cameraInput': camera_input, 'camera': camera,
           'exposure': exposure, 'recipe': recipe, 'display': display, 'linear': linear_file}))
    shaders = []
    native = evidence.document(manifest)
    profile = {'Metal': 'metal', 'Vulkan': 'spirv'}[native['backend']]
    variant_keys = {key for choice in build_report['inventory']['choices'] if choice['configuration'] == 'Default'
                    for key in choice['profiles'].get(profile, {}).get('stages', {}).values()}
    require(variant_keys, 'The build inventory names no stage for the captured configuration')
    for program in package['programs']:
        if program['profile'] != profile or program['key'] not in variant_keys:
            continue
        descriptor = program['descriptor']
        stage_directory = generation / 'programs' / program['key']
        artifact_bytes = (stage_directory / descriptor['artifact']).read_bytes()
        require(capture.digest(artifact_bytes) == descriptor['sha256'], 'Mismatched cooked stage')
        artifact = record(f"shaders/{program['id']}/{descriptor['artifact']}", 'artifact', artifact_bytes)
        authored_source = descriptor.get('source_map', {}).get('function')
        source_path = generation / 'sources' / authored_source if isinstance(authored_source, str) else None
        directory_name = f"shaders/{program['id']}"
        keep_map = retain_resolve_map and program['id'] == 'DeferredLighting'
        source = None
        if source_path is not None and source_path.is_file():
            relative = authored_source if keep_map else source_path.name
            source = record(f'{directory_name}/{relative}', 'source', source_path.read_bytes())
            if authored_source.endswith('.lusl.slang'):
                # Preserve the original LUSL alongside the lowered input named by the stage map.
                original = source_path.with_suffix('')
                record(f'{directory_name}/{original.name}', 'source', original.read_bytes())
        debug = None
        if keep_map:
            debug = record(f'{directory_name}/stage.json', 'debug', (stage_directory / 'stage.json').read_bytes())
            wrapper = descriptor['source_map']['wrapper']
            record(f'{directory_name}/{wrapper}', 'source', (stage_directory / wrapper).read_bytes())
        shaders.append(dict(program=program['id'], stage=descriptor['stage'], entry=descriptor['entry'],
                            artifact=artifact, source=source, debug=debug))
    require(shaders, 'No matching shader stages were exported')
    receipt = attachments / 'producer.json'
    receipt.write_bytes(capture.encode({'format': capture.RECEIPT_FORMAT, 'version': 1,
                        'capture': capture.capture_binding(manifest),
                        'producer': {'role': 'Standalone', 'revision': evidence.document(sdk)['source_revision']},
                        'files': files, 'shaders': shaders}))
    capture.pack(manifest, destination, receipt_path=receipt)


def check_resource_trials(root):
    results = {}
    for trial in ('updated', 'unchanged'):
        before, after = (evidence.Output(root / f'{trial}-{phase}', OUTPUT) for phase in ('before', 'after'))
        require(after.capture['capture']['capturedFrame'] > before.capture['capture']['capturedFrame'],
                'Texture control did not capture a later frame')
        require(before.inputs['graph'] == after.inputs['graph'] and before.capture['shaders'] == after.capture['shaders'],
                'Texture trial changed the executed graph or shader generation')
        changed = trial == 'updated'
        require((before.display != after.display) == changed, 'Unexpected texture update result')
        resources = [evidence.document(output.file('texture-version.json', 'resource')) for output in (before, after)]
        require((resources[0]['sha256'] != resources[1]['sha256']) == changed, 'Unexpected recorded texture identity')
        manifests = [evidence.document(output.bundle / capture.BUNDLE_NAME) for output in (before, after)]
        payloads = []
        for manifest in manifests:
            indexed = {}
            for path, entry in manifest['nativeFiles'].items():
                if entry and 'sha256' in entry:
                    indexed.setdefault((entry['sha256'], entry['bytes']), []).append(path)
            payloads.append(indexed)
        common = [dict(sha256=key[0], storedBytes=key[1], before=payloads[0][key], after=payloads[1][key])
                  for key in sorted(payloads[0].keys() & payloads[1].keys()) if key[1] > 0]
        results[trial] = dict(captures=[before.capture['id'], after.capture['id']], resources=resources,
            bundleBytes=[value['fileBytes'] for value in manifests],
            nativeAliases=[sum(bool(entry and 'alias' in entry) for entry in value['nativeFiles'].values()) for value in manifests],
            repeatedNativePayloads=common,
            processSeconds=evidence.document(after.file('timing.json', 'diagnostic'))['captureProcessSeconds'])
    (root / 'resource-updates.json').write_bytes(capture.encode(results))


def write_review(root):
    entries = []
    outputs = {}
    for camera in CAMERAS:
        for variant, exposure in EXPOSURES.items():
            name = f'{camera}-{variant}'
            output = evidence.Output(root / name, OUTPUT)
            outputs[camera, exposure] = output
            entries.append({**output.reference(name), 'camera': camera, 'exposure': exposure})
    low, high = (outputs['center', exposure] for exposure in EXPOSURES.values())
    index = root / 'index.json'
    index.write_bytes(capture.encode({'format': evidence.INDEX_FORMAT, 'version': 1, 'worldSha256': low.inputs['world'],
                      'graphFamilySha256': low.inputs['graphFamily'],
                      'cameras': list(CAMERAS), 'exposures': list(EXPOSURES.values()), 'entries': entries}))
    require(len(evidence.lookup(index, camera='center')) == 2 and len(evidence.lookup(index, exposure=1)) == 2,
            'The detached index cannot recover the requested pairs')
    still = root / 'exposure.ppm'
    reference = evidence.export_still(root, 'center-high', OUTPUT, still)
    (root / 'exposure.still.json').write_bytes(capture.encode(reference))
    require(evidence.inspect_still(root, still)['captureId'] == high.capture['id'], 'Still opened a different capture')
    sample = CAMERAS['center'][1]
    note = root / 'investigation.json'
    note.write_bytes(capture.encode({'format': evidence.NOTE_FORMAT, 'version': 1,
                     'captureIds': [low.capture['id'], high.capture['id']], 'sample': sample,
                     'observation': 'The emissive patch is brighter at exposure 2.',
                     'explanation': 'The resolve applied the authored exposure.',
                     'alternative': 'The patch itself became more emissive.'}))
    claim = evidence.check_note(low, high, note)
    comparison = evidence.compare(low, high, sample, SHARED_RANGE, root / 'comparison.html')
    require(comparison['difference'] > 0, 'The captured forward comparison has the wrong sign')
    (root / 'result.json').write_bytes(capture.encode({'reproduction': claim, 'comparison': comparison,
                     'indexBytes': index.stat().st_size, 'stillReferenceBytes': len(capture.encode(reference)),
                     'viewerReplay': 'unverified', 'sourceStepping': 'unverified'}))


def recapture(original, build, sdk, root, staged, launcher):
    recorded = evidence.Output(original, OUTPUT)
    recipe = evidence.document(recorded.file(recorded.metadata['recipe'], 'recipe'))
    camera, exposure, sample = (recipe.get(field) for field in ('camera', 'exposure', 'sample'))
    require(camera in CAMERAS and exposure in EXPOSURES.values() and sample == list(CAMERAS[camera][1]) and
            camera == recorded.metadata['camera'] and exposure == recorded.metadata['exposure'],
            'The recapture recipe lacks the recorded camera, exposure or sample.')
    require(capture.digest(sdk.read_bytes()) == recorded.files['sdk.json']['sha256'], 'SDK identity differs.')
    require(capture.digest(capture.encode(WORLD)) == recorded.inputs['world'], 'World inputs differ.')
    variant = next(name for name, value in EXPOSURES.items() if value == exposure)
    directory = staged.parent / 'recapture'
    manifests, duration = capture_run(staged, directory, variant, camera, launcher)
    manifest, = manifests
    destination = root / 'recaptured'
    record_capture(build, directory, manifest, variant, camera, sdk, duration, destination)
    new = evidence.Output(destination, OUTPUT)
    require(recorded.capture['id'] != new.capture['id'] and recorded.inputs['graph'] == new.inputs['graph'],
            'Expected a new capture of the original cooked graph.')
    require(recorded.capture['shaders'] == new.capture['shaders'], 'Recapture used a different shader generation.')
    verification = evidence.reproduce(recorded, new, sample)
    (root / 'recapture.json').write_bytes(capture.encode({'original': recorded.capture['id'],
                     'recaptured': new.capture['id'], 'processSeconds': duration, 'verification': verification}))


def record_disclosure(root, producer_path):
    original, omitted = (root / name for name in ('center-low', 'source-omitted'))
    complete, sparse = (evidence.document(bundle / capture.BUNDLE_NAME) for bundle in (original, omitted))
    require(complete['capture'] == sparse['capture'] and not sparse['evidenceFiles'],
            'Omitting contributed source must leave the recorded native artifact intact.')
    path_marker = producer_path.name
    checks = {'producerPath': (path_marker.encode(), path_marker.encode('utf-16-le')),
              'authoredComment': (SHADER_MARKER,), 'textureBytes': (MASK_TEXTURES['original'],)}

    def find_markers(bundle, paths):
        found = {name: [] for name in checks}
        for path in paths:
            data = (bundle / path).read_bytes()
            for name, variants in checks.items():
                if any(marker in data for marker in variants):
                    found[name].append(path)
        return found

    native = ['native/' + name for name, entry in complete['nativeFiles'].items() if entry and 'bytes' in entry]
    attached = ['evidence/' + name for name in complete['evidenceFiles']]
    evidence_markers = find_markers(original, attached)
    require(evidence_markers['authoredComment'] and evidence_markers['textureBytes'], 'Missing synthetic evidence markers.')
    (root / 'disclosure.json').write_bytes(capture.encode({'captureId': complete['id'],
        'manifestMatches': find_markers(original, [capture.BUNDLE_NAME, capture.MANIFEST_NAME, capture.RECEIPT_NAME]),
        'nativeMatches': find_markers(original, native), 'attachmentMatches': evidence_markers,
        'attachmentBytes': complete['fileBytes'] - sparse['fileBytes'],
        'opaqueNativeFields': 'Raw byte search only. Unmatched native markers require direct viewer inspection.',
        'sourceOmittedNativeIdentity': sparse['capture'], 'sourceOmittedReplay': 'unverified'}))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    parser.add_argument('sdk_manifest', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--launcher', action='append', default=[], help='native launcher argument, given in order')
    parser.add_argument('--reproduce-from', type=Path, help='recapture one recorded setting and verify its numeric claim')
    args = parser.parse_args()
    build, sdk, root = (entry.resolve() for entry in (args.build, args.sdk_manifest, args.output))
    root.mkdir()
    with tempfile.TemporaryDirectory(prefix='synthetic-g5-producer-only-') as producer:
        stage = Path(producer)
        installed = stage / 'ludus_sdk_masked_prepass'
        shutil.copy2(build / installed.name, installed)
        if args.reproduce_from is not None:
            recapture(args.reproduce_from, build, sdk, root, installed, args.launcher)
            print(f'Independent SDK recapture verified at {root}')
            return
        for camera in CAMERAS:
            for variant in EXPOSURES:
                name = f'{camera}-{variant}'
                directory = stage / name
                manifests, duration = capture_run(installed, directory, variant, camera, args.launcher)
                manifest, = manifests
                record_capture(build, directory, manifest, variant, camera, sdk, duration, root / name,
                               retain_resolve_map=True)
                if name == 'center-low':
                    capture.pack(manifest, root / 'source-omitted')
        for trial in ('updated', 'unchanged'):
            directory = stage / trial
            (first, second), duration = capture_run(installed, directory, 'low', 'center', args.launcher, trial)
            record_capture(build, directory, first, 'low', 'center', sdk, duration, root / f'{trial}-before',
                           display_file='before.rgba8')
            record_capture(build, directory, second, 'low', 'center', sdk, duration, root / f'{trial}-after',
                           texture='updated' if trial == 'updated' else 'original', scene_revision=2)
    write_review(root)
    check_resource_trials(root)
    record_disclosure(root, stage)
    print(f'Detached SDK evidence verified at {root}')


if __name__ == '__main__':
    try:
        main()
    except (OSError, RuntimeError, ToolingError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(str(error))
