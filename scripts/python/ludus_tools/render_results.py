"""RV5. Project records of accepted render variables, and the one comparator the Editor and the CLI share.

A record holds typed values with units, their uncertainty and tolerance, and what produced them: the World, the
view, Graph settings, input variables, the method and the samples. It holds no device handle, script state or
machine path, so a project keeps its baselines when it moves. Comparing reads two records. It never renders,
uploads or writes.
"""
from __future__ import annotations

import datetime
import hashlib
import json
import math
from pathlib import Path
import struct
import unicodedata

from . import render_graph, render_graph_bindings as bindings, render_graph_build as build
from . import render_callbacks as callbacks
from . import render_graph_endpoints as endpoints
from . import render_graph_scripts as scripts
from . import render_graph_script_session as session
from . import render_variables as variables
from .errors import ToolingError

FORMAT = "ludus.render-result"
VERSION = 1
DIRECTORY = "render-baselines"
SUFFIX = ".json"
GRAPH_SUFFIX = ".lurender.json"
MANIFEST_SUFFIX = ".lushader.json"
CAPTURE_NAME = "render result capture"
MAX_RECORD_BYTES = 4 * 1024 * 1024
# The World document's own limit bounds the largest member of a capture.
MAX_CAPTURE_BYTES = 80 * 1024 * 1024
MAX_BASELINES = 256
MAX_NAME_LENGTH = 80
MAX_LABEL_LENGTH = 256
# A larger World keeps only its overall digest, so a comparison still rejects a change but cannot name the object.
MAX_NAMED_ENTITIES = 4096
MAX_PACKAGE_FILES = 512
MAX_REPORTED_COMPONENTS = 64
MAX_REPORTED_DIFFERENCES = 128
SHORT_DIGEST = 16
SHA256_LENGTH = 64
MATRIX_VALUES = 16
MAX_EXTENT = 65536
NAME_DIGEST = 8
# Expanded uncertainty of two standard deviations, about 95 % coverage for a normal error.
COVERAGE = 2.0
# Reopening a saved view recomputes float32 matrices; this admits their rounding and no visible camera motion.
VIEW_TOLERANCE = 1e-5
SMALLEST_NORMAL = {"Float32": 2.0 ** -126, "Float64": 2.0 ** -1022}
# JSON readers with 64-bit floats keep integers up to this magnitude.
MAX_EXACT_INTEGER = 2 ** 53
STATES = ("Unset", "Current", "Previous", "Pending", "Failed", "Blocked")
STATE_REPAIRS = {
    "Unset": "Run its event, then try again.",
    "Previous": "The inputs changed after this value was produced. Wait for the newest render or choose Run Now.",
    "Pending": "Wait for its event to finish, then try again.",
    "Failed": "Repair its event in the Variables view, then try again.",
    "Blocked": "Repair the event that supplies its input, then try again.",
}
SOURCE_KEYS = ("frame", "render", "revision", "generation", "sample", "epoch")
DEVICE_KEYS = ("available", "backend", "adapterName", "vendorId", "deviceId", "driverVersion", "driverName",
               "driverInfo", "features")
TOOL_KEYS = ("editorVersion", "qtVersion", "operatingSystem", "cpuArchitecture")
COMPARISON_VERSION = 2


def reject(field, cause, repair, *, code="RenderResult", action="", **location):
    raise ToolingError(code, f"{cause}. {repair}", location={"field": field, "repair": repair, "action": action, **location})


def _canonical(value):
    """One encoding per meaning: sorted keys, and a whole number is the same with or without its fraction."""
    def plain(item):
        if type(item) is dict:
            return {key: plain(member) for key, member in item.items()}
        if type(item) is list:
            return [plain(member) for member in item]
        return int(item) if type(item) is float and item.is_integer() else item
    return json.dumps(plain(value), sort_keys=True, separators=(",", ":"), ensure_ascii=True, allow_nan=False).encode()


def _digest(value):
    return hashlib.sha256(_canonical(value)).hexdigest()


def _keys(value, expected, field, optional=()):
    if type(value) is not dict or not set(expected) <= value.keys() <= set(expected) | set(optional):
        reject(field, "missing or unknown members", f"Provide exactly {sorted(expected)}.")


def _text(value, field, limit=MAX_LABEL_LENGTH, *, optional=True):
    if type(value) is not str or not value.isprintable() or len(value) > limit or not (value or optional):
        reject(field, "invalid text", f"Use {'up to' if optional else '1 to'} {limit} printable characters.")
    return value


def _whole(value, field, minimum=0, maximum=2 ** 64 - 1):
    if type(value) is not int or not minimum <= value <= maximum:
        reject(field, "invalid whole number", f"Use {minimum} to {maximum}.")
    return value


def _number(value, field, minimum=-math.inf):
    if type(value) not in (int, float) or not math.isfinite(value) or value < minimum:
        reject(field, "invalid number", "Use a finite number" + (f" of at least {minimum:g}." if minimum > -math.inf else "."))
    return value


def _hex(value, field, length=SHA256_LENGTH):
    if type(value) is not str or len(value) != length or value.strip("0123456789abcdef"):
        reject(field, "invalid digest", f"Use {length} lower-case hexadecimal digits.")
    return value


def _relative(value, field):
    if (type(value) is not str or not value or not value.isprintable() or "\\" in value or ":" in value
            or any(part in ("", ".", "..") for part in value.split("/"))):
        reject(field, f"invalid project path {value!r}", "Use a project-relative path with / separators.")
    return value


def _name(value, field="name"):
    _text(value, field, MAX_NAME_LENGTH, optional=False)
    if value != value.strip():
        reject(field, "the name has outer spaces", "Remove them.")
    return unicodedata.normalize("NFC", value)


def get_path(name):
    """Project-relative file of a baseline name. A name that its file name cannot show also carries a short digest."""
    folded = _name(name).casefold()
    slug = "-".join("".join(c if c.isascii() and c.isalnum() else " " for c in folded).split())
    if slug != folded.replace(" ", "-"):
        slug = "-".join(filter(None, (slug, hashlib.sha256(folded.encode()).hexdigest()[:NAME_DIGEST])))
    return f"{DIRECTORY}/{slug}{SUFFIX}"


# --- Typed values -------------------------------------------------------------------------------------------------


def _unpack(kind, data, offset=0):
    """Decode packed variable bytes (render_callbacks.pack). A nonfinite number stays, so its check can name it."""
    if type(kind) is str:
        value, = struct.unpack_from(callbacks.PACKING[kind], data, offset)
        return value, offset + variables.WIDTHS[kind]
    if "record" in kind:
        result = {}
        for member in kind["record"]:
            result[member["id"]], offset = _unpack(member["type"], data, offset)
        return result, offset
    if "vector" in kind:
        element, count, end = kind["vector"], kind["length"], None
    else:
        element = kind["array"]
        count, offset = _unpack("UInt32", data, offset)
        end = offset + kind["capacity"] * variables._layout(element, "type")
        if count > kind["capacity"]:
            reject("values", f"an array holds {count} of at most {kind['capacity']} elements", "Run its event again.")
    result = []
    for _ in range(count):
        value, offset = _unpack(element, data, offset)
        result.append(value)
    return result, offset if end is None else end


