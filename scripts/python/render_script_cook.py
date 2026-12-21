"""Strict offline render callback cook for trusted source-tree clients."""

import argparse
import base64
import json
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

from ludus_tools import render_graph_scripts
from ludus_tools.errors import ToolingError

ROOT = Path(__file__).resolve().parents[2]
MAX_SOURCE_BYTES = 128 * 1024
SIGNATURE = """--!strict
return function(event: {Phase: number, Session: number, Target: number, Graph: number, Generation: number, Capture: number, Revision: number, Frame: number, Delta: number, SimulationDelta: number, View: number, Render: number, Sample: number, Epoch: number, Request: number, Result: number?, Results: {number}?, State: number, Inputs: {number}}, api: {WriteFloat32: (number, number) -> (), WriteUInt32: (number, number) -> (), SetState: (number) -> (), Report: (number) -> ()}): ()
"""


def paired_tools():
    tools = runpy.run_path(str(ROOT / "scripts/script-interaction"), run_name="render_tools")
    tools["check_host"]()
    return tools["ANALYZER"], tools["COMPILER"]


def compile_body(source, tools):
    """Wrap a fresh function body. Only explicit host state persists across calls."""
    analyzer, compiler = tools
    if not source.startswith("--!strict\n") or len(source.encode()) > MAX_SOURCE_BYTES:
        raise ValueError("Start the callback with --!strict and keep it within 128 KiB.")
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "callback.luau"
        path.write_text(SIGNATURE + source.removeprefix("--!strict\n") + "\nend\n", encoding="utf-8")
        result = subprocess.run([analyzer, "--mode=strict", path.name], cwd=directory,
                                capture_output=True, timeout=30)
        if result.returncode:
            reason = (result.stderr + result.stdout)[:4096].decode(errors="replace")
            raise ValueError(f"Fix the callback type errors (subtract one wrapper line). {reason}")
        code = subprocess.run([compiler, "--binary", "-O1", "-g2", path.name], cwd=directory,
                              check=True, capture_output=True, timeout=30).stdout
        if not code or code[0] == 0:
            raise ValueError("Repair the callback and compile again with the paired tools.")
        return code


def cook(project, kind, target, *, tools=None, **selection):
    """Preserve the complete resolved grant next to each program, in declared order."""
    plan = render_graph_scripts.resolve(project, kind, target, **selection)
    invocations = plan["scripts"]["invocations"]
    if not invocations:
        return plan
    if tools is None:
        tools = paired_tools()
    for entry in invocations:
        if any(port["kind"] != "Input" for port in entry["ports"]):
            raise ValueError(f"{entry['id']} requires GPU transfers. Select scalar inputs for this host.")
        path = Path(project) / entry["source"]
        with path.open("rb") as stream:
            data = stream.read(MAX_SOURCE_BYTES + 1)
        if len(data) > MAX_SOURCE_BYTES:
            raise ValueError(f"{entry['source']}: Reduce the callback to 128 KiB.")
        try:
            code = compile_body(data.decode("utf-8").replace("\r\n", "\n"), tools)
        except ValueError as error:
            raise ValueError(f"{entry['source']}: {error}") from error
        entry["bytecode"] = base64.b64encode(code).decode("ascii")
    return plan


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True)
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("--world")
    target.add_argument("--scene")
    parser.add_argument("--graph")
    parser.add_argument("--configuration")
    args = parser.parse_args()
    try:
        plan = cook(args.project, "world" if args.world else "scene", args.world or args.scene,
                    graph=args.graph, configuration=args.configuration)
    except (OSError, ToolingError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        sys.exit("Render script cook failed. Check the source and run scripts/script-provider bootstrap "
                 f"for missing tools. {error}")
    print(json.dumps(plan, sort_keys=True))


if __name__ == "__main__":
    main()
