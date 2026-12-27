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
  the same device reported unavailable, or the device evidence conflicts.

``config/gpu_capabilities.json`` lists the capability identifiers and maps
CTest test names to the capabilities whose passing run proves them. Skipped
tests that name no capability are listed separately as unclassified; they are
never counted as evidence. Logs recorded before the uniform form existed are
read through ``LEGACY_MESSAGES``.

Usage::

    python3 scripts/python/gpu_coverage.py --log ctest.log --device device.json
    python3 scripts/python/gpu_coverage.py --log ctest.log --device device.json --format json

The exit status is 1 for failed or incomplete mapped attempts or conflicting
evidence, 2 for unreadable or invalid inputs, and 0 otherwise.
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
# CTest can omit the progress counter on --repeat attempts.
TEST_RESULT = re.compile(r"^\s*(?:\d+/\d+\s+)?Test\s+#(?P<number>\d+):\s+(?P<body>.*?)"
                         r"(?:\*{3}(?P<bad>Not Run|[A-Za-z]+)|(?<=[\s.])(?P<good>Passed))\b(?P<rest>.*?)"
                         r"\s+[0-9.]+\s+sec\s*$")
# A bare HH:MM:SS logger timestamp is not a CTest prefix.
TEST_OUTPUT = re.compile(r"^\s*(\d+):(?!\d\d:\d\d) ?(.*)$")
ADAPTER_LINE = re.compile(r"\b(" + "|".join(re.escape(backend) for backend in BACKENDS) + r") adapter: (.+?)\s*$")


class InputError(Exception):
    """An input file is missing, unreadable or does not follow its contract."""


@dataclass
class TestRecord:
    """A single attempt, identified by its first line even when CTest reuses a number."""

    project: int
    number: str
    line: int
    name: str
    status: str = "Incomplete"
    unavailable: set[str] = field(default_factory=set)

    def to_json(self) -> dict:
        return {"project": self.project, "number": self.number, "line": self.line, "name": self.name,
                "status": self.status, "unavailable": sorted(self.unavailable)}


@dataclass
class LogReport:
    """What a ctest log shows: test results, capability skips and adapters."""

    attempts: list[TestRecord] = field(default_factory=list)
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
    project = 0
    running: dict[str, TestRecord] = {}

    for line_number, raw_line in enumerate(text.splitlines(), start=1):
        line = strip_line(raw_line)
        if TEST_PROJECT.match(line) is not None:
            project += 1
            running.clear()
            continue
        start = TEST_START.match(line)
        if start is not None:
            number, name = start.groups()
            attempt = TestRecord(project, number, line_number, name)
            report.attempts.append(attempt)
            running[number] = attempt
            continue
        result = TEST_RESULT.match(line)
        if result is not None:
            number = result.group("number")
            name = result.group("body").rstrip(" .")
            attempt = running.pop(number, None)
            if attempt is None or attempt.name != name:
                # Plain summaries can have no Start. Leave an unmatched Start incomplete.
                attempt = TestRecord(project, number, line_number, name)
                report.attempts.append(attempt)
            status = result.group("good") or result.group("bad")
            if status == "Not Run" and "(Disabled)" in result.group("rest"):
                status = DISABLED
            attempt.status = status
            continue
        adapter = ADAPTER_LINE.search(line)
        if adapter is not None:
            report.adapters.add(adapter.groups())
        output = TEST_OUTPUT.match(line)
        if output is not None:
            owner = running.get(output.group(1))
            content = output.group(2)
        else:
            owner = next(iter(running.values())) if len(running) == 1 else None
            content = line
        unavailable = find_unavailable(content)
        if owner is None:
            report.unattributed.update(unavailable)
        else:
            owner.unavailable.update(unavailable)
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
    """Reject conflicting evidence. An absent adapter line supplies no cross-check."""
    conflicts = []
    device = identity["device"]
    # Device-lane records append the PCI vendor and device IDs to the reported name.
    expected = re.sub(r" \([0-9a-fA-F]{4}:[0-9a-fA-F]{4}\)$", "", device)
    for backend, name in sorted(report.adapters):
        if backend != identity["backend"] or name not in (device, expected):
            conflicts.append(f"the log reports {backend} adapter {name!r}, but the identity records "
                             f"{identity['backend']} {device!r}")
    # These names identify non-physical adapters even when the device record
    # and the log repeat the same name. Unknown names do not imply hardware.
    kind = None
    if re.search(r"\b(llvmpipe|lavapipe|swiftshader|warp|microsoft basic render driver)\b", device, re.I):
        kind = "software"
    elif re.search(r"\b(paravirtual(?:ized)?|virtio|virgl)\b", device, re.I):
        kind = "paravirtual"
    if kind is not None and identity["adapter"] != kind:
        conflicts.append(f"{device!r} identifies a {kind} adapter, but the identity records {identity['adapter']}")
    return conflicts