def _flatten(kind, value, path=""):
    """Yield (path, scalar type, value) in declaration order."""
    if type(kind) is str:
        yield path, kind, value
    elif "record" in kind:
        for member in kind["record"]:
            yield from _flatten(member["type"], value[member["id"]], f"{path}.{member['id']}" if path else member["id"])
    else:
        for index, item in enumerate(value):
            yield from _flatten(kind.get("vector") or kind["array"], item, f"{path}[{index}]")


def _covers(kind, value, spread):
    """One number covers every component. Another shape needs one uncertainty for each populated component."""
    if type(spread) in (int, float):
        return True
    return [path for path, _, _ in _flatten(kind, value)] == [path for path, _, _ in _flatten(kind, spread)]


def _is_finite(kind, value):
    return all(type(item) is not float or math.isfinite(item) for _, _, item in _flatten(kind, value))


def _has_only_numbers(kind):
    if type(kind) is str:
        return kind != "Boolean"
    if "record" in kind:
        return all(_has_only_numbers(member["type"]) for member in kind["record"])
    return _has_only_numbers(kind.get("vector") or kind["array"])


def _typed(kind, value, field):
    """Check a stored value against its declared type and restore exact types."""
    try:
        variables._layout(kind, field + ".type")
        return variables._value(kind, value, field + ".value")
    except ToolingError as error:
        reject(field, error.message.rstrip("."), "Restore the file from version control.")


# --- Provenance ---------------------------------------------------------------------------------------------------


def _scene(world, path, assets):
    """Digest every authored object by stable ID. Labels are left out: renaming changes no light."""
    rows, document = {}, {}
    if world:
        entities = world.get("entities", [])
        for index, entity in enumerate(entities if type(entities) is list else []):
            if type(entity) is not dict:
                continue
            key = entity.get("uuid") or entity.get("id")
            parts = {name: _digest(value)[:SHORT_DIGEST]
                     for name, value in (entity.get("components") or {}).items()}
            rest = {name: value for name, value in entity.items() if name not in ("id", "uuid", "name", "components")}
            if rest:
                parts["object"] = _digest(rest)[:SHORT_DIGEST]
            rows[key if type(key) is str else f"#{index}"] = {
                "name": str(entity.get("name", ""))[:MAX_LABEL_LENGTH], "components": parts}
        document = {name: _digest(value)[:SHORT_DIGEST] for name, value in world.items()
                    if name not in ("version", "entities")}
    stable = [{key: row["components"] for key, row in rows.items()}, document]
    return {"path": path, "sha256": _digest(stable), "assets": assets, "document": document,
            "entities": rows if len(rows) <= MAX_NAMED_ENTITIES else {}}


def _package(directory, graph, plan):
    """Method revision of the graph: compiled structure, shader sources and the manifest without its settings."""
    files, settings, programs = {}, [], ""
    manifest_name = graph.name.removesuffix(GRAPH_SUFFIX) + MANIFEST_SUFFIX
    paths = [path for path in sorted(directory.rglob("*")) if path.is_file()]
    if len(paths) > MAX_PACKAGE_FILES:
        reject("package", f"the graph package has {len(paths)} files", f"Keep at most {MAX_PACKAGE_FILES}.")
    for path in paths:
        name = path.relative_to(directory).as_posix()
        if path.name.endswith(GRAPH_SUFFIX):
            continue
        data = build.read(path)
        if path.name == manifest_name:
            manifest = build.document(data, name)
            settings = manifest.pop("settings", [])
            programs = _digest(manifest)
            continue
        files[name] = hashlib.sha256(data.replace(b"\r\n", b"\n")).hexdigest()
    return {"graph_sha256": plan["semantic_digest"], "programs_sha256": programs, "files": files}, settings


def _is_active(item, capture):
    if (item["graph"], item["root"], item["configuration"]) != tuple(
            capture[key] for key in ("graph", "root", "configuration")):
        return False
    return item["targets"] == scripts.ALL_ELIGIBLE or capture["target"] in item["targets"]


def _producers(project, document, slots, capture, wanted):
    """Events whose code decides the wanted variables or an input of the graph, and the variables they start from."""
    active = {item["id"]: (index, item) for index, item in enumerate(document["attachments"]) if _is_active(item, capture)}
    pending = [slots[name]["writer"] for name in wanted if name in slots]
    pending += [key for key, (_, item) in active.items() if any(port["access"] == "Write" for port in item["ports"])]
    rows, starts = {}, set()
    while pending:
        key = pending.pop()
        if key is None or key in rows or key not in active:
            continue
        index, item = active[key]
        text = session._source(project, item, capture["sources"], f"attachments[{index}]")
        contract = {name: item[name] for name in ("bindings", "cadence", "watch", "ports") if name in item}
        rows[key] = {"id": key, "source": item["source"], "contract_sha256": _digest(contract),
                     "source_sha256": hashlib.sha256(text.replace("\r\n", "\n").encode()).hexdigest()}
        for request in item.get("bindings", []):
            if request["access"] == "Write":
                continue
            slot = slots[request["id"]]
            if slot["writer"] is not None:
                pending.append(slot["writer"])
            elif "carry" in slot:
                pending.append(slots[slot["carry"]["from"]]["writer"])
            else:
                starts.add(slot["id"])
    return [rows[key] for key in sorted(rows)], sorted(starts)


def _comparison(project, path, scene, field):
    """Link one capture comparison record of the project by content."""
    if not path:
        return None
    try:
        file = bindings._reference(project, path, field, kind="capture record", suffix="comparison.json")
    except ToolingError:
        # comparison.json is the whole file name, which the shared suffix rule reserves for named files.
        file = project / _relative(path, field)
        if file.name != "comparison.json" or file.is_symlink() or not file.is_file() or file.resolve() != file:
            reject(field, f"{path} is not a capture record of this project",
                   "Save the capture inside the project and choose its comparison.json, or clear the field.")
    data = build.read(file, MAX_RECORD_BYTES)
    manifest = build.document(data, path)
    if type(manifest) is not dict or manifest.get("schemaVersion") != COMPARISON_VERSION:
        reject(field, f"{path} is not a version {COMPARISON_VERSION} capture record", "Capture the graph again.")
    world, assets = manifest.get("worldPath", ""), manifest.get("sceneAssetsIdentity", "")
    if world and scene["path"] and world != scene["path"]:
        reject(field, f"{path} captured {world}, not {scene['path']}", "Choose a capture of this World or clear the field.")
    if assets and scene["assets"] and assets != scene["assets"]:
        reject(field, f"{path} captured other scene assets", "Capture this World again or clear the field.")
    return {"path": path, "sha256": hashlib.sha256(data).hexdigest()}


