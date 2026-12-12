"""Replay the G3 fixture with qrenderdoc --python (RenderDoc's bundled Python).

Set LUDUS_RENDERDOC_CAPTURE_DIRECTORY to the fixture output root. Writes a replay
report and raw replay images there, exiting nonzero on any failed acceptance.
Both opaque and cutout-containing Default/ZPrepass pairs must agree exactly.

Thanks to Baldur Karlsson and RenderDoc contributors, Python API documentation,
"ReplayController", "PipeState", "ActionDescription" and "ResourceUsage", for the
replay/event/resource inspection API: https://renderdoc.org/docs/python_api/ .
Thanks also to Kostas Anagnostou, "How Unreal Renders
a Frame", Interplay of Light (2017), sections "Z-Prepass" and "Hi-Z buffer
generation": https://interplayoflight.wordpress.com/2017/10/25/how-unreal-renders-a-frame/ .
The adapted inspection checks actual draws and depth uses; marker names alone are insufficient.
"""

import hashlib
import json
import os
import platform
from pathlib import Path
import traceback

import renderdoc as rd


SAMPLE_PIXELS = ((30, 32), (40, 32), (56, 32), (0, 0))
# Absolute depth error admitted through RenderDoc's float pixel conversion.
DEPTH_TOLERANCE = 1e-6
SCENE_SCOPES = ("Main/raster/prepass", "Deferred/PrepassDepth", "Deferred/Material", "Deferred/Lighting")


def require(condition, message):
    # Required acceptance must also run under Python -O.
    if not condition:
        raise RuntimeError(message)


def walk_actions(actions, structured, parents=()):
    for action in actions:
        yield action, parents
        yield from walk_actions(action.children, structured, parents + (action.GetName(structured),))


def sample_depth(controller, resource):
    return [controller.PickPixel(resource, x, y, rd.Subresource(), rd.CompType.Float).floatValue[0]
            for x, y in SAMPLE_PIXELS]


def check_depth(samples, expected, description):
    require(len(samples) == len(expected), description + ": missing depth samples")
    require(all(abs(value - reference) <= DEPTH_TOLERANCE for value, reference in zip(samples, expected)),
            description + ": unexpected depth " + str(samples))


