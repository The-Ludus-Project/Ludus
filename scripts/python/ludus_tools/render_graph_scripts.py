"""Resolve project render-script attachments against WB1 and the RG0 compiler.

Resolution never opens providers. Explicit build/save may extract literal C++
metadata. Neither path starts a VM, compiles shaders or submits device work.
"""
from __future__ import annotations

import json
import stat

from . import render_graph, render_graph_bindings as bindings, render_graph_build
from . import render_graph_endpoints as endpoints
from . import render_variables as variables
from .errors import ToolingError

FILE_NAME = variables.FILE_NAME
VERSION = 1
MAX_BYTES = 256 * 1024
MAX_ATTACHMENTS = 64
ALL_ELIGIBLE = "allEligible"
# RS6. A Development attachment only observes. A shipping cook removes it with everything it alone needs.
PURPOSES = ("Required", "Development")


def _reject(field, cause, repair):
    endpoints.reject(FILE_NAME, field, cause, repair)


def _file(root):
    try:
        info = bindings._entry(root, FILE_NAME, "document", optional=True)
    except ToolingError as error:
        _reject("document", error.message, "Use a regular project file without links.")
    if info is None:
        return None
    if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
        _reject("document", "invalid sidecar", "Use a regular project file without links.")
    return root / FILE_NAME


def _parse(data):
    try:
        document = render_graph_build.document(data, FILE_NAME)
    except ToolingError as error:
        _reject("document", error.message, "Use a readable UTF-8 JSON file up to 256 KiB with unique keys.")
    version = document.get("version") if type(document) is dict else None
    endpoints.integer(version, VERSION, variables.VERSION, FILE_NAME, "version")
    expected = {"version", "attachments"}
    if version == variables.VERSION:
        expected.update(("variables", "sources"))
    endpoints.fields(document, expected, FILE_NAME, "document")
    return document


def _read(root):
    path = _file(root)
    if path is None:
        return {"version": VERSION, "attachments": []}
    try:
        data = render_graph_build.read(path, MAX_BYTES)
    except ToolingError as error:
        _reject("document", error.message, "Use a readable UTF-8 file up to 256 KiB.")
    return _parse(data)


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


def _validate_attachment(root, policy, item, field, claimed, version, pending):
    """Check project metadata even for inactive attachments, without compiling unrelated plans."""
    expected = {"id", "source", "targets", "graph", "root", "configuration", "ports"}
    if version == variables.VERSION and type(item) is dict and "bindings" in item:
        expected.add("bindings")
        if item.get("ports") == []:
            expected.add("cadence")
            if "watch" in item:
                expected.add("watch")
    if type(item) is dict and "purpose" in item:
        expected.add("purpose")
    endpoints.fields(item, expected, FILE_NAME, field)
    if item.get("purpose", PURPOSES[0]) not in PURPOSES:
        _reject(field + ".purpose", "unknown purpose",
                "Choose Required, or Development to remove the attachment from shipping builds.")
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
    # A C++ callback receives typed variables only. Graph endpoints stay with the Luau host.
    is_native = is_native_source(item["source"])
    if is_native and "cadence" not in item:
        _reject(field + ".source", "graph ports need a .luau script",
                "Bind variables with ports [] and a cadence, or attach a .luau file.")
    try:
        if item["source"] not in pending:
            bindings._reference(root, item["source"], field + ".source", kind="script",
                                suffix=".cpp" if is_native else ".luau")
    except ToolingError as error:
        _reject(field + ".source", error.message, "Select a regular project-relative .luau or .cpp file.")
    if "cadence" in item:
        if not item["bindings"] or item["cadence"] not in (endpoints.WRITE_PHASES + endpoints.READ_PHASES
                                                           + variables.HOST_PHASES):
            _reject(field, "missing invocation contract", "Supply bindings and one named RS1 or RV2 cadence.")
        if "watch" in item:
            variables.watch(item, field + ".watch")
    else:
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


def _prepare(root, policy, document, *, refresh=False, pending=()):
    claimed = set()
    attachments = []
    for index, item in endpoints.rows(document["attachments"], MAX_ATTACHMENTS, FILE_NAME, "attachments", minimum=0):
        field = f"attachments[{index}]"
        targets = _validate_attachment(root, policy, item, field, claimed, document["version"], pending)
        attachments.append((field, item, targets))
    slots = variables.catalog(root, document, refresh=refresh) if document["version"] == variables.VERSION else {}
    return attachments, slots


