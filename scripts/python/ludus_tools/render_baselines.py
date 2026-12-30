"""RV5: Save, reopen, verify and compare versioned render-variable result baselines.

A baseline is an immutable JSON record stored under ``<project>/render_baselines/<name>.luresult.json``
with portable project-relative paths, typed scalar or vector values, units, provenance,
physical input and sampling-domain fingerprints, optional capture comparison linkage
(``comparison.json`` v1/v2), uncertainty, tolerances and a canonical SHA-256 integrity digest.

Both the desktop Editor and the headless ``ludus render-graph`` CLI call this module so
interactive comparisons, offline replays and automated checks share one comparator.
Never serializes live contexts or device handles, never promotes a replay to a baseline,
and never mutates a baseline during comparison or replay.
"""
from __future__ import annotations

from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path, PurePosixPath
import re
import tempfile

from .errors import CONFLICT, DIGEST_MISMATCH, ToolingError

FORMAT = "ludus-render-result-baseline"
COMPARISON_FORMAT = "ludus-render-result-comparison"
VERSION = 1
BASELINES_DIRECTORY = "render_baselines"
FILE_SUFFIX = ".luresult.json"

MAX_FILE_BYTES = 1024 * 1024
MAX_BASELINES = 256
MAX_FIELDS = 128
MAX_COMPONENTS = 16
MAX_TEXT_BYTES = 512
MAX_NOTE_BYTES = 4096
MAX_NAME_LENGTH = 64
MAX_EXTRA_ENTRIES = 64
MAX_METHOD_ALLOWLIST = 32
MAX_JSON_DEPTH = 16

ZERO_DENOMINATOR_EPSILON = 1e-12
DEFAULT_SCHEMA_REVISION = 1

NAME_PATTERN = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,63}\Z")
ID_PATTERN = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.:/-]{0,127}\Z")
SHA256_PATTERN = re.compile(r"[0-9a-f]{64}\Z")
NUMERIC_TYPES = frozenset(("Int8", "Int16", "Int32", "Int64", "UInt8", "UInt16", "UInt32", "UInt64",
                           "Float32", "Float64"))
SCALAR_TYPES = NUMERIC_TYPES | frozenset(("Boolean",))
FORBIDDEN_KEYS = frozenset((
    "deviceHandle", "liveContext", "sessionPtr", "commandBuffer", "commandQueue",
    "rhiDevice", "surfaceHandle", "swapchainHandle", "nativeHandle", "contextPtr",
    "gpuPointer", "rawPointer",
))
NON_COMPLETED_STATES = frozenset(("Unset", "Pending", "Failed", "Blocked"))
RECORD_KEYS = frozenset((
    "format", "version", "id", "name", "label", "note", "createdAt",
    "schemaRevision", "method", "provenance", "captureComparison",
    "inputs", "fields", "integrity",
))
METHOD_KEYS = frozenset(("id", "revision", "label"))
PROVENANCE_KEYS = frozenset((
    "targetKind", "target", "graph", "configuration", "eventId", "source",
    "planDigest", "frame", "render", "revision", "generation", "sample",
    "epoch", "isReplay", "isStale", "state",
))
CAPTURE_LINK_KEYS = frozenset((
    "manifest", "manifestSha256", "schemaVersion", "captureId",
    "baselineKind", "worldSha256", "graphDigest",
))
INPUT_KEYS = frozenset((
    "sceneFingerprint", "domainFingerprint", "wavelengthNm", "polarization",
    "receiverExtent", "quadrature", "sampleCount", "seed", "extra",
))
FIELD_KEYS = frozenset((
    "id", "label", "type", "unit", "value", "uncertainty", "uncertaintyUnresolved",
    "absoluteTolerance", "relativeTolerance", "minimumDenominator",
))
OVERRIDE_KEYS = frozenset(("absoluteTolerance", "relativeTolerance", "minimumDenominator"))
INTEGRITY_KEYS = frozenset(("contentSha256",))

INVALID_BASELINE = "InvalidBaseline"
CORRUPT_BASELINE = "CorruptBaseline"
INCOMPATIBLE_BASELINE = "IncompatibleBaseline"


def _reject(code: str, message: str, repair: str = "") -> None:
    full = f"{message} {repair}".strip() if repair else message
    raise ToolingError(code, full)


def _encode_canonical(value: object) -> bytes:
    return json.dumps(value, sort_keys=True, separators=(",", ":"), allow_nan=False,
                      ensure_ascii=False).encode("utf-8")


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _content_digest(record: dict) -> str:
    body = {key: value for key, value in record.items() if key != "integrity"}
    return _sha256_bytes(_encode_canonical(body))


def _check_depth_and_forbidden(value: object, path: str, depth: int = 0) -> None:
    if depth > MAX_JSON_DEPTH:
        _reject(INVALID_BASELINE, f"JSON nesting exceeds {MAX_JSON_DEPTH} levels at {path}.",
                "Simplify the baseline record.")
    if isinstance(value, dict):
        for key, child in value.items():
            if key in FORBIDDEN_KEYS:
                _reject(INVALID_BASELINE,
                        f"Forbidden live context or handle key {key!r} at {path}.",
                        "Remove device handles, pointers and live contexts before saving.")
            _check_depth_and_forbidden(child, f"{path}.{key}", depth + 1)
    elif isinstance(value, list):
        for index, child in enumerate(value):
            _check_depth_and_forbidden(child, f"{path}[{index}]", depth + 1)
    elif isinstance(value, float) and not math.isfinite(value):
        _reject(INVALID_BASELINE, f"Nonfinite numeric value at {path}.",
                "Check divisions and NaN/Inf sources, then rerun before saving.")


def _parse_json_bytes(raw: bytes, label: str) -> dict:
    if len(raw) > MAX_FILE_BYTES:
        _reject(INVALID_BASELINE, f"{label} exceeds the {MAX_FILE_BYTES}-byte limit.",
                "Reduce the number of fields or notes.")

    def reject_duplicate_keys(pairs: list[tuple[str, object]]) -> dict:
        result: dict = {}
        for key, value in pairs:
            if key in result:
                _reject(CORRUPT_BASELINE, f"Duplicate JSON key {key!r} in {label}.",
                        "Restore an intact file or save a new baseline.")
            result[key] = value
        return result

    def reject_constant(token: str) -> None:
        _reject(CORRUPT_BASELINE, f"Invalid nonfinite JSON constant {token!r} in {label}.",
                "Replace nonfinite values after checking the producing event.")

    try:
        parsed = json.loads(raw.decode("utf-8"), object_pairs_hook=reject_duplicate_keys,
                            parse_constant=reject_constant)
    except (UnicodeDecodeError, ValueError, RecursionError) as error:
        _reject(CORRUPT_BASELINE, f"Could not parse {label}: {error}.",
                "Restore the file from version control or save a new baseline.")
    if type(parsed) is not dict:
        _reject(CORRUPT_BASELINE, f"{label} must contain a JSON object.",
                "Restore the file or export a valid baseline record.")
    _check_depth_and_forbidden(parsed, label)
    return parsed


