"""Replay detached Editor and SDK exposure, texture, material and shader trials under qrenderdoc --python."""

import os
from pathlib import Path
import struct
import sys
import traceback

import renderdoc as rd

# RenderDoc's startup script has no __file__, script directory or PYTHONPATH.
# A normal Python import/runpy invocation does supply the file identity.
try:
    helper_directory = (Path(__file__).resolve().parent if '__file__' in globals() else
                        Path(os.environ.get('LUDUS_G5_HELPER_DIRECTORY',
                                            'tests/sdk_consumer/masked_prepass')).resolve())
    sys.path.insert(0, str(helper_directory))
    from verify_exposure import CAMERAS, OUTPUT, require
    from ludus_tools import capture_evidence as evidence
    from ludus_tools import graphics_capture as capture
except Exception:
    os.write(2, traceback.format_exc().encode())
    os._exit(1)

EMISSION_COVERAGE_SLOT = 2  # GBufferOutput.EmissionCoverage in renderer_deferred_material.lusl.
DEPTH_TOLERANCE = 1e-6


def walk_actions(actions, structured, parents=()):
    # Match the G3 verifier's traversal of instantiated actions and enclosing scopes.
    for action in actions:
        yield action, parents
        yield from walk_actions(action.children, structured, parents + (action.GetName(structured),))


def read_resolve_parameters(output, controller, state):
    stages = [shader for shader in output.capture['shaders'] if shader['program'] == 'DeferredLighting']
    require(len(stages) == 1, 'Expected one packaged deferred lighting stage.')
    stage, = stages
    descriptor = output.read_document(stage['debug'], 'debug')
    layouts = [entry for entry in descriptor['interface']['entries'] if entry['name'] == 'deferredView']
    require(len(layouts) == 1, 'Missing deferredView in the verified shader interface.')
    layout, = layouts
    reflection = state.GetShaderReflection(rd.ShaderStage.Pixel)
    require(reflection is not None and capture.digest(bytes(reflection.rawBytes)) == stage['artifactSha256'],
            'The replayed fragment shader differs from the packaged resolve.')
    # RenderDoc 1.36 PipeState.GetConstantBlock takes the reflection index, not the Vulkan binding.
    indices = [i for i, block in enumerate(reflection.constantBlocks)
               if block.fixedBindNumber == layout['binding'] and block.fixedBindSetOrSpace == 0]
    require(len(indices) == 1, 'The replayed resolve lacks the deferredView constant buffer.')
    bound = state.GetConstantBlock(rd.ShaderStage.Pixel, indices[0], 0).descriptor
    # DeferredViewParameters.Options.z is the fused ToneMap exposure multiplier.
    offset = layout['offsets']['Options'] + 2 * struct.calcsize('<f')
    require(offset + 4 <= bound.byteSize, 'The bound view buffer does not contain the exposure.')
    value, = struct.unpack('<f', controller.GetBufferData(bound.resource, bound.byteOffset + offset, 4))
    require(value == output.metadata['exposure'], 'The bound resolve exposure differs from the recorded graph.')
    return dict(exposure=value, buffer=str(bound.resource), shaderSha256=stage['artifactSha256'],
                sourceFiles=len(reflection.debugInfo.files))