@dataclass
class Coverage:
    rows: list[LedgerRow]
    unclassified_skips: list[str]
    conflicts: list[str]

    def problems(self) -> list[str]:
        """Share the same failure decision between the CLI and the GPU device lane."""
        problems = [f"{conflict}. Supply a separate log and matching device record for each run."
                    for conflict in self.conflicts]
        problems.extend(f"{row.capability} evidence {row.status} for {', '.join(row.tests)}. Check the complete CTest log."
                        for row in self.rows if row.status in (FAILED, INCONSISTENT))
        return problems


def build_coverage(report: LogReport, capability_map: CapabilityMap, identity: dict[str, str]) -> Coverage:
    """Combine evidence from all attempts without letting a retry erase a previous result."""
    conflicts = check_adapters(report, identity)
    proved: dict[str, set[str]] = {}
    unavailable: dict[str, set[str]] = {}
    failed: dict[str, set[str]] = {}
    unclassified = []
    for test in report.attempts:
        mapped = capability_map.proved_by(test.name)
        for capability in test.unavailable:
            unavailable.setdefault(capability, set()).add(test.name)
        if test.status == "Passed":
            for capability in mapped - test.unavailable:
                proved.setdefault(capability, set()).add(test.name)
        elif test.status == "Skipped":
            if len(test.unavailable) == 0:
                unclassified.append(test.name)
        elif test.status != DISABLED:
            for capability in mapped:
                failed.setdefault(capability, set()).add(test.name)
    for capability in report.unattributed:
        unavailable.setdefault(capability, set()).add("(unattributed)")

    unknown = sorted((set(unavailable) | set(proved) | set(failed)) - set(capability_map.capabilities))
    if len(unknown) != 0:
        raise InputError(f"the log names capabilities missing from the capability map: {unknown}")

    rows = []
    for capability in capability_map.capabilities:
        tests = proved.get(capability, set()) | unavailable.get(capability, set()) | failed.get(capability, set())
        if not tests:
            continue
        if capability in failed:
            status = FAILED
        elif conflicts or (capability in proved and capability in unavailable):
            status = INCONSISTENT
        elif capability in proved:
            status = PASSED
        else:
            status = GAP
        rows.append(LedgerRow(identity["backend"], capability, status, identity["adapter"], identity["device"],
                              identity["driver"], identity["os"], identity["source"], identity["commit"],
                              identity["date"], identity["evidence"], tuple(sorted(tests))))
    return Coverage(rows, sorted(unclassified), conflicts)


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
        coverage = build_coverage(report, capability_map, identity)
    except InputError as error:
        print(f"gpu_coverage: {error}", file=sys.stderr)
        return 2
    problems = coverage.problems()
    if arguments.format == "json":
        attempts = [test.to_json() for test in report.attempts]
        print(json.dumps({"rows": [row.to_json() for row in coverage.rows], "attempts": attempts,
                          "unattributed": sorted(report.unattributed), "unclassified_skips": coverage.unclassified_skips,
                          "adapters": sorted(report.adapters), "warnings": coverage.conflicts, "problems": problems},
                         indent=2))
    else:
        print(format_markdown(coverage.rows))
        for name in coverage.unclassified_skips:
            print(f"gpu_coverage: {name} skipped without naming a capability", file=sys.stderr)
        if not report.adapters:
            print("gpu_coverage: no adapter line, using the supplied device record", file=sys.stderr)
        for test in report.attempts:
            if test.status != DISABLED and (test.unavailable or capability_map.proved_by(test.name)):
                tags = ", ".join(sorted(test.unavailable)) or "none"
                print(f"gpu_coverage: line {test.line}, project {test.project}, #{test.number} {test.name}: "
                      f"{test.status}, unavailable: {tags}", file=sys.stderr)
    for problem in problems:
        print(f"gpu_coverage: {problem}", file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    raise SystemExit(main())
