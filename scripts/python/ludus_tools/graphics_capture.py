"""Export and verify a native GPU capture with producer-bound evidence.

Bundle identity is derived from captured bytes, never from the logical names in
the producer's mutable project. A receipt attests which evidence the producer
associated with that frame. Verification checks that association and integrity;
it cannot establish native replay or the debugger's stepping capabilities.
"""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import subprocess
import sys

from .errors import ToolingError

BUNDLE_NAME = "bundle.json"
MANIFEST_NAME = "capture.manifest.json"
RECEIPT_NAME = "producer.json"
BUNDLE_FORMAT = "ludus-graphics-capture-bundle"
RECEIPT_FORMAT = "ludus-graphics-capture-evidence"
VERSION = 1
MAX_JSON_BYTES = 1024 * 1024
MAX_FILES = 4096
MAX_BYTES = 16 * 1024 ** 3
MAX_PATH_COMPONENTS = 64
COPY_BYTES = 1024 * 1024
LAUNCH_TIMEOUT_SECONDS = 600
NATIVE_FORMATS = {
    ("Metal", "Metal"): ".gputrace",
    ("Vulkan", "RenderDoc"): ".renderdoc",
    ("Direct3D12", "RenderDoc"): ".renderdoc",
}
FILE_KINDS = {"artifact", "debug", "source", "world", "graph", "resource", "output", "recipe", "diagnostic"}
SHA256 = re.compile(r"[0-9a-f]{64}\Z")


def require(condition, code, message):
    if not condition:
        raise ToolingError("GraphicsCapture" + code, message)


def encode(value):
    return (json.dumps(value, sort_keys=True, separators=(",", ":"), allow_nan=False) + "\n").encode("utf-8")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def load_document(path):
    require(path.is_file() and not path.is_symlink(), "Missing", f"Missing regular file {path}.")
    with path.open("rb") as stream:
        data = stream.read(MAX_JSON_BYTES + 1)
    require(len(data) <= MAX_JSON_BYTES, "Limit", f"JSON byte limit exceeded by {path}.")

    def unique(pairs):
        result = {}
        for key, value in pairs:
            require(key not in result, "Schema", f"Duplicate JSON member {key!r} in {path}.")
            result[key] = value
        return result

    def reject_constant(value):
        require(False, "Schema", f"Invalid JSON constant {value} in {path}.")

    try:
        value = json.loads(data.decode("utf-8"), object_pairs_hook=unique, parse_constant=reject_constant)
    except (ValueError, RecursionError) as error:
        raise ToolingError("GraphicsCaptureSchema", f"Invalid JSON in {path}: {error}") from error
    require(type(value) is dict, "Schema", f"Expected a JSON object in {path}.")
    return data, value


def relative_path(value):
    require(type(value) is str and value and not any(c in value for c in '\\:<>"|?*'),
            "Path", f"Expected a portable relative path, got {value!r}.")
    path = PurePosixPath(value)
    require(not path.is_absolute() and 0 < len(path.parts) <= MAX_PATH_COMPONENTS and path.as_posix() == value and
            all(part != ".." and not part.endswith((".", " ")) and
                not any(ord(c) < 32 for c in part) for part in path.parts),
            "Path", f"Expected a portable relative path, got {value!r}.")
    return path


def read_native_manifest(path):
    data, manifest = load_document(path)
    require(manifest.get("format") == "ludus-graphics-capture" and
            type(manifest.get("version")) is int and manifest["version"] in (1, 2, 3, 4),
            "Schema", "Expected a Ludus native capture manifest (version 1, 2, 3 or 4).")
    for field in ("session", "request", "capturedFrame"):
        require(type(manifest.get(field)) is int and manifest[field] > 0, "Schema",
                f"The native manifest has no valid {field}.")
    requested = manifest.get("requestedFrame")
    require(type(requested) is int and 0 <= requested < manifest["capturedFrame"], "Schema",
            "The captured frame must follow the requested frame.")
    artifact = relative_path(manifest.get("artifact"))
    tool = manifest.get("tool")
    backend = manifest.get("backend")
    suffix = NATIVE_FORMATS.get((backend, tool)) if type(tool) is str and type(backend) is str else None
    require(suffix is not None and len(artifact.parts) == 1 and artifact.suffix == suffix,
            "Schema", "The native artifact does not match a supported capture adapter.")
    return data, manifest, artifact


