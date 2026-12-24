"""RV4. Generate typed C++ views, the static registry and the preview manifest of project render callbacks.

Generation reads the checked declarations of one selected target. It never compiles or runs project
code. The CMake helper, the installed CLI and the Editor's Build & Apply share this file."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import sys

from . import render_graph_bindings as bindings, render_graph_build as build
from . import render_graph_scripts as scripts, render_variable_header as header
from . import render_variables as variables
from .errors import ToolingError

# Hashed into the digest, so a worker from another generator or layout is rejected at the handshake.
FORMAT = 1
NO_SLOT = 2**32 - 1
KINDS = ("Boolean", "Int8", "Int16", "Int32", "Int64", "UInt8", "UInt16", "UInt32", "UInt64", "Float32", "Float64",
         "Vector", "Array", "Record")
PACKING = {"Boolean": "<?", "Int8": "<b", "Int16": "<h", "Int32": "<i", "Int64": "<q", "UInt8": "<B", "UInt16": "<H",
           "UInt32": "<I", "UInt64": "<Q", "Float32": "<f", "Float64": "<d"}
VIEW_DIRECTORY = "include/ludus_render"
KEYWORDS = frozenset("""alignas alignof and and_eq asm auto bitand bitor bool break case catch char char8_t char16_t
    char32_t class co_await co_return co_yield compl concept const const_cast consteval constexpr constinit continue
    decltype default delete do double dynamic_cast else enum explicit export extern false final float for friend goto if
    inline int long mutable namespace new noexcept not not_eq nullptr operator or or_eq override private protected public
    register reinterpret_cast requires return short signed sizeof static static_assert static_cast struct switch template
    this thread_local throw true try typedef typeid typename union unsigned using virtual void volatile wchar_t while xor
    xor_eq""".split())
# Names the generated headers declare beside author IDs.
RESERVED = KEYWORDS | {"Status", "Event", "Trace", "Outcome", "Succeed", "Fail", "Evaluate", "Inputs", "Outputs",
                       "Visit", "GetRegistry", "GetPlan", "shapes", "types", "ludus", "ludus_render", "std"}


def reject(field, cause, repair):
    variables.reject(field, cause, repair)


def _name(value):
    """Map a stable ID to one C++ identifier. Callers check collisions."""
    name = re.sub("[-_]+", "_", value)
    return name + "_" if name in RESERVED or re.fullmatch(r"Record\d+", name) else name


def _names(values, field):
    names = {}
    for value in values:
        name = _name(value)
        if name in names.values():
            other = next(key for key, used in names.items() if used == name)
            reject(field, f"{other} and {value} share the C++ name {name}", "Rename one ID.")
        names[value] = name
    return names


def _text(value):
    """A C++ string literal. Authored bytes outside plain ASCII become octal escapes."""
    encoded = "".join(chr(byte) if 32 <= byte < 127 and byte not in b'"\\?' else f"\\{byte:03o}"
                      for byte in value.encode("utf-8"))
    return f'"{encoded}"'


def pack(kind, value):
    """The packed bytes of ValueWriter in value_codec.hpp."""
    if type(kind) is str:
        return struct.pack(PACKING[kind], value)
    if "record" in kind:
        return b"".join(pack(member["type"], value[member["id"]]) for member in kind["record"])
    if "vector" in kind:
        return b"".join(pack(kind["vector"], item) for item in value)
    unused = bytes(variables._layout(kind["array"], "type")) * (kind["capacity"] - len(value))
    return struct.pack("<I", len(value)) + b"".join(pack(kind["array"], item) for item in value) + unused


def _nodes(kind):
    if type(kind) is str:
        return [[KINDS.index(kind), 0]]
    if "record" in kind:
        return [[KINDS.index("Record"), len(kind["record"])]] + [
            node for member in kind["record"] for node in _nodes(member["type"])]
    if "vector" in kind:
        return [[KINDS.index("Vector"), kind["length"]]] + _nodes(kind["vector"])
    return [[KINDS.index("Array"), kind["capacity"]]] + _nodes(kind["array"])


def contract(row):
    """A produced value survives a reload only while its ID, type, unit and scope are unchanged."""
    encoded = json.dumps([row["id"], row["type"], row["unit"], row["scope"]], sort_keys=True).encode()
    return hashlib.sha256(encoded).hexdigest()[:16]


def _lines(root, path):
    """Line of each annotated ID in one code-first source."""
    found = {}
    for number, line in enumerate(build.read(root / path, variables.MAX_SOURCE_BYTES).splitlines(), 1):
        line = line.lstrip()
        if line.startswith(variables.MARKER):
            row = build.document(line[len(variables.MARKER):], f"{path}:{number}")
            if type(row) is dict and type(row.get("id")) is str:
                found[row["id"]] = number
    return found


def declaration_lines(root, slots):
    """Line per variable ID, zero for declarations the Editor owns."""
    owners = {path: _lines(root, path) for path in sorted({row["owner"] for row in slots} - {"Project"})}
    return {row["id"]: owners.get(row["owner"], {}).get(row["id"], 0) for row in slots}


def implementation_line(root, path):
    """Line of the callback's Evaluate definition, or one."""
    for number, line in enumerate(build.read(root / path, variables.MAX_SOURCE_BYTES).splitlines(), 1):
        if re.search(rb"\bEvaluate\s*\(", line):
            return number
    return 1