def _check_relative_path(value: object, field: str) -> str:
    if type(value) is not str or not value or "\\" in value or ":" in value:
        _reject(INVALID_BASELINE, f"{field} must be a portable project-relative POSIX path.",
                "Use a forward-slash path inside the project without a drive or leading slash.")
    parsed = PurePosixPath(value)
    if (parsed.is_absolute() or parsed.as_posix() != value
            or any(part in ("", ".", "..") or part.endswith((".", " "))
                   or any(ord(ch) < 32 for ch in part) for part in parsed.parts)):
        _reject(INVALID_BASELINE, f"{field} must be a normalized relative path inside the project.",
                "Remove '..' segments, trailing spaces or absolute prefixes.")
    return value


def _check_safe_inside_root(root: Path, relative: str) -> Path:
    parsed = PurePosixPath(relative)
    current = root
    for part in parsed.parts:
        current = current / part
        if current.is_symlink():
            _reject(INVALID_BASELINE, f"Path {relative!r} crosses a symbolic link.",
                    "Store baselines and comparison manifests directly inside the project.")
    resolved_root = root.resolve()
    resolved = current.resolve()
    try:
        resolved.relative_to(resolved_root)
    except ValueError:
        _reject(INVALID_BASELINE, f"Path {relative!r} escapes the project root.",
                "Keep referenced files inside the project directory.")
    return current


def validate_name(name: object) -> str:
    if type(name) is not str or not NAME_PATTERN.fullmatch(name) or ".." in name:
        _reject(INVALID_BASELINE,
                f"Invalid baseline name {name!r}.",
                f"Use 1..{MAX_NAME_LENGTH} ASCII letters, digits, '.', '_' or '-', starting with a letter or digit.")
    if len(name) > MAX_NAME_LENGTH:
        _reject(INVALID_BASELINE, f"Baseline name exceeds {MAX_NAME_LENGTH} characters.",
                "Shorten the baseline name.")
    return name


def _check_text(value: object, field: str, *, allow_empty: bool = True, max_bytes: int = MAX_TEXT_BYTES) -> str:
    if type(value) is not str:
        _reject(INVALID_BASELINE, f"{field} must be text.", "Provide a UTF-8 string.")
    if not allow_empty and not value.strip():
        _reject(INVALID_BASELINE, f"{field} must not be empty.", "Supply a readable value.")
    if len(value.encode("utf-8")) > max_bytes:
        _reject(INVALID_BASELINE, f"{field} exceeds {max_bytes} UTF-8 bytes.", "Shorten the text.")
    if any(ord(ch) < 32 and ch not in ("\n", "\t") for ch in value):
        _reject(INVALID_BASELINE, f"{field} contains control characters.", "Remove control characters.")
    return value


def _check_id(value: object, field: str) -> str:
    if type(value) is not str or not ID_PATTERN.fullmatch(value):
        _reject(INVALID_BASELINE, f"Invalid stable identifier at {field}: {value!r}.",
                "Use 1..128 ASCII letters, digits, '.', '_', ':', '/' or '-'.")
    return value


def _check_nonneg_int(value: object, field: str) -> int:
    if type(value) is not int or value < 0:
        _reject(INVALID_BASELINE, f"{field} must be a nonnegative integer.", "Provide a whole number >= 0.")
    return value


def _check_finite_number(value: object, field: str, *, minimum: float | None = None,
                         strictly_positive: bool = False) -> float:
    if type(value) not in (int, float):
        _reject(INVALID_BASELINE, f"{field} must be a finite number.", "Provide a real number.")
    number = float(value)
    if not math.isfinite(number):
        _reject(INVALID_BASELINE, f"{field} is nonfinite.", "Check upstream math before recording this value.")
    if strictly_positive and number <= 0.0:
        _reject(INVALID_BASELINE, f"{field} must be greater than zero.", "Supply a positive threshold or extent.")
    if minimum is not None and number < minimum:
        _reject(INVALID_BASELINE, f"{field} must be >= {minimum}.", "Supply a valid value in range.")
    return number


def _check_optional_sha256(value: object, field: str) -> str:
    if value is None or value == "":
        return ""
    if type(value) is not str or not SHA256_PATTERN.fullmatch(value):
        _reject(INVALID_BASELINE, f"{field} must be a 64-character lowercase SHA-256 hex digest.",
                "Use the SHA-256 digest emitted by the producer or leave empty.")
    return value


def _check_keys(mapping: dict, allowed: frozenset[str], field: str) -> None:
    unknown = sorted(set(mapping) - allowed)
    if unknown:
        _reject(INVALID_BASELINE, f"Unknown member(s) {unknown} in {field}.",
                "Check the schema version and remove unsupported fields.")


def _validate_method(raw: object) -> dict:
    if type(raw) is not dict:
        _reject(INVALID_BASELINE, "method must be an object.", "Record method id and revision.")
    _check_keys(raw, METHOD_KEYS, "method")
    method_id = _check_id(raw.get("id"), "method.id")
    revision = _check_nonneg_int(raw.get("revision", 1), "method.revision")
    label = _check_text(raw.get("label", method_id), "method.label", allow_empty=True)
    return {"id": method_id, "revision": revision, "label": label or method_id}


def _validate_provenance(raw: object) -> dict:
    if type(raw) is not dict:
        _reject(INVALID_BASELINE, "provenance must be an object.", "Include target, graph, event and render identity.")
    _check_keys(raw, PROVENANCE_KEYS, "provenance")
    target_kind = raw.get("targetKind", "World")
    if target_kind not in ("World", "Scene", "Capture", "Offline"):
        _reject(INVALID_BASELINE, f"Unsupported provenance.targetKind {target_kind!r}.",
                "Use World, Scene, Capture or Offline.")
    result: dict = {
        "targetKind": target_kind,
        "target": _check_relative_path(raw["target"], "provenance.target") if raw.get("target") else "",
        "graph": _check_relative_path(raw["graph"], "provenance.graph") if raw.get("graph") else "",
        "configuration": _check_text(raw.get("configuration", ""), "provenance.configuration"),
        "eventId": _check_id(raw["eventId"], "provenance.eventId") if raw.get("eventId") else "",
        "source": _check_relative_path(raw["source"], "provenance.source") if raw.get("source") else "",
        "planDigest": _check_optional_sha256(raw.get("planDigest", ""), "provenance.planDigest"),
        "frame": _check_nonneg_int(raw.get("frame", 0), "provenance.frame"),
        "render": _check_nonneg_int(raw.get("render", 0), "provenance.render"),
        "revision": _check_nonneg_int(raw.get("revision", 0), "provenance.revision"),
        "generation": _check_nonneg_int(raw.get("generation", 0), "provenance.generation"),
        "sample": _check_nonneg_int(raw.get("sample", 0), "provenance.sample"),
        "epoch": _check_nonneg_int(raw.get("epoch", 0), "provenance.epoch"),
        "isReplay": raw.get("isReplay", False),
        "isStale": raw.get("isStale", False),
        "state": _check_text(raw.get("state", "Current"), "provenance.state"),
    }
    if type(result["isReplay"]) is not bool:
        _reject(INVALID_BASELINE, "provenance.isReplay must be a boolean.")
    if type(result["isStale"]) is not bool:
        _reject(INVALID_BASELINE, "provenance.isStale must be a boolean.")
    return result


