# Churn review pilot: renderer and Editor seams

This page records the advisory Git history review of issue
[#1470](https://github.com/The-Ludus-Project/Ludus/issues/1470). It compares
file touches with line-level churn on three high-touch paths and checks the
result against repair history. It is a bounded pilot, not a recurring gate.
The [engineering-quality rollout](../architecture/engineering-quality.md#10-migration-and-acceptance)
still owns tool promotion.

## Result

- File touches and line-level churn rank the same file first,
  `modules/graphics/renderer/CMakeLists.txt`. All five top line-level hotspots
  are its registration lists, which grow with each feature. None is a recurring
  repair, so no action is needed on any of them.
- The repair history shows one seam that recurs: render-graph build admission
  limits in `scripts/python/ludus_tools/render_graph_build.py`. Five
  independent pull requests in the window repaired it, and a sixth followed
  later. Its constants rank **below** the hotspot cutoff, so the ranking and
  the maintenance decision differ.
- Action taken: a narrow regression, `test_shipped_sources_fit_their_per_file_limits`
  in `scripts/python/test_render_graph_templates.py`. It checks each shipped
  template file and staged SDK helper against its per-file limit. The existing
  shipped-catalog check covers only aggregate counts and bytes. No issue owned
  this seam, so the regression is part of #1470. It should land before
  [#1739](https://github.com/The-Ludus-Project/Ludus/issues/1739), which ships
  generated shared shader libraries as SDK helpers.
- Line-level evidence found nothing actionable beyond what file touches show.
  The repair came from reading pull request titles and bodies. Keep the history
  rank as a navigation aid and add an issue- or failure-led route for triage.
  Do not build recurring churn tooling on this evidence.

## Scope, revision and window

| Item | Value |
| --- | --- |
| Revision | `8b9363c2baab1bbefbf5b4a8b503ea6e8087dff0` (develop, merge of #1467, committed 2026-11-13T20:10:00-05:00) |
| Window | `--since=2026-10-15T01:10:00Z --until=2026-11-14T01:10:00Z`: the 30 days ending at the revision's commit time |
| Window base | `5117c8c0e88b06320618dce6f62ccd31accdbed1` (first parent of the oldest window commit) |
| History | 956 first-parent integration commits, 267 of them touch a tracked path |
| Paths | `modules/graphics/renderer/CMakeLists.txt`, `apps/editor/src/renderer_workspace.cpp`, `scripts/python/ludus_tools/render_graph_build.py` |
| Git | 2.54.0 (Apple Git-157) |

The window reproduces the issue's 145, 128 and 65 first-parent file touches.

### Extraction rules

- **Merges.** Only first-parent commits of the revision count. Each integration
  commit is diffed against its first parent (`--diff-merges=first-parent`), so
  a merged pull request counts once with its net change. Commits inside a pull
  request branch are not counted. Squash merges are ordinary first-parent
  commits.
- **Renames.** `git log -M` follows renames inside the pathspec. An added
  tracked path is checked with a whole-tree `git diff -M --name-status`. A
  rename source joins the pathspec and the log is read again until no name is
  added. No tracked path was renamed in this window.
  `apps/editor/src/renderer_workspace.cpp` was **created** in the window by
  #261 (`ac3a19de9`) as new feature work, not by a move.
- **Line counts.** `added` and `deleted` are summed from zero-context hunks,
  which the line replay also uses. `git diff --numstat` uses default context
  and can differ by one or two lines (`96e86be5b`: 109/33 at `-U0`, 110/34 at
  `-U3`).
- **Line replay.** This follows Spinellis's git-hot. Each integration commit's
  zero-context hunks are replayed over per-line records that start at the window
  base. An added line in a hunk that also removes lines inherits its positional
  partner's record. When a hunk adds more lines than it removes, the extra lines
  inherit from its last removed line. A pure insertion starts at zero. The commit
  then adds one change and its own identity to each added line. The replayed
  line count must equal the pinned file's, or the report fails.
- **Hotspot regions.** A line is hot when three or more integration commits
  changed it. Hot lines separated by at most three cold lines form one region.
  Regions rank by the distinct commits that changed any of their lines, then by
  the largest per-line count.

### Exclusions identified

| Kind | Detection | Found in this sample |
| --- | --- | --- |
| Formatting-only | Every hunk is unchanged once whitespace is removed, as after a clang-format reflow | None, for whole changes or single hunks |
| Rename-only | Rename with no hunks | None |
| Bot | Author name or email matches an automation account | None. Every commit has the maintainer's identity, including agent-authored `codex/` pull requests, so the author cannot separate automation |
| Generated | Reviewer classification | None; no tracked path is generated |
| Mechanical (counted) | Reviewer classification | #874, #1139 (build-graph restructuring) and #1128 (test header migration) |

The filtered analysis therefore equals the baseline for this sample. Synthetic
cases in the [reproduction check](#reproduce-both-rankings) show the filter
working where formatting-only and rename changes do occur.

## File touches and line-level churn

| Path | Touches | Lines added | Lines deleted | Lines at revision | Top region (commits) |
| --- | --- | --- | --- | --- | --- |
| `modules/graphics/renderer/CMakeLists.txt` | 145 | 2,192 | 547 | 1,740 (95 at base) | 164–199 (47) |
| `apps/editor/src/renderer_workspace.cpp` | 128 | 7,123 | 1,357 | 5,766 (created) | 579–594 (11) |
| `scripts/python/ludus_tools/render_graph_build.py` | 65 | 1,086 | 292 | 1,589 (795 at base) | 355–367 (9) |

The line-level view does change how the files read:
`renderer_workspace.cpp` has the most added lines, but no line was changed by
more than 11 commits. Its churn is new code added in new places, not repeated
rework. In the CMake file, a few long lists absorb almost every change.

### Top five line-level hotspots

All five are in `modules/graphics/renderer/CMakeLists.txt` at the revision.

| Rank | Lines | Commits | Content | Classification | Representative commits |
| --- | --- | --- | --- | --- | --- |
| 1 | 164–199 | 47 | `ludus_renderer_tests` source list | Feature registration: each feature adds its test sources. #874 and #1139 restructured the build graph | #625 `cc512d549`, #736 `da35d03e9`, #1139 `9c4669f8a` |
| 2 | 109–113 | 39 | Shader install lists for the SDK | Feature registration, plus one repair: #857 installed two shaders that the SDK consumer was missing | #464 `b7eed0ff2`, #689 `c38c6f026`, #857 `8d31ebd52` |
| 3 | 5–35 | 36 | `ludus_graphics_renderer` sources on one line (line 35) | Feature registration | #455 `ac2ce392a`, #732 `8471a6793` |
| 4 | 254–257 | 26 | `ludus_renderer_render_tests` sources on one line | Feature registration and test header migration (#1128) | #555 `89f3abf06`, #1128 `976ceb6cc` |
| 5 | 717–719 | 20 | `foreach(template_directory ...)` fixture list | Feature registration: one entry per new render-graph template | #735 `acf4fa3a8`, #949 `5a46b5f3d` |

Ambiguous classifications:

- **Per-line maximums in rank 1.** Lines 164 and 165 are comments with counts
  of 40 and 36. #1139 replaced the one-line source list with a comment and a
  multi-line list, and positional pairing gave the comment the old line's
  history. The commit count is right for the region; per-line maximums
  describe the line's history, not its current text.
- **Mixed pull request.** #857 repaired many unrelated batch failures at once,
  so it counts as one repair episode for the install list without proving
  that seam caused the others.
- **One-line lists.** Ranks 3 and 4 rank high partly because one physical line
  holds the whole list, so every addition changes it. A list with one entry per
  line would spread the same work across many lines below the cutoff.

Beyond the top five, the top Editor region (579–594) is the `RendererWorkspace`
constructor's member-initializer list. New widgets add members there, and
clang-format repacks the neighboring lines. The top build-tool region (355–367)
is the optional `scene_interface` key list. Both are feature accretion.

## Recurring repair

Scanning the 267 commit titles for repair words (fix, repair, keep, avoid,
missing and similar) found 38 candidates. Reading those pull requests found one
seam that was repaired again and again: how many sources, programs and artifacts
a render-graph build admits, compared with what authored and shipped content
needs.

| Date | Pull request | Commit | Limit and trigger |
| --- | --- | --- | --- |
| 2026-10-26 | [#600](https://github.com/The-Ludus-Project/Ludus/pull/600) | `9319480c9` | The configuration budget counted unreachable configurations; the Sample project failed to build |
| 2026-10-28 | [#708](https://github.com/The-Ludus-Project/Ludus/pull/708) | `0b87e2e17` | `MAX_FILES` 64 → 128: multi-stage packages exceeded the snapshot |
| 2026-10-28 | [#720](https://github.com/The-Ludus-Project/Ludus/pull/720) | `cc3a9aba7` | Fixed 32-program ceiling removed; `budgets.programs` governs |
| 2026-10-30 | [#770](https://github.com/The-Ludus-Project/Ludus/pull/770) | `f9d625bab` | The Editor's own 64-file limit lagged the CLI's 128 after #708; the Editor now generates its limits from the Python owner |
| 2026-11-02 | [#859](https://github.com/The-Ludus-Project/Ludus/pull/859) | `d4d78854f` | Shipped libraries exceeded the artifact and file ceilings (both 128). Raised to 1024 and 512, with a shipped-catalog regression |
| 2026-12-13 (after the window) | [#3388](https://github.com/The-Ludus-Project/Ludus/pull/3388) | `9e083868e` | `scene_shader.slang` passed the 128 KiB per-file limit (develop was 453 bytes under it). SDK helpers gained `MAX_HELPER_FILE` (256 KiB) |

The six pull requests changed different limits for different reasons, so they
are independent repairs. #600 and #720 involve authored-project budgets, not
shipped content. They are kept in the seam because they changed the same
admission policy, but that grouping is ambiguous. Each limit line has two or
three changes (`LIMITS` at line 52: #720, #859 and #1028; `MAX_FILES` at line
65: #708 and #859), so the hotspot ranking does not show the seam.

**Existing issues.** No issue owns the seam. None of the six pull requests
closes an issue, and searching issues for render-graph limits and budgets finds
none. The upcoming change most likely to hit it is
[#1739](https://github.com/The-Ludus-Project/Ludus/issues/1739). That LUSL wave
makes the shared shader libraries generated output that the SDK ships as
helpers, which is the per-file bound #3388 crossed.

**Correction.** #859 added `test_shipped_catalog_fits_aggregate_source_and_target_artifact_policy`,
which checks the real shipped catalog against `MAX_FILES`, `MAX_BYTES` and the
artifact limit. It does not check per-file sizes, so #3388 found the per-file
limit by accident while building unrelated work. The new
`test_shipped_sources_fit_their_per_file_limits` checks each shipped template
file against `MAX_FILE`. It checks each SDK helper staged by
`cmake/LudusRenderGraph.cmake` (its `helper_files` list plus renderer recipe
sources) against `MAX_HELPER_FILE`.

Acceptance case for a reviewer:

1. At develop the test passes. The largest staged helper is
   `scene_shader.slang` at 141,841 bytes; the limit is 262,144.
2. Restore the pre-#3388 bound by setting `build.MAX_HELPER_FILE = build.MAX_FILE`
   before the test runs. The test fails with only
   `SDK helper modules/graphics/renderer/shaders/scene_shader.slang exceeds MAX_HELPER_FILE`
   (141,841 > 131,072). That is the failure #3388 met in its build.

## Recover the design decision

The current invariant is that engine-shipped content always fits the engine's
own admission limits. Each limit has one owner, and its consumers derive their
copies from that owner.

| Source | Predicts the correct outcome? |
| --- | --- |
| [Content limit ownership](../architecture/content-resources.md#limit-ownership) (since #305, 2026-10-17) | Yes, for one owner per policy. It would have prevented #770's duplicate Editor limits, which it predates |
| `AGENTS.md`, Errors offer solutions: an engine-shipped limit its built-in content cannot satisfy is an engine defect, with a regression (added 2026-10-31 by `062ab71bc`) | Yes, for the repair: fix the owner and test the built-in content. It does not say which limits the regression must cover |
| [Render graph authoring](render-graph-authoring.md) limits section | States the current values, including the 128 KiB authored and 256 KiB helper bounds since #3388 |
| `test_shipped_catalog_fits_aggregate_source_and_target_artifact_policy` | Only for aggregate counts and bytes. Nothing said it was partial |
| Code comments in `render_graph_build.py` | Why helpers have their own bound (`MAX_HELPER_FILE`); this and the #3388 description are the only places that reason appears |

The rule was already documented before the last repair. What another
contributor could not tell from the existing sources was **which limits the
shipped-content regression covers**. That gap is why #3388 met the per-file
bound late. The narrow correction is the per-file regression above. Its
historical case for a reviewer is #3388 (`9e083868e`).

## What the churn ranking misses

| Candidate | Change concentration | Distinct failure or rework episodes | Maintenance decision |
| --- | --- | --- | --- |
| Admission-limit seam (`render_graph_build.py` constants, the Editor `render_graph_package_policy.h.in`) | 2–3 changes per line; below the cutoff | 5 in the window and 1 after, each found by a failing user build or an unrelated feature build | Act: extend the shipped-content regression (done here) |
| Hotspot 2, the SDK shader install list (`CMakeLists.txt:109–113`) | 39 commits, rank 2 | 1: #857 installed two missing shaders. It also added `test_ray_helpers_capture_their_whole_include_closure`'s installed-SDK check (`bf0ce9036`) | No action: the repair already has a regression, and the other 38 changes are registrations |

This is the case where the ranking and the decision differ: the line that
changed most needs no action, and the seam that needs one is below the cutoff.
The model fits navigation (where change lands) better than maintenance triage
(where change fails). Jaspan and Green warn that a model can leave out the
outcome that matters, and Box notes that a model is judged by its use. Both
apply here. Future triage should keep the history rank for navigation and add
an issue- or failure-led route: read repair titles, batch failures and pull
request bodies for repeated limits, deadlines or missing registrations.

## Reproduce both rankings

The records under
[`churn-review-pilot-evidence/`](churn-review-pilot-evidence/report.txt) are:

| File | Contents |
| --- | --- |
| `manifest.json` | Revision, window, base, paths, base and final line counts, Git version, extraction runtime |
| `commits.jsonl` | One record per integration commit that touches a tracked path: identity, first parent, date, author, subject, pull request title and number, and per path the status, old and new names, line counts and zero-context hunks (`[old_start, old_count, new_start, new_count, is_whitespace_only, context]`) |
| `classifications.json` | Reviewer classifications for commits named on this page; only formatting, rename-only, no-content, generated and bot kinds leave the filtered analysis |
| `report.txt` | Output of `report` for these records |

Extract once from a checkout that contains the revision (about 4 seconds here
under load average 45; the first version, with whole-tree rename detection on
every commit, took 151–195 seconds):

```bash
python3 scripts/python/churn_pilot.py extract --revision 8b9363c2b \
  --since 2026-10-15T01:10:00Z --until 2026-11-14T01:10:00Z \
  --path modules/graphics/renderer/CMakeLists.txt \
  --path apps/editor/src/renderer_workspace.cpp \
  --path scripts/python/ludus_tools/render_graph_build.py \
  --output docs/development/churn-review-pilot-evidence
```

Regenerate both reports offline. Neither command runs Git, and each takes
under a second:

```bash
python3 scripts/python/churn_pilot.py report --records docs/development/churn-review-pilot-evidence
```

Trace a ranked hotspot to its contributing commits:

```bash
python3 scripts/python/churn_pilot.py trace --records docs/development/churn-review-pilot-evidence \
  --path modules/graphics/renderer/CMakeLists.txt --line 111
```

For line 111 this lists the 39 integration commits behind region 109–113,
from pull request #398 (`177bf9522`) to #1129 (`9f00b44e9`), including the
repair in #857.
Re-extraction reproduces `commits.jsonl` byte for byte; only
`extract_seconds` in the manifest changes.

**Small check.** `scripts/python/test_churn_pilot.py` builds a synthetic
history with two `--no-ff` pull requests. One renames `src/format_me.cpp` to
`src/formatted.cpp` and reflows one line. The other edits one line of
`tools/edited.py` in two branch commits.

| Path | Baseline | Filtered | Reason |
| --- | --- | --- | --- |
| `src/formatted.cpp` | 1 touch; the reflowed line has 1 change | 0 touches; no line changes | Detected `formatting`; the rename is followed back to the old name |
| `tools/edited.py` | 1 touch; the edited line has 1 change | Same | `unclassified`, so counted; two branch commits are one integration change |

The test also overrides a detected kind with a reviewer classification, runs
`report` and `trace` with Git calls patched to fail, and rejects a replay that
disagrees with the pinned file's line count. It runs in
`scripts/python/ci_tooling_suite.py`.

## Compare repeat repair cost with one scoped remedy

| Episode | Limits edited | Files changed | Rediscovered or changed together | Review |
| --- | --- | --- | --- | --- |
| #600 | 1 (configurations) | 4 | Which configurations the budget counts; error text | 1 approval |
| #708 | 1 (`MAX_FILES`) | 3 | The snapshot bound versus the worker's per-request bound | 1 approval |
| #720 | 1 (programs) | 7 | Editor Add Shader budget read; documentation | 1 approval |
| #770 | 3 Editor duplicates | 15 | Editor limits drifted from the CLI | 1 approval |
| #859 | 3 (artifacts, `MAX_FILES`, package files) | 11 | The shipped catalog against both 128 ceilings; helper capture path | 1 approval |
| #3388 | 1 new (`MAX_HELPER_FILE`) | 49 (feature pull request) | Which bound applies to SDK helpers; the Editor mirror kept unchanged | 0 reviews |

Every episode also edited `docs/development/render-graph-authoring.md` and
added regressions. CI reruns and the time spent diagnosing each failure are not
recorded in the sample and remain unknown. In #3388, the limit work sat inside
a feature pull request with 49 changed files.

The remedy is one test method: about 25 lines and one second to run,
validated by the negative control above. It is far cheaper than another episode,
and #1739 is likely to hit the same bound. **Decision:** address the seam
before #1739 (done in this change) instead of waiting for the next recurrence.

## Follow a responsibility that moved between files

| Case | Diff evidence | Receiving location | Classification |
| --- | --- | --- | --- |
| [#585](https://github.com/The-Ludus-Project/Ludus/pull/585) (`1e07fa8c6`) | `renderer_workspace.cpp` −52 +24: three hard-coded template lists (New Render Graph, configuration snippets, Add Node kinds) replaced by registry loops | `apps/editor/src/render_graph_template_registry.cpp` with `apps/editor/resources/render_graph_templates.json`; callers `PromptNewGraph`, `promptConfigurationTemplate` and `RenderGraphCreation::Start` | **Move.** The pull request reports no visible UI change and unchanged UI tests. `render_graph_template_registry_tests.cpp` and `EditorTemplateCatalogTests` were added |
| Control: hotspot 5 (`CMakeLists.txt:717–719`) | 20 commits, each adding a template directory | — | No moved responsibility; feature registration |

Reconstructing the move changes what the rank means for
`renderer_workspace.cpp`. Before #585, all four template additions edited the
file. After it, 1 of about 20 did (#865); most edited the JSON catalog and
`render_graph_templates.TEMPLATES` together. The file's 128 touches therefore
reflect Editor UI growth, not template registration. That seam now spans the
JSON catalog, the Python `TEMPLATES` and the CMake fixture list (hotspot 5),
and `EditorTemplateCatalogTests` checks the first two against each other. This
is advisory, with no action: the parity test already covers the pair that
drifted before.

## Check the recurring repair against a documented dependency rule

The admission-limit seam has a documented ownership rule
([limit ownership](../architecture/content-resources.md#limit-ownership)): the
Python build tool owns render-graph source limits, and the Editor consumes them.
It is a configure-time dependency, not a target link.

| Edge at `8b9363c2b` | Direction | Evidence path |
| --- | --- | --- |
| Editor build reads tool limits | `ludus_tools.render_graph_build` → Editor | `apps/editor/CMakeLists.txt:186–196`: a Python one-liner reads `MAX_FILES`, `MAX_FILE` and `MAX_BYTES` and `configure_file`s `render_graph_package_policy.h` |
| Editor sources use the generated header | generated header → Editor sources | `apps/editor/src/internal/render_graph_document.h:157–159` |
| Indirect | Editor → CLI process → tool | `render_graph_job.cpp` runs the tool, which enforces the same limits at build time |

Check: no Editor source declares a build-source limit as a literal.

```bash
git grep -nE "constexpr[^=]*MAX_(FILES|FILE_BYTES|TOTAL_BYTES|BUILD_SOURCE[A-Z_]*)[[:space:]]*=[[:space:]]*[0-9q@]" \
  <revision> -- apps/editor/src
```

At `f9d625bab^1`, before #770, the check finds the offending edge:
`render_graph_document.h:109–111` declared `MAX_FILES = 64` and two byte
limits. #708 had raised the CLI's limit to 128 the day before, so the two
copies disagreed. At `f9d625bab` and `8b9363c2b` it finds only the `@MAX_...@`
substitutions in `render_graph_package_policy.h.in`. The rule explains #770's
repair, and the generated header now makes the edge structural. A further
regression is not warranted; the per-file catalog test covers the remaining
gap. There is no owning issue.

## Check which review context changes a churn decision

The reviewer was the implementing agent, so these are agent decision times,
not human ones. Each packet used the same line range and diffs that this page
cites (`git diff <commit>^1 <commit> -- <path>`).

| Packet | Initial classification and action | Context added | Revised | Time |
| --- | --- | --- | --- | --- |
| Admission limits, `render_graph_build.py:52` and `:65`, with #708, #720 and #859 | Routine limit tuning as features grew; no action | Owner contract (limit ownership), the Editor mirror caller (#770), the post-window #3388 description, and the existing catalog test, which skips per-file sizes | Recurring repair with an incomplete regression. Add the per-file test before #1739 | About 15 minutes |
| Control: hotspot 1, `CMakeLists.txt:164–199`, with #625, #736 and #1139 | Feature registration; no action | #1139's list split, positional pairing on lines 164–165, no repair-titled commit in the region | Unchanged; no action | About 5 minutes |

The deciding facts were the #3388 description and the scope of the existing
catalog test. File touches and line counts did not affect the decision. Still
ambiguous: whether #600 and #720 belong to the same seam as shipped-content
overflow. Checked against the pinned history and current issues: the control
correctly yields no action, and no open issue covered the per-file check.
Overall the pilot took about an hour of agent time: extraction and reports
seconds, reading about 40 pull requests most of the rest.

## References

- Diomidis Spinellis, *Tracking Code Churn With Git*, IEEE Software 43(5),
  pp. 17–21 ([abstract](https://repository.tudelft.nl/record/uuid%3A71cbdaac-59b6-45fd-8787-ed96197ae033)),
  and the [git-hot documentation](https://github.com/dspinellis/git-hot/#output):
  replaying zero-context hunks over per-line records. This pilot follows first
  parents instead of git-hot's longest DAG path and keeps contributing commits
  per line.
- Saleha Muzammil, Mughees Ur Rehman, Zoe Kotti and Diomidis Spinellis,
  [*Source Code Hotspots*](https://arxiv.org/html/2602.13170v1), MSR 2026,
  §§3.2–3.5 and §5: line-level hotspots and treating automation separately.
- Diomidis Spinellis, *Modular Data Analytics*, IEEE Software 41(5),
  pp. 20–23, [doi:10.1109/MS.2024.3409988](https://doi.org/10.1109/MS.2024.3409988):
  separate extraction and reporting steps.
- Paris Avgeriou, Ipek Ozkaya, Ciera Jaspan, Collin Green, Neil Ernst, Zadia
  Codabux and Heiko Koziolek, *Technical Debt in the AI Era*, pp. 14–18,
  [doi:10.1109/MS.2026.3683173](https://doi.org/10.1109/MS.2026.3683173): tacit
  architecture knowledge.
- Ciera Jaspan and Collin Green, [*Measuring Productivity: All Models Are Wrong, But Some Are Useful*](https://research.google/pubs/measuring-productivity-all-models-are-wrong-but-some-are-useful/),
  pp. 13–17, and [*Defining, Measuring, and Managing Technical Debt*](https://research.google/pubs/defining-measuring-and-managing-technical-debt/),
  IEEE Software 40(3), pp. 15–19.
- George E. P. Box, *Science and Statistics*, 1976,
  [doi:10.2307/2286841](https://doi.org/10.2307/2286841).
- Ward Cunningham, [*The WyCash Portfolio Management System*](https://c2.com/doc/oopsla92.html),
  OOPSLA 1992.
- Serge Demeyer, Stéphane Ducasse and Oscar Nierstrasz,
  [*Finding Refactorings via Change Metrics*](https://rmod-files.lille.inria.fr/Team/Texts/Papers/Deme00a-OOPSLA00-FindingRefactoring.pdf),
  OOPSLA 2000, §3.3: locate candidate moves, then verify them through callers.
- Neeraj Sangal, Ev Jordan, Vineet Sinha and Daniel Jackson,
  [*Using Dependency Models to Manage Complex Software Architecture*](https://groups.csail.mit.edu/sdg/pubs/2005/oopsla05-dsm.pdf),
  OOPSLA 2005, §§3–5: design rules checked against extracted dependencies.
- Laura MacLeod, Michaela Greiler, Margaret-Anne Storey, Christian Bird and
  Jacek Czerwonka, [*Code Reviewing in the Trenches*](https://cabird.com/pdfs/macleod2018codereviewing.pdf),
  IEEE Software 35(4); Alberto Bacchelli and Christian Bird,
  [*Expectations, Outcomes, and Challenges of Modern Code Review*](https://www.ifi.uzh.ch/dam/jcr%3A4d711d23-ce10-4069-8214-eae91797e44b/icse2013.pdf),
  ICSE 2013.
