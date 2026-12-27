"""Runtime profiling scenarios: manifest, execution, parsing and report-only comparison.

``./scripts/profile-engine`` builds the targets declared in
``config/runtime_profile_scenarios.json`` and calls :func:`run_scenarios`; the
scheduled ``performance`` workflow runs the same command on hosted runners and
on opted-in self-hosted device lanes that declare a GPU class and identity.
Correctness failures (non-zero exits, missing traces, unparseable or incomplete
output, a software rasterizer where a GPU was declared) fail the run.
Timings never do: deltas against a baseline are reported until a device lane
calibrates a variability bound (docs/architecture/engineering-quality.md,
sections 4 and 6; docs/development/runtime-profiling.md).

Percentiles use the nearest-rank convention shared with scripts/benchmark-rhi.
"""
from __future__ import annotations

import csv
from dataclasses import dataclass
from datetime import datetime, timezone
import io
import json
import math
import os
from pathlib import Path
import platform
import re
import selectors
import shutil
import subprocess
import time
from typing import Callable, Mapping, Sequence

SCHEMA_VERSION = 1
PERCENTILE_METHOD = "nearest-rank"
MANIFEST_PATH = Path("config/runtime_profile_scenarios.json")
OUTPUT_MARKER = ".ludus-runtime-profile"
PARSER_KINDS = ("perfetto-scopes", "key-value", "csv", "regex", "tagged-rows", "editor-startup")
SCENARIO_KEYS = frozenset({
    "id", "owner", "description", "target", "executable", "arguments", "cmake_options",
    "environment", "requires", "trace", "parser", "warmup", "repetitions", "timeout_seconds",
})
PARSER_KEYS = {
    "perfetto-scopes": frozenset({"kind"}),
    "key-value": frozenset({"kind", "identity", "metrics"}),
    "csv": frozenset({"kind", "header", "key", "metrics", "ignore"}),
    "regex": frozenset({"kind", "pattern"}),
    "tagged-rows": frozenset({"kind", "tables", "observe"}),
    "editor-startup": frozenset({"kind", "state"}),
}
PARSER_OPTIONAL_KEYS: Mapping[str, frozenset[str]] = {
    "perfetto-scopes": frozenset({"excluding"}),
}
TABLE_KEYS = frozenset({"tag", "columns", "key", "metrics", "where", "rows"})
# Capabilities the runner detects itself; anything else (presentation, a GPU
# class) must be declared by the lane with --capability.
DETECTED_CAPABILITIES = ("shader-tools",)
# Declaring a GPU class (gpu-<class>) also provides "gpu", the capability GPU
# scenarios require, and needs a --device identity so reports name the adapter.
GPU_CAPABILITY = "gpu"
GPU_CLASS = re.compile(r"^gpu-[a-z0-9][a-z0-9-]{0,31}$")
CAPABILITY = re.compile(r"^[a-z][a-z0-9-]{0,47}$")
SCENARIO_ID = re.compile(r"^[a-z][a-z0-9-]{0,47}$")
CMAKE_OPTION = re.compile(r"^LUDUS_[A-Z0-9_]+$")
ENVIRONMENT_NAME = CMAKE_OPTION
ROW_TAG = re.compile(r"^[A-Z][A-Z0-9]{0,15}$")
MAX_ROWS = 100_000
MAX_DEVICE_TEXT = 200
# R7ADAPTER,<hex name>,<vendor>,<device>,<raw version>,<software known>,<software>,
# <driver kind>,<native driver ID>,<hex driver name>,<hex driver info>,<CTS version>.
ADAPTER_TAG = "R7ADAPTER"
LEGACY_ADAPTER_FIELDS = 6
ADAPTER_FIELDS = 11
SYSTEM_PROBE_TIMEOUT_SECONDS = 30
MAX_REPETITIONS = 50
MAX_WARMUP = 10
MAX_TIMEOUT_SECONDS = 1800
NANOSECONDS_PER_MICROSECOND = 1000.0
FRAME_MARK = "FrameMark"
STARTUP_READY_TAG = "EDSTART"
STARTUP_CATALOG_SCOPE = "EditorBuiltInRenderGraphCatalog"
STARTUP_BOUNDARIES = {
    "EditorStartupCaptureBegan": "capture_begin",
    "EditorStartupBeforeQt": "before_qt",
    "EditorStartupQtReady": "qt_ready",
    "EditorStartupBeforeController": "before_controller",
    "EditorStartupBeforeWindow": "before_window",
    "EditorStartupWindowConstructed": "window_constructed",
    "EditorStartupBeforeShow": "before_show",
    "EditorStartupEventLoop": "event_loop",
    "EditorStartupWorkspaceVisible": "workspace_visible",
    "EditorStartupPaletteVisible": "palette_visible",
    "EditorStartupInputAccepted": "input_accepted",
}
STARTUP_PAINT_MARK = "EditorStartupStartPagePaint"
# A median shift is called out only above this relative size, and only when the
# repetition ranges do not overlap. It is a reporting aid, not a gate.
DEFAULT_NOTICE_FRACTION = 0.10
# Trace timestamps are quantized by the platform clock (Apple Silicon's 24 MHz
# timebase is 41.67 ns per tick), so smaller trace-derived shifts are resolution
# noise rather than a practical effect.
TRACE_MINIMUM_EFFECT_NS = 250.0
TRACE_METRIC_PREFIXES = ("scope=", "frames/", "startup/")
# Thanks to Jeremy Cowles, "Performance Profiling" (Medium, 18 March 2018,
# "Choosing Metrics", https://medium.com/@jcowles/performance-profiling-d5f44b4b6f33),
# for preferring the share of dropped frames to a median when the goal is a smooth
# experience. A frame interval longer than this multiple of its run's median is a
# long frame: under FIFO presentation a missed refresh doubles the interval while
# ordinary jitter stays well below the ratio, so no refresh rate is needed.
LONG_FRAME_INTERVAL_RATIO = 1.5
# Metrics named *_fraction are shares in [0, 1]. They compare by absolute
# difference, since a zero baseline has no relative change, and a shift below
# one percentage point (about 2 of 240 presented frames) is not called out.
SHARE_SUFFIX = "_fraction"
SHARE_MINIMUM_EFFECT = 0.01
# Host state that moves timings between sessions (the same article's "Quiescence"
# and "Recording Data" sections). Recorded best effort; None means not reported.
COMPARED_HOST_CONDITIONS = ("power_source", "cpu_frequency_governors", "cpu_boost", "low_power_mode")
NANOSECOND_SUFFIXES = ("_ns", "ns_per_operation")


class ProfileError(ValueError):
    """Invalid manifest, selection, output or report; the run cannot be trusted."""


@dataclass(frozen=True)
class Scenario:
    id: str
    owner: str
    description: str
    target: str
    executable: str
    arguments: tuple[str, ...]
    cmake_options: tuple[tuple[str, str], ...]
    environment: tuple[tuple[str, str], ...]
    requires: tuple[str, ...]
    trace: bool
    parser: Mapping[str, object]
    warmup: int
    repetitions: int
    timeout_seconds: int


def percentile(values: Sequence[float], fraction: float) -> float:
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, max(0, math.ceil(len(ordered) * fraction) - 1))]


def median(values: Sequence[float]) -> float:
    return percentile(values, 0.5)


def require_strings(value: object, where: str) -> tuple[str, ...]:
    if not isinstance(value, list) or not all(isinstance(item, str) and item for item in value):
        raise ProfileError(f"{where} must be a list of non-empty strings")
    return tuple(value)


def require_integer(value: object, where: str, minimum: int, maximum: int) -> int:
    if not isinstance(value, int) or isinstance(value, bool) or not minimum <= value <= maximum:
        raise ProfileError(f"{where} must be an integer in {minimum}..{maximum}")
    return value


