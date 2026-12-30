# Engineering quality and CI architecture

Status: Q0 implemented; Q1 implemented in advisory rollout; Q2–Q4 proposed, October 11, 2026. Q0 implementation
baseline: `f9cc7c8`. The initial proposal used `01f5ecf` plus its working tree.
Q0 failure controls/inventory and Q1 analysis/editor tooling are implemented; later checks,
presets, reports and services remain an implementation plan. The
[CI guide](../development/continuous-integration.md) owns current behavior.
The [December reliability review](#ci-reliability-review) covers batched
qualification and the proposed operational backlog.
The initial decisions were recorded before the
[reference review](engineering-quality-gems-review.md). Sections 5, 6 and 8 now
incorporate its scenario coverage, reproducibility, profiling and failure-context
improvements. The [implemented Q0 contracts](../development/continuous-integration.md#sanitizer-failure-controls)
cover fatal UBSan, isolated sanitizer controls and bounded analysis inventory.
No performance improvement is claimed. The [production and research
readiness review](production-research-readiness.md) applies these criteria
to concrete release, recovery and measurement decisions.

## 1. Objectives and boundaries

Produce trustworthy changes with a short feedback loop and a small system that
contributors can understand and reproduce. Optimize developer waiting time,
runner minutes, actionable findings and time to reproduce a failure together.
Tool count, a clean dashboard and a coverage percentage are not quality goals.

Retain C++23, Clang/LLVM 23, no engine exceptions, explicit errors, dependency
direction, public API documentation, lightweight headers and the reference
Ubuntu 24.04 toolchain. Native macOS and pinned Emscripten/browser toolchains
remain distinct capabilities. PowerShell wrappers do not imply Windows support.
No tool dependency, report transport or profiler UI enters FoundationBase or
the installed runtime SDK. Use existing CLI/project operation backends rather
than creating a second editor or CI build system.

The dependency flow is deliberately small:

```text
CMake presets/targets + toolchain pins + Conan lock + quality inventory
                              |
                 existing setup/check/test/profile scripts
                              |
                CLI / VS Code tasks / Editor / CI jobs
                              |
                 bounded local evidence + required gate
```

Scripts consume the recorded configuration; CLI/editor/CI entry points invoke
those scripts. CI schedules commands and does not own a second compiler
configuration. The evidence writer observes results and cannot convert a failed
command to success.

Design constraints:

- One implementation of each check, invoked locally, by CI and by editor tasks.
- Required checks run on the complete applicable source set. A changed-file
  local shortcut cannot substitute for the merge check.
- Failure, skip, unavailable and incomplete evidence are distinct outcomes.
- A contributor can identify the failing command and reproduce its inputs
  without a hosted dashboard or an undocumented machine configuration.
- Keep workflow YAML explicit. Use small Python helpers for tool orchestration
  and reporting; avoid a general workflow DSL, plugin framework or scheduler.
- Add a checker only with an owner, supported version, measurable benefit,
  triage policy, local command, runtime cost and removal condition.

## 2. Baseline and gaps

The current CI already enforces formatting, compiler warnings, no exceptions,
clang-tidy, ASan/UBSan, focused TSan tests, pack fuzzing, SDK relocation, PCH and
non-PCH builds, public-header self-sufficiency and include boundaries, browser
acceptance, documentation checks and ClangBuildAnalyzer budgets. Preserve these
gates during migration. Their existence does not establish coverage of every
backend or lifetime path.

Observed gaps at the initial proposal baseline (the CI guide records Q0 fixes):

| Observation | Proposed correction |
| --- | --- |
| `.clang-tidy` disables defaults without enabling `clang-analyzer-*` | Add selected stable path-sensitive analyzer families, after a baseline run |
| Main tidy scope is `modules/` and `apps/` | Inventory all first-party compiled C/C++/Objective-C++ in modules, apps, tools and tests |
| ASan/UBSan flags do not establish fatal UBSan recovery policy | Make recoverable UB exit unsuccessfully and prove it with a negative control |
| Coverage option uses `--coverage`; no coverage-report job is present | Add a distinct Clang source-coverage profile and HTML/LCOV reporting |
| TSan is focused on threading and filesystem; CI fuzzing on pack decoding | Expand by concurrency and byte-input boundaries, not by module count |
| VS Code clangd uses a fixed Linux compilation-database directory | Bind the language server to the selected, prepared native preset |
| Logs/artifacts are preserved by some jobs | Establish a consistent bounded evidence bundle for every validation lane |
| Build tools are recorded as pins/minimums and native SDK targets differ | Record actual tool/runtime/backend identity and reject unsupported execution |

## 3. Ownership and the source of truth

Platform/tooling maintainers own runner images, setup, caches, workflow routing,
report format and reproducibility. Module maintainers own tests, fuzz harnesses,
concurrency contracts and benchmark scenarios. A check's rollout change names
its accountable owner; do not create a permanent triage queue without one.

Keep `CMakePresets.json` and CMake targets authoritative for configure/build/test
configuration; use the CMake File API and compilation database for target/source
discovery. Existing toolchain files and Conan locks remain authoritative pins.
Keep additional command-line tool pins in [tool versions](../../config/tool_versions.json).
Record the resolved executable version and digest in each run. Use the native
LLVM major and minimum patch specified there ([ADR 0025](../decisions/0025-llvm-toolchain-pin.md)).
Review and measure patch upgrades. Match clang-tidy and clangd to that
toolchain, including when an IDE bundles its own binaries.

Introduce one small `config/quality.json` only for the shared validation
inventory: schema version, lane/check IDs, required job IDs, supported host and
target capabilities, and report limits. It has no executable shell expressions,
machine paths or copied CMake flags. A strict loader rejects unknown IDs and
contradictory requirements. Existing `ci_scope.py` consumes the inventory and a
contract test compares it with workflow jobs, so the required-gate list cannot
silently drift. Do not generate entire workflow files from this manifest.

Reusable setup belongs in the current native-setup action. Reporting is a small
shared Python module with tool-specific parsers. Commands run as argument
vectors, forward output, propagate failure and handle cancellation/child cleanup.
Add functions to existing scripts rather than a new all-purpose CI executor.

## 4. Validation lanes and scheduling

The [CI guide](../development/continuous-integration.md#integrate-changes-and-promote-a-validated-batch)
owns the current schedule. Integration checks inform admission to `develop`.
Only promotion advances `main` to the validated candidate, and only if
`main` still points to the expected commit. Q2–Q4 propose extensions to
this process.

| Lane | Trigger | Required evidence | Blocking policy |
| --- | --- | --- | --- |
| Fast source checks | PRs, batches and applicable manual runs | Routing tests, applicable format/include rules, tooling tests, Ruff/actionlint, docs checks | Required for its applicable scope |
| Integration | Native changes targeting `develop` | Linux Editor and shader worker build, generated sources, [quick unit and Editor tests](../development/continuous-integration.md#quick-pull-request-tests), analysis and conditional Objective-C++ analysis | Required through Ubuntu Clang |
| Native correctness | Full tier including captured batches | Linux flavors, full tests, SDK consumer/relocation, stable analyzer checks, ASan/UBSan, focused TSan, seeded filesystem pack fuzzing | Preserve required gates |
| Target correctness | Full tier including captured batches | Existing macOS/backend tests and exact packaged browser acceptance | Required for supported capabilities |
| Coverage and extended diagnostics | Proposed Q2 and Q3 short PR checks and longer scheduled runs | Scenario reports, source coverage, expanded race tests, bounded Memcheck and additional fuzzing campaigns | Review advisory results before requiring stable correctness checks |
| Build cost | Full native tier | Clean uncached frontend/header budgets and detailed traces | Preserve current required budgets |
| Hardware/performance | Scheduled and explicit runs on controlled devices | Backend/device tests, frame/audio budgets, benchmark repetitions | Report until calibrated; release candidate acceptance for declared devices |
| Release acceptance | Candidate/tag | Locked build, relocated installed SDK, package verification, symbols, smoke journeys and notices | Required before publication |

The hardware/performance lane is implemented as the nightly `performance`
workflow ([Runtime profiling](../development/runtime-profiling.md)). It records
report-only timings and traces on GitHub-hosted runners and on opt-in
self-hosted device lanes. The hosted macOS lane runs the RHI and renderer GPU
scenarios on a declared paravirtual GPU for nightly correctness, not hardware
timing. Device lanes declare a physical GPU class and identity and admit only
scheduled or dispatched `main` runs through a runner-side hook. Base/head repetitions and calibrated timing
gates remain proposed; the guide describes the calibration that comes first.

Documentation-only exemptions remain the existing conservative allowlist. Unknown
paths, malformed comparisons, policy/toolchain changes and mixed changes require
native validation in the applicable tier. Preserve deleted/renamed source paths in classification. Do not add
module-level change filtering until the dependency closure, public headers,
generated inputs and SDK tests are demonstrably covered by routing regressions.
Local changed-file checks are an explicit convenience only.

Stable required status names remain available on every event. The final gate
requires successful classification and exactly the expected outcomes; unexpected
skip, cancellation, missing report or empty required suite fails. A legitimate
docs-only skip is recorded with its reason. Scheduled failures create a visible
failure and an owned investigation; they cannot silently turn the PR gate green.
The former `main` merge queue is retired.

Separate configure, build, test, analysis and report steps to retain readable
logs. Collect independent findings and cancel superseded PR runs. Follow the
[batch early-stop policy](../development/continuous-integration.md#stop-a-failed-batch-early)
for rejected candidates. Set per-job and per-test timeouts. Retry only
identified transient infrastructure steps, never a correctness failure merely to
obtain a green result. Record first failures and all attempts when investigating
flakiness. Quarantine needs a narrow test ID, owner, issue and expiry; required
acceptance journeys cannot be replaced by permanent quarantine.

### CI reliability review

**Proposal, 26 December 2026.** Keep the two-stage pipeline. First make
the decision to admit a change to `develop` dependable. Then move two
recurring diagnostics earlier and measure how much repeated work the fallback
schedule creates. Preserve full qualification of the frozen candidate,
the protected promotion credential and the exact fast-forward lease.
The [CI guide](../development/continuous-integration.md) owns live procedures.

#### What failed and where

At `develop` `afaf9a20e`, 39 first-parent merges followed `main` `8de1a98f6`.
The [November repair](../development/continuous-integration.md#trace-a-repair-across-batches)
already showed a merge after a failed **Develop health** check. On 26 December
the effective `develop` ruleset still required only **Ubuntu Clang**,
**Host tooling (ludus_tools) unit tests** and **Public API documentation**.
The check ran, but its result was advisory. A passing batch alone cannot
activate a branch rule.

The clearest example starts with [#4149](https://github.com/The-Ludus-Project/Ludus/pull/4149).
The 64-bit Linux compile accepted a `uint32` index in a Qt list initializer.
Five successive scheduled captures failed in **wiki / Build or reuse browser
editor**, all at `apps/editor/src/world_terrain_layers.cpp:206` with the same
narrowing diagnostic for 32-bit `qsizetype`. This was an Editor compile
failure inside the wiki workflow. Retrying Pages or increasing the separate
browser packaging timeout would leave it intact.

| Scheduled run and failing job | Frozen candidate | Job ended, UTC |
| --- | --- | --- |
| [51815239532](https://github.com/The-Ludus-Project/Ludus/actions/runs/51815239532/job/160189567809) | `14b94695e` | Dec 25 16:57 |
| [51851525850](https://github.com/The-Ludus-Project/Ludus/actions/runs/51851525850/job/160305508087) | `84abb3bc4` | Dec 25 22:05 |
| [51879492022](https://github.com/The-Ludus-Project/Ludus/actions/runs/51879492022/job/160395460317) | `32daec853` | Dec 26 02:10 |
| [51922793372](https://github.com/The-Ludus-Project/Ludus/actions/runs/51922793372/job/160534025145) | `62e79cf24` | Dec 26 08:57 |
| [51966794727](https://github.com/The-Ludus-Project/Ludus/actions/runs/51966794727/job/160672583612) | `75ef382d2` | Dec 26 15:43 |

All 23 PRs in `git log --first-parent 8de1a98f6..75ef382d2` had a failed
**Develop health** check on the last PR commit before merge. For each PR,
compare the latest completed check of that name in the head's status rollup
with GitHub `mergedAt`, excluding later reruns. The checks span several red
batches. For example, [#4189](https://github.com/The-Ludus-Project/Ludus/pull/4189)
reported run 51851525850 before merge. Its changed completion behavior also
exposed a stale Editor test expectation in later candidates. The 23 results
measure exposure to an existing failure. They do not assign 23 defects or
establish that a stricter rule would have saved five entire runs.

[Repair #4234](https://github.com/The-Ludus-Project/Ludus/pull/4234) converted
the index and [passed the branch build](https://github.com/The-Ludus-Project/Ludus/actions/runs/51977296369/job/160705498620).
A local Clang 23.1.3 syntax replay isolated each candidate's index expression
using unsigned int, target size and signed pointer difference types. All five
failed for `wasm32` and passed for `x86_64-linux-gnu`. The expression at
`ad9ffe096` passed both. Only the hosted build exercised Qt.
[PR #4237](https://github.com/The-Ludus-Project/Ludus/pull/4237) addressed
the Editor expectation, shader probe and timeout pressure. The suspected
navigation timing race remains a hypothesis. [PR #4238](https://github.com/The-Ludus-Project/Ludus/pull/4238)
covered a disconnected watcher read. Verify trusted workflow changes on
a subsequent candidate after promotion.

#### Count results at the right boundary

The following samples use UTC and the latest recorded conclusion at review
time. Reruns can change it. Keep superseded and interrupted work visible.

| Sample | Observed results | Interpretation |
| --- | --- | --- |
| 100 `ci.yml` pull-request runs, [51700121222](https://github.com/The-Ludus-Project/Ludus/actions/runs/51700121222) through [52011749939](https://github.com/The-Ludus-Project/Ludus/actions/runs/52011749939), Dec 25–26 | 69 success, 13 failure, 17 cancelled, one active. Successful runs took 32.3 min median and 60.9 min p95 from creation to last update. | These are workflow runs. Multiple pushes can belong to one PR. Separate health, SDK and API checks and review time are outside this clock. |
| 100 `batch-ci.yml` runs, [48943636724](https://github.com/The-Ludus-Project/Ludus/actions/runs/48943636724) through [51999880000](https://github.com/The-Ludus-Project/Ludus/actions/runs/51999880000), Dec 12–26 | 86 cancelled, 11 failure, two success, one active | Includes deliberate cancellations of empty ticks, early stops, capacity loss and reruns. A workflow success count cannot measure delivery. |
| Last 30 completed coordinator runs in that sample, 51206300424 through 51998828481 | 26 first attempts had a non-skipped suite job. 20 had an independent failure, including 15 runs ultimately marked cancelled. Three runs promoted across all attempts. | Windows Editor failed in 10 first attempts, Windows Editor ASan in eight, wiki browser Editor in seven and macOS ASan/UBSan in six. Multiple jobs can expose one regression. |

To repeat the count, list runs in creation order with `gh run list` and
filter PRs by event. Use nearest-rank percentiles. For each coordinator,
page through `actions/runs/{run_id}/jobs?filter=all&per_page=100` until
`total_count` is accounted for. Group by run and attempt. Count a run once
per failing job name using `batch_ci.stopping_suite_jobs` on attempt one,
excluding the Ubuntu aggregate. This lower bound omits cancelled jobs whose
timeouts require annotations. Count a promotion by successful **Promote
validated candidate** across attempts. Recover the candidate from the
trusted capture log. The coordinator's head SHA identifies its workflow
revision.

Five of the 13 failed PR runs reported the same
`LuslcTests.test_repository_sources_are_formatted` failure in the quick tests
([first example](https://github.com/The-Ludus-Project/Ludus/actions/runs/51745044193/job/159970635341),
[last example](https://github.com/The-Ludus-Project/Ludus/actions/runs/52005089525/job/160795187762)).
A shared test name alone cannot establish a flaky test. Preserve the full
check and give authors its diagnostic before they wait for the Editor.

#### One interpretation of batch evidence

In [51769428058](https://github.com/The-Ludus-Project/Ludus/actions/runs/51769428058)
the first attempt lost the macOS native job to runner availability. The
Ubuntu aggregate failed and promotion was skipped. Replaying those three
job records at `afaf9a20e` with the acquisition loss identified gave no
independent failure in `batch_ci.stopping_suite_jobs`, no new health in
`develop_health.classify_batch`, and **Rejected** in
`batch_outcome.render_report`. The report counts the failed aggregate.
Attempt two [promoted](https://github.com/The-Ludus-Project/Ludus/actions/runs/51769428058/job/160776922225)
`8de1a98f6`, then [publication failed](https://github.com/The-Ludus-Project/Ludus/actions/runs/51769428058/job/160777165371)
after the artifact expired. [#4246](https://github.com/The-Ludus-Project/Ludus/pull/4246)
extends retention for future uploads.

The [report and recovery guide](../development/continuous-integration.md#read-the-batch-outcome-report)
describes the shared classifier, its consumer policies and the read-only record.

Before switching consumers, we replayed 20 distinct captures from
51486659444 through 52022263836 and both reruns against `5586f8b8a`.
`scripts/python/fixtures/batch_outcome/comparison.json` retains the capture
hashes, relevant jobs and annotations, and the previous decisions. Runner
names are anonymized. Successful and skipped jobs unrelated to the comparison
are omitted. These are the differences we reviewed.

| Attempts | Explanation |
| --- | --- |
| 51769428058 and 51655871011, attempt one | The hosted macOS job never acquired a runner. Ubuntu Clang was the only failed gate. Both reports change from rejected to incomplete. The same two jobs qualify for retry. Both second attempts promoted, and only 51769428058 failed publication. |
| 51670749729 and 51523075164 | Interrupted runs with a failed aggregate and no independent failure were reported as rejected. Neither establishes health or qualifies for retry. |
| 51966794727 and 51879492022, browser compile-and-package, and 51542077862, playable web samples | The watcher and running starter missed a cancelled job whose failure annotation confirmed an execution timeout. The shared list includes that job. Each run already had another independent failure. |
| All captures | Dependent Ubuntu Clang failures remain visible in the job records and no longer appear as separate repair targets or first failures. All 16 rejected candidates retain every independent health failure. The other four first attempts preserve prior health. |

#### Admission and scheduling

**Develop health** reads a running failure when evaluated. The automatic
refresh of existing PRs runs on batch completion. A previously green PR
can therefore stay green while later failures accumulate. Refresh only
the health job when the first independent failure appears, the failing
set changes or validation recovers. Use a trusted coordinator signal and
the existing re-evaluation workflow. Coalesce by run, attempt and sorted
failure set, re-read current health and PR head before acting, and reconcile
busy or missed checks at completion. Never execute PR code in the writer.
Until a fresh check is visible, the maintainer verifies the current state
before merge. Refresh is asynchronous and cannot make a merge atomic.

Keep the [existing exceptions and evidence rules](../development/continuous-integration.md#develop-health).
Preserve separate repairs for independent failures. Test a wiki failure
against a docs-only PR, a new head after evidence and a changed failure set
during repair. After a green batch and a successful repair rehearsal, the
branch administrator can require the fourth check. Verify effective rules
and mergeability on real PRs. On a false lockout restore the prior three
required checks and manual review of health while repairing the gate.

The starter checks merged repair declarations. Scheduled
`batch_ci.snapshot` checks ancestry, previous attempts and runner retry
deferral, but a new SHA can still repeat a known failure. Compare both
decisions in the summary first. Model deferring at most one scheduled
tick per unresolved failure set with a two-hour expiry from first deferral.
At the next opportunity after expiry, allow the normal fallback. Never
reset expiry on each push. A declared repair, unavailable state or manual
request retains the existing path. A simulated deferral cannot advance
the attempt marker. Measure hidden new failures and oldest waiting change
alongside runner savings. Sparse ticks can make the actual delay much
longer than the expiry. Leave scheduling unchanged during the trial.

#### Scheduled capture replay

**Keep the schedule unchanged.** The [offline replay](../development/continuous-integration.md#replay-scheduled-captures-without-starting-a-batch)
for [#4271](https://github.com/The-Ludus-Project/Ludus/issues/4271) compared
20 captures, including 11 scheduled runs, from December 24 to 26, 2026.
The proposed delay would have hidden actionable failures. For example,
[the Linux Editor job](https://github.com/The-Ludus-Project/Ludus/actions/runs/51922793372/job/160534124868)
reported assertions in `code_document_tests.cpp:1405–1406` independently
of the recurring WebAssembly compiler error. The next retained capture was
6 h 39 min later. A two-hour expiry cannot create a scheduler event.

| Scheduled run | Starter on observed history | Capture guards | One-tick model | New failing jobs hidden |
| --- | --- | --- | --- | ---: |
| 51815239532 | Start | Capture | Keep after both declarations for 51759136919 | 0 |
| 51851525850 | Wait | Capture | Defer until the next opportunity, 4 h 10 min later | 0 |
| 51879492022 | Wait | Capture | Keep after expiry | 0 |
| 51922793372 | Wait | Capture | Defer until the next opportunity, 6 h 39 min later | 5 |
| 51966794727 | Wait | Capture | Keep after expiry | 0 |

Across all 20 captures the model also deferred
[51486659444](https://github.com/The-Ludus-Project/Ludus/actions/runs/51486659444)
and [51549028567](https://github.com/The-Ludus-Project/Ludus/actions/runs/51549028567).
Those two would have hidden [shader target failures](https://github.com/The-Ludus-Project/Ludus/actions/runs/51486659444/job/159112371287)
and [a build-time budget failure](https://github.com/The-Ludus-Project/Ludus/actions/runs/51549028567/job/159335860844).
The four omitted runs reported 15 independent failed jobs. Eight were
absent from the preceding failure set in the model. Multiple jobs can
share a cause. Their absence from a later report cannot prove a repair.

- **Runner cost.** The omitted first attempts consumed 4,690.85 known
  suite runner minutes. Three job durations are unknown. This is gross
  work removed in the replay. Queueing, coordinator work, retries,
  replacement work and billing multipliers receive no savings credit.
- **Wait.** Of 105 new merges, 23 waited longer for their first capture.
  Nearest-rank p95 rose from 6 h 04 min to 10 h 14 min. Exclude 60 changes
  already present in the preceding capture from both first-wait samples.
  Across the 122 merges with observed promotion, p95 merge-to-promotion
  was 45 h 14 min. The other 43 had no observed promotion. Counterfactual
  promotion p95 is unknown because later repairs and queue times could
  change. The model holds later opportunities and merges fixed to isolate
  capture delay. It cannot show equivalent delivery time.

**Partial repair control.** [#4251](https://github.com/The-Ludus-Project/Ludus/pull/4251)
merged at 22:38 UTC after the Linux Editor and macOS sanitizer found the
same tab-count assertion in [51999880000](https://github.com/The-Ludus-Project/Ludus/actions/runs/51999880000).
Only Linux was declared. The [third sanitizer shard](https://github.com/The-Ludus-Project/Ludus/actions/runs/51999880000/job/160777754484)
failed at 22:46, after that merge. At 23:06 the starter would still wait
for macOS and that shard. Scheduled capture 52022263836 preserved independent
checks of [Linux](https://github.com/The-Ludus-Project/Ludus/actions/runs/52022263836/job/160850046492),
[macOS](https://github.com/The-Ludus-Project/Ludus/actions/runs/52022263836/job/160850046108)
and [the shard](https://github.com/The-Ludus-Project/Ludus/actions/runs/52022263836/job/160850046607).
All three passed. Other jobs rejected the candidate.

**Reproduction and limits.** Join the comparison fixture above to
`scripts/python/fixtures/batch_outcome/schedule.json` by run and attempt.
The latter records the preceding rejection, workflow events and attempt
update times, plus first-parent merges from `3db8efa78..cd57ea871`.
Match each commit to its GitHub PR merge SHA and use `mergedAt`, the
last edit after merge, and parsed `Batch-Fix` lines. A later edit makes
historical declarations unknown for that interval, including the starter
decision at 51999880000. Only completed attempts available by capture job
completion enter the comparison. A later rerun cannot clear an earlier red
result. Use the full paginated attempt-one job lists with
`batch_telemetry.job_records` and `batch_ci.is_suite_job` for runtime totals.
Reconcile independent failures with the comparison fixture before reducing
the lists. This uses today's rules on historical inputs. For example, the
current capacity guard would hold 51670749729 for 51655871011. The model
credits no additional savings for that existing guard.

#### Reliability backlog and decision criteria

The two P1 investigations can proceed independently. Use the
[Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1) for
live priority and status. These are proposed acceptance targets.

| Work and owner | Decision after measurement |
| --- | --- |
| [#4267 Required health](https://github.com/The-Ludus-Project/Ludus/issues/4267) · CI and branch administrator | Audit provider and context drift. Target zero ordinary merges with a known red decision, zero false blocks in replay and p95 under five minutes from a changed failure set to refreshed results. Measure unknown and stale results separately. |
| [#4268 Consistent outcomes](https://github.com/The-Ludus-Project/Ludus/issues/4268) · CI | Compare old and new results over 20 captures. Require every difference explained, no capacity-only rejection and no lost independent failure. Disable the new report on disagreement before switching any decisions. |
| [#4269 WebAssembly pilot](https://github.com/The-Ludus-Project/Ludus/issues/4269) · Editor and web | Try real changed translation units with the pinned Qt kit. Require the #4149 failure and #4234 pass. Report missing generated inputs and uncovered header edits explicitly. |
| [#4270 Earlier LUSL feedback](https://github.com/The-Ludus-Project/Ludus/issues/4270) · shader tooling | Reuse the candidate compiler, formatter rules and repository test. Compare paths and diagnostics with the full test. **Decision:** [keep the CI check](#early-lusl-formatting-results). Review enforcement separately. |
| [#4271 Scheduled repeat study](https://github.com/The-Ludus-Project/Ludus/issues/4271) · CI | Replay 20 captures. Reject deferral if it delays a newly actionable failure or worsens p95 merge-to-promotion. Count saved runner minutes only for jobs actually avoided in the model. |

For each PR pilot, collect at least 20 applicable runs over at least two
weeks. Compare matched changes and cache states. Target p95 added PR wall
time under two minutes and at most five additional runner minutes per
applicable PR. Report time to first actionable diagnostic, queue delay,
missed failures and false alarms. Remove an over-budget check from the PR
path. Keep all full batch tests and require a separate review to make a
pilot blocking.

For delivery time, extend [#1356](https://github.com/The-Ludus-Project/Ludus/issues/1356)
with first-parent PR merge times through first capture and eventual
promotion. Count carried changes once, show still-waiting age separately
and leave missing merge times unknown. Keep the one-off Slang oracle
investigation in [#3548](https://github.com/The-Ludus-Project/Ludus/issues/3548)
and the offline sanitizer ordering trial in [#2530](https://github.com/The-Ludus-Project/Ludus/issues/2530).
Neither warrants a broader retry or a smaller test inventory.

#### Early LUSL formatting results

**Keep the check in the Editor job, and keep it advisory for now.** For
[#4270](https://github.com/The-Ludus-Project/Ludus/issues/4270), it agreed
with the full test in every hosted comparison and stayed within the cost
targets. Authors have not yet acted on the warning before the job ended, so
the time saved below is available but not realized.

The [recorded jobs](../development/evidence/lusl-early-format.csv) are the 217
integration **Editor, shader worker and unit tests** jobs with this step in
completed runs created from 2026-12-27 21:17 through 2026-12-29 15:36 UTC. Four
stopped before the step. A PR is *applicable* when it changes LUSL sources,
styles or templates, `tools/luslc` or `modules/tooling/shader_language`. p95
is nearest rank. The CSV gives seconds: `wait` before the job starts, `early_at`
and `full_at` from job start, `build` and `check` as durations.

| Measurement | Applicable | All |
| --- | ---: | ---: |
| Jobs that ran the check / PRs | 80 / 28 | 213 / 112 |
| Compared with the full `luslc_tests` result / PRs | 66 / 28 | 188 / 112 |
| Both passed / both failed | 60 / 6 | 182 / 6 |
| Missed failures / false alarms | 0 / 0 | 0 / 0 |
| Queue delay before the job, median / p95 | 22 min / 121 min | 23 min / 118 min |
| Job start to early result, median / p95 | 137 s / 171 s | 138 s / 179 s |
| Job start to full result, median / p95 | 35.6 min / 51.1 min | 33.6 min / 51.1 min |
| Compiler build and check, median / p95 / maximum | 2.0 s / 7.8 s / 12.7 s | 1.7 s / 7.5 s / 28.6 s |
| Total runner time in the step | 4.3 min | 10.0 min |

The step time is an upper bound on added wall time, because the full build
reuses the compiler. The check alone took at most 0.56 s. The jobs restore the
compiler cache. A cold local build and check took 10.2 s on four cores after
`./init.sh`, and an unchanged repeat took 0.4 s.

**Failures.** Nine jobs from seven PRs failed the early check. Six also reached
the full test, which named the same files 26 to 52 minutes later (median 35).

| PR and job | Early result (s) | Full result (s) | Job outcome |
| --- | ---: | ---: | --- |
| #4374 [161442621969](https://github.com/The-Ludus-Project/Ludus/actions/runs/52198949301/job/161442621969) | 121 | 2329 | Formatting only |
| #4417 [161583489231](https://github.com/The-Ludus-Project/Ludus/actions/runs/52250936840/job/161583489231) | 130 | 3223 | Formatting only |
| #4389 [161613906459](https://github.com/The-Ludus-Project/Ludus/actions/runs/52259494207/job/161613906459) | 145 | — | Superseded by a push |
| #4389 [161628781947](https://github.com/The-Ludus-Project/Ludus/actions/runs/52262689445/job/161628781947) | 132 | 2338 | Formatting only |
| #4429 [161650165253](https://github.com/The-Ludus-Project/Ludus/actions/runs/52271402546/job/161650165253) | 125 | 2090 | Formatting only |
| #4447 [162021043283](https://github.com/The-Ludus-Project/Ludus/actions/runs/52378081829/job/162021043283) | 164 | — | Editor compile error |
| #4465 [162115478517](https://github.com/The-Ludus-Project/Ludus/actions/runs/52408751180/job/162115478517) | 169 | — | Superseded by a push |
| #4465 [162118397818](https://github.com/The-Ludus-Project/Ludus/actions/runs/52409569591/job/162118397818) | 194 | 2074 | Formatting only |
| #4473 [162262964024](https://github.com/The-Ludus-Project/Ludus/actions/runs/52452811664/job/162262964024) | 135 | 1677 | Formatting only |

**The warning is easy to miss.** No PR received a repairing push while its
failing job was still running. #4389 and #4465 each received a push about two
minutes after the warning, and the new head failed on the same file. An
advisory step leaves the job without a failed status until the full test runs.

**Enforcement needs its own review.** Failing the job at this step would have
reported the error in its status and released about 4.5 hours of runner time
over the nine jobs. It would also have hidden the unrelated compile error in
#4447 until the next push. Compare that loss with the time saved before
removing `continue-on-error`. The full test stays required in either case.

**Limits.** The hosted window covers two days, not the two weeks set above. The
[earlier replay](https://github.com/The-Ludus-Project/Ludus/pull/4331) of 26 jobs
from December 11 to 27 found the same agreement but estimated its times. The 14
applicable jobs without a full result are 13 cancelled jobs and #4447, and they
are not counted as agreement. Applicability uses each PR's complete file list,
not the files in each push.

#### Linux sanitizer ordering replay

**Keep the current order.** In [#2530](https://github.com/The-Ludus-Project/Ludus/issues/2530),
the only deterministic failure would have surfaced **98.37 s later**.
A timing-sensitive failure moved **64.16 s earlier** under the assumption
that it still occurred. Neither failing test had failed before in this
sample. There is no evidence here that prior failures predict the next
one. Revisit a live trial only if independent later candidates show
recurring deterministic failures and a consistent reduction in time to
the first failure without delaying completion.

The [recorded starts and results](../development/evidence/sanitizer-shard-3.csv)
cover Linux **ASan and UBSan (3/4)** in the batch runs created from
2026-12-26 00:00 through 2026-12-27 16:00 UTC. Two runs in the window
([51998828481](https://github.com/The-Ludus-Project/Ludus/actions/runs/51998828481)
and [52044911801](https://github.com/The-Ludus-Project/Ludus/actions/runs/52044911801))
had no such job. The other eight are below. Counts include skips. Hosted
time is CTest's reported real time for the shard. Modeled time sums the
printed per-test seconds in either order. Both exclude build time and
the separate sanitizer controls.

| Shard job | Candidate | Results / roster | Skips | Outcome | Hosted (s) | Modeled, both orders (s) |
| --- | --- | ---: | ---: | --- | ---: | ---: |
| [160395556672](https://github.com/The-Ludus-Project/Ludus/actions/runs/51879492022/job/160395556672) | `32daec853` | 181 / 181 | 30 | Pass, initial history | 3972.28 | 3972.26 |
| [160534124977](https://github.com/The-Ludus-Project/Ludus/actions/runs/51922793372/job/160534124977) | `62e79cf24` | 184 / 184 | 35 | Pass | 5513.05 | 5513.02 |
| [160672680582](https://github.com/The-Ludus-Project/Ludus/actions/runs/51966794727/job/160672680582) | `75ef382d2` | 116 / 184 | 22 | Interrupted | — | — |
| [160777754484](https://github.com/The-Ludus-Project/Ludus/actions/runs/51999880000/job/160777754484) | `05da36b8b` | 183 / 183 | 32 | Editor failure | 5139.32 | 5139.23 |
| [160850046607](https://github.com/The-Ludus-Project/Ludus/actions/runs/52022263836/job/160850046607) | `cd57ea871` | 184 / 184 | 36 | Pass | 5351.89 | 5351.82 |
| [161017426763](https://github.com/The-Ludus-Project/Ludus/actions/runs/52074660303/job/161017426763) | `7e078f462` | 144 / 184 | 35 | Interrupted | — | — |
| [161086109417](https://github.com/The-Ludus-Project/Ludus/actions/runs/52087983308/job/161086109417) | `ef0743046` | 184 / 184 | 36 | Mip failure | 5463.89 | 5463.83 |
| [161199959033](https://github.com/The-Ludus-Project/Ludus/actions/runs/52131622607/job/161199959033) | `0791667b9` | 72 / 185 | 12 | Interrupted | — | — |

Measure from the first shard test start through the first **Failed**
result. Hosted intervals use the log timestamps. Modeled intervals include
the failing test's full duration. All passing controls finish without a
failure in both orders.

| First failure | Hosted (s) | Recorded order, position / modeled s | Trial, position / modeled s | Trial minus recorded (s) |
| --- | ---: | ---: | ---: | ---: |
| `ludus_editor_reference_measurements` | 5040.34 | 179 / 5040.27 | 182 / 5138.64 | +98.37 |
| `ludus_rhi_mip_streaming_consumer` | 65.78 | 41 / 65.77 | 32 / 1.61 | −64.16 |

The [Detector tab regression](https://github.com/The-Ludus-Project/Ludus/pull/4251)
expected six tabs and got seven. The test was new to this shard's history,
so the trial put it late. The [mip resource lifetime race](https://github.com/The-Ludus-Project/Ludus/pull/4302)
had three earlier passes in complete jobs with a median of 0.20 s.
Its low cost explains the apparent gain. Changing order could change
whether the race manifests at all. Neither failure recurs in a later
complete job in this sample.

**Missing observations.** The three cancelled jobs stopped with CTest
IDs 467, 579 and 291 in flight respectively. Their results and the next
67, 39 and 112 tests are unknown. No failure was observed in those
prefixes. The first two include a passing mip test. The last reached
neither failing test. Exclude interrupted jobs from both history and
replay. Filling a suffix from another revision could invent a result or
even a test assignment.

**Reproduce offline.** In each linked log, use only the
`--tests-from-file` invocation. Pair each `Start` with its result by
CTest ID, retaining the full name, status and seconds in start order.
The CSV marks the final unmatched starts as `Interrupted`. Use the
denominator on result lines for the actual roster. For example,
`62e79cf24` selected 182 names and CTest added two audio fixture setups.

The [workflow](https://github.com/The-Ludus-Project/Ludus/blob/ef0743046821bbd17833205e5b8d844dbd128c18/.github/workflows/ci.yml#L1220-L1224)
runs four shards on separate runners. Within this shard the
[Linux preset](https://github.com/The-Ludus-Project/Ludus/blob/ef0743046821bbd17833205e5b8d844dbd128c18/CMakePresets.json#L311-L316)
uses one CTest worker. Starts and results alternate in registration order.
Keep all `ludus_audio_` positions fixed to preserve the
[fixture pairs](https://github.com/The-Ludus-Project/Ludus/blob/ef0743046821bbd17833205e5b8d844dbd128c18/apps/audio_content_demo/CMakeLists.txt#L8-L48).
Serial execution preserves exclusive access, including the Editor lock.
Each order runs every entry, including skips, to completion. The modeled
completion delta is therefore zero by construction. It cannot predict
cache effects, runner contention or hosted savings.

Rank other names by most earlier failures, then shortest median earlier
duration, then registration ID. Names without history follow measured
names. Learn by exact name only from earlier complete jobs that finished
before the next candidate ran. Skips consume time but supply no history.
Run this Python 3 example from the repository root. Each output pair gives
the first failure (position and seconds, or `None`) and total seconds,
first for recorded order and then for the trial.

```python
import csv
from collections import defaultdict
from decimal import Decimal
from itertools import groupby
from statistics import median


def replay(order):
    elapsed = Decimal(0)
    first = None
    for position, row in enumerate(order, 1):
        elapsed += Decimal(row["seconds"])
        if row["result"] == "Failed" and first is None:
            first = (position, elapsed)
    return first, elapsed


def priority(row):
    samples = history.get(row["name"], [])
    failures = sum(s["result"] == "Failed" for s in samples)
    cost = median(Decimal(s["seconds"]) for s in samples) if samples else Decimal("Infinity")
    return -failures, cost, int(row["ctest_id"])


# Expected CTest totals for complete jobs only, in capture order.
complete = {160395556672: 181, 160534124977: 184, 160777754484: 183,
            160850046607: 184, 161086109417: 184}
history = defaultdict(list)
with open("docs/development/evidence/sanitizer-shard-3.csv", newline="") as source:
    for job, records in groupby(csv.DictReader(source), key=lambda r: r["job"]):
        rows = list(records)
        if int(job) not in complete:
            continue
        if len(rows) != complete.pop(int(job)) or len({r["name"] for r in rows}) != len(rows):
            raise ValueError(f"Check the roster for {job}")
        movable = [r for r in rows if not r["name"].startswith("ludus_audio_")]
        ranked = iter(sorted(movable, key=priority))
        trial = [r if r["name"].startswith("ludus_audio_") else next(ranked) for r in rows]
        print(job, replay(rows), replay(trial))
        for row in rows:
            if row["result"] != "Skipped":
                history[row["name"]].append(row)
if complete:
    raise ValueError(f"Missing jobs: {list(complete)}")
```

## 5. Correctness tools and rollout

### Static analysis

Use the existing pinned clang-tidy and compilation database as the default.
Start with `clang-analyzer-core.*`, `clang-analyzer-cplusplus.*` and
`clang-analyzer-unix.*`, alongside existing rules. Exclude experimental checkers.
Add individual concurrency/CERT checks only after reviewing relevance and noise;
avoid enabling every coding-guideline family against the engine's explicit-error
and ownership conventions. Compiler errors and malformed inputs always fail.

Discover source entries from all first-party roots, including `.c`, `.m` and
`.mm` where compiled. Deduplicate identical compile commands, but analyze distinct
configuration/define variants when their contracts differ. Vendor/generated
sources are excluded by declared ownership, not by broad filename patterns.
Report expected and analyzed translation units; a required nonempty scope with
zero analyzed units or an unexplained omission fails. Build generated inputs
before analysis. Keep deterministic sharding and bounded process concurrency.

Baseline findings are reviewed, fixed or narrowly suppressed with an explanation
and owner. No repository-wide suppression and no auto-baseline regeneration.
Promotion requires a full supported-platform scan and manageable false-positive
rate. CodeChecker is an optional report adapter if HTML paths/differential
triage justify maintenance; it is not a second mandatory analyzer. CodeQL may
provide a later security-focused lane with explicit build extraction and
availability/licensing checks. Cppcheck/commercial tools require evidence of
additional actionable defects before becoming permanent lanes.

### Dynamic analysis

Build the executed code with the selected sanitizer, including testable private
implementation copies and relevant in-tree dependencies. The combined batch runs
ASan/UBSan. Enforce `-fno-sanitize-recover=undefined` or an equivalent tested
runtime policy; set symbolizer discovery explicitly. Check negative controls in
isolated expected-failure processes: known bounds/UB/race defects must fail with
the expected diagnostic. An expected-failure child must not become a normal
passing sanitizer finding. Do not count sanitizer startup failure as clean.

TSan stays a separate build tree, incompatible with ASan. Expand workloads to
logging publication/shutdown, trace capture, audio worker ownership and host
reload/retirement as supported. Stress barriers, cancellation, allocation
failure, shutdown and repeated construction, with reproducible seeds. TSan
does not prove deadlock freedom or timing deadlines; add bounded progress tests.

Use Valgrind Memcheck for selected headless unsanitized Linux Debug executables,
initially scheduled. Enable origins and definite/indirect leak failures, set an
error exit code and preserve XML/text reports. Use narrow reviewed suppressions
for external libraries; do not hide all reachable/leaked allocations globally.
Bound workload and runtime; driver/GPU tests need separate validation. Custom
suballocators need appropriate Memcheck/ASan annotations before claiming
per-allocation coverage. MemorySanitizer is deferred until an instrumented
dependency toolchain can be maintained; an uninstrumented dependency is not a
clean uninitialized-read result.

### Fuzzing, properties and coverage

Prioritize byte-input boundaries: parsers, codecs, network packets, content
headers and migration/configuration payloads. Harnesses call production code
with sanitizer and coverage instrumentation; sanitizing only the harness is
insufficient. Make inputs bounded, deterministic and headless. Check semantic
properties such as round-trip behavior, unchanged output on failure and bounded
work; avoid a duplicated implementation used as its own oracle.

For Q3, measure short seeded campaigns separately from longer scheduled runs.
Keep small reviewed seed corpora in tests; store grown corpora in CI artifacts.
Always replay known regressions in ordinary tests. Preserve input, seed,
executable identity, sanitizer config and minimized reproducer. Minimize against
the same failure signature with a time limit; a failed minimization still saves
the original. Harnesses may have Catch2-style test exceptions; engine code
retains its exception-free build boundary.

Add Clang source coverage with `-fprofile-instr-generate -fcoverage-mapping` in
a distinct profile, never by feeding current gcov `--coverage` output into
`llvm-profdata`. Use unique `%p`/`%m` raw-profile names for concurrent processes;
merge profiles and all participating binaries with matching LLVM tools. Report
source, branch and template coverage by module; exclude only declared vendor,
generated and intentionally unexecuted platform sources. Missing profiles,
failed tests and incompatible binaries are errors, not zero or full coverage.
Publish HTML and LCOV; begin advisory, then use meaningful changed-code/branch
requirements for mature tested modules with a documented exception mechanism.
Coverage measures execution, not correctness. No arbitrary global 90% target.

### Scenario coverage and reproducibility

The [benchmark scene roadmap](../development/benchmark-scenes.md) records
reference scene candidates, suite coverage, initial priorities and the workflow
for adding reproducible Ludus cases. Its candidate status does not enable new CI
gates or establish implementation/performance evidence.

Thanks to Matthew Jack, *Code Coverage for QA*, GPG8 section 4.8, for linking
high-level testing to named expected execution points. Add scenario evidence
beside compiler coverage; see the
[review and departures](engineering-quality-gems-review.md#code-coverage-for-qa).
Reuse existing test/host observations and IDs before introducing runtime markers.
Each owned scenario declares its input/content version, applicable capabilities,
expected checkpoints and observable invariants. The result records expected,
observed, missing and unexpected IDs, independent of test-framework exit status.
An event says a path was reached; the invariant proves its required outcome.

| Scenario | Example required evidence |
| --- | --- |
| Project setup/repair | Presets selectable; correct SDK admitted; stale cache repaired; custom settings preserved; real consumer executes |
| Gameplay reload | Candidate staged; old generation quiesced; new state committed or rejected; retired code/resources released |
| Content persistence | Candidate write completes; atomic publication occurs; failure preserves previous readable revision |
| Audio lifetime | Voice completes/cancels; stream worker retires; callback stays within the supported allocation/progress contract |
| Rendering/package | Declared backend selected; expected pixels/frame produced; executed bytes match the accepted package |

Expectations are reviewed source inputs, never automatically regenerated from
the latest successful observation. Unexpected checkpoints require review; missing
required checkpoints or failed invariants fail the scenario. Merge evidence only
for identical executable/content/scenario identities and report per-run as well
as combined coverage. Partial runs and crashed sessions remain incomplete.
Named checkpoint sets are small and stable across refactoring; no global marker
on every function and no speculative runtime coverage service.

Thanks to Steve Rabin, *The Science of Debugging Games*, GPG4 section 1.1, for
the reproduce/investigate/repair/verify discipline. A seed alone is insufficient:
record initial state, configuration/content digests, input sequence, tick/time
policy and relevant dependency versions. Concurrent/native device work may not
replay identically; record scheduling/device context and failure frequency rather
than promising deterministic replay. Preserve the first failure before retries.
Fixes replay the original case and add adjacent boundary/lifetime cases; bisect
or minimize from a known-good revision before changing unrelated systems.
See the [review](engineering-quality-gems-review.md#the-science-of-debugging-games).

The modern instrumentation mechanics follow LLVM's
[source coverage documentation](https://clang.llvm.org/docs/SourceBasedCodeCoverage.html).
Sanitizer failure semantics follow LLVM's
[UBSan contract](https://clang.llvm.org/docs/UndefinedBehaviorSanitizer.html).

Ruff and actionlint cover host tooling/workflows; introduce selected correctness
rules before formatting churn. ShellCheck can support shell scripts and workflow
steps where applicable. Keep each version pinned and its local invocation simple.

## 6. Headers, build cost and runtime performance

Keep header self-sufficiency probes free of PCH, the foundational include gate,
public/private SDK checks and the current ADR 0005 budgets. Include Cleaner/IWYU
stay advisory; handle umbrella/re-export contracts before removing includes.
An editor suggestion cannot redefine the public include contract.

Build-cost evidence includes toolchain identity, build graph, translation-unit
count, concurrency, cache mode, frontend/backend time, header rankings and
wall time. Compare equivalent clean worktrees at base/head when diagnosing a
regression; never clean a contributor's active build tree for an automatic
editor action. Per-header limits remain blocking; aggregate growth requires
the existing measurement/review process. Track production and test frontend
cost separately as additional diagnostics, without excluding either from the
required complete-graph budget. Reuse `profile-build`/ClangBuildAnalyzer.

Before duplicating full builds across analyzer shards, identify the generated
headers/sources they need. A small CMake analysis-input target can prepare those
dependencies without linking unrelated tests, provided an acceptance test proves
the complete compilation database is analyzable from a clean tree. Keep the
current full-input build until that evidence exists. Add stable CTest capability
and subsystem labels rather than growing handwritten lists of source files and
test executables in YAML. Verify the selected test inventory before execution.

Use FoundationProfiling/Perfetto for frame/scope/flow context; perf/Hotspot on
Linux and Instruments on macOS for sampling and waits, and heaptrack/Instruments
for heap traffic. Keep adapters outside runtime modules. Use optimized Profile
builds with symbols for runtime comparisons; sanitizers and coverage belong in
correctness measurements. RenderDoc covers supported Vulkan/OpenGL targets;
Metal uses Apple tools and backend validation. Software rendering does not
establish GPU timing or real-device correctness.

Module-owned scenarios define representative inputs, warmup, deterministic seed,
iterations, repetitions, hardware/OS/compiler identity and workload size. Report
median and tail distributions plus raw samples. Gate deterministic allocation,
capacity and operation-count contracts on ordinary runners. Timing gates need
controlled hardware, base/head repetitions, a minimum practical effect and a
calibrated variability bound. Never fail on a single noisy hosted-runner sample.
Detect bottlenecks and measure before adding Tracy, continuous capture or a new
allocator/profiler; existing architecture owners retain those contracts.

Thanks to Greg Hjelstrom and Byon Garrabrant, *Real-Time Hierarchical Profiling*,
GPG3 section 1.17, for hierarchical calling context, calls/frame and unaccounted
time. Captures report inclusive/exclusive time, call counts and instrumentation
coverage where meaningful, plus capture window and lost/incomplete events.
Never sum inclusive child totals as exclusive work or sum overlapping worker
durations as frame wall time. Correlate scope events with sampling/wait evidence
to distinguish computation, blocking and uninstrumented work. Use the existing
[profiling architecture](profiling-final.md); the
[review](engineering-quality-gems-review.md#real-time-hierarchical-profiling)
does not propose another producer-side tree.

Thanks to Ricky Lung, *Design and Implementation of an In-Game Memory Profiler*,
GPG8 section 4.6, for allocation-origin attribution and separate live/churn
statistics. Memory scenarios report peak/live requested bytes, allocation/free
counts and retained blocks after an explicitly quiescent lifecycle boundary,
along with measured domain coverage. Cross-thread frees retain allocation-origin
ownership. Process-heap traffic and engine-domain traffic are different measures.
Use existing count tests/external tools first; future accounting must follow
[Memory's architecture](memory-profiling.md). Do not implement runtime function
patching or intrusive allocation prefixes from the historical example. See the
[review](engineering-quality-gems-review.md#design-and-implementation-of-an-in-game-memory-profiler).

## 7. Reproducible platform setup, artifacts and caches

Separate host tools from target SDKs and model capabilities explicitly:
host OS/architecture, native/browser compiler, libc++/libstdc++ identity,
sanitizer availability, display/device requirements and backend. Compile-only,
headless execution, real device and packaged acceptance are different evidence.
Required capabilities missing on a designated runner fail preflight; optional
local probes report unavailable with a remedy. Do not silently switch backend.

Use the existing project setup rules: doctor/loading is read-only; explicit
setup/repair verifies selectable configure/build/test presets, compiler, Ninja,
SDK/dependency prefixes, shader tools and IDE CMake preset mode. Actual
`cmake --list-presets` plus a real configure/build/test establishes setup.
Repair owns ignored local settings only, preserves custom preferences and
invalidates stale caches when compiler/SDK identity changes. Never download from
analysis, completion, project load or editor-open. Keep machine paths in ignored
local files. Share this behavior with the installed CLI and Editor backend.

Cache namespaces include host/target, compiler and standard-library identity,
dependency lock/recipe/toolchain digest, flavor, sanitizer, feature/backend and
PCH configuration. Cache dependencies and compiler outputs, not build trees as
an acceptance substitute. Reports name cache mode/hit rate; clean profiles
disable caches. Preserve one writer per compatible cache namespace; failed
build artifacts are not SDK inputs. Fork/PR jobs cannot publish trusted release
caches or run with signing/upload secrets. Treat restored cache content as an
optimization; validate identities and rebuild when uncertain. Do not execute
untrusted contributor code on persistent privileged hardware agents.

Do not run PR-head build scripts through `pull_request_target` with privileged
credentials. Hardware agents use isolated ephemeral environments and read-only
job tokens; trust admission never comes from a file supplied by the PR. GitHub's
[secure-use guidance](https://docs.github.com/en/actions/reference/security/secure-use)
informs these boundaries. No new hosted service is required by this proposal.

Release candidates promote the exact tested artifact, including symbols, build
identity, notices and verification manifests; do not rebuild different bytes at
publication. Release permissions belong only to publication jobs. Pin external
actions to reviewed commits and downloads to verified versions/checksums.
Perform deliberate periodic tool/dependency upgrades with rollback and the same
validation matrix; no unattended major-version drift.

Release evidence requires a clean checkout at the candidate commit. Local dirty
runs record a digest of their relevant source/input snapshot and are explicitly
local evidence; a dirty flag alone is insufficient to reconstruct their bytes.
Capture only an explicitly selected patch/input bundle when it is needed for
reproduction. Keep SDK source-compatibility consumers and gameplay ABI-version
contracts blocking; ABI-diff tools are optional only for a declared supported
binary interface, not a substitute for installed consumer tests.

## 8. Evidence and error-report contract

Q2 proposes the following records under ignored `out/quality/<run>/<lane>/`.

- `run.json`: schema version, revision/dirty state, event and check ID,
  host/target/toolchain identities, UTC start/end, command argv/cwd, declared
  non-secret environment, seed, corpus/workload identity, cache mode and exit
  status. Never dump arbitrary environment variables.
- `results.json`: stable check/test IDs, pass/fail/skip/unavailable/error state,
  applicability and capability reasons, expected/executed counts and durations.
- Original stdout/stderr and tool-native artifacts; JUnit for CTest and
  HTML/LCOV, analyzer paths, symbolized sanitizer reports or fuzz inputs as
  appropriate. SARIF is optional for supported analyzers and GitHub upload;
  local raw reports remain usable without it.
- A short `reproduce.md`: required preset/setup, exact command, seed/input,
  artifact identity and capability prerequisites. The report is data, never
  an executable shell script fetched and run automatically.

Preserve human compiler `path:line:column` diagnostics for editor problem
matchers. Do not parse human prose to decide whether a check passed when a
reliable exit status or structured result exists. A failed check stays failed if
report generation also fails. Missing required evidence fails acceptance even
when the tool process returned zero. Always-upload steps are bounded and do not
hide the primary error; initial limits are 100 MiB per lane and 14-day PR
retention, with explicit larger/longer release-symbol and fuzz-corpus policies.

Crash bundles pair executable and symbols by build ID, with bounded logs,
assertion record, relevant configuration, module/backend versions and replay
input when available. The existing Base emergency path captures only data safe
at failure time; normal logging, allocations, stack symbolization, compression
and upload happen outside it in the helper/postprocessor. No automatic network
reporting or SaaS error SDK in the engine runtime. The macOS Editor's separately
bundled Crashpad handler can submit minidumps to Sentry after user consent;
[diagnostics](../development/diagnostics.md#macos-editor-crash-reporting) owns its
capture, symbols and deployment contract. Dumps may contain proprietary/user
data: capture only needed data and apply access/retention controls before upload.
See the existing assertion, diagnostics, logging and live-reload contracts.

Thanks to J.L. Raza and Peter Iliev Jr., *A More Informative Error Log Generator*,
GPG8 section 4.7, for caller context that helps non-programmers submit useful
reports. Keep the original operation/status/resource IDs alongside stack/module
addresses; a stack is supplementary and cannot replace an explicit error. Helpers
symbolize against the exact build, mark unavailable symbols honestly, and group
recurring failures by check, build and stable signature without deleting first
occurrences. Never block CI on an assertion dialog or perform loader-dependent
stack walking in the emergency path. Existing
[assertion contracts](assertions.md) and
[diagnostics guide](../development/diagnostics.md) remain authoritative; see the
[review](engineering-quality-gems-review.md#a-more-informative-error-log-generator).

### Crash and incident reporting roadmap

The first milestone outcome is a real macOS Editor crash that a maintainer can
open in the team's private Sentry project and trace to first-party source lines.
The [macOS capture implementation](https://github.com/The-Ludus-Project/Ludus/pull/541)
already saves minidumps locally and supports destination-bound consent. The
[native diagnostics guide](../development/diagnostics.md#macos-editor-crash-reporting)
owns setup and symbol handling.

Track progress and acceptance evidence in the
[Crash and incident reporting milestone](https://github.com/The-Ludus-Project/Ludus/milestone/36)
and [Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1).

| Stage | Acceptance | Prerequisites |
| --- | --- | --- |
| [R1 · Verify live Sentry ingestion](https://github.com/The-Ludus-Project/Ludus/issues/2101) | A controlled crash in the Editor reaches the private project after consent. Its original executable and matching dSYM produce a source-level stack. A fresh consent-off profile keeps the report local. | — |
| [R2 · Qualify the distributed Editor](https://github.com/The-Ludus-Project/Ludus/issues/2102) | The packaged app captures on a second Mac. An offline report uploads after relaunch, and pause and destination changes preserve consent and report ownership. | R1 |
| [R3 · Attach crash context](https://github.com/The-Ludus-Project/Ludus/issues/2103) | Add the committed assertion record and bounded log breadcrumbs where available. Define shared metadata and artifact limits. Verify missing, interrupted, and oversized context leaves a usable dump. | R1 |
| [R4 · Report a non-crashing problem](https://github.com/The-Ludus-Project/Ludus/issues/2104) | From a healthy Editor, describe a problem, review included diagnostics, and explicitly submit to a private intake or save a local bundle. Preserve the draft if submission fails. | R3 |
| [R5 · Qualify a standalone app](https://github.com/The-Ludus-Project/Ludus/issues/2105) | An installed-SDK macOS World demo player verifies app-owned capture, consent, and source-level symbolization. A consumer with reporting disabled remains independent of the reporter. | R2, R3 |
| [R6 · Decide the next coverage targets](https://github.com/The-Ludus-Project/Ludus/issues/2106) | Record the Linux, Windows, browser, and hang support gaps and file the next qualified scope against a named user workflow and acceptance fixture. | R5 |
| [R7 · Qualify the Linux Release player](https://github.com/The-Ludus-Project/Ludus/issues/4020) | The World demo player built from the installed Linux x86-64 Release SDK captures locally, submits only after opt-in, and resolves the known caller chain with its retained executable and matching symbols. | R6 |

The [assertion plan](assertions-implementation-plan.md#m5-richer-diagnostics-only-after-their-prerequisites-exist)
owns collector hooks. The [logging plan](logging-review.md#12-staged-migration-and-acceptance-gates)
owns the breadcrumb and log transport contracts. Continuous remote log export
remains a separate logging follow-up. Windows GPU crash analysis is tracked in
[#2004](https://github.com/The-Ludus-Project/Ludus/issues/2004).

#### Coverage decision

Decision, December 23, 2026: the project selected **native crashes in a Linux
x86-64 Release player**, scoped in
[R7](https://github.com/The-Ludus-Project/Ludus/issues/4020). The named consumer is
the World demo built from the installed Release SDK. Every other gap is deferred
until its trigger below occurs.

| Product | macOS arm64 | Linux x86-64 | Windows x64 | Browser |
| --- | --- | --- | --- | --- |
| Editor, native crash | Qualified (R1–R3) | Deferred | Deferred | Deferred, as a page failure |
| Standalone player, native crash | Qualified for the Development World demo (R5) | [Qualified for the Release World demo (R7)](../development/diagnostics.md#linux-release-world-demo-crash-reporting) | Deferred | Deferred, as a page failure |
| Hang | Deferred | Deferred | Deferred | Deferred |
| GPU device loss | Development log, [#2926](https://github.com/The-Ludus-Project/Ludus/issues/2926) | Development log, [#2926](https://github.com/The-Ludus-Project/Ludus/issues/2926) | DRED log, then [#2004](https://github.com/The-Ludus-Project/Ludus/issues/2004) | Reported by the page |

A user of any native Editor can already describe a failure after a relaunch with
[Report a Problem](../development/diagnostics.md#report-a-problem-from-the-editor).
No row covers a fault before the handler registers, a forced kill, an
out-of-memory kill or a whole-machine failure. Those leave only the user's
description and the operating system's log.

**Why Linux first.** A Linux Release build is the only native output with a
[live upload path to players](../development/game-packaging-publishing.md), so its
crashes happen on machines the developer cannot reach. At selection it kept the least
evidence. The Windows release helper retains a matching PDB, the macOS player
retains a dSYM, and the original Linux Release build had no line tables or symbol file. The
pinned Crashpad source, diagnostics manifest and consent model carry over from R5,
and the project has the hardware.

##### Gaps and triggers

Every target keeps the R5 rules. Capture is local by default and belongs to the
product that crashed. Upload needs that product's own opt-in for one destination.
Reports live in an owner-only directory with bounded retention, and symbols stay in
restricted storage for as long as the build is supported. The table lists only
what differs.

| Gap and user workflow | Capture and symbols | Consent and retention | Smallest fixture | Trigger |
| --- | --- | --- | --- | --- |
| **Linux player crash.** A player runs a Release package and it disappears. | Crashpad handler with a minidump. The retained executable unwinds, and a separate symbol file with the same build ID resolves lines. | A system core-dump handler can also store a copy outside Ludus control. | World demo Release player with one known call chain | Qualified in R7 |
| **Linux Editor crash.** A contributor loses a session of a locally built Editor. | Today, a relaunch under `gdb` with the local Development build. Ubuntu's default crash handler kept no core dump for the unpackaged trial player. Later, the R7 capture path with the Editor's existing consent dialog. | The Editor's destination and report limits apply unchanged. | The existing `ludus_editor_crash_probe`, ported to Linux | R7 is complete, and someone receives a Linux Editor they did not build |
| **Windows player or Editor crash.** A tester runs an extracted portable ZIP. | Crashpad's Windows handler. Windows Error Reporting local dumps are a manual alternative. The [release bundle](../development/game-packaging-publishing.md#windows-portable-release-distributions-d8) already retains PDBs matched by GUID and age. | Local dumps configured through Windows have their own folder and count limit. | The relocated application from the Windows Release distribution workflow | A named tester outside the project receives a Windows bundle |
| **GPU fault on Windows.** Rendering stops with a removed device. | DRED today. [#2004](https://github.com/The-Ludus-Project/Ludus/issues/2004) decides whether Aftermath adds a diagnosis, using matching DXIL. | GPU dumps can contain shaders and resource data. Keep trial dumps local. | The `[d5b]` removal control and one physical fault | Owned by #2004 |
| **Browser failure.** The Editor page or a hosted game stops before or after its first frame. | The page's error text and console. A WebAssembly trap has a JavaScript stack, but shipped modules carry no function names, so a symbol map would be retained under the module digest. A closed tab leaves nothing. | A bundle the user reviews and saves. The page stores and sends nothing by itself. | The [`hosted_release`](https://github.com/The-Ludus-Project/Ludus/tree/develop/tests/sdk_consumer/hosted_release) sample or Browser Editor with one refused package and one refused graphics start | A hosted build has named testers, and one of their reports cannot be reproduced from the page text |
| **Hang.** The Editor or a player stops responding but does not exit. | A dump requested from outside the process: Crashpad's `generate_dump`, `sample` on macOS or Task Manager on Windows. It has no faulting thread, so the maintainer starts from the main thread. The symbols are the same as for a crash. | One explicit user action per dump. An automatic watchdog could mistake a debugger pause, a modal dialog or a long shader compile for a hang. | A spinning variant of the platform's crash fixture | A reported hang that the existing job deadlines do not end and the maintainer cannot reproduce |

For browser reporting, first give a maintainer the two refusal reports from the
fixture without naming the causes. Record which facts they can identify and what
they ask for, then choose the smallest evidence path. That comparison has not been
run, because no browser consumer is selected.

##### Linux Release trial

A disposable fixture tested the capture path before the decision. It added
Crashpad and a four-call chain to the World demo at `64c046dc8`, linked against the
installed Release SDK (Clang 23.1.4, Ubuntu 26.04, x86-64), and ran the stripped
executable with uploads off.

| Check | Result |
| --- | --- |
| Frames before symbol lookup | For a null store and a failed `LUDUS_REQUIRE`, the unwind tables in the stripped executable recovered the whole chain up to `main`, in order and at the return addresses in the disassembly. |
| Frame pointers | Release omits them. A frame-pointer walk recovered none of the chain. |
| Symbols with the matching build ID | Application frames resolved to function, file and line. Engine frames resolved to function names only, because SDK Release libraries have no line tables. |
| Wrong-build and missing symbol files | Every player frame stayed unresolved, and the diagnostic named the required build ID. |
| System libraries | An assertion stack starts inside libc. Without the reporter's exact libc image, unwinding stopped at the first frame. |
| Signal stack | With Crashpad's default 8 KiB alternate stack, its client overflowed the stack and wrote no report. A 64 KiB stack installed first fixed this. |
| Dependencies | The capture build needed libcurl and zlib, which the original Release package policy rejected. It also rejected the unmodified player because of its Wayland client library. |
| Spinning process | `generate_dump` recovered the chain only after the process allowed tracing. Under Ubuntu's default `ptrace` restriction, the request was refused. |

The trial sets the minimum contract for R7:

- Keep Release's frame-pointer policy and require unwind tables. The
  [Profile flavor decision](https://github.com/The-Ludus-Project/Ludus/issues/3019)
  is separate.
- Request a build ID explicitly, and retain the exact stripped executable with its
  separate symbol file. The symbol file alone cannot unwind.
- Build the application with `-gline-tables-only` and decide the same for SDK
  Release libraries. For 60 Base, Logging and Renderer objects the option left the
  disassembly identical and grew the objects 1.26 times.
- Install a 64 KiB signal stack before starting the handler.

The [R7 qualification](../development/diagnostics.md#linux-qualification-evidence)
extends the trial to worker faults, submission, relocation, private engine
symbols and the missing or mismatched libc case.

Thanks to Théophile Bastian, Stephen Kell and Francesco Zappa Nardelli,
[*Reliable and Fast DWARF-Based Stack Unwinding*](https://fzn.fr/projects/frdwarf/frdwarf-oopsla19.pdf),
OOPSLA 2019, §§1–2, for separating unwind tables from address-to-source tables. The
trial checks the two results independently for that reason. Thanks also to Sentry,
[Sentry Native 0.17.4, `sentry_backend_crashpad.cpp`](https://github.com/getsentry/sentry-native/blob/0.17.4/src/backends/sentry_backend_crashpad.cpp),
whose Linux backend replaces Crashpad's signal stack with a 64 KiB one.

## 9. Editor and contributor experience

Retain clangd and CMake Tools. Select a prepared preset, expose its compile
database through a stable ignored local reference, and update that reference
only after valid configure. Bind clangd to matching toolchain headers and a
reviewed executable matching the native LLVM pin. Keep browser and native
databases separate. Preserve
custom VS Code settings, user shortcuts, F5 and launch preferences during repair.

Expose named process tasks for format verification/fix, static analysis,
tests/sanitizers, advisory includes, coverage and explicit build profiling. Tasks
invoke the same scripts and selected preset as CLI/CI, with problem matchers;
they do not contain their own setup/build logic. Formatting uses `scripts/check`
because stock clang-format does not implement the repository initializer rule.
Document any editor-format shortcut that cannot enforce that extension.

CodeLLDB is optional for supported native debugging; RAD retains its existing
optional Linux role. Coverage Gutters consumes generated LCOV; Ruff supports
Python editing. CMake Tools' test UI can expose registered CTest tests before
adding a second test adapter. Essential workflows must work without extensions.
No automatic debugger launch, profiler build, dependency download or global
settings rewrite on open. A missing database/tool reports a concrete remedy.

Compilation-database and include-diagnostic behavior follows the
[clangd configuration contract](https://clangd.llvm.org/config).

## 10. Migration and acceptance

Keep implementation changes small, individually reviewable and reversible.
Existing current guides gain links to this proposed architecture; new commands
enter those guides only after implementation and successful evidence.

| Phase | Deliverables | Acceptance before promotion |
| --- | --- | --- |
| Q0: Failure semantics (implemented) | Fatal UBSan, negative controls, complete configured-source inventory, bounded analysis/control logs | Known-bad isolated processes fail; omissions/missing artifacts fail; current clean checks remain green |
| Q1: Analysis and editor (advisory rollout) | Stable analyzer profile, pinned Ruff/actionlint, preset-aware clangd/tasks; [current contracts](../development/continuous-integration.md#q1-analysis-and-host-tooling) | Complete configured inventories; real negative controls; repeated selection preserves custom settings; promotion requires supported-platform findings and runtime review |
| Q2: Evidence and coverage | Shared report schema, JUnit/raw artifacts, Clang coverage profile | Parallel profiles merge correctly; fresh/moved checkout works; failed tests/reporters cannot yield success; local reproduction succeeds |
| Q3: Runtime exploration | Expanded TSan/fuzzing, selected Linux Memcheck | Fully instrumented targets, seeded reproducibility, original/minimized crash preservation and bounded runtime |
| Q4: Platform/performance | Controlled device lanes, calibrated scenarios, artifact promotion | Actual capability evidence, repeated base/head measurements, exact package identity and trusted-runner isolation |

Contract regressions cover fresh clone, missing/stale local presets, moved tools
and SDKs, repeated repair, generated sources, multiple compile variants, empty
scopes, broken classification, renamed/deleted paths, cancelled jobs, missing
capabilities, worker timeouts, artifact/report failures and fork events. These
tests verify failure boundaries and observable outcomes, not copied helper logic.

Q2 also adds a small scenario inventory and expected/observed checkpoint reports.
Negative controls remove a required checkpoint, preserve a failure but emit its
checkpoint, mismatch content/build IDs and truncate a run; all must remain failed
or incomplete. Q3 replays original reproducers and verifies post-quiescence
retirement invariants. Q4 validates capture loss/context and CPU/memory metric
interpretation. No reviewed article establishes these gates as already passed.

Measure median/p95 time to first actionable result and total PR completion,
runner minutes, cache hit rate, peak memory, finding usefulness, flaky failure
rate and median time to reproduce. Establish a 20-run baseline before optimizing
job placement. Change one scheduling variable at a time. Reuse same-job builds
where configurations match; do not share compiler output across incompatible
flavors. Analysis cost is balanced against build/memory cost; default CI
concurrency stays bounded until measurements justify changing it.

Removing or moving an existing required check needs a separate measured policy
change, routing regressions and updated contributor rules. A new tool spends
an initial two-week advisory period unless it closes a deterministic failure
semantics defect; promotion needs an owner and triaged baseline. These are
rollout targets, not evidence of validation already completed.

The [churn review pilot](../development/churn-review-pilot.md) records one
advisory Git history review of renderer and Editor seams. Line-level churn
ranked feature registration lists highest. The recurring repair it found sat
below the hotspot cutoff and was recovered from pull request history. History
rank stays a navigation aid; recurring churn tooling is not adopted.

## 11. Design changes after the reference review

| Initial proposal | Final decision | Source contribution |
| --- | --- | --- |
| Compiler source/branch coverage | Add small scenario-specific expected/observed checkpoint sets and invariants | Jack: QA needs meaningful feature-level execution evidence |
| Command, seed and input reproduction | Include initial state, tick policy, content/tool identity, first-failure preservation and neighboring regression cases | Rabin: reproduce, isolate, repair and verify the cause |
| External profiler selection and timing distributions | Specify hierarchical inclusive/exclusive/call metrics, unaccounted work and incomplete capture | Hjelstrom/Garrabrant: nested context makes time actionable |
| Allocation/count budgets | Separate churn/live/retention and preserve allocation origin across threads | Lung: lifetimes do not align with CPU scopes |
| Symbolized crash bundles | Pair stacks with original error context and exact build identity; preserve crash-safe boundary | Raza/Iliev: context assists reports outside developer machines |

The [full reference review](engineering-quality-gems-review.md) documents reading
scope, printed/PDF pagination, useful ideas and rejected historical mechanisms.
Future implementation changes must carry concise attribution near affected code
and link to that review, as required by AGENTS.md. Referenced volumes are a local
research library; no book contents or companion source are redistributed.
