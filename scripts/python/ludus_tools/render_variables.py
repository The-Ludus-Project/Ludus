"""RV1/RV2. Normalize project-owned declarations, link selected RS1 grants to numeric slots and
compile the dependency schedule: watched sources, stable topological order and reverse edges."""
from __future__ import annotations

import hashlib
import json
import math
import re
import struct

from . import render_graph, render_graph_bindings as bindings, render_graph_build as build
from . import render_graph_endpoints as endpoints
from .errors import ToolingError

FILE_NAME = "ludus.render-scripts.json"
VERSION = 2
MAX_VARIABLES = 64
MAX_INSTANCES = 16
MAX_ELEMENTS = 256
MAX_DEPTH = 4
MAX_SLOT_BYTES = 4096
MAX_CATALOG_BYTES = 16384
MAX_SOURCE_BYTES = 1024 * 1024
MARKER = b"// ludus-variable-v1 "
# A World object key: a version-4 UUID, or a version-1 ID in the World document's own spelling.
ENTITY = re.compile(r"[A-Za-z0-9_.:-]{1,64}\Z")
# RV3. Types that can hold one World field. World numbers are finite JSON numbers.
FIELD_TYPES = ("Boolean", "Int32", "UInt32", "Float32", "Float64")
# Relative dimensions within one project/capture branch. A render invocation also
# knows its frame even though retries in later presentations reuse the render key.
KEYS = {"Project": set(), "Target": {"target"}, "Graph": {"target", "graph"},
        "View": {"target", "view"}, "Frame": {"frame"},
        "Render": {"target", "graph", "view", "frame", "render"}, "Capture": {"capture"}}
SCOPES = tuple(KEYS)
INTEGERS = {prefix + str(bits): (-(1 << (bits - 1)), (1 << (bits - 1)) - 1) if prefix == "Int"
            else (0, (1 << bits) - 1) for bits in (8, 16, 32, 64) for prefix in ("Int", "UInt")}