def replay(output, *, inspect_resolve=False, point=None):
    artifact = output.bundle / output.capture['viewerArtifact']
    require(artifact.suffix == '.rdc', 'This replay check requires a Vulkan RenderDoc artifact.')
    native = rd.OpenCaptureFile()
    controller = None
    try:
        require(native.OpenFile(str(artifact), '', None) == rd.ResultCode.Succeeded, 'Cannot open detached .rdc')
        status, controller = native.OpenCapture(rd.ReplayOptions(), None)
        require(status == rd.ResultCode.Succeeded, 'Cannot replay detached .rdc')
        names = {resource.resourceId: resource.name for resource in controller.GetResources()}
        textures = {texture.resourceId: texture for texture in controller.GetTextures()}
        actions = list(walk_actions(controller.GetRootActions(), controller.GetStructuredFile()))
        material = []
        resolve = []
        for action, parents in actions:
            if action.flags & rd.ActionFlags.Drawcall and action.numIndices > 0 and action.numInstances > 0:
                if 'Deferred/Material' in parents:
                    material.append(action.eventId)
                if 'Deferred/Lighting' in parents:
                    resolve.append(action.eventId)
        require(material and len(resolve) == 1 and material[-1] < resolve[0], 'Expected material draws then one resolve')
        controller.SetFrameEvent(material[-1], True)
        state = controller.GetPipelineState()
        targets = state.GetOutputTargets()
        require(len(targets) > EMISSION_COVERAGE_SLOT, 'Missing EmissionCoverage output slot')
        emission = targets[EMISSION_COVERAGE_SLOT].resource
        depth = state.GetDepthTarget().resource
        require(emission in textures and depth in textures and textures[depth].format.Name() == 'D32',
                'Missing material colour or D32 depth attachment')
        point = point or CAMERAS[output.metadata['camera']][1]
        points = (point, (0, 0))

        def samples(resource, channels):
            return [list(controller.PickPixel(resource, x, y, rd.Subresource(), rd.CompType.Float).floatValue[:channels])
                    for x, y in points]

        material_values = samples(emission, 3)
        depth_values = samples(depth, 1)
        for resource, field in ((emission, 'EmissionCoverage'), (depth, 'geometry depth')):
            require(any(usage.eventId == resolve[0] and usage.usage == rd.ResourceUsage.PS_Resource
                        for usage in controller.GetUsage(resource)), f'Resolve did not sample {field}')
        controller.SetFrameEvent(resolve[0], True)
        state = controller.GetPipelineState()
        depth_export = state.GetDepthTarget().resource
        require(depth_export in textures and textures[depth_export].format.Name() == 'D32', 'Missing resolve depth export')
        require(all(abs(current[0] - source[0]) <= DEPTH_TOLERANCE
                    for current, source in zip(samples(depth_export, 1), depth_values)),
                'Resolve exported different depth samples')
        display = state.GetOutputTargets()[0].resource
        require(display in textures and names.get(display, '').startswith('RenderGraph/Resource/'),
                'Missing named display export')
        require(textures[display].format.Name() == 'R8G8B8A8_UNORM', 'Unexpected display export format')
        require(all((textures[resource].width, textures[resource].height) == (output.width, output.height)
                    for resource in (emission, depth, depth_export, display)), 'Replay attachment extent differs')
        rgba = bytes(controller.GetTextureData(display, rd.Subresource()))
        rgb = bytes(channel for position in range(0, len(rgba), 4) for channel in rgba[position:position + 3])
        require(rgb == output.display, 'Replay display differs from the producer frame')
        parameters = read_resolve_parameters(output, controller, state) if inspect_resolve else None
        offset = (point[1] * output.width + point[0]) * 3
        return dict(displaySample=list(rgb[offset:offset + 3]), backgroundSample=list(rgb[:3]),
                    captureId=output.capture['id'], resolveParameters=parameters, materialEvent=material[-1], resolveEvent=resolve[0],
                    emissionResource=str(emission), emissionName=names.get(emission), materialSamples=material_values,
                    depthResource=str(depth), depthName=names.get(depth), depthSamples=depth_values,
                    depthExport=str(depth_export), depthExportName=names.get(depth_export),
                    displayResource=str(display), displayName=names.get(display), displaySha256=capture.digest(rgb))
    finally:
        if controller is not None:
            controller.Shutdown()
        native.Shutdown()