def _environment(value, field):
    """Keep descriptions of the machine. Anything else, such as a handle, is refused."""
    if value is None:
        value = {}
    _keys(value, (), field, ("device", "tools"))
    for group, allowed in (("device", DEVICE_KEYS), ("tools", TOOL_KEYS)):
        rows = value.get(group, {})
        _keys(rows, (), f"{field}.{group}", allowed)
        for key, item in rows.items():
            if key == "features" and type(item) is dict and all(type(flag) is bool for flag in item.values()):
                continue
            if type(item) is not bool and type(item) is not int:
                _text(item, f"{field}.{group}.{key}")
    return {group: value.get(group, {}) for group in ("device", "tools")}


def _uncertainty(value, field):
    _keys(value, ("kind",), field, ("value", "variable"))
    kind = value["kind"]
    members = {"Unknown": {"kind"}, "Exact": {"kind"}, "Entered": {"kind", "value"}, "Variable": {"kind", "variable"}}
    if type(kind) is not str or kind not in members:
        reject(field + ".kind", "unknown uncertainty", f"Choose one of {sorted(members)}.")
    if not members[kind] <= value.keys() <= members[kind] | ({"value"} if kind == "Variable" else set()):
        reject(field, "missing or unknown members", f"Provide exactly {sorted(members[kind])}.")
    if kind == "Entered":
        _number(value["value"], field + ".value", 0)
    if kind == "Variable":
        _text(value["variable"], field + ".variable", optional=False)
    return value


def _tolerance(value, field):
    _keys(value, ("absolute", "relative"), field)
    return {key: _number(value[key], f"{field}.{key}", 0) for key in ("absolute", "relative")}


# --- Building a record --------------------------------------------------------------------------------------------


def _policy(value):
    """What the author chose: the values with their tolerances, and the inputs that define the problem."""
    _keys(value, ("name", "fields", "settings", "variables", "is_view_fixed", "comparison"), "result")
    if type(value["fields"]) is not list or not 1 <= len(value["fields"]) <= variables.MAX_VARIABLES:
        reject("result.fields", "no value is selected", f"Select 1 to {variables.MAX_VARIABLES} values.")
    seen = set()
    for index, row in enumerate(value["fields"]):
        field = f"result.fields[{index}]"
        _keys(row, ("id", "uncertainty", "tolerance"), field)
        _text(row["id"], field + ".id", optional=False)
        if row["id"] in seen:
            reject(field + ".id", f"{row['id']} is selected twice", "Select each value once.")
        seen.add(row["id"])
        _uncertainty(row["uncertainty"], field + ".uncertainty")
        _tolerance(row["tolerance"], field + ".tolerance")
    for key in ("settings", "variables"):
        if type(value[key]) is not list or any(type(item) is not str for item in value[key]):
            reject(f"result.{key}", "invalid list", "List IDs.")
    if type(value["is_view_fixed"]) is not bool or type(value["comparison"]) is not str:
        reject("result", "invalid view or capture record", "Use a Boolean and a project path or an empty text.")
    return value


def _policy_of(record):
    """Capture a later result the way its baseline was captured."""
    inputs = record["inputs"]
    return {"name": record["name"], "comparison": "", "is_view_fixed": inputs["view"]["is_fixed"],
            "fields": [{"id": row["id"], "tolerance": row["tolerance"],
                        "uncertainty": {key: value for key, value in row["uncertainty"].items()
                                        if key != "value" or row["uncertainty"]["kind"] == "Entered"}}
                       for row in record["fields"]],
            **{key: [row["id"] for row in inputs[key] if row["is_fixed"]] for key in ("settings", "variables")}}


def _capture(data):
    if len(data) > MAX_CAPTURE_BYTES:
        reject("capture", "the capture exceeds its size limit", "Select fewer values or a smaller World.")
    capture = build.document(data, CAPTURE_NAME)
    _keys(capture, ("version", "sidecar", "sources", "graph", "root", "configuration", "target", "world", "assets",
                    "view", "values", "environment"), "capture", ("result",))
    _whole(capture["version"], "capture.version", VERSION, VERSION)
    if type(capture["sidecar"]) is not str or type(capture["sources"]) is not dict or any(
            type(text) is not str for text in capture["sources"].values()):
        reject("capture.sources", "invalid render declarations", "Send the sidecar and new sources as text.")
    target = capture["target"]
    if target is not None and (type(target) is not dict or len(target) != 1 or next(iter(target)) not in ("world", "scene")):
        reject("capture.target", "invalid target", "Name one World or scene, or null.")
    if capture["world"] is not None and type(capture["world"]) is not dict:
        reject("capture.world", "invalid World", "Send the drawn World document or null.")
    if capture["assets"]:
        _hex(capture["assets"], "capture.assets")
    if type(capture["values"]) is not list or len(capture["values"]) > variables.MAX_VARIABLES:
        reject("capture.values", "invalid values", f"Send at most {variables.MAX_VARIABLES}.")
    for index, row in enumerate(capture["values"]):
        field = f"capture.values[{index}]"
        _keys(row, ("id", "state", "problem", "writer", "version", "source", "bytes"), field)
        if row["state"] not in STATES:
            reject(field + ".state", "unknown state", f"Use one of {STATES}.")
        _source_render(row["source"], field + ".source")
    _view(capture["view"], "capture.view")
    return capture


def _source_render(value, field):
    _keys(value, SOURCE_KEYS, field)
    return {key: _whole(value[key], f"{field}.{key}") for key in SOURCE_KEYS}


def _view(value, field):
    if value is None:
        return
    _keys(value, ("width", "height", "world_to_clip"), field)
    for key in ("width", "height"):
        _whole(value[key], f"{field}.{key}", 0, MAX_EXTENT)
    matrix = value["world_to_clip"]
    if type(matrix) is not list or len(matrix) != MATRIX_VALUES:
        reject(field + ".world_to_clip", "invalid matrix", f"Provide {MATRIX_VALUES} numbers.")
    for index, item in enumerate(matrix):
        _number(item, f"{field}.world_to_clip[{index}]")


def _problem(code, subject, message, repair, action=""):
    return {"code": code, "subject": subject, "message": message, "repair": repair, "action": action}


