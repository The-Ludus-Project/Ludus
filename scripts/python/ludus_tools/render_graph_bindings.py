"""Project-owned World and standalone scene graph choices (WB1).

The native RenderGraphJob and the installed CLI both use this reader. It checks
root interfaces, not shader compilation, device support or scene coverage.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import stat
import unicodedata

from . import render_graph, render_graph_build
from .errors import ToolingError
from .render_graph_diagnostics import MAX_DETAIL_CHARACTERS

FILE_NAME = "ludus.rendering.json"
VERSION = 1
MAX_BYTES = 256 * 1024
MAX_ROOTS = 64
MAX_TARGETS = 256
MAX_PATH_BYTES = 1024
ROOT_NAME = "main.lurender.json"
RASTER = "engine:raster"
TARGET_SUFFIX = {"world": ".world.json", "scene": ".luscene.json"}


def _reject(field, cause, repair):
    # Untrusted keys and decoder errors must fit the Editor's diagnostic envelope.
    detail = str(cause)[:MAX_DETAIL_CHARACTERS].encode("utf-8", "backslashreplace").decode()
    raise ToolingError("RenderGraphBinding", f"{FILE_NAME} {field}: {detail}. {repair}",
                       location={"source": FILE_NAME, "field": field})


def _fields(value, expected, field):
    if type(value) is not dict or value.keys() != expected:
        actual = sorted(value) if type(value) is dict else type(value).__name__
        _reject(field, f"unexpected fields or type {actual}", f"Provide exactly {sorted(expected)}.")


def _portable(name):
    return unicodedata.normalize("NFC", name).casefold()


def _entry(directory, name, field, *, optional=False):
    """Check exact spelling even on case-insensitive hosts. Never follow an alias."""
    found = False
    spelling = _portable(name)
    try:
        with os.scandir(directory) as entries:
            for entry in entries:
                if _portable(entry.name) != spelling:
                    continue
                if entry.name != name or found:
                    _reject(field, f"ambiguous spelling {name!r} and {entry.name!r}",
                            "Use one spelling matching the file on disk, including case.")
                found = True
        if not found:
            if optional:
                return None
            _reject(field, f"missing {name!r}", "Restore the file or correct the project-relative path.")
        path = directory / name
        # DirEntry.stat does not supply the hard-link count on Windows.
        info = path.lstat()
        if stat.S_ISLNK(info.st_mode) or path.resolve(strict=True) != path:
            _reject(field, f"{name!r} is a link", "Use a regular path inside the project.")
        return info
    except (OSError, RuntimeError) as error:
        _reject(field, f"cannot inspect {name!r} ({error})", "Restore the path and check read access.")


def _reference(root, relative, field, *, kind=None, suffix=None):
    if (type(relative) is not str or not relative.isprintable() or "\\" in relative or ":" in relative
            or len(relative.encode("utf-8")) > MAX_PATH_BYTES
            or any(part in ("", ".", "..") or part.endswith((" ", ".")) for part in relative.split("/"))):
        _reject(field, f"invalid path {relative!r}",
                f"Use a project-relative / path of at most {MAX_PATH_BYTES} UTF-8 bytes without dot segments.")
    parts = relative.split("/")
    if kind is None:
        if parts[-1] != ROOT_NAME:
            _reject(field, f"{relative!r} is not a package root", f"Choose a package's {ROOT_NAME}.")
    else:
        suffix = suffix or TARGET_SUFFIX[kind]
        if not parts[-1].endswith(suffix) or parts[-1] == suffix:
            _reject(field, f"wrong {kind} path {relative!r}", f"Choose a named {suffix} file.")
    path = root
    for part in parts:
        info = _entry(path, part, field)
        path /= part
    if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
        _reject(field, f"{relative!r} is not a unique regular file", "Use a regular file without hard links.")
    return path


def _root_info(root, relative, field):
    path = _reference(root, relative, field)
    try:
        interface = render_graph.load_library(path)
    except (ToolingError, ValueError, TypeError, RecursionError) as error:
        _reject(field, f"invalid graph {relative!r} ({error})", "Repair the graph and its imports or rebind it.")
    configurations = [item["id"] for item in interface["configurations"] if not item["inputs"]]
    if interface["default"] not in configurations:
        _reject(field, f"{relative!r} needs a containing graph", "Choose a root with a default without inputs.")
    return {"root": relative, "default": interface["default"], "configurations": configurations}


def _choice(row, roots, field):
    allowed = row["allowed"]
    if type(allowed) is not list or not 1 <= len(allowed) <= MAX_ROOTS + 1:
        _reject(field + ".allowed", "invalid choice list",
                f"List 1 to {MAX_ROOTS + 1} distinct graph keys, including the default.")
    seen = set()
    for index, key in enumerate(allowed):
        if type(key) is not str or key not in roots or key in seen:
            _reject(f"{field}.allowed[{index}]", f"unknown or repeated graph {key!r}",
                    f"List each declared graph or {RASTER} at most once.")
        seen.add(key)
    default = row["default"]
    _fields(default, {"graph", "configuration"}, field + ".default")
    key = default["graph"]
    if key not in allowed:
        _reject(field + ".default.graph", f"{key!r} is unavailable", "Choose a graph from this allowed list.")
    _configuration(roots[key], default["configuration"], field + ".default.configuration")


def _configuration(info, name, field):
    if name not in info["configurations"]:
        _reject(field, f"{name!r} is not a root configuration", f"Choose one of {info['configurations']}.")


def _builtin():
    return {RASTER: {"root": None, "default": "Default", "configurations": ["Default"]}}


def _validate(root, data):
    if len(data) > MAX_BYTES:
        _reject("document", f"exceeds {MAX_BYTES} bytes", "Reduce the bindings file size.")
    try:
        document = render_graph_build.document(data, FILE_NAME)
    except ToolingError as error:
        _reject("document", error.message, "Correct the UTF-8 JSON and remove duplicate keys.")
    _fields(document, {"version", "graphs", "shared", "targets"}, "document")
    if type(document["version"]) is not int or document["version"] != VERSION:
        _reject("version", f"unsupported version {document['version']!r}", f"Use binding format version {VERSION}.")
    graphs = document["graphs"]
    targets = document["targets"]
    if type(graphs) is not dict or len(graphs) > MAX_ROOTS:
        _reject("graphs", "invalid root map", f"Provide an object with at most {MAX_ROOTS} roots.")
    if type(targets) is not list or len(targets) > MAX_TARGETS:
        _reject("targets", "invalid target list", f"Provide an array with at most {MAX_TARGETS} targets.")

    roots = _builtin()
    keys = set()
    paths = set()
    for key, relative in graphs.items():
        if not render_graph.IDENTIFIER.fullmatch(key) or key.casefold() in keys:
            _reject("graphs", f"invalid or ambiguous key {key!r}",
                    "Choose a unique graph identifier starting with a letter, using 1 to 63 ASCII letters, digits, - or _.")
        keys.add(key.casefold())
        field = "graphs." + key
        roots[key] = _root_info(root, relative, field)
        if _portable(relative) in paths:
            _reject(field, f"duplicate root {relative!r}", "Share the existing key instead of adding an alias.")
        paths.add(_portable(relative))

    _fields(document["shared"], {"allowed", "default"}, "shared")
    _choice(document["shared"], roots, "shared")
    rows = {}
    for index, row in enumerate(targets):
        field = f"targets[{index}]"
        if type(row) is not dict or len(row.keys() & TARGET_SUFFIX.keys()) != 1:
            _reject(field, "invalid target kind", "Specify exactly one world or scene path.")
        kind = "world" if "world" in row else "scene"
        _fields(row, {kind, "allowed", "default"}, field)
        relative = row[kind]
        _reference(root, relative, field + "." + kind, kind=kind)
        if (kind, relative) in rows:
            _reject(field, f"repeated {kind} {relative!r}", "Merge its choices into a single row.")
        _choice(row, roots, field)
        rows[kind, relative] = row
    return document, roots, rows


def _project(directory):
    if not directory:
        _reject("project", "missing project directory", "Choose the existing project root.")
    try:
        root = Path(directory).resolve(strict=True)
        if root.is_dir():
            return root
    except (OSError, RuntimeError, ValueError):
        pass
    _reject("project", f"invalid project directory {directory!r}", "Choose the existing project root.")


def _file(root):
    info = _entry(root, FILE_NAME, "document", optional=True)
    if info is not None and (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1):
        _reject("document", "invalid bindings file", "Use one regular file without hard links.")
    return root / FILE_NAME if info is not None else None


def _read(path):
    try:
        with path.open("rb") as stream:
            return stream.read(MAX_BYTES + 1)
    except OSError as error:
        _reject("document", f"cannot read ({error})", "Check read access and retry.")


def _load(root):
    path = _file(root)
    if path is None:
        return None
    return _validate(root, _read(path))


def project_root(directory):
    """The resolved project directory, or a RenderGraphBinding error naming the repair."""
    return _project(directory)


def load_revision(root):
    """Load the policy once with the SHA-256 of the exact bytes validated.

    The revision is None for a legacy project without a bindings file. A cook freezes this
    pair and compares a second load at publication, so an edit during the cook is detected.
    """
    path = _file(root)
    if path is None:
        return load_policy(root), None
    data = _read(path)
    return _validate(root, data), hashlib.sha256(data).hexdigest()


def check_target(root, kind, relative):
    """Check that a World or scene target is a regular project file spelled as on disk."""
    if kind not in TARGET_SUFFIX:
        _reject("target", f"unknown kind {kind!r}", "Choose world or scene.")
    _reference(root, relative, kind, kind=kind)


def list_targets(root):
    """Project Worlds and scene sources by kind, sorted, and whether the bounded walk stopped early."""
    return _targets(root)


def read(directory):
    """Return a fully checked document, or None only for legacy projects without a file."""
    loaded = _load(_project(directory))
    return None if loaded is None else loaded[0]


def save(directory, data):
    """Validate a bounded UTF-8 draft and atomically publish canonical bytes only on success."""
    root = _project(directory)
    document, _, _ = _validate(root, data)
    encoded = (json.dumps(document, sort_keys=True, ensure_ascii=False, separators=(",", ":")) + "\n").encode()
    if len(encoded) > MAX_BYTES:
        _reject("document", "canonical file too large", f"Reduce the saved file to {MAX_BYTES} bytes.")
    _file(root)
    try:
        render_graph_build.atomic(root / FILE_NAME, encoded)
    except OSError as error:
        _reject("document", f"cannot save ({error})", "Check project write access and retry.")
    return document


def _legacy(root):
    # Match ResolveProjectRenderGraph: Main first, then named packages, then engine.
    # An unrelated broken package must not prevent using an existing project.
    paths = []
    try:
        if _entry(root, "graphs", "graphs", optional=True) is not None:
            with os.scandir(root / "graphs") as entries:
                for entry in entries:
                    if entry.name.startswith(".") or not entry.is_dir(follow_symlinks=False):
                        continue
                    if (Path(entry.path) / ROOT_NAME).is_file():
                        paths.append(entry.name)
                        if len(paths) > MAX_ROOTS:
                            _reject("graphs", "too many discovered roots", "Declare the roots in ludus.rendering.json.")
    except OSError as error:
        _reject("graphs", f"cannot list project packages ({error})", "Check read access to graphs/.")
    paths.sort(key=lambda name: (name != "Main", name))
    return [f"graphs/{name}/{ROOT_NAME}" for name in paths] or [RASTER]


def resolve(directory, kind, target, *, graph=None, configuration=None):
    """Resolve one explicit project target without reading editor state or modifying sources."""
    root = _project(directory)
    return resolve_target(root, None, kind, target, graph=graph, configuration=configuration)


def load_policy(root):
    """Snapshot declared choices or discover legacy keys once for a multi-target lookup."""
    loaded = _load(root)
    if loaded is not None:
        return loaded
    allowed = _legacy(root)
    return {"shared": {"allowed": allowed, "default": {"graph": allowed[0]}}}, _builtin(), None


def project_graph(root, policy, key):
    """Check graph identity without granting any target access. Cache legacy interfaces on demand."""
    document, roots, rows = policy
    if rows is None and key not in roots and key in document["shared"]["allowed"]:
        roots[key] = _root_info(root, key, "request.graph")
    if key not in roots:
        _reject("request.graph", f"unknown graph {key!r}", "Choose a declared or discovered project graph.")
    return roots[key]


def resolve_target(root, policy, kind, target, *, graph=None, configuration=None):
    """Resolve against one previously loaded project policy when checking multiple targets."""
    if kind not in TARGET_SUFFIX:
        _reject("target", f"unknown kind {kind!r}", "Choose world or scene.")
    _reference(root, target, kind, kind=kind)
    if policy is None:
        policy = load_policy(root)
    document, _, rows = policy
    row = None if rows is None else rows.get((kind, target))
    source = "legacy" if rows is None else "shared" if row is None else "target"
    choice = document["shared"] if row is None else row
    allowed = choice["allowed"]
    default = choice["default"]

    key = default["graph"] if graph is None else graph
    if key not in allowed:
        _reject("request.graph", f"{key!r} is unavailable for {target!r}",
                "Choose an allowed graph or edit the target's bindings.")
    info = project_graph(root, policy, key)
    if configuration is None:
        configuration = info["default"]
        if key == default["graph"] and "configuration" in default:
            configuration = default["configuration"]
    _configuration(info, configuration, "request.configuration")
    return {"version": VERSION, "source": source, "target": {kind: target}, "allowed": allowed,
            "default": default, "graph": key, "root": info["root"], "configuration": configuration,
            "configurations": info["configurations"]}


MAX_PROJECT_FILES = 4096
MAX_PROJECT_DEPTH = 12
# Folders the Editor and build own; they never hold authored Worlds or scene sources.
SKIPPED_FOLDERS = {"out", "build", "node_modules"}


def _key(name, used):
    """Derive a stable graph key from a package folder name for first setup."""
    letters = "".join(character if character.isascii() and (character.isalnum() or character in "_-") else "-"
                      for character in name).strip("-_").lower()
    while "--" in letters:
        letters = letters.replace("--", "-")
    if not letters or not letters[0].isalpha():
        letters = "graph-" + letters if letters else "graph"
    letters = letters[:63].rstrip("-_")
    key = letters
    suffix = 2
    while key.casefold() in used:
        tail = f"-{suffix}"
        key = letters[:63 - len(tail)] + tail
        suffix += 1
    used.add(key.casefold())
    return key


def _lenient_root(root, relative, field):
    try:
        return _root_info(root, relative, field)
    except ToolingError as error:
        return {"root": relative, "error": error.message}


def _targets(root):
    """Bounded list of project Worlds and scene sources, project-relative and sorted."""
    found = {"world": [], "scene": []}
    count = 0
    pending = [(root, "", 0)]
    while pending:
        directory, prefix, depth = pending.pop()
        try:
            with os.scandir(directory) as entries:
                listed = sorted(entries, key=lambda entry: entry.name)
        except OSError:
            continue
        for entry in listed:
            if entry.name.startswith(".") or entry.is_symlink():
                continue
            relative = prefix + entry.name
            if entry.is_dir(follow_symlinks=False):
                if depth < MAX_PROJECT_DEPTH and not (depth == 0 and entry.name in SKIPPED_FOLDERS):
                    pending.append((Path(entry.path), relative + "/", depth + 1))
                continue
            for kind, suffix in TARGET_SUFFIX.items():
                if entry.name.endswith(suffix) and entry.name != suffix:
                    count += 1
                    if count > MAX_PROJECT_FILES:
                        return found, True
                    found[kind].append(relative)
    for paths in found.values():
        paths.sort()
    return found, False


def describe(directory):
    """Return what an editor needs to author bindings without writing anything.

    Reports the saved document or its first validation error (with the parsed draft when it is still a JSON
    object), each declared and discovered root's configurations, the project's Worlds and scene sources, and a
    first-setup proposal that keeps today's discovery default.
    """
    root = _project(directory)
    candidates = []
    used = set()
    for relative in _legacy(root):
        if relative == RASTER:
            continue
        candidate = _lenient_root(root, relative, "graphs")
        candidate["key"] = _key(relative.split("/")[-2], used)
        candidates.append(candidate)
    targets, truncated = _targets(root)
    result = {"version": VERSION, "file": FILE_NAME, "present": False, "document": None, "error": None,
              "roots": {RASTER: _builtin()[RASTER]}, "candidates": candidates, "worlds": targets["world"],
              "scenes": targets["scene"], "truncated": truncated}
    usable = [candidate for candidate in candidates if "error" not in candidate]
    default = usable[0] if usable else None
    result["proposal"] = {
        "version": VERSION,
        "graphs": {candidate["key"]: candidate["root"] for candidate in usable},
        "shared": {"allowed": [candidate["key"] for candidate in usable] or [RASTER],
                   "default": {"graph": default["key"] if default else RASTER,
                               "configuration": default["default"] if default else "Default"}},
        "targets": []}
    try:
        path = _file(root)
    except ToolingError as error:
        result["present"] = True
        result["error"] = {"field": error.location["field"], "message": error.message}
        return result
    if path is None:
        return result
    result["present"] = True
    try:
        with path.open("rb") as stream:
            data = stream.read(MAX_BYTES + 1)
    except OSError as error:
        result["error"] = {"field": "document", "message": f"{FILE_NAME} document: cannot read ({error}). "
                                                           "Check read access and retry."}
        return result
    try:
        document, roots, _ = _validate(root, data)
        result["document"] = document
        result["roots"].update({key: info for key, info in roots.items() if key != RASTER})
    except ToolingError as error:
        result["error"] = {"field": error.location["field"], "message": error.message}
        try:
            draft = render_graph_build.document(data, FILE_NAME) if len(data) <= MAX_BYTES else None
        except ToolingError:
            draft = None
        if type(draft) is dict:
            result["document"] = draft
            graphs = draft.get("graphs")
            if type(graphs) is dict:
                for key, relative in list(graphs.items())[:MAX_ROOTS]:
                    if type(key) is str and type(relative) is str and key != RASTER:
                        result["roots"][key] = _lenient_root(root, relative, "graphs." + key)
    return result