def replay_edits(directory, trial):
    results = {}
    names = (('baseline', 'capture-a', 'capture-b', 'restore-1', 'restore-2') if trial == 'material'
             else ('first', 'second'))
    for name in names:
        output = evidence.Output(directory / name, OUTPUT)
        result = replay(output, inspect_resolve=True)
        world = output.read_document(output.metadata['world'], 'world')
        require(result['materialSamples'] == [world['emission'][1], [0, 0, 0]] and
                all(abs(sample[0] - expected) <= DEPTH_TOLERANCE
                    for sample, expected in zip(result['depthSamples'], (.5, 0))),
                'Replayed material or depth differs at the patch or background.')
        results[name] = result
    if trial == 'material':
        baseline = results['baseline']
        diagnoses = {}
        for name in ('capture-a', 'capture-b'):
            changed_material = results[name]['materialSamples'] != baseline['materialSamples']
            changed_exposure = results[name]['resolveParameters']['exposure'] != baseline['resolveParameters']['exposure']
            require(changed_material != changed_exposure, 'The replay does not isolate one cause.')
            diagnoses[name] = 'Deferred/Material EmissionCoverage' if changed_material else 'Deferred/Lighting Options.z'
        require(len(set(diagnoses.values())) == 2, 'Expected two distinct first divergence points.')
        results['firstDivergence'] = diagnoses
    return results


def replay_exposure(directory):
    results = {}
    for first, second, is_texture, should_change in (
            ('center-low', 'center-high', False, True), ('shifted-low', 'shifted-high', False, True),
            ('updated-before', 'updated-after', True, True), ('unchanged-before', 'unchanged-after', True, False)):
        left, right = (evidence.Output(directory / name, OUTPUT) for name in (first, second))
        before, after = replay(left), replay(right)
        require((before['displaySha256'] != after['displaySha256']) == should_change, 'Display change differs from fixture')
        if not is_texture or not should_change:
            require(before['materialSamples'] == after['materialSamples'] and
                    before['depthSamples'] == after['depthSamples'], 'A control changed the G-buffer or depth')
        else:
            require(after['materialSamples'][0] == [0, 0, .75] and
                    abs(after['depthSamples'][0][0] - .75) <= DEPTH_TOLERANCE, 'Updated texture selected the wrong surface')
        require(before['materialSamples'] == [[0, .5, 0], [0, 0, 0]] and
                all(abs(sample[0] - target) <= DEPTH_TOLERANCE
                    for sample, target in zip(before['depthSamples'], (.5, 0))), 'Incorrect source samples')
        results[first], results[second] = before, after
    return results


def main():
    directory = Path(os.environ['LUDUS_RENDERDOC_CAPTURE_DIRECTORY']).resolve()
    trial = os.environ.get('LUDUS_RENDERDOC_CAPTURE_TRIAL', 'exposure')
    if trial.startswith('editor-'):
        from verify_editor_viewport import EditorOutput, TRIALS, check_trial
        trial = trial[len('editor-'):]
        results = {}
        for name in TRIALS[trial]:
            output = EditorOutput(evidence.view_path(directory, f'{name}/bundle'))
            result = replay(output, inspect_resolve=True, point=output.point)
            output.check_replay(result)
            results[name] = result
        check_trial(trial, results)
    elif trial == 'exposure':
        results = replay_exposure(directory)
    elif trial in ('material', 'revisions'):
        results = replay_edits(directory, trial)
    else:
        raise ValueError(f'Unknown replay trial {trial}')
    with (directory / 'renderdoc-replay.json').open('xb') as stream:
        stream.write(capture.encode({'viewer': rd.GetVersionString(), 'captureResults': results,
                                     'sourceStepping': 'requires direct viewer inspection'}))


# qrenderdoc runs its startup script before opening a GUI. Match the G3 verifier's
# explicit process exit so a headless qualification reports the outcome promptly.
try:
    main()
except Exception:
    # qrenderdoc redirects Python's stderr to its GUI console. Keep failures
    # visible in the caller's log even when the GUI never opens.
    os.write(2, traceback.format_exc().encode())
    os._exit(1)
os._exit(0)
