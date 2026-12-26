"""Exercise the Kanban Actionable/Unlocks derivation from issue dependencies."""
from __future__ import annotations

import contextlib
import io
import os
from pathlib import Path
import re
import tempfile
import unittest
from unittest import mock

import kanban_dependencies as kanban

REPOSITORY = Path(__file__).resolve().parents[2]
WORKFLOW = REPOSITORY / ".github" / "workflows" / "kanban-dependencies.yml"
# One card shared by the summary fixtures: a Backlog card that the board shows as
# Blocked although its only blocker has closed, so the derived value is Actionable.
CARD_NUMBER = 412
CARD_TITLE = "Add cooked mesh bounds to the scene format"
CARD_STATUS = "Backlog"
LOST_RESPONSE = "GitHub GraphQL request failed after 4 attempt(s): timed out. Re-run the sync; writes are idempotent."
MUTATION = re.compile(
    r'(?P<kind>clear|update)ProjectV2ItemFieldValue\(input: \{projectId: "[^"]+", itemId: "(?P<item>[^"]+)", '
    r'fieldId: "(?P<field>[^"]+)"(?:, value: \{(?:singleSelectOptionId: "(?P<option>[^"]+)"|number: (?P<number>\d+))\})?\}\)')


def issue(number, status="Backlog", priority="P2", is_open=True, blocked_by=(), blocking=(),
          actionable=None, unlocks=None):
    return kanban.Issue(
        item_id=f"item{number}", issue_id=f"issue{number}", number=number, title=f"Issue {number}",
        is_open=is_open, status=status, priority=priority, actionable=actionable, unlocks=unlocks,
        blocked_by=[(f"issue{other}", is_other_open) for other, is_other_open in blocked_by],
        blocking=[(f"issue{other}", is_other_open) for other, is_other_open in blocking],
    )


def chain():
    """1 -> 2 -> 3, and 1 -> 3 directly; 1 is In Validation."""
    return [
        issue(1, status="In Validation", blocking=[(2, True), (3, True)]),
        issue(2, blocked_by=[(1, True)], blocking=[(3, True)]),
        issue(3, blocked_by=[(1, True), (2, True)]),
    ]


class FakeGitHub:
    def __init__(self, pages):
        self.pages = list(pages)
        self.mutations = []

    def post(self, query, variables):
        if query.startswith("mutation"):
            self.mutations.append(query)
            return {}
        return self.pages.pop(0)


def project_page(nodes, has_next=False, fields=None):
    if fields is None:
        fields = [
            {"id": "status", "name": "Status", "dataType": "SINGLE_SELECT", "options": []},
            {"id": "act", "name": "Actionable", "dataType": "SINGLE_SELECT",
             "options": [{"id": f"o{index}", "name": name} for index, name in enumerate(kanban.ACTIONABLE_OPTIONS)]},
            {"id": "unl", "name": "Unlocks", "dataType": "NUMBER"},
        ]
    return {"organization": {"projectV2": {
        "id": "project", "fields": {"nodes": fields},
        "items": {"pageInfo": {"hasNextPage": has_next, "endCursor": "next"}, "nodes": nodes},
    }}}


def item_node(number, state="OPEN", blocked_by=(), blocking=(), status="Backlog", total=None,
              title="t", actionable=None, unlocks=None):
    def connection(edges):
        nodes = [{"id": f"issue{other}", "state": other_state} for other, other_state in edges]
        return {"totalCount": len(nodes) if total is None else total, "nodes": nodes}
    return {
        "id": f"item{number}", "status": {"name": status}, "priority": {"name": "P2"},
        "actionable": None if actionable is None else {"name": actionable},
        "unlocks": None if unlocks is None else {"number": float(unlocks)},
        "content": {"id": f"issue{number}", "number": number, "title": title, "state": state,
                    "blockedBy": connection(blocked_by), "blocking": connection(blocking)},
    }