def _read_value(slot, row, problems):
    """The typed value of one captured variable, or None with the reason it cannot be used."""
    label = slot["name"]
    if row is None:
        problems.append(_problem("Missing", slot["id"], f"{label} has no value in this graph and target.",
                                 "Open the target that produces it, or restore its event."))
        return None
    if row["state"] != "Current":
        code = "Missing" if row["state"] == "Unset" else "Stale"
        problems.append(_problem(code, slot["id"], f"{label} is {row['state'].lower()}, not current.",
                                 STATE_REPAIRS[row["state"]]))
        return None
    if row["problem"]:
        problems.append(_problem("Missing", slot["id"], f"{label}: {row['problem']}", "Repair its World field."))
        return None
    try:
        data = bytes.fromhex(row["bytes"])
    except (TypeError, ValueError):
        data = b""
    if len(data) != slot["bytes"]:
        problems.append(_problem("Incompatible", slot["id"], f"{label} was produced with another type.",
                                 "Wait until the edited variables run, then try again."))
        return None
    value, _ = _unpack(slot["type"], data)
    if not _is_finite(slot["type"], value):
        problems.append(_problem("Nonfinite", slot["id"], f"{label} contains a NaN or infinite number.",
                                 "Correct its event or a zero divisor, then run it again."))
        return None
    return value


def _field(row, slots, values, problems):
    slot = slots.get(row["id"])
    if slot is None:
        problems.append(_problem("Missing", row["id"], f"{row['id']} is no longer declared.",
                                 "Restore the variable with this ID, or save a new baseline without it."))
        return None
    value = _read_value(slot, values.get(row["id"]), problems)
    if value is None:
        return None
    uncertainty = dict(row["uncertainty"])
    if uncertainty["kind"] in ("Entered", "Variable") and not _has_only_numbers(slot["type"]):
        reject(row["id"] + ".uncertainty", f"{slot['name']} contains a Boolean, which has no uncertainty", "Choose Exact.")
    if uncertainty["kind"] == "Variable":
        source = slots.get(uncertainty["variable"])
        if source is None:
            problems.append(_problem("Missing", row["id"], f"The uncertainty {uncertainty['variable']} of {slot['name']} "
                                     "is no longer declared.", "Restore that variable or save a new baseline."))
            return None
        if source["unit"] != slot["unit"] or source["type"] not in (slot["type"], "Float32", "Float64"):
            reject(row["id"] + ".uncertainty", f"{source['name']} does not measure the error of {slot['name']}",
                   "Choose a variable of the same unit that is one number or has the same type.")
        spread = _read_value(source, values.get(source["id"]), problems)
        if spread is None:
            return None
        if any(item < 0 for _, _, item in _flatten(source["type"], spread)):
            problems.append(_problem("Nonfinite", row["id"], f"{source['name']} is negative, so it is no uncertainty.",
                                     "Correct the event that estimates it."))
            return None
        if not _covers(slot["type"], value, spread):
            problems.append(_problem("Incompatible", row["id"], f"{source['name']} covers another number of elements than "
                                     f"{slot['name']}.", "Write one uncertainty for each element, or choose a variable "
                                     "that is one number."))
            return None
        uncertainty.update(value=spread)
    captured = values[row["id"]]
    return {"id": slot["id"], "name": slot["name"], "type": slot["type"], "unit": slot["unit"], "scope": slot["scope"],
            "value": value, "uncertainty": uncertainty, "tolerance": _tolerance(row["tolerance"], row["id"] + ".tolerance"),
            "writer": captured["writer"], "version": captured["version"],
            "source": _source_render(captured["source"], row["id"] + ".source")}


def capture(project, graph, data, *, root=None, policy=None):
    """Build one record from a live result. Returns the record and every reason it cannot be accepted.

    graph is the root .lurender.json that was drawn, saved or staged. policy repeats the choices of a baseline;
    without it the capture carries the author's own.
    """
    project, directory = Path(project).resolve(), Path(root or Path(graph).parent)
    request = _capture(data)
    if policy is None:
        if "result" not in request:
            reject("capture.result", "no value is selected", "Name the result and select its values.")
        policy = _policy(request["result"])
    document = scripts._parse(request["sidecar"].encode())
    if document["version"] != variables.VERSION:
        reject("capture.sidecar", "this graph declares no variables", "Add a variable in the Variables view.")
    slots = variables.catalog(project, document)
    plan, _, _ = render_graph.compile_script_candidates(Path(graph), configuration=request["configuration"], root=root)
    request["configuration"] = plan["configuration"]
    method, settings = _package(directory, Path(graph), plan)
    problems, values = [], {row["id"]: row for row in request["values"]}
    fields = [_field(row, slots, values, problems) for row in policy["fields"]]
    wanted = [row["id"] for row in policy["fields"]]
    wanted += [row["uncertainty"]["variable"] for row in policy["fields"] if row["uncertainty"]["kind"] == "Variable"]
    method["events"], starts = _producers(project, document, slots, request, wanted)
    inputs = []
    for name in starts:
        if name not in wanted:
            value = _read_value(slots[name], values.get(name), problems)
            inputs.append({"id": name, "name": slots[name]["name"], "type": slots[name]["type"],
                           "unit": slots[name]["unit"], "value": value, "is_fixed": name in policy["variables"]})
    kind, target = next(iter(request["target"].items())) if request["target"] else ("", "")
    scene = _scene(request["world"], target if kind == "world" else "", request["assets"])
    record = {
        "format": FORMAT, "version": VERSION, "name": _name(policy["name"], "result.name"),
        "saved": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "selection": {key: request[key] for key in ("graph", "root", "configuration", "target")},
        "fields": [row for row in fields if row is not None],
        "inputs": {
            "scene": scene,
            "view": {"is_fixed": policy["is_view_fixed"], "extent_and_camera": request["view"]},
            "settings": [{"id": row["id"], "name": row["label"], "type": row["type"], "value": row["value"],
                          "is_fixed": row["id"] in policy["settings"]} for row in settings],
            "variables": inputs, "method": method},
        "evidence": {"environment": _environment(request["environment"], "capture.environment"),
                     "comparison": _comparison(project, policy["comparison"], scene, "result.comparison")}}
    return record, problems


# --- Files --------------------------------------------------------------------------------------------------------


def encode(record):
    body = {key: value for key, value in record.items() if key != "digest"}
    return (json.dumps({**body, "digest": _digest(body)}, indent=1, ensure_ascii=False, allow_nan=False) + "\n").encode()


def _rows(value, field, limit=variables.MAX_VARIABLES):
    if type(value) is not list or len(value) > limit:
        reject(field, "invalid list", f"Keep at most {limit} rows.")
    return [(f"{field}[{index}]", row) for index, row in enumerate(value)]


