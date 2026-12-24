"""RV4. Describe and edit project render callbacks for the Editor's Logic window and the CLI.

Every edit goes through render_graph_scripts.save, so a rejected draft leaves the project unchanged.
Code-first declarations stay in their source: an edit that needs one names the line to change."""
from __future__ import annotations

import json
from pathlib import Path
import re

from . import render_callbacks as callbacks, render_graph_bindings as bindings, render_graph_build as build
from . import render_graph_scripts as scripts, render_variables as variables
from .errors import ToolingError

MAX_REQUEST_BYTES = 64 * 1024
MAX_CHOICES = 1024
CADENCES = ("InputsChanged", "RunOnce", "Activated", "HostFrame", "BeforeRender", "OnDemand", "AfterAccumulation",
            "EveryRender")
SHORTHAND = re.compile(r"(?P<scalar>[A-Za-z0-9]+?)(?:x(?P<length>[2-4]))?(?:\[(?P<capacity>\d{1,3})\])?")
EXAMPLE_INPUT = {"namespace": "Example", "scope": "Target", "unit": ""}


def _reject(field, cause, repair):
    variables.reject(field, cause, repair)


def parse_type(value, field):
    """Accept the JSON form or the Editor's short form: Float32, Float32x3, Float32[8] or Float32x3[8]."""
    if type(value) is not str:
        return value
    match = SHORTHAND.fullmatch(value.replace(" ", ""))
    if match is None or match["scalar"] not in variables.WIDTHS:
        _reject(field, f"unknown type {value[:64]!r}",
                f"Use one of {', '.join(variables.WIDTHS)}, optionally with x2 to x4 for a vector and [capacity] "
                "for a bounded collection, such as Float32x3[8].")
    kind = match["scalar"]
    if match["length"]:
        kind = {"vector": kind, "length": int(match["length"])}
    if match["capacity"]:
        kind = {"array": kind, "capacity": int(match["capacity"])}
    return kind


def format_type(kind):
    """The short form of parse_type, or None for a record."""
    if type(kind) is str:
        return kind
    if "vector" in kind:
        return f"{kind['vector']}x{kind['length']}"
    if "array" in kind and format_type(kind["array"]) is not None and "[" not in format_type(kind["array"]):
        return f"{format_type(kind['array'])}[{kind['capacity']}]"
    return None


def _load(root):
    document = scripts._read(root)
    return document | {"version": variables.VERSION, "variables": document.get("variables", []),
                       "sources": document.get("sources", [])}


def _choices(root):
    """Targets that already render through a project graph, without compiling any graph."""
    policy = bindings.load_policy(root)
    targets, is_truncated = bindings.list_targets(root)
    choices = []
    for kind, paths in targets.items():
        for path in paths:
            try:
                default = bindings.resolve_target(root, policy, kind, path)
            except ToolingError:
                continue
            # The default comes first, so the first choice is the project's own selection.
            for key in sorted(default["allowed"], key=lambda key: key != default["graph"]):
                if key == bindings.RASTER:
                    continue
                try:
                    choice = bindings.resolve_target(root, policy, kind, path, graph=key)
                except ToolingError:
                    continue
                configurations = sorted(choice["configurations"], key=lambda name: name != choice["configuration"])
                choices += [{"kind": kind, "path": path, "graph": key, "configuration": name} for name in configurations]
                if len(choices) >= MAX_CHOICES:
                    return choices[:MAX_CHOICES], True
    return choices, is_truncated


