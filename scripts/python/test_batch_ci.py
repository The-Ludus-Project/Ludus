"""Exercise batch capture, failure preservation and exact-commit promotion."""
from __future__ import annotations

from datetime import datetime, timedelta, timezone
import http.client
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import urllib.error

import batch_ci


BASE = "a" * 40
CANDIDATE = "b" * 40
LATER = "c" * 40


def successful_results(recovery=False):
    return {
        "snapshot": {"result": "success", "outputs": {"should_run": "true", "base_sha": BASE,
            "candidate_sha": CANDIDATE, "recovery_required": "true" if recovery else "false"}},
        **{name: {"result": "success"} for name in batch_ci.VALIDATION_JOBS},
        "recovery": {"result": "success" if recovery else "skipped"},
    }


class CaptureTests(unittest.TestCase):
    def setUp(self):
        self.client = mock.Mock(repository="example/engine", token="test-token")
        self.heads = {"main": BASE, "develop": CANDIDATE, batch_ci.ATTEMPT_BRANCH: None}
        self.client.head.side_effect = self.heads.__getitem__
        self.client.is_ancestor.return_value = True
        self.git = mock.patch("batch_ci.git", return_value="docs/index.md\0").start()
        self.addCleanup(mock.patch.stopall)

    def capture(self, **options):
        return batch_ci.snapshot(self.client, Path.cwd(), BASE, **options)

    def test_capture_freezes_exact_commit_and_marks_attempt_before_validation(self):
        result = self.capture()
        self.assertEqual(result["candidate_sha"], CANDIDATE)
        self.assertEqual(result["base_sha"], BASE)
        self.assertEqual(result["should_run"], "true")
        self.assertEqual(result["recovery_required"], "false")
        self.client.request.assert_called_once_with("git/refs", "POST",
            {"ref": f"refs/heads/{batch_ci.ATTEMPT_BRANCH}", "sha": CANDIDATE})
        self.assertIn(f"{BASE}..{CANDIDATE}", self.git.call_args.args[1])

    def test_unchanged_main_dev_and_stale_scheduler_do_no_work(self):
        for main, develop in ((BASE, BASE), (LATER, CANDIDATE)):
            with self.subTest(main=main, develop=develop):
                self.heads.update(main=main, develop=develop)
                result = self.capture()
                self.assertEqual(result["should_run"], "false")
                self.assertNotIn("should_replace", result)
                self.client.request.assert_not_called()
                self.git.assert_not_called()

    def test_only_a_stale_scheduled_run_with_new_changes_is_replaced(self):
        # Scheduled run 51217724962 waited out a promotion, then captured nothing.
        self.heads["main"] = LATER
        result = self.capture(is_scheduled=True)
        self.assertEqual((result["should_run"], result["should_replace"]), ("false", "true"))
        # A replacement is a dispatched run, so it cannot ask for another.
        dispatched = self.capture()
        self.assertNotIn("should_replace", dispatched)
        self.assertIn("dispatch the batch again", dispatched["reason"])
        for develop, attempted in ((LATER, None), (CANDIDATE, CANDIDATE)):
            with self.subTest(develop=develop, attempted=attempted):
                self.heads.update({"develop": develop, batch_ci.ATTEMPT_BRANCH: attempted})
                result = self.capture(is_scheduled=True)
                self.assertNotIn("should_replace", result)
                self.assertIn("nothing new to validate", result["reason"])
        # An explicit retry of the attempted candidate still needs a person's dispatch.
        self.assertIn("dispatch the batch again", self.capture(retry=True)["reason"])
        # A current tick is never replaced, and a stale one leaves the marker alone.
        self.heads.update({"main": BASE, "develop": CANDIDATE, batch_ci.ATTEMPT_BRANCH: CANDIDATE})
        self.assertNotIn("should_replace", self.capture(is_scheduled=True))
        self.client.request.assert_not_called()
        self.git.assert_not_called()

    def test_same_failed_or_cancelled_candidate_waits_for_fix_or_explicit_retry(self):
        self.heads[batch_ci.ATTEMPT_BRANCH] = CANDIDATE
        self.assertEqual(self.capture()["should_run"], "false")
        self.git.assert_not_called()
        self.assertEqual(self.capture(retry=True)["should_run"], "true")
        self.client.request.assert_not_called()

    def test_a_batch_awaiting_a_runner_retry_defers_capture_without_marking(self):
        self.heads[batch_ci.ATTEMPT_BRANCH] = BASE
        result = self.capture(awaited_retry=lambda: 42)
        self.assertEqual(result["should_run"], "false")
        self.assertIn("Batch run 42 lost jobs for lack of a runner", result["reason"])
        self.assertIn(batch_ci.describe_awaited_run(42), batch_ci.describe_snapshot(result)[0])
        self.client.request.assert_not_called()
        self.git.assert_not_called()
        # Ticks with nothing to capture never ask.
        self.heads["develop"] = BASE
        self.capture(awaited_retry=mock.Mock(side_effect=AssertionError))

    def test_next_candidate_advances_marker_without_force(self):
        self.heads[batch_ci.ATTEMPT_BRANCH] = BASE
        self.capture()
        self.client.request.assert_called_once_with(f"git/refs/heads/{batch_ci.ATTEMPT_BRANCH}",
            "PATCH", {"sha": CANDIDATE, "force": False})

    def test_diverged_dev_and_api_failure_cannot_mark_a_candidate(self):
        self.client.is_ancestor.return_value = False
        with self.assertRaises(batch_ci.BatchError):
            self.capture()
        self.client.request.assert_not_called()
        self.client.head.side_effect = batch_ci.BatchError("API unavailable")
        with self.assertRaises(batch_ci.BatchError):
            self.capture()
        self.client.request.assert_not_called()

    def test_recovery_detection_covers_deletions_renames_and_large_diffs(self):
        for path in (*batch_ci.RECOVERY_PATHS, "tests/filesystem/recovery_block.py"):
            with self.subTest(path=path):
                self.git.return_value = "docs/other.md\0" * 400 + path + "\0"
                self.assertEqual(self.capture()["recovery_required"], "true")
                arguments = self.git.call_args.args[1]
                self.assertIn("--no-renames", arguments)
                self.assertIn("-z", arguments)


class SnapshotReportTests(unittest.TestCase):
    """A green no-op tick must say that nothing was validated or promoted."""

    def run_snapshot(self, outputs):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "output"
            summary = Path(directory) / "summary"
            environment = {"GITHUB_REF": "refs/heads/main", "GITHUB_REPOSITORY": "example/engine",
                           "GH_TOKEN": "test-token", "GITHUB_SHA": BASE,
                           "GITHUB_OUTPUT": str(output), "GITHUB_STEP_SUMMARY": str(summary)}
            with mock.patch.dict("os.environ", environment), \
                    mock.patch("sys.argv", ["batch_ci.py", "snapshot"]), \
                    mock.patch("batch_ci.snapshot", return_value=outputs) as self.captured, \
                    mock.patch("builtins.print") as printed:
                self.assertEqual(batch_ci.main(), 0)
            return output.read_text(), summary.read_text(), printed.call_args.args[0]

    def test_only_a_scheduled_event_captures_as_scheduled(self):
        for event, expected in (("schedule", True), ("workflow_dispatch", False)):
            with self.subTest(event=event), mock.patch.dict("os.environ", {"GITHUB_EVENT_NAME": event}):
                result = {"should_run": "false", "should_replace": "true", "reason": "main advanced"}
                output, _, _ = self.run_snapshot(result)
                self.assertEqual(output, "should_run=false\nshould_replace=true\n")
                self.assertIs(self.captured.call_args.kwargs["is_scheduled"], expected)

    def test_skipped_capture_annotates_run_and_summary_with_reason(self):
        reason = f"develop {CANDIDATE} was already attempted; fix develop or dispatch with retry."
        output, summary, annotation = self.run_snapshot({"should_run": "false", "reason": reason})
        self.assertEqual(output, "should_run=false\n")
        self.assertTrue(annotation.startswith("::notice title=No promotion this run::"))
        self.assertIn(reason, annotation)
        self.assertIn("main is unchanged", annotation)
        self.assertIn("### No promotion this run", summary)
        self.assertIn(reason, summary)
        self.assertIn("cancelled rather than reported as passing", summary)
        self.assertNotIn("green", summary)

    def test_notice_escapes_workflow_command_data(self):
        annotation, _ = batch_ci.describe_snapshot({"should_run": "false", "reason": "100%\nnext\rline"})
        self.assertIn("100%25%0Anext%0Dline", annotation)
        self.assertNotIn("\n", annotation)

    def test_selected_capture_reports_validation_without_skip_notice(self):
        reason = f"Validate frozen develop commit {CANDIDATE} above main {BASE}."
        _, summary, printed = self.run_snapshot({"should_run": "true", "base_sha": BASE,
                                                  "candidate_sha": CANDIDATE, "recovery_required": "false",
                                                  "reason": reason})
        self.assertEqual(printed, reason)
        self.assertIn("### Validating develop candidate", summary)
        self.assertNotIn("No promotion", summary)


class PromotionTests(unittest.TestCase):
    def setUp(self):
        self.client = mock.Mock(repository="example/engine", token="test-token")
        self.client.head.side_effect = {"main": BASE, "develop": LATER}.__getitem__
        self.client.is_ancestor.return_value = True
        self.push = mock.patch("batch_ci.push_fast_forward").start()
        self.addCleanup(mock.patch.stopall)

    def promote(self, results=None):
        batch_ci.promote(self.client, Path.cwd(), BASE, CANDIDATE,
                         successful_results() if results is None else results)

    def test_new_dev_commits_do_not_change_the_commit_being_promoted(self):
        self.promote()
        self.push.assert_called_once_with(Path.cwd(), "https://github.com/example/engine.git",
                                         BASE, CANDIDATE, "test-token")
        self.client.is_ancestor.assert_any_call(CANDIDATE, LATER)

    def test_every_failed_cancelled_missing_or_skipped_suite_preserves_main(self):
        for name in batch_ci.VALIDATION_JOBS:
            for state in ("failure", "cancelled", "skipped", None):
                with self.subTest(job=name, state=state):
                    results = successful_results()
                    results[name]["result"] = state
                    with self.assertRaises(batch_ci.BatchError):
                        self.promote(results)
                    self.push.assert_not_called()
            results = successful_results()
            del results[name]
            with self.assertRaises(batch_ci.BatchError):
                self.promote(results)
        self.push.assert_not_called()

    def test_invalid_or_forged_capture_and_unexpected_jobs_preserve_main(self):
        for key, value in (("base_sha", LATER), ("candidate_sha", LATER),
                           ("should_run", "false"), ("recovery_required", "")):
            results = successful_results()
            results["snapshot"]["outputs"][key] = value
            with self.subTest(key=key), self.assertRaises(batch_ci.BatchError):
                self.promote(results)
        results = successful_results()
        results["unexpected"] = {"result": "success"}
        with self.assertRaises(batch_ci.BatchError):
            self.promote(results)
        self.push.assert_not_called()

    def test_recovery_is_required_only_when_selected(self):
        batch_ci.validate_results(successful_results(True), BASE, CANDIDATE)
        for required, status in ((True, "skipped"), (True, "failure"), (False, "cancelled")):
            results = successful_results(required)
            results["recovery"]["result"] = status
            with self.subTest(required=required, status=status), self.assertRaises(batch_ci.BatchError):
                self.promote(results)
        self.push.assert_not_called()

    def test_moved_main_or_rewritten_dev_preserves_main(self):
        self.client.head.side_effect = {"main": LATER, "develop": CANDIDATE}.__getitem__
        with self.assertRaises(batch_ci.BatchError):
            self.promote()
        self.client.head.side_effect = {"main": BASE, "develop": CANDIDATE}.__getitem__
        for answers in ((False,), (True, False)):
            self.client.is_ancestor.side_effect = answers
            with self.assertRaises(batch_ci.BatchError):
                self.promote()
        self.push.assert_not_called()