def _validate(record):
    _keys(record, ("format", "version", "name", "saved", "selection", "fields", "inputs", "evidence", "digest"), "document")
    _name(record["name"])
    _text(record["saved"], "saved")
    selection = record["selection"]
    _keys(selection, ("graph", "root", "configuration", "target"), "selection")
    _relative(selection["root"], "selection.root")
    if selection["target"] is not None:
        if type(selection["target"]) is not dict or len(selection["target"]) != 1:
            reject("selection.target", "invalid target", "Name one World or scene, or null.")
        _relative(next(iter(selection["target"].values())), "selection.target")
    if not record["fields"]:
        reject("fields", "no value", "Save the baseline again.")
    seen = set()
    for field, row in _rows(record["fields"], "fields"):
        _keys(row, ("id", "name", "type", "unit", "scope", "value", "uncertainty", "tolerance", "writer", "version",
                    "source"), field)
        if row["id"] in seen:
            reject(field, f"{row['id']} appears twice", "Restore the file from version control.")
        seen.add(row["id"])
        for key in ("id", "name", "unit", "scope", "writer"):
            _text(row[key], f"{field}.{key}")
        row["value"] = _typed(row["type"], row["value"], field)
        _uncertainty(row["uncertainty"], field + ".uncertainty")
        spread = row["uncertainty"].get("value", 0)
        for _, _, item in _flatten("Float64" if type(spread) in (int, float) else row["type"], spread):
            _number(item, field + ".uncertainty.value", 0)
        if not _covers(row["type"], row["value"], spread):
            reject(field + ".uncertainty.value", "it covers another number of elements than the value",
                   "Restore the file from version control.")
        _tolerance(row["tolerance"], field + ".tolerance")
        _source_render(row["source"], field + ".source")
    inputs = record["inputs"]
    _keys(inputs, ("scene", "view", "settings", "variables", "method"), "inputs")
    _keys(inputs["scene"], ("path", "sha256", "assets", "document", "entities"), "inputs.scene")
    _hex(inputs["scene"]["sha256"], "inputs.scene.sha256")
    for key, row in inputs["scene"]["entities"].items():
        _keys(row, ("name", "components"), f"inputs.scene.entities.{key}")
    _keys(inputs["view"], ("is_fixed", "extent_and_camera"), "inputs.view")
    _view(inputs["view"]["extent_and_camera"], "inputs.view.extent_and_camera")
    for field, row in _rows(inputs["settings"], "inputs.settings", limit=1024):
        _keys(row, ("id", "name", "type", "value", "is_fixed"), field)
    for field, row in _rows(inputs["variables"], "inputs.variables"):
        _keys(row, ("id", "name", "type", "unit", "value", "is_fixed"), field)
        row["value"] = _typed(row["type"], row["value"], field)
    _keys(inputs["method"], ("graph_sha256", "programs_sha256", "files", "events"), "inputs.method")
    for field, row in _rows(inputs["method"]["events"], "inputs.method.events", limit=scripts.MAX_ATTACHMENTS):
        _keys(row, ("id", "source", "contract_sha256", "source_sha256"), field)
    _keys(record["evidence"], ("environment", "comparison"), "evidence")
    _environment(record["evidence"]["environment"], "evidence.environment")
    if record["evidence"]["comparison"] is not None:
        _keys(record["evidence"]["comparison"], ("path", "sha256"), "evidence.comparison")
        _relative(record["evidence"]["comparison"]["path"], "evidence.comparison.path")


def decode(data, label):
    """Read one record, or say why it cannot be trusted. A changed byte is an error, never another result."""
    repair = "Restore the file from version control, or save the baseline again."
    try:
        record = build.document(data, label)
        if type(record) is not dict or record.get("format") != FORMAT:
            reject("format", "this is not a render result", repair)
        if record.get("version") != VERSION:
            reject("version", f"this Ludus reads version {VERSION}, not {record.get('version')!r}",
                   "Open it with the Ludus version that saved it, or save the baseline again.")
        if record.get("digest") != _digest({key: value for key, value in record.items() if key != "digest"}):
            reject("digest", "the contents changed after it was saved", repair)
        _validate(record)
    except ToolingError as error:
        location = error.location or {}
        raise ToolingError("RenderResultInvalid", f"{label}: {error.message}",
                           location={"path": label, "field": location.get("field", ""), "action": "",
                                     "repair": location.get("repair", repair)}) from None
    except (AttributeError, KeyError, TypeError, ValueError, OverflowError, RecursionError):
        raise ToolingError("RenderResultInvalid", f"{label}: the record is damaged. {repair}",
                           location={"path": label, "field": "", "action": "", "repair": repair}) from None
    return record


def _read_file(path, label):
    data = build.read(path, MAX_RECORD_BYTES)
    return decode(data, label), hashlib.sha256(data).hexdigest()


def _folder(project):
    """The baseline folder, or None before the first save."""
    info = bindings._entry(project, DIRECTORY, DIRECTORY, optional=True)
    path = project / DIRECTORY
    if info is not None and not path.is_dir():
        reject(DIRECTORY, f"{DIRECTORY} is not a folder", "Rename that file.")
    return path if info is not None else None


def read(project, relative):
    """Read one project baseline by its project-relative path."""
    project = Path(project).resolve()
    if type(relative) is not str or not relative.startswith(DIRECTORY + "/"):
        reject("baseline", f"{relative!r} is not a baseline of this project", f"Choose a file in {DIRECTORY}.")
    return _read_file(bindings._reference(project, relative, "baseline", kind="baseline", suffix=SUFFIX), relative)


def _summary(record):
    return {"name": record["name"], "saved": record["saved"], "selection": record["selection"],
            "fields": [{key: row[key] for key in ("id", "name", "unit")} for row in record["fields"]]}


def _names(folder):
    return sorted(path.name for path in folder.iterdir() if path.name.endswith(SUFFIX)) if folder else []


def list_records(project):
    """Every baseline of a project. A damaged one keeps its row with the repair."""
    project = Path(project).resolve()
    folder = _folder(project)
    names = _names(folder)
    if len(names) > MAX_BASELINES:
        reject(DIRECTORY, f"{len(names)} baselines", f"Keep at most {MAX_BASELINES} in {DIRECTORY}.")
    rows = []
    for name in names:
        path = f"{DIRECTORY}/{name}"
        try:
            record, digest = read(project, path)
            rows.append({"path": path, "sha256": digest, "problem": "", **_summary(record)})
        except ToolingError as error:
            data = build.read(folder / name, MAX_RECORD_BYTES) if (folder / name).is_file() else b""
            rows.append({"path": path, "sha256": hashlib.sha256(data).hexdigest(), "name": name[:-len(SUFFIX)],
                         "saved": "", "selection": None, "fields": [], "problem": error.message})
    return {"version": VERSION, "baselines": rows}