def describe(directory):
    """Current declarations with their owners, for display before any build. Never writes."""
    root = bindings.project_root(directory)
    result = {"present": (root / scripts.FILE_NAME).is_file(), "error": None, "callbacks": [], "variables": [],
              "choices": [], "truncated": False, "cadences": CADENCES, "scopes": variables.SCOPES,
              "types": sorted(variables.WIDTHS)}
    try:
        result["choices"], result["truncated"] = _choices(root)
        document = _load(root)
        rows = [("Project", row) for row in document["variables"]]
        rows += [(source["path"], row) for source in document["sources"] for row in source["variables"]]
        lines = callbacks.declaration_lines(root, [{"owner": owner, "id": row["id"]} for owner, row in rows])
        result["variables"] = [{**row, "owner": owner, "line": lines[row["id"]],
                                "short_type": format_type(row["type"])} for owner, row in rows]
        for item in document["attachments"]:
            is_native = item["source"].endswith(".cpp")
            is_available = (root / item["source"]).is_file()
            result["callbacks"].append({
                **{key: item.get(key) for key in ("id", "source", "targets", "graph", "configuration", "cadence")},
                "native": is_native, "available": is_available,
                "purpose": item.get("purpose", scripts.PURPOSES[0]),
                "line": callbacks.implementation_line(root, item["source"]) if is_native and is_available else 1,
                "bindings": [{key: request[key] for key in ("id", "access")} for request in item.get("bindings", [])]})
    except ToolingError as error:
        location = error.location or {}
        result["error"] = {"message": error.message, "source": location.get("source", scripts.FILE_NAME),
                           "field": location.get("field", ""), "line": location.get("line", 0)}
    except (KeyError, TypeError, AttributeError) as error:
        # describe reads drafts that save has not validated yet, such as a hand edit.
        result["error"] = {"message": f"{scripts.FILE_NAME}: malformed declaration ({type(error).__name__}). "
                                      "Restore the previous file or correct its fields.",
                           "source": scripts.FILE_NAME, "field": "document", "line": 0}
    return result


class _Draft:
    """One document edit with the exact list of what it changes for confirmation."""

    def __init__(self, root):
        self.root = root
        self.document = _load(root)
        self.changes = []
        self.resets = []
        self.files = {}

    def rows(self):
        owned = {row["id"]: ("Project", row) for row in self.document["variables"]}
        for source in self.document["sources"]:
            owned |= {row["id"]: (source["path"], row) for row in source["variables"]}
        return owned

    def refresh(self):
        """Read code-first declarations again before linking edits to them."""
        for index, source in enumerate(self.document["sources"]):
            source["variables"] = variables.extract(self.root, source["path"], f"sources[{index}].path")

    def callback(self, identity):
        for item in self.document["attachments"]:
            if item["id"] == identity:
                return item
        _reject("id", f"unknown callback {str(identity)[:64]!r}", "Reload the Logic window and choose a listed callback.")

    def grant(self, item, access, name):
        """Add one binding and its grant on a Project-owned declaration."""
        rows = self.rows()
        if name not in rows:
            _reject("bindings", f"unknown variable {str(name)[:64]!r}", "Declare it first or choose a listed variable.")
        owner, row = rows[name]
        field = "writer" if access == "Write" else "readers"
        is_granted = row["writer"] == item["id"] if access == "Write" else item["id"] in row["readers"]
        if not is_granted and owner != "Project":
            line = callbacks.declaration_lines(self.root, [{"owner": owner, "id": name}])[name]
            _reject(f"{name}.{field}", f"{owner}:{line} does not grant {item['id']}",
                    f"Add {item['id']} to {field} in that declaration, then try again.")
        if not is_granted and access == "Write":
            if row["writer"] is not None:
                _reject(f"{name}.writer", f"{row['writer']} already writes {name}",
                        "Keep one writer. Choose another output or remove it from that callback first.")
            row["writer"] = item["id"]
        elif not is_granted:
            row["readers"] = sorted({*row["readers"], item["id"]})
        item["bindings"].append({**{key: row.get(key, "") for key in ("id", "type", "scope", "unit")}, "access": access})

    def revoke(self, item):
        """Drop every binding and Project-owned grant of one callback."""
        for owner, row in self.rows().values():
            if owner != "Project":
                continue
            row["readers"] = [reader for reader in row["readers"] if reader != item["id"]]
            if row["writer"] == item["id"]:
                row["writer"] = None
        item["bindings"] = []

    def close(self):
        """Keep the document valid: name a default for an output without a writer and a run for a callback
        without a dependency."""
        for row in self.document["variables"]:
            if row["writer"] is None and row["default"] is None:
                row["default"] = _zero(row)
                self.changes.append(f"{row['id']} keeps no writer, so it gets the default {json.dumps(row['default'])}.")

        for item in self.document["attachments"]:
            if (item.get("cadence") == "InputsChanged" and not item.get("watch")
                    and not any(request["access"] == "Read" for request in item["bindings"])):
                item["cadence"] = "RunOnce"
                self.changes.append(f"{item['id']} reads nothing that can change, so it runs on demand.")

    def rebind(self):
        """Copy the current contract of every declaration into the bindings that name it."""
        rows = self.rows()
        for item in self.document["attachments"]:
            for request in item.get("bindings", []):
                if request["id"] not in rows:
                    continue
                row = rows[request["id"]][1]
                for key in ("type", "scope", "unit"):
                    value = row.get(key, "")
                    if request[key] != value:
                        self.changes.append(f"{item['id']} reads or writes {request['id']} with {key} "
                                            f"{_brief(value)} instead of {_brief(request[key])}.")
                        self.resets.append(request["id"])
                        request[key] = value