WIDTHS = {"Boolean": 1, "Float32": 4, "Float64": 8,
          **{name: (high.bit_length() + 7) // 8 for name, (_, high) in INTEGERS.items()}}
# RV2 dependency plan. The native Schedule (schedule.hpp) holds the same bounds.
HOST_PHASES = ("InputsChanged", "RunOnce")
PHASE_ORDER = ("Activated", "InputsChanged", "HostFrame", "BeforeRender")
TRIGGERS = {"Activated": "Activated", "InputsChanged": "InputsChanged", "HostFrame": "HostFrame",
            "BeforeRender": "BeforeRender", "RunOnce": "RunOnce"}
ACCESS = ("Read", "Write", "Previous")
CHANGES = ("Membership", "Topology", "Deformation", "Placement", "Material", "Light")
COLLECTIONS = ("AnyLight", "AnyGeometry")
HOST_INPUTS = ("Time", "Camera", "Seed")
MAX_WATCH = 32
MAX_CHANNELS = 128
MAX_REFERENCES = 1024
MAX_OUTPUTS = 64


def reject(field, cause, repair, *, action="", subject="", related=""):
    """Raise one located error. action, subject and related let the Editor offer the repair in place."""
    try:
        endpoints.reject(FILE_NAME, field, cause, repair)
    except ToolingError as error:
        if action:
            error.location.update(action=action, subject=subject, related=related)
        raise


def _identifier(value, field, claimed=None):
    endpoints.identifier(value, FILE_NAME, field, render_graph, claimed=claimed)


def _entity(value, field):
    if type(value) is not str or not ENTITY.fullmatch(value):
        reject(field, "invalid object", "Pick an object of the World again.")


def _layout(kind, field, depth=0):
    """Bound the expanded payload before traversing defaults or generating native storage."""
    if type(kind) is str and kind in WIDTHS:
        return WIDTHS[kind]
    if type(kind) is not dict or depth >= MAX_DEPTH:
        reject(field, "unsupported variable type or depth", "Use a scalar or up to four vector, array or record levels.")
    if "vector" in kind:
        endpoints.fields(kind, {"vector", "length"}, FILE_NAME, field)
        endpoints.integer(kind["length"], 2, 4, FILE_NAME, field + ".length")
        if type(kind["vector"]) is not str or kind["vector"] not in WIDTHS:
            reject(field, "invalid component", "Choose a scalar vector component.")
        return kind["length"] * WIDTHS[kind["vector"]]
    if "array" in kind:
        endpoints.fields(kind, {"array", "capacity"}, FILE_NAME, field)
        endpoints.integer(kind["capacity"], 1, MAX_ELEMENTS, FILE_NAME, field + ".capacity")
        return WIDTHS["UInt32"] + kind["capacity"] * _layout(kind["array"], field + ".array", depth + 1)
    endpoints.fields(kind, {"record"}, FILE_NAME, field)
    size = 0
    claimed = set()
    for index, member in endpoints.rows(kind["record"], endpoints.MAX_FIELDS, FILE_NAME, field + ".record"):
        key = f"{field}.record[{index}]"
        endpoints.fields(member, {"id", "type"}, FILE_NAME, key)
        _identifier(member["id"], key + ".id", claimed)
        size += _layout(member["type"], key + ".type", depth + 1)
    return size


def _value(kind, value, field):
    if type(kind) is dict:
        if "record" in kind:
            endpoints.fields(value, {m["id"] for m in kind["record"]}, FILE_NAME, field)
            return {m["id"]: _value(m["type"], value[m["id"]], field + "." + m["id"]) for m in kind["record"]}
        if "vector" in kind:
            element, minimum, limit = kind["vector"], kind["length"], kind["length"]
        else:
            element, minimum, limit = kind["array"], 0, kind["capacity"]
        return [_value(element, v, f"{field}[{i}]")
                for i, v in endpoints.rows(value, limit, FILE_NAME, field, minimum=minimum)]
    if kind in INTEGERS:
        endpoints.integer(value, *INTEGERS[kind], FILE_NAME, field)
        return value
    if kind == "Boolean":
        if type(value) is bool:
            return value
    elif type(value) in (float, int):
        try:
            number = float(value)
            if kind == "Float32":
                number = struct.unpack("<f", struct.pack("<f", number))[0]
            if math.isfinite(number):
                return number
        except OverflowError:
            pass
    reject(field, f"invalid {kind}", f"Use a finite, representable {kind} value.")


def _declaration(row, field, owner, ids, names, operations):
    expected = {"id", "namespace", "name", "type", "scope", "default", "readers", "writer"}
    optional = {"unit", "bounds", "carry", "field"}
    endpoints.fields(row, expected | (optional.intersection(row) if type(row) is dict else set()), FILE_NAME, field)
    _identifier(row["id"], field + ".id", ids)
    _identifier(row["namespace"], field + ".namespace")
    for key in ("name", "unit"):
        text = row.get(key, "")
        if type(text) is not str or not text.isprintable() or text != text.strip() or len(text) > 128 or (
                key == "name" and not text):
            reject(field + "." + key, "invalid label", "Use printable text up to 128 characters without outer spaces.")
    identity = (row["namespace"].casefold(), bindings._portable(row["name"]))
    if identity in names:
        reject(field + ".name", "ambiguous name", "Rename the variable or choose another namespace.")
    names.add(identity)
    if row["scope"] not in SCOPES:
        reject(field + ".scope", "unknown scope", f"Select one of {SCOPES}.")
    kind = row["type"]
    size = _layout(kind, field + ".type")
    if size > MAX_SLOT_BYTES:
        reject(field + ".type", f"{size} bytes per instance", f"Reduce capacity to fit {MAX_SLOT_BYTES} bytes.")
    slot = dict(row, bytes=size, owner=owner, unit=row.get("unit", ""))
    if row["default"] is not None:
        slot["default"] = _value(kind, row["default"], field + ".default")
    if "bounds" in row:
        bounds = row["bounds"]
        if type(kind) is not str or kind == "Boolean" or type(bounds) is not list or len(bounds) != 2:
            reject(field + ".bounds", "invalid bounds", "Give a numeric scalar an inclusive [minimum, maximum] pair.")
        low, high = slot["bounds"] = [_value(kind, v, field + ".bounds") for v in bounds]
        if low > high or (slot["default"] is not None and not low <= slot["default"] <= high):
            reject(field + ".bounds", "inverted bounds or default outside range", "Order bounds and fit the default.")
    seen = set()
    for index, reader in endpoints.rows(row["readers"], len(operations), FILE_NAME, field + ".readers", minimum=0):
        _identifier(reader, f"{field}.readers[{index}]", seen)
        if reader not in operations:
            reject(field + ".readers", "unknown reader", "Reference an existing attachment ID.")
    slot["readers"] = sorted(row["readers"])
    if row["writer"] is not None:
        _identifier(row["writer"], field + ".writer")
        if row["writer"] not in operations:
            reject(field + ".writer", "unknown writer", "Reference an existing attachment ID.")
    elif slot["default"] is None:
        reject(field + ".default", "unset without producer", "Bind one writer or supply a typed default.")
    if "carry" in row:
        carry = row["carry"]
        endpoints.fields(carry, {"from", "missing"}, FILE_NAME, field + ".carry")
        _identifier(carry["from"], field + ".carry.from")
        if (row["writer"] is not None or row["default"] is None or row["scope"] not in ("View", "Target")
                or carry["missing"] not in ("Keep", "Reset")):
            reject(field + ".carry", "ambiguous carry", "Use an initialized View or Target, no writer and Keep or Reset.")
    if "field" in row:
        link = row["field"]
        endpoints.fields(link, {"entity", "component", "field"}, FILE_NAME, field + ".field")
        _entity(link["entity"], field + ".field.entity")
        _identifier(link["component"], field + ".field.component")
        _identifier(link["field"], field + ".field.field")
        if (row["writer"] is not None or row["default"] is None or row["scope"] != "Target" or "carry" in row
                or type(kind) is not str or kind not in FIELD_TYPES):
            reject(field + ".field", "ambiguous World field",
                   f"Use an initialized Target value of {FIELD_TYPES}, without a writer or a carry.")
    return slot


def field_value(slot, world):
    """The World's value of a field variable, or its declared default when the World has no such field.

    A value outside the declared type or bounds is an error, because every reader would then use another
    value than the one the World shows.
    """
    link = slot["field"]
    for entity in world.get("entities", []) if type(world) is dict else []:
        if type(entity) is not dict or link["entity"] not in (entity.get("uuid"), entity.get("id")):
            continue
        components = entity.get("components")
        component = components.get(link["component"]) if type(components) is dict else None
        if type(component) is not dict or link["field"] not in component:
            break
        field = f"{slot['id']}.field"
        value = component[link["field"]]
        if slot["type"] in INTEGERS and type(value) is float and value.is_integer():
            value = int(value)
        value = _value(slot["type"], value, field)
        if "bounds" in slot and not slot["bounds"][0] <= value <= slot["bounds"][1]:
            reject(field, f"World value {value} is outside the variable's bounds",
                   "Change the World field or widen the bounds.")
        return value
    return slot["default"]


def extract(root, path, field):
    """Explicit build only. A whole-line JSON annotation is data, irrespective of C++ preprocessing."""
    try:
        source = bindings._reference(root, path, field, kind="declaration", suffix=".cpp")
        lines = build.read(source, MAX_SOURCE_BYTES).splitlines()
        rows = []
        for line_number, line in enumerate(lines, 1):
            line = line.lstrip()
            if line.startswith(b"// ludus-variable-"):
                if not line.startswith(MARKER):
                    reject(field, f"unknown annotation at line {line_number}", "Use // ludus-variable-v1 followed by JSON.")
                rows.append(build.document(line[len(MARKER):], f"{path}:{line_number}"))
                if len(rows) > MAX_VARIABLES:
                    reject(field, "too many declarations", f"Keep at most {MAX_VARIABLES} variables.")
    except ToolingError as error:
        if error.code == "RenderGraphScript":
            raise
        reject(field, error.message, "Restore the project .cpp file and correct its literal JSON annotations.")
    if not rows:
        reject(field, "missing declarations", "Add a // ludus-variable-v1 JSON line or remove the source.")
    return rows


def catalog(root, document, *, refresh=False):
    """Return one project-wide table. Slot numbers never depend on selection, labels or file order."""
    operations = {item["id"] for item in document["attachments"]}
    slots = {}
    ids, names, paths = set(), set(), set()
    total = 0

    def append(rows, field, owner, minimum):
        nonlocal total
        for i, row in endpoints.rows(rows, MAX_VARIABLES, FILE_NAME, field, minimum=minimum):
            key = f"{field}[{i}]"
            slot = _declaration(row, key, owner, ids, names, operations)
            total += slot["bytes"]
            if len(slots) >= MAX_VARIABLES or total > MAX_CATALOG_BYTES:
                reject(key, "catalog overflow", f"Keep at most {MAX_VARIABLES} slots and {MAX_CATALOG_BYTES} bytes.")
            slots[slot["id"]] = slot

    append(document["variables"], "variables", "Project", 0)
    for i, source in endpoints.rows(document["sources"], MAX_VARIABLES, FILE_NAME, "sources", minimum=0):
        field = f"sources[{i}]"
        endpoints.fields(source, {"path", "variables"}, FILE_NAME, field)
        path = source["path"]
        if refresh:
            source["variables"] = extract(root, path, field + ".path")
        else:
            try:
                bindings._reference(root, path, field + ".path", kind="declaration", suffix=".cpp")
            except ToolingError as error:
                reject(field + ".path", error.message, "Restore the source or update its path and rebuild.")
        if path in paths:
            reject(field, "duplicate owner", "List each source once.")
        paths.add(path)
        append(source["variables"], field + ".variables", path, 1)
    slots = dict(sorted(slots.items()))
    for index, slot in enumerate(slots.values()):
        slot["slot"] = index
        if "carry" in slot:
            start = slots.get(slot["carry"]["from"])
            if (not start or start["scope"] != "Render" or start["writer"] is None
                    or start["type"] != slot["type"] or start["unit"] != slot["unit"]):
                reject(slot["id"] + ".carry", "incompatible carry source", "Choose a written Render of the same type and unit.")
    for index, item in enumerate(document["attachments"]):
        field = f"attachments[{index}].bindings"
        current, previous, reads = set(), set(), set()
        for i, request in endpoints.rows(item.get("bindings", []), MAX_VARIABLES, FILE_NAME, field, minimum=0):
            key = f"{field}[{i}]"
            endpoints.fields(request, {"id", "type", "scope", "unit", "access"}, FILE_NAME, key)
            # One current access per ID. A prior-version read may accompany the write it feeds back.
            _identifier(request["id"], key + ".id", previous if request["access"] == "Previous" else current)
            if request["access"] == "Read":
                reads.add(request["id"].casefold())
            if request["id"].casefold() in reads and request["id"].casefold() in previous:
                reject(key + ".access", "current and previous read", "Read either the current or the previous version.")
            slot = slots.get(request["id"])
            if slot is None:
                reject(key, "missing variable", "Restore the declaration or rebind by ID.")
            _layout(request["type"], key + ".type")
            for name in ("type", "scope", "unit"):
                if request[name] != slot[name]:
                    reject(key + "." + name, f"changed {name}", "Rebind to the current declaration or restore it.")
            access = request["access"]
            if not ((access in ("Read", "Previous") and item["id"] in slot["readers"]) or
                    (access == "Write" and item["id"] == slot["writer"])):
                reject(key + ".access", "denied access", "Grant this attachment the requested access or remove the binding.")
            if access == "Previous" and slot["default"] is None:
                reject(key + ".access", "feedback without an initial value",
                       "Give the variable a typed default or read its current version.")
    return slots


def watch(item, field):
    """Normalize one operation's watched sources to sorted channel keys. Never reads the World."""
    channels = []
    for index, source in endpoints.rows(item.get("watch", []), MAX_WATCH, FILE_NAME, field, minimum=0):
        key = f"{field}[{index}]"
        if type(source) is dict and "entity" in source and "component" in source:
            endpoints.fields(source, {"entity", "component", "fields"}, FILE_NAME, key)
            _entity(source["entity"], key + ".entity")
            _identifier(source["component"], key + ".component")
            claimed = set()
            for i, name in endpoints.rows(source["fields"], endpoints.MAX_FIELDS, FILE_NAME, key + ".fields"):
                _identifier(name, f"{key}.fields[{i}]", claimed)
            channels += [f"entity:{source['entity']}:{source['component']}.{name}" for name in source["fields"]]
            continue
        if type(source) is dict and ("entity" in source or "collection" in source):
            kind = "entity" if "entity" in source else "collection"
            endpoints.fields(source, {kind, "changes"}, FILE_NAME, key)
            target = source[kind]
            if kind == "entity":
                _entity(target, key + ".entity")
            elif type(target) is dict:
                endpoints.fields(target, {"components"}, FILE_NAME, key + ".collection")
                claimed = set()
                for i, name in endpoints.rows(target["components"], endpoints.MAX_FIELDS, FILE_NAME,
                                              key + ".collection.components"):
                    _identifier(name, f"{key}.collection.components[{i}]", claimed)
                target = "+".join(sorted(target["components"]))
            elif target not in COLLECTIONS:
                reject(key + ".collection", "unknown collection", f"Choose {COLLECTIONS} or list components.")
            allowed = CHANGES if kind == "collection" else CHANGES[1:]
            claimed = set()
            for i, change in endpoints.rows(source["changes"], len(allowed), FILE_NAME, key + ".changes"):
                if change not in allowed or change in claimed:
                    reject(f"{key}.changes[{i}]", "unknown or repeated change", f"Choose distinct values from {allowed}.")
                claimed.add(change)
            channels += [f"{kind}:{target}:{change}" for change in source["changes"]]
            continue
        if type(source) is dict and "setting" in source:
            endpoints.fields(source, {"setting"}, FILE_NAME, key)
            _identifier(source["setting"], key + ".setting")
            channels.append(f"setting:{item['id']}.{source['setting']}")
            continue
        endpoints.fields(source, {"host"}, FILE_NAME, key)
        if source["host"] not in HOST_INPUTS:
            reject(key + ".host", "unknown host input", f"Choose one of {HOST_INPUTS}.")
        channels.append(f"host:{source['host']}")
    if len(set(channels)) != len(channels):
        reject(field, "source watched twice", "Watch each entity field, change or input once.")
    return sorted(channels)


def _cycle(dependencies, invocations, reads, producers):
    """Name one dependency path that returns to its start, and a read that would break it."""
    path = [min(dependencies)]
    while path.count(path[-1]) < 2:
        path.append(min(dependencies[path[-1]]))
    path = path[path.index(path[-1]):]
    # Every step reads from the next one, so the first read of the path closes the loop.
    variable = next(slot["id"] for slot in reads[path[0]] if producers.get(slot["slot"]) == path[1])
    return " -> ".join(invocations[i]["id"] for i in path), variable, invocations[path[0]]["id"]


def _schedule(slots, invocations, order, reads, previous, outputs):
    """Channel keys sort by kind and ID, so indices never depend on attachment or label order."""
    watched = {i: watch(item, f"invocations[{i}].watch") for i, item in enumerate(invocations)}
    keys = set().union(*watched.values()) | {f"variable:{s['id']}" for group in (reads, previous, outputs)
                                             for rows in group.values() for s in rows}
    channels = sorted(keys)
    if len(channels) > MAX_CHANNELS:
        reject("bindings", f"{len(channels)} dependency channels", f"Watch at most {MAX_CHANNELS} sources and variables.")
    number = {key: i for i, key in enumerate(channels)}
    schedule = []
    references = 0
    for index in order:
        item = invocations[index]
        cadence = item["cadence"]
        inputs = sorted(number[k] for k in watched[index] + [f"variable:{s['id']}" for s in reads[index]])
        entry = {"invocation": index, "trigger": TRIGGERS.get(cadence, "Completion") if type(cadence) is str
                 else "Completion", "inputs": inputs,
                 "previous": sorted(number[f"variable:{s['id']}"] for s in previous[index]),
                 "outputs": sorted(number[f"variable:{s['id']}"] for s in outputs[index])}
        if entry["trigger"] == "InputsChanged" and not inputs:
            reject(item["id"], "nothing to watch", "Watch a source, read a variable or run once on graph activation.")
        references += len(inputs) + len(entry["previous"]) + len(entry["outputs"])
        schedule.append(entry)
    if references > MAX_REFERENCES:
        reject("bindings", f"{references} dependency references", f"Keep at most {MAX_REFERENCES} across the plan.")
    dependents = [[p for p, entry in enumerate(schedule) if channel in entry["inputs"]] for channel in range(len(channels))]
    return channels, schedule, dependents


def link(slots, invocations, graph_digest, *, is_scheduled=False):
    """Link active dependencies only. A carry or a prior-version read crosses executions and never
    adds a same-render edge. is_scheduled orders invocations that bind no variable too."""
    producers = {}
    reads = {}
    previous = {}
    outputs = {}
    for index, item in enumerate(invocations):
        reads[index] = []
        previous[index] = []
        outputs[index] = []
        for request in item.get("bindings", []):
            slot = slots[request["id"]]
            number = slot["slot"]
            access = request["access"]
            if access == "Write":
                outputs[index].append(slot)
                producers[number] = index
            else:
                (previous if access == "Previous" else reads)[index].append(slot)
            request.clear()
            request.update(slot=number, access=access)
    if not invocations or not (is_scheduled or producers or any(reads.values()) or any(previous.values())):
        return None
    dependencies = {i: set() for i in reads}
    for index, inputs in reads.items():
        for slot in inputs:
            producer = producers.get(slot["slot"])
            if producer is None:
                if slot["default"] is None:
                    reject(slot["id"], "missing active input", "Activate its writer for this target or supply a default.",
                           action="AddDefault", subject=slot["id"], related=invocations[index]["id"])
            else:
                dependencies[index].add(producer)
    order = []
    while dependencies:
        ready = sorted(i for i, pending in dependencies.items() if not pending)
        if not ready:
            cycle, variable, reader = _cycle(dependencies, invocations, reads, producers)
            reject("bindings", f"cyclic dependencies {cycle}",
                   "Remove a dependency, read the previous version with an initial value or carry a prior result.",
                   action="UsePrevious", subject=variable, related=reader)
        for index in ready:
            order.append(index)
            del dependencies[index]
        for pending in dependencies.values():
            pending.difference_update(ready)
    # Grants on a later result cannot feed an earlier invocation. Distinct completion
    # triggers have no guaranteed relative order, even when they coincide once.
    for index, inputs in reads.items():
        for slot in inputs:
            producer = producers.get(slot["slot"])
            if producer is not None:
                start = invocations[producer]["cadence"]
                end = invocations[index]["cadence"]
                phases = PHASE_ORDER
                if start != end and (start not in phases or (end in phases and phases.index(start) > phases.index(end))):
                    reject(slot["id"], "producer is not available at this cadence",
                           "Move the writer earlier, read its previous version or carry a completed result.",
                           action="UsePrevious", subject=slot["id"], related=invocations[index]["id"])
        for slot in reads[index] + previous[index]:
            for output in outputs[index]:
                if not KEYS[slot["scope"]] <= KEYS[output["scope"]]:
                    reject(output["id"], f"ambiguous write from {slot['scope']} to {output['scope']}",
                           "Use a matching scope or explicitly carry a selected render result.",
                           action="MatchScope", subject=output["id"], related=slot["id"])
    for index, rows in outputs.items():
        if len(rows) > MAX_OUTPUTS:
            reject(invocations[index]["id"], "too many outputs", f"Write at most {MAX_OUTPUTS} variables per operation.")
    channels, schedule, dependents = _schedule(slots, invocations, order, reads, previous, outputs)
    rows = list(slots.values())
    semantic = [{k: v for k, v in row.items() if k not in ("owner", "name", "namespace")} for row in rows]
    grants = [(item["id"], item["cadence"], item["ports"], item.get("bindings", []), schedule_entry)
              for item, schedule_entry in zip(invocations, sorted(schedule, key=lambda entry: entry["invocation"]))]
    encoded = json.dumps([VERSION, MAX_INSTANCES, graph_digest, semantic, grants], sort_keys=True, separators=(",", ":")).encode()
    return {"slots": rows, "order": order, "digest": hashlib.sha256(encoded).hexdigest(),
            "max_instances": MAX_INSTANCES, "channels": channels, "schedule": schedule, "dependents": dependents}