def save(project, graph, data, *, root=None, replace=None):
    """Save a complete result under its own name. An existing file changes only when replace names its bytes.

    The new file appears in one step. After any failure the earlier baseline still has its old bytes.
    """
    project = Path(project).resolve()
    record, problems = capture(project, graph, data, root=root)
    if problems:
        first = problems[0]
        reject(first["subject"], first["message"].rstrip("."), first["repair"], action=first["action"], problems=problems)
    path = get_path(record["name"])
    folder = _folder(project)
    file = project / path
    if folder is not None and bindings._entry(folder, file.name, "name", optional=True) is not None:
        existing = build.read(file, MAX_RECORD_BYTES)
        digest = hashlib.sha256(existing).hexdigest()
        if replace != digest:
            cause = f"{path} already exists" if replace is None else f"{path} changed since you confirmed its replacement"
            reject("name", cause, "Choose another name, or confirm the replacement.", code="RenderResultExists",
                   path=path, sha256=digest)
    elif replace is not None:
        reject("name", f"{path} was removed since you confirmed its replacement", "Save it as a new baseline.",
               code="RenderResultExists", path=path, sha256="")
    elif len(_names(folder)) >= MAX_BASELINES:
        reject(DIRECTORY, f"the project already has {MAX_BASELINES} baselines",
               "Delete a baseline file you no longer need, or replace one by using its name.")
    encoded = encode(record)
    if len(encoded) > MAX_RECORD_BYTES:
        reject("result", "the baseline exceeds 4 MiB", "Select fewer values.")
    decode(encoded, path)
    has_created_folder = folder is None
    try:
        file.parent.mkdir(exist_ok=True)
        build.atomic(file, encoded)
    except OSError as error:
        if has_created_folder and file.parent.is_dir() and not any(file.parent.iterdir()):
            file.parent.rmdir()
        reject("name", f"{path} was not written ({error.strerror or error})",
               "Nothing was changed. Free disk space or allow writing to the project, then save again.",
               code="RenderResultWrite", path=path)
    return {"path": path, "sha256": hashlib.sha256(encoded).hexdigest(), **_summary(record)}


# --- Comparison ---------------------------------------------------------------------------------------------------


def _describe(kind, value):
    text = json.dumps(value, ensure_ascii=False) if type(kind) is not str or kind == "Boolean" else (
        str(value) if type(value) is int else f"{value:.9g}")
    return text if len(text) <= MAX_LABEL_LENGTH else text[:MAX_LABEL_LENGTH - 1] + "…"


def _difference(role, subject, label, before, after, *, allowed):
    return {"role": role, "subject": subject, "label": label, "baseline": before, "result": after, "is_allowed": allowed}


def _compare_scene(before, after, rows, problems):
    if before["path"] != after["path"]:
        rows.append(_difference("Scene", "path", "World file", before["path"], after["path"], allowed=True))
    changes = []
    if before["entities"] and after["entities"]:
        for key in sorted(before["entities"].keys() | after["entities"].keys()):
            old, new = before["entities"].get(key), after["entities"].get(key)
            label = (new or old)["name"] or key
            if old is None or new is None:
                changes.append((key, label, "absent" if old is None else "present", "present" if old is None else "absent"))
                continue
            for part in sorted(old["components"].keys() | new["components"].keys()):
                first, second = old["components"].get(part, "absent"), new["components"].get(part, "absent")
                if first != second:
                    changes.append((key, f"{label} · {part}", first, second))
    for part in sorted(before["document"].keys() | after["document"].keys()):
        first, second = before["document"].get(part, "absent"), after["document"].get(part, "absent")
        if first != second:
            changes.append((part, f"World · {part}", first, second))
    if before["assets"] and after["assets"] and before["assets"] != after["assets"]:
        changes.append(("assets", "Scene assets", before["assets"][:SHORT_DIGEST], after["assets"][:SHORT_DIGEST]))
    if not changes and before["sha256"] != after["sha256"]:
        changes.append(("world", "World", before["sha256"][:SHORT_DIGEST], after["sha256"][:SHORT_DIGEST]))
    rows += [_difference("Scene", *change, allowed=False) for change in changes]
    if changes:
        names = ", ".join(change[1] for change in changes[:3]) + (" and more" if len(changes) > 3 else "")
        problems.append(_problem("SceneChanged", changes[0][0], f"The scene changed: {names}.",
                                 "Undo these World edits, or save a new baseline for this scene."))


def _is_same_matrix(before, after):
    return all(abs(a - b) <= VIEW_TOLERANCE * max(1.0, abs(a), abs(b)) for a, b in zip(before, after))


def _compare_view(before, after, rows, problems):
    old, new = before["extent_and_camera"], after["extent_and_camera"]
    changes = []
    if old is None or new is None:
        if old is not new:
            changes.append(("view", "View", "absent" if old is None else "present", "present" if old is None else "absent"))
    else:
        if (old["width"], old["height"]) != (new["width"], new["height"]):
            changes.append(("extent", "Viewport size", f"{old['width']} x {old['height']}", f"{new['width']} x {new['height']}"))
        if not _is_same_matrix(old["world_to_clip"], new["world_to_clip"]):
            changes.append(("camera", "Camera", _digest(old["world_to_clip"])[:SHORT_DIGEST],
                            _digest(new["world_to_clip"])[:SHORT_DIGEST]))
    is_fixed = before["is_fixed"]
    rows += [_difference("View", *change, allowed=not is_fixed) for change in changes]
    if changes and is_fixed:
        problems.append(_problem("DomainChanged", changes[0][0],
                                 "The view changed, so the result covers another sampling domain: " + ", ".join(
                                     f"{label.lower()} {first} became {second}" if key == "extent" else f"{label.lower()} moved"
                                     for key, label, first, second in changes) + ".",
                                 "Restore the view and viewport size, or save a new baseline. If no selected value "
                                 "depends on the view, clear Depends on the view when you save it."))


def _compare_inputs(before, after, role, method, rows, problems):
    """Settings and input variables. A fixed one defines the problem; another one belongs to the method."""
    old, new = {row["id"]: row for row in before}, {row["id"]: row for row in after}
    for key in sorted(old.keys() | new.keys()):
        first, second = old.get(key), new.get(key)
        shape = [None if row is None else (row["type"], row.get("unit", ""), row["value"]) for row in (first, second)]
        if shape[0] == shape[1]:
            continue
        label = (first or second)["name"]
        unit = (first or second).get("unit", "")
        texts = ["absent" if row is None else (_describe(row["type"], row["value"]) if row["value"] is not None else "unavailable")
                 + (f" {row.get('unit', '')}" if row.get("unit") else "") for row in (first, second)]
        is_fixed = first is not None and first["is_fixed"]
        rows.append(_difference(role, key, label, *texts, allowed=not is_fixed and method["is_allowed"]))
        if is_fixed:
            is_unit = first is not None and second is not None and second.get("unit", "") != unit
            problems.append(_problem("Incompatible" if is_unit else "InputChanged", key,
                                     f"{label} changed from {texts[0]} to {texts[1]}, and this baseline fixes it.",
                                     "Restore it, or save a new baseline for the new value."))
        else:
            method["changes"].append(label)