class FakeBoard:
    """Simulated project: reads return the live field values and mutation requests change them.

    ``fail_request`` makes one mutation request raise. With ``is_applied`` the
    board applies the batch first, as when GitHub's response is lost; without
    it the batch is dropped. The client sees the same error either way, so the
    board's state is the oracle.
    """

    def __init__(self, nodes):
        self.nodes = {node["id"]: node for node in nodes}
        self.reads = 0
        self.mutation_requests = 0
        self.field_writes = 0
        self.failures = {}

    def fail_request(self, request_number, is_applied):
        self.failures[self.mutation_requests + request_number] = is_applied

    def post(self, query, variables):
        if query.startswith("mutation") == False:
            self.reads += 1
            return project_page(list(self.nodes.values()))
        self.mutation_requests += 1
        is_failing = self.mutation_requests in self.failures
        if is_failing == False or self.failures.pop(self.mutation_requests) == True:
            self.apply(query)
        if is_failing == True:
            raise kanban.SyncError(LOST_RESPONSE)
        return {}

    def apply(self, query):
        option_names = {f"o{index}": name for index, name in enumerate(kanban.ACTIONABLE_OPTIONS)}
        for line in query.splitlines()[1:-1]:
            match = MUTATION.search(line)
            if match is None:
                raise AssertionError(f"Unrecognized mutation: {line}")
            node = self.nodes[match["item"]]
            self.field_writes += 1
            if match["field"] == "act":
                node["actionable"] = None if match["kind"] == "clear" else {"name": option_names[match["option"]]}
            else:
                node["unlocks"] = None if match["kind"] == "clear" else {"number": float(match["number"])}

    def issues(self):
        return kanban.read_project(FakeBoard(self.nodes.values()), "owner", 1).issues

    def differences(self):
        """Field values that still differ from the derivation, read from live state."""
        issues = self.issues()
        return kanban.plan_changes(issues, kanban.derive(issues))

    def actionable(self, number):
        value = self.nodes[f"item{number}"]["actionable"]
        return None if value is None else value["name"]


def quiet_sync(board, is_dry_run=False):
    with contextlib.redirect_stdout(io.StringIO()):
        return kanban.sync(board, "The-Ludus-Project", 1, is_dry_run)


def summary_of(report, context=None):
    return kanban.render_summary(report, kanban.RunContext(is_actions=True) if context is None else context)


def stale_card(actionable=kanban.BLOCKED, unlocks=0):
    """The shared fixture card; its closed blocker makes the derived value Actionable."""
    return item_node(CARD_NUMBER, blocked_by=[(77, "CLOSED")], status=CARD_STATUS, title=CARD_TITLE,
                     actionable=actionable, unlocks=unlocks)


def current_card(number):
    return item_node(number, actionable=kanban.ACTIONABLE, unlocks=0)


class DerivationTest(unittest.TestCase):
    def test_classifies_unblocked_waiting_and_blocked(self):
        derived = kanban.derive(chain())
        self.assertEqual(derived["item1"].actionable, kanban.ACTIONABLE)
        self.assertEqual(derived["item2"].actionable, kanban.WAITING_ON_VALIDATION)
        # 3 also waits on 2, which is not in validation.
        self.assertEqual(derived["item3"].actionable, kanban.BLOCKED)

    def test_closed_blockers_do_not_block(self):
        issues = [issue(1, blocked_by=[(9, False)])]
        self.assertEqual(kanban.derive(issues)["item1"].actionable, kanban.ACTIONABLE)

    def test_off_board_open_blocker_blocks(self):
        issues = [issue(1, blocked_by=[(9, True)])]
        self.assertEqual(kanban.derive(issues)["item1"].actionable, kanban.BLOCKED)

    def test_unlocks_counts_distinct_transitive_open_dependents(self):
        derived = kanban.derive(chain())
        self.assertEqual(derived["item1"].unlocks, 2)
        self.assertEqual(derived["item2"].unlocks, 1)
        self.assertEqual(derived["item3"].unlocks, 0)

    def test_unlocks_ignores_closed_dependents_and_counts_off_board_once(self):
        issues = [issue(1, blocking=[(2, False), (8, True), (8, True)])]
        self.assertEqual(kanban.derive(issues)["item1"].unlocks, 1)

    def test_unlocks_terminates_on_cycles(self):
        issues = [issue(1, blocking=[(2, True)], blocked_by=[(2, True)]),
                  issue(2, blocking=[(1, True)], blocked_by=[(1, True)])]
        derived = kanban.derive(issues)
        self.assertEqual(derived["item1"].unlocks, 1)
        self.assertEqual(derived["item1"].actionable, kanban.BLOCKED)

    def test_closed_issues_clear_both_fields(self):
        issues = [issue(1, is_open=False, actionable=kanban.ACTIONABLE, unlocks=3)]
        changes = kanban.plan_changes(issues, kanban.derive(issues))
        self.assertEqual({(change.field_name, change.value) for change in changes},
                         {(kanban.ACTIONABLE_FIELD, None), (kanban.UNLOCKS_FIELD, None)})

    def test_unchanged_values_are_not_rewritten(self):
        issues = [issue(1, actionable=kanban.ACTIONABLE, unlocks=0.0)]
        self.assertEqual(kanban.plan_changes(issues, kanban.derive(issues)), [])

    def test_next_up_orders_by_priority_then_unlocks(self):
        issues = [
            issue(10, priority="P2", blocking=[(11, True), (12, True)]),
            issue(11, priority="P2", blocked_by=[(10, True)]),
            issue(12, priority="P2", blocked_by=[(10, True)]),
            issue(20, priority="P1"),
            issue(23, priority="P3"),
            issue(22, priority="P4"),
            issue(21, priority="P5"),
            issue(30, priority=None, blocking=[(11, True)]),
            issue(40, status="In Progress", priority="P0"),
        ]
        ranked = kanban.rank_next(issues, kanban.derive(issues))
        self.assertEqual([entry.number for entry in ranked], [20, 10, 23, 22, 21, 30])