def _validate_capture_link(raw: object) -> dict | None:
    if raw is None:
        return None
    if type(raw) is not dict:
        _reject(INVALID_BASELINE, "captureComparison must be an object or null.")
    _check_keys(raw, CAPTURE_LINK_KEYS, "captureComparison")
    manifest = _check_relative_path(raw.get("manifest"), "captureComparison.manifest")
    manifest_sha = raw.get("manifestSha256")
    if type(manifest_sha) is not str or not SHA256_PATTERN.fullmatch(manifest_sha):
        _reject(INVALID_BASELINE, "captureComparison.manifestSha256 must be a 64-character SHA-256 hex digest.",
                "Let save-baseline compute the manifest digest from the file.")
    schema_version = raw.get("schemaVersion", 1)
    if type(schema_version) is not int or schema_version < 1:
        _reject(INVALID_BASELINE, "captureComparison.schemaVersion must be a positive integer.")
    return {
        "manifest": manifest,
        "manifestSha256": manifest_sha,
        "schemaVersion": schema_version,
        "captureId": _check_text(raw.get("captureId", ""), "captureComparison.captureId"),
        "baselineKind": _check_text(raw.get("baselineKind", ""), "captureComparison.baselineKind"),
        "worldSha256": _check_optional_sha256(raw.get("worldSha256", ""), "captureComparison.worldSha256"),
        "graphDigest": _check_optional_sha256(raw.get("graphDigest", ""), "captureComparison.graphDigest"),
    }


def _validate_inputs(raw: object) -> dict:
    if raw is None:
        raw = {}
    if type(raw) is not dict:
        _reject(INVALID_BASELINE, "inputs must be an object.")
    _check_keys(raw, INPUT_KEYS, "inputs")
    extent_raw = raw.get("receiverExtent")
    extent: list[float] | None = None
    if extent_raw is not None:
        if type(extent_raw) is not list or not (1 <= len(extent_raw) <= 3):
            _reject(INVALID_BASELINE, "inputs.receiverExtent must have 1 to 3 positive numbers.",
                    "Record receiver dimensions in consistent units.")
        extent = [_check_finite_number(v, f"inputs.receiverExtent[{i}]", strictly_positive=True)
                  for i, v in enumerate(extent_raw)]
    wavelength_raw = raw.get("wavelengthNm")
    wavelength = (None if wavelength_raw is None
                  else _check_finite_number(wavelength_raw, "inputs.wavelengthNm", strictly_positive=True))
    sample_count_raw = raw.get("sampleCount")
    sample_count = None if sample_count_raw is None else _check_nonneg_int(sample_count_raw, "inputs.sampleCount")
    seed_raw = raw.get("seed")
    seed = None if seed_raw is None else _check_nonneg_int(seed_raw, "inputs.seed")
    extra_raw = raw.get("extra", {})
    if type(extra_raw) is not dict or len(extra_raw) > MAX_EXTRA_ENTRIES:
        _reject(INVALID_BASELINE, f"inputs.extra must be an object with at most {MAX_EXTRA_ENTRIES} entries.")
    extra: dict = {}
    for key, value in sorted(extra_raw.items()):
        _check_id(key, f"inputs.extra.{key}")
        if type(value) in (str, bool, int, float) or value is None:
            if type(value) is float and not math.isfinite(value):
                _reject(INVALID_BASELINE, f"inputs.extra.{key} is nonfinite.")
            extra[key] = value
        else:
            _reject(INVALID_BASELINE, f"inputs.extra.{key} must be a scalar JSON value.")
    return {
        "sceneFingerprint": _check_optional_sha256(raw.get("sceneFingerprint", ""), "inputs.sceneFingerprint"),
        "domainFingerprint": _check_optional_sha256(raw.get("domainFingerprint", ""), "inputs.domainFingerprint"),
        "wavelengthNm": wavelength,
        "polarization": _check_text(raw.get("polarization", ""), "inputs.polarization"),
        "receiverExtent": extent,
        "quadrature": _check_text(raw.get("quadrature", ""), "inputs.quadrature"),
        "sampleCount": sample_count,
        "seed": seed,
        "extra": extra,
    }


