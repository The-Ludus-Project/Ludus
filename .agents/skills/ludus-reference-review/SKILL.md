---
name: ludus-reference-review
description: Assess how a paper, PDF, talk, link, tip, coding convention, or anecdote applies to Ludus today or to planned engine, editor, and app work. Use for reference reviews, adoption decisions, and carrying supported ideas through implementation, validation, and Kanban follow-up.
---

# Review a reference for Ludus

Read the [reference review workflow](../../../docs/wiki/contribute/index.md#turn-a-reference-or-tip-into-a-ludus-change)
and [contributor rules](../../../AGENTS.md). Start with the Ludus problem or
decision the user cares about. If none is given, look for one in current
behavior and upcoming work.

For **review only**, give the assessment and decision without editing files
or GitHub. Otherwise carry supported, in-scope work through validation in
the same task. Respect limits on implementation, publication and tracking
independently. For local-only changes, report follow-ups in the response.

## Establish what the source supports

- Open the primary material. Identify the author, title, version and stable
  link when available. Pin each consequential claim to a page, section,
  slide, timestamp or supplied excerpt. Inspect figures, equations and demos
  directly when they carry the argument.
- Separate the proposed technique, the evidence under its original conditions
  and your prediction for Ludus. For tips and anecdotes, state the symptom,
  proposed practice and a case that could disprove it.
- Say which portions you could verify. A catalog entry or abstract supports
  only what it says. Continue with independent findings and ask for missing
  material only if it could change the decision and cannot be recovered.

## Test the fit against Ludus

For a broad source, group ideas that share a decision. For each material
idea, check the assumption most likely to change the verdict. Search by
behavior as well as source terminology. Trace a real caller to the owner
and look for a test that exercises the claim. Cite paths and symbols or test
names. Distinguish code inspected, behavior observed and work only planned.

| Area | What to check now | What could change the decision |
| --- | --- | --- |
| Engine | Active implementation, existing equivalents, costs and constraints such as determinism or portability | A workload, subsystem or architecture change |
| Editor | Follow an authoring action through feedback, preview and any manual workaround | A planned task that changes what users must edit, preview or diagnose |
| Apps built with Ludus | Trace an SDK or editor-authored app through the relevant Play, build and packaging steps on a named target. Check runtime behavior and fallbacks independently of preview | A named consumer, SDK requirement or new target |

For each area, cite the design, milestone, issue or consumer behind the
future decision. Label inferred uses as hypotheses. Say briefly when an area
is unaffected or no relevant plan surfaced. For example, finding a filter
in a legacy preview leaves its availability in the default World graph and
packaged game unproven. Check which graph each caller selects.

## Decide per idea and act

- **Adopt or adapt** when a demonstrated gap and benefit justify the cost.
  Explain departures from the source. Implement the smallest useful,
  verifiable change in the owner using the repository's issue, worktree
  and PR workflow. For conventions, inspect representative call sites,
  update the owning guidance and add enforcement with regressions where
  a reliable mechanical check is warranted.
- **Prototype** when a bounded comparison can resolve a decision. Choose
  a representative fixture, current baseline, success criterion and
  unacceptable regressions before running it. Use the result to decide.
- **Defer** when a prerequisite or evidence is missing. Name the earliest
  decision affected, the trigger for revisiting it and the check that would
  settle it.
- **Already covered or unsuitable** — cite the equivalent behavior and
  its owner, or the conflicting requirement. An open issue establishes
  tracking only. Identify any remaining gap separately.

Match validation to the claim. Reproduce a behavior change at the affected
user boundary and add a regression where practical. For performance, compare
matched workloads and quality on the same target. Keep source timings,
offline experiments and Ludus measurements separate. Apply the repository's
platform, GPU capability and CPU/GPU parity rules where relevant. Report
what ran, what it showed and what remains untested.

Check licenses before incorporating code or assets. Follow the
[attribution rule](../../../AGENTS.md#reference-comments-and-attribution)
beside influenced code. Keep private material out of published records.
Use the response or PR for short reviews and the existing design owner for
durable decisions. Create a page only for a distinct reader need.

## Track concrete remaining work

Track remaining implementation, validation or prerequisites in
[Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1)
when GitHub updates are in scope.

1. Search the board and issues by deliverable before creating anything.
   Read matching acceptance criteria, status, dependencies and linked PRs.
   Reuse a matching issue or create one if none covers the gap. Add it to
   the board if missing. Start new follow-ups in **Backlog** and preserve
   existing status unless work has advanced.
2. Describe the gap, deliverable and observable acceptance evidence. Link
   the relevant public passage, owning plan and implementation PR as
   applicable. Use **Blocked by** for actual prerequisites. Exclude live
   screen-reader runs from acceptance.
3. Apply the [roadmap priority rules](../../../docs/wiki/contribute/index.md#prioritize-roadmap-work)
   to new and reused cards. Set **Priority** and write one sentence in
   **Priority rationale**. Include the trigger for conditional work. If evidence is
   insufficient, leave priority blank and say what is missing. Verify the
   saved fields and dependencies.

## Report the decision first

Lead with what Ludus should do and why. For multiple ideas, a compact table
can pair each source passage with Ludus evidence, the decision and its
decisive check. Cover current and future findings for all three areas without
repeating shared evidence. Separate recommendations, changes made and
verified outcomes. Include the branch, worktree and PR for implemented work.
Link new or updated cards with priorities. Name any blocked update and cause.