def _brief(value):
    return format_type(value) or json.dumps(value) if type(value) is dict else str(value) or "none"


def _zero(row):
    def zero(kind):
        if type(kind) is str:
            return False if kind == "Boolean" else 0
        if "record" in kind:
            return {member["id"]: zero(member["type"]) for member in kind["record"]}
        return [zero(kind["vector"])] * kind["length"] if "vector" in kind else []
    value = zero(row["type"])
    if "bounds" in row:
        low, high = row["bounds"]
        value = min(max(value, low), high)
    return value


def _declare(value, field):
    """Normalize one editor-authored declaration. The full check runs when the draft is saved."""
    if type(value) is not dict or not {"id", "type"} <= value.keys():
        _reject(field, "incomplete variable", "Supply an ID and a type.")
    unknown = value.keys() - {"id", "namespace", "name", "type", "unit", "scope", "default", "bounds"}
    if unknown:
        _reject(field, f"unknown fields {sorted(unknown)}", "Remove them.")
    row = {"id": value["id"], "namespace": value.get("namespace") or "Project", "name": value.get("name") or value["id"],
           "type": parse_type(value["type"], field + ".type"), "scope": value.get("scope") or "Target",
           "unit": value.get("unit") or "", "default": value.get("default"), "readers": [], "writer": None}
    if value.get("bounds") is not None:
        row["bounds"] = value["bounds"]
    variables._layout(row["type"], field + ".type")
    return row


def _body(item, rows):
    """Compiling starter code for the selected inputs and outputs."""
    names = callbacks._names([row["id"] for row in rows.values()], "variables")
    lines = []
    scalars = []
    fallback = None
    for request in item["bindings"]:
        if request["access"] != "Read":
            continue
        name = names[request["id"]]
        kind = request["type"]
        if type(kind) is str and kind != "Boolean":
            scalars.append(f"static_cast<float64>(inputs.{name})")
        elif type(kind) is dict and type(kind.get("array")) is str and kind["array"] != "Boolean":
            lines += [f"    // Active elements are the first Count entries. The capacity is {kind['capacity']}.",
                      f"    if (inputs.{name}.Count == 0)", "    {",
                      f'        return Fail(Outcome::Unresolved, "{request["id"]} is empty. Run its producer first.");',
                      "    }", f"    float64 {name}Sum = 0;", f"    for (uint32 index = 0; index < inputs.{name}.Count; ++index)",
                      "    {", f"        {name}Sum += static_cast<float64>(inputs.{name}.Elements[index]);", "    }",
                      f"    const float64 {name}Mean = {name}Sum / inputs.{name}.Count;",
                      f'    inoutTrace.Report("{request["id"]} mean", {name}Mean);', ""]
            fallback = fallback or f"{name}Mean"
    value = " + ".join(scalars) or fallback or "1.0"
    if scalars and fallback:
        value += f" + {fallback}"
    lines.append(f"    const float64 result = {value};")
    is_used = False
    for request in item["bindings"]:
        if request["access"] != "Write":
            continue
        name = names[request["id"]]
        kind = request["type"]
        element = kind.get("array") if type(kind) is dict else kind
        if type(element) is not str:
            lines += [f"    // TODO: assign outOutputs.{name}.", ""]
            continue
        native = "ludus::foundation::" + element.lower() if element != "Boolean" else "bool"
        cast = (lambda text: f"{text} > 0.0") if element == "Boolean" else (lambda text: f"static_cast<{native}>({text})")
        is_used = True
        if type(kind) is dict:
            lines += [f"    outOutputs.{name}.Count = {kind['capacity']};",
                      f"    for (uint32 index = 0; index < outOutputs.{name}.Count; ++index)", "    {",
                      f"        outOutputs.{name}.Elements[index] = {cast('result * (index + 1.0)')};", "    }"]
        else:
            lines.append(f"    outOutputs.{name} = {cast('result')};")
    if not is_used:
        lines.append('    inoutTrace.Report("result", result);')
    return lines


