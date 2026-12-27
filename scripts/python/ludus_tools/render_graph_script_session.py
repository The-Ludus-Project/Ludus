"""Describe and cook an Editor draft of one graph's render scripts (RS5).

The Editor sends the attachments and new sources of one target as a stdin draft,
so authoring works before anything is saved. Each problem names its attachment
and leaves the others usable. Nothing here runs a script, compiles a shader or
writes a project file.
"""
from __future__ import annotations

import base64
from pathlib import Path
import re
import subprocess

from . import render_graph, render_graph_bindings as bindings, render_graph_build
from . import render_graph_endpoints as endpoints
from . import render_graph_scripts as scripts
from . import render_logic_preview as logic
from . import render_variables as variables
from .errors import ToolingError

VERSION = 1
NAME = "script draft"
MAX_REQUEST_BYTES = 4 * 1024 * 1024
MAX_SOURCE_BYTES = 128 * 1024
SETUP = ["./scripts/script-provider bootstrap",
         "./scripts/configure <preset> -DLUDUS_BUILD_RENDER_SCRIPTS=ON",
         "./scripts/build <preset>"]
# The cook wraps a body in two lines and drops the author's --!strict line.
WRAPPER_LINES = 1
SITE = re.compile(r"callback\.luau[:(](\d+)[,:](\d+)[^:]*:\s*(.*)")


def _problem(error, *, field=None, action="Rebind"):
    location = error.location or {}
    return {"message": error.message, "field": field or location.get("field", ""), "action": action}


def _candidates(compiler, has_accumulation):
    """List every endpoint a script could bind, with the reason a listed one cannot be used."""
    rows = []
    for operation in compiler.passes:
        for kind, key, name, value in (("ToneMap", "tone_mapping", "exposure", "exposure"),
                                       ("Accumulate", "accumulation", "samples", "samples")):
            if operation["kind"] != kind:
                continue
            owner = next((item for item in compiler.passes if item.get(key, {}).get("id") == operation["id"]), None)
            row = {"kind": "Input", "producer": operation["id"], "port": name, "version": 0,
                   "layout": endpoints.INPUTS[kind, name], "access": ["Write"], "bytes": 4,
                   "authored": operation[value], "pass": owner["id"] if owner else ""}
            if kind == "ToneMap" and owner is not None and "denoising" in owner:
                row["preview"] = "The denoiser encodes this display exposure. Drive a ToneMap without Denoise."
            rows.append(row)
    exported = {(item["resource"], item["version"]) for item in compiler.roots if item["kind"] == "Export"}
    for (producer, port), value in compiler.script_outputs.items():
        if value is None or value.resource is None or not value.defined:
            continue
        resource = compiler.resources.get(value.resource, {})
        row = {"producer": producer, "port": port, "resource": value.resource, "version": value.version}
        if resource.get("format") == "Bytes" and "extent" in resource:
            # A Buffer node offers its initial contents for writing; a pass offers what it wrote for reading.
            row.update(kind="Buffer", access=["Read"] if value.version else ["Write"],
                       capacity=resource["extent"][0], bytes=resource["extent"][0])
            if "shader_struct" in resource or "bytes_per_pixel" in resource:
                row["unsupported"] = "This Buffer has no fixed byte size. Give it explicit bytes."
            elif value.version == 0:
                row["preview"] = "The live preview cannot upload Buffer records yet. Drive a scalar input instead."
        elif (value.resource, value.version) in exported and producer == value.producer:
            row.update(kind="Export", access=["Read"])
            if resource.get("presentation"):
                row["unsupported"] = "This texture is the presentation target. Export a result offscreen."
            elif "view_scale" in resource:
                row["unsupported"] = "This texture resizes with the view. Export one with fixed dimensions."
            elif resource.get("format") not in endpoints.PIXEL_BYTES:
                row["unsupported"] = f"Scripts cannot read {resource.get('format')}. Export RGBA8Unorm."
            else:
                row["layout"] = {"format": resource["format"], "extent": list(resource["extent"])}
                row["bytes"] = endpoints.size_bytes(row)
                if row["bytes"] > endpoints.MAX_TRANSFER_BYTES:
                    row["unsupported"] = "This texture exceeds the 64 MiB transfer budget. Export a smaller one."
                elif resource["format"] != "RGBA8Unorm":
                    row["preview"] = f"The live preview cannot read {resource['format']} yet. Export RGBA8Unorm."
        else:
            continue
        rows.append(row)
    for row in rows:
        reads = [name for name in endpoints.READ_PHASES if name != "AfterAccumulation" or has_accumulation]
        row["cadences"] = list(endpoints.WRITE_PHASES) if row["access"] == ["Write"] else reads
    return rows