def _validate_field(raw: object, index: int, seen_ids: set[str]) -> dict:
    location = f"fields[{index}]"
    if type(raw) is not dict:
        _reject(INVALID_BASELINE, f"{location} must be an object.")
    _check_keys(raw, FIELD_KEYS, location)
    field_id = _check_id(raw.get("id"), f"{location}.id")
    if field_id in seen_ids:
        _reject(INVALID_BASELINE, f"Duplicate field ID {field_id!r} in {location}.",
                "Give each field a unique stable ID.")
    seen_ids.add(field_id)
    label = _check_text(raw.get("label", field_id), f"{location}.label")
    kind = raw.get("type", "Float64")
    is_vector = False
    vector_length = 0
    if type(kind) is str and kind in SCALAR_TYPES:
        scalar_type = kind
    elif type(kind) is dict and set(kind) == {"vector", "length"}:
        scalar_type = kind["vector"]
        vector_length = kind["length"]
        if type(scalar_type) is not str or scalar_type not in NUMERIC_TYPES:
            _reject(INVALID_BASELINE, f"{location}.type.vector must be a numeric scalar type.")
        if type(vector_length) is not int or not (2 <= vector_length <= MAX_COMPONENTS):
            _reject(INVALID_BASELINE, f"{location}.type.length must be in 2..{MAX_COMPONENTS}.")
        is_vector = True
    else:
        _reject(INVALID_BASELINE, f"Unsupported field type at {location}.type: {kind!r}.",
                "Use a scalar type or a numeric vector.")
    unit = _check_text(raw.get("unit", ""), f"{location}.unit")
    if "value" not in raw:
        _reject(INVALID_BASELINE, f"Missing value at {location}.value.",
                "Record a finite value for every field.")
    raw_value = raw["value"]
    if is_vector:
        if type(raw_value) is not list or len(raw_value) != vector_length:
            _reject(INVALID_BASELINE, f"{location}.value must be a list of {vector_length} numbers.")
        value: object = [_check_finite_number(v, f"{location}.value[{i}]") for i, v in enumerate(raw_value)]
    elif scalar_type == "Boolean":
        if type(raw_value) is not bool:
            _reject(INVALID_BASELINE, f"{location}.value must be a boolean.")
        value = raw_value
    else:
        value = _check_finite_number(raw_value, f"{location}.value")
        if scalar_type.startswith(("Int", "UInt")) and type(raw_value) is int:
            value = raw_value
    uncertainty_raw = raw.get("uncertainty")
    uncertainty = (None if uncertainty_raw is None
                   else _check_finite_number(uncertainty_raw, f"{location}.uncertainty", minimum=0.0))
    unresolved = raw.get("uncertaintyUnresolved", False)
    if type(unresolved) is not bool:
        _reject(INVALID_BASELINE, f"{location}.uncertaintyUnresolved must be a boolean.")
    abs_tol_raw = raw.get("absoluteTolerance")
    abs_tol = (None if abs_tol_raw is None
               else _check_finite_number(abs_tol_raw, f"{location}.absoluteTolerance", minimum=0.0))
    rel_tol_raw = raw.get("relativeTolerance")
    rel_tol = (None if rel_tol_raw is None
               else _check_finite_number(rel_tol_raw, f"{location}.relativeTolerance", minimum=0.0))
    min_denom_raw = raw.get("minimumDenominator")
    min_denom = (ZERO_DENOMINATOR_EPSILON if min_denom_raw is None
                 else _check_finite_number(min_denom_raw, f"{location}.minimumDenominator",
                                           strictly_positive=True))
    entry: dict = {
        "id": field_id,
        "label": label or field_id,
        "type": kind,
        "unit": unit,
        "value": value,
        "minimumDenominator": min_denom,
    }
    if uncertainty is not None:
        entry["uncertainty"] = uncertainty
    if unresolved:
        entry["uncertaintyUnresolved"] = True
    if abs_tol is not None:
        entry["absoluteTolerance"] = abs_tol
    if rel_tol is not None:
        entry["relativeTolerance"] = rel_tol
    return entry


def normalize_record(raw: dict, *, require_integrity: bool, label: str = "record") -> dict:
    """Validate and normalize a baseline or candidate record. Rejects corrupt, nonfinite or tampered data."""
    _check_keys(raw, RECORD_KEYS, label)
    if raw.get("format") != FORMAT:
        _reject(INVALID_BASELINE,
                f"Expected format {FORMAT!r} in {label}, got {raw.get('format')!r}.",
                "Export the record with Save as baseline or ludus render-graph save-baseline.")
    if type(raw.get("version")) is not int or raw["version"] != VERSION:
        _reject(INVALID_BASELINE,
                f"Unsupported baseline version {raw.get('version')!r} in {label} (expected {VERSION}).",
                "Re-export the baseline with the current tool version.")
    name = validate_name(raw.get("name"))
    record_id = _check_id(raw.get("id", name), "id")
    display_label = _check_text(raw.get("label", name), "label")
    note = _check_text(raw.get("note", ""), "note", max_bytes=MAX_NOTE_BYTES)
    created_at = _check_text(raw.get("createdAt", ""), "createdAt")
    schema_revision = raw.get("schemaRevision", DEFAULT_SCHEMA_REVISION)
    if type(schema_revision) is not int or schema_revision < 1:
        _reject(INVALID_BASELINE, "schemaRevision must be a positive integer.")
    method = _validate_method(raw.get("method"))
    provenance = _validate_provenance(raw.get("provenance"))
    capture_link = _validate_capture_link(raw.get("captureComparison"))
    inputs = _validate_inputs(raw.get("inputs"))
    fields_raw = raw.get("fields")
    if type(fields_raw) is not list or not (1 <= len(fields_raw) <= MAX_FIELDS):
        _reject(INVALID_BASELINE, f"fields must contain 1 to {MAX_FIELDS} entries.",
                "Select at least one completed result field to save.")
    seen_ids: set[str] = set()
    fields = [_validate_field(item, index, seen_ids) for index, item in enumerate(fields_raw)]
    fields.sort(key=lambda entry: entry["id"])
    normalized: dict = {
        "format": FORMAT,
        "version": VERSION,
        "id": record_id,
        "name": name,
        "label": display_label or name,
        "note": note,
        "createdAt": created_at,
        "schemaRevision": schema_revision,
        "method": method,
        "provenance": provenance,
        "captureComparison": capture_link,
        "inputs": inputs,
        "fields": fields,
    }
    if "integrity" in raw or require_integrity:
        integrity = raw.get("integrity")
        if type(integrity) is not dict:
            _reject(CORRUPT_BASELINE, f"Missing integrity digest in {label}.",
                    "Restore the baseline file or save a new baseline.")
        _check_keys(integrity, INTEGRITY_KEYS, "integrity")
        recorded = integrity.get("contentSha256")
        if type(recorded) is not str or not SHA256_PATTERN.fullmatch(recorded):
            _reject(CORRUPT_BASELINE, f"Invalid integrity digest in {label}.",
                    "Restore the baseline file or save a new baseline.")
        actual = _content_digest(normalized)
        if actual != recorded:
            _reject(DIGEST_MISMATCH,
                    f"Integrity check failed for {label} (expected {recorded[:12]}, got {actual[:12]}).",
                    "The file was modified or corrupted. Restore it from version control or save a new baseline.")
        normalized["integrity"] = {"contentSha256": recorded}
    return normalized


def _link_capture_comparison(project_root: Path, relative: str) -> dict:
    _check_relative_path(relative, "captureComparison.manifest")
    path = _check_safe_inside_root(project_root, relative)
    if not path.is_file():
        _reject(INVALID_BASELINE, f"Capture comparison manifest {relative!r} does not exist in the project.",
                "Choose an existing comparison.json inside the project or leave it blank.")
    raw = path.read_bytes()
    parsed = _parse_json_bytes(raw, relative)
    baseline = parsed.get("baseline")
    if type(baseline) is not dict:
        _reject(INVALID_BASELINE, f"{relative!r} is not a Ludus capture comparison manifest (missing baseline).",
                "Choose a comparison.json written by Compare graphs or a rendering experiment.")
    schema_version = parsed.get("schemaVersion", 1)
    if type(schema_version) is not int or schema_version < 1:
        _reject(INVALID_BASELINE, f"{relative!r} has an invalid schemaVersion.")
    world_sha = ""
    for candidate_key in ("worldSha256", "sceneIdentity", "worldIdentity"):
        value = parsed.get(candidate_key)
        if type(value) is str and SHA256_PATTERN.fullmatch(value):
            world_sha = value
            break
    graph_digest = ""
    for candidate_key in ("graphDigest", "graphIdentity"):
        value = parsed.get(candidate_key)
        if type(value) is str and SHA256_PATTERN.fullmatch(value):
            graph_digest = value
            break
    return {
        "manifest": relative,
        "manifestSha256": _sha256_bytes(raw),
        "schemaVersion": schema_version,
        "captureId": str(parsed.get("captureId", ""))[:MAX_TEXT_BYTES] if type(parsed.get("captureId")) is str else "",
        "baselineKind": str(baseline.get("kind", ""))[:MAX_TEXT_BYTES] if type(baseline.get("kind")) is str else "",
        "worldSha256": world_sha,
        "graphDigest": graph_digest,
    }


