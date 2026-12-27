"""Replay [gpu-annotations] with qrenderdoc --python, using the fixture's capture directory.

Thanks to Baldur Karlsson and RenderDoc contributors, RenderDoc Python API,
ReplayController and SDFile (https://renderdoc.org/docs/python_api/), for
the draw, attachment and structured Vulkan command inspection interfaces.
"""

import hashlib
import json
import os
from pathlib import Path
import traceback

import renderdoc as rd


CASES = ("presented", "presented-merged", "offscreen", "offscreen-merged", "culled")
COLOR = "G0/OffscreenColor"
PAINTER = "painter overlay"
LAYERS = 8


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def inspect_commands(structured, presented):
    labels = []
    depth = 0
    commands = [chunk.name for chunk in structured.chunks]
    for chunk in structured.chunks:
        if chunk.name == "vkCmdBeginDebugUtilsLabelEXT":
            name = chunk.FindChildRecursively("pLabelName").AsString()
            labels.append(name)
            depth += 1
        elif chunk.name == "vkCmdEndDebugUtilsLabelEXT":
            depth -= 1
            require(depth >= 0, "unmatched label end")
        elif chunk.name in ("vkEndCommandBuffer", "vkQueueSubmit"):
            require(depth == 0, "unclosed label at " + chunk.name)
    require(depth == 0 and labels, "missing or unbalanced labels")
    require("unobserved color" not in labels, "culled pass was recorded")
    require(commands.count("vkQueueSubmit") == 1, "expected one submission")
    require(commands.count("vkQueuePresentKHR") == int(presented), "unexpected presentation count")
    return {"labels": labels, "endLabels": commands.count("vkCmdEndDebugUtilsLabelEXT"),
            "submissions": commands.count("vkQueueSubmit"), "presents": commands.count("vkQueuePresentKHR")}


def draws(actions, structured, parents=()):
    for action in actions:
        if action.flags & rd.ActionFlags.Drawcall:
            require(action.numIndices and action.numInstances, "empty draw")
            yield action.eventId, parents
        yield from draws(action.children, structured, parents + (action.GetName(structured),))


def inspect_frame(controller, case):
    presented = not case.startswith("offscreen")
    merged = case.endswith("-merged")
    structured = controller.GetStructuredFile()
    result = inspect_commands(structured, presented)
    labels = result["labels"]
    names = {resource.resourceId: resource.name for resource in controller.GetResources()}
    buffers = [names[buffer.resourceId] for buffer in controller.GetBuffers()]
    textures = {texture.resourceId: names[texture.resourceId] for texture in controller.GetTextures()}
    require("G0/UniformBuffer" in buffers, "missing uniform buffer")
    require("G0/InputTexture" in textures.values(), "missing input texture")
    result["resources"] = sorted(name for name in names.values() if name.startswith(("G0/", "Ludus/")))
    swapchain = {texture.resourceId for texture in controller.GetTextures()
                 if texture.creationFlags & rd.TextureCategory.SwapBuffer}
    events = []
    output = None
    color = None
    for event, scopes in draws(controller.GetRootActions(), structured):
        require(scopes[:2] == ("Viewport/Scene", "Graph/G0Capture"), "wrong view or graph nesting")
        controller.SetFrameEvent(event, True)
        pipeline = controller.GetPipelineState()
        target = pipeline.GetOutputTargets()[0].resource
        depth = pipeline.GetDepthTarget().resource
        events.append({"event": event, "scopes": scopes, "color": textures[target], "depth": textures.get(depth)})
        if textures[target] == COLOR:
            require(output is None, "painter draw after composite")
            color = target
            require(textures[depth] == COLOR + "/Depth", "wrong depth attachment")
            if case != "culled":
                require(scopes[2:] == (PAINTER,) * (2 if merged else 1), "wrong painter nesting")
        else:
            require(target in swapchain and output is None, "expected one swapchain composite")
            output = target
    require((output is not None) == presented, "wrong swapchain use")
    require(color is not None, "no draw into named target")
    if case == "culled":
        require("scene" in labels and "UI with read-only depth" in labels, "missing live passes")
    else:
        require(labels.count(PAINTER) == LAYERS + int(merged), "missing physical or logical label")
        require(len(events) == LAYERS + 1 + int(presented), "unexpected draw count")
    pixels = bytes(controller.GetTextureData(color, rd.Subresource()))
    require(len(pixels) == 96 * 64 * 4, "wrong RGBA8 extent")
    result["draws"] = events
    result["colorSha256"] = hashlib.sha256(pixels).hexdigest()
    if case != "culled":
        require(pixels[(16 * 96 + 12) * 4] == 191, "wrong painter sample")
    surface = None
    if presented:
        surface = bytes(controller.GetTextureData(output, rd.Subresource()))
        require(surface, "empty swapchain image")
        result["swapchainSha256"] = hashlib.sha256(surface).hexdigest()
    return result, pixels, surface


def replay(path, case):
    capture = rd.OpenCaptureFile()
    controller = None
    try:
        status = capture.OpenFile(str(path), "", None)
        require(status == rd.ResultCode.Succeeded, "OpenFile: " + str(status))
        status, controller = capture.OpenCapture(rd.ReplayOptions(), None)
        require(status == rd.ResultCode.Succeeded, "OpenCapture: " + str(status))
        return inspect_frame(controller, case)
    finally:
        if controller is not None:
            controller.Shutdown()
        capture.Shutdown()


def verify(root, report):
    manifests = [json.loads(path.read_text()) for path in root.glob("*.manifest.json")]
    manifests.sort(key=lambda item: item["capturedFrame"])
    require([item["capturedFrame"] for item in manifests] == list(range(1, len(CASES) + 1)),
            "expected one fresh five-frame capture run")
    baseline = None
    presented_baseline = None
    for case, manifest in zip(CASES, manifests):
        bundle = (root / manifest["artifact"]).resolve()
        require(bundle.parent == root.resolve(), "invalid artifact path")
        require(manifest["backend"] == "Vulkan" and manifest["tool"] == "RenderDoc", "wrong backend or tool")
        paths = list(bundle.glob("*.rdc"))
        require(len(paths) == 1, "expected one capture in " + str(bundle))
        require(all(path.resolve().parent == bundle for path in paths), "capture escaped bundle")
        result, pixels, surface = replay(paths[0], case)
        result["artifact"] = manifest["artifact"]
        result["captureSha256"] = hashlib.sha256(paths[0].read_bytes()).hexdigest()
        report["cases"][case] = result
        if baseline is None:
            baseline = pixels
            presented_baseline = surface
        if case == "presented-merged":
            require(surface == presented_baseline, "swapchain images differ")
        if case != "culled":
            require(pixels == baseline, "painter images differ for " + case)


def main():
    destination = os.environ.get("LUDUS_RENDERDOC_CAPTURE_DIRECTORY")
    if not destination or not Path(destination).is_dir():
        print("Set LUDUS_RENDERDOC_CAPTURE_DIRECTORY to the five-frame fixture directory.", flush=True)
        os._exit(2)
    root = Path(destination)
    report = {"viewer": rd.GetVersionString(), "cases": {}, "verified": False}
    try:
        verify(root, report)
        report["verified"] = True
    except Exception:
        report["error"] = traceback.format_exc()
    (root / "wayland-replay.json").write_text(json.dumps(report, indent=2) + "\n")
    # qrenderdoc would otherwise open its GUI after the startup script.
    os._exit(0 if report["verified"] else 1)


main()