def validate_parser(parser: object, where: str) -> Mapping[str, object]:
    if not isinstance(parser, dict) or parser.get("kind") not in PARSER_KINDS:
        raise ProfileError(f"{where}.kind must be one of {', '.join(PARSER_KINDS)}")
    kind = str(parser["kind"])
    optional = PARSER_OPTIONAL_KEYS.get(kind, frozenset())
    if set(parser) - optional != PARSER_KEYS[kind]:
        raise ProfileError(f"{where} for {kind} requires exactly {sorted(PARSER_KEYS[kind])}")
    if kind == "key-value":
        require_strings(parser["identity"], f"{where}.identity")
        if not require_strings(parser["metrics"], f"{where}.metrics"):
            raise ProfileError(f"{where}.metrics must name at least one metric")
    elif kind == "csv":
        if not isinstance(parser["header"], str) or not parser["header"]:
            raise ProfileError(f"{where}.header must be the exact CSV header line")
        columns = parser["header"].split(",")
        selected = [*require_strings(parser["key"], f"{where}.key"), *require_strings(parser["metrics"], f"{where}.metrics")]
        require_strings(parser["ignore"], f"{where}.ignore")
        if not parser["key"] or not parser["metrics"] or any(column not in columns for column in selected):
            raise ProfileError(f"{where} key and metric columns must be non-empty and present in the header")
    elif kind == "regex":
        if not isinstance(parser["pattern"], str):
            raise ProfileError(f"{where}.pattern must be a string")
        try:
            pattern = re.compile(parser["pattern"])
        except re.error as error:
            raise ProfileError(f"{where}.pattern is invalid: {error}") from error
        if not set(pattern.groupindex) - {"label"}:
            raise ProfileError(f"{where}.pattern needs at least one named metric group besides label")
    elif kind == "tagged-rows":
        tables = parser["tables"]
        if not isinstance(tables, list) or not tables:
            raise ProfileError(f"{where}.tables must list at least one table")
        tags = [validate_table(table, f"{where}.tables[{index}]") for index, table in enumerate(tables)]
        observed = require_strings(parser["observe"], f"{where}.observe")
        if any(not ROW_TAG.match(tag) for tag in observed) or len(set(tags) | set(observed)) != len(tags) + len(observed):
            raise ProfileError(f"{where} table and observation tags must be distinct and match {ROW_TAG.pattern}")
    elif kind == "editor-startup" and parser["state"] not in ("cold", "warm"):
        raise ProfileError(f"{where}.state must be cold or warm")
    elif kind == "perfetto-scopes" and "excluding" in parser:
        excluding = parser["excluding"]
        if not isinstance(excluding, dict) or not excluding or any(
                not outer or not isinstance(inner, str) or not inner or inner == outer
                for outer, inner in excluding.items()):
            raise ProfileError(f"{where}.excluding must map a scope to a different scope nested in it")
    return dict(parser)


def validate_table(table: object, where: str) -> str:
    """Check one tagged-rows table and return its tag."""
    if not isinstance(table, dict) or set(table) != TABLE_KEYS:
        raise ProfileError(f"{where} requires exactly {sorted(TABLE_KEYS)}")
    if not isinstance(table["tag"], str) or not ROW_TAG.match(table["tag"]):
        raise ProfileError(f"{where}.tag must match {ROW_TAG.pattern}")
    columns = require_strings(table["columns"], f"{where}.columns")
    if not columns or len(set(columns)) != len(columns):
        raise ProfileError(f"{where}.columns must name each column once")
    key = require_strings(table["key"], f"{where}.key")
    metrics = require_strings(table["metrics"], f"{where}.metrics")
    where_filter = table["where"]
    if not isinstance(where_filter, dict) or not all(isinstance(value, str) for value in where_filter.values()):
        raise ProfileError(f"{where}.where must map columns to exact string values")
    if not metrics or any(column not in columns for column in (*key, *metrics, *where_filter)):
        raise ProfileError(f"{where} key, metric and where columns must be present in columns")
    if set(key) & set(metrics):
        raise ProfileError(f"{where} key and metric columns must differ")
    require_integer(table["rows"], f"{where}.rows", 1, MAX_ROWS)
    return table["tag"]


def load_manifest(path: Path) -> list[Scenario]:
    try:
        document = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise ProfileError(f"cannot read scenario manifest {path}: {error}") from error
    if not isinstance(document, dict) or document.get("schema") != SCHEMA_VERSION:
        raise ProfileError(f"{path} must declare schema {SCHEMA_VERSION}")
    if set(document) - {"schema", "description", "scenarios"}:
        raise ProfileError(f"{path} has unknown top-level keys")
    entries = document.get("scenarios")
    if not isinstance(entries, list) or not entries:
        raise ProfileError(f"{path} must list at least one scenario")
    scenarios: list[Scenario] = []
    for index, entry in enumerate(entries):
        where = f"scenarios[{index}]"
        if not isinstance(entry, dict) or set(entry) != SCENARIO_KEYS:
            missing = sorted(SCENARIO_KEYS - set(entry)) if isinstance(entry, dict) else []
            unknown = sorted(set(entry) - SCENARIO_KEYS) if isinstance(entry, dict) else []
            raise ProfileError(f"{where} keys differ from the schema (missing {missing}, unknown {unknown})")
        scenario_id = entry["id"]
        if not isinstance(scenario_id, str) or not SCENARIO_ID.match(scenario_id):
            raise ProfileError(f"{where}.id must match {SCENARIO_ID.pattern}")
        where = f"scenario {scenario_id}"
        for key in ("owner", "description", "target", "executable"):
            if not isinstance(entry[key], str) or not entry[key]:
                raise ProfileError(f"{where}.{key} must be a non-empty string")
        executable = Path(entry["executable"])
        if executable.is_absolute() or ".." in executable.parts:
            raise ProfileError(f"{where}.executable must be relative to the preset build directory")
        options = entry["cmake_options"]
        if not isinstance(options, dict) or not all(
                isinstance(name, str) and CMAKE_OPTION.match(name) and value in ("ON", "OFF")
                for name, value in options.items()):
            raise ProfileError(f"{where}.cmake_options must map LUDUS_* options to ON or OFF")
        environment = entry["environment"]
        if not isinstance(environment, dict) or not all(
                isinstance(name, str) and ENVIRONMENT_NAME.match(name) and isinstance(value, str) and value
                for name, value in environment.items()):
            raise ProfileError(f"{where}.environment must map LUDUS_* variables to non-empty strings")
        if not isinstance(entry["trace"], bool):
            raise ProfileError(f"{where}.trace must be a boolean")
        parser = validate_parser(entry["parser"], f"{where}.parser")
        if parser["kind"] in ("perfetto-scopes", "editor-startup") and entry["trace"] is False:
            raise ProfileError(f"{where} {parser['kind']} requires trace to be true")
        if parser["kind"] == "editor-startup" and parser["state"] == "warm" and entry["warmup"] == 0:
            raise ProfileError(f"{where} must seed warm state with at least one warmup launch")
        scenarios.append(Scenario(
            id=scenario_id,
            owner=entry["owner"],
            description=entry["description"],
            target=entry["target"],
            executable=entry["executable"],
            arguments=require_strings(entry["arguments"], f"{where}.arguments"),
            cmake_options=tuple(sorted(options.items())),
            environment=tuple(sorted(environment.items())),
            requires=require_strings(entry["requires"], f"{where}.requires"),
            trace=entry["trace"],
            parser=parser,
            warmup=require_integer(entry["warmup"], f"{where}.warmup", 0, MAX_WARMUP),
            repetitions=require_integer(entry["repetitions"], f"{where}.repetitions", 1, MAX_REPETITIONS),
            timeout_seconds=require_integer(entry["timeout_seconds"], f"{where}.timeout_seconds", 1, MAX_TIMEOUT_SECONDS),
        ))
    identifiers = [scenario.id for scenario in scenarios]
    if len(set(identifiers)) != len(identifiers):
        raise ProfileError(f"{path} repeats a scenario id")
    return scenarios


def shader_tool_options(root: Path, system: str) -> list[str] | None:
    """CMake cache arguments for the pinned shader tools, or None when they are not prepared."""
    slang = root / "out/shader-tools/slang/bin/slangc"
    if not slang.is_file():
        return None
    options = [f"-DLUDUS_SLANG_COMPILER={slang}"]
    if system != "Darwin":
        validator = root / "out/shader-tools/spirv-tools/usr/bin/spirv-val"
        if not validator.is_file():
            return None
        options.append(f"-DLUDUS_SPIRV_VALIDATOR={validator}")
    return options


