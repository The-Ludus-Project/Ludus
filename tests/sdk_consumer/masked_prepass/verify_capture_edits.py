"""Run the detached SDK material diagnosis and shader-generation trials."""

import argparse
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import sys
import tempfile

from verify_exposure import (CAMERAS, OUTPUT, TOLERANCE, WORLD, capture, capture_run, encode_display,
                             evidence, record_capture, require, ToolingError)

EXECUTABLE = 'ludus_sdk_masked_prepass'
SOURCE = Path(__file__).resolve().parent
BRIGHT_EMISSION = 0.75
PATCH = CAMERAS['center'][1]


def produce(build, sdk, stage, destination, launcher, *, variant='low', emission=0.5, channel=1):
    executable = stage / EXECUTABLE
    shutil.copy2(build / EXECUTABLE, executable)
    with tempfile.TemporaryDirectory(dir=stage) as directory:
        run = Path(directory) / 'capture'
        saved_world = stage / 'world.json'
        (manifest,), seconds = capture_run(executable, run, variant, 'center', launcher,
                                           saved_world=saved_world.read_bytes())
        record_capture(build, run, manifest, variant, 'center', sdk, seconds, destination,
                       patch_emission=emission, patch_channel=channel, retain_resolve_map=True)


def patch_rgb(output):
    offset = 3 * (PATCH[1] * output.width + PATCH[0])
    return list(output.display[offset:offset + 3])


def material_observation(output):
    recipe = output.read_document(output.metadata['recipe'], 'recipe')
    bypass = output.read_linear(recipe['intermediate'], 'resource')
    position = PATCH[1] * output.width + PATCH[0]
    world = output.read_document(output.metadata['world'], 'world')
    emission = world['emission'][1][1]
    require(abs(bypass[position] - emission) <= 1 / 255, 'Bypass frame disagrees with the recorded material.')
    expected = emission * output.metadata['exposure']
    require(abs(output.linear[position] - expected) <= TOLERANCE, 'Display readback disagrees with emission × exposure.')
    return dict(captureId=output.capture['id'], sample=PATCH, displayRgb=patch_rgb(output),
                materialEmission=emission, bypassGreen=bypass[position], exposure=output.metadata['exposure'],
                measuredLinear=output.linear[position], expectedLinear=expected, graphSha256=output.inputs['graph'])


def run_material(build, sdk, root, launcher):
    reviewer = root / 'review'
    reviewer.mkdir()
    names = ['capture-a', 'capture-b']
    secrets.SystemRandom().shuffle(names)
    trials = [('baseline', 'low', 0.5), (names[0], 'high', 0.5), ('restore-1', 'low', 0.5),
              (names[1], 'low', BRIGHT_EMISSION), ('restore-2', 'low', 0.5)]
    with tempfile.TemporaryDirectory(prefix='ludus-diagnosis-') as stage:
        saved_world = Path(stage) / 'world.json'
        baseline = capture.encode(WORLD)
        saved_world.write_bytes(baseline)
        for name, variant, emission in trials:
            if emission == BRIGHT_EMISSION:
                edited = evidence.document(saved_world)
                edited['emission'][1][1] = emission
                saved_world.write_bytes(capture.encode(edited))
            elif name == 'restore-2':
                saved_world.write_bytes(baseline)
            produce(build, sdk, Path(stage), reviewer / name, launcher, variant=variant, emission=emission)
    report = check_material(reviewer)
    expected = {names[0]: 'exposure', names[1]: 'material'}
    require(report['diagnosis'] == expected, 'Detached diagnosis differs from the producer interventions.')
    (root / 'producer-results.json').write_bytes(capture.encode({**report, 'answerKey': expected}))


