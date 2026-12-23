"""Strict offline render callback cook for trusted source-tree clients."""

import argparse
import base64
import json
from pathlib import Path
import runpy
import subprocess
import sys

from ludus_tools import render_graph_scripts
from ludus_tools.errors import ToolingError
from ludus_tools.render_script_compiler import MAX_SOURCE_BYTES, compile_body

ROOT = Path(__file__).resolve().parents[2]


def paired_tools():
    tools = runpy.run_path(str(ROOT / "scripts/script-interaction"), run_name="render_tools")
    tools["check_host"]()
    return tools["ANALYZER"], tools["COMPILER"]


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