def detect_capabilities(root: Path, system: str) -> set[str]:
    return {"shader-tools"} if shader_tool_options(root, system) is not None else set()


def resolve_capabilities(detected: set[str], declared: Sequence[str], device: str | None) -> set[str]:
    """Combine detected and lane-declared capabilities; a GPU class implies gpu and needs a device identity."""
    for capability in declared:
        if not CAPABILITY.match(capability):
            raise ProfileError(f"capability '{capability}' must match {CAPABILITY.pattern}")
        if capability == GPU_CAPABILITY:
            raise ProfileError("declare a GPU class such as gpu-apple-m5 instead of bare gpu")
    if device is not None and (not device.strip() or len(device) > MAX_DEVICE_TEXT or not device.isprintable()):
        raise ProfileError(f"--device must be printable text of 1..{MAX_DEVICE_TEXT} characters")
    capabilities = set(detected) | set(declared)
    classes = [capability for capability in capabilities if capability.startswith("gpu-")]
    if any(not GPU_CLASS.match(capability) for capability in classes):
        raise ProfileError(f"GPU classes must match {GPU_CLASS.pattern}")
    if classes:
        if device is None:
            raise ProfileError("a GPU class capability requires --device with the adapter and driver identity")
        capabilities.add(GPU_CAPABILITY)
    return capabilities


def environment_names(scenarios: Sequence[Scenario]) -> frozenset[str]:
    """Variables some scenario sets; runs never inherit them, so one scenario's switches cannot leak into another."""
    return frozenset(name for scenario in scenarios for name, _ in scenario.environment)


def select_scenarios(scenarios: Sequence[Scenario], requested: Sequence[str],
                     capabilities: set[str]) -> list[tuple[Scenario, str | None]]:
    """Pair each selected scenario with a skip reason, or None when it can run.

    Explicitly requested scenarios must be runnable; the default selection skips
    scenarios whose capabilities this lane does not provide.
    """
    known = {scenario.id: scenario for scenario in scenarios}
    unknown = [identifier for identifier in requested if identifier not in known]
    if unknown:
        raise ProfileError(f"unknown scenario(s) {', '.join(unknown)}; known: {', '.join(known)}")
    chosen = [known[identifier] for identifier in dict.fromkeys(requested)] if requested else list(scenarios)
    selection: list[tuple[Scenario, str | None]] = []
    for scenario in chosen:
        missing = [capability for capability in scenario.requires if capability not in capabilities]
        if missing and requested:
            raise ProfileError(f"scenario {scenario.id} requires unavailable capability {', '.join(missing)}")
        selection.append((scenario, f"missing capability {', '.join(missing)}" if missing else None))
    return selection


def configure_arguments(runnable: Sequence[Scenario], shader_options: Sequence[str] | None) -> list[str]:
    merged: dict[str, str] = {}
    for scenario in runnable:
        for name, value in scenario.cmake_options:
            if merged.setdefault(name, value) != value:
                raise ProfileError(f"scenarios disagree on CMake option {name}")
    arguments = [f"-D{name}={value}" for name, value in sorted(merged.items())]
    if any("shader-tools" in scenario.requires for scenario in runnable):
        arguments.extend(shader_options or ())
    return arguments


def number(text: str, where: str) -> float:
    try:
        value = float(text.rstrip(","))
    except ValueError as error:
        raise ProfileError(f"{where}: '{text}' is not a number") from error
    if not math.isfinite(value):
        raise ProfileError(f"{where}: non-finite value '{text}'")
    return value


def add_metric(metrics: dict[str, float], name: str, value: float) -> None:
    if name in metrics:
        raise ProfileError(f"output repeats metric {name}")
    metrics[name] = value


def parse_key_value(output: str, identity: Sequence[str], selected: Sequence[str]) -> dict[str, float]:
    metrics: dict[str, float] = {}
    for line in output.splitlines():
        fields = dict(token.split("=", 1) for token in line.split() if "=" in token)
        if not all(key in fields for key in identity) or not any(key in fields for key in selected):
            continue
        prefix = "/".join(f"{key}={fields[key]}" for key in identity)
        for key in selected:
            if key in fields:
                add_metric(metrics, f"{prefix}/{key}" if prefix else key, number(fields[key], key))
    return metrics


def parse_csv(output: str, header: str, key: Sequence[str], selected: Sequence[str],
              ignore: Sequence[str]) -> dict[str, float]:
    lines = output.splitlines()
    try:
        start = [line.strip() for line in lines].index(header)
    except ValueError as error:
        raise ProfileError(f"CSV header '{header}' not found") from error
    columns = header.split(",")
    metrics: dict[str, float] = {}
    for row in csv.reader(io.StringIO("\n".join(lines[start + 1:]))):
        if not row or len(row) != len(columns):
            break
        values = dict(zip(columns, (cell.strip() for cell in row)))
        if any(values[column] in ignore for column in key):
            continue
        prefix = "/".join(f"{column}={values[column]}" for column in key)
        for column in selected:
            add_metric(metrics, f"{prefix}/{column}", number(values[column], column))
    return metrics


def parse_regex(output: str, pattern: str) -> dict[str, float]:
    expression = re.compile(pattern)
    metrics: dict[str, float] = {}
    for line in output.splitlines():
        match = expression.match(line.strip())
        if match is None:
            continue
        groups = match.groupdict()
        label = " ".join((groups.pop("label", None) or "").split())
        for name, text in groups.items():
            if text is not None:
                add_metric(metrics, f"{label}/{name}" if label else name, number(text, name))
    return metrics


def tagged_lines(output: str, tag: str) -> list[list[str]]:
    prefix = f"{tag},"
    return [row[1:] for row in csv.reader(io.StringIO("\n".join(
        line.strip() for line in output.splitlines() if line.strip().startswith(prefix))))]


def distribution_names(column: str) -> tuple[str, str]:
    """Median and p95 names that keep the nanosecond suffix last, so reports format units."""
    if column.endswith("_ns"):
        return f"{column[:-3]}_median_ns", f"{column[:-3]}_p95_ns"
    return f"{column}_median", f"{column}_p95"


def parse_tagged_rows(output: str, tables: Sequence[Mapping[str, object]]) -> dict[str, float]:
    """Per-key median, p95 and sample count of tagged CSV sample rows (for example R5,... or L5,...).

    Each table must print exactly its declared number of rows: an incomplete
    sample set is a correctness failure, as in scripts/benchmark-rhi. ``where``
    keeps only rows whose columns equal the given values (for example GPU timing
    samples that are available) before grouping; a filter that keeps no row means
    the run did not measure what the scenario declares and is a failure too.
    """
    metrics: dict[str, float] = {}
    for table in tables:
        tag = str(table["tag"])
        columns = list(table["columns"])
        rows = tagged_lines(output, tag)
        if len(rows) != table["rows"]:
            raise ProfileError(f"{tag}: expected {table['rows']} rows, found {len(rows)}")
        groups: dict[str, dict[str, list[float]]] = {}
        for row in rows:
            if len(row) != len(columns):
                raise ProfileError(f"{tag}: row has {len(row)} fields, expected {len(columns)}")
            values = dict(zip(columns, (cell.strip() for cell in row)))
            if any(values[column] != expected for column, expected in table["where"].items()):
                continue
            prefix = "/".join([tag, *(f"{column}={values[column]}" for column in table["key"])])
            group = groups.setdefault(prefix, {})
            for column in table["metrics"]:
                group.setdefault(column, []).append(number(values[column], f"{tag} {column}"))
        if not groups:
            raise ProfileError(f"{tag}: no rows match {dict(table['where'])}")
        for prefix, group in sorted(groups.items()):
            for column, samples in group.items():
                median_name, p95_name = distribution_names(column)
                add_metric(metrics, f"{prefix}/{median_name}", median(samples))
                add_metric(metrics, f"{prefix}/{p95_name}", percentile(samples, 0.95))
                add_metric(metrics, f"{prefix}/{column}_minimum", min(samples))
                add_metric(metrics, f"{prefix}/{column}_maximum", max(samples))
            add_metric(metrics, f"{prefix}/samples", float(len(next(iter(group.values())))))
    return metrics