def _source(item, rows):
    namespace = callbacks._name(item["id"])
    body = "\n".join(_body(item, rows))
    needs = [f"using ludus::foundation::{kind};" for kind in ("float64", "uint32") if re.search(rf"(?<!::)\b{kind}\b", body)]
    return "\n".join([
        f"// Render callback {item['id']}. Build & Apply in the Logic window compiles and runs it in a worker process.",
        "// Return Fail(...) with a cause and a repair to keep the last published values.",
        f"#include <ludus_render/{namespace}.hpp>", "", f"namespace ludus_render::{namespace}", "{", *needs,
        *([""] if needs else []),
        "Status Evaluate([[maybe_unused]] const Inputs& inputs,", "                [[maybe_unused]] Outputs& outOutputs,",
        "                [[maybe_unused]] const Event& event,", "                [[maybe_unused]] Trace& inoutTrace) noexcept",
        "{", body, "    return Succeed();", "}", f"}} // namespace ludus_render::{namespace}", ""])


def _names_list(value, field):
    if type(value) is not list or len(value) > variables.MAX_VARIABLES or any(type(name) is not str for name in value):
        _reject(field, "invalid list", "List variable IDs.")
    return value


def _set_purpose(draft, item, purpose):
    """Choose the builds that run a callback. Required is the default and stays unwritten."""
    if purpose not in scripts.PURPOSES:
        _reject("purpose", "unknown purpose", f"Choose one of {scripts.PURPOSES}.")
    if purpose == item.get("purpose", scripts.PURPOSES[0]):
        return
    item.pop("purpose", None)
    if purpose != scripts.PURPOSES[0]:
        item["purpose"] = purpose
    draft.changes.append(f"Include {item['id']} in "
                         f"{'every build' if purpose == scripts.PURPOSES[0] else 'development builds only'}.")


def _attach(draft, request, identity, source, cadence, reads, previous, writes):
    if cadence not in CADENCES:
        _reject("cadence", "unknown cadence", f"Choose one of {CADENCES}.")
    choice = bindings.resolve_target(draft.root, bindings.load_policy(draft.root), request.get("kind"), request.get("path"),
                                     graph=request.get("graph"), configuration=request.get("configuration"))
    if choice["graph"] == bindings.RASTER:
        _reject("graph", "the built-in raster path has no project graph", "Create a project render graph and select it.")
    item = {"id": identity, "source": source, "targets": scripts.ALL_ELIGIBLE, "graph": choice["graph"],
            "root": choice["root"], "configuration": choice["configuration"], "ports": [], "cadence": cadence,
            "bindings": []}
    draft.document["attachments"].append(item)
    for access, names in (("Read", reads), ("Previous", previous), ("Write", writes)):
        for name in names:
            draft.grant(item, access, name)
    draft.changes.append(f"Attach {identity} ({source}).")
    return item


def _new_source(draft, path, identity):
    """Claim a new source path. An existing file is attached unchanged."""
    if type(path) is not str or not path.endswith(".cpp"):
        _reject("source", "invalid source path", "Choose a project-relative .cpp path.")
    existing = draft.root / path
    if not existing.exists():
        parts = path.split("/")
        if (any(part in ("", ".", "..") or part.endswith((" ", ".")) or part.startswith(".") for part in parts)
                or not path.isprintable() or "\\" in path or ":" in path or len(path.encode()) > bindings.MAX_PATH_BYTES):
            _reject("source", f"invalid path {path[:64]!r}", "Use a project-relative / path without dot segments.")
        parent = draft.root
        for part in parts[:-1]:
            parent /= part
            if parent.is_symlink() or (parent.exists() and not parent.is_dir()):
                _reject("source", f"{part!r} is not a project folder", "Choose a regular folder inside the project.")
        draft.files[path] = identity