def _grants(compiler, declaration, source):
    """Link ports one by one, so a stale one does not hide the rest."""
    grants, problems = {}, []
    ports = declaration.get("ports", []) if type(declaration) is dict else []
    layouts = {}
    for index, port in enumerate(ports):
        try:
            endpoints.link({"ports": [port]}, source, compiler)
            if port["kind"] == "Buffer" and layouts.setdefault(port["resource"], port["layout"]) != port["layout"]:
                endpoints.reject(source, "script_endpoints.ports[0].layout", "conflicting record layouts",
                                 "Use one layout for this allocation.")
        except ToolingError as error:
            problems.append({"port": port["id"], "index": index, **_problem(error)})
        else:
            grants[port["id"]] = port
    return grants, problems


def _attachment(item, index, claimed, version):
    field = f"attachments[{index}]"
    expected = {"id", "source", "targets", "graph", "root", "configuration", "ports"}
    extra = {"bindings", "cadence", "watch"} & item.keys() if version == variables.VERSION and type(item) is dict else set()
    if type(item) is dict and "purpose" in item:
        extra = extra | {"purpose"}
    endpoints.fields(item, expected | extra, scripts.FILE_NAME, field)
    endpoints.identifier(item["id"], scripts.FILE_NAME, field + ".id", render_graph, claimed=claimed)
    if item.get("purpose", scripts.PURPOSES[0]) not in scripts.PURPOSES:
        scripts._reject(field + ".purpose", "unknown purpose", "Choose Required or Development.")
    if not item["ports"] and "cadence" in item and not item.get("bindings"):
        scripts._reject(field + ".bindings", "the event uses no variable", "Connect a variable to it, or remove the event.")
    if item["ports"] or not item.get("bindings"):
        endpoints.validate_ports(item["ports"], scripts.FILE_NAME, field + ".ports", render_graph)
    if item["ports"] and ("cadence" in item or "watch" in item):
        scripts._reject(field + ".cadence", "the endpoints already set the trigger", "Remove cadence and watch.")
    if not item["ports"]:
        cadences = endpoints.WRITE_PHASES + endpoints.READ_PHASES + variables.HOST_PHASES
        if item.get("cadence") not in cadences:
            scripts._reject(field + ".cadence", "no trigger", f"Choose one of {cadences}.")
        variables.watch(item, field + ".watch")
    return field


def _source(project, item, drafts, field):
    if item["source"] in drafts:
        return drafts[item["source"]]
    is_native = scripts.is_native(item)
    path = bindings._reference(project, item["source"], field + ".source", kind="script",
                               suffix=".cpp" if is_native else ".luau")
    with path.open("rb") as stream:
        data = stream.read(MAX_SOURCE_BYTES + 1)
    if len(data) > MAX_SOURCE_BYTES:
        scripts._reject(field + ".source", "callback exceeds 128 KiB", "Split the callback.")
    try:
        return data.decode("utf-8")
    except UnicodeError:
        scripts._reject(field + ".source", "callback is not UTF-8", "Save the file as UTF-8.")


def _provider():
    """Find the paired source-build compiler, or say exactly how to set it up."""
    try:
        import render_script_cook
        tools = render_script_cook.paired_tools()
    except (ImportError, OSError, RuntimeError, ValueError, KeyError, AssertionError, SystemExit,
            subprocess.SubprocessError) as error:
        return None, {"available": False, "setup": SETUP, "message":
                      "Render scripts need the paired Luau tools of an engine source build. "
                      f"Run the setup commands in the engine checkout, then retry. ({error})"}
    return (render_script_cook.compile_body, tools), {"available": True}


def _compile(row, text, provider):
    compile_body, tools = provider
    try:
        row["bytecode"] = base64.b64encode(compile_body(text.replace("\r\n", "\n"), tools)).decode("ascii")
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        # An unfinished statement is reported at the wrapper's closing line; keep it inside the author's text.
        last = text.count("\n") + 1
        sites = [{"line": min(last, max(1, int(line) - WRAPPER_LINES)), "column": int(column), "message": message.strip()}
                 for line, column, message in SITE.findall(str(error))]
        first = sites[0] if sites else None
        row["problem"] = {"field": "source", "action": "GoToCode", "sites": sites, "message":
                          f"{row['source']}:{first['line']}: {first['message']}" if first else str(error)}