def _baseline_path(project_root: Path, name: str) -> Path:
    safe_name = validate_name(name)
    return project_root / BASELINES_DIRECTORY / (safe_name + FILE_SUFFIX)


def save_baseline(project_root: Path | str, payload: dict, *, name: str | None = None,
                  replace: bool = False, capture_manifest: str | None = None) -> dict:
    """Validate and atomically write a frozen baseline record under ``<project>/render_baselines/``."""
    root = Path(project_root)
    if not root.is_dir():
        _reject(INVALID_BASELINE, f"Project directory {str(root)!r} does not exist.",
                "Select an existing project directory.")
    if type(payload) is not dict:
        _reject(INVALID_BASELINE, "Baseline payload must be a JSON object.")
    working = dict(payload)
    if name is not None:
        working["name"] = name
    working.setdefault("format", FORMAT)
    working.setdefault("version", VERSION)
    working.setdefault("createdAt", datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"))
    if capture_manifest:
        working["captureComparison"] = _link_capture_comparison(root, capture_manifest)
    elif type(working.get("captureComparison")) is dict and "manifestSha256" not in working["captureComparison"]:
        manifest_path = working["captureComparison"].get("manifest", "")
        working["captureComparison"] = _link_capture_comparison(root, manifest_path)
    normalized = normalize_record({k: v for k, v in working.items() if k != "integrity"},
                                  require_integrity=False, label=str(working.get("name", "baseline")))
    provenance = normalized["provenance"]
    if provenance["isReplay"]:
        _reject(INVALID_BASELINE, "Cannot save a replay result as a baseline.",
                "Run the event live to produce an accepted result, then save that result as a baseline.")
    if provenance["isStale"]:
        _reject(INVALID_BASELINE, "Cannot save a stale result as a baseline.",
                "Rerun the event after inputs settle before saving.")
    if provenance["state"] in NON_COMPLETED_STATES:
        _reject(INVALID_BASELINE,
                f"Cannot save an incomplete result (state {provenance['state']!r}) as a baseline.",
                "Wait for a completed run, then save as baseline.")
    normalized["integrity"] = {"contentSha256": _content_digest(normalized)}
    relative = f"{BASELINES_DIRECTORY}/{normalized['name']}{FILE_SUFFIX}"
    target = _check_safe_inside_root(root, relative)
    if target.exists() and not replace:
        _reject(CONFLICT, f"A baseline named {normalized['name']!r} already exists.",
                "Choose a new name or confirm replacement explicitly.")
    directory = target.parent
    directory.mkdir(parents=True, exist_ok=True)
    if not target.exists():
        existing = list(directory.glob(f"*{FILE_SUFFIX}"))
        if len(existing) >= MAX_BASELINES:
            _reject(INVALID_BASELINE, f"Baseline directory reached the limit of {MAX_BASELINES} records.",
                    "Remove unused baselines before saving another.")
    encoded = _encode_canonical(normalized) + b"\n"
    temp_path: Path | None = None
    try:
        descriptor, raw_temp = tempfile.mkstemp(prefix=".tmp-", suffix=FILE_SUFFIX, dir=str(directory))
        temp_path = Path(raw_temp)
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(encoded)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temp_path, target)
        temp_path = None
    except OSError as error:
        if temp_path is not None:
            try:
                temp_path.unlink(missing_ok=True)
            except OSError:
                pass
        _reject("OperationFailed",
                f"Could not write baseline {relative!r}: {error}.",
                "Check free disk space and directory permissions; any existing baseline was preserved.")
    return {"path": relative, "baseline": normalized}


def load_baseline(project_root: Path | str | None, reference: str | Path,
                  *, require_integrity: bool = True) -> tuple[str, dict]:
    """Load and verify a baseline or candidate file by baseline name or file path."""
    ref_str = str(reference)
    if project_root is not None and NAME_PATTERN.fullmatch(ref_str) and not Path(ref_str).suffix:
        root = Path(project_root)
        relative = f"{BASELINES_DIRECTORY}/{ref_str}{FILE_SUFFIX}"
        path = _check_safe_inside_root(root, relative)
        display_path = relative
    else:
        path = Path(ref_str)
        if not path.is_absolute() and project_root is not None:
            relative = _check_relative_path(PurePosixPath(ref_str).as_posix(), "path")
            path = _check_safe_inside_root(Path(project_root), relative)
            display_path = relative
        else:
            if path.is_symlink():
                _reject(INVALID_BASELINE, f"Refusing symbolic link {ref_str!r}.",
                        "Pass a regular baseline JSON file.")
            display_path = path.name
    if not path.is_file():
        _reject(INVALID_BASELINE, f"Baseline file {display_path!r} does not exist.",
                "Select an existing baseline or check that the project directory is complete.")
    raw = path.read_bytes()
    parsed = _parse_json_bytes(raw, display_path)
    normalized = normalize_record(parsed, require_integrity=require_integrity, label=display_path)
    return display_path, normalized


def list_baselines(project_root: Path | str) -> list[dict]:
    """List saved baselines under ``<project>/render_baselines/``, reporting corrupt entries explicitly."""
    root = Path(project_root)
    directory = root / BASELINES_DIRECTORY
    if not directory.exists():
        return []
    if directory.is_symlink() or not directory.is_dir():
        _reject(INVALID_BASELINE, f"{BASELINES_DIRECTORY!r} must be a regular directory inside the project.",
                "Restore the render_baselines directory.")
    entries: list[dict] = []
    for path in sorted(directory.glob(f"*{FILE_SUFFIX}")):
        relative = f"{BASELINES_DIRECTORY}/{path.name}"
        try:
            _, record = load_baseline(root, relative, require_integrity=True)
            entries.append({
                "path": relative,
                "name": record["name"],
                "label": record["label"],
                "valid": True,
                "createdAt": record["createdAt"],
                "method": record["method"],
                "eventId": record["provenance"]["eventId"],
                "fieldCount": len(record["fields"]),
                "contentSha256": record["integrity"]["contentSha256"],
                "hasCaptureComparison": record["captureComparison"] is not None,
            })
        except ToolingError as error:
            entries.append({
                "path": relative,
                "name": path.name.removesuffix(FILE_SUFFIX),
                "label": path.name,
                "valid": False,
                "errorCode": error.code,
                "error": error.message,
            })
    return entries