def _compare_method(before, after, method, rows):
    changes = []
    for key, label in (("graph_sha256", "Graph structure"), ("programs_sha256", "Shader programs")):
        if before[key] != after[key]:
            changes.append((key, label, before[key][:SHORT_DIGEST], after[key][:SHORT_DIGEST]))
    for path in sorted(before["files"].keys() | after["files"].keys()):
        first, second = (part["files"].get(path, "absent") for part in (before, after))
        if first != second:
            changes.append((path, path, first[:SHORT_DIGEST], second[:SHORT_DIGEST]))
    old, new = ({row["id"]: row for row in part["events"]} for part in (before, after))
    for key in sorted(old.keys() | new.keys()):
        first, second = old.get(key), new.get(key)
        for part, label in (("source_sha256", "code"), ("contract_sha256", "trigger and variables")):
            texts = ["absent" if row is None else row[part][:SHORT_DIGEST] for row in (first, second)]
            if texts[0] != texts[1]:
                changes.append((key, f"{key} · {label}", *texts))
    rows += [_difference("Method", *change, allowed=method["is_allowed"]) for change in changes]
    method["changes"] += [change[1] for change in changes]


def _compare_evidence(before, after, rows):
    for group, names in (("device", DEVICE_KEYS), ("tools", TOOL_KEYS)):
        old, new = before["environment"][group], after["environment"][group]
        for key in names:
            if old and new and old.get(key) != new.get(key):
                rows.append(_difference("Machine", key, key, _describe({}, old.get(key)), _describe({}, new.get(key)),
                                        allowed=True))


def _spread(field, kind, value):
    """Standard uncertainty of every component in order, or None when it is unknown."""
    uncertainty = field["uncertainty"]
    count = sum(1 for _ in _flatten(kind, value))
    if uncertainty["kind"] == "Unknown":
        return None
    if uncertainty["kind"] == "Exact":
        return [0.0] * count
    spread = uncertainty["value"]
    if type(spread) in (int, float):
        return [float(spread)] * count
    return [float(item) for _, _, item in _flatten(kind, spread)]


def _json_number(value):
    return str(value) if type(value) is int and abs(value) > MAX_EXACT_INTEGER else value


def _compare_number(kind, before, after, before_spread, after_spread, tolerance):
    """One component: signed difference, allowed difference and the verdict that its uncertainty supports."""
    row = {"baseline": _json_number(before), "result": _json_number(after), "signed": None, "absolute": None,
           "relative": None, "allowed": None, "uncertainty": None}
    if kind == "Boolean":
        return {**row, "verdict": "Passed" if before == after else "Failed",
                "reason": "" if before == after else "The Boolean changed."}
    signed = after - before
    if type(signed) is float and not math.isfinite(signed):
        return {**row, "verdict": "Unresolved", "reason": "The difference exceeds the number range."}
    distance = abs(signed)
    row.update(signed=_json_number(signed), absolute=_json_number(distance))
    guard = max(SMALLEST_NORMAL.get(kind, 0.0), COVERAGE * (before_spread or 0.0))
    is_near_zero = abs(before) <= guard
    allowed = float(tolerance["absolute"])
    if not is_near_zero:
        row["relative"] = signed / abs(before)
        allowed = max(allowed, tolerance["relative"] * abs(before))
    row["allowed"] = allowed
    if before_spread is None or after_spread is None:
        return {**row, "verdict": "Unresolved", "reason": "The uncertainty is unknown."}
    margin = COVERAGE * math.hypot(before_spread, after_spread)
    row["uncertainty"] = margin
    if not math.isfinite(margin) or not math.isfinite(allowed):
        return {**row, "verdict": "Unresolved", "reason": "The uncertainty or tolerance exceeds the number range."}
    if is_near_zero and tolerance["relative"] > 0 and tolerance["absolute"] == 0:
        return {**row, "verdict": "Unresolved",
                "reason": "The baseline is zero within its uncertainty, so a relative tolerance has no meaning."}
    if distance + margin <= allowed:
        return {**row, "verdict": "Passed", "reason": ""}
    if distance - margin > allowed:
        return {**row, "verdict": "Failed", "reason": "The difference exceeds the tolerance."}
    return {**row, "verdict": "Unresolved", "reason": "The uncertainty is too large to decide."}


FIELD_REPAIRS = {
    "The uncertainty is unknown.": "Save a baseline that names its uncertainty, or Exact for a value without noise.",
    "The baseline is zero within its uncertainty, so a relative tolerance has no meaning.":
        "Save the baseline with an absolute tolerance in the value's unit.",
    "The uncertainty is too large to decide.": "Accumulate more samples in both results, or accept a wider tolerance.",
    "The difference exceeds the number range.": "Correct the value or its unit.",
    "The uncertainty or tolerance exceeds the number range.": "Correct the uncertainty or tolerance.",
    "The difference exceeds the tolerance.": "Find which listed difference explains it before you save a new baseline.",
    "The Boolean changed.": "Find which listed difference explains it before you save a new baseline.",
}
ORDER = {"Failed": 0, "Unresolved": 1, "Passed": 2}


def _compare_field(before, after, problems):
    row = {"id": before["id"], "name": before["name"], "unit": before["unit"], "verdict": "Rejected", "message": "",
           "repair": "", "components": [], "omitted": 0, "samples": [before["source"]["sample"], None]}
    if after is None:
        first = next((item for item in problems if item["subject"] == before["id"]), None)
        if first is None:
            first = _problem("Missing", before["id"], f"The result has no value for {before['name']}.",
                             "Produce it, or save a new baseline without it.")
            problems.append(first)
        return {**row, "message": first["message"], "repair": first["repair"]}
    row["samples"][1] = after["source"]["sample"]
    cause = ""
    if before["unit"] != after["unit"]:
        cause = f"{before['name']} is now in {after['unit'] or 'no unit'}, not {before['unit'] or 'no unit'}."
    elif before["type"] != after["type"]:
        cause = f"{before['name']} now has another type."
    else:
        kind = before["type"]
        pairs = list(zip(_flatten(kind, before["value"]), _flatten(kind, after["value"])))
        if [item[0] for item in _flatten(kind, before["value"])] != [item[0] for item in _flatten(kind, after["value"])]:
            cause = f"{before['name']} now covers another number of elements."
    if cause:
        problem = _problem("Incompatible", before["id"], cause, "Restore the declaration, or save a new baseline.")
        problems.append(problem)
        return {**row, "message": cause, "repair": problem["repair"]}
    spreads = [_spread(part, kind, part["value"]) for part in (before, after)]
    results = []
    for index, ((path, scalar, first), (_, _, second)) in enumerate(pairs):
        margins = [None if spread is None else spread[index] for spread in spreads]
        results.append({"path": path, **_compare_number(scalar, first, second, *margins, before["tolerance"])})
    if not results:
        return {**row, "verdict": "Passed", "message": "Both are empty."}
    order = sorted(range(len(results)), key=lambda i: (ORDER[results[i]["verdict"]], -float(results[i]["absolute"] or 0), i))
    worst = results[order[0]]
    return {**row, "verdict": worst["verdict"], "message": worst["reason"], "repair": FIELD_REPAIRS.get(worst["reason"], ""),
            "components": [results[i] for i in order[:MAX_REPORTED_COMPONENTS]],
            "omitted": max(0, len(results) - MAX_REPORTED_COMPONENTS)}