class ProjectReadTest(unittest.TestCase):
    def test_unreadable_dependent_keeps_known_unlocks_and_other_cards_startable(self):
        root = item_node(1, blocking=[(2, "OPEN"), (3, "OPEN"), (4, "CLOSED")])
        root["content"]["blocking"]["nodes"][1] = None
        board = FakeBoard([root, item_node(2, blocking=[(5, "OPEN")]), stale_card()])
        dry = quiet_sync(board, is_dry_run=True)
        self.assertEqual(board.field_writes, 0)
        self.assertIn("#1", summary_of(dry))
        report = quiet_sync(board)
        self.assertEqual(report.outcome, kanban.OUTCOME_APPLIED)
        self.assertIsNone(board.nodes["item1"]["unlocks"])
        self.assertEqual(kanban.derive(board.issues())["item1"].unlocks, 2)
        self.assertEqual(board.actionable(1), kanban.ACTIONABLE)
        self.assertEqual(board.actionable(CARD_NUMBER), kanban.ACTIONABLE)
        self.assertIn("lower bound", summary_of(report))
        self.assertNotIn("are current", summary_of(report))
        repeat = quiet_sync(board)
        self.assertEqual(repeat.outcome, kanban.OUTCOME_NO_CHANGES)
        self.assertIn("visible dependencies", summary_of(repeat))
        self.assertIn("lower bound", summary_of(repeat))

    def test_partial_read_preserves_direct_and_transitive_unlocks_until_recovery(self):
        parent = item_node(1, blocking=[(2, "OPEN")], unlocks=5)
        child = item_node(2, blocking=[(3, "OPEN")], unlocks=4)
        nodes = child["content"]["blocking"]["nodes"]
        hidden = nodes[0]
        nodes[0] = None
        board = FakeBoard([parent, child])
        report = quiet_sync(board)
        self.assertEqual(report.incomplete_unlocks, [1, 2])
        self.assertEqual(parent["unlocks"]["number"], 5)
        self.assertEqual(child["unlocks"]["number"], 4)
        nodes[0] = hidden
        self.assertEqual(quiet_sync(board).incomplete_unlocks, [])
        self.assertEqual(parent["unlocks"]["number"], 2)
        self.assertEqual(child["unlocks"]["number"], 1)

    def test_unreadable_blocker_prevents_promotion_until_readable(self):
        card = item_node(2, blocked_by=[(1, "OPEN"), (3, "CLOSED")], actionable=kanban.ACTIONABLE)
        nodes = card["content"]["blockedBy"]["nodes"]
        hidden = nodes[1]
        nodes[1] = None
        board = FakeBoard([item_node(1, status=kanban.IN_VALIDATION), card])
        report = quiet_sync(board)
        self.assertEqual(board.actionable(2), kanban.BLOCKED)
        self.assertIn("#2", summary_of(report))
        self.assertIn("unreadable blocker", summary_of(report))
        nodes[1] = hidden
        refreshed = quiet_sync(board)
        self.assertEqual(board.actionable(2), kanban.WAITING_ON_VALIDATION)
        self.assertNotIn("unreadable", summary_of(refreshed))

    def test_null_slot_does_not_hide_a_truncated_connection(self):
        card = item_node(1)
        card["content"]["blocking"] = {"totalCount": 2, "nodes": [None]}
        board = FakeBoard([card])
        report = quiet_sync(board)
        self.assertEqual(report.outcome, kanban.OUTCOME_UNSUCCESSFUL)
        self.assertIn("MAX_RELATIONSHIPS", report.error)
        self.assertEqual(board.field_writes, 0)

    def test_reads_pages_and_skips_non_issue_items(self):
        client = FakeGitHub([
            project_page([item_node(1, blocking=[(2, "OPEN")]), {"id": "draft", "content": {}}], has_next=True),
            project_page([item_node(2, blocked_by=[(1, "OPEN")])]),
        ])
        project = kanban.read_project(client, "owner", 1)
        self.assertEqual([entry.number for entry in project.issues], [1, 2])
        self.assertEqual(project.option_ids[kanban.BLOCKED], "o2")

    def test_rejects_truncated_relationships(self):
        client = FakeGitHub([project_page([item_node(1, blocked_by=[(2, "OPEN")], total=500)])])
        with self.assertRaisesRegex(kanban.SyncError, "MAX_RELATIONSHIPS"):
            kanban.read_project(client, "owner", 1)

    def test_missing_field_names_the_repair(self):
        fields = [{"id": "status", "name": "Status", "dataType": "SINGLE_SELECT", "options": []}]
        client = FakeGitHub([project_page([], fields=fields)])
        with self.assertRaisesRegex(kanban.SyncError, "Create it"):
            kanban.read_project(client, "owner", 1)

    def test_sync_writes_batched_mutations_and_dry_run_writes_none(self):
        nodes = [item_node(number) for number in range(kanban.MUTATIONS_PER_REQUEST + 1)]
        dry = FakeGitHub([project_page(nodes)])
        report = quiet_sync(dry, is_dry_run=True)
        self.assertEqual(report.outcome, kanban.OUTCOME_DRY_RUN)
        self.assertEqual(len(report.differing), 2 * len(nodes))
        self.assertEqual(report.confirmed, [])
        self.assertEqual(dry.mutations, [])

        live = FakeGitHub([project_page(nodes)])
        report = quiet_sync(live)
        self.assertEqual(report.outcome, kanban.OUTCOME_APPLIED)
        self.assertEqual(len(report.confirmed), 2 * len(nodes))
        self.assertEqual(len(live.mutations), 3)
        self.assertIn('singleSelectOptionId: "o0"', live.mutations[0])
        self.assertIn("number: 0", live.mutations[0])