def _is_numeric_type(kind: object) -> bool:
    if type(kind) is str:
        return kind in NUMERIC_TYPES
    return type(kind) is dict and kind.get("vector") in NUMERIC_TYPES


def _is_compatible_type(baseline_type: object, candidate_type: object) -> bool:
    if baseline_type == candidate_type:
        return True
    if _is_numeric_type(baseline_type) and _is_numeric_type(candidate_type):
        if type(baseline_type) is str and type(candidate_type) is str:
            return True
        if type(baseline_type) is dict and type(candidate_type) is dict:
            return baseline_type.get("length") == candidate_type.get("length")
    return False


def _add_difference(differences: list[dict], category: str, field: str,
                    baseline_value: object, candidate_value: object, message: str) -> None:
    differences.append({
        "classification": category,
        "field": field,
        "baseline": baseline_value,
        "candidate": candidate_value,
        "message": message,
    })


def _compare_numeric_scalar(baseline_val: float, candidate_val: float, *,
                            abs_tol: float | None, rel_tol: float | None,
                            min_denom: float, combined_uncertainty: float,
                            uncertainty_unresolved: bool) -> dict:
    signed = candidate_val - baseline_val
    absolute = abs(signed)
    denominator = abs(baseline_val)
    guarded = denominator <= min_denom
    relative = None if guarded else (signed / denominator)
    relative_abs = None if guarded else (absolute / denominator)
    lower_error = max(0.0, absolute - combined_uncertainty)
    upper_error = absolute + combined_uncertainty

    verdict = "Measured"
    reasons: list[str] = []
    if guarded and rel_tol is not None:
        reasons.append(
            f"Reference magnitude {denominator:.3g} is at or below minimum denominator {min_denom:.3g}; "
            "relative check is guarded and cannot pass. Use an absolute tolerance or verify illumination and units.")
    if uncertainty_unresolved and (abs_tol is not None or rel_tol is not None):
        reasons.append("Uncertainty is unresolved; tolerance verdict is inconclusive until bounded.")

    has_tol = abs_tol is not None or rel_tol is not None
    if has_tol:
        failed = False
        inconclusive = uncertainty_unresolved
        if abs_tol is not None:
            if lower_error > abs_tol:
                failed = True
                reasons.append(f"Absolute difference {absolute:.6g} exceeds tolerance {abs_tol:.6g}.")
            elif upper_error > abs_tol:
                inconclusive = True
                reasons.append(
                    f"Absolute difference {absolute:.6g} ± {combined_uncertainty:.6g} straddles tolerance {abs_tol:.6g}.")
        if rel_tol is not None:
            if guarded:
                inconclusive = True
            else:
                if (lower_error / denominator) > rel_tol:
                    failed = True
                    reasons.append(
                        f"Relative difference {relative_abs:.6g} exceeds tolerance {rel_tol:.6g}.")
                elif (upper_error / denominator) > rel_tol:
                    inconclusive = True
                    reasons.append(
                        f"Relative difference {relative_abs:.6g} ± {(combined_uncertainty / denominator):.6g} "
                        f"straddles tolerance {rel_tol:.6g}.")
        verdict = "Fail" if failed else "Inconclusive" if inconclusive else "Pass"

    return {
        "signedDifference": signed,
        "absoluteDifference": absolute,
        "denominator": denominator,
        "minimumDenominator": min_denom,
        "isRelativeAvailable": not guarded,
        "relativeStatus": "guarded_zero_denominator" if guarded else "ok",
        "relativeDifference": relative,
        "relativeAbsoluteDifference": relative_abs,
        "combinedUncertainty": combined_uncertainty,
        "lowerErrorBound": lower_error,
        "upperErrorBound": upper_error,
        "verdict": verdict,
        "reasons": reasons,
    }


def _validate_overrides(raw: dict | None) -> dict[str, dict]:
    if not raw:
        return {}
    if type(raw) is not dict:
        _reject(INVALID_BASELINE, "toleranceOverrides must be an object keyed by field ID.")
    cleaned: dict[str, dict] = {}
    for field_id, entry in raw.items():
        _check_id(field_id, f"toleranceOverrides.{field_id}")
        if type(entry) is not dict:
            _reject(INVALID_BASELINE, f"toleranceOverrides.{field_id} must be an object.")
        _check_keys(entry, OVERRIDE_KEYS, f"toleranceOverrides.{field_id}")
        item: dict = {}
        if "absoluteTolerance" in entry and entry["absoluteTolerance"] is not None:
            item["absoluteTolerance"] = _check_finite_number(
                entry["absoluteTolerance"], f"toleranceOverrides.{field_id}.absoluteTolerance", minimum=0.0)
        if "relativeTolerance" in entry and entry["relativeTolerance"] is not None:
            item["relativeTolerance"] = _check_finite_number(
                entry["relativeTolerance"], f"toleranceOverrides.{field_id}.relativeTolerance", minimum=0.0)
        if "minimumDenominator" in entry and entry["minimumDenominator"] is not None:
            item["minimumDenominator"] = _check_finite_number(
                entry["minimumDenominator"], f"toleranceOverrides.{field_id}.minimumDenominator",
                strictly_positive=True)
        cleaned[field_id] = item
    return cleaned


