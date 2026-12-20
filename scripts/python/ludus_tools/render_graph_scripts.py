"""Resolve project render-script attachments against WB1 and the RG0 compiler.

No VM, script source reads, shader builds or device work at this boundary.
"""
from __future__ import annotations

import stat

from . import render_graph, render_graph_bindings as bindings, render_graph_build
from . import render_graph_endpoints as endpoints
from .errors import ToolingError

FILE_NAME = "ludus.render-scripts.json"
VERSION = 1
MAX_BYTES = 256 * 1024
MAX_ATTACHMENTS = 64
ALL_ELIGIBLE = "allEligible"


def _reject(field, cause, repair):
    endpoints.reject(FILE_NAME, field, cause, repair)


def _read(root):
    try:
        info = bindings._entry(root, FILE_NAME, "document", optional=True)
        if info is None:
            return []
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            _reject("document", "invalid sidecar", "Use a regular project file without links.")
        data = render_graph_build.read(root / FILE_NAME, MAX_BYTES)
        document = render_graph_build.document(data, FILE_NAME)
    except ToolingError as error:
        if error.code == "RenderGraphScript":
            raise
        _reject("document", error.message, "Use a readable UTF-8 JSON file up to 256 KiB with unique keys.")
    endpoints.fields(document, {"version", "attachments"}, FILE_NAME, "document")
    endpoints.integer(document["version"], VERSION, VERSION, FILE_NAME, "version")
    return document["attachments"]


def _targets(root, policy, item, field):
    targets = item["targets"]
    if targets == ALL_ELIGIBLE:
        return None
    seen = set()
    for index, target in endpoints.rows(targets, bindings.MAX_TARGETS, FILE_NAME, field):
        key = f"{field}[{index}]"
        if type(target) is not dict or len(target) != 1 or not target.keys() <= bindings.TARGET_SUFFIX.keys():
            _reject(key, "invalid target", "Specify one world or scene path.")
        kind, path = next(iter(target.items()))
        try:
            bindings.resolve_target(root, policy, kind, path, graph=item["graph"], configuration=item["configuration"])
        except ToolingError as error:
            _reject(key, error.message, "Choose an eligible outermost target and configuration.")
        if (kind, path) in seen:
            _reject(key, "duplicate target", "List each target once.")
        seen.add((kind, path))
    return seen


def _validate_attachment(root, policy, item, field, claimed):
    """Check project metadata even for inactive attachments, without compiling unrelated plans."""
    endpoints.fields(item, {"id", "source", "targets", "graph", "root", "configuration", "ports"}, FILE_NAME, field)
    endpoints.identifier(item["id"], FILE_NAME, field + ".id", render_graph, claimed=claimed)
    endpoints.identifier(item["configuration"], FILE_NAME, field + ".configuration", render_graph)
    if type(item["graph"]) is not str or item["graph"] == bindings.RASTER:
        _reject(field + ".graph", "invalid script graph", "Choose a project graph key or legacy root path.")
    try:
        interface = bindings.project_graph(root, policy, item["graph"])
    except ToolingError as error:
        _reject(field + ".graph", error.message, "Choose a declared or discovered project graph.")
    if item["root"] != interface["root"]:
        _reject(field + ".root", "graph binding has changed", "Rebind to the selected package root.")
    if item["configuration"] not in interface["configurations"]:
        _reject(field + ".configuration", "unknown root configuration", "Select one of the graph's root configurations.")
    targets = _targets(root, policy, item, field + ".targets")
    try:
        bindings._reference(root, item["source"], field + ".source", kind="script", suffix=".luau")
    except ToolingError as error:
        _reject(field + ".source", error.message, "Select a regular project-relative .luau file.")
    endpoints.validate_ports(item["ports"], FILE_NAME, field + ".ports", render_graph)
    return targets


def _match(port, grants, field):
    grant = grants.get(port["id"])
    if grant is None:
        _reject(field + ".id", f"undeclared endpoint {port['id']}", "Request an endpoint exposed by this root.")
    for name in sorted(grant.keys() | port.keys()):
        if name not in ("offset", "count") and port.get(name) != grant.get(name):
            _reject(field + "." + name, f"incompatible {name} for {port['id']}",
                    "Rebind to the current endpoint or restore its declaration.")
    if port["kind"] == "Buffer":
        start = port["offset"]
        if start < grant["offset"] or start + endpoints.size_bytes(port) > grant["offset"] + endpoints.size_bytes(grant):
            _reject(field + ".offset", "request escapes the declared range", "Request a contained record range.")


def _reserve(writers, port, field):
    identity = (port["producer"], port["port"], port["version"])
    start = port.get("offset", 0)
    end = start + endpoints.size_bytes(port)
    for first, last, other in writers.get(identity, []):
        if start < last and first < end:
            _reject(field, f"writer overlaps {other}", "Keep one writer or assign disjoint records.")
    writers.setdefault(identity, []).append((start, end, field))


def resolve(directory, kind, target, *, graph=None, configuration=None):
    """Return ordered invocations only for the exact admitted target, root and configuration."""
    root = bindings._project(directory)
    policy = bindings.load_policy(root)
    choice = bindings.resolve_target(root, policy, kind, target, graph=graph, configuration=configuration)
    invocations = []
    scripts = {"version": VERSION, "invocations": invocations}
    result = {**choice, "scripts": scripts}
    if choice["graph"] == bindings.RASTER:
        return result

    claimed = set()
    writers = {}
    grants = None
    total = 0
    for index, item in endpoints.rows(_read(root), MAX_ATTACHMENTS, FILE_NAME, "attachments", minimum=0):
        field = f"attachments[{index}]"
        targets = _validate_attachment(root, policy, item, field, claimed)
        if targets is not None and (kind, target) not in targets:
            continue
        if item["graph"] != choice["graph"] or item["configuration"] != choice["configuration"]:
            continue
        if grants is None:
            plan = render_graph.compile_graph(root / choice["root"], configuration=choice["configuration"])
            grants = {port["id"]: port for port in plan.get("script_endpoints", {}).get("ports", [])}
            scripts["semantic_digest"] = plan["semantic_digest"]

        cadence = item["ports"][0]["cadence"]
        size = 0
        for number, port in enumerate(item["ports"]):
            key = f"{field}.ports[{number}]"
            _match(port, grants, key)
            if port["cadence"] != cadence:
                _reject(key + ".cadence", "mixed phases would require a same-render dependency",
                        "Separate reads and staged writes into independent attachments.")
            if port["access"] == "Write":
                _reserve(writers, port, key)
            size += endpoints.size_bytes(port)
        total += size
        if total > endpoints.MAX_TRANSFER_BYTES:
            _reject(field + ".ports", "combined transfer exceeds budget", "Reduce the active ranges or export sizes.")
        invocations.append({"id": item["id"], "source": item["source"], "cadence": cadence,
                            "bytes": size, "ports": item["ports"]})
    return result
