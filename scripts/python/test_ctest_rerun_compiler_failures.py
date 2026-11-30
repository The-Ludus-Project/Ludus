"""Regressions for rerunning only the CTest cases that lost a pipeline to the Metal compiler service."""

import contextlib
import io
import json
import stat
import sys
import tempfile
import unittest
from pathlib import Path

import ctest_rerun_compiler_failures as rerun
from ctest_rerun_compiler_failures import ReportError, read_failures, split_failures

COMPILER_LINE = ("[LUDUS:Error] [RHI] Metal: Compilation failed [CompilerError 2] "
                 "(/Users/runner/work/Ludus/Ludus/modules/graphics/rhi/src/rhi_metal.mm:205)")
SOURCE_LINE = "[LUDUS:Error] [RHI] Metal: program_source:1:1: error: unknown type name [MTLLibraryErrorDomain 3] (x)"
PARITY_LINE = "reference_compute_tests.cpp:936: FAILED:\n  CHECK( comparison.MaximumRadiance <= PIXEL_TOLERANCE )"
# The REQUIRE that a lost pipeline aborts, as Catch2 reports it after the backend's error line.
PREPARE_LINE = "reference_compute_tests.cpp:1009: FAILED:\n  REQUIRE( Prepare(device) == S::Ready )\nwith expansion:\n  3 == 0"
COMPILER_FAILURE = COMPILER_LINE + "\n" + PREPARE_LINE

# A fake ctest: it records its arguments and writes the JUnit report its run is scripted to produce.
# Each run pops the next entry of the plan: [exit code, {test name: (status, output)}].
FAKE_CTEST = """#!{python}
import json, sys
from xml.sax.saxutils import escape, quoteattr
with open({state!r}, encoding="utf-8") as handle:
    state = json.load(handle)
arguments = sys.argv[1:]
state["calls"].append(arguments)
code, cases = state["plan"].pop(0)
with open({state!r}, "w", encoding="utf-8") as handle:
    json.dump(state, handle)
report = arguments[arguments.index("--output-junit") + 1]
with open(report, "w", encoding="utf-8") as handle:
    handle.write("<testsuite>")
    for name, (status, output) in cases.items():
        handle.write("<testcase name=" + quoteattr(name) + " status=" + quoteattr(status) + ">")
        handle.write("<system-out>" + escape(output) + "</system-out></testcase>")
    handle.write("</testsuite>")
sys.exit(code)
"""

OPTICAL = "ludus_renderer_reference: GPU-compute raw AOVs match the CPU oracle: scalar optical scene connections"
PRISM = "ludus_renderer_reference: A dispersive prism separates white light by each wavelength's refraction angle"
FRAUNHOFER = "ludus_renderer_reference: GPU-compute raw AOVs match the CPU oracle: Fraunhofer edge diffraction"


class ReportTests(unittest.TestCase):
    def write(self, directory, text):
        path = Path(directory) / "report.xml"
        path.write_text(text, encoding="utf-8")
        return path

    def test_reads_only_failed_cases_with_their_output(self):
        with tempfile.TemporaryDirectory() as directory:
            path = self.write(directory, '<testsuite><testcase name="a" status="run"><system-out>ok</system-out>'
                                         '</testcase><testcase name="b" status="fail"><system-out>bad</system-out>'
                                         '</testcase><testcase name="c" status="fail"/></testsuite>')
            self.assertEqual(read_failures(path), [("b", "bad"), ("c", "")])

    def test_unreadable_reports_are_errors(self):
        with tempfile.TemporaryDirectory() as directory:
            for text in ("<testsuite>", '<testsuite><testcase status="fail"/></testsuite>'):
                with self.subTest(text=text), self.assertRaises(ReportError):
                    read_failures(self.write(directory, text))
            with self.assertRaises(ReportError):
                read_failures(Path(directory) / "missing.xml")

    def test_only_compiler_service_failures_are_retryable(self):
        failures = [(OPTICAL, "Filters: x\n" + COMPILER_FAILURE),
                    ("other domain", "[LUDUS:Error] [RHI] Metal: Compilation failed [MTLLibraryErrorDomain 2] (x)\n" +
                     PREPARE_LINE),
                    ("source error", SOURCE_LINE + "\n" + PREPARE_LINE),
                    ("warning only", "[LUDUS:Warning] [RHI] Metal: the compiler service failed internally "
                                     "creating a compute pipeline (attempt 1 of 4); trying again\n" + PARITY_LINE),
                    (FRAUNHOFER, PARITY_LINE),
                    ("another code", "[LUDUS:Error] [RHI] Metal: Compilation failed [CompilerError 22] (x)\n" +
                     PREPARE_LINE),
                    ("no assertion", COMPILER_LINE)]
        self.assertEqual(split_failures(failures), ([OPTICAL, "other domain"],
                                                    ["source error", "warning only", FRAUNHOFER, "another code",
                                                     "no assertion"]))

    def test_a_parity_failure_beside_a_compiler_failure_is_final(self):
        # Batch 46349958975: the LUSL kernel's capture missed its outlier bound, then the Slang original's
        # pipeline was lost. Rerunning could pass the case without ever comparing that capture again.
        output = PARITY_LINE + "\n" + PARITY_LINE + "\n" + COMPILER_FAILURE
        self.assertEqual(split_failures([(FRAUNHOFER, output)]), ([], [FRAUNHOFER]))


