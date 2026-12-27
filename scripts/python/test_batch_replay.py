"""Read-only scheduling policy and chronological comparison with the frozen Actions sample."""
from datetime import timedelta
import json
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

import batch_ci as ci
import batch_replay as replay


BASE = "a" * 40
ATTEMPTED = "b" * 40
CANDIDATE = "c" * 40
LINUX = "native / Editor, shader worker and unit tests"
MAC = "native / macOS ASan and UBSan"
CAPTURED = "2026-12-26T19:52:21Z"
NOW = replay.timestamp("2026-12-26T23:06:51Z")


def history(*fixes, now=NOW, candidate=CANDIDATE):
    jobs = [
        dict(id=1, name=ci.CAPTURE_JOB, conclusion="success", completed_at=CAPTURED),
        dict(id=2, name=LINUX, conclusion="failure", completed_at="2026-12-26T21:06:55Z"),
        dict(id=3, name=MAC, conclusion="failure", completed_at="2026-12-26T21:28:21Z"),
    ]
    run = dict(id=1, jobs=jobs, status="completed", conclusion="failure", run_attempt=1,
               updated_at="2026-12-26T23:06:13Z")
    merges = [dict(sha=ATTEMPTED, merged_at=CAPTURED, fixes=[MAC]),
              dict(sha=candidate, merged_at="2026-12-26T22:38:02Z", fixes=fixes)]
    return replay.History(BASE, candidate, ATTEMPTED, [run], merges, now)


class DecisionTests(unittest.TestCase):
    def test_no_declaration_holds_once_without_writes_or_validation(self):
        client = history()
        with patch.object(ci, "git") as git, patch.object(ci.GitHub, "request") as live:
            result, delay = replay.compare(client, 2, BASE)
            self.assertEqual((result["starter"], result["snapshot"], result["trial"]), ("wait", "capture", "defer"))
            self.assertEqual(client.head(ci.ATTEMPT_BRANCH), ATTEMPTED)
            self.assertNotIn("validation", result)
            self.assertEqual(delay.started, NOW)
            git.assert_not_called()
            live.assert_not_called()

    def test_new_push_does_not_restart_delay_or_allow_a_second_skip(self):
        _, delay = replay.compare(history(), 2, BASE)
        for elapsed, expected in ((timedelta(minutes=15), "limit"), (replay.EXPIRY, "expired"),
                                  (timedelta(hours=7), "expired")):
            with self.subTest(elapsed=elapsed):
                result, remaining = replay.compare(history(now=NOW + elapsed, candidate="d" * 40),
                                                   3, BASE, deferred=delay)
                self.assertEqual(result["trial"], expected)
                self.assertEqual(remaining, delay)

    def test_one_declaration_is_never_proof_for_another_job(self):
        partial, _ = replay.compare(history(LINUX), 2, BASE)
        self.assertEqual(partial["repairs"]["outstanding"], [MAC])
        self.assertEqual((partial["starter"], partial["snapshot"], partial["trial"]), ("wait", "capture", "keep"))
        self.assertIn(MAC, partial["reason"])

    def test_missed_event_after_complete_repair_still_gets_scheduled_capture(self):
        client = history(LINUX)
        client.merges.append(dict(sha="d" * 40, merged_at="2026-12-26T22:39:02Z", fixes=[MAC]))
        client.heads["develop"] = "d" * 40
        result, _ = replay.compare(client, 2, BASE)
        self.assertEqual(result["repairs"]["outstanding"], [])
        self.assertEqual((result["starter"], result["snapshot"], result["trial"]), ("start", "capture", "keep"))

    def test_manual_recovery_stale_main_and_attempted_candidate(self):
        manual, _ = replay.compare(history(), 2, BASE, scheduled=False)
        self.assertEqual((manual["snapshot"], manual["trial"]), ("capture", "keep"))
        stale, _ = replay.compare(history(), 2, "d" * 40)
        self.assertEqual((stale["snapshot"], stale["trial"]), ("replace", "keep"))
        client = history(candidate=ATTEMPTED)
        same, _ = replay.compare(client, 2, BASE)
        self.assertEqual((same["snapshot"], same["trial"]), ("skip", "keep"))
        recovery, _ = replay.compare(client, 2, BASE, scheduled=False, retry=True)
        self.assertEqual((recovery["snapshot"], recovery["trial"]), ("capture", "keep"))

    def test_missing_results_and_later_edits_cannot_justify_a_delay(self):
        missing = history()
        missing.runs[1]["jobs"] = []
        edited = history(LINUX, MAC)
        edited.merges[-1]["edited_at"] = (NOW + timedelta(hours=1)).isoformat()
        for client in (missing, edited):
            decision, delay = replay.compare(client, 2, BASE)
            self.assertEqual(decision["starter"], replay.UNKNOWN)
            self.assertIn("missing", decision)
            self.assertEqual(decision["trial"], "keep")
            self.assertIsNone(delay)


class HistoricalTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        script = Path(replay.__file__)
        output = subprocess.check_output([sys.executable, str(script)], env={}, text=True)
        report = json.loads(output)
        cls.rows = {row["run"]: row for row in report["captures"]}
        cls.totals = report["totals"]

    def test_five_scheduled_captures_and_no_lookahead(self):
        expected = [
            (51815239532, "start", "keep", 51759136919),
            (51851525850, "wait", "defer", 51815239532),
            (51879492022, "wait", "expired", 51815239532),
            (51922793372, "wait", "defer", 51879492022),
            (51966794727, "wait", "expired", 51879492022),
        ]
        for number, starter, trial, source in expected:
            with self.subTest(run=number):
                row = self.rows[number]
                self.assertIn("wiki / Build or reuse browser editor", row["findings"])
                self.assertEqual(row["baseline"]["snapshot"], "capture")
                self.assertEqual(row["baseline"]["starter"], starter)
                self.assertEqual(row["model"]["trial"], trial)
                self.assertEqual(row["model"]["repairs"]["source"], source)
        self.assertEqual(self.rows[51879492022]["baseline"]["repairs"]["source"], 51851525850)
        self.assertEqual(self.rows[51922793372]["delay_seconds"], 23941)
        self.assertIn(LINUX, self.rows[51922793372]["new_jobs"])
        self.assertEqual(self.rows[51966794727]["oldest_pr"], 4110)
        self.assertEqual(self.rows[51966794727]["carried"], 49)

    def test_partial_fix_4251_and_late_sanitizer(self):
        row = self.rows[52022263836]
        state = row["baseline"]["repairs"]
        self.assertEqual(state["source"], 51999880000)
        self.assertEqual(state["declarations"], [LINUX])
        shard = "native / ASan and UBSan (3/4)"
        self.assertEqual(state["outstanding"], sorted([MAC, shard]))
        self.assertEqual(state["late_after_repair"], [shard])
        self.assertEqual(row["baseline"]["starter"], "wait")
        self.assertEqual(row["model"]["trial"], "keep")
        self.assertEqual(row["model"]["snapshot"], "capture")
        self.assertEqual(row["oldest_pr"], 4149)

    def test_capacity_guard_and_missing_pr_history(self):
        capacity = self.rows[51670749729]
        self.assertEqual(capacity["baseline"]["snapshot"], "skip")
        self.assertIn("51655871011", capacity["baseline"]["guard"])
        self.assertEqual(capacity["avoided_suite_seconds"], 0)
        self.assertEqual(self.rows[51999880000]["baseline"]["starter"], "unknown")
        self.assertIsNone(self.rows[51999880000]["baseline"]["repairs"]["outstanding"])

    def test_totals_separate_first_waits_promotions_and_omitted_work(self):
        self.assertEqual(len(self.rows), 20)
        self.assertEqual(self.totals["scheduled"], 11)
        self.assertEqual(self.totals["carry_in"], 60)
        self.assertEqual(self.totals["new_merges"], 105)
        self.assertEqual(self.totals["delayed_merges"], 23)
        self.assertEqual(self.totals["missing_next_capture"], 0)
        self.assertEqual(self.totals["first_capture_p95_seconds"], 21821)
        self.assertEqual(self.totals["trial_capture_p95_seconds"], 36823)
        self.assertEqual(self.totals["promotion_p95_seconds"], 162865)
        self.assertIsNone(self.totals["trial_promotion_p95_seconds"])
        self.assertEqual(self.totals["promoted"], 122)
        self.assertEqual(self.totals["deferred"], 4)
        self.assertEqual(self.totals["delayed_findings"], 15)
        self.assertEqual(self.totals["delayed_new_jobs"], 8)
        self.assertEqual(self.totals["avoided_suite_seconds"], 281451)
        self.assertEqual(self.totals["unknown_runtimes"], 3)


if __name__ == "__main__":
    unittest.main()