def compile_plan(root, choice, *, requires_native=True):
    """Numeric tables shared by the native plan, the Editor manifest and the player's cooked logic."""
    plan = choice["scripts"].get("variables")
    if plan is None:
        reject("bindings", "no active callback", "Create a callback for this target or select another target.")
    invocations = choice["scripts"]["invocations"]
    lines = declaration_lines(root, plan["slots"])
    slots = []
    offset = 0
    for row in plan["slots"]:
        size = row["bytes"]
        default = bytes(size) if row["default"] is None else pack(row["type"], row["default"])
        slots.append({
            "id": row["id"], "name": row["name"], "namespace": row["namespace"], "scope": row["scope"],
            "unit": row["unit"], "type": row["type"], "owner": row["owner"], "line": lines[row["id"]],
            "contract": contract(row), "offset": offset, "bytes": size, "nodes": _nodes(row["type"]),
            "has_default": row["default"] is not None, "default": default.hex(),
            "bounds": b"".join(pack(row["type"], value) for value in row["bounds"]).hex() if "bounds" in row else ""})
        offset += size
    number = {slot["id"]: index for index, slot in enumerate(slots)}
    channels = [number[key.removeprefix("variable:")] if key.startswith("variable:") else NO_SLOT
                for key in plan["channels"]]
    operations = []
    for entry in plan["schedule"]:
        item = invocations[entry["invocation"]]
        groups = {"Read": [], "Previous": [], "Write": []}
        for request in item.get("bindings", []):
            groups[request["access"]].append(request["slot"])
        is_native = item["source"].endswith(".cpp")
        operations.append({
            "id": item["id"], "source": item["source"], "native": is_native,
            "line": implementation_line(root, item["source"]) if is_native else 1,
            "trigger": entry["trigger"], "cadence": item["cadence"],
            "inputs": sorted(groups["Read"]), "previous": sorted(groups["Previous"]),
            # Channel keys sort like slot IDs, so this is also the schedule's output order.
            "outputs": sorted(groups["Write"]),
            "channels": {key: entry[key] for key in ("inputs", "previous", "outputs")}})
        if [channels[channel] for channel in entry["outputs"]] != operations[-1]["outputs"]:
            reject(item["id"], "inconsistent output order", "Report this generator defect.")
    if requires_native and not any(operation["native"] for operation in operations):
        reject("attachments", "no C++ callback for this target", "Choose New C++ callback or select another target.")
    tables = {"slots": [{key: slot[key] for key in ("contract", "offset", "bytes", "nodes", "has_default", "default",
                                                    "bounds")} for slot in slots],
              "operations": operations, "channel_slots": channels, "dependents": plan["dependents"]}
    stable = [FORMAT, plan["digest"], tables["slots"], channels, plan["dependents"],
              [{key: operation[key] for key in ("id", "native", "trigger", "inputs", "previous", "outputs", "channels")}
               for operation in operations]]
    digest = hashlib.sha256(json.dumps(stable, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
    return {"schema": 1, "format": FORMAT, "digest": digest, "target": choice["target"], "graph": choice["graph"],
            "configuration": choice["configuration"], "slots": slots, "operations": operations,
            "channels": plan["channels"], "channel_slots": channels, "dependents": plan["dependents"]}


def _shape(kind, known, definitions):
    """Native type of one declaration. Equal shapes share one record, so matching values assign directly."""
    if type(kind) is str:
        return "bool" if kind == "Boolean" else "ludus::foundation::" + kind.lower()
    token = json.dumps(kind, sort_keys=True)
    if token in known:
        return known[token]
    if "vector" in kind:
        native = f"ludus::foundation::StaticArray<{_shape(kind['vector'], known, definitions)}, {kind['length']}>"
    elif "array" in kind:
        native = f"ludus::runtime::variables::Sequence<{_shape(kind['array'], known, definitions)}, {kind['capacity']}>"
    else:
        members = [(member["id"], _shape(member["type"], known, definitions)) for member in kind["record"]]
        names = _names([member for member, _ in members], "type.record")
        name = f"Record{sum(1 for value in known.values() if value.startswith('ludus_render::shapes::'))}"
        native = "ludus_render::shapes::" + name
        definitions += ["/// Shared record shape.", f"struct {name} final", "{"]
        for member, shape in members:
            definitions += [f"    /// Member {member}.", f"    {shape} {names[member]}{{}};"]
        definitions += ["", *_visitor([names[member] for member, _ in members]), "};", ""]
    known[token] = native
    return native


def _visitor(members):
    condition = " &&\n               ".join(f"inoutCodec.Transfer(inoutSelf.{member}) == true" for member in members)
    return ["    /// Transfer the members in packed order.", "    template <typename Self, typename Codec>",
            "    [[nodiscard]] static bool Visit([[maybe_unused]] Self& inoutSelf, [[maybe_unused]] Codec& inoutCodec)"
            " noexcept", "    {", f"        return {condition or 'true'};", "    }"]


def _describe(slot):
    """One comment sentence. The final period keeps a label from continuing the line."""
    owner = (f"Declared in {slot['owner']}:{slot['line']}" if slot["owner"] != "Project"
             else "Declared in the Editor's Logic window")
    unit = f" in {slot['unit']}" if slot["unit"] else ""
    return f"{slot['name']}{unit}, {slot['scope']} scope. {owner}."


class _Source:
    """Generated text plus the line of every reference that leads back to an editable declaration."""

    def __init__(self, path):
        self.path = path
        self.lines = []
        self.references = []

    def add(self, *lines):
        self.lines += lines

    def refer(self, kind, name):
        self.references.append({"file": self.path, "line": len(self.lines) + 1, "kind": kind, "id": name})

    def text(self):
        return "\n".join(self.lines) + "\n"


BANNER = "// Generated by Ludus. Edit the declaration or the callback source named below, then choose Build & Apply."


def _types(plan):
    source = _Source(VIEW_DIRECTORY + "/types.hpp")
    source.add(BANNER, "#pragma once", "", "#include <ludus/foundation/base/core.h>", "",
               "#include <ludus/foundation/containers/static_array.hpp>", "",
               "#include <ludus/runtime/render_callbacks/callback.hpp>",
               "#include <ludus/runtime/render_variables/storage.hpp>", "")
    known = {}
    definitions = []
    native = {slot["id"]: _shape(slot["type"], known, definitions) for slot in plan["slots"]}
    if definitions:
        source.add("namespace ludus_render::shapes", "{", *definitions[:-1], "} // namespace ludus_render::shapes", "")
    names = _names([slot["id"] for slot in plan["slots"]], "variables")
    source.add("namespace ludus_render", "{", "using ludus::runtime::render_callbacks::Event;",
               "using ludus::runtime::render_callbacks::Fail;", "using ludus::runtime::render_callbacks::Outcome;",
               "using ludus::runtime::render_callbacks::Status;", "using ludus::runtime::render_callbacks::Succeed;",
               "using ludus::runtime::render_callbacks::Trace;", "", "namespace types", "{")
    for slot in plan["slots"]:
        source.add(f"/// {_describe(slot)}")
        source.refer("variable", slot["id"])
        source.add(f"using {names[slot['id']]} = {native[slot['id']]};")
    source.add("} // namespace types", "} // namespace ludus_render")
    return source, names


def _view(plan, operation, types, namespace):
    slots = plan["slots"]
    source = _Source(f"{VIEW_DIRECTORY}/{namespace}.hpp")
    source.add(BANNER, "#pragma once", "", "#include <ludus_render/types.hpp>", "",
               f"namespace ludus_render::{namespace}", "{")
    inputs = [(slots[i], types[slots[i]["id"]], "") for i in operation["inputs"]]
    inputs += [(slots[i], "previous_" + types[slots[i]["id"]], "Previous version. ") for i in operation["previous"]]
    claimed = [name for _, name, _ in inputs]
    for name in claimed:
        if claimed.count(name) > 1:
            reject(operation["id"], f"two inputs share the C++ name {name}", "Rename one variable ID.")
    outputs = [(slots[i], types[slots[i]["id"]], "") for i in operation["outputs"]]
    for struct_name, summary, members in (("Inputs", "Read-only values of one evaluation.", inputs),
                                          ("Outputs", "Values published together when Evaluate returns Ready.", outputs)):
        source.add(f"/// {summary}", f"struct {struct_name} final", "{")
        for slot, name, prefix in members:
            source.add(f"    /// {prefix}{_describe(slot)}")
            source.refer("variable", slot["id"])
            initial = "{}"
            if struct_name == "Outputs" and slot["has_default"] and type(slot["type"]) is str:
                initial = "{" + header._literal(slot["type"], struct.unpack(PACKING[slot["type"]],
                                                                            bytes.fromhex(slot["default"]))[0]) + "}"
            source.add(f"    ludus_render::types::{types[slot['id']]} {name}{initial};")
        if members:
            source.add("")
        source.add(*_visitor([name for _, name, _ in members]), "};", "")
    source.add(f"/// Implemented in {operation['source']}. Runs {operation['trigger']}.")
    source.refer("operation", operation["id"])
    source.add("[[nodiscard]] Status Evaluate(const Inputs& inputs,", "                              Outputs& outOutputs,",
               "                              const Event& event,", "                              Trace& inoutTrace) noexcept;",
               f"}} // namespace ludus_render::{namespace}")
    return source, outputs


def _adapter(index, operation, namespace, outputs):
    file = _text(operation["source"])
    fail = f'Fail(Outcome::Failed, {{}}, {file}, {operation["line"]})'
    lines = [f"Status Evaluate{index}(const Event& event,", "                 BorrowedView<const uint8> inputs,",
             "                 BorrowedView<uint8> outOutputs,", "                 Trace& inoutTrace) noexcept", "{",
             f"    {namespace}::Inputs values;", "    ValueReader reader(inputs);",
             "    if (values.Visit(values, reader) == false || reader.IsComplete() == false)", "    {",
             "        return " + fail.format('"The input layout changed. Choose Build & Apply again."') + ";", "    }",
             f"    {namespace}::Outputs results;",
             f"    const Status status = {namespace}::Evaluate(values, results, event, inoutTrace);",
             "    if (status.Code != Outcome::Ready)", "    {", "        return status;", "    }",
             "    ValueWriter writer(outOutputs);"]
    for slot, name, _ in outputs:
        lines += [f"    if (writer.Transfer(results.{name}) == false)", "    {", "        return " + fail.format(
            f'"Output {slot["id"]} is not finite or exceeds its capacity."') + ";", "    }"]
        if slot["bounds"]:
            data = bytes.fromhex(slot["bounds"])
            low, high = (header._literal(slot["type"], struct.unpack(PACKING[slot["type"]], half)[0])
                         for half in (data[:len(data) // 2], data[len(data) // 2:]))
            lines += [f"    if (results.{name} < {low} || results.{name} > {high})", "    {", "        return "
                      + fail.format(f'"Output {slot["id"]} is outside its declared bounds."') + ";", "    }"]
    return lines + ["    return status;", "}", ""]


def _table(name, kind, values):
    items = ", ".join(values) if values else kind + "{}"
    return (f"constexpr {kind} {name}[] = {{{items}}};", f"constexpr usize {name}_COUNT = {len(values)};")


def _registry(plan, names, outputs):
    source = _Source("registry.cpp")
    source.add(BANNER, "#include <ludus_render/callbacks.hpp>", "",
               *(f"#include <ludus_render/{names[operation['id']]}.hpp>" for operation in plan["operations"]
                 if operation["native"]), "",
               "#include <ludus/runtime/render_callbacks/value_codec.hpp>", "", "namespace ludus_render", "{", "namespace",
               "{", "using namespace ludus::runtime::render_callbacks;", "using ludus::runtime::variables::Operation;",
               "using ludus::runtime::variables::Trigger;", "")
    entries = []
    for index, operation in enumerate(plan["operations"]):
        sizes = [sum(plan["slots"][slot]["bytes"] for slot in group) for group in (
            operation["inputs"] + operation["previous"], operation["outputs"])]
        function = "nullptr"
        if operation["native"]:
            source.add(*_adapter(index, operation, names[operation["id"]], outputs[operation["id"]]))
            function = f"&Evaluate{index}"
        entries.append(f"RegistryEntry{{{sizes[0]}, {sizes[1]}, {function}}}")
    slot_rows, nodes, bounds = [], [], b""
    for slot in plan["slots"]:
        slot_rows.append("SlotPlan{" + ", ".join((
            f"0x{slot['contract']}ULL", str(slot["offset"]), str(slot["bytes"]), str(len(nodes)), str(len(slot["nodes"])),
            str(slot["has_default"]).lower(), str(bool(slot["bounds"])).lower(), str(len(bounds)))) + "}")
        nodes += slot["nodes"]
        bounds += bytes.fromhex(slot["bounds"])
    references, schedule, operations, slot_references = [], [], [], []
    for operation in plan["operations"]:
        ranges = []
        for key in ("inputs", "previous", "outputs"):
            ranges += [str(len(references)), str(len(operation["channels"][key]))]
            references += map(str, operation["channels"][key])
        schedule.append(f"Operation{{Trigger::{operation['trigger']}, {', '.join(ranges)}}}")
        operations.append(f"OperationPlan{{{len(slot_references)}, {len(operation['inputs'])}, "
                          f"{len(operation['previous'])}, {len(operation['outputs'])}}}")
        slot_references += map(str, operation["inputs"] + operation["previous"] + operation["outputs"])
    starts = [0]
    for readers in plan["dependents"]:
        starts.append(starts[-1] + len(readers))
    defaults = b"".join(bytes.fromhex(slot["default"]) for slot in plan["slots"])
    for name, kind, values in (
            ("ENTRIES", "RegistryEntry", entries), ("SCHEDULE", "Operation", schedule),
            ("REFERENCES", "uint32", references), ("DEPENDENT_START", "uint32", [str(start) for start in starts]),
            ("DEPENDENTS", "uint32", [str(p) for readers in plan["dependents"] for p in readers]),
            ("SLOTS", "SlotPlan", slot_rows), ("OPERATIONS", "OperationPlan", operations),
            ("SLOT_REFERENCES", "uint32", slot_references),
            ("CHANNEL_SLOTS", "uint32", [str(slot) + "U" for slot in plan["channel_slots"]]),
            ("NODES", "LayoutNode", [f"LayoutNode{{LayoutKind::{KINDS[kind]}, {count}}}" for kind, count in nodes]),
            ("DEFAULTS", "uint8", [str(byte) for byte in defaults]), ("BOUNDS", "uint8", [str(byte) for byte in bounds])):
        source.add(*_table(name, kind, values))
    source.add("} // namespace", "", "const Registry& GetRegistry() noexcept", "{",
               f'    static constexpr Registry REGISTRY{{"{plan["digest"]}", {{ENTRIES, ENTRIES_COUNT}}}};',
               "    return REGISTRY;", "}", "", "SessionPlan GetPlan() noexcept", "{", "    return {",
               "        .Schedule = {{SCHEDULE, SCHEDULE_COUNT}, {REFERENCES, REFERENCES_COUNT},",
               "                     {DEPENDENT_START, DEPENDENT_START_COUNT}, {DEPENDENTS, DEPENDENTS_COUNT},"
               " CHANNEL_SLOTS_COUNT},",
               *(f"        .{member} = {{{table}, {table}_COUNT}}," for member, table in (
                   ("Slots", "SLOTS"), ("Operations", "OPERATIONS"), ("SlotReferences", "SLOT_REFERENCES"),
                   ("ChannelSlots", "CHANNEL_SLOTS"), ("Nodes", "NODES"), ("Defaults", "DEFAULTS"), ("Bounds", "BOUNDS"))),
               "    };", "}", "} // namespace ludus_render")
    return source


CALLBACKS_HEADER = f"""{BANNER}
#pragma once

#include <ludus/runtime/render_callbacks/session.hpp>

namespace ludus_render
{{
/// Every callback of the selected target, in schedule order. Static storage.
[[nodiscard]] const ludus::runtime::render_callbacks::Registry& GetRegistry() noexcept;
/// Values, layouts and dependency tables for ludus::runtime::render_callbacks::Session. Static storage.
[[nodiscard]] ludus::runtime::render_callbacks::SessionPlan GetPlan() noexcept;
}} // namespace ludus_render
"""
WORKER = f"""{BANNER}
#include <ludus_render/callbacks.hpp>

int main()
{{
    return ludus::runtime::render_callbacks::RunWorker(ludus_render::GetRegistry());
}}
"""
REPLAY = f"""{BANNER}
#include <ludus_render/callbacks.hpp>

int main()
{{
    return ludus::runtime::render_callbacks::RunStaticReplay(ludus_render::GetRegistry(), ludus_render::GetPlan());
}}
"""


def check_implementation(root, operation, namespace):
    """The linker reports a missing definition without a source line, so name it before the build."""
    source = build.read(root / operation["source"], variables.MAX_SOURCE_BYTES)
    if not (re.search(rb"\bEvaluate\b", source) and re.search(rb"\b" + namespace.encode() + rb"\b", source)):
        error = ToolingError("RenderGraphScript", f"{operation['source']}: no Evaluate definition for {operation['id']}. "
                             f"Define ludus_render::{namespace}::Evaluate as declared in <ludus_render/{namespace}.hpp>.",
                             location={"source": operation["source"], "field": operation["id"], "line": 1})
        raise error


def generate(root, choice):
    """Return the plan and every generated file by relative path."""
    plan = compile_plan(root, choice)
    types, type_names = _types(plan)
    native = [operation for operation in plan["operations"] if operation["native"]]
    names = _names([operation["id"] for operation in native] , "attachments")
    if "callbacks" in names.values():
        reject("attachments", "callbacks is a generated header name", "Rename the callback ID.")
    outputs = {}
    files = [types]
    for operation in native:
        check_implementation(root, operation, names[operation["id"]])
        source, outputs[operation["id"]] = _view(plan, operation, type_names, names[operation["id"]])
        operation["view"] = source.path
        files.append(source)
    plan["references"] = [reference for source in files for reference in source.references]
    files.append(_registry(plan, names, outputs))
    contents = {source.path: source.text() for source in files}
    contents |= {VIEW_DIRECTORY + "/callbacks.hpp": CALLBACKS_HEADER, "worker.cpp": WORKER, "replay.cpp": REPLAY}
    sources = sorted({operation["source"] for operation in native})
    quoted = "".join(f"\n    [==[{(root / path).as_posix()}]==]" for path in sources)
    contents["callbacks.cmake"] = f"set(LUDUS_RENDER_CALLBACK_SOURCES{quoted})\n"
    contents["manifest.json"] = json.dumps(plan, sort_keys=True, ensure_ascii=False, separators=(",", ":")) + "\n"
    return plan, contents


def write(directory, output, kind, target, *, graph=None, configuration=None, is_shipping=False):
    """Update changed files only, so an unchanged declaration rebuilds nothing. Returns the plan.

    is_shipping generates the registry of a shipping cook, without Development attachments.
    """
    root = bindings.project_root(directory)
    choice = scripts.resolve(root, kind, target, graph=graph, configuration=configuration, check_sources=True,
                             is_shipping=is_shipping)
    plan, contents = generate(root, choice)
    output = Path(output)
    try:
        (output / VIEW_DIRECTORY).mkdir(parents=True, exist_ok=True)
        for stale in (output / VIEW_DIRECTORY).glob("*.hpp"):
            if f"{VIEW_DIRECTORY}/{stale.name}" not in contents:
                stale.unlink()
        for name, text in contents.items():
            data = text.encode("utf-8")
            path = output / name
            if not path.is_file() or path.read_bytes() != data:
                build.atomic(path, data)
    except OSError as error:
        reject("output", f"cannot write generated files ({error})", "Check write access to the output directory.")
    return plan


def main(arguments=None):
    """CMake entry point: write the generated files and list the inputs that must reconfigure."""
    parser = argparse.ArgumentParser(description="Generate the C++ render callbacks of one project target.")
    parser.add_argument("--project", required=True)
    parser.add_argument("--output", required=True)
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("--world")
    target.add_argument("--scene")
    parser.add_argument("--graph")
    parser.add_argument("--configuration")
    parser.add_argument("--shipping", action="store_true")
    options = parser.parse_args(arguments)
    kind = "world" if options.world is not None else "scene"
    try:
        write(options.project, options.output, kind, getattr(options, kind), graph=options.graph,
              configuration=options.configuration, is_shipping=options.shipping)
    except ToolingError as error:
        print(error.message, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