def _create(draft, request):
    identity = request.get("id")
    variables._identifier(identity, "id", {item["id"].casefold() for item in draft.document["attachments"]})
    source = request.get("source") or f"render/callbacks/{callbacks._name(identity)}.cpp"
    declared = [_declare(row, f"declare[{index}]") for index, row in enumerate(_rows(request, "declare"))]
    draft.document["variables"] += declared
    writes = _names_list(request.get("writes", []), "writes") + [row["id"] for row in declared]
    reads = _names_list(request.get("reads", []), "reads")
    if request.get("example"):
        # The worked example: a producer fills a bounded collection, and this callback reduces it.
        prefix = callbacks._name(identity)
        taken = {name.casefold() for name in draft.rows()} | {item["id"].casefold() for item in draft.document["attachments"]}
        rows = {"scale": {"type": "Float32", "default": 1.0, "bounds": [0, 1000]},
                "samples": {"type": "Float32[8]"}, "average": {"type": "Float32"}}
        rows = {key: _declare({**EXAMPLE_INPUT, "id": f"{prefix}_{key}", "name": f"{identity} {key}", **value}, key)
                for key, value in rows.items()}
        producer = f"{prefix}_sampler"
        for name in (*(row["id"] for row in rows.values()), producer):
            if name.casefold() in taken:
                _reject("id", f"the example needs {name}, which exists", "Choose another callback ID.")
        draft.document["variables"] += rows.values()
        folder = source.rpartition("/")[0]
        path = f"{folder}/{producer}.cpp" if folder else f"{producer}.cpp"
        _new_source(draft, path, producer)
        _attach(draft, request, producer, path, "InputsChanged", [rows["scale"]["id"]], [], [rows["samples"]["id"]])
        reads = [*reads, rows["samples"]["id"]]
        writes = [*writes, rows["average"]["id"]]
        declared += rows.values()
    draft.changes += [f"Declare {row['id']} ({_brief(row['type'])})." for row in declared]
    _new_source(draft, source, identity)
    item = _attach(draft, request, identity, source, request.get("cadence", "InputsChanged"), reads,
                   _names_list(request.get("previous", []), "previous"), writes)
    _set_purpose(draft, item, request.get("purpose", scripts.PURPOSES[0]))


def _rows(request, key):
    value = request.get(key, [])
    if type(value) is not list or len(value) > variables.MAX_VARIABLES:
        _reject(key, "invalid list", "List variable declarations.")
    return value


def _set_callback(draft, request):
    item = draft.callback(request.get("id"))
    if item.get("ports") or "cadence" not in item:
        _reject("id", "graph ports are edited with their script", "Edit this attachment in ludus.render-scripts.json.")
    declared = [_declare(row, f"declare[{index}]") for index, row in enumerate(_rows(request, "declare"))]
    draft.document["variables"] += declared
    draft.revoke(item)
    item["cadence"] = request.get("cadence", item["cadence"])
    for access, key in (("Read", "reads"), ("Previous", "previous"), ("Write", "writes")):
        names = _names_list(request.get(key, []), key) + ([row["id"] for row in declared] if access == "Write" else [])
        for name in names:
            draft.grant(item, access, name)
    draft.changes.append(f"Change the inputs and outputs of {item['id']}.")
    if "purpose" in request:
        _set_purpose(draft, item, request["purpose"])


def _remove_callback(draft, request):
    item = draft.callback(request.get("id"))
    draft.revoke(item)
    draft.document["attachments"] = [other for other in draft.document["attachments"] if other is not item]
    for owner, row in draft.rows().values():
        if owner != "Project" and (row["writer"] == item["id"] or item["id"] in row["readers"]):
            _reject("id", f"{owner} still names {item['id']}", f"Remove it from {row['id']} in that file, then try again.")
    draft.changes.append(f"Detach {item['id']}. {item['source']} stays on disk.")


def _set_variable(draft, request):
    row = _declare(request.get("variable"), "variable")
    owned = draft.rows()
    if row["id"] in owned:
        owner, current = owned[row["id"]]
        if owner != "Project":
            _reject(row["id"], f"{owner} owns this declaration", "Edit it in that file.")
        if not request.get("replace"):
            _reject("id", f"{row['id']} exists", "Choose another ID or edit that variable.")
        if "carry" in current:
            row["carry"] = current["carry"]
        row |= {"readers": current["readers"], "writer": current["writer"]}
        if any(row[key] != current.get(key, "") for key in ("type", "scope", "unit")):
            draft.resets.append(row["id"])
        current.clear()
        current.update(row)
        draft.changes.append(f"Change {row['id']}.")
    elif request.get("replace"):
        _reject("id", f"unknown variable {row['id'][:64]!r}", "Reload the Logic window and choose a listed variable.")
    else:
        if row["default"] is None:
            row["default"] = _zero(row)
        draft.document["variables"].append(row)
        draft.changes.append(f"Declare {row['id']} ({_brief(row['type'])}).")
    draft.rebind()