class RunnerTests(unittest.TestCase):
    def run_plan(self, plan, selection=("--tests-regex", "^ludus_renderer_reference: ")):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            state = root / "state.json"
            state.write_text(json.dumps({"calls": [], "plan": plan}), encoding="utf-8")
            ctest = root / "ctest"
            ctest.write_text(FAKE_CTEST.format(python=sys.executable, state=str(state)), encoding="utf-8")
            ctest.chmod(ctest.stat().st_mode | stat.S_IXUSR)
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                code = rerun.main(["--ctest", str(ctest), "--junit", str(root / "first.xml"),
                                   "--rerun-junit", str(root / "rerun.xml"), *selection,
                                   "--", "--preset", "macos-clang-development"])
            calls = json.loads(state.read_text(encoding="utf-8"))["calls"]
            listing = root / "rerun.tests.txt"
            listed = listing.read_text(encoding="utf-8").splitlines() if listing.exists() else None
            return code, calls, listed, output.getvalue()

    def test_a_passing_run_is_not_repeated(self):
        code, calls, listed, _ = self.run_plan([[0, {OPTICAL: ["run", "ok"]}]])
        self.assertEqual(code, 0)
        self.assertEqual(calls, [["--preset", "macos-clang-development", "--tests-regex", "^ludus_renderer_reference: ",
                                  "--no-tests=error", "--output-junit", calls[0][-1]]])
        self.assertIsNone(listed)

    def test_label_selection_applies_to_the_first_run_only(self):
        selection = ("--label-regex", "platform|macos", "--exclude-regex", "^ludus_renderer_reference: ")
        code, calls, listed, _ = self.run_plan([[8, {PRISM: ["fail", COMPILER_FAILURE]}], [0, {PRISM: ["run", "ok"]}]],
                                               selection)
        self.assertEqual(code, 0)
        self.assertEqual(calls[0][:6], ["--preset", "macos-clang-development", *selection])
        self.assertEqual(calls[1][:3], ["--preset", "macos-clang-development", "--tests-from-file"])
        self.assertNotIn("--label-regex", calls[1])
        self.assertNotIn("--exclude-regex", calls[1])
        self.assertEqual(listed, [PRISM])

    def test_a_first_run_needs_a_selection(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            rerun.main(["--ctest", "ctest", "--junit", "a.xml", "--rerun-junit", "b.xml", "--exclude-regex", "x"])

    def test_a_compiler_failure_passes_after_one_rerun_of_that_test(self):
        code, calls, listed, output = self.run_plan([[8, {OPTICAL: ["fail", COMPILER_FAILURE], PRISM: ["run", "ok"]}],
                                                     [0, {OPTICAL: ["run", "ok"]}]])
        self.assertEqual(code, 0)
        self.assertEqual(len(calls), 2)
        self.assertIn("--tests-from-file", calls[1])
        self.assertNotIn("--tests-regex", calls[1])
        self.assertEqual(listed, [OPTICAL])
        self.assertIn(f"::warning title=Metal compiler service::{OPTICAL} lost a pipeline", output)

    def test_a_compiler_failure_that_repeats_fails(self):
        code, calls, _, output = self.run_plan([[8, {PRISM: ["fail", COMPILER_FAILURE]}],
                                                [8, {PRISM: ["fail", COMPILER_FAILURE]}]])
        self.assertEqual(code, 8)
        self.assertEqual(len(calls), 2)
        self.assertIn("::error title=Metal compiler service::a test failed again", output)

    def test_other_failures_are_never_rerun_and_still_fail(self):
        code, calls, listed, _ = self.run_plan([[8, {FRAUNHOFER: ["fail", PARITY_LINE]}]])
        self.assertEqual(code, 8)
        self.assertEqual(len(calls), 1)
        self.assertIsNone(listed)
        code, calls, listed, _ = self.run_plan([[8, {FRAUNHOFER: ["fail", PARITY_LINE], OPTICAL: ["fail", COMPILER_FAILURE]}],
                                                [0, {OPTICAL: ["run", "ok"]}]])
        self.assertEqual(code, 8)
        self.assertEqual(listed, [OPTICAL])

    def test_a_failed_run_without_failed_cases_fails(self):
        code, calls, _, output = self.run_plan([[8, {OPTICAL: ["run", "ok"]}]])
        self.assertEqual(code, 8)
        self.assertEqual(len(calls), 1)
        self.assertIn("reports no failed test", output)


if __name__ == "__main__":
    unittest.main()
