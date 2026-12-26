#!/usr/bin/env python3
"""Derive Ludus Kanban's Actionable and Unlocks fields from issue dependencies.

Priority says how much an outcome matters; GitHub's **Blocked by** relationship
says what must finish first. This tool reads both from the project and writes
two derived fields, so the board can show which cards can start now and how
much work each one opens:

- **Actionable**: ``Actionable`` when an open issue has no open blocker,
  ``Waiting on validation`` when every open blocker is on the board in
  **In Validation** (merged, awaiting batch evidence), otherwise ``Blocked``.
- **Unlocks**: the number of distinct open issues that transitively wait on
  this one.

An unreadable blocker keeps a card Blocked. Unreadable dependents cannot
be identified or counted. Report lower bounds and leave affected Unlocks
fields alone until a complete read is possible.
Closed issues have both fields cleared. Pull requests and draft items are left
alone. Only values that differ are written. See
docs/wiki/contribute/index.md#prioritize-roadmap-work.

Every run ends with one outcome, printed last and appended to the Actions job
summary: refreshed, already current, dry run, setup missing, or not refreshed.
A write counts as confirmed only after GitHub answers its request. When a
request fails, its writes are reported as unconfirmed, because GitHub may have
applied them before the response was lost; the next run rereads the board and
writes only the values that still differ. See
docs/wiki/contribute/index.md#read-the-dependency-sync-result.

Issue 2396 asked for this result line with a next step, following the concise,
actionable bot feedback recommended by Wessel, Zaidman, Gerosa and Steinmacher,
"Guidelines for Developing Bots for GitHub", IEEE Software 40(3), pp. 72-79.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import urllib.error
import urllib.request


DEFAULT_OWNER = "The-Ludus-Project"
DEFAULT_PROJECT = 1
GRAPHQL_URL = "https://api.github.com/graphql"
ACTIONABLE_FIELD = "Actionable"
UNLOCKS_FIELD = "Unlocks"
STATUS_FIELD = "Status"
PRIORITY_FIELD = "Priority"
IN_VALIDATION = "In Validation"
ACTIONABLE = "Actionable"
WAITING_ON_VALIDATION = "Waiting on validation"
BLOCKED = "Blocked"
ACTIONABLE_OPTIONS = (ACTIONABLE, WAITING_ON_VALIDATION, BLOCKED)
# Cards eligible for the "next up" summary.
SCHEDULABLE_STATUSES = frozenset({"Backlog", "Ready"})
# Smaller pages keep the relationship-heavy query under GitHub's gateway timeout.
ITEMS_PAGE_SIZE = 50
MAX_ITEM_PAGES = 50
# GitHub returns at most this many relationship nodes per issue in one request;
# a larger list is reported instead of silently undercounting.
MAX_RELATIONSHIPS = 100
MUTATIONS_PER_REQUEST = 20
REQUEST_TIMEOUT_SECONDS = 60
# Bounded retries for transient gateway failures (HTTP 502/503/504, timeouts).
MAX_ATTEMPTS = 4
RETRY_BASE_SECONDS = 2
RETRYABLE_HTTP_STATUSES = frozenset({502, 503, 504})
SUMMARY_ROWS = 15
PRIORITY_RANK = {"P0": 0, "P1": 1, "P2": 2, "P3": 3, "P4": 4, "P5": 5}
UNRANKED_PRIORITY = len(PRIORITY_RANK)
TOKEN_VARIABLES = ("LUDUS_PROJECT_TOKEN", "GH_TOKEN", "GITHUB_TOKEN")
# Run outcomes. A report starts as OUTCOME_UNSUCCESSFUL and is promoted only
# after the step that establishes the better outcome has finished.
OUTCOME_APPLIED = "applied"
OUTCOME_NO_CHANGES = "no-changes"
OUTCOME_DRY_RUN = "dry-run"
OUTCOME_MISSING_SETUP = "missing-setup"
OUTCOME_UNSUCCESSFUL = "unsuccessful"
SUCCESSFUL_OUTCOMES = frozenset({OUTCOME_APPLIED, OUTCOME_NO_CHANGES, OUTCOME_DRY_RUN})
# Names in .github/workflows/kanban-dependencies.yml that the recovery text cites.
WORKFLOW_NAME = "Kanban dependency fields"
WORKFLOW_STEP = "Sync fields from issue dependencies"
SETUP_URL = ("https://github.com/The-Ludus-Project/Ludus/blob/develop/docs/wiki/contribute/index.md"
             "#set-up-the-dependency-sync")
SUMMARY_HEADING = "Kanban dependency fields"
# The summary names this many affected cards and this much of an error; the log has all of both.
SUMMARY_CARDS = 10
SUMMARY_ERROR_CHARACTERS = 300
MISSING_CREDENTIAL_CHOICES = ("fail", "warn")


class SyncError(RuntimeError):
    """Project metadata is unavailable or inconsistent; nothing further is written."""


class SetupError(SyncError):
    """The token, project or derived fields are not set up; no field was written."""


class MissingCredentialError(SetupError):
    """No GitHub token is available, so the board was neither read nor written."""


@dataclass
class Issue:
    """One open or closed issue card with its dependency edges (node ids)."""

    item_id: str
    issue_id: str
    number: int
    title: str
    is_open: bool
    status: str | None
    priority: str | None
    actionable: str | None
    unlocks: float | None
    blocked_by: list[tuple[str, bool] | None] = field(default_factory=list)
    blocking: list[tuple[str, bool] | None] = field(default_factory=list)


@dataclass(frozen=True)
class Derived:
    """Desired fields. An incomplete count is for diagnostics only."""

    actionable: str | None
    unlocks: int | None
    has_complete_unlocks: bool = True


@dataclass(frozen=True)
class Change:
    item_id: str
    number: int
    field_name: str
    value: str | int | None


@dataclass
class SyncReport:
    """What one run established about the board's derived fields.

    ``differing`` comes from this run's reread of the board. ``confirmed``
    holds writes whose request GitHub answered without errors. ``unconfirmed``
    holds the writes of the request that failed: GitHub may or may not have
    applied them. ``unsent`` holds writes that were never requested.
    """

    owner: str
    number: int
    is_dry_run: bool
    outcome: str = OUTCOME_UNSUCCESSFUL
    has_read_board: bool = False
    is_credential_missing: bool = False
    differing: list[Change] = field(default_factory=list)
    confirmed: list[Change] = field(default_factory=list)
    unconfirmed: list[Change] = field(default_factory=list)
    unsent: list[Change] = field(default_factory=list)
    unreadable_blockers: list[int] = field(default_factory=list)
    incomplete_unlocks: list[int] = field(default_factory=list)
    error: str | None = None


@dataclass(frozen=True)
class RunContext:
    """Where the run happens, which decides the wording of the next step."""

    is_actions: bool = False
    run_url: str | None = None


def classify(issue: Issue, issues_by_id: dict[str, Issue]) -> str:
    """Return the Actionable option for an open issue."""
    result = ACTIONABLE
    for edge in issue.blocked_by:
        if edge is None:
            return BLOCKED
        identifier, is_open = edge
        if is_open == False:
            continue
        blocker = issues_by_id.get(identifier)
        if blocker is None or blocker.status != IN_VALIDATION:
            return BLOCKED
        result = WAITING_ON_VALIDATION
    return result


def count_unlocks(issue: Issue, issues_by_id: dict[str, Issue]) -> tuple[int, bool]:
    """Count distinct open dependents and report whether the traversal was complete.

    Off-board dependents count once but are not traversed further, because
    their own edges are not part of the project read.
    """
    reached: set[str] = set()
    is_complete = True
    pending = [issue]
    while len(pending) != 0:
        current = pending.pop()
        for edge in current.blocking:
            if edge is None:
                is_complete = False
                continue
            identifier, is_open = edge
            if is_open == False or identifier in reached or identifier == issue.issue_id:
                continue
            reached.add(identifier)
            dependent = issues_by_id.get(identifier)
            if dependent is not None:
                pending.append(dependent)
    return len(reached), is_complete


def derive(issues: list[Issue]) -> dict[str, Derived]:
    """Compute desired values keyed by project item id."""
    issues_by_id = {issue.issue_id: issue for issue in issues}
    result: dict[str, Derived] = {}
    for issue in issues:
        if issue.is_open == False:
            result[issue.item_id] = Derived(None, None)
            continue
        unlocks, is_complete = count_unlocks(issue, issues_by_id)
        result[issue.item_id] = Derived(classify(issue, issues_by_id), unlocks, is_complete)
    return result


def plan_changes(issues: list[Issue], derived: dict[str, Derived]) -> list[Change]:
    """List only the field writes whose value differs from the board."""
    changes: list[Change] = []
    for issue in issues:
        wanted = derived[issue.item_id]
        if issue.actionable != wanted.actionable:
            changes.append(Change(issue.item_id, issue.number, ACTIONABLE_FIELD, wanted.actionable))
        current_unlocks = None if issue.unlocks is None else int(issue.unlocks)
        if wanted.has_complete_unlocks and current_unlocks != wanted.unlocks:
            changes.append(Change(issue.item_id, issue.number, UNLOCKS_FIELD, wanted.unlocks))
    return changes


def rank_next(issues: list[Issue], derived: dict[str, Derived]) -> list[Issue]:
    """Order startable Backlog/Ready cards by Priority, then Unlocks, then age."""
    candidates = [
        issue for issue in issues
        if issue.is_open == True and issue.status in SCHEDULABLE_STATUSES
        and derived[issue.item_id].actionable in (ACTIONABLE, WAITING_ON_VALIDATION)
    ]
    return sorted(candidates, key=lambda issue: (
        PRIORITY_RANK.get(issue.priority or "", UNRANKED_PRIORITY),
        -(derived[issue.item_id].unlocks or 0),
        issue.number,
    ))


ITEMS_QUERY = """
query($owner: String!, $number: Int!, $after: String) {
  organization(login: $owner) {
    projectV2(number: $number) {
      id
      fields(first: 50) {
        nodes {
          ... on ProjectV2FieldCommon { id name dataType }
          ... on ProjectV2SingleSelectField { options { id name } }
        }
      }
      items(first: %d, after: $after) {
        pageInfo { hasNextPage endCursor }
        nodes {
          id
          status: fieldValueByName(name: "%s") { ... on ProjectV2ItemFieldSingleSelectValue { name } }
          priority: fieldValueByName(name: "%s") { ... on ProjectV2ItemFieldSingleSelectValue { name } }
          actionable: fieldValueByName(name: "%s") { ... on ProjectV2ItemFieldSingleSelectValue { name } }
          unlocks: fieldValueByName(name: "%s") { ... on ProjectV2ItemFieldNumberValue { number } }
          content {
            ... on Issue {
              id number title state
              blockedBy(first: %d) { totalCount nodes { id state } }
              blocking(first: %d) { totalCount nodes { id state } }
            }
          }
        }
      }
    }
  }
}
""" % (ITEMS_PAGE_SIZE, STATUS_FIELD, PRIORITY_FIELD, ACTIONABLE_FIELD, UNLOCKS_FIELD,
       MAX_RELATIONSHIPS, MAX_RELATIONSHIPS)


class GitHub:
    """Minimal GraphQL client; ``post`` is replaced in tests."""

    def __init__(self, token: str):
        if not token:
            raise MissingCredentialError("A GitHub token is required.")
        self.token = token

    def post(self, query: str, variables: dict) -> dict:
        body = json.dumps({"query": query, "variables": variables}).encode()
        request = urllib.request.Request(GRAPHQL_URL, data=body, method="POST", headers={
            "Authorization": f"Bearer {self.token}",
            "Content-Type": "application/json",
            "User-Agent": "ludus-kanban-dependencies",
        })
        for attempt in range(1, MAX_ATTEMPTS + 1):
            try:
                with urllib.request.urlopen(request, timeout=REQUEST_TIMEOUT_SECONDS) as response:
                    payload = json.loads(response.read())
                break
            except (urllib.error.URLError, TimeoutError, json.JSONDecodeError) as error:
                is_transient = isinstance(error, TimeoutError) or (
                    isinstance(error, urllib.error.HTTPError) and error.code in RETRYABLE_HTTP_STATUSES)
                if is_transient == False or attempt == MAX_ATTEMPTS:
                    raise SyncError(f"GitHub GraphQL request failed after {attempt} attempt(s): {error}. "
                                    "Re-run the sync; writes are idempotent.") from error
                time.sleep(RETRY_BASE_SECONDS * attempt)
        if payload.get("errors"):
            raise SyncError(f"GitHub GraphQL returned errors: {json.dumps(payload['errors'])[:2000]}")
        if payload.get("data") is None:
            raise SyncError("GitHub GraphQL returned no data. Re-run the sync; writes are idempotent.")
        return payload["data"]


@dataclass
class Project:
    project_id: str
    field_ids: dict[str, str]
    option_ids: dict[str, str]
    issues: list[Issue]


def relationship(issue_number: int, name: str, connection: dict) -> list[tuple[str, bool] | None]:
    """Preserve null slots so a hidden blocker cannot look like an empty list."""
    nodes = connection["nodes"]
    if connection["totalCount"] > len(nodes):
        raise SyncError(f"Issue #{issue_number} has {connection['totalCount']} {name} relationships; "
                        f"the tool reads at most {MAX_RELATIONSHIPS}. Raise MAX_RELATIONSHIPS "
                        "or paginate that connection before syncing.")
    return [None if node is None else (node["id"], node["state"] == "OPEN") for node in nodes]


def read_project(client: GitHub, owner: str, number: int) -> Project:
    project_id = None
    fields: list[dict] = []
    issues: list[Issue] = []
    after = None
    for _ in range(MAX_ITEM_PAGES):
        data = client.post(ITEMS_QUERY, {"owner": owner, "number": number, "after": after})
        project = (data.get("organization") or {}).get("projectV2")
        if project is None:
            raise SetupError(f"Project {owner}/{number} is not readable with this token. It needs "
                             "organization Projects read/write and repository Issues read access.")
        project_id = project["id"]
        fields = [node for node in project["fields"]["nodes"] if node]
        for node in project["items"]["nodes"]:
            content = node.get("content") or {}
            if "number" not in content:
                continue
            value = lambda key, name: (node.get(key) or {}).get(name)
            issues.append(Issue(
                item_id=node["id"], issue_id=content["id"], number=content["number"],
                title=content["title"], is_open=content["state"] == "OPEN",
                status=value("status", "name"), priority=value("priority", "name"),
                actionable=value("actionable", "name"), unlocks=value("unlocks", "number"),
                blocked_by=relationship(content["number"], "blocked-by", content["blockedBy"]),
                blocking=relationship(content["number"], "blocking", content["blocking"]),
            ))
        page = project["items"]["pageInfo"]
        if page["hasNextPage"] == False:
            break
        after = page["endCursor"]
    else:
        raise SyncError(f"Project has more than {MAX_ITEM_PAGES * ITEMS_PAGE_SIZE} items; raise MAX_ITEM_PAGES.")

    field_ids = {node["name"]: node["id"] for node in fields}
    for required in (ACTIONABLE_FIELD, UNLOCKS_FIELD, STATUS_FIELD):
        if required not in field_ids:
            raise SetupError(f"Project field '{required}' is missing. Create it (Actionable: single select with "
                             f"{', '.join(ACTIONABLE_OPTIONS)}; Unlocks: number) and re-run.")
    actionable = next(node for node in fields if node["name"] == ACTIONABLE_FIELD)
    option_ids = {option["name"]: option["id"] for option in actionable.get("options", [])}
    missing = [name for name in ACTIONABLE_OPTIONS if name not in option_ids]
    if missing:
        raise SetupError(f"Field '{ACTIONABLE_FIELD}' lacks options {missing}; add them and re-run.")
    return Project(project_id, field_ids, option_ids, issues)


def mutation_text(alias: str, project: Project, change: Change) -> str:
    target = (f'projectId: "{project.project_id}", itemId: "{change.item_id}", '
              f'fieldId: "{project.field_ids[change.field_name]}"')
    if change.value is None:
        return f"{alias}: clearProjectV2ItemFieldValue(input: {{{target}}}) {{ clientMutationId }}"
    if change.field_name == ACTIONABLE_FIELD:
        value = f'{{singleSelectOptionId: "{project.option_ids[change.value]}"}}'
    else:
        value = f"{{number: {int(change.value)}}}"
    return f"{alias}: updateProjectV2ItemFieldValue(input: {{{target}, value: {value}}}) {{ clientMutationId }}"


def describe(change: Change) -> str:
    shown = "(cleared)" if change.value is None else change.value
    return f"#{change.number}: {change.field_name} -> {shown}"


def apply_changes(client: GitHub, project: Project, inout_report: SyncReport) -> None:
    """Write ``inout_report.differing`` in batches and record what GitHub confirmed.

    Each change is logged once, after its request returns, as ``set``,
    ``unconfirmed`` or ``not sent``. The first failed request ends the run: its
    writes stay unconfirmed, since a lost response does not show whether GitHub
    applied them, and later batches are not sent.
    """
    changes = inout_report.differing
    for start in range(0, len(changes), MUTATIONS_PER_REQUEST):
        batch = changes[start:start + MUTATIONS_PER_REQUEST]
        body = "\n".join(mutation_text(f"m{index}", project, change) for index, change in enumerate(batch))
        try:
            client.post(f"mutation {{\n{body}\n}}", {})
        except SyncError as error:
            inout_report.error = str(error)
            inout_report.unconfirmed = batch
            inout_report.unsent = changes[start + len(batch):]
            for change in inout_report.unconfirmed:
                print("unconfirmed " + describe(change))
            for change in inout_report.unsent:
                print("not sent " + describe(change))
            return
        inout_report.confirmed.extend(batch)
        for change in batch:
            print("set " + describe(change))


def print_summary(issues: list[Issue], derived: dict[str, Derived]) -> None:
    open_issues = [issue for issue in issues if issue.is_open == True]
    counts = {name: 0 for name in ACTIONABLE_OPTIONS}
    for issue in open_issues:
        counts[derived[issue.item_id].actionable] += 1
    print("Open issues: " + ", ".join(f"{name} {count}" for name, count in counts.items()))
    print(f"Next up (Backlog/Ready, startable, by Priority then Unlocks), top {SUMMARY_ROWS}:")
    for issue in rank_next(issues, derived)[:SUMMARY_ROWS]:
        wanted = derived[issue.item_id]
        note = " [waiting on validation]" if wanted.actionable == WAITING_ON_VALIDATION else ""
        minimum = "" if wanted.has_complete_unlocks else "at least "
        print(f"  #{issue.number} {issue.priority or '--'} unlocks {minimum}{wanted.unlocks}: {issue.title}{note}")


def resolve_token() -> str:
    for name in TOKEN_VARIABLES:
        value = os.environ.get(name, "")
        if value:
            return value
    try:
        completed = subprocess.run(["gh", "auth", "token"], capture_output=True, text=True, check=False)
    except OSError:
        completed = None
    if completed is not None and completed.returncode == 0 and completed.stdout.strip():
        return completed.stdout.strip()
    raise MissingCredentialError("No GitHub token found. Set LUDUS_PROJECT_TOKEN (or GH_TOKEN) to a token with the "
                                 "'project' scope, or sign in with 'gh auth login --scopes project'.")


def sync(client: GitHub, owner: str, number: int, is_dry_run: bool) -> SyncReport:
    """Reread the board, write the values that differ and report what was established.

    Failures are returned in the report instead of raised, so a caller always
    has an outcome to publish.
    """
    report = SyncReport(owner, number, is_dry_run)
    try:
        project = read_project(client, owner, number)
    except SetupError as error:
        report.outcome = OUTCOME_MISSING_SETUP
        report.error = str(error)
        return report
    except SyncError as error:
        report.error = str(error)
        return report
    derived = derive(project.issues)
    for issue in project.issues:
        if issue.is_open == False:
            continue
        if None in issue.blocked_by:
            report.unreadable_blockers.append(issue.number)
        if derived[issue.item_id].has_complete_unlocks == False:
            report.incomplete_unlocks.append(issue.number)
    report.has_read_board = True
    report.differing = plan_changes(project.issues, derived)
    if is_dry_run == True:
        for change in report.differing:
            print("would set " + describe(change))
        report.outcome = OUTCOME_DRY_RUN
    else:
        apply_changes(client, project, report)
        if report.error is None:
            report.outcome = OUTCOME_APPLIED if len(report.confirmed) != 0 else OUTCOME_NO_CHANGES
    print_summary(project.issues, derived)
    return report


def read_context(environment: dict[str, str]) -> RunContext:
    """Describe the Actions run from its default environment variables, if any."""
    if environment.get("GITHUB_ACTIONS") != "true":
        return RunContext()
    server = environment.get("GITHUB_SERVER_URL", "")
    repository = environment.get("GITHUB_REPOSITORY", "")
    run_id = environment.get("GITHUB_RUN_ID", "")
    if server == "" or repository == "" or run_id == "":
        return RunContext(is_actions=True)
    return RunContext(is_actions=True, run_url=f"{server}/{repository}/actions/runs/{run_id}")


def board_url(report: SyncReport) -> str:
    return f"https://github.com/orgs/{report.owner}/projects/{report.number}"


def count_values(count: int) -> str:
    return "1 field value" if count == 1 else f"{count} field values"


def count_differing(count: int) -> str:
    return count_values(count) + (" differs" if count == 1 else " differ")


def count_writes(count: int) -> str:
    return "1 write" if count == 1 else f"{count} writes"


def list_cards(changes: list[Change]) -> str:
    """Name the first SUMMARY_CARDS distinct cards of ``changes`` in board order."""
    numbers: list[int] = []
    for change in changes:
        if change.number not in numbers:
            numbers.append(change.number)
    shown = ", ".join(f"#{number}" for number in numbers[:SUMMARY_CARDS])
    if len(numbers) > SUMMARY_CARDS:
        shown += f" and {len(numbers) - SUMMARY_CARDS} more (the log lists every field)"
    return shown


def outcome_headline(report: SyncReport) -> str:
    """Return the one-line result. Only a confirmed or unneeded write reads as current."""
    if report.outcome == OUTCOME_APPLIED:
        return f"Refreshed, {count_writes(len(report.confirmed))} confirmed"
    if report.outcome == OUTCOME_NO_CHANGES:
        if report.unreadable_blockers or report.incomplete_unlocks:
            return "No changes needed for visible dependencies"
        return "Current, no changes needed"
    if report.outcome == OUTCOME_DRY_RUN:
        return f"Dry run, nothing written, {count_differing(len(report.differing))}"
    if report.outcome == OUTCOME_MISSING_SETUP:
        return "Not synced, setup is missing"
    return "Not refreshed, the sync did not complete"


def shorten_error(error: str | None) -> str:
    message = error or "unknown error"
    if len(message) > SUMMARY_ERROR_CHARACTERS:
        return message[:SUMMARY_ERROR_CHARACTERS] + "... (the log has the full error)"
    return message


def outcome_details(report: SyncReport, context: RunContext) -> list[str]:
    """Explain the result: the evidence, whether to trust the fields, and the next step.

    Counts state their source. "Found by this run's reread" is the comparison
    of live board values with the derived ones; "Confirmed by GitHub" counts
    only writes whose request was answered.
    """
    current = "Actionable and Unlocks are current. Use them to choose work."
    stale = ("Actionable and Unlocks were not refreshed and may be stale. "
             "Check an issue's Blocked by list before relying on them.")
    rerun = "run the sync again" if context.is_actions == False else f'run the "{WORKFLOW_NAME}" workflow again'
    lines = [f"Board: {board_url(report)}"]
    if report.unreadable_blockers:
        cards = ", ".join(f"#{number}" for number in report.unreadable_blockers)
        lines.append(f"An unreadable blocker keeps these cards Blocked ({cards}).")
    if report.incomplete_unlocks:
        cards = ", ".join(f"#{number}" for number in report.incomplete_unlocks)
        lines.append("Unreadable dependents limit the count to a lower bound. "
                     f"Unlocks was left unchanged for {cards}.")
    if report.unreadable_blockers or report.incomplete_unlocks:
        current = f"Check issue access and the listed dependencies, then {rerun}."
    differing = len(report.differing)
    if report.outcome == OUTCOME_APPLIED:
        lines.append(f"Found by this run's reread: {count_values(differing)} differed from the issue dependencies.")
        lines.append(f"Confirmed by GitHub: {count_writes(len(report.confirmed))}, all that were needed.")
        lines.append(current)
    elif report.outcome == OUTCOME_NO_CHANGES:
        lines.append("Every checked field already matches the visible dependencies. No field was written.")
        lines.append(current)
    elif report.outcome == OUTCOME_DRY_RUN:
        lines.append(f"Found by this run's reread: {count_differing(differing)} from the issue dependencies.")
        lines.append("Dry run: no field was written, so the board is unchanged.")
        if differing == 0:
            lines.append(current)
        else:
            lines.append(f"Stale until a sync writes them: {list_cards(report.differing)}.")
            lines.append(f"Next step: {rerun} without dry run.")
    elif report.outcome == OUTCOME_MISSING_SETUP:
        lines.append(stale)
        lines.append(f"Cause: {shorten_error(report.error)}")
        lines.append(f"Next step: follow the setup instructions at {SETUP_URL}, then {rerun}.")
    else:
        if report.has_read_board == False:
            lines.append("The board could not be read, so no field was compared and no write was sent.")
            lines.append(stale)
        else:
            affected = report.unconfirmed + report.unsent
            lines.append(f"Found by this run's reread: {count_values(differing)} differed from the issue dependencies.")
            lines.append(f"Confirmed by GitHub: {count_writes(len(report.confirmed))}.")
            lines.append(f"Unconfirmed: {count_writes(len(report.unconfirmed))}. Their request failed, "
                         "so GitHub may or may not have applied them.")
            lines.append(f"Not sent: {count_writes(len(report.unsent))}.")
            lines.append(f"Do not rely on Actionable or Unlocks for {list_cards(affected)} until a sync succeeds.")
        lines.append(f"Cause: {shorten_error(report.error)}")
        if context.is_actions == True:
            where = "this run" if context.run_url is None else context.run_url
            lines.append(f'Next step: open the failing step "{WORKFLOW_STEP}" in {where}, repair the cause, '
                         f'then re-run the job or {rerun}. A fresh run rereads the board and writes only '
                         "the values that still differ.")
        else:
            lines.append(f"Next step: repair the cause, then {rerun}. A fresh run rereads the board and "
                         "writes only the values that still differ.")
    return lines


def render_summary(report: SyncReport, context: RunContext) -> str:
    """Render the outcome as the Markdown appended to the Actions job summary."""
    details = "\n".join(f"- {line}" for line in outcome_details(report, context))
    return f"### {SUMMARY_HEADING}: {outcome_headline(report)}\n\n{details}\n"


def escape_annotation(message: str) -> str:
    return message.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")


def publish_outcome(report: SyncReport, context: RunContext, summary_path_or_none: Path | None) -> None:
    """Print the outcome after the field log and append it to the job summary."""
    print(f"Outcome: {outcome_headline(report)}")
    for line in outcome_details(report, context):
        print(f"  {line}")
    if report.outcome not in SUCCESSFUL_OUTCOMES:
        print(f"error: {report.error}", file=sys.stderr)
        if context.is_actions == True:
            level = "warning" if report.is_credential_missing == True else "error"
            print(f"::{level} title={SUMMARY_HEADING}: {outcome_headline(report)}::"
                  + escape_annotation(shorten_error(report.error)))
    if summary_path_or_none is None:
        return
    try:
        with summary_path_or_none.open("a", encoding="utf-8") as stream:
            stream.write(render_summary(report, context))
    except OSError as error:
        print(f"warning: the outcome was not written to {summary_path_or_none}: {error}", file=sys.stderr)


def exit_code(report: SyncReport, missing_credential: str) -> int:
    """Return 0 for a completed run, or for a missing credential the caller only warns about."""
    if report.outcome in SUCCESSFUL_OUTCOMES:
        return 0
    if report.is_credential_missing == True and missing_credential == "warn":
        return 0
    return 1


def main(arguments: list[str] | None = None, client_or_none: GitHub | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("command", choices=["sync"])
    parser.add_argument("--owner", default=DEFAULT_OWNER)
    parser.add_argument("--project", type=int, default=DEFAULT_PROJECT)
    parser.add_argument("--dry-run", action="store_true", help="report differences without writing")
    parser.add_argument("--missing-credential", choices=MISSING_CREDENTIAL_CHOICES, default="fail",
                        help="exit status when no token is found: fail (default) exits 1; warn reports "
                             "the missing setup and exits 0, for scheduled runs without the secret")
    parser.add_argument("--summary", type=Path,
                        help="Markdown file the outcome is appended to (default: $GITHUB_STEP_SUMMARY)")
    options = parser.parse_args(arguments)
    report = SyncReport(options.owner, options.project, options.dry_run)
    client = client_or_none
    if client is None:
        try:
            client = GitHub(resolve_token())
        except MissingCredentialError as error:
            report.outcome = OUTCOME_MISSING_SETUP
            report.is_credential_missing = True
            report.error = str(error)
    if client is not None:
        report = sync(client, options.owner, options.project, options.dry_run)
    summary_path_or_none = options.summary
    if summary_path_or_none is None and os.environ.get("GITHUB_STEP_SUMMARY"):
        summary_path_or_none = Path(os.environ["GITHUB_STEP_SUMMARY"])
    publish_outcome(report, read_context(dict(os.environ)), summary_path_or_none)
    return exit_code(report, options.missing_credential)


if __name__ == "__main__":
    sys.exit(main())