def _remove_variable(draft, request):
    name = request.get("id")
    owned = draft.rows()
    if name not in owned:
        _reject("id", f"unknown variable {str(name)[:64]!r}", "Reload the Logic window and choose a listed variable.")
    if owned[name][0] != "Project":
        _reject("id", f"{owned[name][0]} owns this declaration", "Remove it in that file.")
    draft.document["variables"] = [row for row in draft.document["variables"] if row["id"] != name]
    draft.resets.append(name)
    draft.changes.append(f"Remove {name} and its value.")
    for item in draft.document["attachments"]:
        kept = [request for request in item.get("bindings", []) if request["id"] != name]
        if len(kept) != len(item.get("bindings", [])):
            item["bindings"] = kept
            draft.changes.append(f"{item['id']} loses access to {name}. Update {item['source']}.")


def _add_source(draft, request):
    path = request.get("source")
    if any(source["path"] == path for source in draft.document["sources"]):
        _reject("source", "already listed", "Choose Build & Apply to read its declarations again.")
    draft.document["sources"].append({"path": path, "variables": variables.extract(draft.root, path, "source")})
    draft.changes.append(f"Read code-first declarations from {path}.")


def _remove_source(draft, request):
    path = request.get("source")
    kept = [source for source in draft.document["sources"] if source["path"] != path]
    if len(kept) == len(draft.document["sources"]):
        _reject("source", "not listed", "Reload the Logic window.")
    draft.document["sources"] = kept
    draft.changes.append(f"Stop reading declarations from {path}.")


ACTIONS = {"create-callback": _create, "set-callback": _set_callback, "remove-callback": _remove_callback,
           "set-variable": _set_variable, "remove-variable": _remove_variable, "add-source": _add_source,
           "remove-source": _remove_source, "rebind": lambda draft, request: None}


def edit(directory, data, *, apply=False):
    """Preview one edit, or publish it with its new source files. Returns the exact changes to confirm."""
    root = bindings.project_root(directory)
    if len(data) > MAX_REQUEST_BYTES:
        _reject("request", "edit exceeds 64 KiB", "Split the edit.")
    request = build.document(data, "callback edit")
    action = ACTIONS.get(request.get("action")) if type(request) is dict else None
    if action is None:
        _reject("action", "unknown edit", f"Choose one of {sorted(ACTIONS)}.")
    draft = _Draft(root)
    try:
        draft.refresh()
        action(draft, request)
        draft.rebind()
        draft.close()
    except (KeyError, TypeError, AttributeError) as error:
        _reject("document", f"malformed declaration ({type(error).__name__})",
                "Restore the previous file or correct its fields.")
    rows = {name: row for name, (_, row) in draft.rows().items()}
    contents = {path: _source(draft.callback(identity), rows) for path, identity in draft.files.items()}
    encoded = json.dumps(draft.document).encode()
    if not apply:
        document = scripts.save(root, encoded, pending=contents)
    else:
        created = []
        try:
            for path, text in contents.items():
                _write_new(root, path, text, created)
            document = scripts.save(root, encoded, apply=True)
        except BaseException:
            _discard(created)
            raise
    return {"applied": apply, "changes": draft.changes, "resets": sorted(set(draft.resets)),
            "files": sorted(contents), "document": document}


def _write_new(root, path, text, created):
    parent = root
    try:
        for part in path.split("/")[:-1]:
            parent /= part
            if not parent.exists():
                parent.mkdir()
                created.append(parent)
        with (root / path).open("xb") as stream:
            created.append(root / path)
            stream.write(text.encode("utf-8"))
    except OSError as error:
        _reject("source", f"cannot create {path} ({error})", "Choose another path or check write access.")


def _discard(created):
    """Remove only the files and empty folders this edit created."""
    for path in reversed(created):
        try:
            path.rmdir() if path.is_dir() else path.unlink()
        except OSError:
            pass