def replay_capture(directory):
    fixture = json.loads((directory / "fixture.json").read_text())
    package_identity = hashlib.sha256((directory / "package.lurgrt").read_bytes()).hexdigest()
    resource_map = json.loads((directory / "package.lurgrt.resources.json").read_text())
    require(resource_map["runtime_sha256"] == package_identity, "plan resource map belongs to a different package")
    require(resource_map["generation"] == fixture["generation"], "source generation mismatch")
    bundle = (directory / fixture["artifact"]).resolve()
    require(bundle.parent == directory.resolve(), "artifact escaped the request destination")
    paths = list(bundle.glob("*.rdc"))
    require(len(paths) == 1, "expected exactly the API-verified .rdc inside the request bundle")
    capture_path = paths[0]
    capture = rd.OpenCaptureFile()
    controller = None
    try:
        status = capture.OpenFile(str(capture_path), "", None)
        require(status == rd.ResultCode.Succeeded, "OpenFile: " + str(status))
        status, controller = capture.OpenCapture(rd.ReplayOptions(), None)
        require(status == rd.ResultCode.Succeeded, "OpenCapture: " + str(status))
        names = {resource.resourceId: resource.name for resource in controller.GetResources()}
        textures = {texture.resourceId: texture for texture in controller.GetTextures()}
        structured = controller.GetStructuredFile()
        events = []
        prepass = []
        transfers = []
        materials = []
        lighting = []
        for action, parents in walk_actions(controller.GetRootActions(), structured):
            if not action.flags & rd.ActionFlags.Drawcall or not any(scope in parents for scope in SCENE_SCOPES):
                continue
            # The marker only finds candidates: require an actual, nonempty draw,
            # inspect its bound attachments, and verify independent resource usage below.
            require(action.numIndices > 0 and action.numInstances > 0, "empty draw under " + str(parents))
            controller.SetFrameEvent(action.eventId, True)
            pipeline = controller.GetPipelineState()
            pipeline_id = pipeline.GetGraphicsPipelineObject()
            depth = pipeline.GetDepthTarget().resource
            require(depth in textures and textures[depth].format.Name() == "D32", "expected D32 attachment")
            require(textures[depth].width == fixture["width"] and textures[depth].height == fixture["height"],
                    "unexpected depth extent")
            row = {
                "event": action.eventId,
                "action": action.GetName(structured),
                "scopes": list(parents),
                "indices": action.numIndices,
                "instances": action.numInstances,
                "pipeline": str(pipeline_id),
                "pipelineName": names.get(pipeline_id, ""),
                "depth": str(depth),
                "depthName": names.get(depth, ""),
                "depthSamples": sample_depth(controller, depth),
                "colors": [{"resource": str(target.resource), "name": names.get(target.resource, "")}
                           for target in pipeline.GetOutputTargets() if target.resource != rd.ResourceId.Null()],
            }
            events.append(row)
            if "Main/raster/prepass" in parents:
                prepass.append((row, depth))
            elif "Deferred/PrepassDepth" in parents:
                transfers.append((row, depth))
            elif "Deferred/Material" in parents:
                materials.append((row, depth))
            elif "Deferred/Lighting" in parents:
                lighting.append((row, depth))

        require(materials and len(lighting) == 1, "missing actual G-buffer/lighting draws")
        if "lightingProgram" in fixture:
            require(lighting[0][0]["pipelineName"] == fixture["lightingProgram"], "wrong bound lighting pipeline name")
            require(all(row["pipelineName"] in fixture["gbufferPrograms"] for row, _ in materials),
                    "wrong bound G-buffer pipeline name")
        expected = (.25, .5 if fixture["hasAlphaMask"] else .75, .75, 0)
        check_depth(materials[-1][0]["depthSamples"], expected, "G-buffer depth")
        check_depth(lighting[-1][0]["depthSamples"], expected, "exported depth")
        usages = []
        if fixture["configuration"] == "ZPrepass":
            require(prepass and len(transfers) == 1, "missing actual geometry/transfer prepass draws")
            if "depthPrograms" in fixture:
                require(all(row["pipelineName"] in fixture["depthPrograms"] for row, _ in prepass),
                        "wrong bound geometry prepass pipeline name")
                require(transfers[0][0]["pipelineName"] == fixture["transferProgram"],
                        "wrong bound depth transfer pipeline name")
            source = prepass[-1][1]
            destination = transfers[0][1]
            transfer_event = transfers[0][0]["event"]
            require(source != destination and destination == materials[0][1], "depth transfer did not feed G-buffer")
            require(any(use.eventId == transfer_event and use.usage == rd.ResourceUsage.PS_Resource
                        for use in controller.GetUsage(source)), "transfer did not sample prepass depth")
            require(any(use.eventId == transfer_event and use.usage == rd.ResourceUsage.DepthStencilTarget
                        for use in controller.GetUsage(destination)), "transfer did not write destination depth")
            for row, depth in materials:
                require(depth == destination, "G-buffer depth changed after transfer")
                require(any(use.eventId == row["event"] and use.usage == rd.ResourceUsage.DepthStencilTarget
                            for use in controller.GetUsage(destination)), "G-buffer did not use destination depth")
            check_depth(prepass[-1][0]["depthSamples"], expected, "prepass source")
            check_depth(transfers[0][0]["depthSamples"], expected, "fullscreen depth transfer")
            for resource in (source, destination):
                usages.append({"resource": str(resource), "name": names.get(resource, ""),
                               "events": [{"event": use.eventId, "usage": str(use.usage)}
                                          for use in controller.GetUsage(resource)]})
        else:
            require(not prepass and not transfers, "Default unexpectedly executed prepass-specific work")

        controller.SetFrameEvent(lighting[-1][0]["event"], True)
        outputs = [target.resource for target in controller.GetPipelineState().GetOutputTargets()
                   if target.resource != rd.ResourceId.Null()]
        require(outputs and names.get(outputs[0], "").startswith("RenderGraph/Resource/"),
                "missing named graph output")
        require(textures[outputs[0]].format.Name() == "R8G8B8A8_UNORM", "unexpected output format")
        pixels = bytes(controller.GetTextureData(outputs[0], rd.Subresource()))
        require(pixels == (directory / "final.rgba8").read_bytes(), "replay image differs from fixture readback")
        (directory / "replayed.rgba8").write_bytes(pixels)
        chunk_names = [chunk.name for chunk in structured.chunks]
        require("vkQueuePresentKHR" not in chunk_names, "offscreen fixture unexpectedly presented a swapchain")
        return {
            "fixture": fixture,
            "captureSha256": hashlib.sha256(capture_path.read_bytes()).hexdigest(),
            "packageSha256": package_identity,
            "planOperations": resource_map["operations"],
            "planScopes": resource_map["gpu_scopes"],
            "imageSha256": hashlib.sha256(pixels).hexdigest(),
            "samplePixels": SAMPLE_PIXELS,
            "events": events,
            "depthUsage": usages,
            "queueSubmissions": chunk_names.count("vkQueueSubmit"),
            "presents": chunk_names.count("vkQueuePresentKHR"),
            "frameNumber": controller.GetFrameInfo().frameNumber,
        }, pixels
    finally:
        if controller is not None:
            controller.Shutdown()
        capture.Shutdown()


def main():
    root_value = os.environ.get("LUDUS_RENDERDOC_CAPTURE_DIRECTORY")
    if not root_value:
        print("Set LUDUS_RENDERDOC_CAPTURE_DIRECTORY to the G3 fixture output root", flush=True)
        os._exit(2)
    root = Path(root_value)
    report = {"renderdocVersion": rd.GetVersionString(), "osVersion": platform.platform(),
              "captures": {}, "isVerified": False}
    exit_code = 1
    try:
        captures = {}
        images = {}
        for prefix in ("", "Slang"):
            for suffix in ("", "Cutout"):
                ordinary = prefix + "Default" + suffix
                prepass = prefix + "ZPrepass" + suffix
                captures[ordinary], images[ordinary] = replay_capture(root / ordinary)
                captures[prepass], images[prepass] = replay_capture(root / prepass)
                require(images[ordinary] == images[prepass], ordinary + "/ZPrepass replay images differ")
                require(captures[ordinary]["fixture"]["generation"] == captures[prepass]["fixture"]["generation"],
                        "matched pair was cooked from different source generations")
                if prefix:
                    require(images[ordinary] == images["Default" + suffix], "LUSL/Slang replay images differ")
            require(images[prefix + "DefaultCutout"] != images[prefix + "Default"],
                    "cutout did not change the replayed image")
        report["captures"] = captures
        report["maskedPrepassAcceptance"] = "verified matched cutout-containing LUSL and Slang replay pairs"
        report["isVerified"] = True
        exit_code = 0
    except Exception:
        report["error"] = traceback.format_exc()
    (root / "replay-verification.json").write_text(json.dumps(report, indent=2) + "\n")
    print("RenderDoc replay verification " + ("passed" if exit_code == 0 else "failed"), flush=True)
    # qrenderdoc runs this before opening its GUI; terminate after closing replay
    # controllers so a failed startup script cannot hang a headless acceptance run.
    os._exit(exit_code)


main()