class SyncOutcomeTest(unittest.TestCase):
    """The reported outcome against the simulated board's live state."""

    def three_batches(self):
        # Two fields per card: 20 + 20 + 2 writes in three requests.
        return FakeBoard([item_node(number) for number in range(kanban.MUTATIONS_PER_REQUEST + 1)])

    def assert_unsuccessful(self, report, confirmed, unconfirmed, unsent):
        self.assertEqual(report.outcome, kanban.OUTCOME_UNSUCCESSFUL)
        self.assertEqual((len(report.confirmed), len(report.unconfirmed), len(report.unsent)),
                         (confirmed, unconfirmed, unsent))
        summary = summary_of(report)
        self.assertIn("Not refreshed", summary)
        self.assertNotIn("Refreshed", summary)
        self.assertNotIn("are current", summary)
        self.assertIn(f"Confirmed by GitHub: {confirmed} writes.", summary)
        self.assertIn(f"Unconfirmed: {unconfirmed} writes. Their request failed", summary)
        self.assertIn("may or may not have applied them", summary)
        self.assertIn(f"Not sent: {unsent} writes.", summary)
        return summary

    def test_later_batch_failure_is_not_reported_as_refreshed_and_retry_writes_the_rest(self):
        board = self.three_batches()
        board.fail_request(2, is_applied=False)
        report = quiet_sync(board)
        size = kanban.MUTATIONS_PER_REQUEST
        summary = self.assert_unsuccessful(report, confirmed=size, unconfirmed=size, unsent=2)
        self.assertEqual(kanban.exit_code(report, "warn"), 1)
        # The board holds exactly the first batch.
        self.assertEqual(board.field_writes, size)
        self.assertEqual(len(board.differences()), size + 2)
        # The summary names the board, the failing step and the rerun route.
        self.assertIn("https://github.com/orgs/The-Ludus-Project/projects/1", summary)
        self.assertIn(f'open the failing step "{kanban.WORKFLOW_STEP}"', summary)
        self.assertIn(f'run the "{kanban.WORKFLOW_NAME}" workflow again', summary)
        self.assertIn("#10", summary)
        self.assertNotIn("#9,", summary)

        reads = board.reads
        retry = quiet_sync(board)
        self.assertEqual(board.reads, reads + 1)
        self.assertEqual(retry.outcome, kanban.OUTCOME_APPLIED)
        self.assertEqual(len(retry.differing), size + 2)
        self.assertEqual(len(retry.confirmed), size + 2)
        self.assertEqual(board.field_writes, 2 * size + 2)
        self.assertEqual(board.differences(), [])
        self.assertIn(f"Refreshed, {size + 2} writes confirmed", summary_of(retry))

    def test_lost_write_response_stays_unconfirmed_and_retry_skips_applied_values(self):
        size = kanban.MUTATIONS_PER_REQUEST
        dropped = self.three_batches()
        dropped.fail_request(2, is_applied=False)
        lost = self.three_batches()
        lost.fail_request(2, is_applied=True)
        dropped_report = quiet_sync(dropped)
        lost_report = quiet_sync(lost)

        # The client cannot tell the two apart, so both summaries are the same
        # and neither claims the batch was written or left unwritten.
        self.assert_unsuccessful(lost_report, confirmed=size, unconfirmed=size, unsent=2)
        self.assertEqual(summary_of(lost_report), summary_of(dropped_report))
        self.assertEqual(lost_report.error, LOST_RESPONSE)
        # The boards differ: only the lost response left its batch applied.
        self.assertEqual(len(dropped.differences()), size + 2)
        self.assertEqual(len(lost.differences()), 2)

        writes = lost.field_writes
        retry = quiet_sync(lost)
        self.assertEqual(retry.outcome, kanban.OUTCOME_APPLIED)
        # Reread evidence: two values still differed. Confirmation evidence: two writes.
        self.assertEqual(len(retry.differing), 2)
        self.assertEqual(len(retry.confirmed), 2)
        self.assertEqual(lost.field_writes, writes + 2)
        summary = summary_of(retry)
        self.assertIn("Found by this run's reread: 2 field values differed", summary)
        self.assertIn("Confirmed by GitHub: 2 writes, all that were needed.", summary)

        dropped_retry = quiet_sync(dropped)
        self.assertIn(f"Found by this run's reread: {size + 2} field values differed", summary_of(dropped_retry))
        # Both boards end with the same, fully derived fields.
        self.assertEqual(lost.differences(), [])
        self.assertEqual(dropped.differences(), [])
        self.assertEqual([entry.actionable for entry in lost.issues()],
                         [entry.actionable for entry in dropped.issues()])

    def test_first_batch_failure_confirms_nothing(self):
        board = self.three_batches()
        board.fail_request(1, is_applied=True)
        report = quiet_sync(board)
        size = kanban.MUTATIONS_PER_REQUEST
        self.assert_unsuccessful(report, confirmed=0, unconfirmed=size, unsent=size + 2)

    def test_unreadable_board_sends_no_write(self):
        class Unreadable(FakeBoard):
            def post(self, query, variables):
                raise kanban.SyncError(LOST_RESPONSE)
        board = Unreadable([])
        report = quiet_sync(board)
        self.assertEqual(report.outcome, kanban.OUTCOME_UNSUCCESSFUL)
        self.assertEqual(report.has_read_board, False)
        summary = summary_of(report)
        self.assertIn("could not be read", summary)
        self.assertIn("no write was sent", summary)
        self.assertNotIn("Confirmed by GitHub", summary)

    def test_no_change_sync_and_dry_run_write_nothing(self):
        board = FakeBoard([current_card(1), stale_card(actionable=kanban.ACTIONABLE)])
        report = quiet_sync(board)
        self.assertEqual(report.outcome, kanban.OUTCOME_NO_CHANGES)
        self.assertEqual((board.mutation_requests, board.field_writes), (0, 0))
        self.assertIn("Current, no changes needed", summary_of(report))

        stale = FakeBoard([current_card(1), stale_card()])
        dry = quiet_sync(stale, is_dry_run=True)
        self.assertEqual(dry.outcome, kanban.OUTCOME_DRY_RUN)
        self.assertEqual((stale.mutation_requests, stale.field_writes), (0, 0))
        self.assertEqual(stale.actionable(CARD_NUMBER), kanban.BLOCKED)
        summary = summary_of(dry)
        self.assertIn("Dry run, nothing written, 1 field value differs\n", summary)
        self.assertIn(f"Stale until a sync writes them: #{CARD_NUMBER}.", summary)
        self.assertIn("without dry run", summary)
        self.assertNotIn("Refreshed", summary)
        self.assertEqual(kanban.exit_code(dry, "fail"), 0)

    def test_missing_field_is_reported_as_setup(self):
        fields = [{"id": "status", "name": "Status", "dataType": "SINGLE_SELECT", "options": []}]
        report = quiet_sync(FakeGitHub([project_page([], fields=fields)]))
        self.assertEqual(report.outcome, kanban.OUTCOME_MISSING_SETUP)
        self.assertEqual(kanban.exit_code(report, "warn"), 1)
        self.assertIn(kanban.SETUP_URL, summary_of(report))