def compare_records(baseline: dict, candidate: dict, *,
                    allowed_methods: tuple[str, ...] | list[str] = (),
                    tolerance_overrides: dict | None = None) -> dict:
    """Compare a candidate record against a validated baseline without modifying either record.

    Replays the comparison strictly in memory with zero rendering, uploads or filesystem writes.
    """
    if len(allowed_methods) > MAX_METHOD_ALLOWLIST:
        _reject(INVALID_BASELINE, f"At most {MAX_METHOD_ALLOWLIST} allowed method IDs may be specified.")
    allowed_set = {_check_id(m, f"allowedMethods[{i}]") for i, m in enumerate(allowed_methods)}
    overrides = _validate_overrides(tolerance_overrides)

    base = normalize_record(baseline, require_integrity=False, label="baseline")
    cand = normalize_record(candidate, require_integrity=False, label="candidate")

    differences: list[dict] = []
    incompatibilities: list[dict] = []
    repairs: list[str] = []

    def mark_incompatible(field: str, message: str, repair: str) -> None:
        incompatibilities.append({"field": field, "message": message, "repair": repair})
        repairs.append(repair)
        _add_difference(differences, "incompatible", field, None, None, message)

    # Stale candidate check
    if cand["provenance"]["isStale"] or cand["provenance"]["state"] in NON_COMPLETED_STATES:
        mark_incompatible(
            "provenance.state",
            f"Candidate result is stale or incomplete (state={cand['provenance']['state']}, isStale={cand['provenance']['isStale']}).",
            "Rerun the event after inputs settle, then compare again.")

    # Method change check
    base_method = base["method"]
    cand_method = cand["method"]
    if base_method["id"] != cand_method["id"]:
        if cand_method["id"] in allowed_set:
            _add_difference(
                differences, "allowed_method_change", "method.id",
                base_method["id"], cand_method["id"],
                f"Allowed method change from {base_method['id']} to {cand_method['id']}.")
        else:
            mark_incompatible(
                "method.id",
                f"Method changed from {base_method['id']!r} to {cand_method['id']!r}, which is not allowlisted.",
                f"Allow method {cand_method['id']!r} explicitly or compare against a baseline produced by {cand_method['id']!r}.")
    if base_method["revision"] != cand_method["revision"]:
        _add_difference(
            differences, "estimator_difference", "method.revision",
            base_method["revision"], cand_method["revision"],
            f"Method revision changed from {base_method['revision']} to {cand_method['revision']}.")

    # Physical inputs & domain compatibility
    base_in = base["inputs"]
    cand_in = cand["inputs"]
    for key, label in (
        ("sceneFingerprint", "Scene fingerprint"),
        ("domainFingerprint", "Sampling domain fingerprint"),
        ("wavelengthNm", "Wavelength (nm)"),
        ("polarization", "Polarization"),
        ("receiverExtent", "Receiver extent"),
        ("quadrature", "Quadrature convention"),
    ):
        if base_in[key] != cand_in[key]:
            # Empty on one side when the other sets a physical fingerprint is still incompatible.
            mark_incompatible(
                f"inputs.{key}",
                f"{label} differs (baseline={base_in[key]!r}, candidate={cand_in[key]!r}).",
                f"Recapture the candidate with matching {label.lower()} or save a new baseline for the new configuration.")

    # Estimator settings (allowed to differ, always listed visibly!)
    for key, label in (("sampleCount", "Sample count"), ("seed", "Seed")):
        if base_in[key] != cand_in[key]:
            _add_difference(
                differences, "estimator_difference", f"inputs.{key}",
                base_in[key], cand_in[key],
                f"{label} changed from {base_in[key]!r} to {cand_in[key]!r}.")

    # Extra input metadata
    for key in sorted(set(base_in["extra"]) | set(cand_in["extra"])):
        b_val = base_in["extra"].get(key)
        c_val = cand_in["extra"].get(key)
        if b_val != c_val:
            _add_difference(
                differences, "input_difference", f"inputs.extra.{key}", b_val, c_val,
                f"Input {key} changed from {b_val!r} to {c_val!r}.")

    # Capture comparison linkage check
    base_cap = base["captureComparison"]
    cand_cap = cand["captureComparison"]
    if base_cap is not None and cand_cap is not None:
        if base_cap["worldSha256"] and cand_cap["worldSha256"] and base_cap["worldSha256"] != cand_cap["worldSha256"]:
            mark_incompatible(
                "captureComparison.worldSha256",
                "Linked capture comparison manifests cite different World SHA-256 digests.",
                "Compare against a capture recorded from the same World.")
        if base_cap["manifestSha256"] != cand_cap["manifestSha256"]:
            _add_difference(
                differences, "provenance_difference", "captureComparison.manifestSha256",
                base_cap["manifestSha256"][:12], cand_cap["manifestSha256"][:12],
                "Linked capture comparison manifests differ.")
    elif base_cap != cand_cap:
        _add_difference(
            differences, "provenance_difference", "captureComparison",
            None if base_cap is None else base_cap["manifest"],
            None if cand_cap is None else cand_cap["manifest"],
            "Only one record links a capture comparison manifest.")

    # Provenance differences (frame/render/revision/generation/sample/epoch)
    for key in ("frame", "render", "revision", "generation", "sample", "epoch", "planDigest", "isReplay"):
        b_val = base["provenance"][key]
        c_val = cand["provenance"][key]
        if b_val != c_val:
            _add_difference(
                differences, "provenance_difference", f"provenance.{key}", b_val, c_val,
                f"Provenance {key} changed from {b_val!r} to {c_val!r}.")

    # Compare fields by stable ID
    base_fields = {f["id"]: f for f in base["fields"]}
    cand_fields = {f["id"]: f for f in cand["fields"]}
    field_results: list[dict] = []

    for field_id in sorted(base_fields):
        b_field = base_fields[field_id]
        c_field = cand_fields.get(field_id)
        if c_field is None:
            repair = f"Restore field {field_id!r} in the candidate or save a new baseline without it."
            mark_incompatible(f"fields.{field_id}", f"Missing field {field_id!r} in candidate.", repair)
            field_results.append({
                "id": field_id,
                "label": b_field["label"],
                "unit": b_field["unit"],
                "verdict": "Incompatible",
                "baseline": b_field["value"],
                "candidate": None,
                "reasons": [f"Field {field_id!r} is missing from candidate."],
                "repair": repair,
            })
            continue
        if b_field["unit"] != c_field["unit"]:
            repair = f"Convert {field_id!r} to {b_field['unit']!r} or save a new baseline in {c_field['unit']!r}."
            mark_incompatible(
                f"fields.{field_id}.unit",
                f"Unit mismatch for {field_id!r}: baseline={b_field['unit']!r}, candidate={c_field['unit']!r}.",
                repair)
            field_results.append({
                "id": field_id,
                "label": b_field["label"],
                "unit": b_field["unit"],
                "candidateUnit": c_field["unit"],
                "verdict": "Incompatible",
                "baseline": b_field["value"],
                "candidate": c_field["value"],
                "reasons": [f"Unit mismatch ({b_field['unit']!r} vs {c_field['unit']!r})."],
                "repair": repair,
            })
            continue
        if not _is_compatible_type(b_field["type"], c_field["type"]):
            repair = f"Emit {field_id!r} with a type compatible with {b_field['type']!r}."
            mark_incompatible(
                f"fields.{field_id}.type",
                f"Type mismatch for {field_id!r}: baseline={b_field['type']!r}, candidate={c_field['type']!r}.",
                repair)
            field_results.append({
                "id": field_id,
                "label": b_field["label"],
                "unit": b_field["unit"],
                "verdict": "Incompatible",
                "baseline": b_field["value"],
                "candidate": c_field["value"],
                "reasons": [f"Type mismatch ({b_field['type']!r} vs {c_field['type']!r})."],
                "repair": repair,
            })
            continue

        override = overrides.get(field_id, {})
        abs_tol = override.get("absoluteTolerance", b_field.get("absoluteTolerance"))
        rel_tol = override.get("relativeTolerance", b_field.get("relativeTolerance"))
        min_denom = override.get("minimumDenominator", b_field.get("minimumDenominator", ZERO_DENOMINATOR_EPSILON))
        b_unc = b_field.get("uncertainty")
        c_unc = c_field.get("uncertainty")
        combined_unc = math.hypot(b_unc or 0.0, c_unc or 0.0)
        unc_unresolved = bool(b_field.get("uncertaintyUnresolved") or c_field.get("uncertaintyUnresolved"))

        if b_field["type"] == "Boolean":
            is_equal = b_field["value"] == c_field["value"]
            field_results.append({
                "id": field_id,
                "label": b_field["label"],
                "unit": b_field["unit"],
                "verdict": "Pass" if is_equal else "Fail",
                "baseline": b_field["value"],
                "candidate": c_field["value"],
                "signedDifference": 0.0 if is_equal else (1.0 if c_field["value"] else -1.0),
                "absoluteDifference": 0.0 if is_equal else 1.0,
                "isRelativeAvailable": False,
                "relativeStatus": "boolean",
                "reasons": [] if is_equal else [f"Boolean value changed from {b_field['value']} to {c_field['value']}."],
            })
            continue

        if type(b_field["value"]) is list:
            components = [
                _compare_numeric_scalar(float(bv), float(cv), abs_tol=abs_tol, rel_tol=rel_tol,
                                        min_denom=min_denom, combined_uncertainty=combined_unc,
                                        uncertainty_unresolved=unc_unresolved)
                for bv, cv in zip(b_field["value"], c_field["value"])
            ]
            worst_signed = max((c["signedDifference"] for c in components), key=abs)
            max_abs = max(c["absoluteDifference"] for c in components)
            order = {"Fail": 3, "Inconclusive": 2, "Pass": 1, "Measured": 0}
            worst_verdict = max((c["verdict"] for c in components), key=lambda v: order[v])
            reasons = [r for c in components for r in c["reasons"]]
            field_results.append({
                "id": field_id,
                "label": b_field["label"],
                "unit": b_field["unit"],
                "verdict": worst_verdict,
                "baseline": b_field["value"],
                "candidate": c_field["value"],
                "signedDifference": worst_signed,
                "absoluteDifference": max_abs,
                "isRelativeAvailable": all(c["isRelativeAvailable"] for c in components),
                "relativeStatus": "ok" if all(c["isRelativeAvailable"] for c in components) else "guarded_zero_denominator",
                "combinedUncertainty": combined_unc,
                "absoluteTolerance": abs_tol,
                "relativeTolerance": rel_tol,
                "minimumDenominator": min_denom,
                "components": components,
                "reasons": reasons,
            })
        else:
            metrics = _compare_numeric_scalar(
                float(b_field["value"]), float(c_field["value"]),
                abs_tol=abs_tol, rel_tol=rel_tol, min_denom=min_denom,
                combined_uncertainty=combined_unc, uncertainty_unresolved=unc_unresolved)
            field_results.append({
                "id": field_id,
                "label": b_field["label"],
                "unit": b_field["unit"],
                "baseline": b_field["value"],
                "candidate": c_field["value"],
                "absoluteTolerance": abs_tol,
                "relativeTolerance": rel_tol,
                **metrics,
            })

    for extra_id in sorted(set(cand_fields) - set(base_fields)):
        _add_difference(differences, "extra_field", f"fields.{extra_id}",
                        None, cand_fields[extra_id]["value"],
                        f"Candidate includes additional field {extra_id!r} not in baseline.")

    if incompatibilities:
        overall = "Incompatible"
    elif any(f["verdict"] == "Fail" for f in field_results):
        overall = "Fail"
    elif any(f["verdict"] == "Inconclusive" for f in field_results):
        overall = "Inconclusive"
    elif any(f["verdict"] == "Pass" for f in field_results):
        overall = "Pass"
    else:
        overall = "Measured"

    return {
        "format": COMPARISON_FORMAT,
        "version": VERSION,
        "verdict": overall,
        "baseline": {
            "name": base["name"],
            "label": base["label"],
            "method": base["method"],
            "provenance": base["provenance"],
            "captureComparison": base["captureComparison"],
            "contentSha256": base.get("integrity", {}).get("contentSha256", ""),
        },
        "candidate": {
            "name": cand["name"],
            "label": cand["label"],
            "method": cand["method"],
            "provenance": cand["provenance"],
            "captureComparison": cand["captureComparison"],
            "contentSha256": cand.get("integrity", {}).get("contentSha256", ""),
        },
        "allowedMethods": sorted(allowed_set),
        "toleranceOverrides": overrides,
        "incompatibilities": incompatibilities,
        "differences": differences,
        "fields": field_results,
        "repairs": sorted(set(repairs)),
    }


