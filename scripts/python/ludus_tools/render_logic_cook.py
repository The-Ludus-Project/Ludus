"""RS6. Cook the render scripts and callbacks of one admitted choice into the player's logic payload.

The payload holds the numeric lifecycle plan of render_callbacks, the graph values each operation writes
or reads, and stripped Luau bytecode. It names no source file in a shipping cook. The player decodes it
in apps/first_person_player/player_render_logic.cpp, which checks every range again.

A graph input an operation writes becomes one more value slot after the project variables. The session
then validates, versions and publishes it with the operation's variables, and a failed operation leaves
the last accepted value in use.
"""
from __future__ import annotations

import struct

from . import render_callbacks as callbacks
from . import render_graph_build as build
from . import render_graph_scripts as scripts
from . import render_script_compiler as compiler
from . import render_variables as variables
from .errors import ToolingError

MAX_WORLD_BYTES = 64 * 1024 * 1024
MAGIC = b"LURLOGIC"
VERSION = 1
SUFFIX = ".lurlogic"
FLAVORS = ("development", "shipping")
MAX_BYTES = 16 * 1024 * 1024
NO_INDEX = 2**32 - 1
DIGEST_BYTES = 32
# Limits of the script host (render_scripts/host.hpp) and of one GPU copy (result_readback.hpp).
MAX_EVENT_INPUTS = 16
MAX_READ_SOURCES = 4
MAX_READ_FIELDS = 32
RGBA8_CHANNELS = 4
WORD_BYTES = 4
LUAU_INPUTS = ("Boolean", "Int8", "Int16", "Int32", "UInt8", "UInt16", "UInt32", "Float32", "Float64")
LUAU_OUTPUTS = ("Float32", "UInt32")
TRIGGERS = ("Activated", "InputsChanged", "HostFrame", "BeforeRender", "Completion", "RunOnce")
CADENCES = ("Phase", "EveryRender", "AfterAccumulation", "OnDemand")
PROVIDERS = ("Luau", "Native")
ELEMENTS = ("Float32", "UInt32", "Int32", "Unorm8")
READ_KINDS = ("Export", "Buffer")
# Pass input, value type and inclusive range, matching RenderGraphPassInputs.
INPUTS = {"exposure": (0, "Float32", 0.01, 64.0), "samples": (1, "UInt32", 1, 4096)}
SCOPES = variables.SCOPES + ("Input",)
# Host changes that can move a watched source. A player reports changes per category, so an entity watch
# may run once more than in the Editor. The operation then reads the same values.
CHANGE_BITS = {"Time": 1, "Camera": 2, "Seed": 4, "Lights": 8, "Instances": 16, "Geometry": 32}
WORLD_CHANGES = {"Light": ("Lights",), "Placement": ("Instances", "Lights"), "Material": ("Instances",),
                 "Membership": ("Instances", "Lights"), "Topology": ("Geometry",), "Deformation": ("Geometry",)}


def fail(code, message, *, location=None):
    raise ToolingError("RenderLogic" + code, message[:4096], location=location)


def _change_mask(channel):
    kind, _, name = channel.partition(":")
    if kind == "host":
        return CHANGE_BITS[name]
    if kind in ("entity", "collection"):
        change = name.rpartition(":")[2]
        names = WORLD_CHANGES.get(change, ("Lights", "Instances", "Geometry"))
        return sum(CHANGE_BITS[item] for item in names)
    return 0


class _Strings:
    def __init__(self):
        self.data = bytearray()

    def add(self, text):
        encoded = text.encode("utf-8")
        start = len(self.data)
        self.data += encoded
        return start, len(encoded)