class SummaryFixtureTest(unittest.TestCase):
    """Three summaries for one card, each leading to a different maintainer action."""

    def run_main(self, arguments, board=None, environment=None):
        with tempfile.TemporaryDirectory() as directory:
            summary_path = Path(directory) / "summary.md"
            variables = {"GITHUB_ACTIONS": "true", "GITHUB_SERVER_URL": "https://github.com",
                         "GITHUB_REPOSITORY": "The-Ludus-Project/Ludus", "GITHUB_RUN_ID": "7",
                         "GITHUB_STEP_SUMMARY": str(summary_path)}
            variables.update(environment or {})
            output = io.StringIO()
            errors = io.StringIO()
            with mock.patch.dict(os.environ, variables, clear=True), \
                    mock.patch.object(kanban.subprocess, "run", side_effect=OSError("gh is not installed")), \
                    contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors):
                status = kanban.main(arguments, board)
            summary = summary_path.read_text(encoding="utf-8") if summary_path.exists() else ""
        return status, summary, output.getvalue(), errors.getvalue()

    def test_no_change_summary_says_to_use_the_fields(self):
        board = FakeBoard([current_card(1), stale_card(actionable=kanban.ACTIONABLE)])
        status, summary, output, _ = self.run_main(["sync"], board)
        self.assertEqual(status, 0)
        self.assertTrue(summary.startswith("### Kanban dependency fields: Current, no changes needed\n"))
        self.assertIn("Actionable and Unlocks are current. Use them to choose work.", summary)
        self.assertNotIn("Next step", summary)
        self.assertEqual(board.field_writes, 0)
        self.assertEqual(board.actionable(CARD_NUMBER), kanban.ACTIONABLE)
        # The command line ends with the same outcome and the log keeps the ranking.
        self.assertIn("Outcome: Current, no changes needed", output)
        self.assertIn(f"#{CARD_NUMBER} P2 unlocks 0: {CARD_TITLE}", output)

    def test_missing_credential_summary_points_to_setup_and_differs_from_no_change(self):
        status, summary, output, errors = self.run_main(["sync", "--missing-credential", "warn"])
        self.assertEqual(status, 0)
        self.assertTrue(summary.startswith("### Kanban dependency fields: Not synced, setup is missing\n"))
        self.assertIn("were not refreshed and may be stale", summary)
        self.assertIn(f"Next step: follow the setup instructions at {kanban.SETUP_URL}", summary)
        self.assertNotIn("are current", summary)
        self.assertNotIn("no changes needed", summary)
        self.assertIn("::warning title=Kanban dependency fields: Not synced, setup is missing::", output)
        self.assertIn("No GitHub token found", errors)
        # Outside the scheduled workflow a missing credential fails the command.
        self.assertEqual(self.run_main(["sync"])[0], 1)
        # An empty secret, as Actions passes an unset one, is still missing.
        self.assertEqual(self.run_main(["sync"], environment={"LUDUS_PROJECT_TOKEN": ""})[0], 1)

    def test_partial_write_summary_names_the_card_and_a_fresh_run_restores_it(self):
        # Two writes per request: the first card's fields succeed, the shared
        # card's Actionable update is in the request that fails.
        board = FakeBoard([item_node(1), stale_card(unlocks=None), item_node(3)])
        board.fail_request(2, is_applied=False)
        with mock.patch.object(kanban, "MUTATIONS_PER_REQUEST", 2):
            status, summary, output, errors = self.run_main(["sync", "--missing-credential", "warn"], board)
            self.assertEqual(status, 1)
            self.assertTrue(summary.startswith("### Kanban dependency fields: Not refreshed, the sync did not complete\n"))
            self.assertIn("Board: https://github.com/orgs/The-Ludus-Project/projects/1", summary)
            self.assertIn(f"Do not rely on Actionable or Unlocks for #{CARD_NUMBER}, #3 until a sync succeeds.", summary)
            self.assertIn(f'open the failing step "{kanban.WORKFLOW_STEP}" in '
                          "https://github.com/The-Ludus-Project/Ludus/actions/runs/7", summary)
            self.assertIn("A fresh run rereads the board", summary)
            self.assertNotIn("are current", summary)
            # The card still shows the stale value; the field list stays in the log.
            self.assertEqual(board.actionable(CARD_NUMBER), kanban.BLOCKED)
            self.assertIn("set #1: Actionable -> Actionable", output)
            self.assertIn(f"unconfirmed #{CARD_NUMBER}: Actionable -> Actionable", output)
            self.assertIn("not sent #3: Actionable -> Actionable", output)
            self.assertNotIn(f"set #{CARD_NUMBER}", output.replace("would set", ""))
            self.assertNotIn("-> Actionable", summary)
            self.assertIn("::error title=Kanban dependency fields: Not refreshed", output)
            self.assertIn(LOST_RESPONSE, errors)

            status, summary, _, _ = self.run_main(["sync"], board)
        self.assertEqual(status, 0)
        self.assertTrue(summary.startswith("### Kanban dependency fields: Refreshed, 4 writes confirmed\n"))
        self.assertEqual(board.actionable(CARD_NUMBER), kanban.ACTIONABLE)
        self.assertEqual(board.differences(), [])

    def test_summary_option_overrides_the_actions_file_and_local_wording_has_no_workflow(self):
        report = quiet_sync(FakeBoard([stale_card()]), is_dry_run=True)
        summary = summary_of(report, kanban.RunContext())
        self.assertIn("Next step: run the sync again without dry run.", summary)
        with tempfile.TemporaryDirectory() as directory:
            chosen = Path(directory) / "chosen.md"
            status, actions_summary, _, _ = self.run_main(["sync", "--summary", str(chosen)], FakeBoard([]))
            self.assertEqual(status, 0)
            self.assertEqual(actions_summary, "")
            self.assertIn("Current, no changes needed", chosen.read_text(encoding="utf-8"))

    def test_workflow_delegates_the_missing_credential_branch_to_the_tool(self):
        workflow = WORKFLOW.read_text(encoding="utf-8")
        self.assertIn(f"name: {kanban.WORKFLOW_NAME}\n", workflow)
        self.assertIn(f"- name: {kanban.WORKFLOW_STEP}\n", workflow)
        self.assertIn("arguments=(sync --missing-credential warn)", workflow)
        self.assertNotIn("exit 0", workflow)


if __name__ == "__main__":
    unittest.main()