def check_material(reviewer):
    names = ('capture-a', 'capture-b')
    outputs = {name: evidence.Output(reviewer / name, OUTPUT) for name in ('baseline', *names, 'restore-1', 'restore-2')}
    base = outputs['baseline']
    baseline_world = base.read_document(base.metadata['world'], 'world')
    results = {name: material_observation(output) for name, output in outputs.items()}
    require(len({result['captureId'] for result in results.values()}) == len(outputs), 'Expected five distinct captures.')
    for name, output in outputs.items():
        world = output.read_document(output.metadata['world'], 'world')
        world['emission'][1][1] = baseline_world['emission'][1][1]
        require(world == baseline_world, f'{name} changed World inputs outside the emitting patch.')
        for field in ('cameraInput', 'graphFamily'):
            require(output.inputs[field] == base.inputs[field], f'{name} changed {field}')
        require(output.metadata['stage'] == base.metadata['stage'] and output.metadata['extent'] == base.metadata['extent']
                and output.capture['shaders'] == base.capture['shaders']
                and output.capture['capture']['backend'] == base.capture['capture']['backend'], 'Capture setup changed.')
    for name in ('restore-1', 'restore-2'):
        restored = outputs[name]
        require(restored.display == base.display and restored.inputs == base.inputs, f'{name} did not restore baseline.')
    diagnosis = {}
    for name in names:
        output = outputs[name]
        material_changed = results[name]['bypassGreen'] != results['baseline']['bypassGreen']
        exposure_changed = results[name]['exposure'] != results['baseline']['exposure']
        require(material_changed != exposure_changed, f'{name} did not isolate a single cause.')
        require((output.inputs['world'] != base.inputs['world']) == material_changed and
                (output.inputs['graph'] != base.inputs['graph']) == exposure_changed,
                f'{name} disagrees with the saved World or graph.')
        require(patch_rgb(base)[1] < patch_rgb(output)[1] < 255, f'{name} did not brighten without clipping.')
        diagnosis[name] = 'material' if material_changed else 'exposure'
    require(set(diagnosis.values()) == {'material', 'exposure'}, 'Expected one intervention of each kind.')
    return dict(observations=results, diagnosis=diagnosis, intermediate='separate tone-map bypass frame',
                nativeReplay='unverified', blindedReviewer='pending')


def check_mapping_control(original, replacement, relative, directory):
    controlled = directory / 'control'
    shutil.copytree(original, controlled, symlinks=True)
    mapping = controlled / 'evidence' / relative
    if replacement is None:
        mapping.unlink()
    else:
        shutil.copyfile(replacement, mapping)
    try:
        capture.verify(controlled)
    except ToolingError as error:
        expected_code = 'GraphicsCaptureMissing' if replacement is None else 'GraphicsCaptureMismatch'
        require(error.code == expected_code and relative in str(error),
                f'Unexpected mapping diagnostic: {error}')
        return str(error)
    raise RuntimeError('The bundle verifier accepted an incompatible or missing shader map.')


def metal_shader_evidence(output, stage, authored_path, statement_line):
    artifact = output.file(stage['artifact'], 'artifact').read_bytes()
    # Metal's runtime source payload may retain the C string terminator.
    hashes = {stage['artifactSha256'], capture.digest(artifact + bytes(1))}
    native = evidence.document(output.bundle / capture.BUNDLE_NAME)['nativeFiles']
    matches = [path for path, entry in native.items() if entry and entry.get('sha256') in hashes]
    require(matches, 'The native Metal trace does not contain the exact packaged resolve shader.')
    filename, line = None, 0
    mapped = []
    for text in artifact.decode().splitlines():
        directive = re.fullmatch(r'#line (\d+)(?: "([^"]+)")?', text)
        if directive:
            line = int(directive[1])
            if directive[2]:
                filename = directive[2]
        else:
            if filename == authored_path and line == statement_line and text.strip():
                mapped.append(text.strip())
            line += 1
    return dict(nativePayload=matches, emittedLinesAtHelperStatement=mapped)