def parse_observations(scenario: Scenario, output: str) -> dict[str, list[str]]:
    """Identity lines a tagged-rows scenario declares in ``observe``; each must appear exactly once."""
    if scenario.parser["kind"] == "editor-startup":
        lines = tagged_lines(output, STARTUP_READY_TAG)
        if len(lines) != 1 or len(lines[0]) != 4 or lines[0][:2] != ["StartPage", "CommandPaletteSearch"]:
            raise ProfileError("expected one Start Page and Command Palette search input completion record")
        platform_name, qt_version = lines[0][2:]
        if not re.fullmatch(r"cocoa|xcb|wayland[\w-]*", platform_name) or not re.fullmatch(r"[0-9.]+", qt_version):
            raise ProfileError("startup requires a native Qt desktop platform and a Qt version")
        return {STARTUP_READY_TAG: lines[0]}
    if scenario.parser["kind"] != "tagged-rows":
        return {}
    observations: dict[str, list[str]] = {}
    for tag in scenario.parser["observe"]:
        lines = tagged_lines(output, tag)
        if len(lines) != 1:
            raise ProfileError(f"expected one {tag} observation, found {len(lines)}")
        observations[tag] = [cell.strip() for cell in lines[0]]
    return observations


def decode_adapter(fields: Sequence[str]) -> dict[str, object]:
    """The selected RHI adapter from an R7ADAPTER observation."""
    if len(fields) not in (LEGACY_ADAPTER_FIELDS, ADAPTER_FIELDS):
        raise ProfileError(f"{ADAPTER_TAG} has {len(fields)} fields, expected {ADAPTER_FIELDS}")
    try:
        name = bytes.fromhex(fields[0]).decode("utf-8", errors="replace")
        vendor, device, driver, software_known, software = (int(field) for field in fields[1:LEGACY_ADAPTER_FIELDS])
        driver_kind = driver_id = 0
        driver_name = driver_info = conformance_version = None
        if len(fields) == ADAPTER_FIELDS:
            kind_text, id_text, name_hex, info_hex, version_text = fields[LEGACY_ADAPTER_FIELDS:]
            driver_kind, driver_id = int(kind_text), int(id_text)
            driver_name = bytes.fromhex(name_hex).decode("utf-8") or None
            driver_info = bytes.fromhex(info_hex).decode("utf-8") or None
            version = version_text.split(".")
            if len(version) != 4 or any(not part.isascii() or not part.isdecimal() or int(part) > 255 for part in version):
                raise ValueError("expected a four-component CTS version")
            conformance_version = version_text if driver_id else None
    except ValueError as error:
        raise ProfileError(f"{ADAPTER_TAG} is malformed: {error}") from error
    return {"name": name, "vendor_id": vendor, "device_id": device, "driver_version_raw": driver or None,
            "software": bool(software) if software_known else None, "driver_kind": driver_kind or None,
            "driver_id": driver_id or None, "driver_name": driver_name, "driver_info": driver_info,
            "driver_conformance_version": conformance_version}


def parse_perfetto_scopes(trace: Mapping[str, object] | Sequence[object],
                          excluding: Mapping[str, str] | None = None) -> dict[str, float]:
    """Per-scope duration distributions and frame intervals from Chrome/Perfetto JSON.

    `excluding` maps an outer scope to one nested scope. The outer scope then also reports its
    per-instance duration without that nested scope, so one dominant phase cannot hide the others.
    """
    excluding = excluding or {}
    remainders: dict[str, list[float]] = {}
    events = trace.get("traceEvents") if isinstance(trace, Mapping) else trace
    if not isinstance(events, list):
        raise ProfileError("trace has no traceEvents list")
    # Each open scope holds its name, start and the excluded nested time seen so far.
    stacks: dict[tuple[object, object], list[tuple[str, float, float]]] = {}
    durations: dict[str, list[float]] = {}
    frames: list[float] = []
    marks: dict[str, int] = {}
    for event in events:
        if not isinstance(event, dict):
            raise ProfileError("trace event is not an object")
        phase = event.get("ph")
        name = str(event.get("name", ""))
        if phase not in ("B", "E", "X", "i", "I"):
            continue
        timestamp = number(str(event.get("ts")), f"trace event {name} ts")
        stack = stacks.setdefault((event.get("pid"), event.get("tid")), [])
        if phase == "B":
            stack.append((name, timestamp, 0.0))
        elif phase == "E":
            if not stack or stack[-1][0] != name:
                raise ProfileError(f"trace end event {name} does not close the innermost open scope")
            _, started, excluded = stack.pop()
            for index in range(len(stack) - 1, -1, -1):
                outer, outer_started, outer_excluded = stack[index]
                if outer == name:
                    break  # A recursive instance: its outermost call counts the time once.
                if excluding.get(outer) == name:
                    stack[index] = (outer, outer_started, outer_excluded + timestamp - started)
                    break
            arguments = event.get("args")
            if not (isinstance(arguments, dict) and arguments.get("incomplete") is True):
                durations.setdefault(name, []).append(timestamp - started)
                if name in excluding:
                    remainders.setdefault(name, []).append(timestamp - started - excluded)
        elif phase == "X":
            durations.setdefault(name, []).append(number(str(event.get("dur")), f"trace event {name} dur"))
        elif name == FRAME_MARK:
            frames.append(timestamp)
        else:
            marks[name] = marks.get(name, 0) + 1
    for outer, inner in excluding.items():
        # A renamed or removed scope must fail instead of reporting the whole duration as the remainder.
        if outer not in remainders or inner not in durations:
            raise ProfileError(f"trace has no {inner} scope to exclude from {outer}")
        durations[f"{outer}-without-{inner}"] = remainders[outer]
    metrics: dict[str, float] = {}
    # Other instants are annotations; their counts make what a scenario saw between frame marks visible.
    for name, count in sorted(marks.items()):
        metrics[f"mark={name}/count"] = float(count)
    # Thanks to Andreas Fredriksson, More Performance, More Gameplay (CEDEC 2017,
    # pp. 13–14), for the emphasis on measuring worst cases and reproducing spikes.
    # https://deplinenoise.wordpress.com/wp-content/uploads/2017/09/fredriksson_cedec_2017_final.pdf#page=13
    # Keep the longest sample alongside each percentile summary.
    for name, values in sorted(durations.items()):
        nanoseconds = [value * NANOSECONDS_PER_MICROSECOND for value in values]
        metrics[f"scope={name}/count"] = float(len(values))
        metrics[f"scope={name}/median_ns"] = median(nanoseconds)
        metrics[f"scope={name}/p95_ns"] = percentile(nanoseconds, 0.95)
        metrics[f"scope={name}/max_ns"] = max(nanoseconds)
    if frames:
        metrics["frames/count"] = float(len(frames))
    if len(frames) > 1:
        ordered = sorted(frames)
        intervals = [(b - a) * NANOSECONDS_PER_MICROSECOND for a, b in zip(ordered, ordered[1:])]
        typical = median(intervals)
        metrics["frames/interval_median_ns"] = typical
        metrics["frames/interval_p95_ns"] = percentile(intervals, 0.95)
        metrics["frames/interval_max_ns"] = max(intervals)
        long_intervals = [interval for interval in intervals if interval > LONG_FRAME_INTERVAL_RATIO * typical]
        metrics["frames/long_interval_fraction"] = len(long_intervals) / len(intervals)
        # Thanks to Matias, “You’re calculating framerate percentiles wrong!” (Yosoygames,
        # 25 September 2023, “Solution”), for distinguishing elapsed time from frame count.
        # https://www.yosoygames.com.ar/wp/2023/09/youre-calculating-framerate-percentiles-wrong/
        # Weight the existing long-frame share by duration and keep nearest-rank p95.
        elapsed = sum(intervals)
        metrics["frames/long_interval_time_fraction"] = sum(long_intervals) / elapsed if elapsed > 0 else 0.0
    if not metrics:
        raise ProfileError("trace contains no scopes or frame marks")
    return metrics


