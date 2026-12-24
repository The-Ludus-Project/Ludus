"""RS1 graph-owned permissions. Only a closed, expanded graph can prove a grant."""
from __future__ import annotations

from . import render_graph_buffers as buffers
from .render_graph_diagnostics import make_error

VERSION = 1
MAX_PORTS = 64
MAX_FIELDS = 32
MAX_INTERVAL = 65535
MAX_TRANSFER_BYTES = 64 * 1024 * 1024
PIXEL_BYTES = {"RGBA8Unorm": 4, "RGBA16Float": 8, "Depth32Float": 4}
INPUTS = {("ToneMap", "exposure"): "Float32", ("Accumulate", "samples"): "UInt32"}
WRITE_PHASES = ("Activated", "HostFrame", "BeforeRender")
READ_PHASES = ("OnDemand", "AfterAccumulation", "EveryRender")


def reject(source, field, cause, repair):
    error = make_error("Script", source, f"{field}: {cause}. {repair}", field=field, repair=repair)
    name, _, configuration = source.partition("#")
    error.location = {"source": name, "field": field}
    if configuration:
        error.location["configuration"] = configuration
    raise error


def fields(value, expected, source, field):
    if type(value) is not dict or value.keys() != expected:
        reject(source, field, "missing or unknown fields", f"Provide exactly {sorted(expected)}.")


def rows(value, limit, source, field, *, minimum=1):
    if type(value) is not list or not minimum <= len(value) <= limit:
        reject(source, field, "invalid list", f"Provide {minimum} to {limit} entries.")
    return enumerate(value)


def integer(value, minimum, maximum, source, field):
    if type(value) is not int or not minimum <= value <= maximum:
        reject(source, field, "invalid integer", f"Use a whole number from {minimum} to {maximum}.")


def identifier(value, source, field, graph, *, claimed=None):
    if type(value) is not str or not graph.IDENTIFIER.fullmatch(value):
        reject(source, field, "invalid ID", "Use a graph identifier of 1 to 63 characters.")
    if claimed is not None:
        if value.casefold() in claimed:
            reject(source, field, f"ambiguous ID {value}", "Choose a distinct ID, including across case variants.")
        claimed.add(value.casefold())


def _path(value, source, field, graph):
    if type(value) is not str or not 2 <= len(value.split("/")) <= graph.MAX_DEPTH + 1:
        reject(source, field, "incomplete instance path", "Name the root ID, every Subgraph caller and the node.")
    for part in value.split("/"):
        identifier(part, source, field, graph)