def _evaluate(item, field, grants, writers, total):
    if scripts.is_native(item) and item["ports"]:
        scripts._reject(field + ".source", "graph ports need a .luau script",
                        "Bind variables only, or attach a .luau file.")
    cadence = item["ports"][0]["cadence"] if item["ports"] else item["cadence"]
    size = 0
    for number, port in enumerate(item["ports"]):
        key = f"{field}.ports[{number}]"
        scripts._match(port, grants, key)
        if port["cadence"] != cadence:
            scripts._reject(key + ".cadence", "mixed phases would require a same-render dependency",
                            "Separate reads and staged writes into independent attachments.")
        if port["access"] == "Write":
            scripts._reserve(writers, port, key)
        size += endpoints.size_bytes(port)
    if total + size > endpoints.MAX_TRANSFER_BYTES:
        scripts._reject(field + ".ports", "combined transfer exceeds budget",
                        "Reduce the active ranges or export sizes.")
    return size


def describe(project, package, data, *, root=None, configuration=None):
    """Check one graph draft. `data` is the Editor's versioned stdin request.

    Returns bindable endpoints, declared endpoints with their problems, and one row per
    attachment of the request. Rows of the selected target and configuration carry bytecode
    when `compile` is set and the provider is installed. `logic` holds the session tables of the
    active attachments that bind variables, or the one problem that keeps them from being accepted.
    """
    if len(data) > MAX_REQUEST_BYTES:
        endpoints.reject(NAME, "document", "request exceeds 4 MiB", "Reduce the number or size of new sources.")
    request = render_graph_build.document(data, NAME)
    endpoints.fields(request, {"version", "sidecar", "sources", "graph", "root", "target", "compile"}, NAME, "document")
    endpoints.integer(request["version"], VERSION, VERSION, NAME, "version")
    drafts = request["sources"]
    if type(drafts) is not dict or any(type(text) is not str or len(text.encode()) > MAX_SOURCE_BYTES
                                       for text in drafts.values()):
        endpoints.reject(NAME, "sources", "invalid draft source", "Keep each callback within 128 KiB of UTF-8 text.")
    project = Path(project).resolve()
    document = scripts._parse(request["sidecar"].encode())
    plan, compiler, declaration = render_graph.compile_script_candidates(
        Path(package), configuration=configuration, root=root)
    selected = plan["configuration"]
    has_accumulation = any(item["kind"] == "Accumulate" for item in compiler.passes)
    grants, problems = _grants(compiler, declaration, f"{plan['source']}#{selected}")
    provider, setup = _provider() if request["compile"] else (None, {"available": False})
    target = next(iter(request["target"].items())) if request["target"] else None
    failed = {row["port"]: row["message"] for row in problems}
    claimed, writers, rows, total = set(), {}, [], 0
    operations = []
    for index, item in endpoints.rows(document["attachments"], scripts.MAX_ATTACHMENTS, scripts.FILE_NAME,
                                      "attachments", minimum=0):
        row = {"index": index, "id": item.get("id", "") if type(item) is dict else "", "active": False}
        rows.append(row)
        field = f"attachments[{index}]"
        try:
            field = _attachment(item, index, claimed, document["version"])
            row["source"] = item["source"]
            if (item["graph"], item["root"]) != (request["graph"], request["root"]) or item["configuration"] != selected:
                continue
            row["active"] = item["targets"] == scripts.ALL_ELIGIBLE or (
                target is not None and {target[0]: target[1]} in item["targets"])
            if row["active"] and item.get("bindings"):
                operations.append((field, item, row))
            size = _evaluate(item, field, grants, writers if row["active"] else {}, total if row["active"] else 0)
            total += size if row["active"] else 0
            row.update(bytes=size, cadence=item["ports"][0]["cadence"] if item["ports"] else item["cadence"])
            text = _source(project, item, drafts, field)
        except ToolingError as error:
            location = (error.location or {}).get("field", "")
            row["problem"] = _problem(error, action="ChooseSource" if location.endswith(".source") else "Rebind")
            stale = next((port["id"] for port in item["ports"] if port["id"] in failed), None) if "source" in row else None
            if stale is not None and not location.endswith(".source"):
                # The endpoint's own failure names what changed; the attachment only sees a missing grant.
                row["problem"]["message"] = f"{stale}: {failed[stale]}"
            continue
        if provider is not None and not scripts.is_native(item):
            _compile(row, text, provider)
    candidates = _candidates(compiler, has_accumulation)
    inputs = {(row["producer"], row["port"]): row for row in candidates if row["kind"] == "Input"}
    choice = {"graph": request["graph"], "root": request["root"], "configuration": selected,
              "target": dict([target]) if target else {}}
    described = logic.describe(project, document, operations, choice, grants=grants,
                               semantic_digest=plan["semantic_digest"],
                               authored={key: row["authored"] for key, row in inputs.items()},
                               passes={key: row["pass"] for key, row in inputs.items()})
    return {"version": VERSION, "configuration": selected, "semantic_digest": plan["semantic_digest"],
            "candidates": candidates, "endpoint_problems": problems, "attachments": rows, "provider": setup,
            "logic": described}