def write_report(path: Path | str, report: dict) -> Path:
    """Atomically write a comparison JSON report without touching any baseline file."""
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    encoded = _encode_canonical(report) + b"\n"
    temp_path: Path | None = None
    try:
        descriptor, raw_temp = tempfile.mkstemp(prefix=".tmp-", suffix=".json", dir=str(target.parent))
        temp_path = Path(raw_temp)
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(encoded)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temp_path, target)
        temp_path = None
    except OSError as error:
        if temp_path is not None:
            try:
                temp_path.unlink(missing_ok=True)
            except OSError:
                pass
        _reject("OperationFailed", f"Could not write comparison report {str(target)!r}: {error}.")
    return target


def format_comparison(report: dict) -> str:
    """Render a readable plain-text summary for the CLI and Editor."""
    lines = [
        f"Verdict: {report['verdict']}",
        f"Baseline: {report['baseline']['name']} ({report['baseline']['method']['id']} r{report['baseline']['method']['revision']})",
        f"Candidate: {report['candidate']['name']} ({report['candidate']['method']['id']} r{report['candidate']['method']['revision']})",
    ]
    if report["incompatibilities"]:
        lines.append("Incompatibilities:")
        for item in report["incompatibilities"]:
            lines.append(f"  - {item['field']}: {item['message']} Repair: {item['repair']}")
    lines.append("Fields:")
    for field in report["fields"]:
        unit = f" {field['unit']}" if field.get("unit") else ""
        line = f"  - {field['id']}{unit}: {field['verdict']} (baseline={field['baseline']}, candidate={field['candidate']}"
        if "signedDifference" in field:
            line += f", signed={field['signedDifference']:+.6g}, abs={field['absoluteDifference']:.6g}"
            if field.get("isRelativeAvailable") and field.get("relativeDifference") is not None:
                line += f", rel={field['relativeDifference']:+.6g}"
            elif field.get("relativeStatus") == "guarded_zero_denominator":
                line += ", rel=guarded"
        line += ")"
        lines.append(line)
        for reason in field.get("reasons", []):
            lines.append(f"      {reason}")
    if report["differences"]:
        lines.append("Differences:")
        for diff in report["differences"]:
            lines.append(f"  - [{diff['classification']}] {diff['message']}")
    return "\n".join(lines)


def read_stdin_json(stream, label: str = "stdin") -> dict:
    raw = stream.read(MAX_FILE_BYTES + 1)
    return _parse_json_bytes(raw, label)
