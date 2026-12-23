"""Emit a self-contained native view of a checked RV1 selection. No authored text becomes C++."""
from __future__ import annotations

import json

from . import render_variables as variables


def _literal(kind, value):
    if kind == "Boolean":
        return "true" if value else "false"
    if kind in ("Float32", "Float64"):
        return value.hex() + ("F" if kind == "Float32" else "")
    if kind == "Int64" and value == variables.INTEGERS[kind][0]:
        return "(-9223372036854775807LL - 1)"
    return str(value) + ("ULL" if kind == "UInt64" else "LL" if kind == "Int64" else "")


def _initial(kind, value):
    if type(kind) is str:
        return _literal(kind, value)
    if "record" in kind:
        items = [_initial(m["type"], value[m["id"]]) for m in kind["record"]]
        return "{" + ", ".join(items) + "}"
    items = ", ".join(_initial(kind.get("array", kind.get("vector")), v) for v in value)
    data = "{{" + items + "}}"
    return "{" + str(len(value)) + ", " + data + "}" if "array" in kind else data


def _shape(kind, definitions, known):
    """Share native representations across declarations, including explicit carry pairs."""
    token = json.dumps(kind, sort_keys=True)
    if token in known:
        return known[token]
    if type(kind) is str:
        native = "bool" if kind == "Boolean" else "foundation::" + kind.lower()
        body = ("return foundation::math::IsFinite(value);" if kind.startswith("Float")
                else "static_cast<void>(value); return true;")
    elif "record" in kind:
        members = [_shape(member["type"], definitions, known) for member in kind["record"]]
        native = f"Record{len(known)}"
        definitions.append(f"struct {native} final {{")
        definitions.extend(f"    {member} Field{i}{{}};" for i, (member, _) in enumerate(members))
        definitions.append("};")
        body = "return " + " && ".join(f"{check}(value.Field{i}) == true"
                                       for i, (_, check) in enumerate(members)) + ";"
    else:
        element, check = _shape(kind.get("array", kind.get("vector")), definitions, known)
        length = f"COUNT_{len(known)}"
        definitions.append(f"inline constexpr foundation::usize {length} = {kind.get('capacity', kind.get('length'))};")
        if "array" in kind:
            native = f"Sequence<{element}, {length}>"
            prefix = f"if (value.Count > {length}) {{ return false; }} "
            items, count = "value.Elements", "value.Count"
        else:
            native = f"foundation::StaticArray<{element}, {length}>"
            prefix, items, count = "", "value", length
        body = (prefix + f"for (foundation::usize i = 0; i < {count}; ++i) "
                f"{{ if ({check}({items}[i]) == false) {{ return false; }} }} return true;")
    validate = f"CheckShape{len(known)}"
    definitions.append(f"inline bool {validate}(const {native}& value) noexcept {{ {body} }}")
    known[token] = native, validate
    return native, validate


