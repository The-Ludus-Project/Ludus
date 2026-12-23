"""Cook a resolved project graph and feed trusted outputs to the native presentation loop."""

import base64
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "scripts/python"))

from ludus_tools import render_graph_bindings, render_graph_scripts
from render_script_cook import compile_body, cook, paired_tools
from test_render_graph_bindings import FIXTURE, WORLD, stage_project


def run(executable, directory):
    fixture = json.loads(FIXTURE.read_text())
    project = directory / "project"
    stage_project(project, fixture)
    render_graph_bindings.save(project, json.dumps(fixture["bindings"]).encode())
    (project / render_graph_scripts.FILE_NAME).write_text(json.dumps(fixture["scripts"]))
    source = project / "meter.luau"

    tools = paired_tools()

    def apply(body):
        source.write_text(body)
        return cook(project, "world", WORLD, tools=tools, configuration="Default")["scripts"]

    for bad in ("api.Report(1)", '--!strict\napi.WriteFloat32(1, "wrong")'):
        try:
            apply(bad)
        except ValueError:
            continue
        raise RuntimeError("A non-strict or ill-typed callback was accepted")

    def edit(factor):
        result = apply(f"""--!strict
api.WriteFloat32(1, (event.View + event.State + event.Frame) * {factor})
api.SetState(event.State + 1)
""")
        invocation, = result["invocations"]
        code = base64.b64decode(invocation.pop("bytecode"), validate=True)
        expected = next(case for case in fixture["script_cases"] if case.get("select") == "Default")
        if [invocation] != expected["invocations"]:
            raise RuntimeError("The gain callback lost its BeforeRender grant")
        (directory / f"meter{factor}").write_bytes(code)

    edit(1)
    sources = {
        "trace": """api.Report(event.Phase)
api.Report(event.Generation)
api.Report(event.Revision)
api.Report(event.Frame)
api.Report(event.View)
api.Report(event.Render)
api.Report(event.Sample)
api.Report(event.Capture)
api.Report(event.Delta)
api.Report(event.SimulationDelta)
api.Report(event.Request)
api.Report(event.Epoch)
api.Report(event.Result or -1)""",
        "results": """local results = event.Results
if results == nil then
    api.Report(-1)
    return
end
api.Report(#results)
for _, value in results do
    api.Report(value)
end
api.Report(event.Frame)
api.Report(event.Render)
api.Report(event.Revision)
api.Report(event.Request)
api.Report(event.State)
api.SetState(event.State + 1)""",
        "ordered": "api.WriteUInt32(2, 7)\napi.WriteFloat32(1, 0.5)",
        "conditional": """api.SetState(event.State + 1)
api.WriteFloat32(if event.Render == 1 then 2 else 1, event.State)""",
        "duplicate": "api.WriteFloat32(1, 1)\napi.WriteFloat32(1, 2)",
        "denied": "api.Report(1)\napi.WriteFloat32(2, 1)",
        "wrong": "api.WriteUInt32(1, 1)",
        "invalid": "api.WriteFloat32(1, 0/0)",
        "fault": 'api.Report(1)\nerror("broken edit")',
        "steps": "local n = 0\nfor i = 1, 200 do n += i end\napi.Report(n)",
        "loop": "while true do end",
        "heap": 'local s = "text"\nfor i = 1, 20 do s ..= s end\napi.Report(#s)',
        "flood": "for i = 1, 100 do api.Report(i) end",
        # RV2 operations: the same formulas as the native adapters in host_tests.cpp.
        "integral": "api.WriteFloat32(1, event.Inputs[2] * (1 + event.Inputs[1]))",
        "normalize": "api.WriteFloat32(1, if event.Inputs[1] >= 10 then 1 else 0)",
        "describe": "api.WriteFloat32(1, event.Inputs[1] + 100)",
        "verify": "api.WriteFloat32(1, event.Inputs[1] * 2)",
    }
    for name, body in sources.items():
        (directory / name).write_bytes(compile_body("--!strict\n" + body, tools))
    # The child keeps generation one live through a real source edit. The pipe is test
    # synchronization outside dispatch. Measure through the first observed new value.
    with subprocess.Popen([executable], cwd=directory, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as child:
        if child.stdout.read(1) != b"1":
            raise RuntimeError("The original callback did not reach the presentation loop.")
        start = time.perf_counter_ns()
        edit(2)
        cooked = time.perf_counter_ns()
        child.stdin.write(b"2")
        child.stdin.flush()
        if child.stdout.read(1) != b"2":
            raise RuntimeError("The edited callback did not produce the new exposure.")
        completed = time.perf_counter_ns()
        print(f"RS2 warm edit to result {completed-start} ns including strict cook {cooked-start} ns")
        output, _ = child.communicate(timeout=20)
        print(output.decode(errors="replace"))
        if child.returncode:
            raise subprocess.CalledProcessError(child.returncode, child.args)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temporary:
        run(Path(sys.argv[1]).resolve(), Path(temporary))