def parse_editor_startup(trace: Mapping[str, object]) -> dict[str, float]:
    """Verify ordered GUI milestones and measure the non-overlapping startup chain."""
    events = trace["traceEvents"]
    markers = {}
    for name in (*STARTUP_BOUNDARIES, STARTUP_PAINT_MARK):
        matches = [event for event in events if event.get("ph") in ("i", "I") and event.get("name") == name]
        if len(matches) != 1:
            raise ProfileError(f"expected one startup trace marker {name}, found {len(matches)}")
        markers[name] = matches[0]
    thread = (markers["EditorStartupCaptureBegan"].get("pid"), markers["EditorStartupCaptureBegan"].get("tid"))
    if any((event.get("pid"), event.get("tid")) != thread for event in markers.values()):
        raise ProfileError("startup milestones must be recorded on the same GUI thread")
    times = {boundary: number(str(markers[name].get("ts")), name) for name, boundary in STARTUP_BOUNDARIES.items()}
    if list(times.values()) != sorted(times.values()) or times["workspace_visible"] >= times["input_accepted"]:
        raise ProfileError("startup trace milestones are out of order")
    paint = number(str(markers[STARTUP_PAINT_MARK].get("ts")), STARTUP_PAINT_MARK)
    if not times["before_show"] <= paint <= times["workspace_visible"]:
        raise ProfileError("Start Page paint must precede workspace readiness")
    # Thanks to Gene Amdahl, Validity of the Single Processor Approach to Achieving Large Scale
    # Computing Capabilities (AFIPS 1967, pp. 483-485, https://doi.org/10.1145/1465482.1465560).
    # Keep contiguous wall-clock phases and one nested candidate so a savings bound counts overlap once.
    pairs = (
        ("capture_to_visible", "capture_begin", "workspace_visible"),
        ("capture_to_input", "capture_begin", "input_accepted"),
        ("before_qt", "capture_begin", "before_qt"),
        ("qt_initialization", "before_qt", "qt_ready"),
        ("shell_setup", "qt_ready", "before_controller"),
        ("controller_construction", "before_controller", "before_window"),
        ("window_construction", "before_window", "window_constructed"),
        ("prepare_to_show", "window_constructed", "before_show"),
        ("show_to_event_loop", "before_show", "event_loop"),
        ("event_loop_to_visible", "event_loop", "workspace_visible"),
        ("visible_to_palette", "workspace_visible", "palette_visible"),
        ("palette_to_input", "palette_visible", "input_accepted"),
    )
    metrics = {f"startup/{name}_ns": (times[end] - times[begin]) * NANOSECONDS_PER_MICROSECOND
               for name, begin, end in pairs}
    catalog = [event for event in events if event.get("name") == STARTUP_CATALOG_SCOPE]
    metrics["startup/catalog_initializations"] = float(bool(catalog))
    metrics["startup/catalog_interval_ns"] = 0.0
    metrics["startup/catalog_ready_before_workspace"] = 0.0
    if catalog:
        if ([event.get("ph") for event in catalog] != ["B", "E"] or
                any((event.get("pid"), event.get("tid")) != thread or
                    (isinstance(event.get("args"), dict) and event["args"].get("incomplete") is True)
                    for event in catalog)):
            raise ProfileError("startup catalog initialization must be a complete GUI-thread scope")
        start, end = (number(str(event.get("ts")), STARTUP_CATALOG_SCOPE) for event in catalog)
        if not times["capture_begin"] <= start < end <= times["input_accepted"]:
            raise ProfileError("startup catalog scope must complete between capture and accepted input")
        metrics["startup/catalog_interval_ns"] = (end - start) * NANOSECONDS_PER_MICROSECOND
        metrics["startup/catalog_ready_before_workspace"] = float(end <= times["workspace_visible"])
    return metrics