def launch(destination, program, *, tool):
    """Run one opting-in SDK application and locate its published capture manifest."""
    require(program, "Launch", "Supply the capture-aware executable after the output directory.")
    require(tool != "metal" or sys.platform == "darwin", "Launch", "Metal capture startup requires macOS.")
    destination = destination.absolute()
    require(not destination.exists() and not destination.is_symlink(), "Destination",
            f"Capture destination already exists: {destination}. Choose a fresh directory.")
    destination.mkdir()
    environment = os.environ.copy()
    if tool == "metal":
        environment["MTL_CAPTURE_ENABLED"] = "1"
    try:
        finished = subprocess.run([*program, "--capture-next-frame", str(destination)], env=environment,
                                  timeout=LAUNCH_TIMEOUT_SECONDS, stdout=sys.stderr, check=False)
    except subprocess.TimeoutExpired as error:
        raise ToolingError("GraphicsCaptureLaunch", f"Capture producer timed out. Inspect {destination}.") from error
    except OSError as error:
        raise ToolingError("GraphicsCaptureLaunch", f"Could not launch the capture producer: {error}") from error
    require(finished.returncode == 0, "Launch",
            f"Capture producer exited with {finished.returncode}. Inspect its output and {destination}.")
    manifests = list(destination.glob("*.manifest.json"))
    require(len(manifests) == 1, "Launch",
            f"Expected one completed capture manifest in {destination}, found {len(manifests)}.")
    _, native, artifact = read_native_manifest(manifests[0])
    require(tool != "metal" or native["tool"] == "Metal", "Mismatch", "The producer captured with a different tool.")
    scan_native(destination / artifact, native["tool"])
    return manifests[0]


class Inventory:
    """Hash streamed regular files while optionally copying them into an export."""

    def __init__(self):
        self.entries = {}
        self.folded = set()
        self.bytes = 0

    def add(self, name):
        relative_path(name)
        folded = name.casefold()
        require(folded not in self.folded, "Path", f"Duplicate portable path {name}.")
        require(len(self.folded) < MAX_FILES, "Limit", "Capture bundle entry limit exceeded.")
        self.folded.add(folded)

    def file(self, source, name, destination=None):
        self.add(name)
        require(stat.S_ISREG(source.lstat().st_mode), "Path", f"Expected a regular file at {source}.")
        checksum = hashlib.sha256()
        size = 0

        def consume(stream, output=None):
            nonlocal size
            while chunk := stream.read(COPY_BYTES):
                size += len(chunk)
                require(size + self.bytes <= MAX_BYTES, "Limit", "Capture bundle byte limit exceeded.")
                checksum.update(chunk)
                if output is not None:
                    output.write(chunk)

        with source.open("rb") as stream:
            if destination is None:
                consume(stream)
            else:
                destination.parent.mkdir(parents=True, exist_ok=True)
                with destination.open("xb") as output:
                    consume(stream, output)
        self.bytes += size
        self.entries[name] = {"sha256": checksum.hexdigest(), "bytes": size}

    def native_alias(self, source, name, destination):
        self.add(name)
        target = os.readlink(source)
        sibling = relative_path(target)
        require(len(sibling.parts) == 1 and (source.parent / sibling).is_file() and
                not (source.parent / sibling).is_symlink(), 'Path',
                f'Metal trace alias {name} must name a regular file beside it.')
        self.entries[name] = {'alias': target}
        if destination is not None:
            destination.symlink_to(target)

    def directory(self, source, name, destination=None, *, allow_metal_aliases=False):
        self.add(name)
        require(stat.S_ISDIR(source.lstat().st_mode), "Path", f"Expected a directory at {source}.")
        self.entries[name] = None
        if destination is not None:
            destination.mkdir()
        for child in source.iterdir():
            child_name = name + "/" + child.name
            target = destination / child.name if destination is not None else None
            mode = child.lstat().st_mode
            if stat.S_ISDIR(mode):
                self.directory(child, child_name, target, allow_metal_aliases=allow_metal_aliases)
            elif allow_metal_aliases and stat.S_ISLNK(mode):
                self.native_alias(child, child_name, target)
            else:
                self.file(child, child_name, target)


def scan_native(path, tool, destination=None):
    inventory = Inventory()
    require(path.is_dir() and not path.is_symlink(), "Missing", f"Missing native capture directory {path}.")
    inventory.directory(path, path.name, destination, allow_metal_aliases=tool == 'Metal')
    for name, entry in inventory.entries.items():
        if entry and 'alias' in entry:
            sibling = str(PurePosixPath(name).with_name(entry['alias']))
            require(sibling in inventory.entries and 'bytes' in (inventory.entries[sibling] or {}), 'Path',
                    f'Metal trace alias {name} must match the stored filename exactly.')
    require(inventory.bytes > 0, "Missing", "The native capture has no recorded data.")
    if tool == "RenderDoc":
        replays = [name for name, entry in inventory.entries.items()
                   if entry and entry["bytes"] > 0 and name.endswith(".rdc")]
        require(len(replays) == 1, "Schema", "Expected exactly one recorded .rdc in the RenderDoc capture.")
        viewer = replays[0]
    else:
        viewer = path.name
    return inventory, viewer