def save(directory, data, *, apply=False, pending=()):
    """Preview normalized metadata, or publish after checking every distinct invocation set.

    A preview may name pending source paths that its caller creates before publication.
    """
    root = bindings._project(directory)
    if len(data) > MAX_BYTES:
        _reject("document", "draft exceeds 256 KiB", "Reduce the number or size of declarations.")
    document = _parse(data)
    policy = bindings.load_policy(root)
    attachments, slots = _prepare(root, policy, document, refresh=True, pending=pending)
    encoded = (json.dumps(document, sort_keys=True, ensure_ascii=False, separators=(",", ":")) + "\n").encode()
    if len(encoded) > MAX_BYTES:
        _reject("document", "extracted metadata exceeds 256 KiB", "Reduce the number or size of declarations.")
    groups = {}
    for _, item, targets in attachments:
        group = groups.setdefault((item["graph"], item["root"], item["configuration"]), set())
        # Wildcards must also work without contributions from a specifically
        # targeted producer, including when a new eligible World is added.
        group.update(targets or {None})
    for (graph, path, configuration), targets in groups.items():
        choice = {"graph": graph, "root": path, "configuration": configuration}
        selections = set()
        plan = render_graph.compile_graph(root / path, configuration=configuration)
        for target in sorted(targets, key=lambda value: value or ()):
            selected = tuple(field for field, item, allowed in attachments
                             if item["graph"] == graph and item["configuration"] == configuration
                             and (allowed is None or target in allowed))
            if selected not in selections:
                _link(root, choice, target, document["version"], attachments, slots, plan=plan)
                selections.add(selected)
    if apply:
        _file(root)
        try:
            render_graph_build.atomic(root / FILE_NAME, encoded)
        except OSError as error:
            _reject("document", f"cannot save ({error})", "Check project write access and retry.")
    return document


def is_development(item):
    return item.get("purpose") == PURPOSES[1]


def is_native_source(path):
    return type(path) is str and path.endswith(".cpp")


def is_native(item):
    return is_native_source(item["source"])


def resolve(directory, kind, target, *, graph=None, configuration=None, check_sources=False, is_shipping=False,
            is_scheduled=False, plans=None):
    """Return ordered invocations only for the exact admitted target, root and configuration.

    is_shipping removes Development attachments and the variables only they use, and rejects a Required
    attachment that depends on one. is_scheduled adds the lifecycle plan even without variable bindings.
    plans, keyed by (root, configuration), shares compiled graphs between the targets of one cook.
    """
    root = bindings._project(directory)
    policy = bindings.load_policy(root)
    choice = bindings.resolve_target(root, policy, kind, target, graph=graph, configuration=configuration)
    if choice["graph"] == bindings.RASTER:
        return {**choice, "scripts": {"version": VERSION, "invocations": []}}
    document = _read(root)
    attachments, slots = _prepare(root, policy, document)
    if check_sources:
        for index, source in enumerate(document.get("sources", [])):
            field = f"sources[{index}]"
            current = variables.extract(root, source["path"], field)
            if json.dumps(current, sort_keys=True) != json.dumps(source["variables"], sort_keys=True):
                _reject(field, "outdated generated declarations", "Preview save-scripts and apply the updated metadata.")
    key = (choice["root"], choice["configuration"])
    plan = None if plans is None else plans.get(key)
    if plans is not None and plan is None and any(
            (item["graph"], item["configuration"]) == (choice["graph"], choice["configuration"])
            for _, item, _ in attachments):
        plan = plans[key] = render_graph.compile_graph(root / key[0], configuration=key[1])
    return _link(root, choice, (kind, target), document["version"], attachments, slots, plan=plan,
                 is_shipping=is_shipping, is_scheduled=is_scheduled)


def _strip_slots(slots, retained, removed):
    """Keep the variables of the retained attachments, renumbered in ID order.

    A default does not excuse a removed producer: the shipped result would differ from the previewed one.
    """
    producers = {request["id"]: item["id"] for item in removed for request in item.get("bindings", [])
                 if request["access"] == "Write"}
    used = set()
    for item in retained:
        for request in item.get("bindings", []):
            sources = [request["id"]]
            if "carry" in slots[request["id"]]:
                sources.append(slots[request["id"]]["carry"]["from"])
            used.update(sources)
            for source in sources:
                if source in producers:
                    _reject(item["id"], f"shipping removes {producers[source]}, which produces {source}",
                            f"Set {producers[source]} to Required, set {item['id']} to Development or remove the "
                            "dependency.")
    return {identity: dict(slot, slot=index) for index, (identity, slot)
            in enumerate((key, slots[key]) for key in sorted(used))}


def _link(root, choice, target, version, attachments, slots, *, plan=None, is_shipping=False, is_scheduled=False):
    invocations = []
    retained = []
    removed = []
    scripts = {"version": version, "invocations": invocations}
    writers = {}
    grants = None
    total = 0
    for field, item, targets in attachments:
        if targets is not None and target not in targets:
            continue
        if item["graph"] != choice["graph"] or item["configuration"] != choice["configuration"]:
            continue
        if is_shipping and is_development(item):
            removed.append(item)
            continue
        retained.append(item)
        if grants is None:
            if plan is None:
                plan = render_graph.compile_graph(root / choice["root"], configuration=choice["configuration"])
            grants = {port["id"]: port for port in plan.get("script_endpoints", {}).get("ports", [])}
            scripts["semantic_digest"] = plan["semantic_digest"]

        cadence = item["ports"][0]["cadence"] if item["ports"] else item["cadence"]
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
        if "bindings" in item:
            invocations[-1]["bindings"] = [dict(request) for request in item["bindings"]]
        if "watch" in item:
            invocations[-1]["watch"] = item["watch"]
        if "purpose" in item:
            invocations[-1]["purpose"] = item["purpose"]
    if version == variables.VERSION or is_scheduled:
        if is_shipping:
            slots = _strip_slots(slots, retained, removed)
        plan = variables.link(slots, invocations, scripts.get("semantic_digest"), is_scheduled=is_scheduled)
        if plan is not None:
            scripts["variables"] = plan
    return {**choice, "scripts": scripts}
