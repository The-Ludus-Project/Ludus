"""Cook the render logic payloads and the callback registry that player_render_logic_tests.cpp runs.

Usage: render_logic_fixture.py OUTPUT [--script-tools DIR]

OUTPUT receives three payloads and `generated`, the C++ registry of the first one:
  native.lurlogic       three required C++ callbacks and a development Luau script
  development.lurlogic  the scripts of one graph in the hosted flavor
  shipping.lurlogic     the same project in the shipping flavor
Without script tools the Luau programs are placeholders that only a provider check can read.
"""
import argparse
import json
from pathlib import Path
import shutil
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts/python"))

from ludus_tools import render_callbacks as callbacks, render_graph_binding_cook as bound
from ludus_tools import render_graph_scripts as scripts, render_script_compiler as compiler
from test_render_graph_bindings import WORLD
from test_render_graph_logic_cook import PROFILE, TITLE, RootCompiler, request, stage, variable

HEADER = """#include <ludus_render/{name}.hpp>

namespace ludus_render::{name}
{{
Status Evaluate(const Inputs& inputs, Outputs& outOutputs, const Event&, Trace& inoutTrace) noexcept
{{
"""
FOOTER = """    return Succeed();
}}
}} // namespace ludus_render::{name}
"""
# The frames of this activation.
COUNTER = HEADER + """    outOutputs.frames = inputs.previous_frames + 1;
    inoutTrace.Report("Frames", static_cast<ludus::foundation::float64>(outOutputs.frames));
""" + FOOTER
# Frames of every activation: a World switch keeps this Project value.
TALLY = HEADER + """    static_cast<void>(inoutTrace);
    outOutputs.total = inputs.previous_total + 1;
""" + FOOTER
# Fails every third frame, so its last value stays.
UNSTEADY = HEADER + """    static_cast<void>(inoutTrace);
    if (inputs.frames % 3 == 0)
    {{
        return Fail(Outcome::Failed, "third frame");
    }}
    outOutputs.steady = inputs.frames;
""" + FOOTER
SCRIPTS = {
    # The authored exposure, brightened by the last measured value.
    "exposure": "api.WriteFloat32(1, 1 + event.Inputs[1])\n",
    # The first value is the red mean of the presented image.
    "meter": "api.WriteFloat32(1, (event.Result or 0) * 2)\n",
    "debug": "api.WriteFloat32(1, event.Inputs[1] + 1)\napi.Report(event.Inputs[1])\napi.Report(event.Render)\n",
}


def cook(project, output, provider, *, is_shipping):
    result = bound.cook(project=project, output=output.parent / (output.stem + "-package"), worlds=(WORLD, TITLE),
                        root_compiler=RootCompiler(project), script_compiler=provider, is_shipping=is_shipping)
    manifest = bound.verify_package(result["package"])
    record, = manifest["logic"].values()
    output.write_bytes((Path(result["package"]) / record["path"]).read_bytes())


def write_sources(project):
    for name, body in SCRIPTS.items():
        (project / f"{name}.luau").write_text("--!strict\n" + body)


def generate(output, script_tools=None):
    shutil.rmtree(output, ignore_errors=True)
    output.mkdir(parents=True)

    def placeholder():
        return (lambda text: b"\x06" + text.encode()), PROFILE

    def provider(is_shipping):
        return placeholder if script_tools is None else compiler.make_provider(script_tools, is_shipping=is_shipping)

    project = output / "scripted/project"
    document = stage(project)
    write_sources(project)
    (project / scripts.FILE_NAME).write_text(json.dumps(document))
    cook(project, output / "development.lurlogic", provider(False), is_shipping=False)
    cook(project, output / "shipping.lurlogic", provider(True), is_shipping=True)

    project = output / "native/project"
    document = stage(project)
    write_sources(project)
    counts = {"type": "UInt32", "unit": ""}
    frames = variable("frames", "Target", ["counter", "unsteady"], "counter", 0, **counts)
    total = variable("total", "Project", ["tally"], "tally", 0, **counts)
    steady = variable("steady", "Target", [], "unsteady", 0, **counts)
    debug = document["attachments"][2]
    trail = document["variables"][2]
    base = {key: debug[key] for key in ("targets", "graph", "root", "configuration")}
    document["variables"] = [frames, total, steady, trail]
    document["attachments"] = [
        {**base, "id": "counter", "source": "counter.cpp", "ports": [], "cadence": "HostFrame",
         "bindings": [request(frames, access) for access in ("Previous", "Write")]},
        {**base, "id": "tally", "source": "tally.cpp", "ports": [], "cadence": "HostFrame",
         "bindings": [request(total, access) for access in ("Previous", "Write")]},
        {**base, "id": "unsteady", "source": "unsteady.cpp", "ports": [], "cadence": "HostFrame",
         "bindings": [request(frames, "Read"), request(steady, "Write")]}, debug]
    for name, text in (("counter", COUNTER), ("tally", TALLY), ("unsteady", UNSTEADY)):
        (project / f"{name}.cpp").write_text(text.format(name=name))
    (project / scripts.FILE_NAME).write_text(json.dumps(document))
    cook(project, output / "native.lurlogic", provider(False), is_shipping=False)
    callbacks.write(project, output / "generated", "world", WORLD, graph="common", configuration="Default")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("output", type=Path)
    parser.add_argument("--script-tools", type=Path)
    arguments = parser.parse_args()
    generate(arguments.output.resolve(), arguments.script_tools)