def capture_binding(manifest_path):
    """Return the pair of hashes a producer receipt binds after native capture finalization."""
    data, native, artifact = read_native_manifest(manifest_path)
    inventory, _ = scan_native(manifest_path.parent / artifact, native["tool"])
    return describe_binding(data, inventory)


def receipt_files(receipt, binding, native):
    require(receipt.get("format") == RECEIPT_FORMAT and type(receipt.get("version")) is int and
            receipt["version"] == VERSION, "Schema", "Expected a version 1 capture producer receipt.")
    require(receipt.get("capture") == binding, "Mismatch", "The producer receipt belongs to a different capture.")
    producer = receipt.get("producer")
    require(type(producer) is dict and all(type(producer.get(field)) is str and producer[field]
            for field in ("role", "revision")), "Schema", "The producer receipt must identify its role and revision.")
    require(native.get("targetRole") in (None, "Unspecified", producer["role"]), "Mismatch",
            "The producer role does not match the native capture target.")
    files = receipt.get("files")
    shaders = receipt.get("shaders")
    require(type(files) is list and len(files) <= MAX_FILES and type(shaders) is list and len(shaders) <= MAX_FILES,
            "Schema", "Expected bounded files and shaders lists in the producer receipt.")
    paths = {}
    for file in files:
        require(type(file) is dict and type(file.get("kind")) is str and file["kind"] in FILE_KINDS and
                type(file.get("sha256")) is str and SHA256.fullmatch(file["sha256"]), "Schema",
                "Every evidence file needs a known kind and a SHA-256 digest.")
        path = relative_path(file.get("path")).as_posix()
        require(path not in paths, "Schema", f"Repeated evidence file {path}.")
        paths[path] = file
    identities = set()
    for shader in shaders:
        require(type(shader) is dict and all(type(shader.get(field)) is str and shader[field]
                for field in ("program", "stage", "entry")), "Schema", "A shader must name its program, stage and entry.")
        identity = (shader["program"], shader["stage"], shader["entry"])
        require(identity not in identities, "Schema", f"Repeated shader identity {identity}.")
        identities.add(identity)
        for kind in ("artifact", "debug", "source"):
            require(kind in shader, "Schema", f"The shader {identity} must declare its {kind} or mark it unavailable.")
            path = shader[kind]
            if path is None and kind != "artifact":
                continue
            require(type(path) is str and path in paths and paths[path]["kind"] == kind, "Schema",
                    f"Shader {identity} has no {kind} file in this receipt.")
    return paths


def evidence_path(root, name):
    path = root
    for part in relative_path(name).parts:
        path = path / part
        require(not path.is_symlink(), "Path", f"Evidence path {name} crosses a symbolic link.")
    require(path.is_file(), "Missing", f"Missing evidence file {name}. Recover the file from the captured generation.")
    return path


def collect_evidence(root, files, destination=None):
    inventory = Inventory()
    for name, expected in files.items():
        inventory.file(evidence_path(root, name), name, destination / name if destination is not None else None)
        entry = inventory.entries[name]
        require(entry["sha256"] == expected["sha256"], "Mismatch",
                f"{expected['kind'].capitalize()} does not match the captured generation: {name}.")
    return inventory


def verify_evidence_layout(root, files):
    if not files:
        require(not root.exists() and not root.is_symlink(), "Mismatch", "The bundle contains unexpected evidence.")
        return
    expected = set(files)
    for name in files:
        expected.update(parent.as_posix() for parent in PurePosixPath(name).parents if parent != PurePosixPath("."))
    require(len(expected) == len({name.casefold() for name in expected}), "Path", "Evidence paths differ only by case.")
    for item in root.rglob("*"):
        require(item.relative_to(root).as_posix() in expected, "Mismatch", f"Unexpected evidence file {item.name}.")


def describe_binding(data, inventory):
    return {"manifestSha256": digest(data), "artifactSha256": digest(encode(inventory.entries))}


def describe_bundle(data, native, inventory, viewer, receipt_data, attachments):
    require(inventory.bytes + attachments.bytes <= MAX_BYTES and
            len(inventory.entries) + len(attachments.entries) <= MAX_FILES, "Limit", "Capture bundle limit exceeded.")
    binding = describe_binding(data, inventory)
    return {"format": BUNDLE_FORMAT, "version": VERSION, "id": digest(encode(binding)), "capture": binding,
            "native": native, "viewerArtifact": "native/" + viewer, "nativeFiles": inventory.entries,
            "producerSha256": digest(receipt_data) if receipt_data is not None else None,
            "evidenceFiles": attachments.entries, "fileBytes": inventory.bytes + attachments.bytes}