def _buffer(port, source, field, graph):
    layout = port["layout"]
    fields(layout, {"stride", "fields"}, source, field + ".layout")
    stride = layout["stride"]
    integer(stride, buffers.WORD_BYTES, buffers.MAX_STRIDE, source, field + ".layout.stride")
    claimed = set()
    for index, item in rows(layout["fields"], MAX_FIELDS, source, field + ".layout.fields"):
        key = f"{field}.layout.fields[{index}]"
        fields(item, {"id", "type"}, source, key)
        identifier(item["id"], source, key + ".id", graph, claimed=claimed)
        if item["type"] not in ("Float32", "UInt32", "Int32"):
            reject(source, key + ".type", "unknown scalar", "Choose Float32, UInt32 or Int32.")
    if stride != len(layout["fields"]) * buffers.WORD_BYTES:
        reject(source, field + ".layout.stride", "incompatible record", "Pack one 32-bit word per named field.")
    integer(port["offset"], 0, graph.ray.MAX_BUFFER_BYTES, source, field + ".offset")
    integer(port["count"], 1, MAX_TRANSFER_BYTES // stride, source, field + ".count")
    if port["offset"] % stride:
        reject(source, field + ".offset", "misaligned range", "Start at a multiple of the record stride.")


def validate_ports(ports, source, field, graph):
    claimed = set()
    for index, port in rows(ports, MAX_PORTS, source, field):
        key = f"{field}[{index}]"
        kind = port.get("kind") if type(port) is dict else None
        if kind not in ("Input", "Buffer", "Export"):
            reject(source, key + ".kind", "unsupported endpoint", "Choose Input, Buffer or Export.")
        expected = {"id", "kind", "producer", "port", "version", "layout", "access", "cadence"}
        if kind != "Input":
            expected.add("resource")
        if kind == "Buffer":
            expected.update(("offset", "count"))
        fields(port, expected, source, key)
        identifier(port["id"], source, key + ".id", graph, claimed=claimed)
        identifier(port["port"], source, key + ".port", graph)
        _path(port["producer"], source, key + ".producer", graph)
        if kind != "Input":
            _path(port["resource"], source, key + ".resource", graph)
        access = port["access"]
        if access not in ("Read", "Write") or (kind == "Input" and access != "Write") or (
                kind == "Export" and access != "Read"):
            reject(source, key + ".access", "unsupported access", "Write inputs, read exports or choose one buffer direction.")
        cadence = port["cadence"]
        if access == "Write":
            if cadence not in WRITE_PHASES:
                reject(source, key + ".cadence", "writes must precede consumers", f"Choose one of {WRITE_PHASES}.")
            integer(port["version"], 0, 0, source, key + ".version")
        else:
            if type(cadence) is dict:
                fields(cadence, {"every"}, source, key + ".cadence")
                integer(cadence["every"], 2, MAX_INTERVAL, source, key + ".cadence.every")
            elif cadence not in READ_PHASES:
                reject(source, key + ".cadence", "invalid result trigger", f"Choose one of {READ_PHASES} or an every interval.")
            integer(port["version"], 1, graph.MAX_PASSES, source, key + ".version")
        if kind == "Buffer":
            _buffer(port, source, key, graph)
        elif kind == "Export":
            layout = port["layout"]
            fields(layout, {"format", "extent"}, source, key + ".layout")
            if type(layout["format"]) is not str or layout["format"] not in PIXEL_BYTES:
                reject(source, key + ".layout.format", "unsupported pixel type", "Use the exported texture format.")
            for _, size in rows(layout["extent"], 2, source, key + ".layout.extent", minimum=2):
                integer(size, 1, graph.MAX_TARGET_EXTENT, source, key + ".layout.extent")
            if size_bytes(port) > MAX_TRANSFER_BYTES:
                reject(source, key + ".layout.extent", "transfer too large", "Export a smaller fixed texture.")
        elif port["layout"] not in INPUTS.values():
            reject(source, key + ".layout", "unsupported input type", "Match the scalar type of the input.")


def validate(declaration, source, graph):
    fields(declaration, {"version", "ports"}, source, "script_endpoints")
    integer(declaration["version"], VERSION, VERSION, source, "script_endpoints.version")
    validate_ports(declaration["ports"], source, "script_endpoints.ports", graph)


def size_bytes(port):
    if port["kind"] == "Buffer":
        return port["count"] * port["layout"]["stride"]
    if port["kind"] == "Export":
        width, height = port["layout"]["extent"]
        return width * height * PIXEL_BYTES[port["layout"]["format"]]
    return buffers.WORD_BYTES


def link(declaration, source, compiler):
    """Link exact output values before the compiler discards its per-instance port map."""
    operations = {item["id"]: item for item in compiler.passes}
    exports = {(item["resource"], item["version"]) for item in compiler.roots if item["kind"] == "Export"}
    has_accumulation = any(item["kind"] == "Accumulate" for item in compiler.passes)
    layouts = {}
    for index, port in enumerate(declaration["ports"]):
        field = f"script_endpoints.ports[{index}]"
        producer, name = port["producer"], port["port"]
        # A disabled node, or one inside a disabled Subgraph, runs no pass and keeps its authored endpoint.
        disabled = next((node for node in compiler.disabled_nodes if (producer + "/").startswith(node + "/")), None)
        if disabled:
            reject(source, field + ".producer", f"{disabled} is disabled",
                   "Enable the node, or rebind or remove the script that uses this endpoint.")
        if port["cadence"] == "AfterAccumulation" and not has_accumulation:
            reject(source, field + ".cadence", "no retained accumulation", "Add Accumulate or choose another trigger.")
        if port["kind"] == "Input":
            operation = operations.get(producer)
            if not operation or INPUTS.get((operation["kind"], name)) != port["layout"]:
                reject(source, field + ".port", f"missing or incompatible input {producer}.{name}",
                       "Choose a retained ToneMap.exposure (Float32) or Accumulate.samples (UInt32).")
            continue
        value = compiler.script_outputs.get((producer, name))
        if value is None or value.resource != port["resource"] or not value.defined:
            reject(source, field + ".producer", f"no defined output {producer}.{name} for this resource",
                   "Choose the exact retained writer path, output port and allocation.")
        if port["version"] != value.version:
            reject(source, field + ".version", f"{producer}.{name} produces version {value.version}",
                   "Rebind to that version or restore the original writer.")
        resource = compiler.resources.get(value.resource, {})
        if port["kind"] == "Export":
            if (value.resource, value.version) not in exports or resource.get("presentation"):
                reject(source, field + ".resource", "transient or presentation texture", "Export this result offscreen.")
            if "view_scale" in resource or port["layout"] != {k: resource[k] for k in ("format", "extent")}:
                reject(source, field + ".layout", "incompatible texture", "Match the fixed export format and dimensions.")
        else:
            if resource.get("format") != "Bytes" or "shader_struct" in resource or "bytes_per_pixel" in resource:
                reject(source, field + ".resource", "no fixed persistent buffer", "Connect a Buffer with explicit bytes.")
            if port["offset"] + size_bytes(port) > resource["extent"][0]:
                reject(source, field + ".count", "range exceeds buffer capacity", "Reduce the record count or byte offset.")
            if layouts.setdefault(value.resource, port["layout"]) != port["layout"]:
                reject(source, field + ".layout", "conflicting record layouts", "Use one layout for this allocation.")