def generate(scripts):
    """Only accepts the result of render_graph_scripts.resolve, never an unverified manifest."""
    plan = scripts.get("variables")
    if plan is None:
        variables.reject("bindings", "no active variable grants", "Select a target and configuration with bound variables.")
    slots = plan["slots"]
    indices = {row["id"]: row["slot"] for row in slots}
    masks = [{"Read": 0, "Write": 0} for _ in slots]
    for index, item in enumerate(scripts["invocations"]):
        for binding in item.get("bindings", []):
            # A prior-version read uses the ordinary read grant on the retained copy.
            masks[binding["slot"]]["Write" if binding["access"] == "Write" else "Read"] |= 1 << index
    lines = ["#pragma once", "#include <ludus/runtime/render_variables/schedule.hpp>",
             "#include <ludus/runtime/render_variables/storage.hpp>",
             "#include <ludus/foundation/math/scalar.hpp>", "namespace ludus::runtime::variables::generated {",
             f'inline constexpr const char* DIGEST = "{plan["digest"]}";',
             f'inline constexpr foundation::usize INSTANCE_LIMIT = {plan["max_instances"]};']
    lines.extend(f"struct Slot{i};" for i in range(len(slots)))
    known = {}
    for index, slot in enumerate(slots):
        kind = slot["type"]
        native, validate = _shape(kind, lines, known)
        initial = "{}" if slot["default"] is None else _initial(kind, slot["default"])
        checks = f"{validate}(value) == true"
        if "bounds" in slot:
            low, high = slot["bounds"]
            checks += f" && value >= {_literal(kind, low)} && value <= {_literal(kind, high)}"
        carry = slot.get("carry")
        source = "void" if carry is None else f'Slot{indices[carry["from"]]}'
        lines.extend([
            f"struct Slot{index} final {{",
            f"    using Value = {native};",
            f"    using CarrySource = {source};",
            f'    static constexpr Scope LIFETIME = Scope::{slot["scope"]};',
            "    static constexpr foundation::usize CAPACITY = INSTANCE_LIMIT;",
            f'    static constexpr foundation::uint64 READERS = {masks[index]["Read"]}ULL;',
            f'    static constexpr foundation::uint64 WRITERS = {masks[index]["Write"]}ULL;',
            f'    static constexpr bool HAS_DEFAULT = {str(slot["default"] is not None).lower()};',
            f'    static constexpr bool RESET_MISSING = {str(slot.get("carry", {}).get("missing") == "Reset").lower()};',
            f"    static Value MakeDefault() noexcept {{ return {initial}; }}",
            f"    static bool IsValid(const Value& value) noexcept {{ return {checks}; }}",
            "};",
        ])
    lines.append("struct Storage final {")
    lines.extend(f"    Column<Slot{i}> Values{i};" for i in range(len(slots)))
    lines.append("};")
    lines.extend(_schedule(plan))
    lines.extend(["}", ""])
    return "\n".join(lines)


def _table(name, kind, values):
    """A zero-length plan table keeps one unused element; MakePlan passes the real count."""
    items = ", ".join(values) if values else "0"
    return (f"inline constexpr foundation::StaticArray<{kind}, {max(1, len(values))}> {name}{{{{{items}}}}};",
            f"inline constexpr foundation::usize {name}_COUNT = {len(values)};")


def _schedule(plan):
    """RV2 tables for Schedule::Activate. Channel keys stay in the JSON plan, never in C++."""
    operations = []
    references = []
    for entry in plan["schedule"]:
        ranges = []
        for group in ("inputs", "previous", "outputs"):
            ranges += [str(len(references)), str(len(entry[group]))]
            references += [str(channel) for channel in entry[group]]
        operations.append("Operation{Trigger::" + entry["trigger"] + ", " + ", ".join(ranges) + "}")
    starts = [0]
    for readers in plan["dependents"]:
        starts.append(starts[-1] + len(readers))
    lines = [f"inline constexpr foundation::uint32 CHANNEL_COUNT = {len(plan['channels'])};"]
    for name, kind, values in (
            ("OPERATIONS", "Operation", operations), ("REFERENCES", "foundation::uint32", references),
            ("DEPENDENT_START", "foundation::uint32", [str(start) for start in starts]),
            ("DEPENDENTS", "foundation::uint32", [str(p) for readers in plan["dependents"] for p in readers]),
            ("ATTACHMENTS", "foundation::usize", [str(entry["invocation"]) for entry in plan["schedule"]])):
        lines.extend(_table(name, kind, values))
    lines.append("inline Plan MakePlan() noexcept { return Plan{{OPERATIONS.GetData(), OPERATIONS_COUNT}, "
                 "{REFERENCES.GetData(), REFERENCES_COUNT}, {DEPENDENT_START.GetData(), DEPENDENT_START_COUNT}, "
                 "{DEPENDENTS.GetData(), DEPENDENTS_COUNT}, CHANNEL_COUNT}; }")
    return lines