def compare(baseline, result, *, problems=(), allows_method_change=False, project=None):
    """Compare two decoded records. Reads nothing but, with project, the capture record that the baseline links.

    Verdict: Rejected when the two do not measure the same thing, then Failed, Unresolved or Passed. Every
    difference is listed whether or not it decides the verdict.
    """
    problems, rows = list(problems), []
    method = {"is_allowed": allows_method_change, "changes": []}
    before, after = baseline["selection"], result["selection"]
    for key, label in (("root", "Graph"), ("graph", "Graph name"), ("configuration", "Configuration")):
        if before[key] != after[key]:
            rows.append(_difference("Method", key, label, before[key], after[key], allowed=allows_method_change))
            method["changes"].append(label)
    first, second = baseline["inputs"], result["inputs"]
    _compare_scene(first["scene"], second["scene"], rows, problems)
    if (before["target"] is None or "scene" in before["target"]) and before["target"] != after["target"]:
        rows.append(_difference("Scene", "target", "Target", _describe({}, before["target"]), _describe({}, after["target"]),
                                allowed=False))
        problems.append(_problem("SceneChanged", "target", "The result belongs to another scene.", "Open the baseline's scene."))
    _compare_view(first["view"], second["view"], rows, problems)
    _compare_inputs(first["variables"], second["variables"], "Variable", method, rows, problems)
    _compare_inputs(first["settings"], second["settings"], "Setting", method, rows, problems)
    _compare_method(first["method"], second["method"], method, rows)
    results = {row["id"]: row for row in result["fields"]}
    fields = [_compare_field(row, results.get(row["id"]), problems) for row in baseline["fields"]]
    for row in fields:
        if row["samples"][1] is not None and row["samples"][0] != row["samples"][1]:
            rows.append(_difference("Sampling", row["id"], f"{row['name']} · samples", str(row["samples"][0]),
                                    str(row["samples"][1]), allowed=True))
    _compare_evidence(baseline["evidence"], result["evidence"], rows)
    if project is not None and baseline["evidence"]["comparison"] is not None:
        link = baseline["evidence"]["comparison"]
        try:
            found = _comparison(Path(project).resolve(), link["path"], first["scene"], "comparison")["sha256"]
        except ToolingError:
            found = "missing or changed"
        if found != link["sha256"]:
            rows.append(_difference("Evidence", link["path"], "Linked capture", link["sha256"][:SHORT_DIGEST],
                                    found[:MAX_LABEL_LENGTH] if " " in found else found[:SHORT_DIGEST], allowed=True))
    if method["changes"] and not allows_method_change:
        names = ", ".join(method["changes"][:3]) + (" and more" if len(method["changes"]) > 3 else "")
        problems.append(_problem("MethodChanged", "method", f"The method changed: {names}.",
                                 "Allow the method change if both compute the same quantity, or restore the method.",
                                 "AllowMethodChange"))
    if problems:
        # The differences stay visible, but a rejected comparison judges none of them.
        fields = [{**row, "verdict": "Rejected",
                   **({} if row["verdict"] == "Rejected" else {"message": "", "repair": ""}),
                   "components": [{**item, "verdict": "Rejected", "reason": ""} for item in row["components"]]}
                  for row in fields]
    verdict = "Rejected" if problems else min((row["verdict"] for row in fields), key=ORDER.get)
    summary = {"Rejected": "The results cannot be compared as one measurement. " + (problems[0]["message"] if problems else ""),
               "Failed": "At least one value differs by more than its tolerance.",
               "Unresolved": "No verdict: at least one value cannot be decided.",
               "Passed": "Every value agrees within its tolerance and uncertainty."}[verdict]
    return {"version": VERSION, "verdict": verdict, "summary": summary, "baseline": _summary(baseline),
            "is_method_change_allowed": allows_method_change, "coverage": COVERAGE, "problems": problems,
            "differences": rows[:MAX_REPORTED_DIFFERENCES], "omitted_differences": max(0, len(rows) - MAX_REPORTED_DIFFERENCES),
            "fields": fields}


def compare_capture(project, relative, graph, data, *, root=None, allows_method_change=False):
    """Compare a live capture with one project baseline. Writes nothing."""
    baseline, digest = read(project, relative)
    result, problems = capture(project, graph, data, root=root, policy=_policy_of(baseline))
    report = compare(baseline, result, problems=problems, allows_method_change=allows_method_change, project=project)
    return {**report, "path": relative, "sha256": digest}


def compare_files(baseline, result, *, allows_method_change=False, project=None):
    """Compare two saved records by path, without a project, an Editor or a device."""
    first, digest = _read_file(Path(baseline), Path(baseline).name)
    second, _ = _read_file(Path(result), Path(result).name)
    report = compare(first, second, allows_method_change=allows_method_change, project=project)
    return {**report, "path": Path(baseline).name, "sha256": digest}


def describe(report):
    """Plain text of one comparison for a terminal and the clipboard."""
    lines = [f"{report['verdict']}: {report['summary']}", f"Baseline: {report['baseline']['name']} ({report['path']})"]
    for problem in report["problems"]:
        lines.append(f"- {problem['message']} {problem['repair']}")
    for row in report["fields"]:
        lines.append(f"{row['name']}: {row['verdict']}" + (f". {row['message']} {row['repair']}".rstrip() if row["message"] else ""))
        for item in row["components"]:
            unit = f" {row['unit']}" if row["unit"] else ""
            text = f"  {item['path'] + ': ' if item['path'] else ''}{item['baseline']} -> {item['result']}{unit}"
            if item["signed"] is not None:
                text += f", signed {float(item['signed']):+.6g}, absolute {float(item['absolute']):.6g}"
                text += f", relative {item['relative']:+.3%}" if item["relative"] is not None else ", no relative difference"
                text += f", allowed {item['allowed']:.6g}" if item["allowed"] is not None else ""
                text += f", uncertainty {item['uncertainty']:.6g}" if item["uncertainty"] is not None else ", uncertainty unknown"
            lines.append(text)
        if row["omitted"]:
            lines.append(f"  {row['omitted']} more elements")
    for row in report["differences"]:
        lines.append(f"{row['role']}: {row['label']}: {row['baseline']} -> {row['result']}"
                     f" ({'allowed' if row['is_allowed'] else 'not allowed'})")
    if report["omitted_differences"]:
        lines.append(f"{report['omitted_differences']} more differences")
    return "\n".join(lines)