def _reads(item, interface, records):
    """The GPU copies and result values of one reader, equal to the Editor's RenderGraphResultReader."""
    reads, fields = [], []
    for port in item["ports"]:
        if port["access"] != "Read":
            continue
        index = interface["resources"].get(port["resource"])
        if index is None:
            fail("Endpoint", f"{item['id']}: {port['resource']} is not part of the cooked graph. Build & Preview the "
                 "graph, rebind the endpoint and cook again.")
        source = len(reads)
        if port["kind"] == "Export":
            width, height = port["layout"]["extent"]
            if port["layout"]["format"] != "RGBA8Unorm":
                fail("Unsupported", f"{item['id']}: the player reads RGBA8Unorm exports, not "
                     f"{port['layout']['format']}. Export RGBA8Unorm, or read a persistent Buffer.")
            reads.append((READ_KINDS.index("Export"), index, 0, 0, width, height))
            fields += [(source, ELEMENTS.index("Unorm8"), 1, channel, RGBA8_CHANNELS, width * height, width * height)
                       for channel in range(RGBA8_CHANNELS)]
            continue
        declared, stride, count = port["layout"]["fields"], port["layout"]["stride"], port["count"]
        reads.append((READ_KINDS.index("Buffer"), index, port["offset"], count * stride, 0, 0))
        is_summed = count * len(declared) > MAX_READ_FIELDS
        for record in range(1 if is_summed else count):
            fields += [(source, ELEMENTS.index(field["type"]), int(is_summed), record * stride + number * WORD_BYTES,
                        stride, count if is_summed else 1, 1) for number, field in enumerate(declared)]
    if len(reads) > MAX_READ_SOURCES or len(fields) > MAX_READ_FIELDS:
        fail("Capacity", f"{item['id']} reads {len(reads)} endpoints and {len(fields)} values. One callback receives at "
             f"most {MAX_READ_FIELDS} values from {MAX_READ_SOURCES} endpoints. Read fewer records or split the script.")
    first = len(records["fields"])
    records["fields"] += fields
    records["reads"] += reads
    return len(reads), first, len(fields)


def check_luau(item, operation, plan, write_count):
    slots = plan["slots"]
    inputs = operation["inputs"] + operation["previous"]
    for index in inputs:
        if slots[index]["type"] not in LUAU_INPUTS:
            fail("Unsupported", f"{item['id']} reads {slots[index]['id']}, which is not a scalar a Luau script can receive "
                 "exactly. Read scalars of at most 32 bits or Float64, or write the callback in C++.")
    for index in operation["outputs"]:
        if slots[index]["type"] not in LUAU_OUTPUTS:
            fail("Unsupported", f"{item['id']} writes {slots[index]['id']}. A Luau script writes Float32 or UInt32. "
                 "Change the variable's type or write the callback in C++.")
    if len(inputs) > MAX_EVENT_INPUTS:
        fail("Capacity", f"{item['id']} reads {len(inputs)} variables. A Luau script receives at most "
             f"{MAX_EVENT_INPUTS}. Combine values or write the callback in C++.")
    if len(operation["outputs"]) + write_count > variables.MAX_OUTPUTS:
        fail("Capacity", f"{item['id']} writes too many values. Split the script.")


def _compile(root, item, compile_source, sources):
    """Bytecode of one Luau source. The caller checks the recorded digest again before publication."""
    path = item["source"]
    data = build.read(root / path, compiler.MAX_SOURCE_BYTES)
    sources[path] = build.digest(data)
    try:
        return compile_source(data.decode("utf-8").replace("\r\n", "\n"))
    except (ValueError, OSError) as error:
        fail("Source", f"{path}: {error}", location={"source": path})


def port_slot(port, authored, offset):
    """The value slot of one written graph input. Its default is the authored value of the node."""
    _, value_type, low, high = INPUTS[port["port"]]
    data = callbacks.pack(value_type, authored)
    row = {"id": "port:" + port["id"], "type": value_type, "scope": "Input", "unit": ""}
    return {**row, "contract": callbacks.contract(row), "offset": offset, "bytes": len(data),
            "nodes": [[callbacks.KINDS.index(value_type), 0]], "has_default": True, "default": data.hex(), "carry": None,
            "bounds": (callbacks.pack(value_type, low) + callbacks.pack(value_type, high)).hex()}


def value_slots(plan, authored):
    """The plan's variables as session slots, with each carry named by slot number."""
    number = {slot["id"]: index for index, slot in enumerate(plan["slots"])}
    slots = []
    for slot in plan["slots"]:
        carry = authored[slot["id"]].get("carry")
        slots.append({**slot, "carry": None if carry is None else (number[carry["from"]], carry["missing"] == "Reset")})
    return slots


def _read_world_fields(root, choice, authored, slots, sources):
    """Start each World field variable from this target's World, which the cooked player then draws.

    A scene has no World fields, so its variables keep the declared defaults.
    """
    linked = [slot for slot in slots if "field" in authored[slot["id"]]]
    path = choice["target"].get("world")
    if not linked or path is None:
        return
    data = build.read(root / path, MAX_WORLD_BYTES)
    sources[path] = build.digest(data)
    world = build.document(data, path)
    for slot in linked:
        slot["default"] = callbacks.pack(slot["type"], variables.field_value(authored[slot["id"]], world)).hex()


