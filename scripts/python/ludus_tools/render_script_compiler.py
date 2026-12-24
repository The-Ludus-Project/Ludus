"""Compile one Luau render callback with the paired host tools of a source build or an installed SDK."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from .errors import ToolingError

MAX_SOURCE_BYTES = 128 * 1024
MAX_PROFILE_BYTES = 4096
TIMEOUT_SECONDS = 30
MAX_REASON_BYTES = 4096
TOOL_SUFFIX = ".exe" if sys.platform == "win32" else ""
# Development keeps names and lines for error messages. Shipping carries neither.
DEBUG_LEVEL = {"development": 2, "shipping": 0}
SIGNATURE = """--!strict
return function(event: {Phase: number, Session: number, Target: number, Graph: number, Generation: number, Capture: number, Revision: number, Frame: number, Delta: number, SimulationDelta: number, View: number, Render: number, Sample: number, Epoch: number, Request: number, Result: number?, Results: {number}?, State: number, Inputs: {number}}, api: {WriteFloat32: (number, number) -> (), WriteUInt32: (number, number) -> (), SetState: (number) -> (), Report: (number) -> ()}): ()
"""


def compile_body(source, tools, *, debug_level=DEBUG_LEVEL["development"]):
    """Wrap a fresh function body. Only explicit host state persists across calls."""
    analyzer, compiler = tools
    if not source.startswith("--!strict\n") or len(source.encode()) > MAX_SOURCE_BYTES:
        raise ValueError("Start the callback with --!strict and keep it within 128 KiB.")
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "callback.luau"
        path.write_text(SIGNATURE + source.removeprefix("--!strict\n") + "\nend\n", encoding="utf-8")
        result = subprocess.run([analyzer, "--mode=strict", path.name], cwd=directory,
                                capture_output=True, timeout=TIMEOUT_SECONDS)
        if result.returncode:
            reason = (result.stderr + result.stdout)[:MAX_REASON_BYTES].decode(errors="replace")
            raise ValueError(f"Fix the callback type errors (subtract one wrapper line). {reason}")
        code = subprocess.run([compiler, "--binary", "-O1", f"-g{debug_level}", path.name], cwd=directory,
                              check=True, capture_output=True, timeout=TIMEOUT_SECONDS).stdout
        if not code or code[0] == 0:
            raise ValueError("Repair the callback and compile again with the paired tools.")
        return code


def make_provider(resource, *, is_shipping):
    """The lazy script_compiler argument of render_graph_binding_cook.cook for one installed tool directory."""
    def provide():
        tools, profile = find_tools(resource)
        level = DEBUG_LEVEL["shipping" if is_shipping else "development"]
        return (lambda text: compile_body(text, tools, debug_level=level)), profile
    return provide


def find_tools(resource):
    """Return ((analyzer, compiler), bytecode profile) of `share/Ludus/behavior`, after checking its digests.

    A player admits bytecode only from the compiler profile of its own interpreter.
    """
    resource = Path(resource)
    tools = tuple(resource / "bin" / (name + TOOL_SUFFIX) for name in ("luau-analyze", "luau-compile"))
    try:
        with (resource / "profile.json").open("rb") as stream:
            record = json.loads(stream.read(MAX_PROFILE_BYTES))
        digests = [hashlib.sha256(tool.read_bytes()).hexdigest() for tool in tools]
        if digests != [record["analyzer"], record["compiler"]] or len(bytes.fromhex(record["profile"])) != 32:
            raise ValueError("the host tools differ from their profile")
        return tools, record["profile"]
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise ToolingError("RenderLogicProvider", f"The Luau tools at {resource} are missing or damaged ({error}). "
                           "Install an SDK with the Behavior component, or use C++ render callbacks.") from error