def parse_metrics(scenario: Scenario, output: str, trace_path: Path | None) -> dict[str, float]:
    parser = scenario.parser
    kind = parser["kind"]
    trace_metrics = {}
    if scenario.trace:
        if trace_path is None or not trace_path.is_file():
            raise ProfileError("scenario did not write its requested trace")
        try:
            trace = json.loads(trace_path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as error:
            raise ProfileError(f"trace is not valid JSON: {error}") from error
        trace_metrics = parse_perfetto_scopes(trace, parser.get("excluding") if kind == "perfetto-scopes" else None)
    if kind == "editor-startup":
        if not isinstance(trace, dict):
            raise ProfileError("startup trace must be a traceEvents document")
        metrics = parse_editor_startup(trace)
    elif kind == "perfetto-scopes":
        metrics = trace_metrics
    elif kind == "key-value":
        metrics = parse_key_value(output, parser["identity"], parser["metrics"])
    elif kind == "csv":
        metrics = parse_csv(output, parser["header"], parser["key"], parser["metrics"], parser["ignore"])
    elif kind == "tagged-rows":
        metrics = parse_tagged_rows(output, parser["tables"])
    else:
        metrics = parse_regex(output, parser["pattern"])
    if not metrics:
        raise ProfileError("no metrics parsed from scenario output")
    return metrics


def summarize(samples: Sequence[float]) -> dict[str, object]:
    middle = median(samples)
    low = min(samples)
    high = max(samples)
    return {
        "median": middle,
        "min": low,
        "max": high,
        "spread": (high - low) / middle if middle > 0 else None,
        "samples": list(samples),
    }


Runner = Callable[..., subprocess.CompletedProcess]


def run_editor_startup(command: list[str], work: Path, environment: Mapping[str, str], timeout: int
                       ) -> tuple[subprocess.CompletedProcess, int | None]:
    """Timestamp the flushed input record on the launcher's clock while retaining the full log."""
    output = bytearray()
    pending = b""
    input_elapsed = None
    if os.name != "posix":
        raise ProfileError("Editor startup profiling requires a Linux or macOS desktop")
    ready_prefix = f"{STARTUP_READY_TAG},".encode("ascii")
    with selectors.DefaultSelector() as selector:
        started = time.perf_counter_ns()
        with subprocess.Popen(command, cwd=work, env=environment, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT) as process:
            try:
                selector.register(process.stdout, selectors.EVENT_READ)
                deadline = started + timeout * 1_000_000_000
                while selector.select(max(0, deadline - time.perf_counter_ns()) / 1_000_000_000):
                    chunk = os.read(process.stdout.fileno(), 65536)
                    observed = time.perf_counter_ns()
                    if not chunk:
                        remaining = max(0, deadline - observed) / 1_000_000_000
                        code = process.wait(timeout=remaining)
                        return subprocess.CompletedProcess(command, code, output.decode("utf-8", "replace")), input_elapsed
                    output.extend(chunk)
                    *lines, pending = (pending + chunk).split(b"\n")
                    if input_elapsed is None and any(line.startswith(ready_prefix) for line in lines):
                        input_elapsed = observed - started
                    if observed >= deadline:
                        break
            except subprocess.TimeoutExpired:
                pass
            finally:
                if process.poll() is None:
                    process.kill()
            raise subprocess.TimeoutExpired(command, timeout, output=output.decode("utf-8", "replace"))


def scenario_executable(build_dir: Path, relative: str) -> Path:
    executable = build_dir / relative
    if os.name == "nt":
        return executable.with_suffix(".exe")
    if platform.system() == "Darwin":
        bundle = executable.parent / f"{executable.name}.app" / "Contents" / "MacOS" / executable.name
        if bundle.is_file():
            return bundle
    return executable


def run_scenario(scenario: Scenario, build_dir: Path, output_dir: Path,
                 repetitions: int | None = None, runner: Runner = subprocess.run,
                 controlled_environment: frozenset[str] = frozenset()) -> dict[str, object]:
    """Run one scenario's warmups and measured repetitions; never raises for scenario failures.

    Inherited variables named in ``controlled_environment`` are removed before
    the scenario's own ``environment`` is applied.
    """
    count = repetitions if repetitions is not None else scenario.repetitions
    executable = scenario_executable(build_dir, scenario.executable)
    is_startup = scenario.parser["kind"] == "editor-startup"
    work = output_dir / "work" / scenario.id
    logs = output_dir / "logs"
    traces = output_dir / "traces"
    for directory in (work, logs, traces):
        directory.mkdir(parents=True, exist_ok=True)
    result: dict[str, object] = {
        "id": scenario.id, "owner": scenario.owner, "description": scenario.description,
        "command": [scenario.executable, *scenario.arguments], "warmup": scenario.warmup,
        "fixture": {"target": scenario.target, "cmake_options": dict(scenario.cmake_options),
                    "parser": scenario.parser, "requires": list(scenario.requires), "trace": scenario.trace},
        "repetitions": count, "status": "failed", "metrics": {}, "trace": None, "logs": [],
    }
    if scenario.environment:
        result["environment"] = dict(scenario.environment)
    if not executable.is_file():
        result["reason"] = f"executable {scenario.executable} was not built"
        return result
    removed = controlled_environment | environment_names([scenario])
    environment = {**{name: value for name, value in os.environ.items() if name not in removed},
                   "LUDUS_DIAGNOSTIC_INTERACTIVE": "0", **dict(scenario.environment)}
    per_metric: dict[str, list[float]] = {}
    observations: dict[str, list[str]] | None = None
    for index in range(scenario.warmup + count):
        measured = index >= scenario.warmup
        label = f"{scenario.id}-{'run' if measured else 'warmup'}-{index - scenario.warmup if measured else index}"
        trace_path = work / f"{label}.json" if scenario.trace else None
        command = [str(executable), *scenario.arguments]
        if is_startup:
            state = work / ("warm-state" if scenario.parser["state"] == "warm" else label)
            state.mkdir(exist_ok=scenario.parser["state"] == "warm")
            command.extend(["--profile-startup", str(state)])
        if trace_path is not None:
            command.extend(["--trace-output", str(trace_path)])
        log_path = logs / f"{label}.log"
        result["logs"].append(log_path.relative_to(output_dir).as_posix())
        started = time.perf_counter_ns()
        input_elapsed = None
        try:
            if is_startup:
                process, input_elapsed = run_editor_startup(command, work, environment, scenario.timeout_seconds)
            else:
                process = runner(command, cwd=work, env=environment, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 text=True, errors="replace", timeout=scenario.timeout_seconds, check=False)
        except subprocess.TimeoutExpired as error:
            log_path.write_text(str(error.output or ""), encoding="utf-8")
            result["reason"] = f"{label} exceeded {scenario.timeout_seconds}s"
            return result
        except (OSError, ProfileError) as error:
            result["reason"] = f"{label} could not start: {error}"
            return result
        elapsed = time.perf_counter_ns() - started
        log_path.write_text(process.stdout or "", encoding="utf-8")
        if process.returncode != 0:
            result["reason"] = f"{label} exited with {process.returncode}"
            if is_startup:
                result["reason"] += f". See {log_path.relative_to(output_dir).as_posix()} for the startup failure"
            return result
        try:
            metrics = parse_metrics(scenario, process.stdout or "", trace_path)
            observed = parse_observations(scenario, process.stdout or "")
            adapter = decode_adapter(observed[ADAPTER_TAG]) if ADAPTER_TAG in observed else None
            if is_startup:
                if input_elapsed is None or not metrics["startup/capture_to_input_ns"] <= input_elapsed <= elapsed:
                    raise ProfileError("no valid timed Start Page and Command Palette completion was observed")
                metrics["startup/launch_to_usable_ns"] = float(input_elapsed)
        except ProfileError as error:
            result["reason"] = f"{label}: {error}"
            return result
        if observations is not None and observed != observations:
            changed_observation = "Qt desktop profile" if is_startup else "adapter, profile or backend"
            result["reason"] = f"{label} observed a different {changed_observation} than earlier runs"
            return result
        observations = observed
        if adapter is not None and GPU_CAPABILITY in scenario.requires and adapter["software"] is True:
            result["reason"] = f"{label} selected software adapter '{adapter['name']}', not GPU evidence"
            return result
        if observed:
            result["observations"] = observed
        if adapter is not None:
            result["adapter"] = adapter
        if not measured:
            continue
        metrics["process/wall_ns"] = float(elapsed)
        if per_metric and set(metrics) != set(per_metric):
            result["reason"] = f"{label} reported a different metric set than earlier repetitions"
            return result
        for name, value in metrics.items():
            per_metric.setdefault(name, []).append(value)
        if trace_path is not None:
            kept = traces / (f"{label}.json" if is_startup else f"{scenario.id}.json")
            shutil.move(str(trace_path), kept)
            result["trace"] = kept.relative_to(output_dir).as_posix()
            if is_startup:
                result.setdefault("traces", []).append(result["trace"])
    shutil.rmtree(work, ignore_errors=True)
    result["metrics"] = {name: summarize(values) for name, values in sorted(per_metric.items())}
    result["status"] = "passed"
    return result


def git_identity(root: Path) -> dict[str, object]:
    def git(*arguments: str) -> str:
        completed = subprocess.run(["git", *arguments], cwd=root, stdout=subprocess.PIPE,
                                   stderr=subprocess.DEVNULL, text=True, check=False)
        return completed.stdout.strip() if completed.returncode == 0 else ""
    return {"commit": git("rev-parse", "HEAD") or None, "dirty": bool(git("status", "--porcelain"))}


def processor_name(system: str) -> str:
    if system == "Darwin":
        completed = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], stdout=subprocess.PIPE,
                                   stderr=subprocess.DEVNULL, text=True, check=False)
        if completed.returncode == 0 and completed.stdout.strip():
            return completed.stdout.strip()
    cpuinfo = Path("/proc/cpuinfo")
    if cpuinfo.is_file():
        for line in cpuinfo.read_text(errors="replace").splitlines():
            if line.lower().startswith("model name") and ":" in line:
                return line.split(":", 1)[1].strip()
    return platform.processor() or "unknown"


def host_identity() -> dict[str, object]:
    system = platform.system()
    return {
        "system": system, "release": platform.release(), "machine": platform.machine(),
        "processor": processor_name(system), "logical_cpus": os.cpu_count(),
        "python": platform.python_version(),
    }


def ci_identity() -> dict[str, str] | None:
    names = ("GITHUB_WORKFLOW", "GITHUB_RUN_ID", "GITHUB_RUN_ATTEMPT", "GITHUB_EVENT_NAME", "GITHUB_REF", "RUNNER_OS",
             "RUNNER_ARCH", "RUNNER_NAME", "RUNNER_ENVIRONMENT", "ImageOS", "ImageVersion")
    values = {name: os.environ[name] for name in names if os.environ.get(name)}
    return values or None


def parse_vulkan_summary(text: str) -> list[dict[str, str]]:
    """Devices from ``vulkaninfo --summary``: one entry per GPUn block."""
    fields = ("deviceName", "deviceType", "vendorID", "deviceID", "driverName", "driverInfo", "apiVersion")
    devices: list[dict[str, str]] = []
    for line in text.splitlines():
        stripped = line.strip()
        if re.match(r"^GPU[0-9]+:$", stripped):
            devices.append({})
        elif devices and "=" in stripped:
            name, value = (part.strip() for part in stripped.split("=", 1))
            if name in fields:
                devices[-1][name] = value
    return [device for device in devices if device]


def parse_display_profile(text: str) -> list[dict[str, str]]:
    """GPUs from macOS ``system_profiler SPDisplaysDataType -json``."""
    try:
        entries = json.loads(text).get("SPDisplaysDataType", [])
    except (ValueError, AttributeError):
        return []
    fields = {"sppci_model": "model", "spdisplays_vendor": "vendor", "sppci_cores": "cores",
              "spdisplays_mtlgpufamilysupport": "metal_family", "sppci_device_type": "type"}
    return [{label: str(entry[key]) for key, label in fields.items() if key in entry}
            for entry in entries if isinstance(entry, dict)]


def observe_system_gpus(system: str, runner: Runner = subprocess.run) -> list[dict[str, str]]:
    """Best-effort OS report of the host GPUs; empty when the tool is missing or fails. Never raises."""
    if system == "Darwin":
        command, parse = ["system_profiler", "SPDisplaysDataType", "-json"], parse_display_profile
    elif shutil.which("vulkaninfo"):
        command, parse = ["vulkaninfo", "--summary"], parse_vulkan_summary
    else:
        return []
    try:
        completed = runner(command, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, errors="replace",
                           timeout=SYSTEM_PROBE_TIMEOUT_SECONDS, check=False)
    except (OSError, subprocess.TimeoutExpired):
        return []
    return parse(completed.stdout or "") if completed.returncode == 0 else []