def _write_slots(item, interface, slots, claimed):
    """Append one value slot per graph input and return the new slot numbers with their pass inputs."""
    writes = []
    for port in item["ports"]:
        if port["access"] != "Write":
            continue
        if port["kind"] != "Input":
            fail("Unsupported", f"{item['id']}: the player cannot upload {port['resource']} from a script. Write a "
                 "ToneMap or Accumulate input, or remove the attachment.")
        owner = interface["inputs"].get(port["producer"])
        if owner is None or owner["port"] != port["port"]:
            fail("Endpoint", f"{item['id']}: {port['producer']}.{port['port']} is not part of the cooked graph. Build & "
                 "Preview the graph, rebind the endpoint and cook again.")
        if owner["denoised"] and port["port"] == "exposure":
            fail("Unsupported", f"{item['id']}: exposure cannot change after a Denoise node. Remove Denoise from this "
                 "configuration, or attach the script to a configuration without it.")
        kind = INPUTS[port["port"]][0]
        if (owner["pass"], kind) in claimed:
            fail("Endpoint", f"{item['id']}: two scripts write {port['producer']}.{port['port']}. Keep one writer.")
        claimed.add((owner["pass"], kind))
        slots.append(port_slot(port, owner["authored"], sum(slot["bytes"] for slot in slots)))
        writes.append((len(slots) - 1, owner["pass"], kind))
    return writes


def cook_logic(root, choice, interface, *, artifact, is_shipping, compile_source, profile):
    """Encode one resolved choice. Returns (payload, summary), or (None, None) when nothing is attached.

    choice comes from render_graph_scripts.resolve(..., check_sources=True, is_scheduled=True).
    interface is the script_interface of the cooked runtime. compile_source(text) returns bytecode of the
    paired compiler whose identity is profile.
    """
    selected = choice["scripts"]
    invocations = selected["invocations"]
    if not invocations:
        return None, None
    if selected["semantic_digest"] != interface["semantic_digest"]:
        fail("Stale", "The graph changed after its scripts were resolved. Save the graph and cook again.")
    plan = callbacks.compile_plan(root, choice, requires_native=False)
    authored = {row["id"]: row for row in selected["variables"]["slots"]}
    slots = value_slots(plan, authored)
    strings, sources, programs = _Strings(), {}, bytearray()
    _read_world_fields(root, choice, authored, slots, sources)
    records = {"operations": [], "writes": [], "reads": [], "fields": []}
    references, slot_references = [], []
    channels = [(slot, _change_mask(key)) for slot, key in zip(plan["channel_slots"], plan["channels"])]
    claimed = set()
    has_native = False
    by_id = {item["id"]: item for item in invocations}
    for operation in plan["operations"]:
        item = by_id[operation["id"]]
        cadence = item["cadence"]
        is_native = operation["native"]
        has_native = has_native or is_native
        if is_shipping and cadence in ("OnDemand", "RunOnce"):
            fail("Unsupported", f"{item['id']} runs only from the Editor's Run command. Choose a cadence the player "
                 "drives, or set the attachment to Development.")
        first_write, first_read = len(records["writes"]), len(records["reads"])
        writes = _write_slots(item, interface, slots, claimed)
        records["writes"] += writes
        read_count, first_field, field_count = _reads(item, interface, records)
        output_channels = list(operation["channels"]["outputs"])
        for slot, _, _ in writes:
            output_channels.append(len(channels))
            channels.append((slot, 0))
        ranges = []
        for group in (operation["channels"]["inputs"], operation["channels"]["previous"], output_channels):
            ranges += [len(references), len(group)]
            references += group
        first_slot = len(slot_references)
        slot_references += operation["inputs"] + operation["previous"] + operation["outputs"] + [row[0] for row in writes]
        program = (0, 0)
        if not is_native:
            check_luau(item, operation, plan, len(writes))
            code = _compile(root, item, compile_source, sources)
            program = (len(programs), len(code))
            programs += code
        interval = cadence["every"] if type(cadence) is dict else 1
        kind = CADENCES.index("Phase" if operation["trigger"] != "Completion" else
                              "EveryRender" if type(cadence) is dict else cadence)
        records["operations"].append((
            TRIGGERS.index(operation["trigger"]), *ranges, first_slot, len(operation["inputs"]),
            len(operation["previous"]), len(operation["outputs"]) + len(writes), PROVIDERS.index(
                "Native" if is_native else "Luau"), int(scripts.is_development(item)), kind, interval, *program,
            first_write, len(writes), first_read, read_count, first_field, field_count,
            *strings.add(item["id"]), *strings.add("" if is_shipping else item["source"])))
    if not channels:
        # The schedule needs one channel. This one belongs to no source and never changes.
        channels.append((NO_INDEX, 0))
    if len(slots) > variables.MAX_VARIABLES or len(channels) > variables.MAX_CHANNELS:
        fail("Capacity", f"This choice uses {len(slots)} values and {len(channels)} channels, counting each written graph "
             f"input. Keep at most {variables.MAX_VARIABLES} values and {variables.MAX_CHANNELS} channels, or split the "
             "scripts between configurations.")
    if len(references) > variables.MAX_REFERENCES or sum(slot["bytes"] for slot in slots) > variables.MAX_CATALOG_BYTES:
        fail("Capacity", "This choice exceeds the player's value or reference budget. Remove unused variables.")
    dependents = plan["dependents"] + [[] for _ in range(len(channels) - len(plan["dependents"]))]
    data = _encode(slots, channels, references, dependents, slot_references, records, strings, programs,
                   identity=(bytes.fromhex(plan["digest"]), bytes.fromhex(plan["digest"]) if has_native
                             else bytes(DIGEST_BYTES), bytes.fromhex(artifact), bytes.fromhex(profile)
                             if programs else bytes(DIGEST_BYTES)), is_shipping=is_shipping)
    if len(data) > MAX_BYTES:
        fail("Capacity", "The cooked render logic exceeds 16 MiB. Reduce the script sources.")
    sources.update({item["source"]: build.digest(build.read(root / item["source"], variables.MAX_SOURCE_BYTES))
                    for item in invocations if item["source"].endswith(".cpp")})
    return data, {"plan": plan["digest"], "registry": plan["digest"] if has_native else None,
                  "operations": len(plan["operations"]), "sources": sources}


