#!/usr/bin/env python3
"""Turn a ctest log and a device identity into GPU coverage ledger rows.

The GPU coverage ledger (docs/development/gpu-coverage-ledger.md) records the
latest evidence for each backend and capability pair. This script reads one
ctest log (``ctest -V`` or plain ctest output, raw or as a GitHub Actions job
log) and a JSON record of the device that produced it, and writes:

* a **passed** row for each capability that a mapped test proved: the test
  passed and did not report the capability unavailable;
* a **gap** row for each capability that a test reported unavailable with the
  uniform skip form ``[capability-unavailable:<capability>]``;
* a **failed** row when a test mapped to the capability failed, and an
  **inconsistent** row when one test proved a capability that another test on
  the same device reported unavailable.

``config/gpu_capabilities.json`` lists the capability identifiers and maps
CTest test names to the capabilities whose passing run proves them. Skipped
tests that name no capability are listed separately as unclassified; they are
never counted as evidence. Logs recorded before the uniform form existed are
read through ``LEGACY_MESSAGES``.

Usage::

    python3 scripts/python/gpu_coverage.py --log ctest.log --device device.json
    python3 scripts/python/gpu_coverage.py --log ctest.log --device device.json --format json

The exit status is 0 when rows were written, 1 when a mapped test failed or
the evidence is inconsistent, and 2 for unreadable or invalid inputs.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

REPOSITORY_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_CAPABILITIES = REPOSITORY_ROOT / "config" / "gpu_capabilities.json"

# The uniform capability skip: ``[capability-unavailable:<capability>] <reason>``.
# Put the tag first in the message, so a reporter that wraps long messages
# (Catch2 wraps at 80 columns) keeps it on one line.
CAPABILITY_TAG = re.compile(r"\[capability-unavailable:([a-z0-9]+(?:-[a-z0-9]+)*)\]")

# Skip messages in logs recorded before the uniform form. Match whole messages
# only; new tests use CAPABILITY_TAG.
LEGACY_MESSAGES = {
    "Native ray queries unavailable on this adapter": "inline-ray-queries",
    "Native ray queries unavailable": "inline-ray-queries",
    "Native ray queries are unavailable": "inline-ray-queries",
    "Optional native ray queries unavailable": "inline-ray-queries",
    "Native inline ray queries unavailable": "inline-ray-queries",
    "Hardware ray queries unavailable": "inline-ray-queries",
}

BACKENDS = ("Metal", "Vulkan", "D3D12", "WebGPU", "WebGL 2")
ADAPTER_KINDS = ("physical", "software", "paravirtual")
SOURCES = ("hosted-ci", "device-lane", "manual", "contributor")
IDENTITY_FIELDS = ("backend", "adapter", "device", "driver", "os", "source", "commit", "date", "evidence")

PASSED = "passed"
GAP = "gap"
FAILED = "failed"
INCONSISTENT = "inconsistent"
# A disabled test neither proves nor fails a capability.
DISABLED = "Disabled"

# GitHub Actions job logs prefix each line with an ISO-8601 timestamp; `gh run
# view --log` adds the job and step names before it.
ACTIONS_PREFIX = re.compile(r"^(?:[^\t\n]*\t[^\t\n]*\t)?﻿?\d{4}-\d\d-\d\dT[0-9:.]+Z ?")
ANSI_ESCAPE = re.compile(r"\x1b\[[0-9;]*[A-Za-z]|\^\[\[[0-9;]*[A-Za-z]")
TEST_PROJECT = re.compile(r"^Test project ")
TEST_START = re.compile(r"^\s*Start\s+(\d+):\s+(.+?)\s*$")
# `1/4 Test #3: name ....***Skipped   0.08 sec`. A passing test reads `Passed`;
# others read ***Failed, ***Skipped, ***Not Run, ***Timeout or ***Exception,
# possibly followed by a reason.
TEST_RESULT = re.compile(r"^\s*\d+/\d+\s+Test\s+#(?P<number>\d+):\s+(?P<body>.*?)"
                         r"(?:\*{3}(?P<bad>Not Run|[A-Za-z]+)|(?<=[\s.])(?P<good>Passed))\b(?P<rest>.*?)"
                         r"\s+[0-9.]+\s+sec\s*$")
TEST_OUTPUT = re.compile(r"^(\d+): ?(.*)$")
ADAPTER_LINE = re.compile(r"\b(" + "|".join(re.escape(backend) for backend in BACKENDS) + r") adapter: (.+?)\s*$")


class InputError(Exception):
    """An input file is missing, unreadable or does not follow its contract."""


@dataclass
class TestRecord:
    """One CTest test as the log reports it."""

    name: str
    status: str = ""
    unavailable: set[str] = field(default_factory=set)


@dataclass
class LogReport:
    """What a ctest log shows: test results, capability skips and adapters."""

    tests: dict[str, TestRecord] = field(default_factory=dict)
    unattributed: set[str] = field(default_factory=set)
    adapters: set[tuple[str, str]] = field(default_factory=set)


@dataclass(frozen=True)
class CapabilityMap:
    """Capability identifiers and the tests whose passing run proves them."""

    capabilities: tuple[str, ...]
    tests: tuple[tuple[re.Pattern[str], tuple[str, ...]], ...]

    def proved_by(self, test_name: str) -> set[str]:
        """Return the capabilities a passing run of ``test_name`` proves."""
        proved: set[str] = set()
        for pattern, capabilities in self.tests:
            if pattern.search(test_name) is not None:
                proved.update(capabilities)
        return proved


@dataclass(frozen=True)
class LedgerRow:
    """One backend and capability pair with the evidence for it."""

    backend: str
    capability: str
    status: str
    adapter: str
    device: str
    driver: str
    os: str
    source: str
    commit: str
    date: str
    evidence: str
    tests: tuple[str, ...]

    def to_json(self) -> dict:
        return {
            "backend": self.backend,
            "capability": self.capability,
            "status": self.status,
            "adapter": self.adapter,
            "device": self.device,
            "driver": self.driver,
            "os": self.os,
            "source": self.source,
            "commit": self.commit,
            "date": self.date,
            "evidence": self.evidence,
            "tests": list(self.tests),
        }


def strip_line(line: str) -> str:
    """Remove a GitHub Actions timestamp prefix and terminal colour codes."""
    return ANSI_ESCAPE.sub("", ACTIONS_PREFIX.sub("", line.rstrip("\r\n")))


def find_unavailable(text: str) -> set[str]:
    """Return the capabilities a line of test output reports unavailable."""
    found = set(CAPABILITY_TAG.findall(text))
    if len(found) == 0:
        message = text.strip()
        # A logger prefixes `HH:MM:SS.mmm [Thread] [LEVEL] [Category] `.
        message = re.sub(r"^.*\[[A-Za-z0-9]+\] ", "", message)
        capability = LEGACY_MESSAGES.get(message)
        if capability is not None:
            found.add(capability)
    return found


def read_log(text: str) -> LogReport:
    """Parse ctest output into per-test results and capability skips.

    Output lines carry their test number under ``ctest -V`` (``3: text``).
    Without it, a line belongs to the one test that has started and not yet
    finished; with none or several running, its capability skips are kept as
    unattributed. Each ``Test project`` line starts a new ctest run, which
    numbers its tests again.
    """
    report = LogReport()
    numbers: dict[str, str] = {}
    running: list[str] = []

    def record(name: str) -> TestRecord:
        if name not in report.tests:
            report.tests[name] = TestRecord(name)
        return report.tests[name]

    for raw_line in text.splitlines():
        line = strip_line(raw_line)
        if TEST_PROJECT.match(line) is not None:
            numbers = {}
            running = []
            continue
        start = TEST_START.match(line)
        if start is not None:
            numbers[start.group(1)] = start.group(2)
            running.append(start.group(2))
            record(start.group(2))
            continue
        result = TEST_RESULT.match(line)
        if result is not None:
            name = numbers.get(result.group("number"), result.group("body").rstrip(" ."))
            status = result.group("good") or result.group("bad")
            if status == "Not Run" and "(Disabled)" in result.group("rest"):
                status = DISABLED
            record(name).status = status
            if name in running:
                running.remove(name)
            continue
        adapter = ADAPTER_LINE.search(line)
        if adapter is not None:
            report.adapters.add((adapter.group(1), adapter.group(2)))
        output = TEST_OUTPUT.match(line)
        owner = None
        content = line
        if output is not None and output.group(1) in numbers:
            owner = numbers[output.group(1)]
            content = output.group(2)
        elif len(running) == 1:
            owner = running[0]
        unavailable = find_unavailable(content)
        if len(unavailable) == 0:
            continue
        if owner is None:
            report.unattributed.update(unavailable)
        else:
            record(owner).unavailable.update(unavailable)
    return report


def load_capabilities(path: Path) -> CapabilityMap:
    """Read and validate ``config/gpu_capabilities.json``."""
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise InputError(f"cannot read capability map {path}: {error}") from error
    capabilities = tuple(data.get("capabilities", {}))
    if len(capabilities) == 0:
        raise InputError(f"{path} declares no capabilities")
    for capability in capabilities:
        if CAPABILITY_TAG.fullmatch(f"[capability-unavailable:{capability}]") is None:
            raise InputError(f"{path}: capability {capability!r} is not lower-case kebab-case")
    tests = []
    for entry in data.get("tests", []):
        try:
            pattern = re.compile(entry["pattern"])
            mapped = tuple(entry["capabilities"])
        except (KeyError, TypeError, re.error) as error:
            raise InputError(f"{path}: invalid test entry {entry!r}: {error}") from error
        unknown = [capability for capability in mapped if capability not in capabilities]
        if len(unknown) != 0:
            raise InputError(f"{path}: test {entry['pattern']!r} names undeclared capabilities {unknown}")
        tests.append((pattern, mapped))
    return CapabilityMap(capabilities, tuple(tests))


def load_identity(path: Path) -> dict[str, str]:
    """Read and validate a recorded device identity."""
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise InputError(f"cannot read device identity {path}: {error}") from error
    if not isinstance(data, dict):
        raise InputError(f"{path}: the device identity must be a JSON object")
    missing = [name for name in IDENTITY_FIELDS if not isinstance(data.get(name), str) or data[name].strip() == ""]
    if len(missing) != 0:
        raise InputError(f"{path}: missing or empty fields {missing}")
    if data["backend"] not in BACKENDS:
        raise InputError(f"{path}: backend {data['backend']!r} is not one of {list(BACKENDS)}")
    if data["adapter"] not in ADAPTER_KINDS:
        raise InputError(f"{path}: adapter {data['adapter']!r} is not one of {list(ADAPTER_KINDS)}")
    if data["source"] not in SOURCES:
        raise InputError(f"{path}: source {data['source']!r} is not one of {list(SOURCES)}")
    return {name: data[name].strip() for name in IDENTITY_FIELDS}


def check_adapters(report: LogReport, identity: dict[str, str]) -> list[str]:
    """Return warnings when the log names an adapter the identity does not."""
    warnings = []
    for backend, name in sorted(report.adapters):
        if backend != identity["backend"] or name not in identity["device"]:
            warnings.append(f"the log reports {backend} adapter {name!r}, but the identity records "
                            f"{identity['backend']} {identity['device']!r}")
    return warnings


def build_rows(report: LogReport, capability_map: CapabilityMap, identity: dict[str, str]) -> tuple[list[LedgerRow], list[str]]:
    """Return ledger rows and the skipped tests that named no capability."""
    proved: dict[str, set[str]] = {}
    unavailable: dict[str, set[str]] = {}
    failed: dict[str, set[str]] = {}
    unclassified = []
    for test in report.tests.values():
        mapped = capability_map.proved_by(test.name)
        for capability in test.unavailable:
            unavailable.setdefault(capability, set()).add(test.name)
        if test.status == "Passed":
            for capability in mapped - test.unavailable:
                proved.setdefault(capability, set()).add(test.name)
        elif test.status == "Skipped":
            if len(test.unavailable) == 0:
                unclassified.append(test.name)
        elif test.status not in ("", DISABLED):
            for capability in mapped:
                failed.setdefault(capability, set()).add(test.name)
    for capability in report.unattributed:
        unavailable.setdefault(capability, set()).add("(unattributed)")

    unknown = sorted((set(unavailable) | set(proved) | set(failed)) - set(capability_map.capabilities))
    if len(unknown) != 0:
        raise InputError(f"the log names capabilities missing from the capability map: {unknown}")

    rows = []
    for capability in capability_map.capabilities:
        if capability in failed:
            status, tests = FAILED, failed[capability]
        elif capability in proved and capability in unavailable:
            status, tests = INCONSISTENT, proved[capability] | unavailable[capability]
        elif capability in proved:
            status, tests = PASSED, proved[capability]
        elif capability in unavailable:
            status, tests = GAP, unavailable[capability]
        else:
            continue
        rows.append(LedgerRow(identity["backend"], capability, status, identity["adapter"], identity["device"],
                              identity["driver"], identity["os"], identity["source"], identity["commit"],
                              identity["date"], identity["evidence"], tuple(sorted(tests))))
    return rows, sorted(unclassified)


def format_markdown(rows: list[LedgerRow]) -> str:
    """Return rows in the ledger table's column order, without the header."""
    lines = []
    for row in rows:
        cells = [row.backend, f"`{row.capability}`", row.status.capitalize(), row.adapter, row.device, row.driver,
                 row.os, row.source, f"`{row.commit[:9]}`", row.date, f"[log]({row.evidence})", ""]
        lines.append("| " + " | ".join(cell.replace("|", "\\|") for cell in cells) + " |")
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--log", type=Path, required=True, help="ctest output or a GitHub Actions job log")
    parser.add_argument("--device", type=Path, required=True, help="JSON device identity for the run")
    parser.add_argument("--capabilities", type=Path, default=DEFAULT_CAPABILITIES, help="capability map")
    parser.add_argument("--format", choices=("markdown", "json"), default="markdown")
    arguments = parser.parse_args(argv)
    try:
        capability_map = load_capabilities(arguments.capabilities)
        identity = load_identity(arguments.device)
        try:
            text = arguments.log.read_text(encoding="utf-8", errors="replace")
        except OSError as error:
            raise InputError(f"cannot read log {arguments.log}: {error}") from error
        report = read_log(text)
        rows, unclassified = build_rows(report, capability_map, identity)
    except InputError as error:
        print(f"gpu_coverage: {error}", file=sys.stderr)
        return 2
    warnings = check_adapters(report, identity)
    if arguments.format == "json":
        print(json.dumps({"rows": [row.to_json() for row in rows], "unclassified_skips": unclassified,
                          "warnings": warnings}, indent=2))
    else:
        print(format_markdown(rows))
        for name in unclassified:
            print(f"gpu_coverage: {name} skipped without naming a capability", file=sys.stderr)
    for warning in warnings:
        print(f"gpu_coverage: warning: {warning}", file=sys.stderr)
    return 1 if any(row.status in (FAILED, INCONSISTENT) for row in rows) else 0


if __name__ == "__main__":
    raise SystemExit(main())