class GitPromotionTests(unittest.TestCase):
    """Real repositories prove the push never promotes a new merge or overwrites main."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.checkout = self.root / "checkout"
        self.checkout.mkdir()
        self.remote = str(self.root / "remote.git")
        self.run_git(self.root, "init", "--bare", self.remote)
        self.run_git(self.checkout, "init", "-b", "main")
        self.run_git(self.checkout, "config", "user.name", "Batch CI test")
        self.run_git(self.checkout, "config", "user.email", "batch@example.invalid")
        self.base = self.commit("stable")
        self.run_git(self.checkout, "push", self.remote, "HEAD:refs/heads/main")
        self.candidate = self.commit("candidate")

    @staticmethod
    def run_git(root, *arguments):
        return subprocess.run(["git", *arguments], cwd=root, capture_output=True, text=True,
                              check=True).stdout.strip()

    def commit(self, content):
        (self.checkout / "source").write_text(content)
        self.run_git(self.checkout, "add", "source")
        self.run_git(self.checkout, "commit", "-m", content)
        return self.run_git(self.checkout, "rev-parse", "HEAD")

    def remote_main(self):
        return self.run_git(self.root, "--git-dir", self.remote, "rev-parse", "refs/heads/main")

    def prepare_remote(self):
        # Make the candidate available without updating stable, as develop would.
        self.run_git(self.checkout, "push", self.remote, f"{self.candidate}:refs/heads/develop")

    def test_success_promotes_exact_sha_even_when_checkout_has_later_changes(self):
        self.prepare_remote()
        self.commit("later develop")
        batch_ci.push_fast_forward(self.checkout, self.remote, self.base, self.candidate)
        self.assertEqual(self.remote_main(), self.candidate)

    def test_lease_rejects_main_advance_even_when_candidate_could_fast_forward_it(self):
        self.prepare_remote()
        # Another actor advances main to the candidate after the API check.
        self.run_git(self.checkout, "push", self.remote, f"{self.candidate}:refs/heads/main")
        later = self.commit("later")
        self.run_git(self.checkout, "push", self.remote, f"{later}:refs/heads/develop")
        with self.assertRaises(batch_ci.BatchError):
            batch_ci.push_fast_forward(self.checkout, self.remote, self.base, later)
        self.assertEqual(self.remote_main(), self.candidate)

    def test_divergent_candidate_cannot_rewrite_main_even_with_valid_lease(self):
        self.prepare_remote()
        self.run_git(self.checkout, "checkout", "--orphan", "unrelated")
        unrelated = self.commit("unrelated")
        self.run_git(self.checkout, "push", self.remote, f"{unrelated}:refs/heads/unrelated")
        with self.assertRaises(batch_ci.BatchError):
            batch_ci.push_fast_forward(self.checkout, self.remote, self.base, unrelated)
        self.assertEqual(self.remote_main(), self.base)


class GitHubTests(unittest.TestCase):
    def test_ancestry_avoids_large_first_page_without_relaxing_response_limit(self):
        client = batch_ci.GitHub("example/engine", "test-token")
        comparison = {"status": "ahead", "merge_base_commit": {"sha": BASE}, "commits": []}
        first_page = {**comparison, "files": [{"patch": "x" * (2 * 1024 * 1024)}]}

        def open_response(request, timeout):
            response = mock.MagicMock()
            payload = comparison if request.full_url.endswith("?per_page=1&page=2") else first_page
            response.__enter__.return_value.read.side_effect = lambda size: json.dumps(payload).encode()[:size]
            return response

        with mock.patch("urllib.request.urlopen", side_effect=open_response):
            self.assertTrue(client.is_ancestor(BASE, CANDIDATE))
            with self.assertRaises(batch_ci.BatchError):
                client.request(f"compare/{BASE}...{CANDIDATE}")

    def test_ancestry_requires_whole_comparison_status_and_matching_merge_base(self):
        client = batch_ci.GitHub("example/engine", "test-token")
        for status, merge_base, expected in (("ahead", BASE, True), ("ahead", LATER, False),
                                              ("behind", BASE, False), ("diverged", BASE, False),
                                              ("identical", BASE, False), (None, None, False)):
            with self.subTest(status=status, merge_base=merge_base):
                with mock.patch.object(client, "request", return_value={
                    "status": status, "merge_base_commit": {"sha": merge_base}, "commits": [],
                }) as request:
                    self.assertEqual(client.is_ancestor(BASE, CANDIDATE), expected)
                    request.assert_called_once_with(f"compare/{BASE}...{CANDIDATE}?per_page=1&page=2")
        with mock.patch.object(client, "request") as request:
            self.assertTrue(client.is_ancestor(BASE, BASE))
            request.assert_not_called()

    def test_only_marker_404_is_treated_as_absent(self):
        client = batch_ci.GitHub("example/engine", "test-token", sleep=lambda seconds: None)
        for status in (401, 403, 404, 429, 500):
            error = urllib.error.HTTPError("https://api.github.com", status, "failure", {}, None)
            with mock.patch("urllib.request.urlopen", side_effect=error):
                if status == 404:
                    self.assertIsNone(client.head(batch_ci.ATTEMPT_BRANCH))
                else:
                    with self.assertRaises(batch_ci.BatchError):
                        client.head(batch_ci.ATTEMPT_BRANCH)
                with self.assertRaises(batch_ci.BatchError):
                    client.head("develop")

    @staticmethod
    def respond_with(payload):
        response = mock.MagicMock()
        response.__enter__.return_value.read.return_value = json.dumps(payload).encode()
        return response

    def test_reads_retry_transient_server_errors_and_dropped_connections(self):
        delays = []
        client = batch_ci.GitHub("example/engine", "test-token", sleep=delays.append)
        jobs = {"jobs": []}
        outcomes = [urllib.error.HTTPError("https://api.github.com", 502, "Bad Gateway", {}, None),
                    urllib.error.URLError("connection reset"), TimeoutError("timed out"),
                    self.respond_with(jobs)]
        with mock.patch("urllib.request.urlopen", side_effect=outcomes) as request:
            self.assertEqual(client.request("actions/runs/1/jobs"), jobs)
        self.assertEqual(request.call_count, batch_ci.MAX_READ_ATTEMPTS)
        self.assertEqual(delays, [batch_ci.READ_RETRY_DELAY_SECONDS * attempt for attempt in (1, 2, 3)])

    def test_a_connection_closed_before_or_during_the_answer_is_retried(self):
        # Batch 51922793372 lost its watcher to the first of these.
        truncated = mock.MagicMock()
        truncated.__enter__.return_value.read.side_effect = http.client.IncompleteRead(b"{", 10)
        reset = mock.MagicMock()
        reset.__enter__.return_value.read.side_effect = ConnectionResetError("reset by peer")
        closed = http.client.RemoteDisconnected("Remote end closed connection without response")
        client = batch_ci.GitHub("example/engine", "test-token", sleep=lambda seconds: None)
        with mock.patch("urllib.request.urlopen",
                        side_effect=[closed, truncated, reset, self.respond_with({"jobs": []})]) as request:
            self.assertEqual(client.request("actions/runs/1/jobs"), {"jobs": []})
        self.assertEqual(request.call_count, 4)
        # Without an answer the caller gets the error it handles, and a write is sent once.
        for method, attempts in (("GET", batch_ci.MAX_READ_ATTEMPTS), ("POST", 1)):
            with self.subTest(method=method), mock.patch("urllib.request.urlopen", side_effect=closed) as request:
                with self.assertRaisesRegex(batch_ci.BatchError, "Remote end closed"):
                    client.request("actions/jobs/1/rerun", method=method)
                self.assertEqual(request.call_count, attempts)

    def test_reads_stop_after_bounded_attempts(self):
        delays = []
        client = batch_ci.GitHub("example/engine", "test-token", sleep=delays.append)
        error = urllib.error.HTTPError("https://api.github.com", 503, "Unavailable", {}, None)
        with mock.patch("urllib.request.urlopen", side_effect=error) as request:
            with self.assertRaisesRegex(batch_ci.BatchError, "HTTP 503"):
                client.request("actions/runs/1/jobs")
        self.assertEqual(request.call_count, batch_ci.MAX_READ_ATTEMPTS)
        self.assertEqual(len(delays), batch_ci.MAX_READ_ATTEMPTS - 1)
        with mock.patch("urllib.request.urlopen", side_effect=urllib.error.URLError("unreachable")) as request:
            with self.assertRaisesRegex(batch_ci.BatchError, "unreachable"):
                client.request("actions/runs/1/jobs")
        self.assertEqual(request.call_count, batch_ci.MAX_READ_ATTEMPTS)

    def test_client_errors_and_writes_are_not_repeated(self):
        delays = []
        client = batch_ci.GitHub("example/engine", "test-token", sleep=delays.append)
        for status in (401, 403, 422, 429):
            error = urllib.error.HTTPError("https://api.github.com", status, "failure", {}, None)
            with self.subTest(status=status), mock.patch("urllib.request.urlopen", side_effect=error) as request:
                with self.assertRaises(batch_ci.BatchError):
                    client.request("actions/runs/1/jobs")
                self.assertEqual(request.call_count, 1)
        for error in (urllib.error.HTTPError("https://api.github.com", 502, "Bad Gateway", {}, None),
                      urllib.error.URLError("connection reset")):
            with self.subTest(error=error), mock.patch("urllib.request.urlopen", side_effect=error) as request:
                with self.assertRaises(batch_ci.BatchError):
                    client.request("actions/jobs/1/rerun", method="POST")
                self.assertEqual(request.call_count, 1)
        self.assertEqual(delays, [])

    def test_only_a_no_content_answer_may_be_empty(self):
        client = batch_ci.GitHub("example/engine", "test-token")
        response = mock.MagicMock()
        response.__enter__.return_value.read.return_value = b""
        with mock.patch("urllib.request.urlopen", return_value=response):
            response.__enter__.return_value.status = 204
            self.assertIsNone(client.request("actions/workflows/batch-ci.yml/dispatches", "POST", {"ref": "main"}))
            response.__enter__.return_value.status = 200
            for method in ("GET", "POST"):
                with self.subTest(method=method), self.assertRaises(ValueError):
                    client.request("actions/runs/1", method)

    def test_api_metadata_and_response_boundaries(self):
        client = batch_ci.GitHub("example/engine", "test-token")
        response = mock.MagicMock()
        response.__enter__.return_value.read.return_value = json.dumps(
            {"object": {"type": "commit", "sha": CANDIDATE}}).encode()
        with mock.patch("urllib.request.urlopen", return_value=response) as request:
            self.assertEqual(client.head("develop"), CANDIDATE)
            self.assertEqual(request.call_args.args[0].full_url,
                             "https://api.github.com/repos/example/engine/git/ref/heads/develop")
        response.__enter__.return_value.read.return_value = b"x" * (2 * 1024 * 1024 + 1)
        with mock.patch("urllib.request.urlopen", return_value=response), self.assertRaises(batch_ci.BatchError):
            client.head("develop")
        for value in ("", "0" * 40, "--help", CANDIDATE + "\n"):
            with self.subTest(value=value), self.assertRaises(batch_ci.BatchError):
                batch_ci.validate_sha(value)


class CachePruningTests(unittest.TestCase):
    REF = "refs/heads/main"
    TOOLS = "1" * 64
    NEW_TOOLS = "2" * 64

    def entry(self, identifier, key, created, ref=REF, size=1024):
        return {"id": identifier, "key": key, "created_at": created, "ref": ref, "size_in_bytes": size}

    def test_family_strips_input_and_commit_hashes_of_repository_owned_keys(self):
        for key, family in (
                (f"ccache-v2-Linux-X64-linux-clang-asan-ubsan-native-{self.TOOLS}-{CANDIDATE}",
                 "ccache-v2-Linux-X64-linux-clang-asan-ubsan-native"),
                (f"conan-macos-v1-macOS-ARM64-native-{self.TOOLS}", "conan-macos-v1-macOS-ARM64-native"),
                (f"icu-probe-v1-Linux-{self.TOOLS}", "icu-probe-v1-Linux"),
                (f"shader-stages-v1-Linux-X64-{CANDIDATE}", "shader-stages-v1-Linux-X64"),
                ("editor-pages-v1-Linux-", "editor-pages-v1-Linux")):
            with self.subTest(key=key):
                self.assertEqual(batch_ci.cache_family(key), family)
        # Action-managed and unknown caches are never pruned.
        for key in (f"setup-python-Linux-x64-24.04-Ubuntu-python-3.12-pip-{self.TOOLS}",
                    f"node-cache-Linux-x64-npm-{self.TOOLS}", "ccache"):
            with self.subTest(key=key):
                self.assertIsNone(batch_ci.cache_family(key))

    def test_only_the_newest_entry_of_each_family_on_the_ref_survives(self):
        prefix = "ccache-v2-Linux-X64-linux-clang-development-"
        caches = [
            self.entry(1, f"{prefix}native-{self.TOOLS}-{BASE}", "2026-11-06T03:00:00Z"),
            self.entry(2, f"{prefix}native-{self.TOOLS}-{CANDIDATE}", "2026-11-07T03:00:00Z"),
            # A toolchain change leaves the older input hash unreachable too.
            self.entry(3, f"{prefix}native-{self.NEW_TOOLS}-{LATER}", "2026-11-08T03:00:00Z"),
            # Another variant is its own family.
            self.entry(4, f"{prefix}pch-{self.TOOLS}-{BASE}", "2026-11-05T03:00:00Z"),
            # Other refs and action-managed caches are left alone.
            self.entry(5, f"{prefix}native-{self.TOOLS}-{BASE}", "2026-11-01T03:00:00Z", ref="refs/heads/topic"),
            self.entry(6, f"setup-python-Linux-x64-pip-{self.TOOLS}", "2026-11-01T03:00:00Z"),
            {"id": "7", "key": f"{prefix}native-{self.TOOLS}-{BASE}", "ref": self.REF},
        ]
        superseded = batch_ci.select_superseded_caches(caches, self.REF)
        self.assertEqual([entry["id"] for entry in superseded], [1, 2])
        # Order of the listing does not matter; equal timestamps keep the higher ID.
        self.assertEqual([entry["id"] for entry in batch_ci.select_superseded_caches(caches[::-1], self.REF)], [1, 2])
        tied = [self.entry(9, f"{prefix}native-{self.TOOLS}-{BASE}", "2026-11-07T03:00:00Z"),
                self.entry(8, f"{prefix}native-{self.TOOLS}-{CANDIDATE}", "2026-11-07T03:00:00Z")]
        self.assertEqual([entry["id"] for entry in batch_ci.select_superseded_caches(tied, self.REF)], [8])

    def test_pruning_deletes_superseded_entries_and_continues_past_failures(self):
        prefix = "conan-v3-Linux-X64-linux-clang-debug-"
        caches = [self.entry(1, f"{prefix}{self.TOOLS}", "2026-11-01T00:00:00Z"),
                  self.entry(2, f"{prefix}{self.NEW_TOOLS}", "2026-11-02T00:00:00Z"),
                  self.entry(3, f"{prefix}{'3' * 64}", "2026-11-03T00:00:00Z")]
        client = mock.Mock()

        def request(path, method="GET", data=None):
            if method == "GET":
                self.assertEqual(path, f"actions/caches?ref={self.REF}&per_page=100&page=1")
                return {"total_count": len(caches), "actions_caches": caches}
            if path == "actions/caches/1":
                raise batch_ci.BatchError("GitHub DELETE actions/caches/1 failed with HTTP 404.")
            return None

        client.request.side_effect = request
        deleted, failures = batch_ci.prune_caches(client, self.REF)
        self.assertEqual([entry["id"] for entry in deleted], [2])
        self.assertEqual(len(failures), 1)
        self.assertIn(f"{prefix}{self.TOOLS}", failures[0])
        client.request.assert_any_call("actions/caches/2", "DELETE")
        summary = batch_ci.describe_pruning(deleted, failures)
        self.assertIn("Deleted 1 superseded caches", summary)
        self.assertIn("1 deletions failed", summary)

    def test_pruning_requires_a_branch_ref_and_a_complete_listing(self):
        client = mock.Mock()
        for ref in ("", "main", "refs/pull/1/merge", "refs/heads/main&ref=x"):
            with self.subTest(ref=ref), self.assertRaises(batch_ci.BatchError):
                batch_ci.prune_caches(client, ref)
        client.request.assert_not_called()
        client.request.return_value = {"message": "Resource not accessible"}
        with self.assertRaises(batch_ci.BatchError):
            batch_ci.prune_caches(client, self.REF)
        client.request.return_value = {"total_count": 10**6, "actions_caches": [self.entry(1, "pip-x", "")]}
        with self.assertRaises(batch_ci.BatchError):
            batch_ci.list_caches(client, self.REF)

    def test_only_cache_pruning_may_run_from_develop(self):
        environment = {"GITHUB_REPOSITORY": "example/engine", "GH_TOKEN": "token", "GITHUB_SHA": BASE}
        cases = (("prune-caches", "refs/heads/main", 0), ("prune-caches", "refs/heads/develop", 0),
                 ("prune-caches", "refs/heads/topic", 1), ("prune-caches", "refs/pull/1/merge", 1),
                 ("snapshot", "refs/heads/develop", 1), ("watch", "refs/heads/develop", 1),
                 ("promote", "refs/heads/develop", 1))
        for command, ref, expected in cases:
            with self.subTest(command=command, ref=ref), \
                    mock.patch.dict(os.environ, {**environment, "GITHUB_REF": ref}, clear=True), \
                    mock.patch.object(sys, "argv", ["batch_ci.py", command]), \
                    mock.patch.object(batch_ci, "prune_caches", return_value=([], [])) as prune, \
                    mock.patch.object(batch_ci, "snapshot") as capture, \
                    mock.patch("sys.stdout"), mock.patch("sys.stderr"):
                self.assertEqual(batch_ci.main(), expected)
                if expected == 0:
                    prune.assert_called_once()
                    self.assertEqual(prune.call_args.args[1], ref)
                else:
                    prune.assert_not_called()
                    capture.assert_not_called()

    def test_only_delete_accepts_an_empty_response(self):
        client = batch_ci.GitHub("example/engine", "test-token")
        response = mock.MagicMock()
        response.__enter__.return_value.read.return_value = b""
        with mock.patch("urllib.request.urlopen", return_value=response):
            self.assertIsNone(client.request("actions/caches/1", "DELETE"))
            with self.assertRaises(ValueError):
                client.head("develop")


START = datetime(2026, 11, 8, 21, 0, tzinfo=timezone.utc)


def watched_job(name, status="completed", conclusion="success", completed=None, started=None):
    def stamp(when):
        return None if when is None else when.isoformat().replace("+00:00", "Z")
    return {"name": name, "status": status, "conclusion": conclusion if status == "completed" else None,
            "started_at": stamp(started), "completed_at": stamp(completed)}


class WatchTests(unittest.TestCase):
    GRACE = batch_ci.STOP_GRACE_SECONDS

    def test_suites_without_failures_keep_running(self):
        jobs = [watched_job("Capture develop candidate"), watched_job("Watch for failed suites", "in_progress"),
                watched_job("native / Source formatting", completed=START),
                watched_job("native / ASan and UBSan (1/4)", "in_progress")]
        self.assertEqual(batch_ci.watch_decision(jobs, START + timedelta(hours=5)), "wait")

    def test_failure_gives_running_jobs_the_grace_period_then_stops(self):
        failed_at = START + timedelta(minutes=5)
        jobs = [watched_job("native / Clang static analysis (0)", conclusion="failure", completed=failed_at),
                watched_job("native / ASan and UBSan (1/4)", "in_progress"),
                watched_job("windows / MSVC host and D3D12 / MSBuild", "queued")]
        just_before = failed_at + timedelta(seconds=self.GRACE - 1)
        self.assertEqual(batch_ci.watch_decision(jobs, just_before), "wait")
        self.assertEqual(batch_ci.watch_decision(jobs, failed_at + timedelta(seconds=self.GRACE)), "stop")
        # The earliest failure starts the period; timed-out and startup failures count too.
        for conclusion in ("timed_out", "startup_failure"):
            later = [watched_job("browser / compile-and-package", conclusion=conclusion,
                                 completed=failed_at + timedelta(minutes=20)), *jobs]
            self.assertEqual(batch_ci.watch_decision(later, failed_at + timedelta(seconds=self.GRACE)), "stop")

    def test_a_late_first_failure_lets_the_remaining_jobs_report(self):
        # The longest lanes were cancelled 30 minutes after a failure two hours in, so
        # their own failures waited for a later batch.
        grace = timedelta(seconds=self.GRACE)
        late = START + timedelta(seconds=batch_ci.LATE_FAILURE_SECONDS)

        def listing(failed_at):
            return [watched_job("Capture develop candidate", completed=START, started=START - timedelta(hours=1)),
                    watched_job("native / Source formatting", completed=START + timedelta(minutes=2), started=START),
                    watched_job("native / macOS native backends and diagnostics", conclusion="failure",
                                completed=failed_at, started=START + timedelta(minutes=20)),
                    watched_job("native / ASan and UBSan (1/4)", "in_progress", started=START)]
        self.assertEqual(batch_ci.watch_decision(listing(late), late + 10 * grace), "wait")
        # Just before the boundary the batch still stops, and only suite jobs set its start.
        early = late - timedelta(seconds=1)
        self.assertEqual(batch_ci.watch_decision(listing(early), early + grace), "stop")
        # The first failure decides: a later one does not turn an early failure into a late one.
        both = [*listing(late), watched_job("native / Build-time budget", conclusion="failure",
                                            completed=START + timedelta(minutes=5), started=START)]
        self.assertEqual(batch_ci.watch_decision(both, late), "stop")
        # The watch still ends when every suite has completed.
        self.assertEqual(batch_ci.watch_decision([*listing(late), watched_job(batch_ci.COMPLETION_JOB, "queued")],
                                                 late + grace), "done")

    def test_only_suite_failures_stop_and_completion_ends_the_watch(self):
        late = START + timedelta(hours=3)
        unrelated = [watched_job("Capture develop candidate", conclusion="failure", completed=START),
                     watched_job("Promote validated candidate", conclusion="failure", completed=START),
                     watched_job("unknown / Job", conclusion="failure", completed=START),
                     watched_job("native / ASan and UBSan (2/4)", conclusion="cancelled", completed=START),
                     watched_job("native / Development and SDK", "in_progress")]
        self.assertEqual(batch_ci.watch_decision(unrelated, late), "wait")
        failed = [watched_job("native / Ubuntu Clang", conclusion="failure", completed=START)]
        self.assertEqual(batch_ci.watch_decision([*failed, watched_job(batch_ci.COMPLETION_JOB, "queued")], late),
                         "done")
        # A failure without a completion time is never treated as old enough.
        undated = [dict(failed[0], completed_at=None)]
        self.assertEqual(batch_ci.watch_decision(undated, late), "wait")

    def test_aggregate_gate_alone_does_not_stop_the_batch(self):
        # The native gate fails when a job never acquired a runner; stopping then
        # would cancel unrelated suites and defeat the runner retry.
        late = START + timedelta(hours=3)
        gate = [watched_job("native / Ubuntu Clang", conclusion="failure", completed=START),
                watched_job("native / macOS native backends and diagnostics", conclusion="cancelled", completed=START),
                watched_job("threading / macOS threading", "in_progress")]
        self.assertEqual(batch_ci.watch_decision(gate, late), "wait")
        real = [*gate, watched_job("native / Build-time budget", conclusion="failure", completed=START)]
        self.assertEqual(batch_ci.watch_decision(real, late), "stop")

    def run_watch(self, listings, *, limit_seconds=batch_ci.WATCH_LIMIT_SECONDS, waiting=lambda now: True, attempt=None,
                  unfixed=lambda now: []):
        now = [START]
        sleeps = []

        class Client:
            def request(self, path):
                self.paths.append(path)
                listing = listings.pop(0)
                if isinstance(listing, Exception):
                    raise listing
                return {"total_count": len(listing), "jobs": listing}

        client = Client()
        client.paths = []

        def sleep(seconds):
            sleeps.append(seconds)
            now[0] += timedelta(seconds=seconds)

        with mock.patch("batch_ci.has_waiting_batch", side_effect=lambda client, run_id: waiting(now[0])), \
                mock.patch("batch_ci.unfixed_failures", side_effect=lambda client, jobs, failed: unfixed(now[0])):
            result = batch_ci.watch(client, 42, clock=lambda: now[0], sleep=sleep, limit_seconds=limit_seconds,
                                    attempt=attempt)
        return result, client.paths, sleeps

    def test_watcher_signals_first_and_late_failures_once_per_attempt(self):
        first = watched_job("native / Build-time budget", conclusion="failure", completed=START)
        late = watched_job("windows / Editor", conclusion="timed_out", completed=START)
        gate = watched_job("native / Ubuntu Clang", conclusion="failure", completed=START)
        end = watched_job(batch_ci.COMPLETION_JOB, "queued")
        with mock.patch("batch_ci.signal_health") as signal:
            signal.side_effect = [batch_ci.BatchError("unavailable"), None, None]
            self.run_watch([[gate], [first], [first], [first], [late, first], [first, late, end]], attempt=2)
        self.assertEqual([call.args[1:] for call in signal.call_args_list], [(42, 2)] * 3)
        client = mock.Mock()
        batch_ci.signal_health(client, 42, 2)
        client.request.assert_called_once_with("actions/workflows/develop-health.yml/dispatches", "POST", {
            "ref": "main", "inputs": {"run_id": "42", "run_attempt": "2", "running": "true"}})

    def test_watcher_refreshes_only_for_a_confirmed_timeout_in_this_attempt(self):
        cancelled = watched_job("native / Editor", conclusion="cancelled", completed=START)
        cancelled.update(id=41, run_attempt=2, runner_name="hosted",
                         steps=[{"started_at": START.isoformat(), "conclusion": "cancelled"}])
        gate = watched_job("native / Ubuntu Clang", conclusion="failure", completed=START)
        end = watched_job(batch_ci.COMPLETION_JOB, "queued")
        annotations = [[], [{"annotation_level": "failure",
                             "message": "The job has exceeded the maximum execution time of 1m0s"}]]
        listings = [[cancelled, gate], [cancelled, gate, end]]

        def read(path):
            if path.startswith("check-runs/"):
                return annotations.pop(0)
            if "/attempts/1/" in path:
                return {"total_count": 1, "jobs": [dict(cancelled, run_attempt=1, conclusion="success")]}
            jobs = listings.pop(0)
            return {"total_count": len(jobs), "jobs": jobs}

        client = mock.Mock()
        client.request.side_effect = read
        with mock.patch("batch_ci.signal_health") as signal:
            result = batch_ci.watch(client, 42, attempt=2, sleep=lambda seconds: None)
        self.assertEqual(result, (False, ["native / Editor"]))
        signal.assert_called_once_with(client, 42, 2)

    def test_watch_polls_until_the_grace_period_after_a_failure(self):
        running = [watched_job("native / ASan and UBSan (1/4)", "in_progress")]
        failed = [*running, watched_job("native / Build-time budget", conclusion="failure",
                                        completed=START + timedelta(minutes=1))]
        polls = 2 + self.GRACE // batch_ci.WATCH_INTERVAL_SECONDS
        (should_stop, names), paths, sleeps = self.run_watch([running, *([failed] * polls)])
        self.assertTrue(should_stop)
        self.assertEqual(names, ["native / Build-time budget"])
        self.assertTrue(all(path == "actions/runs/42/jobs?filter=latest&per_page=100&page=1" for path in paths))
        self.assertTrue(set(sleeps) == {batch_ci.WATCH_INTERVAL_SECONDS})

    def test_a_rejected_batch_runs_on_until_another_batch_waits(self):
        # Batch 51486659444 was cancelled after an hour and the slot then sat empty for
        # three, so its sanitizer and macOS jobs never reported.
        failed = [watched_job("native / ASan and UBSan (1/4)", "in_progress"),
                  watched_job("native / Build-time budget", conclusion="failure", completed=START)]
        done = [*failed, watched_job(batch_ci.COMPLETION_JOB, "queued")]
        grace_polls = self.GRACE // batch_ci.WATCH_INTERVAL_SECONDS
        (should_stop, names), paths, _ = self.run_watch([failed] * (grace_polls + 60) + [done], waiting=lambda now: False)
        self.assertEqual((should_stop, names), (False, ["native / Build-time budget"]))
        self.assertEqual(len(paths), grace_polls + 61)
        # A batch that arrives later stops it at the next poll.
        arrival = START + timedelta(seconds=2 * self.GRACE)
        (should_stop, _), _, sleeps = self.run_watch([failed] * 100, waiting=lambda now: now >= arrival)
        self.assertTrue(should_stop)
        self.assertEqual(sum(sleeps), 2 * self.GRACE)

        # An unanswered check leaves the batch running.
        def unavailable(now):
            raise batch_ci.BatchError("HTTP 502")
        with mock.patch("sys.stderr"):
            (should_stop, _), _, _ = self.run_watch([failed] * (grace_polls + 3) + [done], waiting=unavailable)
        self.assertFalse(should_stop)

    def test_a_waiting_batch_stops_only_one_whose_failures_are_all_declared_fixed(self):
        # A scheduled run stopped batch 52074660303 with no fix merged, then failed the same way.
        name = "native / Build-time budget"
        failed = [watched_job("native / ASan and UBSan (3/4)", "in_progress"),
                  watched_job(name, conclusion="failure", completed=START)]
        done = [*failed, watched_job(batch_ci.COMPLETION_JOB, "queued")]
        grace_polls = self.GRACE // batch_ci.WATCH_INTERVAL_SECONDS
        with mock.patch("sys.stdout") as stdout:
            (should_stop, names), _, _ = self.run_watch([failed] * (grace_polls + 60) + [done], unfixed=lambda now: [name])
        self.assertEqual((should_stop, names), (False, [name]))
        text = "".join(call.args[0] for call in stdout.write.call_args_list)
        self.assertEqual(text.count(f"declares a Batch-Fix for: {name}."), 1)
        # Merging the last fix stops it at the next poll.
        merge = START + timedelta(seconds=2 * self.GRACE)
        with mock.patch("sys.stdout"):
            (should_stop, _), _, sleeps = self.run_watch([failed] * 100, unfixed=lambda now: [] if now >= merge else [name])
        self.assertTrue(should_stop)
        self.assertEqual(sum(sleeps), 2 * self.GRACE)

    def test_the_stop_reads_declarations_merged_after_the_capture(self):
        jobs = [watched_job(batch_ci.CAPTURE_JOB, completed=START),
                watched_job("native / A", conclusion="failure", completed=START),
                watched_job("windows / B", conclusion="failure", completed=START)]
        after = (START + timedelta(hours=1)).isoformat()

        def decide(*pulls, waits=True, listing=jobs):
            client = mock.Mock()
            client.request.return_value = [{"merged_at": merged_at, "updated_at": after, "body": body}
                                           for merged_at, body in pulls]
            with mock.patch("batch_ci.has_waiting_batch", return_value=waits):
                result = batch_ci.should_free_slot(client, 42, listing, ["native / A", "windows / B"])
            return result, client.request.call_count
        first, second = (after, "Batch-Fix: native / A"), (after, "Text\r\nBatch-Fix: windows / B\r\n")
        self.assertEqual(decide(first, second)[0], (True, ""))
        (should_stop, reason), _ = decide(first)
        self.assertFalse(should_stop)
        self.assertTrue(reason.endswith("Batch-Fix for: windows / B."), reason)
        before = (START - timedelta(minutes=1)).isoformat()
        self.assertFalse(decide(first, (before, second[1]))[0][0])
        self.assertFalse(decide(first, (None, second[1]))[0][0])
        # Pull requests are read only when a batch waits, and an unknown capture time decides nothing.
        self.assertEqual(decide(first, second, waits=False), ((False, ""), 0))
        with self.assertRaises(batch_ci.BatchError):
            decide(first, second, listing=jobs[1:])

    def test_only_a_newer_run_with_new_changes_counts_as_waiting(self):
        def waits(*runs, develop="d" * 40):
            client = mock.Mock()
            client.request.return_value = {"workflow_runs": [{"id": run_id, "status": status} for run_id, status in runs]}
            client.head.side_effect = {"develop": develop, batch_ci.ATTEMPT_BRANCH: "a" * 40}.__getitem__
            return batch_ci.has_waiting_batch(client, 42)
        self.assertTrue(waits((50, "pending"), (42, "in_progress")))
        self.assertTrue(waits((50, "queued"), (42, "in_progress")))
        self.assertFalse(waits((42, "in_progress")))
        self.assertFalse(waits((50, "completed"), (42, "in_progress"), (30, "pending")))
        # A tick that would capture the candidate already rejected frees nothing.
        self.assertFalse(waits((50, "pending"), (42, "in_progress"), develop="a" * 40))

    def test_a_run_ends_by_itself_only_if_its_promotion_was_evaluated(self):
        for conclusion, expected in (("skipped", True), ("failure", True), ("success", True),
                                     ("cancelled", False), (None, False)):
            with self.subTest(conclusion=conclusion):
                jobs = [watched_job(batch_ci.PROMOTION_JOB, conclusion=conclusion)]
                self.assertIs(batch_ci.has_run_to_end(jobs), expected)
        self.assertFalse(batch_ci.has_run_to_end([]))
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/batch-ci.yml").read_text()
        self.assertIn(f"    name: {batch_ci.PROMOTION_JOB}\n", split_jobs(workflow)["promote"])

    def test_watch_fails_open_when_listing_or_time_runs_out(self):
        error = batch_ci.BatchError("HTTP 502")
        (should_stop, names), _, _ = self.run_watch([error] * 5)
        self.assertEqual((should_stop, names), (False, []))
        # Transient errors reset after a good listing.
        done = [watched_job(batch_ci.COMPLETION_JOB, "queued")]
        (should_stop, _), paths, _ = self.run_watch([error] * 4 + [[]] + [error] * 4 + [done])
        self.assertFalse(should_stop)
        self.assertEqual(len(paths), 10)
        running = [watched_job("native / Development and SDK", "in_progress")]
        (should_stop, _), paths, _ = self.run_watch([running] * 3, limit_seconds=3 * batch_ci.WATCH_INTERVAL_SECONDS)
        self.assertFalse(should_stop)
        self.assertEqual(len(paths), 3)

    def test_job_listing_pages_until_total_and_is_bounded(self):
        class Client:
            def __init__(self, total, per_page):
                self.total = total
                self.per_page = per_page

            def request(self, path):
                return {"total_count": self.total, "jobs": [{"name": "native / x"}] * self.per_page}

        self.assertEqual(len(batch_ci.list_run_jobs(Client(200, 100), 1)), 200)
        with self.assertRaises(batch_ci.BatchError):
            batch_ci.list_run_jobs(Client(150, 100), 1)
        with self.assertRaises(batch_ci.BatchError):
            batch_ci.list_run_jobs(Client(10_000, 100), 1)

    def test_summary_names_failed_jobs_and_the_stop(self):
        summary = batch_ci.describe_watch(True, ["native / Build-time budget"])
        self.assertIn("Batch stopped early", summary)
        self.assertIn("- native / Build-time budget", summary)
        self.assertIn("Batch finished with failures", batch_ci.describe_watch(False, ["native / x"]))


class WorkflowContractTests(unittest.TestCase):
    ROOT = Path(__file__).resolve().parents[2]

    def test_all_candidate_checkouts_use_the_same_frozen_sha(self):
        for name in ("ci.yml", "project-sdk.yml", "wiki.yml", "webgpu-probe.yml", "filesystem-recovery.yml",
                     "threading-platforms.yml", "windows-direct3d12.yml"):
            workflow = (self.ROOT / ".github/workflows" / name).read_text()
            checkouts = re.findall(r"      - uses: actions/checkout@[^\n]+\n(.*?)(?=      - |\n  [a-z]|\Z)",
                                   workflow, re.DOTALL)
            self.assertTrue(checkouts, name)
            for step in checkouts:
                with self.subTest(workflow=name):
                    self.assertIn("ref: ${{ inputs.batch_sha || github.sha }}", step)
                    self.assertIn("persist-credentials: false", step)

    def test_windows_lanes_leave_integration_pull_requests_to_the_batch(self):
        def triggers(name):
            workflow = (self.ROOT / ".github/workflows" / name).read_text()
            return workflow.split("\non:\n", 1)[1].split("\npermissions:\n", 1)[0] + "\n"

        direct3d12 = triggers("windows-direct3d12.yml")
        self.assertIn("  workflow_call:\n", direct3d12)
        self.assertIn("  workflow_dispatch:\n", direct3d12)
        self.assertNotRegex(direct3d12, r"(?m)^  (pull_request|pull_request_target|push|merge_group):")
        # The threading lane stays targeted at the backends only it executes;
        # Windows build inputs shared with the Direct3D 12 lane belong to the batch.
        threading = triggers("threading-platforms.yml")
        paths = re.findall(r"(?m)^      - '([^']+)'$", threading.split("  pull_request:\n", 1)[1])
        self.assertCountEqual(paths, [".github/workflows/threading-platforms.yml", "modules/foundation/threading/**"])

    def test_promotion_privilege_is_separate_from_candidate_execution(self):
        workflow = (self.ROOT / ".github/workflows/batch-ci.yml").read_text()
        self.assertIn("group: ludus-batch-promotion\n  cancel-in-progress: false", workflow)
        for name in batch_ci.VALIDATION_JOBS:
            job = workflow.split(f"\n  {name}:\n", 1)[1].split("\n\n  ", 1)[0]
            self.assertIn("batch_sha: ${{ needs.snapshot.outputs.candidate_sha }}", job)
            self.assertNotIn("secrets:", job)
        promote = workflow.split("\n  promote:\n", 1)[1].split("\n  publish:\n", 1)[0]
        self.assertIn("environment: batch-promotion", promote)
        dependencies = re.search(r"needs: \[([^\]]+)\]", promote)
        self.assertCountEqual(dependencies.group(1).split(", "),
                              ["snapshot", "recovery", *batch_ci.VALIDATION_JOBS])
        checkout = promote.split("uses: actions/checkout@", 1)[1].split("      - name:", 1)[0]
        self.assertNotIn("batch_sha", checkout)
        self.assertIn("!cancelled()", promote)
        self.assertIn("BATCH_CI_ENABLED", workflow)
        snapshot = workflow.split("\n  snapshot:\n", 1)[1].split("\n  native:\n", 1)[0]
        self.assertIn("environment: batch-promotion", snapshot)
        self.assertNotRegex(snapshot, r"(?m)^      contents: write$")
        self.assertIn("    needs: promote", workflow.split("\n  publish:\n", 1)[1])

    def test_linux_wiki_and_intel_docs_start_at_capture_and_all_gate_promotion(self):
        root = self.ROOT / ".github/workflows"
        batch = split_jobs((root / "batch-ci.yml").read_text())
        wiki = (root / "wiki.yml").read_text()
        jobs = split_jobs(wiki)
        self.assertIn("    needs: snapshot\n", batch["wiki"])
        self.assertIn("    needs: snapshot\n", batch["wiki-macos-intel"])
        # The short ARM checks run inside the macOS native job, not as jobs of their own.
        self.assertIn("    needs: snapshot\n", batch["sdk"])
        for name in batch_ci.RETIRED_SUITE_JOBS:
            self.assertNotIn(name, batch)
        self.assertNotIn("batch_macos_tools_runner", batch["wiki"])
        self.assertIn("      batch_macos_tools_runner: macos-15-intel\n", batch["wiki-macos-intel"])
        for name in ("wiki", "wiki-macos-intel"):
            self.assertIn(f"needs.{name}.result == 'success'", batch["promote"])
        self.assertIn("format('-{0}', inputs.batch_macos_tools_runner)", wiki)
        for name in ("api-documentation", "editor"):
            self.assertIn("inputs.batch_macos_tools_runner == ''", jobs[name])
        self.assertIn("    needs: editor\n", jobs["sample-playback"])
        self.assertIn("    needs: [editor, sample-playback]\n", jobs["build"])
        macos_tools = jobs["macos-documentation-tools"]
        self.assertIn("inputs.batch_sha == '' || inputs.batch_macos_tools_runner != ''", macos_tools)
        self.assertIn("fromJSON(format('[\"{0}\"]', inputs.batch_macos_tools_runner))", macos_tools)
        self.assertIn("fromJSON('[\"macos-15\", \"macos-15-intel\"]')", macos_tools)
        self.assertIn("if: inputs.batch_sha == ''", jobs["deploy"])

    def test_retired_suites_still_count_in_runs_of_an_earlier_definition(self):
        # Batches run main's definitions, so these jobs appear until the change is promoted.
        self.assertTrue(batch_ci.is_suite_job("threading / macOS threading race detection"))
        self.assertTrue(batch_ci.is_suite_job("wiki-macos / Documentation tools (macos-15)"))
        self.assertFalse(batch_ci.is_suite_job("unknown / job"))
        self.assertFalse(set(batch_ci.RETIRED_SUITE_JOBS) & set(batch_ci.SUITE_JOBS))

    def test_tick_that_validates_nothing_is_cancelled_rather_than_green(self):
        workflow = (self.ROOT / ".github/workflows/batch-ci.yml").read_text()
        job = split_jobs(workflow)["unvalidated"]
        self.assertIn("    needs: snapshot\n", job)
        self.assertIn("    if: needs.snapshot.outputs.should_run == 'false'\n", job)
        self.assertIn("    permissions:\n      actions: write\n    steps:", job)
        run = job.split("        run: |\n", 1)[1]
        self.assertIn('gh run cancel "$GITHUB_RUN_ID"', run)
        # If cancellation does not take effect, the run must fail, not pass.
        self.assertTrue(run.rstrip().endswith("exit 1"))
        # The cancelling privilege stays out of the capture job and the promotion chain.
        snapshot = workflow.split("\n  snapshot:\n", 1)[1].split("\n  native:\n", 1)[0]
        self.assertNotIn("actions: write", snapshot)
        promote = workflow.split("\n  promote:\n", 1)[1].split("\n  publish:\n", 1)[0]
        self.assertNotIn("unvalidated", promote)

    def test_only_a_stale_scheduled_run_dispatches_the_batch_coordinator(self):
        # The schedule and the batch starter start batches; the starter first checks that
        # none is waiting (test_batch_start). The runner retry replaces a tick that held
        # back for it (HeldBatchTests), and a tick that waited out a promotion replaces
        # itself once. A dispatch per develop merge, or one that a dispatched run can
        # repeat, floods the run list with replaced and cancelled requests.
        dispatch = r"gh workflow run [\"']?batch-ci\.yml"
        for path in (self.ROOT / ".github/workflows").glob("*.yml"):
            with self.subTest(workflow=path.name):
                expected = 1 if path.name == "batch-ci.yml" else 0
                self.assertEqual(len(re.findall(dispatch, path.read_text())), expected)
        workflow = (self.ROOT / ".github/workflows/batch-ci.yml").read_text()
        self.assertIn("      should_replace: ${{ steps.capture.outputs.should_replace }}\n",
                      split_jobs(workflow)["snapshot"])
        replace, cancel = split_jobs(workflow)["unvalidated"].split("      - name: Cancel this run", 1)
        self.assertRegex(replace, dispatch + r' --repo "\$GITHUB_REPOSITORY" --ref main\n')
        self.assertIn("        if: github.event_name == 'schedule' && "
                      "needs.snapshot.outputs.should_replace == 'true'\n", replace)
        # The request precedes the cancellation that ends this run.
        self.assertIn("gh run cancel", cancel)

    def test_failed_batch_is_stopped_by_trusted_code_outside_promotion(self):
        workflow = (self.ROOT / ".github/workflows/batch-ci.yml").read_text()
        watch = workflow.split("\n  watch:\n", 1)[1].split("\n\n  ", 1)[0]
        self.assertIn("checks: read", watch)
        self.assertIn("pull-requests: read", watch)
        self.assertIn("actions: write", watch)
        self.assertIn("    needs: snapshot\n", watch)
        self.assertIn("    if: needs.snapshot.outputs.should_run == 'true'\n", watch)
        self.assertIn("    name: Watch for failed suites\n", watch)
        self.assertIn("    permissions:\n      contents: read\n      actions: write\n", watch)
        self.assertIn("    timeout-minutes: 360\n", watch)
        self.assertLess(batch_ci.WATCH_LIMIT_SECONDS, 360 * 60)
        self.assertIn("run: python3 scripts/python/batch_ci.py watch", watch)
        self.assertNotIn("batch_sha", watch)
        self.assertIn(f"    name: {batch_ci.WATCH_JOB}\n", watch)
        # The watcher stops the batch on the runner it already has. A separate job waited 36 minutes
        # for one in batch 52170809548. Only this last step sees the decision.
        self.assertNotIn("stop", split_jobs(workflow))
        self.assertEqual(workflow.count("should_stop"), 1)
        watching, stop = watch.split(f"      - name: {batch_ci.STOP_JOB}\n", 1)
        self.assertIn("        id: watch\n", watching)
        self.assertTrue(stop.startswith("        if: steps.watch.outputs.should_stop == 'true'\n"), stop)
        self.assertNotIn("      - ", stop)
        run = stop.split("        run: |\n", 1)[1]
        self.assertIn('gh run cancel "$GITHUB_RUN_ID"', run)
        self.assertTrue(run.rstrip().endswith("exit 1"))
        # The completion signal is the job that starts only after every suite.
        self.assertIn(f"    name: {batch_ci.COMPLETION_JOB}\n", workflow.split("\n  prune-caches:\n", 1)[1])
        # The watcher does not gate promotion; promotion and suites never receive the cancel privilege.
        for name in ("promote", "prune-caches", *batch_ci.VALIDATION_JOBS):
            section = workflow.split(f"\n  {name}:\n", 1)[1].split("\n\n  ", 1)[0]
            with self.subTest(job=name):
                self.assertNotRegex(section, r"needs: \[?[^\n]*\b(watch|stop)\b")

    def test_cache_pruning_runs_trusted_code_after_every_suite_without_gating_promotion(self):
        workflow = (self.ROOT / ".github/workflows/batch-ci.yml").read_text()
        job = workflow.split("\n  prune-caches:\n", 1)[1].split("\n\n  ", 1)[0]
        dependencies = re.search(r"needs: \[([^\]]+)\]", job)
        self.assertCountEqual(dependencies.group(1).split(", "), ["snapshot", "recovery", *batch_ci.VALIDATION_JOBS])
        # A cancelled batch prunes nothing: waiting for a runner would hold the promotion slot.
        # The next batch's watcher prunes in its place, on the runner it already has.
        self.assertIn("    if: ${{ !cancelled() && needs.snapshot.outputs.should_run == 'true' }}\n", job)
        watch = split_jobs(workflow)["watch"]
        prune = watch.split("      - name: Prune caches that a cancelled batch left\n", 1)[1].split("\n      - ", 1)[0]
        self.assertIn("        continue-on-error: true\n", prune)
        self.assertIn("run: python3 scripts/python/batch_ci.py prune-caches", prune)
        self.assertLess(watch.index("prune-caches"), watch.index("batch_ci.py watch"))
        self.assertIn("    permissions:\n      contents: read\n      actions: write\n", job)
        self.assertNotIn("batch_sha", job)
        self.assertNotIn("environment:", job)
        self.assertIn("run: python3 scripts/python/batch_ci.py prune-caches", job)
        # Neither the cache privilege nor this job reaches candidate execution or promotion.
        for name in ("promote", *batch_ci.VALIDATION_JOBS):
            section = workflow.split(f"\n  {name}:\n", 1)[1].split("\n\n  ", 1)[0]
            with self.subTest(job=name):
                self.assertNotIn("prune-caches", section)
                self.assertNotIn("actions: write", section)

    def test_a_cancelled_batch_queues_no_job_except_its_follow_ups(self):
        # On 2026-12-27 the gate, pruning and follow-ups of batch 52074660303 each waited for a
        # runner in turn and held the promotion slot for 45 minutes after the batch was stopped.
        jobs = split_jobs((self.ROOT / ".github/workflows/batch-ci.yml").read_text())
        for name, job in jobs.items():
            condition = re.search(r"(?m)^    if: (.*(?:\n      .*)*)", job)
            if name != "follow-ups" and condition is not None and "always()" in condition.group(1):
                with self.subTest(job=name):
                    self.assertIn("!cancelled()", condition.group(1))
        called = {re.search(r"uses: \./\.github/workflows/(\S+)", jobs[name]).group(1) for name in batch_ci.SUITE_JOBS}
        for workflow in sorted(called):
            for name, job in split_jobs((self.ROOT / ".github/workflows" / workflow).read_text()).items():
                condition = re.search(r"(?m)^    if: (.*)$", job.split("\n    steps:", 1)[0])
                if condition is not None and "always()" in condition.group(1):
                    with self.subTest(workflow=workflow, job=name):
                        self.assertIn("(!inputs.batch_sha || !cancelled())", condition.group(1))

    def test_only_a_promoted_commit_is_recorded_as_validated(self):
        client = mock.Mock(repository="example/engine")
        client.head.return_value = CANDIDATE
        batch_ci.record_validation(client, CANDIDATE, 42)
        path, method, data = client.request.call_args.args
        self.assertEqual((path, method), (f"statuses/{CANDIDATE}", "POST"))
        self.assertEqual((data["state"], data["context"]), ("success", batch_ci.VALIDATION_STATUS))
        self.assertEqual(data["target_url"], "https://github.com/example/engine/actions/runs/42")
        client.request.reset_mock()
        for candidate in (BASE, "main", ""):
            with self.subTest(candidate=candidate), self.assertRaises(batch_ci.BatchError):
                batch_ci.record_validation(client, candidate, 42)
        client.request.assert_not_called()

    def test_promotion_records_the_validated_commit_without_depending_on_it(self):
        promote = split_jobs((self.ROOT / ".github/workflows/batch-ci.yml").read_text())["promote"]
        self.assertEqual(read_permissions(promote, "    "), {"contents": "read", "statuses": "write"})
        record = promote.split("      - name: Record the validated commit for the nightly run\n", 1)[1]
        self.assertIn("        continue-on-error: true\n", record)
        self.assertIn("GH_TOKEN: ${{ github.token }}\n", record)
        self.assertIn('batch_ci.py record-validation --candidate "$BATCH_CANDIDATE_SHA"', record)
        self.assertLess(promote.index("batch_ci.py promote "), promote.index("batch_ci.py record-validation "))

    def test_promotion_requests_sdk_publication_without_holding_the_batch(self):
        workflow = (self.ROOT / ".github/workflows/batch-ci.yml").read_text()
        job = workflow.split("\n  publish-sdks:\n", 1)[1].split("\n\n  ", 1)[0]
        self.assertIn("    needs: [snapshot, promote]\n", job)
        self.assertIn("    if: always() && !cancelled() && needs.promote.result == 'success'\n", job)
        # A failed request must not turn a promoted batch red; the dispatch returns at once.
        self.assertIn("    continue-on-error: true\n", job)
        self.assertIn("    permissions:\n      actions: write\n    steps:", job)
        self.assertNotIn("actions/checkout", job)
        self.assertNotIn("environment:", job)
        self.assertIn('gh workflow run sdk-publish.yml --repo "$GITHUB_REPOSITORY" --ref main '
                      '-f commit="$CANDIDATE_SHA"', job)
        self.assertIn("CANDIDATE_SHA: ${{ needs.snapshot.outputs.candidate_sha }}", job)
        # Promotion and the suites never wait for publication or receive its privilege.
        for name in ("promote", *batch_ci.VALIDATION_JOBS):
            section = workflow.split(f"\n  {name}:\n", 1)[1].split("\n\n  ", 1)[0]
            with self.subTest(job=name):
                self.assertNotIn("publish-sdks", section)

    def test_sdk_publication_builds_read_only_and_publishes_from_main(self):
        workflow = (self.ROOT / ".github/workflows/sdk-publish.yml").read_text()
        self.assertRegex(workflow, r"(?m)^on:\n  workflow_dispatch:\n")
        self.assertNotRegex(workflow, r"(?m)^  (push|pull_request|pull_request_target|schedule|workflow_run):")
        self.assertIn("permissions:\n  contents: read\n", workflow)
        self.assertIn("group: ludus-sdk-publish\n  cancel-in-progress: false", workflow)
        jobs = split_jobs(workflow)
        self.assertEqual(set(jobs), {"plan", "build", "publish"})
        self.assertIn("    if: github.ref == 'refs/heads/main'\n", jobs["plan"])
        self.assertIn("sdk_release.py plan", jobs["plan"])
        # Only the publish job writes, and it runs the trusted checkout, never the packaged commit.
        for name in ("plan", "build"):
            self.assertNotIn("contents: write", jobs[name])
        self.assertIn("    permissions:\n      contents: write\n", jobs["publish"])
        self.assertNotIn("inputs.commit }}\n          path", jobs["publish"])
        self.assertNotIn("ref: ${{ inputs.commit }}", jobs["publish"])
        self.assertIn("ref: ${{ inputs.commit }}\n          path: engine\n", jobs["build"])
        self.assertIn("python3 tooling/scripts/python/sdk_release.py build", jobs["build"])
        # The publisher owns the platform and flavor lists; the workflow names none.
        for name in ("linux-x64", "macos-arm64", "Development", "Release", "ubuntu-24.04\n      matrix"):
            self.assertNotIn(name, jobs["build"])
        self.assertIn("matrix: ${{ fromJSON(needs.plan.outputs.matrix) }}", jobs["build"])
        # The requested commit reaches shell commands only through the environment.
        for job in jobs.values():
            for line in job.splitlines():
                if "${{ inputs.commit }}" in line:
                    self.assertRegex(line, r"^\s+(name: |ref: |COMMIT: )")

    def test_publication_explicitly_checks_promotion_after_optional_ancestor_skips(self):
        workflow = (self.ROOT / ".github/workflows/batch-ci.yml").read_text()
        publish = workflow.split("\n  publish:\n", 1)[1].split("    steps:\n", 1)[0]
        condition = re.search(r"(?m)^    if: (.*)$", publish)
        self.assertIsNotNone(condition, "Implicit success() also rejects intentionally skipped recovery ancestors.")
        self.assertIn("always()", condition.group(1))
        self.assertIn("!cancelled()", condition.group(1))
        self.assertIn("needs.promote.result == 'success'", condition.group(1))


class WorkflowTargetTests(unittest.TestCase):
    """Batch jobs run main's workflow definitions against the develop candidate.

    A CMake target that main's workflows still build must exist in the candidate,
    or every batch fails with "ninja: error: unknown target" until promotion.
    """
    ROOT = Path(__file__).resolve().parents[2]
    TRUSTED_REFERENCE = "origin/main"
    # Names separated by blanks or shell line continuations, ending at the next option or command.
    TARGET_LIST = re.compile(r"--target((?:(?:[ \t]+|[ \t]*\\\n\s*)[A-Za-z_]\w*(?![\w/.-]))+)")
    TARGET_NAME = re.compile(r"[A-Za-z_]\w*")
    CMAKE_NAME = re.compile(r"ludus_[\w${}]*")

    # CLI executables such as luslc need not have the ludus_ prefix. Require
    # a declaration so a reference to a removed tool cannot satisfy the check.
    EXECUTABLE = re.compile(r"^[ \t]*add_executable\s*\(\s*([A-Za-z_]\w*)(?=\s|\))", re.MULTILINE)

    def test_unprefixed_executables_need_a_complete_declaration_name(self):
        declarations = ("  add_executable(luslc main.cpp)\n"
                        "# add_executable(obsolete main.cpp)\n"
                        "add_executable(another-tool main.cpp)\n"
                        "target_link_libraries(removed PRIVATE example)\n")
        self.assertEqual(self.EXECUTABLE.findall(declarations), ["luslc"])

    def defined_target_patterns(self) -> list[re.Pattern[str]]:
        listing = subprocess.run(["git", "-C", str(self.ROOT), "ls-files", "*CMakeLists.txt", "*.cmake"],
                                 capture_output=True, text=True, check=True)
        names = set()
        for name in listing.stdout.split("\n"):
            if name:
                text = (self.ROOT / name).read_text(encoding="utf-8", errors="replace")
                names.update(self.CMAKE_NAME.findall(text))
                names.update(self.EXECUTABLE.findall(text))
        # Generated names such as ludus_${name}_control_child match any expansion.
        return [re.compile(re.sub(r"\\\$\\\{\w+\\\}", r"\\w+", re.escape(name)) + r"\Z") for name in names]

    def workflow_targets(self, texts: dict[str, str]) -> set[tuple[str, str]]:
        return {(workflow, name) for workflow, text in texts.items()
                for targets in self.TARGET_LIST.findall(text) for name in self.TARGET_NAME.findall(targets)}

    def assert_targets_defined(self, texts: dict[str, str]):
        patterns = self.defined_target_patterns()
        missing = sorted((workflow, name) for workflow, name in self.workflow_targets(texts)
                         if any(pattern.match(name) for pattern in patterns) == False)
        self.assertEqual(missing, [], "workflows build targets this checkout does not define")

    def test_workflow_targets_exist_in_this_checkout(self):
        workflows = sorted((self.ROOT / ".github/workflows").glob("*.yml"))
        self.assert_targets_defined({path.name: path.read_text(encoding="utf-8") for path in workflows})

    def test_trusted_workflow_targets_exist_in_this_checkout(self):
        listing = subprocess.run(["git", "-C", str(self.ROOT), "ls-tree", "--name-only",
                                  self.TRUSTED_REFERENCE, ".github/workflows/"],
                                 capture_output=True, text=True, check=False)
        if listing.returncode != 0:
            self.skipTest(f"{self.TRUSTED_REFERENCE} is not available in this checkout")
        texts = {}
        for name in listing.stdout.split():
            shown = subprocess.run(["git", "-C", str(self.ROOT), "show", f"{self.TRUSTED_REFERENCE}:{name}"],
                                   capture_output=True, text=True, check=True)
            texts[name] = shown.stdout
        self.assert_targets_defined(texts)


PERMISSION_LEVELS = {"none": 0, "read": 1, "write": 2}


def read_permissions(text: str, indent: str) -> dict[str, str] | None:
    """Return the first "permissions:" mapping at indent, or None when the block is absent."""
    # The last entry may end the text when a job header is cut before its steps.
    match = re.search(rf"(?m)^{indent}permissions:[ \t]*(\S*)[ \t]*(?:\n|\Z)((?:{indent}  [a-z-]+: [a-z]+[ \t]*(?:\n|\Z))*)",
                      text)
    if match is None:
        return None
    if match.group(1):
        raise AssertionError(f"Shorthand permissions are not modelled: {match.group(1)}")
    return dict(re.findall(rf"(?m)^{indent}  ([a-z-]+): ([a-z]+)", match.group(2)))


def split_jobs(workflow: str) -> dict[str, str]:
    jobs = workflow.split("\njobs:\n", 1)[1]
    return dict(re.findall(r"(?ms)^  ([a-z][a-z0-9-]*):\n(.*?)(?=^  [a-z][a-z0-9-]*:\n|\Z)", jobs))


class NestedPermissionTests(unittest.TestCase):
    """GitHub rejects the whole batch at startup when a called job asks for more than its caller grants.

    Thanks to GitHub, "Reuse workflows", access and permissions: a called workflow's
    permissions can only be downgraded from the caller's, and the check applies to
    every nested job, even one whose condition skips it in a batch.
    https://docs.github.com/en/actions/how-tos/reuse-automations/reuse-workflows
    """

    ROOT = Path(__file__).resolve().parents[2] / ".github/workflows"

    def test_every_called_job_stays_within_its_batch_callers_permissions(self):
        batch = (self.ROOT / "batch-ci.yml").read_text()
        default = read_permissions(batch.split("\njobs:\n", 1)[0], "") or {}
        callers = 0
        for caller, body in split_jobs(batch).items():
            uses = re.search(r"(?m)^    uses: \./\.github/workflows/([a-z0-9-]+\.yml)$", body)
            if uses is None:
                continue
            callers += 1
            header = body.split("\n    steps:", 1)[0]
            granted = read_permissions(header, "    ")
            granted = default if granted is None else granted
            called = (self.ROOT / uses.group(1)).read_text()
            called_default = read_permissions(called.split("\njobs:\n", 1)[0], "")
            for job, job_body in split_jobs(called).items():
                requested = read_permissions(job_body.split("\n    steps:", 1)[0], "    ")
                requested = called_default if requested is None else requested
                for scope, level in (requested or {}).items():
                    with self.subTest(caller=caller, job=f"{uses.group(1)}:{job}", scope=scope):
                        self.assertLessEqual(PERMISSION_LEVELS[level],
                                             PERMISSION_LEVELS[granted.get(scope, "none")],
                                             f"{caller} must grant {scope}: {level}")
        self.assertGreaterEqual(callers, len(batch_ci.VALIDATION_JOBS))

    def test_permission_reader_matches_job_and_workflow_blocks(self):
        job = "    needs: x\n    permissions:\n      contents: read\n      actions: write\n    steps:\n"
        self.assertEqual(read_permissions(job, "    "), {"contents": "read", "actions": "write"})
        self.assertIsNone(read_permissions("    needs: x\n", "    "))
        self.assertEqual(read_permissions("on: push\npermissions:\n  contents: read\n", ""), {"contents": "read"})
        # A header cut before its steps keeps its last entry.
        self.assertEqual(read_permissions(job.split("\n    steps:", 1)[0], "    "),
                         {"contents": "read", "actions": "write"})
        with self.assertRaises(AssertionError):
            read_permissions("permissions: read-all\n", "")


UNACQUIRED = "The job was not acquired by Runner of type hosted even after multiple attempts"


def batch_job(job_id, name, conclusion="success", runner="GitHub Actions 1", status="completed", completed_at=None):
    job = {"id": job_id, "name": name, "status": status, "conclusion": conclusion, "runner_name": runner}
    if completed_at is not None:
        job["completed_at"] = completed_at
    return job


class RetryClient:
    """Serves a batch run whose attempts are scripted as job listings."""

    def __init__(self, attempts, annotations=None, newer_runs=None, refuse_together=False):
        self.refuse_together = refuse_together
        self.attempts = attempts
        self.attempt = 1
        self.annotations = annotations or {}
        self.newer_runs = newer_runs or []
        self.requests = []
        self.reruns = []

    def request(self, path, method="GET", data=None):
        self.requests.append((method, path))
        if method == "POST":
            if path == "actions/runs/42/rerun-failed-jobs":
                if self.refuse_together:
                    raise batch_ci.BatchError("GitHub POST failed with HTTP 403.")
                self.reruns.append("failed")
                self.attempt += 1
                return {}
            match = re.fullmatch(r"actions/jobs/(\d+)/rerun", path)
            assert match is not None, path
            self.reruns.append(int(match.group(1)))
            self.attempt += 1
            return {}
        if path == "actions/runs/42":
            return {"id": 42, "status": "completed", "run_attempt": self.attempt}
        if path.startswith("actions/runs/42/jobs"):
            jobs = self.attempts[min(self.attempt, len(self.attempts)) - 1]
            return {"total_count": len(jobs), "jobs": jobs}
        if path.startswith("actions/workflows/batch-ci.yml/runs"):
            return {"workflow_runs": [{"id": run["id"], "status": run["status"]} for run in self.newer_runs]}
        match = re.fullmatch(r"actions/runs/(\d+)/jobs.*", path)
        if match is not None:
            jobs = next(run["jobs"] for run in self.newer_runs if run["id"] == int(match.group(1)))
            return {"total_count": len(jobs), "jobs": jobs}
        match = re.fullmatch(r"check-runs/(\d+)/annotations\?per_page=50", path)
        if match is not None:
            return [{"message": message, "annotation_level": "failure"} for message in self.annotations.get(int(match.group(1)), [])]
        raise AssertionError(path)


class RunnerRetryTests(unittest.TestCase):
    def run_retry(self, client, **options):
        now = [START]
        sleeps = []

        def sleep(seconds):
            sleeps.append(seconds)
            now[0] += timedelta(seconds=seconds)

        result = batch_ci.retry_unacquired(client, 42, clock=lambda: now[0], sleep=sleep, **options)
        return result, sleeps

    def expired_attempt(self, job_id=7):
        return [batch_job(1, "Capture develop candidate"),
                batch_job(job_id, "native / macOS native backends and diagnostics", "cancelled", runner=""),
                batch_job(3, "native / macOS ASan and UBSan"),
                batch_job(4, "native / Ubuntu Clang", "failure"),
                batch_job(5, "Promote validated candidate", "skipped", runner="")]

    def passed_attempt(self):
        return [batch_job(1, "Capture develop candidate"),
                batch_job(8, "native / macOS native backends and diagnostics"),
                batch_job(3, "native / macOS ASan and UBSan"),
                batch_job(9, "native / Ubuntu Clang"),
                batch_job(10, "Promote validated candidate")]

    def test_unacquired_job_is_rerun_alone_after_the_delay(self):
        client = RetryClient([self.expired_attempt(), self.passed_attempt()], annotations={7: [UNACQUIRED]})
        (needs_attention, lines), sleeps = self.run_retry(client)
        self.assertFalse(needs_attention)
        self.assertEqual(client.reruns, [7])
        self.assertIn(batch_ci.RETRY_DELAY_SECONDS, sleeps)
        self.assertIn(f"Retry 1 of {batch_ci.MAX_ACQUISITION_RETRIES}: re-running native / macOS native backends and diagnostics", lines[0])
        self.assertEqual(lines[-1], "No job was cancelled for lack of a runner.")
        # The newer-batch check directly precedes the request, after the delay.
        rerun_index = client.requests.index(("POST", "actions/jobs/7/rerun"))
        self.assertTrue(client.requests[rerun_index - 2][1].startswith("actions/workflows/"))
        self.assertEqual(client.requests[rerun_index - 1], ("GET", "actions/runs/42"))

    def test_a_batch_that_starts_during_the_delay_supersedes_the_retry(self):
        newer = {"id": 50, "status": "in_progress", "jobs": [batch_job(52, "native / changes", status="queued")]}
        client = RetryClient([self.expired_attempt()], annotations={7: [UNACQUIRED]})
        now = [START]

        def sleep(seconds):
            now[0] += timedelta(seconds=seconds)
            client.newer_runs = [newer]

        _, lines = batch_ci.retry_unacquired(client, 42, clock=lambda: now[0], sleep=sleep)
        self.assertEqual(client.reruns, [])
        self.assertIn("newer batch", lines[-1])

    # Batch run 51246438429: two jobs found no runner. Re-running one per round let a
    # newer batch take the slot before the other ran, so nothing was promoted.
    ASAN = "native / macOS ASan and UBSan"
    WIKI = "wiki-macos / Documentation tools (macos-15)"

    def two_lost_jobs(self, first_id=7, wiki_at="2026-12-23T05:05:00Z", asan_at="2026-12-23T04:55:36Z"):
        return [batch_job(1, "Capture develop candidate"),
                batch_job(first_id, self.ASAN, "cancelled", runner="", completed_at=asan_at),
                batch_job(first_id + 1, self.WIKI, "cancelled", runner="", completed_at=wiki_at),
                batch_job(4, "native / Ubuntu Clang", "failure")]

    def test_recheck_attempt_after_the_retry_delay(self):
        client = RetryClient([self.expired_attempt(), self.passed_attempt()], annotations={7: [UNACQUIRED]})

        def supersede(_seconds):
            client.attempt = 2

        _, lines = batch_ci.retry_unacquired(client, 42, clock=lambda: START, sleep=supersede)
        self.assertIn("superseded", lines[-1])
        self.assertEqual(client.reruns, [])

    def test_every_unacquired_job_is_rerun_in_one_round(self):
        passed = [batch_job(20, self.ASAN), batch_job(21, self.WIKI), batch_job(22, "native / Ubuntu Clang")]
        client = RetryClient([self.two_lost_jobs(), passed], annotations={7: [UNACQUIRED], 8: [UNACQUIRED]})
        (needs_attention, lines), _ = self.run_retry(client)
        self.assertEqual((needs_attention, client.reruns), (False, ["failed"]))
        self.assertIn(self.ASAN, lines[0])
        self.assertIn(self.WIKI, lines[0])
        self.assertEqual(len(lines), 2)

    def test_jobs_lost_again_after_a_joint_rerun_stay_bounded(self):
        attempts = [self.two_lost_jobs(7), self.two_lost_jobs(17, "2026-12-23T07:00:00Z", "2026-12-23T07:01:00Z"),
                    self.two_lost_jobs(27, "2026-12-23T08:00:00Z", "2026-12-23T08:01:00Z")]
        client = RetryClient(attempts, annotations={job: [UNACQUIRED] for job in (7, 8, 17, 18, 27, 28)})
        (needs_attention, lines), _ = self.run_retry(client, retries=2)
        self.assertEqual((needs_attention, client.reruns), (True, ["failed", "failed"]))
        self.assertIn("after 2 retries", lines[-1])

    def test_a_joint_rerun_that_skips_cancelled_jobs_falls_back_to_one_at_a_time(self):
        # The new attempt only copied both jobs: same names and completion times.
        asan_done = [batch_job(30, self.ASAN), self.two_lost_jobs(37)[2], batch_job(31, "native / Ubuntu Clang")]
        passed = [batch_job(40, self.ASAN), batch_job(41, self.WIKI)]
        client = RetryClient([self.two_lost_jobs(7), self.two_lost_jobs(17), asan_done, passed],
                             annotations={7: [UNACQUIRED], 8: [UNACQUIRED]})
        (needs_attention, lines), _ = self.run_retry(client, retries=2)
        # The ineffective attempt costs no round: both jobs still get their own.
        self.assertEqual((needs_attention, client.reruns), (False, ["failed", 17, 38]))
        self.assertIn("re-ran none of those jobs", lines[1])
        self.assertIn("Retry 2 of 2", lines[3])

    def test_a_refused_joint_rerun_reruns_one_job(self):
        passed = [batch_job(20, self.ASAN), batch_job(21, self.WIKI)]
        client = RetryClient([self.two_lost_jobs(), passed], annotations={7: [UNACQUIRED], 8: [UNACQUIRED]},
                             refuse_together=True)
        with mock.patch("sys.stderr"):
            (_, lines), _ = self.run_retry(client)
        self.assertEqual(client.reruns, [7])
        self.assertNotIn(self.WIKI, lines[0])

    def test_retries_are_bounded_and_end_as_a_capacity_failure(self):
        identifiers = list(range(10, 11 + batch_ci.MAX_ACQUISITION_RETRIES))
        client = RetryClient([self.expired_attempt(identifier) for identifier in identifiers],
                             annotations={identifier: [UNACQUIRED] for identifier in identifiers})
        (needs_attention, lines), _ = self.run_retry(client)
        self.assertTrue(needs_attention)
        self.assertEqual(client.reruns, identifiers[:-1])
        self.assertIn("runner capacity, not a code failure", lines[-1])

    def test_no_round_starts_after_the_time_limit(self):
        # Two rounds fit; the third delay ends at the limit, although rounds are left.
        client = RetryClient([self.expired_attempt(identifier) for identifier in (7, 11, 12)],
                             annotations={identifier: [UNACQUIRED] for identifier in (7, 11, 12)})
        (needs_attention, lines), _ = self.run_retry(client, limit_seconds=3 * batch_ci.RETRY_DELAY_SECONDS)
        self.assertEqual((needs_attention, client.reruns), (True, [7, 11]))
        self.assertIn("time limit", lines[-1])
        self.assertIn("runner capacity, not a code failure", lines[-1])

    def test_only_annotated_cancellations_without_a_runner_are_retried(self):
        # A person, the stop job or a newer run cancels without GitHub's annotation.
        manual = RetryClient([self.expired_attempt()], annotations={7: ["The operation was canceled."]})
        (needs_attention, lines), _ = self.run_retry(manual)
        self.assertEqual((needs_attention, manual.reruns), (False, []))
        self.assertEqual(lines, ["No job was cancelled for lack of a runner."])
        started = self.expired_attempt()
        started[1]["runner_name"] = "GitHub Actions 3"
        client = RetryClient([started], annotations={7: [UNACQUIRED]})
        self.assertEqual(self.run_retry(client)[0], (False, ["No job was cancelled for lack of a runner."]))
        self.assertFalse(any(path.startswith("check-runs/") for _, path in client.requests))

    def test_real_failures_and_stopped_batches_are_not_retried(self):
        failed = [*self.expired_attempt(), batch_job(13, "native / Build-time budget", "failure")]
        client = RetryClient([failed], annotations={7: [UNACQUIRED]})
        (needs_attention, lines), _ = self.run_retry(client)
        self.assertEqual((needs_attention, client.reruns), (False, []))
        self.assertIn("native / Build-time budget", lines[-1])
        for conclusion in ("timed_out", "startup_failure"):
            other = [*self.expired_attempt(), batch_job(13, "windows / MSBuild", conclusion)]
            self.assertEqual(RetryClient([other], annotations={7: [UNACQUIRED]}).reruns, [])
            self.assertFalse(self.run_retry(RetryClient([other], annotations={7: [UNACQUIRED]}))[0][0])
        watcher = batch_job(14, batch_ci.WATCH_JOB, "cancelled")
        watcher["steps"] = [{"name": batch_ci.STOP_JOB, "conclusion": "cancelled", "started_at": "t1"}]
        # Runs from before 2026-12-28 stopped in a job of their own.
        for stop in (watcher, batch_job(14, batch_ci.STOP_JOB)):
            with self.subTest(stop=stop["name"]):
                client = RetryClient([[*self.expired_attempt(), stop]], annotations={7: [UNACQUIRED]})
                (_, lines), _ = self.run_retry(client)
                self.assertEqual(client.reruns, [])
                self.assertIn("stopped", lines[-1])

    def test_only_a_watcher_that_reached_its_stop_step_stopped_the_batch(self):
        def is_stopped(name, *steps, conclusion="success"):
            job = dict(batch_job(14, name, conclusion), steps=[
                {"name": step, "conclusion": result, "started_at": "t1"} for step, result in steps])
            return batch_ci.classify_evidence([job]).stop_job_active
        watch, stop = batch_ci.WATCH_JOB, batch_ci.STOP_JOB
        self.assertTrue(is_stopped(watch, ("Watch", "success"), (stop, "cancelled"), conclusion="cancelled"))
        self.assertTrue(is_stopped(watch, ("Watch", "success"), (stop, "failure"), conclusion="failure"))
        # GitHub lists no unreached step when a person cancels the run, as in batch 51966794727.
        self.assertFalse(is_stopped(watch, ("Watch", "cancelled"), conclusion="cancelled"))
        self.assertFalse(is_stopped(watch, ("Watch", "success"), (stop, "skipped")))
        self.assertFalse(is_stopped(watch, ("Watch", "success"), (stop, None), conclusion=None))
        self.assertFalse(is_stopped("native / Development and SDK", (stop, "success")))

    def test_newer_batch_with_suites_supersedes_the_retry(self):
        newer = {"id": 50, "status": "in_progress",
                 "jobs": [batch_job(51, "Capture develop candidate"), batch_job(52, "native / changes", status="queued")]}
        client = RetryClient([self.expired_attempt()], annotations={7: [UNACQUIRED]}, newer_runs=[newer])
        (needs_attention, lines), _ = self.run_retry(client)
        self.assertEqual((needs_attention, client.reruns), (False, []))
        self.assertIn("newer batch", lines[-1])

    def test_newer_tick_that_captured_nothing_does_not_block_the_retry(self):
        older = {"id": 30, "status": "completed", "jobs": [batch_job(31, "native / changes")]}
        idle = {"id": 60, "status": "completed",
                "jobs": [batch_job(61, "Capture develop candidate"), batch_job(62, "Mark run as not validated")]}
        client = RetryClient([self.expired_attempt(), self.passed_attempt()], annotations={7: [UNACQUIRED]},
                             newer_runs=[idle, older])
        (needs_attention, _), _ = self.run_retry(client)
        self.assertEqual((needs_attention, client.reruns), (False, [7]))

    def test_a_capturing_tick_is_awaited_and_time_is_bounded(self):
        capturing = {"id": 60, "status": "in_progress",
                     "jobs": [batch_job(61, "Capture develop candidate", status="in_progress")]}
        client = RetryClient([self.expired_attempt()], annotations={7: [UNACQUIRED]}, newer_runs=[capturing])
        (needs_attention, lines), sleeps = self.run_retry(client, limit_seconds=10 * batch_ci.WATCH_INTERVAL_SECONDS)
        self.assertTrue(needs_attention)
        self.assertEqual(client.reruns, [])
        self.assertIn("did not finish capturing", lines[-1])
        self.assertLessEqual(sum(sleeps), 10 * batch_ci.WATCH_INTERVAL_SECONDS)

    def test_retry_waits_for_the_rerun_attempt_to_complete(self):
        client = RetryClient([self.expired_attempt(), self.passed_attempt()], annotations={7: [UNACQUIRED]})
        original = client.request
        polls = {"count": 0}

        def request(path, method="GET", data=None):
            if path == "actions/runs/42" and client.attempt == 2 and polls["count"] < 3:
                polls["count"] += 1
                client.requests.append((method, path))
                return {"id": 42, "status": "in_progress", "run_attempt": 2}
            return original(path, method, data)

        client.request = request
        (needs_attention, _), sleeps = self.run_retry(client)
        self.assertFalse(needs_attention)
        self.assertEqual(polls["count"], 3)
        self.assertEqual(sleeps.count(batch_ci.WATCH_INTERVAL_SECONDS), 3)

    def test_a_carried_unacquired_job_is_retried_in_a_later_round(self):
        # Batch run 45203619841: two jobs found no runner. The first round re-ran one
        # (as it still does if GitHub refuses the joint request); the re-run attempt
        # copied the other under a new id without its annotations.
        oracle = "native / macOS GPU reference oracle"
        butler = "sdk / Pinned butler installation (macos-15)"
        cancelled_at = "2026-11-23T15:50:26Z"
        first = [batch_job(1, "Capture develop candidate"),
                 batch_job(7, oracle, "cancelled", runner="", completed_at="2026-11-23T15:40:00Z"),
                 batch_job(20, butler, "cancelled", runner="", completed_at=cancelled_at),
                 batch_job(4, "native / Ubuntu Clang", "failure")]
        second = [batch_job(1, "Capture develop candidate"),
                  batch_job(8, oracle),
                  batch_job(21, butler, "cancelled", runner=None, completed_at=cancelled_at),
                  batch_job(9, "native / Ubuntu Clang")]
        third = [batch_job(1, "Capture develop candidate"), batch_job(8, oracle),
                 batch_job(22, butler), batch_job(9, "native / Ubuntu Clang")]
        client = RetryClient([first, second, third], annotations={7: [UNACQUIRED], 20: [UNACQUIRED]},
                             refuse_together=True)
        (needs_attention, lines), _ = self.run_retry(client)
        self.assertFalse(needs_attention)
        self.assertEqual(client.reruns, [7, 21])
        self.assertIn(f"Retry 2 of {batch_ci.MAX_ACQUISITION_RETRIES}: re-running {butler}", lines[1])
        self.assertEqual(lines[-1], "No job was cancelled for lack of a runner.")

        # A copy matches only the same name and completion time of an unacquired job.
        moved = [dict(job) for job in second]
        moved[2]["completed_at"] = "2026-11-23T16:00:00Z"
        client = RetryClient([first, moved], annotations={7: [UNACQUIRED], 20: [UNACQUIRED]},
                             refuse_together=True)
        (needs_attention, lines), _ = self.run_retry(client)
        self.assertEqual((needs_attention, client.reruns), (False, [7]))
        self.assertEqual(lines[-1], "No job was cancelled for lack of a runner.")

    def test_summary_marks_attention(self):
        self.assertIn("needs attention", batch_ci.describe_retry(True, ["x"]))
        self.assertEqual(batch_ci.describe_retry(False, ["x"]), "### Runner retry\n\n- x\n")


class AwaitedRetryTests(unittest.TestCase):
    """A scheduled tick leaves the promotion slot to a retry that is about to run."""

    LOST = "native / macOS ASan and UBSan"

    def awaited(self, *, age=60, conclusion="cancelled", attempt=1, annotations=None, attempts=None, extra=()):
        completed = (START - timedelta(seconds=age)).isoformat()
        attempts = attempts or [[batch_job(7, self.LOST, "cancelled", runner="", completed_at="t1")]]
        idle = [batch_job(51, "Capture develop candidate"), batch_job(52, "native", "skipped", runner="")]
        annotations = {7: [UNACQUIRED]} if annotations is None else annotations
        runs = [{"id": 90, "status": "in_progress"}, {"id": 50, "status": "completed", "conclusion": "cancelled"},
                {"id": 42, "status": "completed", "conclusion": conclusion, "run_attempt": attempt,
                 "updated_at": completed}]

        def request(path, method="GET", data=None):
            self.assertEqual(method, "GET")
            if path.startswith("actions/workflows/batch-ci.yml/runs"):
                return {"workflow_runs": runs}
            match = re.fullmatch(r"actions/runs/(\d+)(?:/attempts/(\d+))?/jobs.*", path)
            if match is not None:
                jobs = idle if match.group(1) == "50" else [*attempts[int(match.group(2) or attempt) - 1], *extra]
                return {"total_count": len(jobs), "jobs": jobs}
            match = re.fullmatch(r"check-runs/(\d+)/annotations.*", path)
            self.assertIsNotNone(match, path)
            return [{"message": message, "annotation_level": "failure"} for message in annotations.get(int(match.group(1)), [])]

        return batch_ci.run_awaiting_retry(mock.Mock(request=request), 90, now=START)

    def test_recent_capacity_loss_is_awaited_past_idle_ticks(self):
        self.assertEqual(self.awaited(), 42)
        self.assertGreater(batch_ci.RETRY_DEFERRAL_SECONDS, batch_ci.RETRY_DELAY_SECONDS)

    def test_nothing_else_defers_the_schedule(self):
        self.assertIsNone(self.awaited(age=batch_ci.RETRY_DEFERRAL_SECONDS))
        self.assertIsNone(self.awaited(conclusion="success"))
        self.assertIsNone(self.awaited(annotations={7: ["The operation was canceled."]}))
        self.assertIsNone(self.awaited(extra=[batch_job(9, "windows / MSBuild", "failure")]))
        self.assertIsNone(self.awaited(extra=[batch_job(9, batch_ci.STOP_JOB)]))

    def test_later_attempts_recognize_copies_until_retries_run_out(self):
        first = [batch_job(7, self.LOST, "cancelled", runner="", completed_at="t1")]
        copied = [batch_job(17, self.LOST, "cancelled", runner="", completed_at="t1")]
        self.assertEqual(self.awaited(attempt=2, attempts=[first, copied]), 42)
        last = batch_ci.MAX_ACQUISITION_RETRIES + 1
        self.assertEqual(self.awaited(attempt=last - 1, attempts=[first, *[copied] * (last - 2)]), 42)
        self.assertIsNone(self.awaited(attempt=last, attempts=[first, *[copied] * (last - 1)]))

    def test_every_retry_can_trace_a_copy_to_the_first_attempt(self):
        self.assertGreaterEqual(batch_ci.MAX_PRIOR_ATTEMPTS, batch_ci.MAX_ACQUISITION_RETRIES)

    def test_a_tick_does_not_wait_for_a_retry_past_its_time_limit(self):
        # The retry job has given up by then, so a tick that waited would lose its batch.
        for age, expected in ((batch_ci.RETRY_LIMIT_SECONDS - 1, 42), (batch_ci.RETRY_LIMIT_SECONDS, None)):
            first_completed = (START - timedelta(seconds=age)).isoformat()
            first = [batch_job(7, self.LOST, "cancelled", runner="", completed_at=first_completed)]
            copied = [batch_job(17, self.LOST, "cancelled", runner="", completed_at=first_completed)]
            with self.subTest(age=age):
                self.assertEqual(self.awaited(attempt=2, attempts=[first, copied]), expected)

    def test_only_scheduled_ticks_ask_and_an_unanswered_check_does_not_block_capture(self):
        environment = {"GITHUB_EVENT_NAME": "workflow_dispatch", "GITHUB_REPOSITORY": "example/engine",
                       "ACTIONS_TOKEN": "test-token", "GITHUB_RUN_ID": "90"}
        with mock.patch("batch_ci.run_awaiting_retry", return_value=42) as check, mock.patch("sys.stderr"):
            with mock.patch.dict("os.environ", environment):
                self.assertIsNone(batch_ci.scheduled_retry_check())
                check.assert_not_called()
                os.environ["GITHUB_EVENT_NAME"] = "schedule"
                self.assertEqual(batch_ci.scheduled_retry_check(), 42)
                check.side_effect = batch_ci.BatchError("HTTP 403")
                self.assertIsNone(batch_ci.scheduled_retry_check())
                del os.environ["ACTIONS_TOKEN"]
                self.assertIsNone(batch_ci.scheduled_retry_check())

    def test_capture_job_can_read_runs_and_annotations(self):
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/batch-ci.yml").read_text()
        job = split_jobs(workflow)["snapshot"]
        self.assertEqual(read_permissions(job, "    "), {"contents": "read", "actions": "read", "checks": "read"})
        self.assertIn("          ACTIONS_TOKEN: ${{ github.token }}\n", job)


class HeldBatchTests(unittest.TestCase):
    """The retry replaces a scheduled tick that held back for it with one batch."""

    LOST = "native / macOS ASan and UBSan"
    HELD = ("Batch run 42 lost jobs for lack of a runner and is about to retry them; "
            "the retry starts the next batch when it ends.")

    def client(self, *ticks, notices=None, run_status="completed", refuse=False):
        """Serve batch run 42 and newer runs given as (id, status, jobs)."""
        requests = []
        notices = {61: [self.HELD]} if notices is None else notices
        jobs = {42: [batch_job(8, self.LOST)], **{run_id: listed for run_id, _, listed in ticks}}

        def request(path, method="GET", data=None):
            requests.append((method, path, data))
            if method == "POST":
                if refuse:
                    raise batch_ci.BatchError("GitHub POST failed with HTTP 403.")
                return None
            if path.startswith("actions/workflows/batch-ci.yml/runs"):
                return {"workflow_runs": [*({"id": run_id, "status": status} for run_id, status, _ in ticks),
                                          {"id": 42, "status": run_status}]}
            if path == "actions/runs/42":
                return {"id": 42, "status": run_status, "run_attempt": 2}
            match = re.fullmatch(r"actions/runs/(\d+)/jobs.*", path)
            if match is not None:
                listed = jobs[int(match.group(1))]
                return {"total_count": len(listed), "jobs": listed}
            match = re.fullmatch(r"check-runs/(\d+)/annotations.*", path)
            self.assertIsNotNone(match, path)
            return [{"message": message, "annotation_level": "failure"} for message in notices.get(int(match.group(1)), [])]

        return mock.Mock(request=request, requests=requests)

    def tick(self, run_id=60, status="completed", capture="completed"):
        return run_id, status, [batch_job(run_id + 1, batch_ci.CAPTURE_JOB, status=capture)]

    def start(self, client, **options):
        now = [START]

        def sleep(seconds):
            now[0] += timedelta(seconds=seconds)

        return batch_ci.start_held_batch(client, 42, clock=lambda: now[0], sleep=sleep, **options)

    def dispatches(self, client):
        return [(path, data) for method, path, data in client.requests if method == "POST"]

    ONE_BATCH = [("actions/workflows/batch-ci.yml/dispatches", {"ref": "main"})]

    def test_a_held_tick_is_replaced_by_one_batch(self):
        # Several held ticks, or one still cancelling itself, still start one batch.
        for ticks in ([self.tick()], [self.tick(status="in_progress")], [self.tick(70), self.tick()]):
            with self.subTest(ticks=len(ticks)):
                client = self.client(*ticks, notices={61: [self.HELD], 71: [self.HELD]})
                needs_attention, lines = self.start(client)
                self.assertFalse(needs_attention)
                self.assertEqual(self.dispatches(client), self.ONE_BATCH)
                self.assertIn("started the next batch", lines[-1])

    def test_nothing_starts_without_a_tick_that_held_back_for_this_run(self):
        # Other idle ticks (no changes, already attempted, main advanced) stay idle.
        other = self.HELD.replace("run 42", "run 142")
        for ticks, notices in (([], {}), ([self.tick()], {}), ([self.tick()], {61: [other]}),
                               ([self.tick()], {61: ["main advanced before this scheduler started"]}),
                               ([self.tick(30)], {31: [self.HELD]})):
            with self.subTest(ticks=ticks, notices=notices):
                client = self.client(*ticks, notices=notices)
                self.assertEqual(self.start(client), (False, []))
                self.assertEqual(self.dispatches(client), [])

    def test_a_newer_batch_or_waiting_tick_replaces_the_dispatch(self):
        started = (70, "in_progress", [batch_job(71, batch_ci.CAPTURE_JOB), batch_job(72, "native / changes")])
        client = self.client(started, self.tick())
        self.assertEqual(self.start(client), (False, []))
        self.assertEqual(self.dispatches(client), [])
        client = self.client((70, "queued", []), self.tick())
        needs_attention, lines = self.start(client)
        self.assertFalse(needs_attention)
        self.assertIn("still waiting to capture", lines[-1])
        self.assertEqual(self.dispatches(client), [])

    def test_a_batch_that_cannot_start_asks_for_a_person(self):
        client = self.client(self.tick(), run_status="in_progress")
        needs_attention, lines = self.start(client)
        self.assertTrue(needs_attention)
        self.assertIn("still running", lines[-1])
        self.assertEqual(self.dispatches(client), [])
        client = self.client(self.tick(), refuse=True)
        needs_attention, lines = self.start(client)
        self.assertTrue(needs_attention)
        self.assertIn("HTTP 403", lines[-1])
        # A dispatch is never repeated: an unanswered one may still have started a batch.
        self.assertEqual(self.dispatches(client), self.ONE_BATCH)

    def test_the_held_batch_starts_whatever_the_retry_reports(self):
        client = self.client(self.tick())
        outcomes = (((False, ["passed"]), False), ((True, ["no runner"]), True),
                    (batch_ci.BatchError("HTTP 502"), True))
        for outcome, expected in outcomes:
            client.requests.clear()
            with (self.subTest(outcome=outcome),
                  mock.patch("batch_ci.retry_unacquired", side_effect=[outcome]),
                  mock.patch("batch_ci.time.sleep")):
                needs_attention, lines = batch_ci.retry_and_start_held_batch(client, 42)
                self.assertEqual((needs_attention, len(lines)), (expected, 2))
                self.assertEqual(self.dispatches(client), self.ONE_BATCH)

    def test_a_batch_started_during_the_held_tick_scan_prevents_a_duplicate(self):
        base = self.client(self.tick(), notices={61: [self.HELD]})
        state = {"checked_status": False}

        def request(path, method="GET", data=None):
            if path == "actions/runs/42":
                state["checked_status"] = True
            if path.startswith("actions/workflows/batch-ci.yml/runs?branch=main&per_page=") and state["checked_status"]:
                return {"workflow_runs": [
                    {"id": 75, "status": "in_progress"},
                    {"id": 60, "status": "completed"},
                ]}
            if path.startswith("actions/runs/75/jobs?"):
                return {"total_count": 2, "jobs": [
                    batch_job(76, batch_ci.CAPTURE_JOB), batch_job(77, "native / changes"),
                ]}
            return base.request(path, method, data)

        client = mock.Mock(request=request, requests=base.requests)
        needs_attention, lines = self.start(client)
        self.assertFalse(needs_attention)
        self.assertIn("already validates a later develop commit", lines[-1])
        self.assertEqual(self.dispatches(client), [])

    def test_dispatched_held_batch_waits_for_listing_and_survives_post_dispatch_read_error(self):
        base = self.client(self.tick(), notices={61: [self.HELD]})
        polls = {"after_post": 0}

        def request(path, method="GET", data=None):
            if method == "POST":
                base.requests.append((method, path, data))
                polls["after_post"] = 1
                return None
            if path.startswith("actions/workflows/batch-ci.yml/runs?branch=main&per_page=") and polls["after_post"]:
                polls["after_post"] += 1
                if polls["after_post"] >= 3:
                    return {"workflow_runs": [{"id": 80, "status": "queued"}, {"id": 60, "status": "completed"}]}
            return base.request(path, method, data)

        client = mock.Mock(request=request, requests=base.requests)
        needs_attention, lines = self.start(client)
        self.assertFalse(needs_attention)
        self.assertIn("started the next batch in its place (run 80).", lines[-1])
        self.assertEqual(self.dispatches(client), self.ONE_BATCH)

        # A read failure while confirming the listing must not report a failed dispatch.
        base_err = self.client(self.tick(), notices={61: [self.HELD]})
        posted = {"done": False}

        def request_err(path, method="GET", data=None):
            if method == "POST":
                base_err.requests.append((method, path, data))
                posted["done"] = True
                return None
            if path.startswith("actions/workflows/batch-ci.yml/runs?branch=main&per_page=") and posted["done"]:
                raise batch_ci.BatchError("HTTP 502")
            return base_err.request(path, method, data)

        err_client = mock.Mock(request=request_err, requests=base_err.requests)
        with mock.patch("sys.stderr"):
            needs_attention, lines = self.start(err_client)
        self.assertFalse(needs_attention)
        self.assertIn("has not listed its run yet", lines[-1])
        self.assertEqual(self.dispatches(err_client), self.ONE_BATCH)

    def test_waiting_fits_the_retry_job_limit(self):
        appearance_seconds = batch_ci.APPEARANCE_INTERVAL_SECONDS * batch_ci.MAX_APPEARANCE_POLLS
        self.assertLess(batch_ci.RETRY_LIMIT_SECONDS + batch_ci.HELD_BATCH_LIMIT_SECONDS + appearance_seconds,
                        360 * 60)


class FollowUpTests(unittest.TestCase):
    """A batch that GITHUB_TOKEN started raises no completion event, so it starts its own follow-ups."""

    WORKFLOWS = Path(__file__).resolve().parents[2] / ".github/workflows"

    def dispatched(self, client):
        return {call.args[0].split("/")[2]: call.args[2] for call in client.request.call_args_list}

    def test_first_attempt_starts_every_follow_up_on_main(self):
        client = mock.Mock()
        started, failures = batch_ci.start_follow_ups(client, 51655871011, 1)
        self.assertEqual((started, failures), (list(batch_ci.FOLLOW_UP_WORKFLOWS), []))
        both = {"ref": "main", "inputs": {"run_id": "51655871011", "run_attempt": "1"}}
        self.assertEqual(self.dispatched(client), {
            "batch-outcome.yml": both, "develop-health.yml": both, "batch-start.yml": both,
            "batch-runner-retry.yml": {"ref": "main", "inputs": {"run_id": "51655871011"}}})
        self.assertTrue(all(call.args[1] == "POST" for call in client.request.call_args_list))

    def test_later_attempts_leave_the_retry_to_its_own_loop(self):
        client = mock.Mock()
        batch_ci.start_follow_ups(client, 7, 2)
        self.assertEqual(set(self.dispatched(client)), set(batch_ci.FOLLOW_UP_WORKFLOWS) - {batch_ci.RETRY_WORKFLOW})

    def test_one_refused_request_does_not_stop_the_others(self):
        client = mock.Mock()
        client.request.side_effect = [batch_ci.BatchError("HTTP 502"), None, None, None]
        started, failures = batch_ci.start_follow_ups(client, 7, 1)
        self.assertEqual((len(started), failures), (3, ["batch-outcome.yml: HTTP 502"]))

    def await_attempt(self, answers, attempt=1):
        client, clock = mock.Mock(), [START]
        client.request.side_effect = [{"run_attempt": number, "status": status} for number, status in answers]

        def sleep(seconds):
            clock[0] += timedelta(seconds=seconds)
        batch_ci.await_attempt(client, 7, attempt, clock=lambda: clock[0], sleep=sleep)
        return client.request.call_count

    def test_follow_up_waits_for_its_attempt_to_complete(self):
        self.assertEqual(self.await_attempt([(1, "in_progress"), (1, "completed"), (1, "completed")]), 2)
        self.assertEqual(self.await_attempt([(1, "completed"), (2, "completed")], attempt=2), 2)
        # A newer attempt means the awaited one has completed.
        self.assertEqual(self.await_attempt([(2, "in_progress")]), 1)

    def test_waiting_is_bounded_and_fits_the_job_limits(self):
        with self.assertRaisesRegex(batch_ci.BatchError, "did not complete"):
            self.await_attempt([(1, "in_progress")] * 1000)
        for name in set(batch_ci.FOLLOW_UP_WORKFLOWS) - {batch_ci.RETRY_WORKFLOW}:
            limit = int(re.search(r"timeout-minutes: (\d+)", (self.WORKFLOWS / name).read_text()).group(1))
            with self.subTest(workflow=name):
                self.assertLessEqual(batch_ci.FOLLOW_UP_WAIT_SECONDS + 5 * 60, limit * 60)

    def test_a_failed_dispatch_does_not_reject_the_candidate(self):
        jobs = [{"id": 1, "name": batch_ci.FOLLOW_UP_JOB, "conclusion": "failure"}]
        self.assertEqual(batch_ci.retry_candidates(mock.Mock(), jobs),
                         ([], "No job was cancelled for lack of a runner."))
        self.assertFalse(batch_ci.is_suite_job(batch_ci.FOLLOW_UP_JOB))

    def test_commands_run_only_from_main(self):
        environment = {"GITHUB_REPOSITORY": "example/engine", "GH_TOKEN": "token", "GITHUB_RUN_ID": "7",
                       "GITHUB_RUN_ATTEMPT": "1", "BATCH_RUN_ID": "7", "BATCH_RUN_ATTEMPT": "1"}
        cases = (("start-follow-ups", "main", [], 0), ("start-follow-ups", "main", ["x: HTTP 502"], 1),
                 ("start-follow-ups", "develop", [], 1), ("await-attempt", "main", [], 0),
                 ("await-attempt", "develop", [], 1))
        for command, branch, failures, expected in cases:
            with self.subTest(command=command, branch=branch, failures=failures), \
                    mock.patch.dict(os.environ, {**environment, "GITHUB_REF": f"refs/heads/{branch}"}, clear=True), \
                    mock.patch.object(sys, "argv", ["batch_ci.py", command]), \
                    mock.patch.object(batch_ci, "start_follow_ups", return_value=([], failures)), \
                    mock.patch.object(batch_ci, "await_attempt"), \
                    mock.patch("sys.stdout"), mock.patch("sys.stderr"):
                self.assertEqual(batch_ci.main(), expected)

    def test_every_workflow_that_follows_a_batch_accepts_its_dispatch(self):
        name = re.search(r"(?m)^name: (.*)$", (self.WORKFLOWS / batch_ci.BATCH_WORKFLOW).read_text()).group(1)
        followers = {path.name for path in self.WORKFLOWS.glob("*.yml")
                     if f"    workflows: [{name}]\n" in path.read_text()}
        self.assertEqual(followers, set(batch_ci.FOLLOW_UP_WORKFLOWS))
        for workflow, names in batch_ci.FOLLOW_UP_WORKFLOWS.items():
            text = (self.WORKFLOWS / workflow).read_text()
            triggers = text.split("\npermissions:\n", 1)[0]
            with self.subTest(workflow=workflow):
                # GitHub refuses a dispatch that names an input the workflow does not declare.
                dispatch = triggers.split("\n  workflow_dispatch:\n", 1)[1]
                if workflow == "develop-health.yml":
                    names = ("running", *names)
                    self.assertIn("&& !inputs.running", text)
                self.assertEqual(tuple(re.findall(r"(?m)^      (\w+):$", dispatch)), names)
                self.assertIn("github.event.workflow_run.id || inputs.run_id }}", text)
                self.assertEqual("batch_ci.py await-attempt" in text, workflow != batch_ci.RETRY_WORKFLOW)

    def test_only_batches_the_token_started_dispatch_follow_ups_last(self):
        workflow = (self.WORKFLOWS / batch_ci.BATCH_WORKFLOW).read_text()
        jobs = split_jobs(workflow)
        job = jobs["follow-ups"]
        self.assertIn(f"    name: {batch_ci.FOLLOW_UP_JOB}\n", job)
        self.assertIn("    if: always() && github.ref == 'refs/heads/main' && "
                      "github.actor == 'github-actions[bot]'\n", job)
        self.assertIn("    continue-on-error: true\n", job)
        self.assertEqual(read_permissions(job, "    "), {"contents": "read", "actions": "write"})
        self.assertIn("run: python3 scripts/python/batch_ci.py start-follow-ups", job)
        self.assertNotIn("batch_sha", job)
        # Each job is one it needs, or one that a needed job already waits for.
        needs = {name: re.findall(r"[\w-]+", match.group(1)) if (match := re.search(r"(?m)^    needs: (.*)$", text))
                 else [] for name, text in jobs.items()}
        reached, pending = set(), ["follow-ups"]
        while pending:
            for name in needs[pending.pop()]:
                if name not in reached:
                    reached.add(name)
                    pending.append(name)
        self.assertEqual(reached, set(jobs) - {"follow-ups"})


class RunnerRetryWorkflowTests(unittest.TestCase):
    ROOT = Path(__file__).resolve().parents[2]

    def test_retry_runs_trusted_code_once_per_failed_batch_run(self):
        workflow = (self.ROOT / ".github/workflows/batch-runner-retry.yml").read_text()
        coordinator = (self.ROOT / ".github/workflows/batch-ci.yml").read_text()
        name = re.search(r"(?m)^name: (.*)$", coordinator).group(1)
        self.assertIn(f"    workflows: [{name}]\n    types: [completed]\n    branches: [main]\n", workflow)
        self.assertIn("      github.event_name == 'workflow_dispatch' ||\n"
                      "      (github.event.workflow_run.run_attempt == 1 && "
                      "github.event.workflow_run.conclusion != 'success')\n", workflow)
        self.assertIn("BATCH_RUN_ID: ${{ github.event.workflow_run.id || inputs.run_id }}\n", workflow)
        self.assertIn("    timeout-minutes: 360\n", workflow)
        self.assertLess(batch_ci.RETRY_LIMIT_SECONDS, 360 * 60)
        self.assertEqual(read_permissions(workflow, ""), {"contents": "read"})
        job = split_jobs(workflow)["retry"]
        self.assertEqual(read_permissions(job, "    "), {"contents": "read", "actions": "write", "checks": "read"})
        self.assertIn("persist-credentials: false", job)
        self.assertIn("run: python3 scripts/python/batch_ci.py retry-runners", job)
        # No candidate code: the job never checks out the batch SHA or receives secrets.
        self.assertNotIn("batch_sha", job)
        self.assertNotIn("secrets.", job)
        self.assertIn("cancel-in-progress: false", workflow)
        self.assertEqual(batch_ci.BATCH_WORKFLOW, "batch-ci.yml")
        self.assertIn(f"    name: {batch_ci.CAPTURE_JOB}\n", coordinator)
        self.assertIn(f"    name: {batch_ci.WATCH_JOB}\n", coordinator)
        self.assertIn(f"      - name: {batch_ci.STOP_JOB}\n", coordinator)

    def test_aggregate_gates_name_the_native_gate(self):
        workflow = (self.ROOT / ".github/workflows/ci.yml").read_text()
        linux = split_jobs(workflow)["linux"]
        self.assertIn("|| 'Ubuntu Clang' }}", linux)
        self.assertIn("always()", linux)
        self.assertEqual(batch_ci.AGGREGATE_JOBS, frozenset({"native / Ubuntu Clang"}))


class CandidateSurvivalReplayTests(unittest.TestCase):
    """Replay capture A, develop advance to B, promotion/failure of A, and handoff to B on local refs."""

    def setUp(self):
        import batch_start
        self.batch_start = batch_start
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.checkout = self.root / "checkout"
        self.checkout.mkdir()
        self.remote = str(self.root / "remote.git")
        self.run_git(self.root, "init", "--bare", self.remote)
        self.run_git(self.checkout, "init", "-b", "main")
        self.run_git(self.checkout, "config", "user.name", "Batch CI replay")
        self.run_git(self.checkout, "config", "user.email", "batch@example.invalid")
        self.base = self.commit("base")
        self.run_git(self.checkout, "push", self.remote, "HEAD:refs/heads/main")
        self.candidate_a = self.commit("candidate A")
        self.run_git(self.checkout, "push", self.remote, f"{self.candidate_a}:refs/heads/develop")
        self.candidate_b = self.commit("candidate B")
        self.client = self.make_client()

    @staticmethod
    def run_git(root, *arguments):
        return subprocess.run(["git", *arguments], cwd=root, capture_output=True, text=True,
                              check=True).stdout.strip()

    def commit(self, content):
        (self.checkout / "source").write_text(content, encoding="utf-8")
        self.run_git(self.checkout, "add", "source")
        self.run_git(self.checkout, "commit", "-m", content)
        return self.run_git(self.checkout, "rev-parse", "HEAD")

    def remote_ref(self, ref):
        result = subprocess.run(["git", "--git-dir", self.remote, "rev-parse", "--verify", ref],
                                capture_output=True, text=True)
        return result.stdout.strip() if result.returncode == 0 else None

    def make_client(self):
        test = self
        runs = []

        class LocalClient:
            repository = "example/engine"
            token = ""

            def head(self, branch):
                return test.remote_ref(f"refs/heads/{branch}")

            def is_ancestor(self, ancestor, descendant):
                result = subprocess.run(
                    ["git", "--git-dir", test.remote, "merge-base", "--is-ancestor", ancestor, descendant],
                    capture_output=True, text=True,
                )
                return result.returncode == 0

            def request(self, path, method="GET", data=None):
                if method == "POST" and path == "git/refs":
                    test.run_git(test.root, "--git-dir", test.remote, "update-ref", data["ref"], data["sha"])
                    return {"ref": data["ref"], "object": {"sha": data["sha"]}}
                if method == "PATCH" and path == f"git/refs/heads/{batch_ci.ATTEMPT_BRANCH}":
                    test.run_git(test.root, "--git-dir", test.remote, "update-ref",
                                 f"refs/heads/{batch_ci.ATTEMPT_BRANCH}", data["sha"])
                    return {"ref": f"refs/heads/{batch_ci.ATTEMPT_BRANCH}", "object": {"sha": data["sha"]}}
                if path.startswith("actions/workflows/batch-ci.yml/runs?"):
                    return {"workflow_runs": runs}
                if match := re.match(r"actions/runs/(\d+)/(?:attempts/\d+/)?jobs", path):
                    jobs = next(run["jobs"] for run in runs if run["id"] == int(match.group(1)))
                    return {"total_count": len(jobs), "jobs": jobs}
                raise AssertionError((method, path))

            get = request

        client = LocalClient()
        client.runs = runs
        return client

    def snapshot_local(self, expected_main, *, is_scheduled=False, retry=False):
        original_git = batch_ci.git

        def local_git(root, arguments, token=""):
            # Redirect HTTPS remote URLs to the local bare repo; never touch GitHub.
            rewritten = [self.remote if arg.startswith("https://github.com/") else arg for arg in arguments]
            return original_git(root, rewritten, "")

        with mock.patch("batch_ci.git", side_effect=local_git):
            return batch_ci.snapshot(self.client, self.checkout, expected_main,
                                     is_scheduled=is_scheduled, retry=retry)

    def promote_local(self, base, candidate, results):
        original_git = batch_ci.git

        def local_git(root, arguments, token=""):
            rewritten = [self.remote if arg.startswith("https://github.com/") else arg for arg in arguments]
            return original_git(root, rewritten, "")

        with mock.patch("batch_ci.git", side_effect=local_git):
            return batch_ci.promote(self.client, self.checkout, base, candidate, results)

    def test_passing_candidate_survives_develop_advance_and_stale_handoff_captures_later_commit(self):
        # 1. Capture candidate A above base.
        captured_a = self.snapshot_local(self.base)
        self.assertEqual((captured_a["should_run"], captured_a["base_sha"], captured_a["candidate_sha"]),
                         ("true", self.base, self.candidate_a))
        self.assertEqual(self.remote_ref(f"refs/heads/{batch_ci.ATTEMPT_BRANCH}"), self.candidate_a)

        # 2. Protected develop advances to B while A is validating.
        self.run_git(self.checkout, "push", self.remote, f"{self.candidate_b}:refs/heads/develop")
        self.client.runs.append({
            "id": 100, "status": "in_progress", "conclusion": None, "run_attempt": 1,
            "jobs": [
                {"id": 1, "name": batch_ci.CAPTURE_JOB, "status": "completed", "conclusion": "success"},
                {"id": 2, "name": "native / Development and SDK", "status": "in_progress", "conclusion": None},
                {"id": 3, "name": "browser / compile-and-package", "status": "in_progress", "conclusion": None},
            ],
        })
        should_start, reason = self.batch_start.decide(self.client, current_run_id=101)
        self.assertFalse(should_start)
        self.assertIn("is validating", reason)

        # 3. Validation and promotion inputs for A remain bound to A, never B.
        results_a = {
            "snapshot": {"result": "success", "outputs": {
                "should_run": "true", "base_sha": self.base,
                "candidate_sha": self.candidate_a, "recovery_required": "false",
            }},
            **{name: {"result": "success"} for name in batch_ci.VALIDATION_JOBS},
            "recovery": {"result": "skipped"},
        }
        with self.assertRaises(batch_ci.BatchError):
            self.promote_local(self.base, self.candidate_b, results_a)
        self.assertEqual(self.remote_ref("refs/heads/main"), self.base)

        # 4. Passing A promotes exact SHA A even with develop at B.
        self.promote_local(self.base, self.candidate_a, results_a)
        self.assertEqual(self.remote_ref("refs/heads/main"), self.candidate_a)
        self.assertEqual(self.remote_ref("refs/heads/develop"), self.candidate_b)

        # 5. Stale scheduled run created before promotion asks for one replacement without moving refs.
        stale = self.snapshot_local(self.base, is_scheduled=True)
        self.assertEqual((stale["should_run"], stale["should_replace"]), ("false", "true"))
        self.assertEqual(self.remote_ref("refs/heads/main"), self.candidate_a)
        self.assertEqual(self.remote_ref(f"refs/heads/{batch_ci.ATTEMPT_BRANCH}"), self.candidate_a)

        # 6. Replacement run on current main captures B.
        captured_b = self.snapshot_local(self.candidate_a)
        self.assertEqual((captured_b["should_run"], captured_b["base_sha"], captured_b["candidate_sha"]),
                         ("true", self.candidate_a, self.candidate_b))
        self.assertEqual(self.remote_ref(f"refs/heads/{batch_ci.ATTEMPT_BRANCH}"), self.candidate_b)

    def test_failing_candidate_leaves_main_unchanged_and_next_capture_considers_later_commit(self):
        captured_a = self.snapshot_local(self.base)
        self.assertEqual(captured_a["candidate_sha"], self.candidate_a)

        # Fail A before develop advances.
        failing_a = {
            "snapshot": {"result": "success", "outputs": {
                "should_run": "true", "base_sha": self.base,
                "candidate_sha": self.candidate_a, "recovery_required": "false",
            }},
            **{name: {"result": "success"} for name in batch_ci.VALIDATION_JOBS},
            "recovery": {"result": "skipped"},
        }
        failing_a["browser"]["result"] = "failure"
        with self.assertRaises(batch_ci.BatchError):
            self.promote_local(self.base, self.candidate_a, failing_a)
        self.assertEqual(self.remote_ref("refs/heads/main"), self.base)
        self.assertEqual(self.remote_ref(f"refs/heads/{batch_ci.ATTEMPT_BRANCH}"), self.candidate_a)

        # Without a newer commit or explicit retry, A is not captured again.
        skipped_a = self.snapshot_local(self.base, retry=False)
        self.assertEqual(skipped_a["should_run"], "false")
        self.assertIn("already attempted", skipped_a["reason"])

        # Advance develop to B; the next eligible capture considers B above unchanged main base.
        self.run_git(self.checkout, "push", self.remote, f"{self.candidate_b}:refs/heads/develop")
        captured_b = self.snapshot_local(self.base)
        self.assertEqual((captured_b["should_run"], captured_b["base_sha"], captured_b["candidate_sha"]),
                         ("true", self.base, self.candidate_b))
        self.assertEqual(self.remote_ref("refs/heads/main"), self.base)
        self.assertEqual(self.remote_ref(f"refs/heads/{batch_ci.ATTEMPT_BRANCH}"), self.candidate_b)


if __name__ == "__main__":
    unittest.main()
