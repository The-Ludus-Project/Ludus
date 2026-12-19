"""Check the churn pilot's extraction and both reports against a small synthetic history.

One path is renamed with only a formatting change in the same pull request; another path
gets a substantive edit through a pull request with two branch commits. The baseline
counts both; the filtered analysis keeps only the substantive edit. See
docs/development/churn-review-pilot.md#reproduce-both-rankings.
"""

import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import churn_pilot as pilot

BASE_DATE = "2026-01-01T12:00:00Z"
SINCE = "2026-01-05T00:00:00Z"
UNTIL = "2026-01-20T00:00:00Z"
FORMATTED = "src/formatted.cpp"
EDITED = "tools/edited.py"


class SyntheticHistory:
    def __init__(self, root):
        self.root = root
        self.environment = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1",
                                GIT_AUTHOR_NAME="Pilot", GIT_AUTHOR_EMAIL="pilot@example.invalid",
                                GIT_COMMITTER_NAME="Pilot", GIT_COMMITTER_EMAIL="pilot@example.invalid")

    def git(self, *arguments, date=BASE_DATE):
        environment = dict(self.environment, GIT_AUTHOR_DATE=date, GIT_COMMITTER_DATE=date)
        return subprocess.run(["git", "-C", str(self.root), *arguments], check=True, capture_output=True,
                              text=True, env=environment).stdout.strip()

    def write(self, relative, text):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def commit(self, message, date):
        self.git("add", "-A", date=date)
        self.git("commit", "-q", "-m", message, date=date)

    def merge(self, branch, number, date):
        self.git("switch", "-q", "main", date=date)
        self.git("merge", "-q", "--no-ff", "-m", "Merge pull request #%d from example/%s" % (number, branch),
                 "-m", "Title of %s" % branch, branch, date=date)


def build_history(root):
    history = SyntheticHistory(root)
    history.git("init", "-q", "-b", "main")
    lines = ["int First();", "int Second(){return 2;}", "int Third();", "int Fourth();", "int Fifth();"]
    history.write("src/format_me.cpp", "\n".join(lines) + "\n")
    history.write(EDITED, "def first():\n    return 1\n\n\ndef second():\n    return 2\n")
    history.commit("Base", BASE_DATE)
    # Pull request 1: rename plus a formatter reflow of one line, and nothing else.
    history.git("switch", "-q", "-c", "rename-and-format")
    history.git("mv", "src/format_me.cpp", FORMATTED)
    lines[1] = "int Second() { return 2; }"
    history.write(FORMATTED, "\n".join(lines) + "\n")
    history.commit("Rename and format", "2026-01-10T12:00:00Z")
    history.merge("rename-and-format", 1, "2026-01-10T13:00:00Z")
    # Pull request 2: two branch commits edit the same line; first-parent sees one change.
    history.git("switch", "-q", "-c", "substantive")
    history.write(EDITED, "def first():\n    return 10\n\n\ndef second():\n    return 2\n")
    history.commit("Edit", "2026-01-12T12:00:00Z")
    history.write(EDITED, "def first():\n    return 100\n\n\ndef second():\n    return 2\n")
    history.commit("Edit again", "2026-01-12T12:30:00Z")
    history.merge("substantive", 2, "2026-01-12T13:00:00Z")
    return history


class ChurnPilotTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.shared = tempfile.TemporaryDirectory()
        root = Path(cls.shared.name) / "repository"
        root.mkdir()
        build_history(root)
        cls.extracted = Path(cls.shared.name) / "records"
        pilot.extract(root, "main", SINCE, UNTIL, [FORMATTED, EDITED], cls.extracted)

    @classmethod
    def tearDownClass(cls):
        cls.shared.cleanup()

    def setUp(self):
        # Each test reads its own copy, so a recorded classification cannot leak between tests.
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.records = Path(self.directory.name) / "records"
        shutil.copytree(self.extracted, self.records)

    def load(self):
        return pilot.load_records(self.records)

    def test_extraction_records_the_rename_and_one_change_per_integration_commit(self):
        manifest, commits, _ = self.load()
        self.assertEqual(2, manifest["first_parent_commits"])
        self.assertEqual("src/format_me.cpp", manifest["base_lines"][FORMATTED]["name"])
        self.assertEqual([1, 2], [commit["pull_request"] for commit in commits])
        self.assertEqual(["Title of rename-and-format", "Title of substantive"],
                         [commit["title"] for commit in commits])
        renamed = commits[0]["changes"][0]
        self.assertEqual(("R", "src/format_me.cpp", FORMATTED), (renamed["status"], renamed["old_path"],
                                                                 renamed["new_path"]))
        # One reflowed line; the last field is Git's hunk context and is informational only.
        self.assertEqual([2, 1, 2, 1, True], renamed["hunks"][0][:5])
        self.assertEqual(1, len(renamed["hunks"]))
        edited = commits[1]["changes"][0]
        self.assertEqual((1, 1), (edited["added"], edited["deleted"]))
        self.assertEqual(False, edited["hunks"][0][4])

    def test_baseline_counts_formatting_and_filtered_analysis_drops_it(self):
        manifest, commits, classifications = self.load()
        self.assertEqual("formatting", pilot.change_kind(commits[0], commits[0]["changes"][0], classifications))
        self.assertEqual("unclassified", pilot.change_kind(commits[1], commits[1]["changes"][0], classifications))
        baseline = {row["path"]: row["touches"] for row in pilot.file_touches(manifest, commits, classifications, False)}
        filtered = {row["path"]: row["touches"] for row in pilot.file_touches(manifest, commits, classifications, True)}
        self.assertEqual({FORMATTED: 1, EDITED: 1}, baseline)
        self.assertEqual({FORMATTED: 0, EDITED: 1}, filtered)
        formatted = pilot.replay(manifest, commits, classifications, FORMATTED, False)
        self.assertEqual([0, 1, 0, 0, 0], [record[0] for record in formatted])
        self.assertEqual([0, 0, 0, 0, 0],
                         [record[0] for record in pilot.replay(manifest, commits, classifications, FORMATTED, True)])
        for filtered_replay in (False, True):
            edited = pilot.replay(manifest, commits, classifications, EDITED, filtered_replay)
            self.assertEqual([0, 1, 0, 0, 0, 0], [record[0] for record in edited])
            self.assertEqual([1], edited[1][1])

    def test_a_reviewer_classification_overrides_detection(self):
        classification = {"changes": [{"commit": self.load()[1][1]["commit"], "path": EDITED, "kind": "generated",
                                       "reason": "synthetic"}]}
        (self.records / pilot.CLASSIFICATIONS_FILE).write_text(json.dumps(classification), encoding="utf-8")
        manifest, commits, classifications = self.load()
        filtered = {row["path"]: row["touches"] for row in pilot.file_touches(manifest, commits, classifications, True)}
        self.assertEqual({FORMATTED: 0, EDITED: 0}, filtered)

    def test_reports_regenerate_offline_and_trace_names_the_contributing_commit(self):
        # Reports must not read Git: any Git call fails the test.
        stream = io.StringIO()
        with patch.object(pilot, "run_git", side_effect=AssertionError("report read Git")):
            pilot.report(self.records, pilot.DEFAULT_TOP, stream)
        text = stream.getvalue()
        self.assertIn("formatting: 1", text)
        self.assertIn("   1 touches  +1      -1      " + FORMATTED, text)
        self.assertIn("   0 touches  +0      -0      " + FORMATTED, text)
        stream = io.StringIO()
        with patch.object(pilot, "run_git", side_effect=AssertionError("trace read Git")):
            pilot.trace(self.records, EDITED, 2, False, stream)
        self.assertIn("#2 Title of substantive", stream.getvalue())

    def test_a_replay_that_disagrees_with_the_pinned_file_fails(self):
        manifest, commits, classifications = self.load()
        manifest["final_lines"][EDITED] += 1
        with self.assertRaisesRegex(pilot.PilotError, "pinned revision has 7"):
            pilot.replay(manifest, commits, classifications, EDITED, False)


if __name__ == "__main__":
    unittest.main()
