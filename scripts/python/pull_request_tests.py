"""Select the unit and Editor tests that pull requests and develop run before a batch.

Every test runs at the earliest stage it qualifies for, so a new one needs no list entry:

- ``pull-request``: a ``unit``, ``editor`` or ``build-contract`` test that needs no GPU, fixture or
  resource lock and declares no timeout above MAX_TIMEOUT_SECONDS. Every pull request runs these on
  its Linux Editor build.
- ``develop``: the other ``unit`` and ``editor`` tests without the ``gpu`` label. They run on the
  build that develop-cache.yml makes after a merge, together with the pull-request ones.
- ``batch``: the rest, which only the batch runs.

config/test_stages.txt moves a test to a later stage when measurement shows it is too slow for the
one it qualifies for. The selection reads the built tree's CTest listing. The batch runs the
pull-request selection first and excludes the same names from its full run, so each runs once.
docs/development/continuous-integration.md#quick-pull-request-tests
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
STAGES_FILE = ROOT / "config/test_stages.txt"
# Until the workflow that names --output is promoted, batches run main's definition, which checks the
# candidate's list with this script and then reads it from this path. Git ignores the written file.
LEGACY_LIST = ROOT / "config/pull_request_tests.txt"
STAGES = ("pull-request", "develop", "batch")
# The bound quick generated-source checks also keep; pull requests pass it to ctest --timeout
# for entries that declare none.
MAX_TIMEOUT_SECONDS = 120
# A test above this duration on a pull request belongs in config/test_stages.txt. The entries there
# took more than 10 s one at a time; pull requests run four at once, which stretches each one.
SLOW_SECONDS = 20.0
QUICK_LABELS = {"unit", "editor", "build-contract"}
BATCH_LABELS = {"unit", "editor"}
REJECTED_PROPERTIES = ("FIXTURES_REQUIRED", "FIXTURES_SETUP", "FIXTURES_CLEANUP", "RESOURCE_LOCK")


def read_stages(text: str) -> tuple[dict[str, str], list[str]]:
    """Return the later stage of each listed test, and the file's format errors."""
    lines = [line.strip() for line in text.splitlines() if line.strip() and not line.strip().startswith("#")]
    stages: dict[str, str] = {}
    failures = []
    for line in lines:
        fields = line.split()
        if len(fields) != 2 or fields[1] not in STAGES[1:]:
            failures.append(f"{line!r}: write a test name and one of {', '.join(STAGES[1:])}")
        elif fields[0] in stages:
            failures.append(f"{fields[0]}: listed twice")
        else:
            stages[fields[0]] = fields[1]
    if not failures and list(stages) != sorted(stages):
        failures.append("keep the entries sorted by test name")
    return stages, failures


def earliest_stage(test: dict) -> str | None:
    """Return the first stage a CTest record qualifies for, or None for a test other steps own."""
    properties = {entry["name"]: entry["value"] for entry in test.get("properties", [])}
    labels = set(properties.get("LABELS", []))
    if "generated-source" in labels or not labels & QUICK_LABELS:
        return None
    if "gpu" in labels:
        return "batch"
    is_quick = (float(properties.get("TIMEOUT", 0)) <= MAX_TIMEOUT_SECONDS
                and not any(key in properties for key in REJECTED_PROPERTIES))
    if is_quick:
        return "pull-request"
    # The batch's Editor job selects unit and editor only, and develop runs part of that selection.
    return "develop" if labels & BATCH_LABELS else None


def select_stages(tests: list[dict], later: dict[str, str]) -> tuple[dict[str, list[str]], list[str]]:
    """Return the test names of each stage, and the entries of `later` that change nothing."""
    selected: dict[str, list[str]] = {stage: [] for stage in STAGES}
    unused = dict(later)
    failures = []
    for test in tests:
        name = test["name"]
        stage = earliest_stage(test)
        moved = unused.pop(name, None)
        if moved is not None and (stage is None or STAGES.index(moved) <= STAGES.index(stage)):
            failures.append(f"{name}: remove it; it already first runs in stage {stage or 'none'}")
        elif moved is not None:
            stage = moved
        if stage is not None:
            selected[stage].append(name)
    failures += [f"{name}: no such CTest entry; rename or remove it" for name in unused]
    return {stage: sorted(names) for stage, names in selected.items()}, failures


def slow_tests(report: Path, limit: float = SLOW_SECONDS) -> list[tuple[str, float]]:
    """Return the passed tests of a JUnit report that took longer than limit, slowest first."""
    slow = [(case.attrib["name"], float(case.attrib.get("time", 0)))
            for case in ET.parse(report).iter("testcase") if case.attrib.get("status") == "run"]
    return sorted((entry for entry in slow if entry[1] > limit), key=lambda entry: -entry[1])


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("build", type=Path, nargs="?", help="configured build tree that defines the tests")
    parser.add_argument("--ctest", default="ctest", help="ctest executable")
    parser.add_argument("--stage", choices=STAGES, default="pull-request", help="write the tests of this stage and of the earlier ones")
    parser.add_argument("--output", type=Path, default=LEGACY_LIST,
                        help="file for ctest --tests-from-file; one name per line")
    parser.add_argument("--report-slow", type=Path, metavar="JUNIT",
                        help="only warn about the slow tests of a finished run, without selecting")
    arguments = parser.parse_args(argv)
    stages_name = STAGES_FILE.relative_to(ROOT)
    if arguments.report_slow is not None:
        for name, seconds in slow_tests(arguments.report_slow):
            print(f"::warning title=Slow pull-request test::{name} took {seconds:.0f} s. If it stays above 10 s, "
                  f"add '{name} develop' to {stages_name}.")
        return 0
    if arguments.build is None:
        parser.error("name the build tree")
    later, failures = read_stages(STAGES_FILE.read_text(encoding="utf-8"))
    listing = subprocess.run(
        [arguments.ctest, "--test-dir", str(arguments.build), "--show-only=json-v1"],
        text=True,
        capture_output=True,
        check=True,
    ).stdout
    selected, unused = select_stages(json.loads(listing)["tests"], later)
    failures += unused
    for failure in failures:
        print(f"error: {stages_name}: {failure}", file=sys.stderr)
    included = STAGES[: STAGES.index(arguments.stage) + 1]
    names = sorted(name for stage in included for name in selected[stage])
    empty = [stage for stage in included if not selected[stage]]
    if empty:
        print(f"error: {arguments.build} defines no test that first runs in {', '.join(empty)}", file=sys.stderr)
    if failures or empty:
        return 1
    arguments.output.write_text("\n".join(names) + "\n", encoding="utf-8")
    counts = ", ".join(f"{stage} {len(selected[stage])}" for stage in STAGES)
    print(f"Unit and Editor tests by first stage: {counts}. Wrote {len(names)} names to {arguments.output}.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