def check_revisions(root):
    records = []
    outputs = [evidence.Output(root / name, OUTPUT) for name in ('first', 'second')]
    for output, swizzle, channel in zip(outputs, ('grb', 'rbg'), (0, 2)):
        matches = [stage for stage in output.capture['shaders'] if stage['program'] == 'DeferredLighting']
        require(len(matches) == 1, 'Expected exactly one bound DeferredLighting shader.')
        stage, = matches
        descriptor = output.read_document(stage['debug'], 'debug')
        require(descriptor['sha256'] == stage['artifactSha256'] and descriptor['entry'] == stage['entry'] and
                descriptor['source_map']['function'] == 'main_shaders/lighting.slang', 'Source map names another stage.')
        mapping_root = output.file(stage['debug'], 'debug').parent
        mapped_source = mapping_root / descriptor['source_map']['function']
        require(mapped_source == output.file(stage['source'], 'source'), 'Map does not resolve the archived source path.')
        source = mapped_source.read_text(encoding='utf-8')
        statement = f'return color.{swizzle};'
        require(source.count(statement) == 1, 'The detached authored helper does not match the captured revision.')
        rgb = patch_rgb(output)
        require(abs(rgb[channel] - encode_display(0.5)) <= 2 and sum(rgb) == rgb[channel], 'Wrong revision pixel.')
        records.append(dict(captureId=output.capture['id'], frame=output.capture['capture']['capturedFrame'],
            native=output.capture['viewerArtifact'], graphSha256=output.inputs['graph'],
            generation=output.read_document('graph-resources.json', 'graph')['generation'], program=stage['program'],
            entry=stage['entry'], artifactSha256=stage['artifactSha256'], sourceSha256=output.files[stage['source']]['sha256'],
            mapSha256=output.files[stage['debug']]['sha256'], mapPath=stage['debug'], authoredPath=descriptor['source_map']['function'],
            statement=statement, line=source[:source.index(statement)].count('\n') + 1, sample=PATCH, rgb=rgb))
        if output.capture['capture']['backend'] == 'Metal':
            records[-1].update(metal_shader_evidence(output, stage, records[-1]['authoredPath'], records[-1]['line']))
    first, second = records
    for field in ('captureId', 'generation', 'sourceSha256', 'mapSha256', 'artifactSha256', 'rgb'):
        require(first[field] != second[field], f'Shader edit did not change {field}.')
    for field in ('entry', 'program', 'authoredPath', 'mapPath'):
        require(first[field] == second[field], f'Shader edit changed logical identity {field}.')
    require(outputs[0].inputs['world'] == outputs[1].inputs['world'] and
            outputs[0].inputs['graphFamily'] == outputs[1].inputs['graphFamily'] and
            outputs[0].inputs['cameraInput'] == outputs[1].inputs['cameraInput'], 'Shader trial inputs changed.')
    controls = {}
    for name, replacement in [('wrongRevision', outputs[1].file(second['mapPath'], 'debug')), ('missing', None)]:
        with tempfile.TemporaryDirectory() as directory:
            controls[name] = check_mapping_control(outputs[0].bundle, replacement, first['mapPath'], Path(directory))
    return dict(revisions=records, negativeControls=controls, bundledSourceText='verified', nativeReplay='unverified',
                viewerSourceDisplay='unverified', stepping='unverified')


def run_revisions(build, sdk, root, launcher, cmake):
    source = (SOURCE / 'revision_lighting.slang').read_text(encoding='utf-8')
    require(source.count('return color.grb;') == 1, 'Expected one editable helper statement.')
    # Keep the publication path, consumer binary and configured graph name fixed across the edit.
    authored = build / 'capture-revisions/main_shaders/lighting.slang'
    authored.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='ludus-revision-') as stage:
        (Path(stage) / 'world.json').write_bytes(capture.encode(WORLD))
        for name, channel, body in [('first', 0, source), ('second', 2, source.replace('return color.grb;', 'return color.rbg;'))]:
            authored.write_text(body, encoding='utf-8')
            subprocess.run([cmake, '-S', str(SOURCE), '-B', str(build),
                            f'-DLUDUS_SDK_CAPTURE_LIGHTING_SOURCE={authored}'], check=True)
            subprocess.run([cmake, '--build', str(build), '--target', EXECUTABLE], check=True)
            produce(build, sdk, Path(stage), root / name, launcher, channel=channel)
    (root / 'revisions.json').write_bytes(capture.encode(check_revisions(root)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='trial', required=True)
    for name in ('check-material', 'check-revisions'):
        offline = commands.add_parser(name, help='verify relocated evidence without the build or SDK')
        offline.add_argument('directory', type=Path)
    for name in ('material', 'revisions'):
        producer = commands.add_parser(name)
        producer.add_argument('build', type=Path, help='dedicated, configured masked-prepass SDK consumer build')
        producer.add_argument('sdk_manifest', type=Path)
        producer.add_argument('output', type=Path, help='new detached evidence directory')
        producer.add_argument('--launcher', action='append', default=[])
        if name == 'revisions':
            producer.add_argument('--cmake', default='cmake')
    args = parser.parse_args()
    if args.trial.startswith('check-'):
        verify = check_material if args.trial == 'check-material' else check_revisions
        print(capture.encode(verify(args.directory.resolve())).decode())
        return
    build, sdk, root = (path.resolve() for path in (args.build, args.sdk_manifest, args.output))
    root.mkdir()
    if args.trial == 'material':
        run_material(build, sdk, root, args.launcher)
    else:
        run_revisions(build, sdk, root, args.launcher, args.cmake)


if __name__ == '__main__':
    try:
        main()
    except (OSError, RuntimeError, ToolingError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(str(error))