def read_text_or_none(path: Path) -> str | None:
    try:
        return path.read_text(errors="replace").strip()
    except OSError:
        return None


def observe_linux_conditions(sysfs: Path) -> dict[str, object]:
    """Power source, cpufreq governors and boost from sysfs; a value is None when sysfs does not report it."""
    mains = [read_text_or_none(supply / "online") for supply in sorted((sysfs / "class/power_supply").glob("*"))
             if read_text_or_none(supply / "type") == "Mains"]
    power_source = None
    if mains:
        power_source = "ac" if "1" in mains else "battery"
    governors = sorted({governor for governor in (
        read_text_or_none(path) for path in (sysfs / "devices/system/cpu").glob("cpu[0-9]*/cpufreq/scaling_governor"))
        if governor})
    boost = read_text_or_none(sysfs / "devices/system/cpu/cpufreq/boost")
    no_turbo = read_text_or_none(sysfs / "devices/system/cpu/intel_pstate/no_turbo")
    cpu_boost = None
    if boost in ("0", "1"):
        cpu_boost = boost == "1"
    elif no_turbo in ("0", "1"):
        cpu_boost = no_turbo == "0"
    return {"power_source": power_source, "cpu_frequency_governors": governors or None, "cpu_boost": cpu_boost,
            "low_power_mode": None}


def observe_macos_conditions(runner: Runner) -> dict[str, object]:
    """Power source and Low Power Mode from ``pmset``; a value is None when pmset does not report it."""
    def pmset(*arguments: str) -> str:
        try:
            completed = runner(["pmset", "-g", *arguments], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                               text=True, errors="replace", timeout=SYSTEM_PROBE_TIMEOUT_SECONDS, check=False)
        except (OSError, subprocess.TimeoutExpired):
            return ""
        return (completed.stdout or "") if completed.returncode == 0 else ""

    battery = pmset("batt")
    power_source = "ac" if "'AC Power'" in battery else "battery" if "'Battery Power'" in battery else None
    low_power = re.search(r"^\s*lowpowermode\s+([01])\s*$", pmset(), re.MULTILINE)
    return {"power_source": power_source, "cpu_frequency_governors": None, "cpu_boost": None,
            "low_power_mode": low_power.group(1) == "1" if low_power else None}


def observe_host_conditions(system: str, sysfs: Path = Path("/sys"), runner: Runner = subprocess.run
                            ) -> dict[str, object]:
    """Best-effort host state that moves timings between sessions. Never raises."""
    if system == "Linux":
        return observe_linux_conditions(sysfs)
    if system == "Darwin":
        return observe_macos_conditions(runner)
    return {name: None for name in COMPARED_HOST_CONDITIONS}


def read_load_average() -> float | None:
    try:
        return os.getloadavg()[0]
    except (AttributeError, OSError):
        return None


def condition_differences(report: Mapping[str, object], baseline: Mapping[str, object]) -> list[str]:
    """Compared host conditions both reports know and that differ; older reports record none."""
    current = report.get("host_conditions") or {}
    previous = baseline.get("host_conditions") or {}
    return [name for name in COMPARED_HOST_CONDITIONS
            if current.get(name) is not None and previous.get(name) is not None and current[name] != previous[name]]


def describe_host_conditions(conditions: Mapping[str, object]) -> str:
    parts = []
    if conditions.get("power_source") is not None:
        parts.append(f"power {conditions['power_source']}")
    if conditions.get("cpu_frequency_governors"):
        parts.append(f"CPU governor {', '.join(conditions['cpu_frequency_governors'])}")
    if conditions.get("cpu_boost") is not None:
        parts.append(f"boost {'on' if conditions['cpu_boost'] else 'off'}")
    if conditions.get("low_power_mode") is not None:
        parts.append(f"Low Power Mode {'on' if conditions['low_power_mode'] else 'off'}")
    load = conditions.get("load_average_1m") or {}
    if load.get("start") is not None and load.get("end") is not None:
        parts.append(f"1-minute load average {load['start']:.2f} at start, {load['end']:.2f} at end")
    return "; ".join(parts) or "not reported by this host"


def device_identity(declared: str | None, capabilities: set[str], system_gpus: Sequence[Mapping[str, str]],
                    results: Sequence[Mapping[str, object]]) -> dict[str, object]:
    adapters: list[object] = []
    for entry in results:
        adapter = entry.get("adapter")
        if adapter is not None and adapter not in adapters:
            adapters.append(adapter)
    return {
        "declared": declared,
        "gpu_classes": sorted(capability for capability in capabilities if GPU_CLASS.match(capability)),
        "system_reported": list(system_gpus),
        "engine_adapters": adapters,
    }


def prepare_output(output_dir: Path) -> None:
    """Reset a directory this runner owns; refuse to clear anything else."""
    if output_dir.exists():
        if not output_dir.is_dir():
            raise ProfileError(f"{output_dir} is not a directory")
        if any(output_dir.iterdir()) and not (output_dir / OUTPUT_MARKER).is_file():
            raise ProfileError(f"{output_dir} is not empty and was not written by profile-engine; choose another --output")
        shutil.rmtree(output_dir)
    output_dir.mkdir(parents=True)
    (output_dir / OUTPUT_MARKER).write_text("Generated by ./scripts/profile-engine; safe to delete.\n", encoding="utf-8")


def load_report(path: Path) -> dict[str, object]:
    try:
        report = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise ProfileError(f"cannot read report {path}: {error}") from error
    if not isinstance(report, dict) or report.get("schema") != SCHEMA_VERSION or not isinstance(report.get("scenarios"), list):
        raise ProfileError(f"{path} is not a schema {SCHEMA_VERSION} runtime profile report")
    return report


def compare(report: Mapping[str, object], baseline: Mapping[str, object],
            notice_fraction: float = DEFAULT_NOTICE_FRACTION) -> dict[str, dict[str, dict[str, object]]]:
    """Median deltas for metrics present in both passed runs, keyed by scenario then metric."""
    previous = {entry["id"]: entry for entry in baseline["scenarios"]
                if isinstance(entry, dict) and entry.get("status") == "passed"}
    deltas: dict[str, dict[str, dict[str, object]]] = {}
    for entry in report["scenarios"]:
        old = previous.get(entry["id"])
        if entry["status"] != "passed" or old is None:
            continue
        for name, current in entry["metrics"].items():
            is_tail = "/p95_" in name or "_p95_" in name or name.startswith("p95_")
            if is_tail and report.get("percentile_method") != baseline.get("percentile_method"):
                continue
            before = old.get("metrics", {}).get(name)
            if not isinstance(before, dict) or not isinstance(before.get("median"), (int, float)):
                continue
            separated = current["min"] > before["max"] or current["max"] < before["min"]
            difference = current["median"] - before["median"]
            if name.endswith(SHARE_SUFFIX):
                deltas.setdefault(entry["id"], {})[name] = {
                    "baseline_median": before["median"],
                    "fraction": difference / before["median"] if before["median"] else None,
                    "difference": difference,
                    "notable": separated and abs(difference) >= SHARE_MINIMUM_EFFECT,
                }
                continue
            if not before["median"]:
                continue
            fraction = difference / before["median"]
            trace_derived = name.startswith(TRACE_METRIC_PREFIXES) and name != "startup/launch_to_usable_ns"
            resolvable = (not trace_derived or not name.endswith(NANOSECOND_SUFFIXES)
                          or abs(current["median"] - before["median"]) >= TRACE_MINIMUM_EFFECT_NS)
            deltas.setdefault(entry["id"], {})[name] = {
                "baseline_median": before["median"],
                "fraction": fraction,
                "notable": separated and resolvable and abs(fraction) >= notice_fraction,
            }
    return deltas