def _encode(slots, channels, references, dependents, slot_references, records, strings, programs, *, identity,
            is_shipping):
    nodes, bounds, slot_rows = [], b"", b""
    for slot in slots:
        carry, is_reset = slot["carry"] or (NO_INDEX, False)
        name = strings.add("" if is_shipping else slot["id"])
        slot_rows += struct.pack("<Q12I", int(slot["contract"], 16), slot["offset"], slot["bytes"], len(nodes),
                                 len(slot["nodes"]), int(slot["has_default"]), int(bool(slot["bounds"])), len(bounds),
                                 SCOPES.index(slot["scope"]), carry, int(is_reset), *name)
        nodes += slot["nodes"]
        bounds += bytes.fromhex(slot["bounds"])
    defaults = b"".join(bytes.fromhex(slot["default"]) for slot in slots)
    starts = [0]
    for readers in dependents:
        starts.append(starts[-1] + len(readers))

    def words(rows):
        return b"".join(struct.pack(f"<{len(row)}I", *row) for row in rows)

    readers = [reader for row in dependents for reader in row]
    counts = (len(slots), len(nodes), len(defaults), len(bounds), len(channels), len(references), len(readers),
              len(slot_references), len(records["operations"]), len(records["writes"]), len(records["reads"]),
              len(records["fields"]), len(strings.data), len(programs))
    return b"".join((MAGIC, struct.pack("<2I", VERSION, int(is_shipping)), *identity, struct.pack("<14I", *counts),
                     slot_rows, words(nodes), words(channels), words([references]), words([starts]), words([readers]),
                     words([slot_references]), words(records["operations"]), words(records["writes"]),
                     words(records["reads"]), words(records["fields"]), defaults, bounds, bytes(strings.data),
                     bytes(programs)))


HEADER = struct.Struct("<8s2I32s32s32s32s14I")


def read_header(data):
    """Identity of a payload for table verification. The player validates the complete contents."""
    if len(data) < HEADER.size:
        fail("Package", "The render logic is truncated. Cook the package again.")
    magic, version, flavor, plan, registry, artifact, profile, *counts = HEADER.unpack_from(data)
    if magic != MAGIC or version != VERSION or flavor >= len(FLAVORS):
        fail("Package", "The render logic has another format or version. Cook the package again.")
    empty = bytes(DIGEST_BYTES)
    return {"flavor": FLAVORS[flavor], "plan": plan.hex(), "registry": None if registry == empty else registry.hex(),
            "artifact": artifact.hex(), "profile": None if profile == empty else profile.hex(),
            "operations": counts[8]}


def source_digest(root, path):
    """Current digest of a cooked source or of the sidecar. The cook compares it again before publication."""
    return build.digest(build.read(root / path, MAX_WORLD_BYTES))
