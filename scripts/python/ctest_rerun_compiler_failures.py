#!/usr/bin/env python3
"""Run a CTest selection and rerun, once, the tests that lost a pipeline to the Metal compiler service.

The hosted macOS runner's paravirtual GPU sometimes fails pipeline-state creation with
"Compilation failed [CompilerError 2]" (MTLLibraryErrorInternal): the compiler service
failed without diagnosing the source. The Metal backend attempts each compiler step
METAL_COMPILE_ATTEMPTS times with a growing wait (modules/graphics/rhi/src/internal/
metal_compile_retry.h), yet batch 46340216577 still lost the optical kernel of
"scalar optical scene connections" on all four attempts in one process. Each batch
loses a different optical case, and the same kernels compile in the other cases'
processes.

This runner runs ctest once with --output-junit. When tests fail, it reads their
captured output from that report. A failed test runs once more in a new ctest process,
through --tests-from-file, only when its output contains the Metal backend's
CompilerError 2 error line and exactly one failed Catch2 assertion: the REQUIRE that
the compiler failure aborted. Every other failure is final, so a parity or assertion
failure is never retried, even beside a compiler failure (batch 46349958975's
spectral Fraunhofer case failed its parity bounds before losing its second kernel).
A rerun is reported as a GitHub warning annotation, and the step fails unless every
first-run failure was such a compiler failure and its rerun passed.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import sys
from typing import List, Sequence, Tuple
import xml.etree.ElementTree as ElementTree

ANNOTATION_TITLE = "Metal compiler service"
# The Metal backend's LogError line ("Metal: <description> [<domain> <code>]") for a failed step
# whose NSError code is 2, MTLLibraryErrorInternal. Like ShouldRetryMetalCompile, it accepts any
# domain: the hosted runner reports "[LUDUS:Error] [RHI] Metal: Compilation failed [CompilerError 2] (...)".
COMPILER_FAILURE = re.compile(r"\[LUDUS:Error\] \[RHI\] Metal: [^\n]*\[[A-Za-z]+ 2\]")
# Catch2's console reporter heads each failed assertion "<file>:<line>: FAILED:".
FAILED_ASSERTION = re.compile(r": FAILED:$", re.MULTILINE)
FAILED_STATUS = "fail"


class ReportError(Exception):
    """A JUnit report that cannot say which tests failed."""


def read_failures(path: Path) -> List[Tuple[str, str]]:
    """Return (name, captured output) for each failed test case in a ctest --output-junit report."""
    try:
        root = ElementTree.parse(path).getroot()
    except (OSError, ElementTree.ParseError) as error:
        raise ReportError(f"cannot read {path}: {error}") from error
    failures = []
    for case in root.iter("testcase"):
        name = case.get("name")
        if name is None or name == "" or "\n" in name:
            raise ReportError(f"{path} has a test case with an unusable name: {name!r}")
        if case.get("status") == FAILED_STATUS:
            output = case.findtext("system-out") or ""
            failures.append((name, output))
    return failures


def split_failures(failures: Sequence[Tuple[str, str]]) -> Tuple[List[str], List[str]]:
    """Split failed tests into those that failed only by losing a compiler step to CompilerError 2 and all others."""
    retryable = []
    final = []
    for name, output in failures:
        if COMPILER_FAILURE.search(output) is not None and len(FAILED_ASSERTION.findall(output)) == 1:
            retryable.append(name)
        else:
            final.append(name)
    return retryable, final


def annotate(level: str, message: str) -> None:
    print(f"::{level} title={ANNOTATION_TITLE}::{message}", flush=True)


def run_ctest(ctest: str, arguments: Sequence[str]) -> int:
    print("+ " + " ".join([ctest, *arguments]), flush=True)
    return subprocess.run([ctest, *arguments], check=False).returncode


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n", 1)[0])
    parser.add_argument("--ctest", required=True, help="ctest executable")
    parser.add_argument("--junit", type=Path, required=True, help="first run's --output-junit file")
    parser.add_argument("--rerun-junit", type=Path, required=True, help="rerun's --output-junit file")
    parser.add_argument("--tests-regex", help="first run's --tests-regex")
    parser.add_argument("--label-regex", help="first run's --label-regex")
    parser.add_argument("--exclude-regex", help="first run's --exclude-regex")
    parser.add_argument("arguments", nargs=argparse.REMAINDER, help="further ctest arguments for both runs, after --")
    options = parser.parse_args(argv)
    if options.tests_regex is None and options.label_regex is None:
        parser.error("select the first run's tests with --tests-regex or --label-regex")
    shared = [argument for argument in options.arguments if argument != "--"]
    selection = []
    for flag, value in (("--tests-regex", options.tests_regex), ("--label-regex", options.label_regex),
                        ("--exclude-regex", options.exclude_regex)):
        if value is not None:
            selection += [flag, value]

    first = run_ctest(options.ctest, [*shared, *selection, "--no-tests=error", "--output-junit", str(options.junit)])
    if first == 0:
        return 0
    try:
        retryable, final = split_failures(read_failures(options.junit))
    except ReportError as error:
        annotate("error", str(error))
        return first
    if len(retryable) == 0 and len(final) == 0:
        annotate("error", f"ctest exited {first} but {options.junit} reports no failed test")
        return first
    for name in final:
        print(f"Not rerun (not only a Metal CompilerError 2 failure): {name}", flush=True)
    if len(retryable) == 0:
        return first

    listing = options.rerun_junit.with_suffix(".tests.txt")
    listing.write_text("".join(f"{name}\n" for name in retryable), encoding="utf-8")
    for name in retryable:
        annotate("warning", f"{name} lost a pipeline to Compilation failed [CompilerError 2]; running it once more")
    rerun = run_ctest(options.ctest, [*shared, "--tests-from-file", str(listing), "--no-tests=error",
                                      "--output-junit", str(options.rerun_junit)])
    if rerun != 0:
        annotate("error", "a test failed again after its compiler-service rerun")
        return rerun
    if len(final) != 0:
        return first
    return 0


if __name__ == "__main__":
    sys.exit(main())
