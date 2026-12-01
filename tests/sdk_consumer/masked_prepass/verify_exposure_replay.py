"""Replay the detached Linux exposure and texture pairs under qrenderdoc --python."""

import os
from pathlib import Path
import traceback

import renderdoc as rd

from verify_exposure import CAMERAS, OUTPUT, require
from ludus_tools import capture_evidence as evidence
from ludus_tools import graphics_capture as capture

EMISSION_COVERAGE_SLOT = 2  # GBufferOutput.EmissionCoverage in renderer_deferred_material.lusl.
DEPTH_TOLERANCE = 1e-6


def walk_actions(actions, structured, parents=()):
    # Match the G3 verifier's traversal of instantiated actions and enclosing scopes.
    for action in actions:
        yield action, parents
        yield from walk_actions(action.children, structured, parents + (action.GetName(structured),))


def replay(output):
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
        points = (CAMERAS[output.metadata['camera']][1], (0, 0))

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
        rgba = bytes(controller.GetTextureData(display, rd.Subresource()))
        rgb = bytes(channel for position in range(0, len(rgba), 4) for channel in rgba[position:position + 3])
        require(rgb == output.display, 'Replay display differs from the producer frame')
        return dict(captureId=output.capture['id'], materialEvent=material[-1], resolveEvent=resolve[0],
                    emissionResource=str(emission), emissionName=names.get(emission), materialSamples=material_values,
                    depthResource=str(depth), depthName=names.get(depth), depthSamples=depth_values,
                    depthExport=str(depth_export), depthExportName=names.get(depth_export),
                    displayResource=str(display), displayName=names.get(display), displaySha256=capture.digest(rgb))
    finally:
        if controller is not None:
            controller.Shutdown()
        native.Shutdown()


def main():
    directory = Path(os.environ['LUDUS_RENDERDOC_CAPTURE_DIRECTORY']).resolve()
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
    with (directory / 'renderdoc-replay.json').open('xb') as stream:
        stream.write(capture.encode({'viewer': rd.GetVersionString(), 'captureResults': results,
                                     'sourceStepping': 'requires direct viewer inspection'}))


# qrenderdoc runs its startup script before opening a GUI. Match the G3 verifier's
# explicit process exit so a headless qualification reports the outcome promptly.
try:
    main()
except Exception:
    traceback.print_exc()
    os._exit(1)
os._exit(0)