def pack(manifest_path, destination, *, receipt_path=None):
    """Copy only this native artifact and the declared evidence to an exclusive directory."""
    data, native, artifact = read_native_manifest(manifest_path)
    receipt_data, receipt = load_document(receipt_path) if receipt_path is not None else (None, None)
    require(not destination.exists() and not destination.is_symlink(), "Destination",
            f"Bundle destination already exists: {destination}. Choose a fresh directory.")
    source = manifest_path.parent / artifact
    require(not destination.resolve().is_relative_to(source.resolve()), "Destination",
            "Choose a bundle destination outside the native capture directory.")
    destination.mkdir()
    is_complete = False
    try:
        (destination / "native").mkdir()
        inventory, viewer = scan_native(source, native["tool"], destination / "native" / artifact)
        attachments = Inventory()
        if receipt is not None:
            files = receipt_files(receipt, describe_binding(data, inventory), native)
            attachments = collect_evidence(receipt_path.parent, files, destination / "evidence")
            verify_evidence_layout(destination / "evidence", files)
            (destination / RECEIPT_NAME).write_bytes(receipt_data)
        bundle = describe_bundle(data, native, inventory, viewer, receipt_data, attachments)
        payload = encode(bundle)
        require(len(payload) <= MAX_JSON_BYTES, "Limit", "Capture bundle inventory exceeds the JSON byte limit.")
        (destination / MANIFEST_NAME).write_bytes(data)
        pending = destination / ".bundle.pending"
        pending.write_bytes(payload)
        pending.rename(destination / BUNDLE_NAME)
        is_complete = True
        return summarize(bundle, receipt)
    finally:
        if not is_complete:
            shutil.rmtree(destination)


def verify(root):
    """Resolve only the detached bundle's files and return its verified native viewer path."""
    _, saved = load_document(root / BUNDLE_NAME)
    require(saved.get("format") == BUNDLE_FORMAT and type(saved.get("version")) is int and saved["version"] == VERSION,
            "Schema", "Expected a version 1 Ludus capture bundle.")
    data, native, artifact = read_native_manifest(root / MANIFEST_NAME)
    require(not (root / "native").is_symlink(), "Path", "The native directory cannot be a symbolic link.")
    inventory, viewer = scan_native(root / "native" / artifact, native["tool"])
    require({path.name for path in (root / "native").iterdir()} == {artifact.name}, "Mismatch",
            "Unexpected files beside the recorded native artifact.")
    binding = describe_binding(data, inventory)
    require(saved.get("capture") == binding, "Mismatch", "The detached native artifact or manifest has changed.")
    receipt_data, receipt = None, None
    files = {}
    attachments = Inventory()
    if saved.get("producerSha256") is not None:
        receipt_data, receipt = load_document(root / RECEIPT_NAME)
        require(digest(receipt_data) == saved["producerSha256"], "Mismatch",
                "The detached producer receipt has changed.")
        files = receipt_files(receipt, binding, native)
        require(not (root / "evidence").is_symlink(), "Path", "The evidence directory cannot be a symbolic link.")
        attachments = collect_evidence(root / "evidence", files)
    verify_evidence_layout(root / "evidence", files)
    expected = {BUNDLE_NAME, MANIFEST_NAME, "native"}
    if receipt is not None:
        expected.add(RECEIPT_NAME)
    if files:
        expected.add("evidence")
    require({path.name for path in root.iterdir()} == expected, "Mismatch",
            "Unexpected files in the capture bundle root.")
    actual = describe_bundle(data, native, inventory, viewer, receipt_data, attachments)
    require(encode(saved) == encode(actual), "Mismatch", "The detached bundle inventory has changed.")
    return summarize(actual, receipt)


def summarize(bundle, receipt):
    shaders = [] if receipt is None else [{**shader, "artifactSha256":
               bundle["evidenceFiles"][shader["artifact"]]["sha256"]} for shader in receipt["shaders"]]
    return {"id": bundle["id"], "capture": bundle["native"], "viewerArtifact": bundle["viewerArtifact"],
            "fileBytes": bundle["fileBytes"], "producer": receipt["producer"] if receipt is not None else None,
            "producerReceiptSha256": bundle["producerSha256"],
            "mapping": "producer-recorded" if any(shader["source"] or shader["debug"] for shader in shaders)
                       else "unavailable", "shaders": shaders}
