"""RV3. Compile the variables and events of one unsaved Editor draft into tables for the live preview.

The Editor runs these tables with the same session as a cooked player (render_logic_cook.py), so an accepted
draft and its cook evaluate the same plan. A rejected draft names one repair; the Editor keeps its last accepted
tables in use. Nothing here runs a script, compiles a shader or writes a project file.
"""
from __future__ import annotations

import hashlib
import json

from . import render_callbacks as callbacks
from . import render_graph_scripts as scripts
from . import render_logic_cook as cook
from . import render_variables as variables
from .errors import ToolingError


def problem(error, document):
    """Message, repair action and the variable or event that a rejected declaration names."""
    location = error.location or {}
    field = location.get("field", "")
    subject, kind = location.get("subject", ""), ""
    head = field.partition(".")[0]
    for name, rows in (("variable", document.get("variables", [])), ("event", document["attachments"])):
        for index, row in enumerate(rows):
            identity = row.get("id", "") if type(row) is dict else ""
            if head in (f"{'variables' if name == 'variable' else 'attachments'}[{index}]", identity) or (
                    subject and subject == identity):
                subject, kind = identity, name
                break
        if kind:
            break
    return {"message": error.message, "field": field, "action": location.get("action", ""), "subject": subject,
            "kind": kind, "related": location.get("related", "")}


def _luau(operation, slots, writes):
    """Scalar kinds a script receives, and its outputs: graph inputs first, then variables."""
    first_write = len(operation["outputs"])
    return {"inputs": [slots[index]["type"] for index in operation["inputs"] + operation["previous"]],
            "outputs": [[slots[row["slot"]]["type"], first_write + index] for index, row in enumerate(writes)]
            + [[slots[index]["type"], number] for number, index in enumerate(operation["outputs"])]}


def compile_logic(project, document, items, choice, *, grants, semantic_digest, authored, passes):
    """Tables of the selected items, or a ToolingError with a repair.

    items lists (field, attachment) pairs that already passed their own checks. grants are the linked
    endpoints by ID, authored and passes the current value and plan pass per (producer, port).
    """
    slots = variables.catalog(project, document)
    linked = scripts._link(project, choice, None, document["version"], [(field, item, None) for field, item in items],
                           slots, plan={"semantic_digest": semantic_digest,
                                        "script_endpoints": {"ports": list(grants.values())}})
    plan = callbacks.compile_plan(project, linked, requires_native=False)
    rows = {row["id"]: row for row in linked["scripts"]["variables"]["slots"]}
    values = cook.value_slots(plan, rows)
    channels, channel_slots = list(plan["channels"]), list(plan["channel_slots"])
    by_id = {item["id"]: item for _, item in items}
    operations = []
    for operation in plan["operations"]:
        item = by_id[operation["id"]]
        writes = []
        outputs = list(operation["channels"]["outputs"])
        for port in item["ports"]:
            if port["access"] != "Write":
                continue
            if port["kind"] != "Input":
                cook.fail("Unsupported", f"{item['id']}: the live preview cannot upload {port['resource']} from a "
                          "script. Write a ToneMap or Accumulate input, or remove the attachment.")
            key = port["producer"], port["port"]
            writes.append({"slot": len(values), "id": port["id"], "producer": port["producer"], "port": port["port"],
                           "pass": passes[key]})
            outputs.append(len(channels))
            channels.append("port:" + port["id"])
            channel_slots.append(len(values))
            values.append(cook.port_slot(port, authored[key], sum(slot["bytes"] for slot in values)))
        if not operation["native"]:
            cook.check_luau(item, operation, {"slots": values}, len(writes))
        operations.append({**operation, "channels": {**operation["channels"], "outputs": outputs}, "writes": writes,
                           "luau": _luau(operation, values, writes)})
    if len(values) > variables.MAX_VARIABLES or len(channels) > variables.MAX_CHANNELS:
        cook.fail("Capacity", f"This target uses {len(values)} values and {len(channels)} channels, counting each written "
                  f"graph input. Keep at most {variables.MAX_VARIABLES} values and {variables.MAX_CHANNELS} channels.")
    for slot in values:
        link = rows.get(slot["id"], {}).get("field")
        slot["carry"] = None if slot["carry"] is None else list(slot["carry"])
        if link is not None:
            slot["field"] = link
    dependents = plan["dependents"] + [[] for _ in range(len(channels) - len(plan["dependents"]))]
    stable = [plan["digest"], [slot["default"] for slot in values if slot["scope"] == "Input"], channels,
              [operation["writes"] for operation in operations]]
    return {"digest": hashlib.sha256(json.dumps(stable, sort_keys=True, separators=(",", ":")).encode()).hexdigest(),
            "plan": plan["digest"], "slots": values, "operations": operations, "channels": channels,
            "channel_slots": channel_slots, "dependents": dependents}


def describe(project, document, rows, choice, **graph):
    """The `logic` member of describe-scripts: tables, a problem, or None without an active variable binding.

    rows pairs each active attachment that has bindings with its described row.
    """
    if not rows:
        return None
    for _, item, row in rows:
        if "problem" in row:
            # The attachment's own row carries the cause and its repair.
            return {"problem": {"message": f"{item['id']}: {row['problem']['message']}", "field": "",
                                "action": row["problem"]["action"], "subject": item["id"], "kind": "event",
                                "related": ""}}
    try:
        logic = compile_logic(project, document, [(field, item) for field, item, _ in rows], choice, **graph)
    except ToolingError as error:
        return {"problem": problem(error, document)}
    described = {item["id"]: row for _, item, row in rows}
    for operation in logic["operations"]:
        operation["bytecode"] = described[operation["id"]].get("bytecode", "")
    return logic
