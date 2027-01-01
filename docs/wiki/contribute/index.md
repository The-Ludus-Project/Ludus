# Contribute to Ludus

Start with a concrete user problem or a bounded engine change. Find the owning
module, read its design/evidence and tests, and preserve its dependency direction.
Use a pull request to make the change and its validation reviewable.

## Required engineering rules

The repository's [AGENTS.md](https://github.com/The-Ludus-Project/Ludus/blob/main/AGENTS.md)
and [.kiro steering](https://github.com/The-Ludus-Project/Ludus/tree/main/.kiro/steering)
are authoritative. Read them before editing code. In particular:

- Use C++23 and the pinned reference tools; engine/app code has no C++ exceptions.
- Use Ludus fixed-width aliases and explicit error results.
- Keep heavy facilities and private headers outside public include boundaries.
- Credit actually consulted technical sources near the affected implementation.
- Build warning-clean and run appropriate unit, sanitizer, formatting and tidy gates.

## Prioritize roadmap work

Use [Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1) to
compare work across engine milestones. When adding a backlog item, look for an
existing issue, link the owning roadmap and acceptance criteria, and use
GitHub's **Blocked by** relationship for actual prerequisites.

### Current outcomes

Two outcomes come first. The maintainer chose the first on 2026-12-30, when
rendering developers became the
[first audience](../../architecture/playable-world-workflow.md#personas-and-workflows).
The second came on 2026-12-29 from the
[production and research readiness review](../../architecture/production-research-readiness.md#what-remains).
They are the next committed milestone that the rules below refer to.

| Outcome | Why it matters | First step | What proves it |
| --- | --- | --- | --- |
| **A rendering developer new to Ludus changes how a World is lit and shows whether it helped** | Ludus is built first for these people, and none of them has been watched using it. | A contributor completes the task in a clean project with only the published guides. | Four of five people finish without help ([#4743](https://github.com/The-Ludus-Project/Ludus/issues/4743)). |
| **Another engineer can trust or reject a rendering comparison** | Earlier opacity timings disagreed. | Both layouts passed the quality checks on an Apple M5. | [Independent runs and offline replay](../../architecture/renderer-systems.md#opacity-layout-decision) ruled out claiming a speedup and settled the default ([#4632](https://github.com/The-Ludus-Project/Ludus/issues/4632)). |

Until 2026-12-30 the first outcome was a new author getting from **New Project**
to a standalone app. That trial stays open as
[#4656](https://github.com/The-Ludus-Project/Ludus/issues/4656) at P2.

Progress is in the [board's status updates](https://github.com/orgs/The-Ludus-Project/projects/1).
Other work can continue. When two cards share a priority, take the one that
advances an outcome. The maintainer chooses the outcomes. Replace one here
when its proof is recorded or the maintainer picks another.

Give each outcome a result someone can count or check, and a first step small
enough to start now. If the first step is blocked, fix that before widening the
goal.

### Set priority and dependencies

The board answers two separate questions. **Priority** says how much an
outcome matters. **Blocked by** says what must finish first. Do not use
Priority to express order inside a dependency chain.

Set **Priority** per milestone outcome: every phase of a milestone (for
example Mobile M0 to M6) carries the milestone's priority, and **Blocked by**
orders the phases. Standalone follow-ups take their own priority. Set a
one-sentence **Priority rationale** that says why the outcome matters now,
such as a failed integration job, a committed milestone, or a named consumer.
The prerequisites are already recorded by **Blocked by**, so do not restate
them. Apply the same rule to new issues and reused cards.

| Priority | Use when |
| --- | --- |
| P0 | A verified failure blocks integration, promotion, or a committed release. Link the failing gate or regression. |
| P1 | Work is on the next milestone's critical path, unblocks multiple active workstreams, removes a [blocker for people](#tell-blockers-from-additions), or closes a high-impact correctness or qualification gap. Name the affected milestone, consumers, or check. |
| P2 | A scoped roadmap deliverable has acceptance criteria and can wait for its milestone or prerequisites. |
| P3 | A bounded follow-up has a named Ludus consumer, representative fixture, or documented problem that can drive its next evaluation. |
| P4 | A conditional improvement to a Ludus capability or workflow has a specific problem to verify. Record the symptom, budget, or platform evidence that would justify the work. |
| P5 | Exploratory research or an optional capability still needs a concrete Ludus use case. Record what would justify evaluating it. |

#### Tell blockers from additions

A **blocker** stops someone from finishing a supported task, and no documented
step gets them through. An **addition** makes a task better or possible for the
first time. Before ranking the card, try the task from the start with only what
that person has. A setup that already works on your machine can hide the
blocker. Say in the rationale who is stopped and where.

Fix a blocker on a current outcome before adding to it. If a documented
step gets people through, publish that step first and rank the full fix by its own
value. Additions follow the table and can wait until an outcome needs them.

This adapts "Prioritize enablers and blockers" in the
[Linear Method](https://linear.app/method/prioritize-enablers-and-blockers), with
thanks to Linear. Ludus adds the check from a clean start.

#### Scope a card so it can finish

Give each card one result that the person doing it can deliver and check. Put
the smallest version that someone can use first. If the work has no smaller
useful version, split it into stages, each with its own result, and order them
with **Blocked by**. There is no fixed time limit.

Do not make a finished feature wait for a trial with other people, such as a
first-time author, a timed reviewer or an observed player. Put the trial in its
own card with its question, who it needs and how many, and link the two. Rank it
by the decision it informs. Close the feature when its other acceptance is met,
and say there that the trial has not run, so nobody reads the closed card as proof
that people can use it. When the trial is the result, as in
[#4743](https://github.com/The-Ludus-Project/Ludus/issues/4743), it is already
its own card.

Quote what people say in a trial, especially where they stop or are surprised.
Put your reading of it separately, so others can disagree with it. Before the
session, ask whether you may publish their words. If they decline, summarize and
say so. Leave out names and anything that identifies them. Copy the quotes into
the notes before you delete a recording. This adapts the advice on quoting user
feedback in "Write issues not user stories" in the
[Linear Method](https://linear.app/method/write-issues-not-user-stories), with
thanks to Linear. Ludus adds the consent and privacy steps.

This adapts "Scope projects down" in the
[Linear Method](https://linear.app/method/scope-projects), with thanks to Linear.
Linear suggests one to three weeks for one to three people. On 2026-12-30, 695 of
760 completed Ludus issues had closed within three weeks of the first merged pull
request that named them. Of the 49 in **In Validation** that had taken longer, 15
were waiting at least partly for people to try them.

Keep P1 for the current focus, at most a few milestones at once. When most
of the backlog shares one priority, Priority no longer distinguishes work.

Keep optional ideas open. When a **Backlog** card has no current need, add the
[`implement when required`](https://github.com/The-Ludus-Project/Ludus/labels/implement%20when%20required)
label instead of closing it. Start a labeled card only when a game, a milestone
or a measured problem needs it. Then remove the label, reassess **Priority**
and name that need in the rationale. Do not label a card that another open
issue waits on.

Two derived fields show what can start. The
[Kanban dependency fields](https://github.com/The-Ludus-Project/Ludus/blob/develop/.github/workflows/kanban-dependencies.yml)
workflow recomputes them hourly and when an issue closes or reopens. Do not
edit them by hand.

| Field | Meaning |
| --- | --- |
| **Actionable** | *Actionable*: no open blocker. *Waiting on validation*: every open blocker is on the board in **In Validation**, so the work can usually start. *Blocked*: another open blocker remains. Closed issues are cleared. |
| **Unlocks** | Distinct open issues that transitively wait on this one, counted once each. |

The **Next up** view lists **Backlog** cards with **Actionable** set to
*Actionable* or *Waiting on validation*, sorted by **Priority** and then
**Unlocks**. Compare candidates within a priority by the next committed
outcome, **Unlocks**, and rough effort when known.

Treat **Ready** as a short, deliberately ordered queue of about ten cards,
drawn from **Next up**. Drag cards to order them; the top card is the most
important work to start. Move a card back to **Backlog** when it becomes
*Blocked*. Keep using **Status** for execution state, including
**In Validation** while required evidence is pending. Evidence that needs
hardware the project lacks becomes a
[GPU coverage ledger gap](../../development/gpu-coverage-ledger.md) with its own
follow-up issue.

Tick a checkbox on an issue when you post the evidence that proves it, and link
that evidence in a comment. A merged pull request alone does not prove a box that
asks for a test, a measurement or a trial. If a box no longer applies, leave it
unticked and write why beside it. The open boxes then show what remains. On
2026-12-30, 29 of the 31 **In Validation** issues with checkboxes had none ticked.

To see the same ranking locally, or after editing dependencies, run:

```bash
python3 scripts/python/kanban_dependencies.py sync --dry-run
```

Omit `--dry-run` to write the fields. The tool uses `LUDUS_PROJECT_TOKEN`,
`GH_TOKEN`, or the signed-in `gh` account, which needs the `project` scope.

### Read the dependency sync result

Each run ends with one outcome. The workflow shows it in the run's job
summary, and the command prints it last. The step log above it lists every
field: `set` for a confirmed write, `unconfirmed` for a write whose request
failed, and `not sent` for a write that was never requested.

| Outcome | Meaning | What to do |
| --- | --- | --- |
| **Refreshed** | The run reread the board and GitHub confirmed every write that was needed. | Use the fields. |
| **Current, no changes needed** | The reread found every value already correct. No field was written. | Use the fields. |
| **Dry run** | The reread found the listed number of differing values and wrote none. | Run the sync without dry run to write them. |
| **Not synced, setup is missing** | No token was available, or the token cannot read the board or its derived fields. The fields may be stale. | [Set up the dependency sync](#set-up-the-dependency-sync), then run the workflow again. |
| **Not refreshed** | A read or write request failed. The summary lists confirmed, unconfirmed and unsent writes and names the cards that may be stale. | Open the failing step, repair the cause, and re-run the job. |

A write is confirmed only when GitHub answers its request. If the response
is lost, GitHub may still have applied the batch, so the summary reports it
as unconfirmed. A re-run is safe after any failure: it rereads the board and
writes only the values that still differ. Until a run ends **Refreshed** or
**Current**, check an issue's **Blocked by** list before relying on the
named cards.

A scheduled run without the token ends with **Not synced** and a warning
but does not fail, so check the summary when a field looks out of date.

### Set up the dependency sync

The workflow reads the `LUDUS_PROJECT_TOKEN` repository secret, because the
repository's own Actions token cannot write organization projects. Create a
fine-grained personal access token whose resource owner is the organization,
with organization **Projects** read and write access and repository
**Issues** read access. Save it in the repository under **Settings**,
**Secrets and variables**, **Actions** as `LUDUS_PROJECT_TOKEN`. Replace the
secret when the token expires.

The board needs an **Actionable** single-select field with the options
*Actionable*, *Waiting on validation* and *Blocked*, and an **Unlocks** number
field. After changing the secret or the fields, start **Kanban dependency
fields** from the Actions tab with **Run workflow** and confirm the summary
reads **Refreshed** or **Current**.

If the evidence is incomplete, record the missing input in the rationale and
leave **Priority** empty so the card appears in **Priority triage**. Resolve
triage before moving it to **Ready**. Reassess priority when release goals,
blockers, or validation results change.

Use the [weekly performance review](../../development/runtime-profiling.md#weekly-performance-review)
to turn engine and Editor benchmark evidence into scoped Kanban work and
verify improvements after integration.

## Turn a reference or tip into a Ludus change

Start with a link, PDF, paper, book excerpt, slides, talk, practical tip, coding
convention or anecdote. Include the Ludus problem if you have one. Otherwise,
look for a current use or an upcoming Ludus decision the source could inform.

1. **Read and assess the input.** For a publication or talk, record the author,
   title, version and the relevant pages, sections, slides or timestamps. Use
   the primary material and check figures, equations or demos when they carry the
   argument. State what you could access and distinguish the source's claims,
   evidence and assumptions from your interpretation. For an informal tip,
   capture the problem, proposed practice and conditions where it might help.
   Use anecdotes to form hypotheses and check them against Ludus.
2. **Compare current behavior and planned uses.** Inspect the owning module,
   architecture decisions, implementation and tests. Identify a real gap or an existing
   equivalent. Check the tradeoffs that matter for that subsystem, such as
   compatibility, performance, determinism, portability or maintenance cost.
   For a convention, check existing guidance and representative call sites.
   Consider the engine, editor workflows and apps built with Ludus separately.
   For each, look for a milestone, design or consumer whose requirements could
   change the conclusion. Cite that evidence and label inferred uses as hypotheses.
   If the value lies ahead, record when the choice first matters and how to test
   it. A finding of no relevant planned use is also a valid outcome.
3. **Decide and act.** Adopt or adapt an idea when it has a clear benefit and
   fits the engine. Use a bounded prototype with a baseline and a success
   criterion when an important uncertainty can be tested. Defer with a concrete
   prerequisite when evidence or support is missing. Close the review with the
   reason when the idea is already covered or unsuitable. Carry a supported
   decision through implementation in the owning module using the normal
   worktree and pull request workflow. If the source exposes a larger change,
   implement the smallest useful, verifiable slice and record what remains.
   For an adopted convention, update the owning guidance and enforce it where
   the rule is mechanically checkable and enforcement is warranted.
4. **Validate and record the result.** Match the check to the claim. Use a
   regression for behavior, a representative baseline comparison for
   performance, and the existing platform or parity checks where relevant.
   Record the decision, its rationale, significant departures and evidence in
   the owning design, contributor guidance or pull request. Follow Ludus's
   attribution rule beside materially influenced code, and check license terms
   before incorporating third-party code or assets. Keep supplied files and
   private anecdotes out of published documentation.

A short review can live in the pull request or task response. Give a substantial
review its own page only when it needs a durable evidence or design record. The
[reference reading paths](../learn/references.md) link to examples. If the
request is review-only, stop at the assessment and decision.

## Standard native validation

For a per-tick subsystem feature, include a consumer loop alongside subsystem
tests. The [build and test conventions](../../../AGENTS.md#build-and-test-conventions)
specify what to document and verify at the call site.

Prepare tests with initialization, then use the pinned tools:

```bash
./scripts/build linux-clang-development
./scripts/test linux-clang-development
./scripts/check linux-clang-development --all
./scripts/build linux-clang-asan-ubsan
./scripts/test linux-clang-asan-ubsan
./scripts/install-sdk linux-clang-development
```

Report any skipped platform/manual acceptance explicitly. A successful offscreen
editor test is useful logic evidence, but it does not prove native high-DPI,
window decoration or device interaction.

GPU acceptance is per backend and capability. Record GPU evidence, including
hardware you could not test, in the
[GPU coverage ledger](../../development/gpu-coverage-ledger.md#accept-gpu-work-per-backend-and-capability).
When the hardware is unavailable, close the issue against the proven pairs and
track the rest as ledger gap rows with follow-up issues.

## Keep the documentation honest

Follow the [one-source publication rule](../../../AGENTS.md#one-documentation-source-online-and-offline):
search for an existing owner before creating a page, keep one canonical public
source in `docs/`, and verify its wiki publication, index and search. Reading
paths link to contracts; they do not maintain shortened copies. New pages need
a distinct reader task, contract, decision or evidence purpose.

Update a task guide when a workflow changes. Separate current behavior from
architecture proposals, and state the environment needed by a command. Do not
turn a catalogued title into a claim that its chapter was consulted or adopted.

For a documentation-only correction:

1. Find the issue on [Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1)
   and check its scope, blockers and acceptance criteria. Start a task branch
   from freshly fetched `origin/develop` in a separate worktree. Record the
   base with `git rev-parse HEAD` before editing.
2. Use the page’s edit link or [All documents](../../README.md) to find the
   source under `docs/`. Edit that file in the worktree.
3. [Set up the documentation tools](../../development/wiki.md#preview-locally),
   then [check the edit and the built site](../../development/wiki.md#build-and-check).
   Review `git diff HEAD` before committing. Link the issue, summarize the
   correction and report the commands, results and relevant browser evidence
   in the pull request targeting `develop`.

## Propose a change

[Open a pull request](https://github.com/The-Ludus-Project/Ludus/pulls) or
[report a reproducible issue](https://github.com/The-Ludus-Project/Ludus/issues).
Explain the resulting behavior, why it helps, what was validated and any remaining
acceptance limits. Keep secrets and machine-specific settings out of commits.

### Show how the interaction works

When an interaction changes, give reviewers one task they can repeat. Say
what the user wants to accomplish, where they start, what they do and what
you observed. If the task involves a handoff or a cancellation, say what
changed and what stayed intact. Link to an existing test or issue if it
already tells that story. Mark any step you haven’t checked.

For example, a level designer wants to test a lookout without moving the
player’s starting point for everyone else. In the
[macOS World Release test](../../architecture/playable-world-workflow.md#hand-the-app-to-someone),
the saved start is Entrance. Select Lookout and choose **Play From Selected
Spawn**. Check that Play starts at Lookout. Stop, package the game and launch
the exported app. It should still start at Entrance. A screenshot of the
selection leaves both launches unverified.

Thanks to Paul Adams for the four layers and Jobs sections of
[The dribbblisation of design](https://www.intercom.com/blog/the-dribbblisation-of-design)
(Intercom, 2013). Here the task connects the author’s choice to what the
player experiences.

### Show visual results

If reviewers need to see the result, post a representative render or screenshot
from the build you tested. Embed it in the pull request description or a
comment by review time. If you already posted it on the issue, link directly
to that comment from the PR. Make the image reachable from the issue too.
Skip this step for nonvisual work such as a build script fix.

- For a new human generator, show a few outputs together if the change concerns
  variation. Include the seeds so reviewers can reproduce them.
- For a terrain or lighting fix, label **Before** and **After** and keep the
  scene, seed, camera and other settings fixed where practical.
- For a rendered frame, use the native editor's
  [Save screenshot](../../development/editor-workspace.md#save-a-screenshot-of-the-viewport)
  command. For controls or overlays, capture the editor window instead.

Caption each image with what to look for and the inputs that matter, such as
the scene and renderer backend. Check for private content before uploading
and verify the image opens from GitHub. A local path or test log alone leaves
reviewers unable to see the result. Update the image if the output changes.
If capture or upload fails, say what is missing and why, then add the image
when available. Keep running the usual tests and interactive checks.
