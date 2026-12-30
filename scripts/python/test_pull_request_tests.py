"""Regressions for selecting the tests that run before a batch."""

import contextlib
import io
import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import pull_request_tests
from pull_request_tests import (LEGACY_LIST, MAX_TIMEOUT_SECONDS, STAGES_FILE, earliest_stage, read_stages,
                                select_stages, slow_tests)


def record(name, labels=("unit",), **properties):
    entries = [{"name": "LABELS", "value": list(labels)}]
    entries += [{"name": key, "value": value} for key, value in properties.items()]
    return {"name": name, "properties": entries}


class StageSelectionTests(unittest.TestCase):
    def test_a_new_quick_test_runs_on_pull_requests_without_an_entry(self):
        for labels in (("unit",), ("editor", "layout"), ("build-contract",)):
            with self.subTest(labels=labels):
                self.assertEqual(earliest_stage(record("new_tests", labels, TIMEOUT=MAX_TIMEOUT_SECONDS)),
                                 "pull-request")

    def test_checks_that_failed_whole_batches_run_on_pull_requests(self):
        # Batches 52199290698, 52253218714 and 52436951882, and the scene assets suite that failed seven jobs.
        later, _ = read_stages(STAGES_FILE.read_text(encoding="utf-8"))
        checks = {
            "ludus_editor_browser_dependencies": ("build-contract", "editor"),
            "ludus_compile_policy": ("build-contract",),
            "ludus_reference_hdr_reference-hdr": ("unit", "renderer", "tooling"),
            "ludus_scene_assets_tests": ("unit", "content", "goldens"),
        }
        for name, labels in checks.items():
            with self.subTest(name=name):
                self.assertNotIn(name, later)
                self.assertEqual(earliest_stage(record(name, labels)), "pull-request")

    def test_tests_that_need_more_than_a_core_wait(self):
        cases = {
            "batch": record("gpu_tests", ("unit", "gpu")),
            "develop": record("slow_tests", TIMEOUT=MAX_TIMEOUT_SECONDS + 1),
        }
        for stage, test in cases.items():
            with self.subTest(stage=stage):
                self.assertEqual(earliest_stage(test), stage)
        for key in pull_request_tests.REJECTED_PROPERTIES:
            with self.subTest(property=key):
                self.assertEqual(earliest_stage(record("shared_tests", ("editor",), **{key: ["x"]})), "develop")

    def test_tests_that_other_steps_own_are_not_selected(self):
        self.assertIsNone(earliest_stage(record("current", ("unit", "generated-source"))))
        self.assertIsNone(earliest_stage(record("scene_capture", ("scene",))))
        # The batch's Editor run selects unit and editor, so it never ran this one.
        self.assertIsNone(earliest_stage(record("headers", ("build-contract",), TIMEOUT=600)))

    def test_an_entry_moves_a_test_later_and_a_useless_one_fails(self):
        tests = [record("a_tests"), record("b_tests"), record("c_tests", ("unit", "gpu"))]
        selected, failures = select_stages(tests, {"b_tests": "develop"})
        self.assertEqual(failures, [])
        self.assertEqual(selected, {"pull-request": ["a_tests"], "develop": ["b_tests"], "batch": ["c_tests"]})
        _, failures = select_stages(tests, {"c_tests": "develop", "renamed_tests": "batch"})
        self.assertEqual(len(failures), 2)
        self.assertIn("already first runs in stage batch", failures[0])
        self.assertIn("no such CTest entry", failures[1])


class StagesFileTests(unittest.TestCase):
    def test_repository_file_is_sorted_and_valid(self):
        later, failures = read_stages(STAGES_FILE.read_text(encoding="utf-8"))
        self.assertEqual(failures, [])
        self.assertTrue(later)

    def test_malformed_entries_are_reported(self):
        self.assertEqual(read_stages("# header\n\na_tests develop\n b_tests batch \n"),
                         ({"a_tests": "develop", "b_tests": "batch"}, []))
        for text in ("a_tests\n", "a_tests pull-request\n", "a_tests develop\na_tests batch\n",
                     "b_tests develop\na_tests develop\n"):
            with self.subTest(text=text):
                self.assertEqual(len(read_stages(text)[1]), 1)


class CommandTests(unittest.TestCase):
    def run_main(self, *arguments, tests=(), stages=""):
        listing = subprocess.CompletedProcess([], 0, stdout=json.dumps({"tests": list(tests)}))
        with tempfile.TemporaryDirectory(dir=pull_request_tests.ROOT) as directory:
            stages_file = Path(directory, "stages.txt")
            stages_file.write_text(stages, encoding="utf-8")
            output = Path(directory, "names.txt")
            printed = io.StringIO()
            with mock.patch.object(pull_request_tests, "STAGES_FILE", stages_file), \
                    mock.patch.object(pull_request_tests, "LEGACY_LIST", output), \
                    mock.patch.object(subprocess, "run", return_value=listing), \
                    contextlib.redirect_stdout(printed), contextlib.redirect_stderr(printed):
                status = pull_request_tests.main(list(arguments))
            names = output.read_text(encoding="utf-8").split() if output.exists() else None
        return status, names, printed.getvalue()

    def test_a_stage_includes_the_earlier_ones(self):
        tests = [record("z_tests"), record("a_tests", TIMEOUT=600), record("g_tests", ("unit", "gpu"))]
        self.assertEqual(self.run_main("build", tests=tests)[:2], (0, ["z_tests"]))
        self.assertEqual(self.run_main("build", "--stage", "develop", tests=tests)[:2], (0, ["a_tests", "z_tests"]))

    def test_an_error_writes_no_list(self):
        self.assertEqual(self.run_main("build", tests=[record("a_tests")], stages="gone develop\n")[:2], (1, None))
        self.assertEqual(self.run_main("build", tests=[record("g_tests", ("gpu",))])[:2], (1, None))

    def test_the_command_that_main_runs_until_promotion_still_writes_its_list(self):
        # main's ci.yml passes only the build and --ctest, then reads this path from the candidate.
        self.assertEqual(LEGACY_LIST.relative_to(pull_request_tests.ROOT).as_posix(), "config/pull_request_tests.txt")
        status, names, _ = self.run_main("build", "--ctest", "ctest", tests=[record("a_tests")])
        self.assertEqual((status, names), (0, ["a_tests"]))
        ignored = (pull_request_tests.ROOT / ".gitignore").read_text(encoding="utf-8")
        self.assertIn("\n/config/pull_request_tests.txt\n", ignored)

    def test_slow_tests_are_warned_about_without_failing(self):
        with tempfile.TemporaryDirectory() as directory:
            report = Path(directory, "report.xml")
            report.write_text('<testsuite><testcase name="slow" time="31.5" status="run"/>'
                              '<testcase name="quick" time="1" status="run"/>'
                              '<testcase name="skipped" time="99" status="notrun"/></testsuite>', encoding="utf-8")
            self.assertEqual(slow_tests(report), [("slow", 31.5)])
            status, _, printed = self.run_main("--report-slow", str(report))
        self.assertEqual(status, 0)
        self.assertIn("::warning title=Slow pull-request test::slow took 32 s", printed)


if __name__ == "__main__":
    unittest.main()