def same_host(report: Mapping[str, object], baseline: Mapping[str, object]) -> bool:
    """Same host and declared device; reports from before device identity count as undeclared."""
    keys = ("system", "machine", "processor", "logical_cpus")
    device = (report.get("device") or {}).get("declared")
    return (all(report["host"].get(key) == baseline.get("host", {}).get(key) for key in keys)
            and device == (baseline.get("device") or {}).get("declared"))


def format_value(name: str, value: float) -> str:
    if name.endswith(SHARE_SUFFIX):
        return f"{value:.1%}"
    if name.endswith(NANOSECOND_SUFFIXES):
        for unit, scale in (("s", 1e9), ("ms", 1e6), ("µs", 1e3)):
            if abs(value) >= scale:
                return f"{value / scale:.3g} {unit}"
        return f"{value:.3g} ns"
    return f"{value:.6g}"


def render_summary(report: Mapping[str, object]) -> str:
    scenarios = report["scenarios"]
    counts = {status: sum(entry["status"] == status for entry in scenarios) for status in ("passed", "failed", "skipped")}
    commit = (report["git"].get("commit") or "unknown")[:12]
    host = report["host"]
    lines = [
        f"## Runtime profile: {report['preset']}",
        "",
        f"Commit `{commit}`{' (dirty)' if report['git'].get('dirty') else ''} on {host['system']} {host['machine']}, "
        f"{host['processor']}, {host['logical_cpus']} logical CPUs. "
        f"{counts['passed']} passed, {counts['failed']} failed, {counts['skipped']} skipped.",
    ]
    device = report.get("device") or {}
    if device.get("declared"):
        classes = ", ".join(f"`{name}`" for name in device.get("gpu_classes", [])) or "no GPU class"
        adapters = "; ".join(
            f"{adapter['name']}{' (software)' if adapter.get('software') else ''}"
            + (f", driver {adapter['driver_name']}" if adapter.get("driver_name") else "")
            for adapter in device.get("engine_adapters", [])
        ) or "not observed"
        lines += ["", f"Device: {device['declared']} ({classes}). Engine-selected adapter: {adapters}."]
    if "host_conditions" in report:
        lines += ["", f"Host conditions: {describe_host_conditions(report['host_conditions'])}."]
    lines += [
        "",
        "Timings are report-only until a device lane calibrates a variability bound. A change is marked notable when the "
        f"median moved at least {DEFAULT_NOTICE_FRACTION:.0%}, the repetition ranges do not overlap and a "
        f"trace-derived shift exceeds {TRACE_MINIMUM_EFFECT_NS:.0f} ns of clock resolution.",
    ]
    baseline = report.get("baseline")
    if baseline:
        lines += ["", f"Baseline: commit `{(baseline.get('commit') or 'unknown')[:12]}`"
                  + ("" if baseline.get("same_host") else " (different host identity; deltas are indicative only)") + "."]
        if baseline.get("condition_differences"):
            lines += [f"Host conditions differ from the baseline ({', '.join(baseline['condition_differences'])}); "
                      "rerun both sides under the same conditions before acting on a change."]
        if baseline.get("same_percentiles", True) is False:
            lines += ["Percentile convention changed; p95 deltas are omitted until the next matching baseline."]
    lines += ["", "| Scenario | Status | Runs | Median elapsed | Notable changes |", "| --- | --- | --- | --- | --- |"]
    deltas = report.get("comparison", {})
    for entry in scenarios:
        wall = entry["metrics"].get("process/wall_ns") if entry["status"] == "passed" else None
        startup = entry["metrics"].get("startup/launch_to_usable_ns")
        notable = [name for name, delta in deltas.get(entry["id"], {}).items() if delta["notable"]]
        detail = entry.get("reason", "") if entry["status"] != "passed" else (", ".join(notable) or "none")
        duration = format_value("wall_ns", wall["median"]) if wall else "-"
        if startup:
            duration = f"{format_value('launch_to_usable_ns', startup['median'])} to usable"
        lines.append(f"| `{entry['id']}` | {entry['status']} | {entry['repetitions']} | {duration} | {detail} |")
    for entry in scenarios:
        if entry["status"] != "passed":
            continue
        lines += ["", f"<details><summary><code>{entry['id']}</code> metrics</summary>", "",
                  "| Metric | Median | Min | Max | Spread | Baseline | Change |", "| --- | --- | --- | --- | --- | --- | --- |"]
        for name, metric in entry["metrics"].items():
            delta = deltas.get(entry["id"], {}).get(name)
            spread = f"{metric['spread']:.1%}" if metric["spread"] is not None else "-"
            change = "-"
            if delta:
                shift = (f"{delta['difference'] * 100:+.1f} points" if "difference" in delta
                         else f"{delta['fraction']:+.1%}")
                change = f"{shift}{' **notable**' if delta['notable'] else ''}"
            lines.append(f"| `{name}` | {format_value(name, metric['median'])} | {format_value(name, metric['min'])} | "
                         f"{format_value(name, metric['max'])} | {spread} | "
                         f"{format_value(name, delta['baseline_median']) if delta else '-'} | {change} |")
        lines += ["", "</details>"]
    return "\n".join(lines) + "\n"


def run_scenarios(root: Path, preset: str, build_dir: Path, output_dir: Path,
                  selection: Sequence[tuple[Scenario, str | None]], capabilities: set[str], *,
                  compiler: str, repetitions: int | None = None, baseline_path: Path | None = None,
                  device: str | None = None, controlled_environment: frozenset[str] | None = None,
                  runner: Runner = subprocess.run,
                  system_gpus: Callable[[], list[dict[str, str]]] | None = None,
                  host_conditions: Callable[[], dict[str, object]] | None = None) -> dict[str, object]:
    """Run the selected scenarios into a fresh output directory and write report.json and summary.md.

    ``device`` is the lane's declared adapter/driver identity. ``controlled_environment``
    defaults to the variables the selected scenarios set. ``system_gpus`` overrides
    the OS GPU probe and ``host_conditions`` the power/CPU-frequency probe (tests pass stubs).
    """
    if controlled_environment is None:
        controlled_environment = environment_names([scenario for scenario, _ in selection])
    baseline = load_report(baseline_path) if baseline_path is not None else None
    prepare_output(output_dir)
    conditions = dict(host_conditions() if host_conditions is not None else observe_host_conditions(platform.system()))
    load_at_start = read_load_average()
    results: list[dict[str, object]] = []
    for scenario, skip_reason in selection:
        if skip_reason is not None:
            print(f"Skipping {scenario.id}: {skip_reason}", flush=True)
            results.append({"id": scenario.id, "owner": scenario.owner, "description": scenario.description,
                            "status": "skipped", "reason": skip_reason, "repetitions": 0, "metrics": {}})
            continue
        print(f"Running {scenario.id} ({scenario.warmup} warmup, "
              f"{repetitions if repetitions is not None else scenario.repetitions} measured)", flush=True)
        result = run_scenario(scenario, build_dir, output_dir, repetitions, runner, controlled_environment)
        print(f"  {result['status']}{': ' + str(result['reason']) if result.get('reason') else ''}", flush=True)
        results.append(result)
    shutil.rmtree(output_dir / "work", ignore_errors=True)
    conditions["load_average_1m"] = {"start": load_at_start, "end": read_load_average()}
    report: dict[str, object] = {
        "schema": SCHEMA_VERSION,
        "created_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "timing_policy": "report-only",
        "percentile_method": PERCENTILE_METHOD,
        "preset": preset,
        "compiler": compiler,
        "git": git_identity(root),
        "host": host_identity(),
        "host_conditions": conditions,
        "ci": ci_identity(),
        "capabilities": sorted(capabilities),
        "device": device_identity(device, capabilities,
                                  system_gpus() if system_gpus is not None else observe_system_gpus(platform.system()),
                                  results),
        "scenarios": results,
    }
    if baseline is not None:
        report["baseline"] = {"commit": baseline.get("git", {}).get("commit"), "created_utc": baseline.get("created_utc"),
                              "same_host": same_host(report, baseline),
                              "same_percentiles": report["percentile_method"] == baseline.get("percentile_method"),
                              "condition_differences": condition_differences(report, baseline)}
        report["comparison"] = compare(report, baseline)
    (output_dir / "report.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    (output_dir / "summary.md").write_text(render_summary(report), encoding="utf-8")
    return report
