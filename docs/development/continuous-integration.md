# Continuous integration

This guide records the implemented workflows. The proposed
[engineering quality architecture](../architecture/engineering-quality.md) defines
additional tooling and evidence improvements; its
[reference review](../architecture/engineering-quality-gems-review.md) records
the Game Programming Gems ideas incorporated after the initial design.
For the December 2026 failure analysis, proposed changes and open work, see the
[CI reliability review](../architecture/engineering-quality.md#ci-reliability-review).

## Integrate changes and promote a validated batch

`develop` is the integration branch. `main` is the last completely validated commit.
Keep `main` as the default branch: the scheduler and promotion code run from its
trusted workflow revision. Task branches and pull requests target `develop` after
activation. Review changes and resolve review threads before accepting a PR.
Acceptance into `develop` does not establish full platform qualification.

Pull requests targeting `develop` run source formatting, source-policy and workflow
syntax checks, tooling regressions, the installed host-tooling tests, and public
API/documentation validation. Drafts retain these checks. When the change is not
documentation-only, they also compile: the **Editor, shader worker and unit tests**
job checks that each source compiles once, builds every default target with the
Editor and shader worker and warnings as errors, checks the
[checked-in generated sources](#generated-sources) that build produces tools for,
runs the [quick unit and Editor tests](#quick-pull-request-tests) and
analyzes the Editor document sources. The remaining tests and journeys run in
the batch. **Clang static analysis**
[builds the generated sources](#analysis-and-timing), analyzes every translation unit
and checks changed lines with the naming and magic-number rules. A change to an Objective-C++ (`.mm`) source also
runs **macOS Objective-C++ analysis**, because the Linux compile database has no
Cocoa or Metal sources ([platform-only sources](#platform-only-sources)). These jobs restore Conan and compiler caches
without saving their own, so they cannot evict a shared baseline. The Editor job
restores the cache that [develop compiler cache](#develop-compiler-cache) saves
for the latest `develop` commit, and falls back to the batch's cache on `main`.
Measured batch runs took about 25 minutes for the Editor compile and 4 minutes
per analysis shard with warm caches. Without a develop cache, PR compiles start
from the newest batch on `main`, so while batches fail and `main` stays behind
`develop` they take longer; measured PR Editor jobs took 27-38 minutes when
`main` was 60 commits behind. Editing the description or marking a draft ready
runs only **Develop health**; a push cancels the previous commit's runs
([pull-request runner budget](#pull-request-runner-budget)).

From 2026-10-19 to 2026-11-08 integration PRs compiled nothing. Between 2026-10-27
and 2026-11-08, 2 of about 38 batches that ran their suites passed: build-graph,
analysis and compile failures merged into `develop`, each failed a 2-hour batch
within 3-13 minutes, and the next change could not be validated until a fix merged.
Source policy also rejects direct nested build commands inside changed
`add_executable`, `add_library` and `target_sources` source lists. This catches
merge damage that leaves a build command inside another command's arguments.
Comments, literals and expansions are ignored; this lexical guard does not
evaluate CMake or establish source existence and target dependency correctness.
The `Ubuntu Clang` gate requires the source/tooling, Editor compile and analysis
jobs for non-documentation changes and verifies that every deferred native job is
skipped. The installed
host-tooling and public API checks remain separate required checks. No label
expands an integration PR into a full run; dispatch a batch on `main` when
earlier platform qualification is needed. A pull request targeting any other
branch runs the full tier. `ci.yml` has no `push` or `merge_group` trigger.
A push to `develop` can wake the [batch starter](#start-the-next-batch),
refresh the [compiler cache](#develop-compiler-cache) and run the
[checks after a merge](#checks-after-a-merge).

The advisory RenderGraph camera pilot runs three named Catch2 tests from the existing Linux Editor
build when a PR touches camera admission, raster capture or their pilot fixtures. The classification
summary identifies unrelated changes. The Editor job summary maps the expected graph outcomes
(finite conventional and finite reverse-Z admitted, infinite far rejected) and the Editor capture
failure to their test IDs, local commands and observed results. The two reverse-Z graph outcomes
share a single Catch2 test. A missing required test makes the pilot incomplete. The capture fixture
can explicitly skip when it cannot acquire an offscreen adapter. Its summary records that capability
reason. Run `python3 scripts/python/camera_pilot.py` from the repository root after the Linux Editor
build to reproduce the selection. The report includes incremental Linux runner time for the selected
tests. For a historical comparison, pass `--unfiltered` followed by the renderer and Editor Catch2
XML files from the full suite on the same build. Use `--before-repair` on the failing batch.
The table flags each in-scope failure the selection missed. Review other failed case IDs for scope
and add each relevant ID with `--in-scope 'test name'`. The [pilot issue](https://github.com/The-Ludus-Project/Ludus/issues/1420) tracks the
historical replay, the unfiltered comparison and the decision on requiring the check.

The combined batch owns native compilation, unit tests, full analysis,
sanitizers, browser builds, SDK qualification, editor journeys and build budgets.
Its **Editor, shader worker and unit tests** job prepares
`linux-clang-development` with trusted render preview and the native shader
worker (`LUDUS_BUILD_SHADER_WORKER`, used by live shader reload), builds every
default target with warnings as errors, and runs the union of the `unit` and `editor`
CTest labels offscreen, including shader compiler and worker protocol tests, plus
`ludus_target_detection`. Tests carrying both labels run once. It builds with
`LUDUS_EDITOR_PRECOMPILED_HEADERS=OFF`, so an editor source that relies on a Qt
or standard header it does not include fails there; the macOS jobs and the Linux
sanitizer build keep the default (on). It also retains
static analysis and the installed Behavior SDK journey. This replaces the separate native build on every
PR with one authoring build per combined batch. Native dependency and compiler
caches continue to be saved in the batch's `main` scope.

Required native build, test and analysis jobs start after change classification
and any macOS runner admission dependencies. A source-policy or formatting failure therefore no
longer skips every Linux compile in a batch, including **Development and SDK**
and the Editor job: each still reports its own result, so one batch shows every
failure to fix. Promotion is unchanged: the `Ubuntu Clang` gate still requires
the source/tooling job to succeed. Like every coordinator edit, this takes effect
for batches only after it reaches `main`.

A passing native integration PR establishes Linux development compilation,
analysis and the selected quick tests. Another platform's
compile failure, a test failure or a runtime regression can still enter `develop`;
the batch must reject it before `main` advances. Inspect failed batch diagnostics and submit a focused fix or
revert through a `develop` PR, as described in [recovery](#recover-a-failed-batch).
Do not bypass full qualification to clear a backlog.

`.github/workflows/batch-ci.yml` is scheduled at minutes 13 and 43 of each hour, but
GitHub starts only a few of those ticks each day. `batch-start.yml` therefore
[requests a batch](#start-the-next-batch) when `develop` needs one and none is waiting.
Each batch picks up every change merged since the last one. A tick that held back for a
[runner retry](#retry-jobs-that-found-no-runner) is replaced by one dispatched batch when
the retry ends, and so is one that waited while `main` advanced. When `BATCH_CI_ENABLED` is `true`, it captures the current
`main` and `develop` commit SHAs.
If they differ and `develop` descends from `main`, it records the candidate in
`ci/last-batch-attempt` and invokes the existing validation workflows with that
exact SHA. The original workflow definitions come from `main`; source, local
build actions and tests come from the captured candidate. Changed workflows are
syntax-checked before admission and take effect as coordinator definitions after
promotion.

A batch that promotes coordinator edits still executes its original workflow
revision through the last job. Verify changed coordinator behavior with a later
`develop` candidate after the repair reaches `main`. Dispatching without a new
candidate skips validation and publication, so it does not exercise the change.
When retiring the PR-only integration compile, the native gate accepts its
legacy job entry only when a pre-promotion trusted workflow reports it skipped
outside the integration tier. Missing full-validation jobs still fail. The first
batch promoting this workflow change uses the old Editor job definition; verify
the combined worker-on authoring build on a subsequent candidate.

Before changing the compiler pin, prepare the trusted validation workflows to
read the captured candidate's `config/tool_versions.json`. Install its LLVM major
and use its configured compiler/formatter paths, including installed-SDK and
generated-project checks. When the candidate supplies `llvm_apt_source.py`, run
it before apt so newer pins can use their committed package-source key. Older
candidates without that helper keep their existing Ubuntu package source.
Land this compatible workflow preparation before the new pin: changing both
together in `develop` cannot update the workflow definitions already on `main`.
If recovery requires landing that preparation directly on `main`, bring its
history into `develop` through an integration PR using a merge commit. Squashing
or rebasing that PR discards the ancestry link; promotion rejects a candidate
that diverges from `main`, even when the files contain the same repair.

### Check changed Editor sources for WebAssembly

Use the [advisory check](https://github.com/The-Ludus-Project/Ludus/issues/4269)
when editing `apps/editor`. A native build can accept a conversion that fails
with 32-bit Qt. Start with a clean Linux x64 checkout, Python 3.12, Git,
Clang 23 and LLD 23. Fetch `origin/develop` and run the first command on your
branch. Repeat without `--bootstrap` once the kit is installed.

```sh
python3 scripts/build-web-editor --bootstrap --check-changed "$(git merge-base origin/develop HEAD)"
python3 scripts/build-web-editor --check-changed "$(git merge-base origin/develop HEAD)"
```

The base is an explicit commit. The check includes working tree edits and
untracked, non-ignored Editor files. On a merge commit use `HEAD^1` to check
the integrated change against its first parent. For each changed C or C++
source, the command prints the matching objects from the [browser Editor
configuration](browser-editor.md#reproduce-the-pages-payload). Ninja builds
those targets with the pinned Qt and Emscripten kit, generated headers,
release flags and warnings as errors. Each check reconfigures
`out/build/web-editor-check` and rebuilds the selected objects. Ninja can reuse
up-to-date prerequisites. Qt metadata generation skips linked libraries while
retaining its explicit file dependencies. The viewport needs host shader
compilers, so bootstrap installs them. The check skips the separate sample
players and their Luau provider.

| Exit | Meaning |
| --- | --- |
| 0 | All changed Editor paths had browser compile commands and produced objects. |
| 1 | Setup, generation or compilation failed. Check the first failing command and diagnostic. |
| 2 | Incomplete. The report lists uncovered paths, including headers, deleted files and native-only sources. Mixed changes still build every matched object. |
| 3 | No Editor paths changed. No compilation ran. |

A header edit does not select its consumers. Use the full build for those,
changes outside the Editor, linking and packaging. Native checks and the full
browser batch still run under their existing rules.

Record the reported setup and object times separately for cold and warm Qt
runs. The [pilot budget](../architecture/engineering-quality.md#reliability-backlog-and-decision-criteria)
allows five extra runner minutes per applicable PR. Building Qt alone exceeded
that in the [cold terrain run](https://github.com/The-Ludus-Project/Ludus/actions/runs/51815239532/job/160189567809).
Keep this command local pending review of cache availability and runner cost.

### Batch workflow definitions

Because a batch runs `main`'s workflow files against the candidate's sources, any
data a workflow file holds about the candidate is one promotion behind. A test
or page that only develop's workflow names is missing from every batch, and the
batch cannot promote while it fails. On 2026-11-19, R14c added `r14c.html` to the
candidate's raster browser test and to develop's `webgpu-probe.yml` upload list.
Every batch then failed **Packaged browser tests (software GPU)**, because `main`'s
list did not upload the page; recovery needed the workflow landed on `main` as
described above.

Keep candidate data in candidate files and let the workflow refer to it by
pattern or by a candidate-side runner:

- `webgpu-probe.yml` uploads each installed web SDK consumer directory as
  `*.html`, `*.js` and `*.wasm`, so a new consumer page needs no workflow edit.
- `tests/sdk_consumer/browser-suites.json` lists the browser tests of each
  suite, and `tests/sdk_consumer/run-browser-suite.mjs <suite> <artifacts>
  <results>` runs them all, reporting every failure. Add a browser test to a
  suite there; the workflow names only the suite, or a prefix such as
  `'renderer-*'` that runs every matching suite. A new renderer suite therefore
  needs no workflow change. The packaged tests and every renderer suite run in
  one **Packaged browser tests (software GPU)** job: as four jobs they each ran
  2-7 minutes but held a runner and repeated setup, while pull requests waited
  for runners behind the batch.
- `BatchWorkflowDefinitionTests` in `scripts/python/test_ci.py` rejects listed
  consumer files in uploads, a consumer browser test named in a workflow, and a
  browser job that does not run every candidate renderer suite.

A workflow change that the candidate's sources depend on still reaches batches
only after promotion. Land it in a `develop` change before the sources that need
it, or keep both working with either definition.

#### Batch job check plans

A job whose commands live in workflow YAML has two problems in a batch. Its
commands change only after a promotion, and its first failed step skips every
later step, so a batch reports one failure per job. Until 2026-11-20 the
**macOS native backends and diagnostics** job did this: each batch reached one
more step, and failures in steps that had not run for weeks queued behind the
last one.

That job now has one command step:

```bash
out/host-tools/venv/bin/python scripts/python/ci_checks.py scripts/ci/macos_native.py
```

`scripts/ci/macos_native.py` (with `scripts/ci/macos_reference.py` for the macOS GPU
reference oracle job, `scripts/ci/linux_vulkan.py` for the
[Vulkan pixel job](#vulkan-pixel-job) and `scripts/ci/linux_development.py` for the
**Development and SDK** job) lists the job's checks in order, as `Check` records
with an id, a title, the bash commands, the checks each one needs, environment
and an optional timeout. `scripts/python/ci_checks.py` runs them from the
candidate:

- Each check runs in its own log group with the `bash -eo pipefail` shell that
  workflow `run:` steps use, in a process group its timeout stops completely.
- A check runs when every check it needs succeeded; a failure skips only its
  dependents, so later independent checks still run.
- Each check's result is a step output named by its id (`steps.checks.outputs.build`),
  and the job summary lists every result. The job fails once, at the end, if any
  check failed.

`threading-races`, `project-tooling-cli` (with `butler-install`) and `documentation-tools`
use no build product and need nothing, so a failed build does not hide them. The first and
last also run outside batches with `--only`: from `threading-platforms.yml` for pull requests
that change the threading module, and from `wiki.yml` on Intel.

In `linux_development.py` a failed test or scripting stage no longer hides the installed-SDK
checks. The Luau stages share one tool bootstrap, `script-tools`; S2 needs S1's cooked
contract and S3 needs S2. The Behavior SDK checks need `script-provider`, which turns that
component on.

Add or change a command of these jobs in the plan, not in `ci.yml`; the change
takes effect in the next batch. Give it the narrowest `needs`: most checks need
`build`, installed-SDK checks need `sdk-install`, and consumer checks need the
check that builds their consumer. Plans see only environment variables, never
`${{ }}` expressions; use `$GITHUB_WORKSPACE` and similar names in `env` values.
Artifact uploads and caches stay in the workflow and read the check outputs.

Run one check locally with `--only` (its needs are assumed to have succeeded), or
list the plan with `--list`:

```bash
out/host-tools/venv/bin/python scripts/python/ci_checks.py scripts/ci/macos_native.py --only cocoa-analysis
```

`BatchJobCheckPlanTests` in `scripts/python/test_ci.py` rejects other command
steps in that job and checks that every check follows the build;
`scripts/python/test_ci_checks.py` covers the runner. Changing the runner step
itself still needs a promotion.

##### Vulkan pixel job

**Vulkan pixels with validation layers** runs the RHI, renderer and installed SDK
consumer programs on Mesa's software Vulkan device with the Khronos validation
layer. They were one step of **Development and SDK**, which took 138 of that job's
170 minutes in batch 51098235001 and stopped at its first failing program. Each
program is now a check in `scripts/ci/linux_vulkan.py`, so one run names every
failing program, and **Development and SDK** reports without waiting for them.
The renderer suite runs last.

The complete renderer suite took 107 to 132 minutes in one process, which made this one of the
longest batch jobs. Catch2's `--shard-count` and `--shard-index` options split its cases in
two: this job runs the first half after its other programs, and **Vulkan renderer programs
with validation layers** (`vulkan-renderer`) runs the second. That job uses the same
plan with `--only shader-tools --only renderer-build --only renderer-pixels`, so it
builds one test program and no SDK. `ci.yml` gives each job its `RENDERER_SHARD`;
without one, `renderer-pixels` runs every case. In batch 52436951882 the halves were
about 56 and 75 minutes. If they drift apart, compare the two **Validate the renderer
programs** times before you change the split.

The first job installs its own SDK. Both restore the Development job's compiler and Conan
caches without saving them. A program fails on a validation message, on a missing success
line, and, for the suites that must run completely, on a skipped case.

Batches use the second job only after the workflow change reaches `main`. Until then
`main`'s **Vulkan pixels with validation layers** job runs the whole suite, so
[develop health](#develop-health) accepts either job as evidence for it and prints
both dispatches. Dispatch the one that runs the program or renderer case that failed; if
you do not know which half runs a case, dispatch both.

Only one batch is active. New `develop` commits do not cancel it or change its input.
Concurrent scheduler ticks coalesce into at most one pending run. A tick that waited
while `main` advanced still has the earlier workflow definitions, so it records no
attempt and skips. If `develop` has changes that no batch attempted, its **Mark run as
not validated** job dispatches one replacement, which uses the new stable revision.
Scheduled run 51217724962 waited almost two hours for a promotion and captured nothing,
and GitHub started the next tick more than six hours after it. Only a scheduled run is
replaced, so a replacement never starts another; a manual dispatch that waited out a
promotion says to dispatch again. If the replacement cannot be requested, the run fails.
Native, SDK, Linux wiki, both macOS documentation checks, browser, both
threading checks and Windows workflows must all succeed. Filesystem block-prefix
recovery additionally runs when its workflow, persistence implementation, recovery
probe or recovery drivers changed anywhere in the complete batch diff. Invalid
metadata, failed/cancelled checks and unexpectedly skipped required jobs cannot
promote. No new changes means no full run.

**Report time to capture** records workflow creation to capture and candidate
committer date to capture separately. The latter approximates the wait after a
merge to `develop`. For qualification time, use the capture step completion and
the promotion completion or the first failed required job. Report time spent
collecting diagnostics after a rejection separately.

### Start the next batch

From 2026-12-17 to 2026-12-24 GitHub started a scheduled tick every 3 to 10 hours, and
merged work waited about 53 of 172 hours with no batch running. `batch-start.yml` runs
`scripts/python/batch_start.py` after each push to `develop` and after each completed
batch run. It requests one batch on `main` unless:

- `develop` equals `main`, was already attempted or does not descend from `main`;
- a batch run is already waiting to capture `develop`;
- the running batch has no failed suite job, so it may still pass;
- the last batch lost jobs for lack of a runner and the
  [runner retry](#retry-jobs-that-found-no-runner) is about to re-run them;
- the running or last batch is red, and some failed job has no fix;
- the completed run was cancelled by hand, or captured nothing although it used
  current `main`.

A failed job has a fix when a pull request merged into `develop` after that batch's
capture declares it with a `Batch-Fix:` line ([develop health](#develop-health)).
Different pull requests can fix different jobs, and **Ubuntu Clang** needs no line of
its own. Without this condition each merge would start a batch that fails the same way:
the same three Windows Editor assertions failed four batches in a row on 2026-12-23
and 24. The script trusts the declaration and does not check its evidence again. If a
fix was merged without a declaration, or a failure needs no code change, wait for the
schedule or dispatch the coordinator by hand.

An earlier workflow requested a batch on every push and was retired on 2026-11-13: each
request replaced the waiting run, and the run list filled with cancelled runs. This one
reads the run list first, evaluates one event at a time, and waits until its request
appears in the list. The job summary gives the reason for every decision. The push
trigger works as soon as this workflow is on `develop`; the completion trigger uses
`main`'s definition, so it starts after promotion. It adds no pull-request check, but
batches run for more hours of the day and share the hosted runners with pull requests.

#### Replay scheduled captures without starting a batch

Run `python3 scripts/python/batch_replay.py` from the checkout. It prints JSON
and needs no token, Git history or network access. Run
`PYTHONPATH=scripts/python python3 -m unittest test_batch_replay` for the
historical comparison and recovery cases. Neither command dispatches a
workflow, writes the attempt marker or supplies validation evidence.

For each capture, `baseline` compares the current starter's push decision
with the coordinator's read-only capture guards just before the run takes
the slot. A starter request and a successful capture are separate events.
The report shows the preceding validation, failed jobs, declarations from
later merges, outstanding jobs and failures that finished after the first
matching repair merged. It also shows the oldest unpromoted PR, its wait
in seconds and how many first-parent changes appeared in earlier captures.
An unknown declaration history cannot justify delaying work.

The `model` repeats that comparison without results from runs it would have
deferred. It holds at most one eligible scheduled tick for the same
unresolved jobs, with a two-hour expiry from the first hold. Another push
cannot restart the clock. The next opportunity proceeds even before expiry.
Any matching repair, including a partial one, preserves the fallback. Manual
dispatch, stale workflow replacement, unchanged candidates and runner
retries retain their existing guards. A delayed tick supplies no validation
or attempt. The [20-capture comparison](../architecture/engineering-quality.md#scheduled-capture-replay)
explains why this policy remains offline. For an urgent qualification,
use the existing [manual procedure](#integrate-changes-and-promote-a-validated-batch).

#### Follow-up workflows of an automatic batch

Four workflows act on a completed batch: the
[outcome report](#read-the-batch-outcome-report), the
[runner retry](#retry-jobs-that-found-no-runner), the
[develop health](#develop-health) re-evaluation and the starter itself. They start on
the batch's `workflow_run` event. GitHub
[raises no such event](https://docs.github.com/en/actions/concepts/security/github_token)
for a run that `GITHUB_TOKEN` started, which is how the starter and the runner retry
request a batch. On 2026-12-24 both batches that the starter had requested completed with
no follow-up. Batch 51655871011 lost only its native macOS job, for lack of a runner.

The last job of such a batch, **Start the follow-up workflows**, therefore dispatches
them (`FOLLOW_UP_WORKFLOWS` in `scripts/python/batch_ci.py`). Each waits up to four
minutes for the batch attempt to complete. The account that first started the batch
decides, so a re-run of an automatic batch dispatches them too, and a batch started by
the schedule or by a person keeps using the event. Add a workflow that reacts to
completed batches to that table; `test_batch_ci.py` rejects one that is missing. If a
dispatch fails, the job reports it without turning the batch red; dispatch the named
workflow on `main` with the batch's run ID and, where it asks for one, the attempt. The
job and the inputs work once this change reaches `main`.

#### Capture reliability validation record

This record closes the implementation and evidence gaps tracked in
[#1356](https://github.com/The-Ludus-Project/Ludus/issues/1356) ahead of final
batch validation. The per-merge `batch-wake.yml` retired on 2026-11-13 was
replaced by [batch-start.yml](#start-the-next-batch), single-shot stale-tick
replacement (`should_replace`) and [follow-up dispatches](#follow-up-workflows-of-an-automatic-batch).
Live GitHub observations and local replay tests are listed separately.

**Live wake, stale-handoff and no-op observations (measured wall time)**

Compared against the baseline observation in batch
[43199428395](https://github.com/The-Ludus-Project/Ludus/actions/runs/43199428395)
(5h 18m 58s from candidate merge commit time to capture):

| Path | Run | Created (UTC) | Capture step done (UTC) | Submission to capture | Tip age at capture step | Notes |
| --- | --- | --- | --- | --- | --- | --- |
| Bot-dispatched capture | [51655871011](https://github.com/The-Ludus-Project/Ludus/actions/runs/51655871011) | 2026-12-24 19:48:32 | 2026-12-24 19:49:01 | 29s | 39s | Captured `ff25c0e5b` above `3db8efa78` |
| Bot-dispatched capture | [51769428058](https://github.com/The-Ludus-Project/Ludus/actions/runs/51769428058) | 2026-12-25 10:19:23 | 2026-12-25 10:21:42 | 2m 19s | 2m 37s | Captured `8de1a98f6` above `ff25c0e5b` |
| Stale scheduled skip (pre-replacement) | [51704608966](https://github.com/The-Ludus-Project/Ludus/actions/runs/51704608966) | 2026-12-25 01:49:51 | 2026-12-25 02:39:51 | — | — | Logged `main advanced ... next tick will retry.` |
| Stale scheduled replacement | [51998828481](https://github.com/The-Ludus-Project/Ludus/actions/runs/51998828481) | 2026-12-26 19:42:35 | 2026-12-26 19:51:29 | — | — | 25s after `51769428058` promoted `8de1a98f6`, dispatched replacement at 19:51:33 and cancelled itself at 19:51:36 |
| Replacement capture | [51999880000](https://github.com/The-Ludus-Project/Ludus/actions/runs/51999880000) | 2026-12-26 19:51:35 | 2026-12-26 19:52:18 | 43s | 4m 48s | Captured `05da36b8b` above `8de1a98f6` ([outcome 52022439693](https://github.com/The-Ludus-Project/Ludus/actions/runs/52022439693)) |
| No-op skip | [52044911801](https://github.com/The-Ludus-Project/Ludus/actions/runs/52044911801) | 2026-12-27 02:32:34 | 2026-12-27 02:32:54 | — | — | Logged `develop cd57ea871... was already attempted`; cancelled at 02:33:03 ([outcome 52044989819](https://github.com/The-Ludus-Project/Ludus/actions/runs/52044989819)) |
| Starter deferral | [52174696415](https://github.com/The-Ludus-Project/Ludus/actions/runs/52174696415) | — | — | — | — | Refused duplicate batch behind red `52170809548` lacking `Batch-Fix:` for `windows / MSVC host and D3D12 / Ninja` |
| Duplicate dispatch race (fixed) | [52546398056](https://github.com/The-Ludus-Project/Ludus/actions/runs/52546398056) / [52546455935](https://github.com/The-Ludus-Project/Ludus/actions/runs/52546455935) | 2026-12-29 14:55:31 / 14:55:50 | — | — | — | Retry [52517771151](https://github.com/The-Ludus-Project/Ludus/actions/runs/52517771151) dispatched `52546398056` while starter [52546320620](https://github.com/The-Ludus-Project/Ludus/actions/runs/52546320620) ran `decide()`, which then blindly dispatched `52546455935` 19 s later |

To close the cross-workflow coalescing race between `batch-start.yml` and
`batch-runner-retry.yml`, `batch_start.py` now records the highest run ID seen
by `evaluate()` and skips dispatching if a newer run appears before `POST`,
while `start_held_batch()` in `scripts/python/batch_ci.py` re-checks
`newer_batch_snapshot()` immediately before `POST` and waits for the
dispatched run to appear in the run listing (sharing
`APPEARANCE_INTERVAL_SECONDS` / `MAX_APPEARANCE_POLLS` with `batch_start.py`).
The `push` path of `batch-start.yml` takes effect as soon as this change lands
on `develop`; `start_held_batch()` and the `workflow_run` / `workflow_dispatch`
paths of `batch-start.yml` take effect after promotion to `main`.

**Captured revision survival across a newer `develop` advance (IEEE Software 35(2))**

- **Live evidence:** Batch [51769428058](https://github.com/The-Ludus-Project/Ludus/actions/runs/51769428058)
  captured candidate A (`8de1a98f6f33a27d6e9094bf5b26a1c64da09f4f`) above `main`
  (`ff25c0e5b13fea3e91a71adaae96fb1b7c800dc3`) at 2026-12-25 10:21:42 UTC. While A
  validated and retried across two attempts, `develop` advanced to B
  (`05da36b8b9bedb8de5b93dfea05c10f82ec3e4e1`). Representative attempt-2 jobs all
  consumed exact SHA A:
  [native / Development and SDK](https://github.com/The-Ludus-Project/Ludus/actions/runs/51769428058/job/160718750578)
  (`LUDUS_CI_BATCH_SHA` and `Engine revision`),
  [browser / compile-and-package](https://github.com/The-Ludus-Project/Ludus/actions/runs/51769428058/job/160718796395)
  (`HEAD is now at 8de1a98`),
  [sdk / Host tooling (ludus_tools) unit tests](https://github.com/The-Ludus-Project/Ludus/actions/runs/51769428058/job/160718787439)
  (`HEAD is now at 8de1a98`), and
  [Promote validated candidate](https://github.com/The-Ludus-Project/Ludus/actions/runs/51769428058/job/160776922225)
  (`Promoted exactly 8de1a98f6f33a27d6e9094bf5b26a1c64da09f4f to main.` at
  2026-12-26 19:51:04 UTC). Queued stale tick
  [51998828481](https://github.com/The-Ludus-Project/Ludus/actions/runs/51998828481)
  ([outcome 51999912412](https://github.com/The-Ludus-Project/Ludus/actions/runs/51999912412))
  then handed off to
  [51999880000](https://github.com/The-Ludus-Project/Ludus/actions/runs/51999880000),
  which captured B.
- **Local replay:** `CandidateSurvivalReplayTests` in
  `scripts/python/test_batch_ci.py` replays both passing-A and failing-A cases
  against a temporary bare Git repository (no real promotion or network calls).
  Passing-A keeps validation and promotion bound to A, promotes exact SHA A even
  with `develop` at B, triggers one `should_replace=true` handoff from a stale
  scheduled tick, and captures B next. Failing-A rejects promotion, leaves `main`
  at the base SHA, keeps `ci/last-batch-attempt` at A (skipping an unretried
  re-run of A), and lets the next eligible capture consider B.

**First-parent pull-request waits vs. candidate tip age (IEEE Software 29(5), advisory)**

Batch [51769428058](https://github.com/The-Ludus-Project/Ludus/actions/runs/51769428058)
promoted `ff25c0e5b..8de1a98f6` containing 27 first-parent pull requests
([#4110](https://github.com/The-Ludus-Project/Ludus/pull/4110) through
[#4151](https://github.com/The-Ludus-Project/Ludus/pull/4151)). All 27 had
observable GitHub `mergedAt` timestamps (zero unknown merge times; no author
dates substituted). Using attempt-1 capture job completion
(2026-12-25 10:21:45 UTC) and attempt-2 promotion job completion
(2026-12-26 19:51:05 UTC) from `scripts/python/fixtures/batch_outcome/comparison.json`,
the shared capture-to-promotion interval was **33h 29m 20s** (120,560 s) and
tip age at capture job completion was **2m 40s** (160 s; committer date
2026-12-25 10:19:05 UTC).

| Change | GitHub `mergedAt` (UTC) | Merge to capture | Merge to promotion | Prior rejected captures carrying change |
| --- | --- | --- | --- | --- |
| Oldest: [#4110](https://github.com/The-Ludus-Project/Ludus/pull/4110) (`d2216b4dc`) | 2026-12-24 20:52:34 | 13h 29m 11s | 46h 58m 31s | 4 (`51711099527`, `51715451114`, `51732549471`, `51759136919`) |
| Newest / tip: [#4151](https://github.com/The-Ludus-Project/Ludus/pull/4151) (`8de1a98f6`) | 2026-12-25 10:19:06 | 2m 39s | 33h 31m 59s | 0 |

Counting [#4110](https://github.com/The-Ludus-Project/Ludus/pull/4110) once as
delivered across those 4 earlier rejected/cancelled captures plus attempt 1 and
attempt 2 of `51769428058`, its reconstructed merge-to-capture wait
(13h 29m 11s) is **303× larger** than the 2m 40s tip age. **This changes what
the maintainer investigates:** tip age alone makes capture latency look
negligible and points only at the 33h 29m 20s validation/retry interval, whereas
first-parent waits show 13h 26m 31s of hidden pre-capture delay accumulated
across repeated failed captures (29% of `#4110`'s 46h 58m 31s delivery time).
For the broader 20-capture distribution (including 43 unpromoted merges and the
offline deferral trial), see the
[scheduled capture replay](../architecture/engineering-quality.md#scheduled-capture-replay).

### Read the batch outcome report

From the coordinator's **Summary**, follow **Batch outcome reports** and open
the entry titled `Batch RUN_ID · attempt ATTEMPT`. The reporting workflow
runs after the attempt completes, including after an early stop. If a run was
cancelled before the capture job started, find it by run ID and attempt in the
[Batch outcome reports](https://github.com/The-Ludus-Project/Ludus/actions/workflows/batch-outcome.yml)
workflow list.

The report reads attempt-specific Actions job metadata and the trusted
coordinator logs. It shows the candidate and base, the validation or promotion
outcome, and a separate documentation publication result. Promotion timing
uses the successful push step's completion. The latest completed validation
jobs and the longest recorded runtimes show where to look for delays.
Submission time uses the workflow's creation timestamp for the first attempt.
A partial rerun can reuse an earlier capture. Elapsed time measured from that
capture can span multiple attempts, and rerun submission time is unknown.

For an early stop, the first failure's completion time records when the signal
was available in Actions metadata. The watcher records when its poll first saw
that job's failure. Its log also records when GitHub CLI confirmed that it
submitted the cancellation request. The report reconstructs results and running
jobs at that point from job timestamps, and labels queue state from the last
watcher poll. Artifacts are linked at run scope. Missing timestamps and expired
logs can leave individual fields unknown. The [batch starter](#start-the-next-batch),
the [runner retry](#retry-jobs-that-found-no-runner) and the replacement of a stale tick
dispatch as the same bot actor, as did the develop wake retired on 2026-11-13, so the
actor alone cannot distinguish them.

The outcome, Develop health, starter, watcher and runner retry share the job
evidence in `batch_ci.py`. An independent failure or a GitHub execution timeout
on a started step rejects the candidate even if another job lost its runner.
A cancellation alone does not identify who stopped the run. The report confirms
a coordinator stop only from its cancellation request. An aggregate failure
alone yields **Unknown**. Refresh the listing before acting. Incomplete or
conflicting evidence blocks a health read and prevents automatic retry.
**Incomplete validation** with confirmed acquisition loss preserves previous
health. Check [runner retry](#retry-jobs-that-found-no-runner) before dispatching.
Only the coordinator's required workflow results, ancestry checks and explicit
lease can advance `main`. The report runs separately with read permissions.

Download the **batch-outcome** artifact for the version 1 JSON record. The
summary covers the requested attempt and up to six earlier attempts in that
run. It lists omitted attempts, unknown captures and missing runtime counts.
The JSON links job copies to their original attempt using name and completion
time within the run. Copies add zero runtime. Missing times stay unknown.
To combine overlapping reports from several runs, extract each into its own
directory and run

```bash
python3 scripts/python/batch_telemetry.py reports/*/batch-outcome.json
```

The totals count each repository, run and attempt once. Candidates group by
repository, captured base and candidate SHA. Each keeps the first actionable
job and latest validation, promotion and documentation publication results.
A promoted candidate stays promoted through a publication retry. First-parent
commits above the base count once across candidates. Carried changes are those
seen in more than one candidate. Missing history or more than 100 changes
makes that change set unknown. The counts describe the supplied reports only.

Replay the historical captures and recovery cases offline with
`PYTHONPATH=scripts/python python3 -m unittest test_batch_outcome test_batch_evidence`.
The [comparison review](../architecture/engineering-quality.md#one-interpretation-of-batch-evidence)
explains the observed differences.

### Stop a failed batch early

Any failed suite job rejects the candidate, so the batch's remaining jobs only add
diagnostics. The **Watch for failed suites** job runs trusted `main` code beside the
suites and polls the run's jobs every minute. When a suite job (`native / ...`,
`windows / ...` and so on) fails, times out or fails to start, the jobs still
running get 30 minutes from that first failure to report (`STOP_GRACE_SECONDS` in
`scripts/python/batch_ci.py`). The native **Ubuntu Clang** aggregate gate does not
start that period by itself: every real failure it reports is a failed job of its
own, and a job that only found no runner is [retried](#retry-jobs-that-found-no-runner). After that, its
**Cancel failed batch** step cancels the run as soon as another batch run waits for its place, `develop` has
changes that no batch attempted, and every failed job
[has a declared fix](#start-the-next-batch). A candidate containing the fixes then does
not wait for the longest sanitizer and macOS jobs. Until all three hold, the batch keeps
running and reports those jobs. Batches used to stop even with nothing to follow them: from 2026-12-23 09:00
to 2026-12-24 03:00 UTC none finished its Linux sanitizer or macOS native jobs.
In measured batches, deterministic failures
appeared within 3-13 minutes and every job except the sanitizers and macOS native
backends ended within about 45, so most failures still appear in one run.

The declared fixes became a condition because a scheduled run nearly always waits, so
most red batches were stopped for one that failed the same way. From 2026-12-25 to
2026-12-27 the watcher stopped seven batches. Five of them had failures without a
declared fix, and stopping them cut off 25 suite jobs. One was batch 52074660303: the
scheduled batch after it repeated four of its five failures and took hours to reach a
race in the third sanitizer shard, which the stop had cut off. The cost is that a red
batch without fixes holds the slot until it ends. If a fix was merged without a
declaration, add the `Batch-Fix:` line to that merged PR's description, or cancel the
batch by hand.

The watcher cancels the run itself because it already has a runner. The separate job that
used to do this waited 36 minutes for one in batch 52170809548, while the rejected batch
kept its runners.

A batch whose first failure comes 75 minutes or more after its suites started
(`LATE_FAILURE_SECONDS`) is not stopped, even for a waiting batch. By then only the longest jobs are still
running, and stopping would discard results that took hours to produce; a failure
in one of them would then wait for another batch to appear. Of 55 batches that failed
between 2026-12-09 and 2026-12-22, 16 had their first failure that late. The first
failure decides: later failures do not extend a batch that failed early.

A stopped run shows as cancelled. Its failed jobs, not the jobs cancelled to stop
it, are the batch failures: [develop health](#develop-health) treats it as red and
fix PRs name those jobs. Jobs that had not started, such as installed host tooling
and macOS documentation tools waiting for native validation, report only on a
later candidate. The watcher
fails open: if job listings stay unavailable, it cannot tell whether a batch is waiting
or it reaches its 330-minute limit, the batch finishes normally.

A stopped batch must also free its slot. On 2026-12-27 three stopped batches held it
for 21 to 50 minutes more: the **Ubuntu Clang** gate, **Prune superseded caches** and
**Start the follow-up workflows** ran one after another, and each waited for a runner.
A cancelled batch therefore skips the gate, which could only repeat that it cannot
promote, and the pruning, which the next batch's watcher does when it starts. Only a
[batch that `GITHUB_TOKEN` started](#follow-up-workflows-of-an-automatic-batch) still
queues its follow-ups. A cancelled pull-request run keeps its gate, which is a required
check. These conditions apply once `main` has them.

After validation, a separate job checks out the original trusted `main` revision
and mints a fresh repository-scoped GitHub App credential. The trusted snapshot
job uses a separate short-lived App token only to read refs and record the attempt.
Test jobs receive no App credential or inherited secrets. Promotion rechecks that `main` is unchanged,
that the candidate descends from it, and that the candidate remains in `develop`'s
history. Git verifies ancestry again and pushes exactly that commit with an
explicit expected-old-SHA lease. A concurrent `main` update rejects the push;
there is no rebase, squash, new merge commit or non-fast-forward promotion.

The validated wiki/embedded editor artifact is published after promotion, without
rebuilding it. A publication failure leaves the promoted source intact and the
previous website available; rerun the publication job. Promotion does not trigger
another native, SDK or wiki build on `main`. Batches run in the `main` cache scope
and save compiler entries under the candidate SHA, warming caches visible to PRs.
The separate performance and release workflows retain their existing schedules
and explicit publication policies. Standalone nightly native/browser runs retain
Q1 advisory analyzer coverage. Batches skip the advisory macOS analyzer job and
advisory analyzer steps; required inventories and clang-tidy remain mandatory.
Linux builds/tidy use four workers and native macOS jobs use three. The uncached
build-time budget retains two workers for comparable measurements.

### Publish prebuilt SDKs after promotion

After **Promote validated candidate** succeeds, **Request prebuilt SDK publication**
dispatches `sdk-publish.yml` on `main` for the promoted commit and finishes. The
publishing workflow runs outside the batch, so its builds never hold the
`ludus-batch-promotion` concurrency group. A failed request is `continue-on-error`
and leaves the promotion and the batch result unchanged.
[ADR 0029](../decisions/0029-prebuilt-sdks-for-main.md) records the contract, and the
[project guide](project-sdk-workflow.md#prebuilt-sdks-for-promoted-main-commits)
describes how generated project CI consumes the releases.

`scripts/python/sdk_release.py`, run from the trusted `main` checkout, owns
each stage:

1. **plan**: refuses a commit outside `main`'s history and skips one whose
   `sdk-<commit>` release is already published.
2. **build**: one job per platform. The job installs the official LLVM archive
   that `config/sdk_toolchain.json` pins. The packaged commit's copy of that file
   wins; the trusted copy covers older commits that lack it. The macOS job also
   installs the pinned Slang and SPIRV-Cross, because its SDKs include compiled
   renderer shaders. The job then builds,
   installs and archives every published flavor from a second checkout of the
   commit. It rejects an installed SDK whose manifest names another commit,
   target, flavor or compiler.
3. **publish**: the only job with `contents: write`. It checks every archive
   against its build record and writes `ludus-sdk-release.json`. Then it creates
   a draft release, uploads the archives and then the manifest, and publishes
   the release.

The release notes list `Project-Change:` lines and merged pull requests since the
closest earlier published SDK in the commit's history. They are read from Git, and
a failure to read them is a warning in the notes and the log, not a failed
publication. AGENTS.md says
[when to write a `Project-Change:` line](../../AGENTS.md#record-changes-that-projects-must-follow).

The workflow names no platform or flavor. `ludus_tools/published_sdk.py`
lists them, and generated project CI reads the same module.

A published release is never replaced. One publication runs at a time. While it
runs, GitHub keeps only the newest pending request, so a promotion that is quickly
superseded may get no release. Dispatch the workflow by hand to publish a
promoted commit that has none, or to backfill an earlier one:

```bash
gh workflow run sdk-publish.yml --repo The-Ludus-Project/Ludus --ref main -f commit=<40-character main commit>
```

To move published SDKs to a new LLVM patch, update `config/sdk_toolchain.json`
with an official archive. Use a patch that LLVM publishes for both Linux X64 and
macOS ARM64, and take the size and SHA-256 from the release asset.
`test_sdk_release` checks that the pin uses one patch of the major that
`config/tool_versions.json` pins. Batch CI keeps using Homebrew and apt LLVM; only
published SDKs and the projects that consume them use the pinned archive. Like
every coordinator change, the dispatch job reaches batches only after promotion,
and its first dispatch happens in the batch after the one that promotes it.

### Run focused MCMC Vulkan parity

The native `ci` workflow has a manual `mcmc_vulkan_parity_only` input for the
MH/Jump Restore CPU oracle, GPU parity kernel and both cooked template
configurations. Dispatch it on the exact review branch:

```bash
gh workflow run ci.yml --ref <branch> -f mcmc_vulkan_parity_only=true
```

This mode uses Ubuntu 24.04, the pinned native/shader toolchains, Mesa Vulkan and
`VK_LAYER_KHRONOS_validation`. Skipped parity/capture cases and Vulkan validation
errors fail the job. Its `mcmc-vulkan-parity` artifact records the tested commit,
adapter details, emitted SPIR-V/compiler manifest and complete CPU/parity/HDR-capture logs. Mesa software-device
evidence validates Vulkan execution; it does not establish hardware-GPU performance.
The estimator profile and numerical tolerance belong to the
[template contract](render-graph-authoring.md#use-the-rao-blackwellized-mh-template).

The focused dispatch skips the other native jobs and the aggregate gate. Its
skipped aggregate uses a separate check name, so it cannot replace the required
**Ubuntu Clang** check on the same commit. The
input has no effect on pull requests, scheduled runs or batch calls, and does not
promote a commit, publish a site or move the batch marker. It supplements the
required integration/batch checks.

## Activate the process once

The coordinator is disabled until `BATCH_CI_ENABLED=true`. These settings need a
repository/organization administrator; no credential belongs in Git or chat.
Finish them after the migration PR lands, before accepting ordinary PRs into develop.

1. Land the migration PR through the existing `main` merge queue and drain or
   remove the remaining old queue entries before switching processes. Activation
   is complete: the `merge_group` triggers, the reduced tier for PRs targeting
   `main` and its `ci:full` label have since been removed from the workflows.
2. Use the existing `develop` branch. After landing, fast-forward it to main if
   it is behind; if it contains unique commits, merge main through a reviewed PR
   so those commits are preserved. Keep `main` the default branch.
   Protect `develop` against deletion and non-fast-forward updates; require PRs,
   existing review requirements, and these GitHub Actions checks: `Ubuntu Clang`,
   `Host tooling (ludus_tools) unit tests`, and `Public API documentation`.
   Do not require the skipped browser/wiki packaging checks on develop. Apply the
   Copilot review rule to develop as well. An integration merge queue is unnecessary;
   do not require every develop PR to rebase whenever develop advances.
3. Create a dedicated GitHub App and install it on this repository only. Grant
   **Contents: read/write**, **Workflows: read/write** and the automatic Metadata
   read permission. Workflow permission lets promotion include reviewed commits
   that change workflow files; no Administration, Actions or secret permission
   is needed. Disable webhooks if the App does not use them. Add its client ID
   as repository variable `BATCH_PROMOTION_APP_CLIENT_ID`.
4. Create the `batch-promotion` Actions environment, allow deployment from
   **main only**, and store the App private key there as environment secret
   `BATCH_PROMOTION_APP_PRIVATE_KEY`. Use no required reviewer for unattended
   promotion. The environment restriction is part of the credential boundary;
   do not put this key in an unrestricted repository secret. Keep the
   `github-pages` environment restricted to main too.
5. Replace the main merge-queue rule with promotion-only protection. Keep
   deletion and non-fast-forward rules in an invariants ruleset without an App
   bypass. Use a separate main ruleset with
   **Restrict updates**, allowing only the promotion App to bypass it, and main
   PR/status requirements with that same App as an **Always** bypass actor.
   Remove **Require merge queue**. Ordinary users and Actions' default token
   must not update main. Keep protections on develop and the marker independent so
   a main-only App bypass does not grant access to them.
6. Give `ci/last-batch-attempt` its own ruleset restricting creation, updates and
   deletion to the same App, with non-fast-forward protection. This ref records
   attempts, including failures, not successful qualification. The trusted snapshot
   job uses the main-only environment to mint its own short-lived App token. The
   App credential remains restricted to snapshot and promotion.
7. Set repository variable `BATCH_CI_ENABLED=true`. Retarget remaining feature
   PRs to develop. The next real develop change starts full validation;
   use **Actions → Batched integration and promotion → Run workflow**, selecting
   main, to start sooner. Confirm the first candidate, all required suites, exact
   promoted SHA and Pages deployment in that run before declaring rollout proven.

GitHub's [scheduled workflow contract](https://docs.github.com/en/actions/reference/workflows-and-actions/events-that-trigger-workflows#schedule),
[reusable workflow contract](https://docs.github.com/en/actions/how-tos/reuse-automations/reuse-workflows),
[App-token action](https://github.com/actions/create-github-app-token), and
[Git push lease contract](https://git-scm.com/docs/git-push) inform this workflow.
The administrator must verify ruleset interactions before enabling promotion;
a missing permission or denied push fails rather than weakening the protections.

## Develop health

While a batch is red, follow the admission table below. **Develop health**
reports that decision. GitHub enforces it only when the check is required.
The [December review](../architecture/engineering-quality.md#ci-reliability-review)
found it advisory. Until enforcement is verified, maintainers should check the
latest batch and refresh a stale result before accepting a PR.

The **Develop health** job in `develop-health-gate.yml` runs on every pull
request targeting `develop`, alone in its workflow (see
[pull-request runner budget](#pull-request-runner-budget)). It reads completed `Batched integration and promotion` runs on `main`,
newest first, and uses the latest *validated* batch: one whose suites ran. Ticks
that captured nothing, failed captures and ordinary cancellations are skipped.
A batch [stopped early](#stop-a-failed-batch-early) by **Cancel failed batch** is
red. A batch that is still running is red as soon as a suite job fails, because it can
go on for hours; its list of failed jobs then grows until it ends. If GitHub marks a
running job cancelled and annotates it with an execution timeout, Develop health counts
that job as failed. GitHub also marks a whole run cancelled when one job found no runner;
such a batch is red if it ran to its end and another suite job failed. A batch
whose suites all passed is green even if its promotion then failed. If no
validated batch appears within the scan bound, develop is treated as open. If
GitHub returns an empty or incomplete list of batch runs or jobs, the check fails
instead; re-run it once GitHub answers normally.
Because the gate reads run history rather than coordinator state, it applies as
soon as it reaches `develop`. A batch in which only **Ubuntu Clang** failed, because the
batch was cancelled by hand or a job found no runner, rejected nothing: the gate then
uses the batch before it.

| Develop | Pull request | Result |
| --- | --- | --- |
| Green | Any | Passes |
| Red | Documentation-only, and no `wiki` suite failed | Passes |
| Red | Declares fixes for failed batch jobs, with evidence on its head commit | Passes, listing the jobs still red |
| Red | Anything else | Fails, naming the failed batch jobs |

To submit a fix while develop is red:

1. Add one line per batch job the PR fixes to its description, using the job
   name exactly as the failed batch reports it:

   ```text
   Batch-Fix: native / ASan and UBSan
   ```

   A fix declares only the jobs it repairs; independent failures can be fixed by
   separate PRs. Prefer reverting the offending change when it is identifiable.
2. Merge current `develop` into the branch. The evidence must contain the last
   attempted batch candidate (`ci/last-batch-attempt`), so it exercises the fix
   on top of the code that failed.
3. Dispatch the workflow that owns each declared job on the branch. The gate
   reports the exact command, which runs only the failed job where the workflow
   can, for example:

   ```bash
   gh workflow run ci.yml --ref <branch> -f validation_tier=full -f evidence_job=sanitizers
   ```

   A full `ci.yml` dispatch occupies about 20 shared runners for over an hour,
   which every other pull request then waits behind. The `evidence_job` input
   runs **Classify changes**, the selected native job (every matrix shard) and a
   gate named **Evidence gate (<job>)**. That gate requires every other native job
   to be skipped. It never satisfies a declared `native / Ubuntu Clang`, which
   still needs the full dispatch, as do names the gate cannot map to one native
   job. Dispatch once per declared native job; scoped dispatches of different jobs
   queue in separate groups. The Windows Editor lanes use `-f editor_only=true`.
   The WARP reference lane runs hybrid shadows and the RT1 comparisons with `-f reference_only=true`.
   The MSVC Ninja source-runtime lane uses `-f ninja_only=true`.
   `-f compile_only=true` compiles without running tests, so it is no evidence for these lanes.
   The MSVC source-runtime AddressSanitizer lane uses `-f runtime_asan_only=true`.
   The Windows Development runtime SDK lane uses `-f runtime_sdk_development_only=true`.

   The prefix selects the workflow: `native` is `ci.yml`, `sdk` is
   `project-sdk.yml`, `wiki` is `wiki.yml`, `browser` is `webgpu-probe.yml`,
   `wiki-macos-intel` also uses `wiki.yml` and `threading-windows` uses
   `threading-platforms.yml`. The retired suites `wiki-macos` and `threading`, which batches
   report until the [change that removed them](#macos-runner-images) is promoted, use the
   same two workflows. The `windows` workflow is
   `windows-direct3d12.yml` and `recovery` is `filesystem-recovery.yml`.
   Branch dispatches never deploy the wiki or promote.
   For browser compile-and-package evidence, use `-f compile_and_package_only=true`.
   **Packaged browser tests (software GPU)** uses `-f browser_tests_only=true`, which runs
   compile-and-package with the batch's checks and then the packaged tests. A full dispatch
   also runs the advisory analyzer review, which batches skip, and no longer fits the
   compile-and-package job's original 40-minute limit. Check the timeout in the
   workflow revision used for the run. [PR #4237](https://github.com/The-Ludus-Project/Ludus/pull/4237)
   raises it to 50 minutes after promotion.

   Batches use `main`'s job names. When `develop` has merged a batch job into
   another one that runs the same tests, a branch dispatch runs only the new
   job. The gate accepts that job as evidence until promotion: for example,
   **Packaged browser tests (software GPU)** proves the old **Renderer browser
   tests** suites. When only some steps moved, the old job still exists; the gate
   prints both dispatches and accepts either, so dispatch the one that runs the
   failed step. `develop_health.py` lists each pair in
   `PENDING_PROMOTION_SUCCESSORS`. Remove an entry once `main` defines the new job.
4. When each declared job has succeeded on the PR's exact head commit, re-run
   the **Develop health** check. Editing the description re-runs only that check.

The latest matching dispatch on the exact head decides each job. A newer
failed or pending job supersedes an earlier success. A different scoped
dispatch that skips that job leaves its evidence intact.

Evidence runs the branch's own workflow definitions. Review workflow edits in a
fix PR: a changed job cannot prove itself. Batches run `main`'s definitions, so a
job renamed on `develop` since the last promotion has no matching evidence job;
the maintainer decides whether to waive that batch. Evidence requires a branch
in this repository, since fork dispatches do not run here.

### Refresh and measure open pull requests

Once the workflow definitions reach `main`, **Watch for failed suites** dispatches
`develop-health.yml` on the first independent failure and on a changed set.
The watcher coalesces sorted names within a run attempt. A cancelled job
triggers a refresh when its annotation confirms an execution timeout. An
aggregate failure or a lost runner alone leaves the previous decision intact.
Cancelling a run preserves independent failures already recorded in that attempt.
If a cancelled rerun replaces a rejection and establishes no decision, the reader
restores the preceding batch's health. The existing completion signal reconciles
missed updates and recovery. A dispatch failure
warns and retries on the next poll without changing validation or promotion.

Only trusted `main` runs the writer. It reads the current batch and open PR heads
and requests only the matching **Develop health** job. It ignores superseded
signals and completed checks started after the change. A job that started
before the change can still report stale green. Busy checks get one more pass
after 30 seconds. Check the workflow summary for missed heads and rerun each
affected gate. A maintainer can dispatch **Develop health re-evaluation** on
`main` without inputs to force a refresh of every open PR, including after a waiver.

To measure results without requesting reruns, use a token with read access to
repository contents, pull requests, Actions and checks. Run this after each
change and again after the requests settle.

```bash
export GITHUB_REPOSITORY=The-Ludus-Project/Ludus
export GITHUB_TOKEN="$(gh auth token)"
python3 scripts/python/develop_refresh.py observe
```

Record the run, attempt, failed names, stale heads, busy jobs and unknowns.
The summary reports nearest-rank p95 from the last failed job's completion
(or recovery run update) to the completed gate on each pre-existing PR run
that was rerun. New PR runs and unfinished checks supply no latency sample.
A timestamp is a freshness estimate. Confirm the gate summary names the right
batch and failures before accepting a change. Refresh is asynchronous.

For an infrastructure failure, a maintainer can set the repository variable
`DEVELOP_HEALTH_WAIVER` to the failed batch run ID, then dispatch the
re-evaluation. The waiver opens develop only for that run; the next red batch
closes it again. Dispatch the coordinator with **retry** as described below, and
clear the variable once a batch passes. Agents never set waivers.

### Stage required Develop health

Keep the [rollout](https://github.com/The-Ludus-Project/Ludus/issues/4267)
**advisory** through rehearsal. With the environment above, run the read-only
comparison for the intended phase. It combines active branch rulesets and the
classic protection summary. It never changes repository settings.

```bash
python3 scripts/python/develop_rules.py --phase advisory
```

The [activation](#activate-the-process-once) checks are **Ubuntu Clang**,
**Host tooling (ludus_tools) unit tests** and **Public API documentation**,
all from GitHub Actions (app 15368). Exit 0 means the contexts and providers
match. Exit 1 reports drift including unexpected providers or unbound checks.
Exit 2 means incomplete metadata or permissions. Resolve unknowns with the
branch administrator even when some drift is already visible.

1. Record the green qualification, workflow revision and manual admission
   decisions on the issue. Replay the gate with
   `PYTHONPATH=scripts/python python3 -m unittest test_develop_health test_batch_ci`.
   During red, compare an ordinary PR with a proven repair on its current head.
   Check the evidence run, remaining failures and actual PR merge boxes. Keep
   manual admission until CI maintainers have resolved false blocks, checked
   stale and missing results and measured refresh p95 below five minutes.
2. After review, the branch administrator adds only **Develop health** from
   app 15368 to the effective requirements for `develop`. Preserve the other
   three checks, bypass policy and review rules. Run
   `python3 scripts/python/develop_rules.py --phase required`. On real PRs,
   check the required list and merge box as a non-bypassing reviewer. With
   all other requirements met, verify an ordinary change is blocked during
   red, a proven repair passes, and a fresh green recovery clears the block.
   Record links, head SHAs and observations. A reported check or a clean Git
   merge alone cannot establish enforcement.
3. On a confirmed false lockout, save the head, gate and evidence links.
   The administrator removes only the new requirement, repeats the advisory
   audit and verifies the original three checks still block on failure.
   During recovery, manually compare the latest failed jobs, current PR head
   and evidence against the admission table before each merge. Hold unknown
   decisions, refresh stale checks and repeat rehearsal before restaging.

## Recover a failed batch

Validation failures or cancellation before promotion keep main and its deployed
documentation unchanged. Cancellation does not undo a promotion already in flight
or completed. Inspect the failing suite and its artifacts. Fix or revert the offending change
through a develop PR; split or bisect a large batch when the source is unclear.
Changes accepted while the run was active remain eligible for the next snapshot.

The scheduler will not repeatedly run heavy CI for an unchanged attempted SHA.
Such a tick, like one with no new changes, captures nothing. Its **Mark run as
not validated** job then cancels the run, so the run list shows it as cancelled
rather than green. It carries a **No promotion this run** notice and job summary
naming the reason; only **Promote validated candidate** succeeding means main advanced.
A run that could not be cancelled fails instead; neither result is a passing batch.
After an infrastructure failure, dispatch the coordinator on main with **retry**
enabled. This reruns every required suite before another promotion attempt;
never push main manually or mark failed checks successful. If main moved during
validation, retry against its new base. If develop diverged, reconcile it through
reviewed merges; do not reset either branch or rewrite other contributors' work.
Set `BATCH_CI_ENABLED=false` to stop new snapshots. An already active batch is
unaffected; cancel that run explicitly if it must not promote.

If source promotion succeeded but documentation publication failed or was skipped,
check **Publish promoted documentation** separately from **Promote validated
candidate**. An intentionally skipped optional recovery job must not suppress
publication after successful promotion. Failed, skipped or cancelled promotion
must never publish a candidate's artifact. Confirm both jobs succeed, then open
the deployed site and check the changed content before declaring publication proven.

Rerun a failed publication job while its validated artifact is available. Check the artifact's actual expiry. The
[14-day retention change](https://github.com/The-Ludus-Project/Ludus/pull/4246)
applies to new uploads once the trusted workflow includes it. GitHub
[reruns](https://docs.github.com/en/actions/how-tos/manage-workflow-runs/re-run-workflows-and-jobs)
use the original workflow revision; a coordinator repair therefore needs promotion
and a later batch to verify its new behavior. To rebuild and publish the current
stable documentation explicitly, select **Actions → Ludus Wiki → Run workflow**
and choose **main**. That workflow revalidates the wiki and browser payload before
deployment; it does not promote a new source commit.

### Trace a repair across batches

Start with the failed run ID and attempt. Take the frozen `develop` SHA from the
[batch outcome report](#read-the-batch-outcome-report) or the **Capture develop
candidate** log. The coordinator's `head_sha` identifies the workflow on `main`.
Search PR descriptions for the run ID and the failed job's `Batch-Fix:` line.
Compare the time each job finished on the exact PR head with the PR's merge
event. Check the review record separately.

Walk subsequent coordinator attempts in order. For each candidate with passing
required suites, verify that it contains the merge and that the repair still
applies. Set the variables below to the four recorded SHAs. For a merge PR,
each ancestry check should exit zero. Inspect the log for later reversals.

```bash
git merge-base --is-ancestor "$failed_candidate" "$repair_head"
git merge-base --is-ancestor "$repair_head" "$repair_merge"
git merge-base --is-ancestor "$repair_merge" "$validated_candidate"
git log --oneline --ancestry-path "$repair_merge..$validated_candidate"
```

#### Two decisions from the macOS failure

For a blind replay, give a second maintainer the
[recovery guide before this exercise](https://github.com/The-Ludus-Project/Ludus/blob/725b70064e57bcbc0818d2238da69ce315807f61/docs/development/continuous-integration.md#recover-a-failed-batch)
and the first snapshot below. Reveal the second only after recording their
answer. Then reveal the timeline and compare their decisions with the records.
Record a missing link only if it changed a decision or required later evidence.
Use the IDs as citations because live pages show later results. At each
cutoff ask which action is permitted next, which record supports it and what
remains unknown. Keep the exercise read-only. All times are UTC.

1. **2026-11-12 00:34:06.** In run 43111873218, capture job 130829720834
   froze `253c2f61accc8dad505dd28e11c49d450f17f0e5` at 22:27:59 the previous
   day. Job 130855817230, **native / macOS native backends and diagnostics**,
   just failed. CTest reported a compute pipeline creation failure in
   `ludus_renderer_metropolis_parity`, a 120-second `ludus_compile_policy`
   timeout and a Properties layout failure in `ludus_editor_tests_0`.
2. **2026-11-12 03:13:25.** The Ubuntu Clang aggregate reported the failed
   macOS dependency at 00:34:16. Promotion was skipped. PR #1312's Develop
   health job 130905139158 failed at 01:23:06. The PR merged at 01:25:33.
   Run 43134442495, job 130906257602, captured that merge,
   `3b2e4f8c12e5b3eb3c7d19530ef5068d3827fb38`, at 01:26:02.
   On PR head `4abf6f40832308e39820df9c1ad88421388bc775`, native dispatch
   43132691162 just finished. Its macOS job 130917799501 passed at 03:13:16
   and Ubuntu Clang job 130946112245 passed at 03:13:24.

#### Compare the decisions with the records

**First decision.** Reject the [captured candidate](https://github.com/The-Ludus-Project/Ludus/actions/runs/43111873218/job/130829720834)
and investigate the [first failed suite](https://github.com/The-Ludus-Project/Ludus/actions/runs/43111873218/job/130855817230)
before choosing a fix or revert. The job conclusion establishes failure even
while other jobs are running. The responsible change and any repair are still
unknown. The later [aggregate](https://github.com/The-Ludus-Project/Ludus/actions/runs/43111873218/job/130885612025)
reported `macos-compile: expected success, received failure`.
[Promotion](https://github.com/The-Ludus-Project/Ludus/actions/runs/43111873218/job/130898405950) was skipped.

**Second decision.** The [macOS](https://github.com/The-Ludus-Project/Ludus/actions/runs/43132691162/job/130917799501)
and [Ubuntu Clang](https://github.com/The-Ludus-Project/Ludus/actions/runs/43132691162/job/130946112245)
results support the repair on the branch. For an open PR the next step would
be to recheck [Develop health](#develop-health). Here
[PR #1312](https://github.com/The-Ludus-Project/Ludus/pull/1312) had already
merged. Wait for the captured batch. Qualification and promotion remain unknown.
The [gate log](https://github.com/The-Ludus-Project/Ludus/actions/runs/43134106628/job/130905139158)
links the failed run to the exact head and records missing macOS evidence.
The later passes cannot justify the earlier merge. The PR describes reusing
the Metal pipeline and compiler probes and waiting for the Properties layout
to settle. Its local results have no independent completion timestamps.

**Outcome.** [Run 150](https://github.com/The-Ludus-Project/Ludus/actions/runs/43111873218)
and [run 151](https://github.com/The-Ludus-Project/Ludus/actions/runs/43134442495)
were consecutive first attempts with the same workflow base `ad1af0206`.
The failed candidate is an ancestor of the PR head, the second parent of the
merge. [Run 151 captured that exact merge](https://github.com/The-Ludus-Project/Ludus/actions/runs/43134442495/job/130906257602).
Its [macOS suite](https://github.com/The-Ludus-Project/Ludus/actions/runs/43134442495/job/130923399512)
passed at 03:32:02 and [aggregate](https://github.com/The-Ludus-Project/Ludus/actions/runs/43134442495/job/130952970874)
at 03:32:10. The [promotion step](https://github.com/The-Ludus-Project/Ludus/actions/runs/43134442495/job/130964140266)
advanced `main` to `3b2e4f8c1` at 04:04:13, confirming the
[#1316 recovery](https://github.com/The-Ludus-Project/Ludus/issues/1316).

| Interval on November 12 | Elapsed | Evidence boundary |
| --- | --- | --- |
| First failed job to recorded merge | 51m 27s | Job completion 00:34:06 to PR `merged_at` 01:25:33. [Submitted reviews](https://api.github.com/repos/The-Ludus-Project/Ludus/pulls/1312/reviews) are empty. Time to a confirmed **reviewed** merge is unknown. |
| Merge to first qualifying batch completion | 2h 38m 59s | 01:25:33 to 04:04:32. [Run start](https://api.github.com/repos/The-Ludus-Project/Ludus/actions/runs/43134442495) 01:25:44 plus [run duration](https://api.github.com/repos/The-Ludus-Project/Ludus/actions/runs/43134442495/timing) 9,528 seconds includes publication. |

**Control.** [Run 152](https://github.com/The-Ludus-Project/Ludus/actions/runs/43142025613)
queued during validation. Its [capture log](https://github.com/The-Ludus-Project/Ludus/actions/runs/43142025613/job/130964339093)
says `main` had advanced. It captured nothing, ran no suites and
[skipped promotion](https://github.com/The-Ludus-Project/Ludus/actions/runs/43142025613/job/130964412896).
The existing [stale-run fixture](https://github.com/The-Ludus-Project/Ludus/actions/runs/43303086030/job/131506719541)
shows the same notice and [skipped promotion](https://github.com/The-Ludus-Project/Ludus/actions/runs/43303086030/job/131506846487).
Neither cancellation provides recovery evidence.

#### Check whether a revert survived

On November 19, 2026, [batch 44561031375](https://github.com/The-Ludus-Project/Ludus/actions/runs/44561031375/job/135690088939)
captured `edd57793e35ae1d53d3df3265576c892316983a9`.
[Sanitizer shard 3/4](https://github.com/The-Ludus-Project/Ludus/actions/runs/44561031375/job/135690624081)
failed first at 16:07:48 on a shader tool download. [Playable web samples](https://github.com/The-Ludus-Project/Ludus/actions/runs/44561031375/job/135695894639)
finished at 16:14:12 after a timeout in `editor_world_edit.mjs`.
[PR #2009](https://github.com/The-Ludus-Project/Ludus/pull/2009) targeted only
the latter by reverting [#1989](https://github.com/The-Ludus-Project/Ludus/pull/1989).
The PR merged at 21:05:45, 4h 57m 57s after the first failure. Its [head job](https://github.com/The-Ludus-Project/Ludus/actions/runs/44593429989/job/135812289998)
failed a different folder-save assertion. The [merge candidate](https://github.com/The-Ludus-Project/Ludus/actions/runs/44615321098/job/135882330848)
`f9a5d8e39` passed [web samples](https://github.com/The-Ludus-Project/Ludus/actions/runs/44615321098/job/135887918318)
but [failed macOS](https://github.com/The-Ludus-Project/Ludus/actions/runs/44615321098/job/135903401946).

The first later [candidate](https://github.com/The-Ludus-Project/Ludus/actions/runs/44871868793/job/136747967220)
to [reach main](https://github.com/The-Ludus-Project/Ludus/actions/runs/44871868793/job/136785313266)
on November 21 was `81886bd7d27e1bf26712c7fc0e92d44c0ab34760`.
Its history contains #2009 **and** [the reversal](https://github.com/The-Ludus-Project/Ludus/commit/115acfbb75d5c15247044871741371379a013502)
in [#2050](https://github.com/The-Ludus-Project/Ludus/pull/2050), which restored
the test with a fix. The [passing job](https://github.com/The-Ludus-Project/Ludus/actions/runs/44871868793/job/136748142097)
therefore cannot establish qualification of the revert. Exclude it from recovery
timings.

## Change routing

The shared change-scope action tests routing before classifying the complete
change. PRs compare the merge base with their head; legacy queue runs compare the
queue base and candidate. Integration PRs select the cheap `integration` tier;
legacy main PRs keep their earlier fast tier, and legacy queue/batch runs select
`full`. Standalone scheduled native runs select `nightly`, including advisory
analysis, and [leave out what already passed on the commit](#repeated-nightly-runs). Manual native runs default to `nightly`; choose `validation_tier=full`
when dispatching `ci.yml` to reproduce the batch's required native qualification
without the separate advisory nightly reports. This choice affects only
standalone manual native runs; PR and batch routing ignore it. For qualification,
leave `mcmc_vulkan_parity_only=false`; that separate diagnostic option runs only
its named parity lane. Scheduled and
manually dispatched batches always run full native validation, including a
documentation-only batch.

The documentation exemption for individual PRs is an explicit allowlist in
`scripts/python/ci_scope.py`: docs, the README, MkDocs and pinned Doxygen inputs,
and owning API/wiki tools. Unknown paths, mixed changes, malformed metadata and
missing comparisons require native routing. Rename detection is disabled so a
move into docs does not hide an engine change. The `Ubuntu Clang` gate checks the
complete job inventory and requires exactly the successes/skips selected by the
tier. It requires **macOS Objective-C++ analysis** to succeed exactly when an
integration PR changes a present `.mm` source (`objcxx_changed`), and to be
skipped otherwise. Missing outputs or failed/cancelled dependencies fail the gate; the only
exception is a superseded pull-request run, described below.

### Repeated nightly runs

`main` keeps its commit until the next promotion, so consecutive nights can meet the
same commit. A scheduled `ci.yml` run first looks for an earlier scheduled run of the
same commit that passed. If there is one, **Classify changes** names it in a notice,
the native jobs are skipped and **Ubuntu Clang** passes. A commit whose nights all
failed or were cancelled runs again, and so does one whose run history cannot be read.
Batches, pull requests and manual runs never skip this way.

The batch that promoted a commit ran every nightly job except the advisory analysis and
the [nightly sanitizer suites](#nightly-sanitizer-suites).
**Promote validated candidate** records that as a **Batch validation** commit status
linking to the batch. A scheduled run that finds this status, and confirms that the link
is a batch run on `main`, runs only **macOS analyzer baseline**, the advisory analyzer
step of **Clang static analysis** and **Nightly ASan and UBSan** (`advisory_only`).
**Ubuntu Clang** requires these jobs
and rejects any other that ran. Nightly run 52135996751 spent about 19 runner hours on
2026-12-27 repeating the batch that had promoted `8de1a98f6` the evening before, at the
busiest time of that day; its macOS analysis took 1.6 of them. If the status is missing or cannot be read,
the night runs everything. Recording it never affects the promotion.

From 2026-12-10 to 2026-12-22, 14 nightly runs tested `4baf83ad6`: ten passed,
including the first, and four failed. This rule would have skipped the other 13. Each
takes about 15 runner hours from the
[pool that pull requests and batches share](#pull-request-runner-budget).
Repeating a passing commit can also expose an intermittent failure
or a changed runner image; batches run the same jobs except those three, so
they remain that check. To repeat a night on purpose, dispatch it:

```bash
gh workflow run ci.yml --ref main
```

### Generated sources

Some generated files are checked in because builds without their generator still
consume them, such as the SDK `.luslh` headers that only Slang-linked
shader-worker builds can regenerate. Each has a freshness CTest that fails when
the checked-in copy differs from what its inputs generate, and carries the
`generated-source` label. The **Editor, shader worker and unit tests** job runs
that label right after its build on every tier, integration pull requests
included, so a change to an input that leaves its generated file stale fails
before it reaches `develop`. Earlier the check ran only with the batch's unit
tests, and stale `scene_shader.luslh` headers reached `develop` three times.

The step adds no build work: it runs CTest on the tree the job already built, and
`lusl_declarations_tests` took 1.5 s of a 25-38 minute job. Labelled tests must
stay that cheap. They compare files with tools the build already produced, declare
a `TIMEOUT` of at most 120 s and use no CTest fixtures, whose setup tests would
also run on every pull request.

A new checked-in generated file follows the same contract: a `--check` freshness
test labelled `generated-source`, and a build target that regenerates it, named in
the test's failure. `scripts/python/test_ci.py` (`GeneratedSourceCheckTests`)
rejects a generator `--check` test without the label, a labelled test without a
bounded timeout or with fixtures, and an Editor job whose check is missing,
gated by tier or placed before the build.

### Check LUSL formatting before building the Editor

From a clean Linux or macOS checkout with the host tools prepared by
`./init.sh`, run this from the repository root:

```bash
python3 tools/luslc/check_format.py
```

The command builds or updates just the host `luslc` from this checkout. To
reuse a native build, including on Windows, build its `luslc` target first
and pass `--luslc <path-to-executable>`. This option uses the binary as
provided. Rebuild it after compiler changes.

The check uses the repository root for style inheritance. It checks all
`.lusl` and `.luslh` files, including new and renamed files, in sorted batches
of up to 256. It skips `.git` and `out` directories at any depth. Run the
printed repair for an authored file, review the diff and repeat the check
until all batches pass. For a generated layout, fix the owner or generator
and run `python3 cmake/shaders/generate_lusl_layouts.py`. The separate
[generated-source checks](#generated-sources) still verify freshness.

On integration PRs the **Editor, shader worker and unit tests** job builds
`luslc` first in the configured build tree. **Check LUSL formatting early
(advisory)** reports failures before the full build, which reuses the target.
The required `luslc_tests` in the quick suite repeats the same repository
check. An early failure does not fail the job until that test runs, so read the
advisory step's log or its **LUSL formatting** warning a few minutes after the
job starts. The [hosted results](../architecture/engineering-quality.md#early-lusl-formatting-results)
record its cost, its agreement with the full test and what to review before
changing enforcement.

### Quick pull-request tests

The same job builds every unit and Editor test on every tier, but integration
pull requests used to run none of them. A change and the test that covers it then
met only in the batch, even when that test took a fraction of a second. Batch
44365236406 failed on a Shader API test that #1905 had made stale; the test took
0.06 s, and it failed on every platform.

Pull requests therefore run every quick test, without a list to maintain. A hand-kept
list had left out `ludus_scene_assets_tests`, which takes under 10 s and then failed seven
jobs of one batch. The **Run quick unit and Editor tests** step runs on every tier, right
after the generated-source check. `scripts/python/pull_request_tests.py` reads the built
tree's CTest entries and gives each `unit`, `editor` or `build-contract` test the earliest
stage it qualifies for:

| First stage | Tests | Where they run |
| --- | --- | --- |
| `pull-request` | No GPU, CTest fixture or resource lock, and no declared `TIMEOUT` above 120 s | Every pull request |
| `develop` | The other `unit` and `editor` tests without the `gpu` label | [After a merge](#checks-after-a-merge), with the `pull-request` ones |
| `batch` | `gpu` tests | The batch only |

`generated-source` tests have [their own step](#generated-sources). A `build-contract` test
that does not qualify for pull requests and has neither other label keeps the batch job that
already runs it. Pull requests run the tests four at a time, because none of them needs more
than a processor core, with a limit of 120 s for entries that declare none. The batch's full
unit and Editor run excludes the names the step selected, so each test still runs once there.

[`config/test_stages.txt`](../../config/test_stages.txt) names the few tests that qualify for
a stage but are too slow for it. Add one when it takes more than 10 s; the step prints a
warning with the line to add for a test that took more than 20 s beside three others. The
selection fails for an entry that no longer matches a test or that moves nothing. List what
a stage runs on a local build with:

```bash
out/host-tools/venv/bin/python scripts/python/pull_request_tests.py out/build/macos-clang-debug --ctest out/host-tools/venv/bin/ctest --output out/quick-tests.txt
```

A target that only macOS or Windows builds still first meets `ludus_compile_policy` in the
batch. `test_ci_scope.py` rejects an Editor job whose quick-test step is gated by tier or whose
batch run does not exclude the selection. Until this selection is promoted, batches use `main`'s
earlier definition, which reads `config/pull_request_tests.txt`; the script writes that ignored
file when it is given no `--output`.

Required checks use job conditions instead of workflow-level path filtering, so
branch protection receives a result even when expensive jobs are intentionally
skipped. The full batch retains native Debug/Development/Profile/Release, SDK
relocation, ASan/UBSan and TSan controls, static analysis, editor journeys, PCH,
uncached build budgets, browser backends and documentation tooling on both macOS
architectures. The independent public API check still enforces the shrink-only
legacy baseline against the captured main SHA.

### Pull-request runner budget

Every pull-request job waits for the same pool of GitHub-hosted runners as every
other open pull request, the [checks after a merge](#checks-after-a-merge) and the batch, whose suites
alone occupy about 22 Linux and Windows runners at their peak. The pool, not the
work, sets pull-request latency: on 2026-11-19, with about eight agent pull
requests open and no batch running, one pull request's jobs ran for 11 minutes
and waited 60 minutes for runners. Activity that changes no file therefore must
not start compile jobs, and a superseded commit must stop using runners.

- `ci`, `Ludus Wiki` and `project-sdk` run only for `opened`, `synchronize` and
  `reopened`. Each pull request has one concurrency group per workflow, and a
  newer run cancels the previous one, including the opening run when a push
  follows it.
- Editing the description or marking a draft ready changes no file and runs only
  `develop-health-gate.yml`, whose single **Develop health** job re-reads the
  `Batch-Fix:` declarations. Draft pull requests already run every check.
- Retargeting a pull request does not re-run its checks. Push or close and reopen
  it to validate against the new base.

`PullRequestRunnerBudgetTests` in `scripts/python/test_ci_scope.py` rejects any
other workflow that runs for description edits, ready-for-review, labels,
assignments or review requests, and any multi-job workflow that does. The
change-scope tests require each pull-request workflow's single cancelling group.

Before this rule, the workflows above ran for `edited` and `ready_for_review` in
groups named for the head commit that never cancelled. Each description edit
queued another run whose required gate held a runner while it waited up to 300
minutes for the earlier run, and a push left the opening run compiling a
superseded commit to completion.

The `Ubuntu Clang` gate still runs after cancellation. If a dependency was
cancelled, it reads this workflow's runs with the job's read-only `actions`
token. It passes only when a newer, uncancelled pull-request run of the same
workflow exists for the same head commit. That run publishes its own required
gate, which owns the result. Otherwise, or if the lookup fails, the gate fails
and asks for a rerun. Classification failures, failed jobs and unexpected skips
never consult other runs. Merge-group, scheduled, manual and batch runs never
treat cancellation as success. Other workflows' required checks are ordinary
jobs. A same-commit cancellation now needs a push and a reopen of one commit at
the same moment; re-run the cancelled run if it happens.

To recover a PR blocked by a cancelled or failed check left before this rule,
rerun that cancelled workflow run; its new attempt replaces the check in the
same check suite. Do not manually cancel a PR's newest run. The gate of the run
it replaced may already have passed while the newest run was pending, so the
commit has no validation until the newest run is rerun. Rerunning an older
commit's push run joins the push group and cancels the head's in-progress push
run; rerun the head commit's runs instead.

`.github/actions/native-setup` prepares only the job's selected preset. `CI=true`
enables warnings as errors without invoking the full `init.sh --ci` validation.
The profiling job disables compiler caching and retains its existing measurement
concurrency for comparable uncached profiles.

Ubuntu 24.04 runners do not package the pinned LLVM 23. Before installing
`clang-23` and its tools, Linux jobs run `scripts/python/llvm_apt_source.py`.
It registers only the `llvm-toolchain-noble-23` suite from apt.llvm.org, signed
by the committed and fingerprint-checked `config/apt/apt.llvm.org.asc`
([ADR 0025](../decisions/0025-llvm-toolchain-pin.md)). That suite serves only
its newest 23.1.x build. The macOS setup action installs `llvm@23` and `lld@23`
from Homebrew; init rejects either if `brew upgrade` moved it to another major.

The Linux native setup retries package index updates and package downloads with
a deadline per attempt. After the packages are cached, APT installs them locally
under the job's overall timeout. This keeps the network deadline from interrupting
dpkg while it unpacks or configures packages.
Workflow steps that install other packages use the same policy through
`bash .github/actions/apt-install/apt-install.sh <packages>`, never `apt-get`
directly: a stalled mirror otherwise holds a job until GitHub's six-hour default
timeout. `test_ci.py` rejects direct `apt-get install` and `apt-get update` in
workflows.

APT fails an index update when any configured source fails, including sources
that no Ludus job installs from. On GitHub-hosted runners both paths therefore
first run `.github/actions/apt-install/use-required-sources.sh`. It moves every
source file that names a host other than the Ubuntu archives or `apt.llvm.org`
out of `sources.list.d`. Batch 45920191091 lost every job when the hosted image's
`packages.microsoft.com` source answered 403. Self-hosted runners, the prepared
Linux image and developer machines keep their APT configuration.

### Linux pull-request image

The Editor and Clang analysis jobs on integration PRs look up the
Ubuntu 24.04 image for the checked-out merge revision. Its key covers the
Dockerfile, native package installer, LLVM source helper and signing key, tool
versions, shader lock and shader bootstrap. An ordinary source edit keeps the
same key. On a hit the jobs pull the resolved GHCR digest with read access.
LLVM, Qt, Wayland, Mesa and the pinned CMake, Ninja and Conan environment are
already installed. The Editor bootstrap verifies the image's shader archives
against the checkout's lock. Conan still checks the project lock and local
recipes, and CMake configures the current checkout. Setup configures the Editor
with verified shader tools. The explicit build step then compiles every default
target with the shader worker enabled.

When the exact image is missing or its lookup fails, the jobs run the checkout's
native setup on the hosted VM. A PR changing the image inputs also builds the
recipe and configures an Editor checkout in it during **Source formatting**.
After acceptance, **Develop cache and tests** publishes a missing image from
`develop` and warms the Editor build in that image. Only the publisher job
requests package write access. Manually dispatch that workflow on `develop` to
refresh Ubuntu packages within the same recipe. Full batch and nightly
qualification continue to use the hosted VM setup.

### macOS runner images

Native jobs use `macos-15` arm64. Host and documentation tooling separately check
`macos-15-intel`. The SDK deployment target remains `14.0`; a macOS 15 runner does
not establish macOS 14 runtime qualification. See GitHub's
[macOS 14 deprecation notice](https://github.com/actions/runner-images/issues/13518).

Native/SDK acceptance and the sanitizers start together. Strictly ordered, the
native job, which fails most often, reported about 45 minutes after the sanitizers
and made macOS the slowest path in the batch. The nightly analyzer starts after the
sanitizers. The CPU/GPU reference oracle cases (`ludus_renderer_reference: …`) run in
their own **macOS GPU reference oracle** job beside them: in one job they were 30 of
its 89 minutes, one at a time on one GPU (batch 44859003421). The wave-graph
template cases (`ludus_wave_graph_pixels: …`) run there too: they later took 30 of
the native job's 54 test minutes, which made it about two hours long while the
reference job took 64 minutes (batch 47728468857). That job configures the same
tree, restores the native job's compiler cache without saving it, and builds only
`ludus_renderer_render_tests` and `ludus_wave_graph_tests`, so `ci.yml` holds at
most three ARM runners.
The hosted runner sometimes fails pipeline creation for a large reference kernel
with "Compilation failed [CompilerError 2]", the compiler service's internal error.
The compiler service has a 500 MB soft memory limit, and the Metal backend compiles
compute libraries for size to stay under it; see
[Metal compute compile memory](../architecture/renderer-systems.md#metal-compute-compile-memory). The Metal backend attempts each compiler step four times with a
growing wait, but a process can still lose all four (batch 46340216577). The job
therefore runs its cases through `scripts/python/ctest_rerun_compiler_failures.py`,
as the macOS native job runs its tests: a failed case whose output has that error line
and exactly one failed assertion, the one the compiler failure aborted, runs once more
in a new process, with a warning annotation. Every other failure is final, including a
parity failure beside a compiler failure, and a case that fails again fails the job. A new
native job reaches batches only after promotion, so `ci_scope.py` lists it in
`PENDING_PROMOTION_JOBS` until `main` defines it; a test then warns that the entry can
go. It does not fail, because promotion alone makes the entry stale.
The nightly analyzer uses an explicit status
condition so a sanitizer failure does not suppress its evidence; cancelling the
workflow still stops it. All required results remain part of the promotion gate.
A batch asks for exactly those three ARM runners. ThreadSanitizer race detection, the
pinned butler installation and the ARM documentation tools used to be three more jobs of
about 4, 0.5 and 2 minutes, mostly repeated setup. In seven batches from 2026-12-22 to
2026-12-24, 18 of 41 ARM jobs found no runner, and one lost short job is enough to keep a
batch from promoting. They are now checks of the macOS native job, which was 29 minutes
shorter than the reference oracle job in batch 51206300424, so they do not lengthen the
batch. Two consequences follow. A fix for one of them dispatches the whole native job as
evidence. A documentation-only batch, which skips the native jobs, checks the documentation
on Linux and Intel macOS but not on ARM.

Hosted ARM capacity can still run out; see
[retry jobs that found no runner](#retry-jobs-that-found-no-runner). Host tooling, the Linux
wiki call, Intel documentation tools and Windows threading start at candidate capture
alongside the browser, Windows and recovery workflows. Intel documentation tools have 28 minutes for the cold Doxygen
source build and the same reference and offline checks as ARM. The Linux call builds and verifies the public API
and the browser editor, checks sample playback and uploads the Pages artifact.
Promotion waits for both wiki calls and Windows threading. Only the
post-promotion job deploys the candidate wiki.

#### Retry jobs that found no runner

When no hosted runner accepts a queued job, GitHub cancels it with the annotation
"The job was not acquired by Runner of type hosted even after multiple attempts".
On 2026-11-02 this cancelled native, sanitizer, analyzer and macOS documentation
jobs that were queued together. `.github/workflows/batch-runner-retry.yml` runs
trusted `main` code after a batch run completes without success. It re-runs only
jobs that were cancelled without a runner and carry that annotation, with the
jobs that depend on them; the others keep their results. GitHub re-runs jobs only in
a completed run, so the retried jobs ask for runners after everything else has
finished. A re-run attempt copies each job it does not run under a new id without
the original's annotations, so a later round still retries a copy whose name and
completion time match a job already found without a runner.

The retry waits five minutes and re-runs every such job in one round. It stops after
six rounds (`MAX_ACQUISITION_RETRIES` in `scripts/python/batch_ci.py`) and starts none
later than 5.5 hours after it began (`RETRY_LIMIT_SECONDS`), so an outage cannot hold
the promotion slot indefinitely. It used to stop after two rounds. Batch
52477526652 passed every suite except macOS ASan and UBSan, which found no runner
in three attempts, so its candidate was not promoted. A round without a runner takes 15
to 30 minutes, while a new batch takes about four hours and asks for every macOS runner
again. Batch 51246438429 lost two jobs when
each round re-ran only one: a newer batch started before the second round, and a
candidate with no failing test was not promoted. GitHub's only request for several
jobs at once re-runs the run's failed jobs, and its documentation does not say
whether that includes cancelled ones. If GitHub refuses the request or re-runs none
of the lost jobs, the retry re-runs one job per round as before.

A completed batch releases the promotion slot, so a waiting scheduled tick would
start the next candidate before the delay ends. A scheduled tick therefore captures
nothing when the previous batch lost jobs only for lack of a runner, completed
within the last 30 minutes (`RETRY_DEFERRAL_SECONDS`) and has a round left that the
retry can still start within its time limit. Its notice names that batch and `develop`
stays unattempted. A manual dispatch never waits, and a tick that cannot read the
previous batch captures as usual.

GitHub starts far fewer ticks than the schedule asks for: from 2026-12-20 to
2026-12-23 they came 3 to 10 hours apart. The retry therefore starts the held batch
itself when it ends, whether or not the retried jobs passed. It dispatches the
coordinator once, only when a tick's notice names the batch it retried and no newer
batch has started. The dispatched batch captures `develop` as a tick would and
captures nothing if `develop` has not changed since the last attempt. If the retry
cannot start it, **Retry jobs that found no runner** fails and says so; dispatch the
coordinator by hand. Two other automatic dispatches exist: the
[batch starter](#start-the-next-batch), and the replacement of a tick that waited while
`main` advanced, described under
[Integrate changes and promote a validated batch](#integrate-changes-and-promote-a-validated-batch).

The retry does not run when another job
failed, when **Cancel failed batch** stopped the run, or when a newer batch is
already validating a later `develop` commit. The native **Ubuntu Clang** gate
fails whenever a job it reads did not succeed, so neither the retry nor the
[early stop](#stop-a-failed-batch-early) treats that aggregate failure alone as
rejecting the candidate. When every round or the time limit passes without a runner,
**Retry jobs that found no runner** fails with a capacity error; dispatch the
coordinator with **retry** once capacity returns. Like every coordinator edit, the
retry starts only after it reaches `main`.

The coordinator's API reads, which the retry, the failure watcher and the batch
outcome share, repeat a request that GitHub answers with HTTP 500, 502, 503 or 504
or that loses its connection, up to four attempts with a growing wait
(`MAX_READ_ATTEMPTS` in `scripts/python/batch_ci.py`). Batch 46701580536's retry
stopped on a single 502 while listing jobs. A connection that GitHub closes before or
during its answer counts as lost: one such close ended batch 51922793372's failure
watcher after 98 minutes. Writes such as a job re-run are never
repeated, because a repeat could apply them twice, and other client errors fail at
once.

In a timing replay of [batch 43134442495](https://github.com/The-Ludus-Project/Ludus/actions/runs/43134442495),
early Linux wiki alone brings capture-to-promotion from 2h 38m 11s to 2h 22m 35s.
Starting Intel documentation and Windows threading at capture brings that
estimate to 2h 16m 22s. Intel documentation saves the additional 6m 13s on the
critical path. Windows threading finishes earlier and its result is available
while ARM validation is still running. The replay holds job durations and ARM
start times fixed and assumes the moved jobs can acquire runners at capture.

The native, sanitizer, and nightly analysis jobs prepare the Qt Editor with
`init.sh --with-editor --configure-editor-only`. Each job builds the Editor in
its own qualification configuration, includes the Behavior provider in the
same build, and runs the provider's CTest cases from the resulting tree.
The locked Conan install can reuse compatible packages from another macOS cache
when its own cache misses. Both qualification jobs save compiler outputs after
a successful build even if a later test fails, so the next candidate can reuse
the compiled objects. Compare setup plus build time when evaluating changes to
this sequence. The **macOS native backends and diagnostics** job uploads JUnit
results from its native CTest suite, including individual case times on test
failures.
It runs its clang-tidy steps for the development build directly after the build,
before any test step: they take seconds, while the native suites take most of an
hour, so an analyzer finding fails the batch early. `test_ci.py` keeps that order.

#### Native viewport scheduling acceptance

The native viewport scheduling case alternates five idle and five camera-input
windows of one second each, after a warm-up. It records the time of every new
image the viewport hands to Qt (`PreviewViewport::ImagePresented`). That point
precedes Qt's draw and display scanout. A run passes when every input window
delivers more than 20 camera updates and more than two new images. If the idle
median reaches at least 20 images, the input median must keep at least a third of
it. The median longest gap without a new image during input must stay within the
larger of 250 ms and four times the idle median. Medians over the repeated windows
tolerate one slow window, while a regression that affects every input window
still fails. Deterministic cases check that the rule rejects throttled input and a
long stall that keeps the image count. A separate regression verifies that
repeated start requests preserve the active service timer's identity and deadline.
The screen's reported refresh rate is approximate, and shared-runner load and
sanitizer overhead affect input and idle work differently. See Qt's
[screen refresh contract](https://doc.qt.io/qt-6/qscreen.html#refreshRate-prop) and
[timer accuracy contract](https://doc.qt.io/qt-6/qtimer.html#accuracy-and-timer-resolution).
The thresholds come from the measured
[viewport input pacing baseline](viewport-pacing-evidence.md). Set
`LUDUS_EDITOR_PACING_RECORD` to a file path to write a run's raw windows and
intervals; failures report the same record. A covered or minimized window stops
presenting on macOS, so the record notes each window's exposure.
Display throughput follows the separate
[runtime timing policy](runtime-profiling.md#toward-a-timing-gate).

### Threading platform lanes

`.github/workflows/threading-platforms.yml` runs the Windows threading build and the
macOS ThreadSanitizer run of `Ludus::FoundationThreading`
([threading milestone T3](../architecture/threading.md#milestones)). Every batch calls its
Windows job, and runs the same ThreadSanitizer commands as the `threading-races` check of
its macOS native job. Promotion requires both. Integration PRs run it only when they change
the threading module or the workflow itself. The Windows Conan profile and the
Windows FoundationBase diagnostics backend also build in the
[Direct3D 12 lane](#windows-direct3d-12-lane), so changes to them reach Windows in
the batch.

The Windows job installs the upstream LLVM 23.1.3 installer on `windows-2022`, after
checking it against its pinned SHA-256 digest (Chocolatey does not package LLVM 23
yet), and drives `clang++` against the runner's Microsoft STL and dynamic CRT. It installs the
pinned CMake/Ninja/Conan versions, exports the local Catch2 recipe and installs
only that locked package with `config/conan/profiles/windows-clang-x86_64`. Ludus
configures the FoundationThreading closure on Windows (Base, Memory, Containers,
Hash, Strings, Time, Profiling and Threading) plus the
[Direct3D 12 closure](../architecture/windows-direct3d12.md#build-and-test); this
job builds only the threading targets, and no SDK is installed. The job runs the
threading, startup-seam, profiling-adapter and allocation suites once, then
repeats the scheduler and startup suites 20 times.

The macOS job prepares `macos-clang-development` without the editor or shader
tools, proves TSan detection with the sanitizer control, then runs the threading,
startup-seam and profiling-adapter suites under TSan, repeating the first two.
The pinned LLVM 23 TSan runtime also starts on local macOS 26 hosts, which LLVM
before 22.1.3 could not; see [macOS sanitizer runtimes](building.md#macos-sanitizer-runtimes).

### Windows Direct3D 12 lane

`.github/workflows/windows-direct3d12.yml` builds and runs the
[Windows Direct3D 12 bring-up](../architecture/windows-direct3d12.md): the Win32
Platform backend and the Direct3D 12 RHI backend. Every batch calls it, and
promotion requires it. Like the other native platform suites, it does not run
on integration pull requests, including Windows port changes: its MSVC Ninja,
MSBuild and Runtime SDK lanes take 15–30 minutes per push. The Runtime SDK lane
installs and consumes the Development runtime SDK, and the MSBuild lane also runs
the project IDE journeys. The batch qualifies the combined
`develop` changes before `main` advances. A Windows compile or runtime regression
can therefore enter `develop`; the failed batch rejects it, and a focused fix or
revert follows the [recovery](#recover-a-failed-batch) process. When a Windows
change needs evidence before acceptance, dispatch the workflow manually on its
task branch:

```bash
gh workflow run windows-direct3d12.yml --ref <task-branch>
```

A manual dispatch also runs the Windows editor lane. For targeted validation,
pass `-f editor_only=true` to run the editor, hosted Play and supervisor suites
on WARP by themselves.

A dispatched run checks out the branch head and never cancels an in-progress run
of the same branch. Its result is advisory evidence for review, not promotion.
`scripts/python/test_batch_ci.py` rejects a pull-request, push or merge-group
trigger on this workflow.

The job uses the same pinned LLVM installer, host tools and locked Catch2 package
as the Windows threading job; `scripts/python/test_ci.py` checks that both lanes
share one installer pin and that the Windows module list is closed over its
links. It bootstraps the pinned Slang and DXC with `python scripts/shader-probe
bootstrap`, builds Platform, the RHI and their tests warning-clean (compiling the
fullscreen diagnostic shader to signed DXIL), then runs
`ludus_platform_win32_tests`, `ludus_rhi_d3d12_tests` and
`ludus_rhi_lifecycle_tests`, and fails if the DXIL pixel tests were not
configured. The `windows-2022` image has no GPU, so the
Direct3D 12 tests run on WARP; they establish the backend's behavior, not
hardware-adapter qualification.

The D0 matrix uses MSVC 14.44 and Windows SDK 10.0.26100.0. It runs the
[primitive probe and the existing Win32/RHI source build](../architecture/windows-direct3d12.md#d0-win32-and-rhi-source-build)
with Ninja and Visual Studio/MSBuild. Ninja uses separate Debug, Development,
Profile and Release build trees. MSBuild builds Debug, Development, Profile and Release in one
solution before CTest runs any configuration, then archives a test log for each.
Both generators use compiler-native locked Catch2 and signed DXIL. The D3D12 suite checks the reported software adapter, and the
workflow checks that both the fullscreen and transfer cases were compiled.
The D5a additions run the FoundationBase, memory and containers (including
allocation failure), time, threading, logging, profiling, identity, filesystem,
entropy and input suites in each MSVC configuration. The Windows assertion
probe inspects the terminal diagnostic packet, confirms that report transport
is unavailable and checks that normal exit handlers were bypassed. The filesystem process
probe terminates the writer before and after atomic publication on the runner's
filesystem, then checks the accepted bytes and retries. This exercises process
interruption separately from storage power loss.
The MSVC ASan job selects `windows-msvc-asan`, probes the sanitizer runtime
before building, then exercises Foundation, Win32, RHI and the source runtime
suite, including renderer, content, text, worker, GameHost and Behavior. Its positive
control requires both a clean startup and a specific fatal heap-buffer-overflow
finding. The job archives the probe, control logs and exact CTest results.
Sanitized WARP work is slow and varies with the hosted runner, so this job has
a 120-minute limit instead of 60. The qualification script allows 55 minutes
for the ASan build after cold builds reached almost 44 minutes in batches
47931290929 and 47969453767, and 60 minutes for its tests, which need about 46
on a slow runner. CTest runs `ludus_render_graph_dxil_tests` as
eight Catch2 shards, `ludus_render_graph_dxil_tests_0` to `_7`, each with a
600-second deadline, or 1200 seconds under ASan/UBSan. The suite draws on the
[packaged WARP](../architecture/windows-direct3d12.md#packaged-warp-for-tests),
except two depth-precision cases in `ludus_render_graph_dxil_system_warp_tests`,
which use the system WARP. A failing shard prints
the duration of each of its cases. The qualification inventory requires every
shard index named by `--shard-count`. With `ludus_foundation_math_tests` at
18 seconds, the job took 85 minutes and the eight shards 764 seconds in
[run 51174823477](https://github.com/The-Ludus-Project/Ludus/actions/runs/51174823477).
On a slow runner, where that test took 29 seconds, they took 96 minutes and
1107 seconds in
[run 51224815794](https://github.com/The-Ludus-Project/Ludus/actions/runs/51224815794).
If a slow runner leaves less than 15 minutes of the limit,
split the job instead of raising the limit again. Unsanitized, the suite grew from about 270 seconds to over
600 on 17 November 2026 as default-graph cases were added.
Windows quality subprocesses share the editor's suspended-process admission and
kill-on-close Job owner. Their tests verify descendant cleanup, output bounds
and timeout behavior.

The Ninja runtime job checks out the candidate and runs the D7 source suite
on WARP. It checks the exact CTest inventory, fails if a required test is skipped,
and archives the candidate, Windows build, toolchain, inventory and JUnit results
under `out/windows-qualification`. The suite includes the DXIL compiler and
named-pipe [worker protocol](render-graph-authoring.md#windows-worker). The
[terrain GPU suite](../modules/graphics/terrain.md) and the two allocation-failure
suites run only here: `UNSANITIZED_TARGET_TESTS` in
`tests/build_contract/windows_qualification.py` keeps them out of the MSVC ASan job.
Separate runtime SDK jobs build Debug, Development, Profile and Release with
Ninja, relocate each prefix, then build and run the same external consumer with
both generators. The Development SDK also runs the project create, repair and
launch journey. See the [D7 record](../architecture/windows-direct3d12.md#d7-qualify-the-windows-profiles)
for physical and desktop acceptance. The required Editor and Editor ASan matrix
entries each run the core and graph-authoring shards, the code, content, layout
and geometry suites, and the native authoring, fractional-DPI and hosted Play tests,
except that Editor ASan leaves the graph configuration shards to the Editor entry and
to ASan on Linux and macOS.
Editor ASan has a 120-minute job limit. Its eight core shards use Catch2's
name-hash order with seed 3 to spread the slow window layout cases across shards.
The graph configuration shards keep declaration order. Both suites allow
600 seconds per shard. The Windows qualification runner reads all shard indices
from CTest and requires each suite's commands to match except for the index.
A manual `editor_only` dispatch targets both entries during editor-port iteration.
The `windows-msvc-Ninja` and `windows-msvc-MSBuild` artifacts record the build
configuration and test logs. The historical Clang/WARP job still runs. The MSBuild job also installs all
four SDKs from the solution, relocates their prefixes and configures a separate
consumer against each one. The consumer compiles signed DXIL with the installed
shader helper and presents on WARP. A separate check rejects installing Release
over the Debug prefix.


## Dependencies and caches

CI uses `init.sh --locked` to consume the committed `conan.lock` without
regenerating it or permitting dependencies outside the lock. Update dependencies
by [changing their pins](building.md#pinned-recipe-revisions) and review the
resulting lockfile separately.
A missing or incompatible lock fails CI rather than silently resolving new
versions.

Conan cache keys include the preset, the local recipes (`third_party/*/conanfile.py`)
and the support files the Catch2 recipe exports, lockfile, profile, tool versions,
and presets. They omit vendored FetchContent sources under `third_party`, which
are not Conan inputs: hashing them gave every `develop` PR a key the batch on
`main` never saved. Conan's recipe revisions rebuild a package whose exported
files change, so the key only selects a starting cache. Jobs that only restore
fall back to the newest cache of their preset; writers save exact keys. Compiler
cache keys add a commit suffix, which permits refreshed snapshots after restoring
a compatible older cache. Compiler caches are separated by
preset and configuration (ordinary, editor). The **PCH build** job compiles without a
cache: uncached builds took 6-10 minutes, while its cache held 2.1 GB of the
repository's 10 GB. Each saved cache starts from the previous one, so `native-setup`
limits a Linux compiler cache to 1.5 GB and `macos-setup` limits the macOS one to
500 MB; both keep the most recently used objects. One Editor build takes 0.3 to 0.6 GB.
Before the Linux limit, `develop`'s Editor cache grew to ccache's default of 5 GiB, and
saving the next copy evicted the caches of the batch. CMake honors
`LUDUS_ENABLE_CCACHE=1` from the environment for native builds; browser presets
keep their separate cache policy. The native setup action installs ccache.

The repository cache is limited to 10 GB, and GitHub evicts the least recently
used entries once it is full. Every batch saves a new commit-keyed compiler cache
for each variant, so without cleanup the superseded copies evicted the Conan,
sanitizer and browser caches the next batch needed. The batch's **Prune
superseded caches** job runs after every suite has finished, whether or not they passed,
from the trusted `main` revision with only `actions: write`. For each
repository-owned key family on `main` (`ccache-`, `conan-`, `editor-pages-`,
`editor-tools-`, `web-tools-`, `icu-probe-`, `pip-`), it keeps the newest entry and
deletes the rest. A family is the key without its trailing input and commit
hashes, so entries left behind by a toolchain or lockfile change are removed too.
Caches on other refs and action-managed caches (`setup-python-`, `node-cache-`)
are left alone. Promotion does not depend on this job; a deletion that fails is
reported as a warning, and the next batch retries it. A cancelled batch skips the job, so
**Watch for failed suites** first prunes what such a batch left.

### Develop compiler cache

`main` moves only when a batch passes, so the batch's caches can trail `develop`
by many changes; pull-request Editor compiles took 27-38 minutes with `main` 60
commits behind. `.github/workflows/develop-cache.yml` runs on every push to
`develop` except documentation-only pushes, and on manual dispatch. Its `editor`
job prepares, configures and builds exactly as the pull-request **Editor, shader
worker and unit tests** job does, with the same preset, cache variant, configure
flags and build command. It then saves the compiler cache and, when no exact
match exists, the `linux-clang-development` Conan cache in `develop`'s scope. A
regression test keeps the two jobs' compile inputs identical. The job saves the caches
right after the build and [tests that build](#checks-after-a-merge) afterwards, so pull
requests do not wait for the tests and a failing test does not discard a cache.

A pull request may restore caches from its base branch, so pull requests targeting
`develop` start from the newest `develop` commit's objects and recompile little
beyond their own change. The batch, which runs on `main`, cannot read `develop`'s
caches and keeps its own.

Runs are serialized without cancelling: a newer push replaces a pending run, and
a running one always finishes and saves. A compile failure on `develop` still saves
the objects that compiled, since the next pull request, often the fix, reuses them,
and then fails the run. A failure before the build (for example in
the native setup's initial Editor build) saves nothing for that commit. The
**Prune superseded develop caches** job then keeps the newest entry of each family
on `develop`, with the same rules and `actions: write` scope as the batch's
pruning job, so `develop` holds about one Editor compiler cache (at most 1.5 GB) and
one Conan cache.

### Checks after a merge

Pull requests are tested against the `develop` they started from, on Linux, and only with
quick tests. A break that two merged changes cause together, that a slower test finds or
that only MSVC reports used to appear first in a batch, hours later and among other
changes. Five of the eight batches with real failures from 2026-12-27 to 2026-12-30 had an MSVC
compile error. Two workflows now check `develop` after each push that changes more than
documentation:

- **Develop cache and tests** (`develop-cache.yml`) runs the `pull-request` and `develop`
  [stages](#quick-pull-request-tests) on the Linux Editor build it makes for the
  [compiler cache](#develop-compiler-cache). It needs no other runner or build. The tests take
  about 20 minutes, because the Editor suites share a CTest resource lock and run one after
  another. They start after the caches are saved. The container gets an init process, and the
  tests give up root's right to write to read-only folders, so they behave as on the batch's machine.
- **Develop Windows compile** (`develop-windows.yml`) compiles the runtime, the Editor and
  their tests with MSVC and runs nothing. It calls the
  [Windows workflow](#windows-direct3d-12-lane) with `compile_only`, and
  `tests/build_contract/windows_compile.py` takes the runtime targets from the batch's own
  list. It continues after an error, so one run reports every file that fails.

Each uses one runner at a time, and a newer push replaces a waiting run, so a red run covers
every merge since the previous run. Neither is a required check, blocks a merge or replaces
the batch, which still runs every test on every platform. Read the failed step and fix the
break through a pull request. To check a Windows change before merging it, dispatch the same compile on its branch:

```bash
gh workflow run windows-direct3d12.yml --ref <task-branch> -f compile_only=true
```

### Shared shader stages

Each render graph build keeps its compiled shader stages in its own output directory. An
entry's identity covers the program, its generated wrapper, every captured source, the target
and the hash of each tool and helper, and a hit checks the hash of every file. CI discarded
those directories, so each job compiled every stage again: on 2026-12-27 generated shaders and
render graphs took 15 to 26 minutes of a pull request's Editor build, also when nearly every
C++ object came from ccache.

The CMake cache variable `LUDUS_SHADER_STAGE_CACHE` (initialized from the environment variable of the same
name, empty by default) names one directory that all render graphs of a build tree read and
publish to (`scripts/python/ludus_tools/render_graph_stage_cache.py`). Graphs that link the same stage then
compile it once: a clean macOS Debug build had 3,276 stages in 284 graphs, 1,517 of them distinct. A shared
entry leaves out only the hash of the `luslc` binary, which embeds the commit; the text it
lowered is one of the captured sources. A missing, damaged or unwritable entry compiles normally, and the
package is byte-identical with and without the store.

`native-setup` and `macos-setup` restore the directory for every preset and keep its most recently used
400 MB. A build adds stages without evicting any, so each job that saves the directory prunes it to
that size again after its last build. On Linux the Editor job of a batch (on `main`) and the develop compiler cache (on
`develop`) save it; on macOS the native job does. Pull requests only restore it. Jobs with
`compiler-cache: 'false'` measure compile time and do not use it. `build-report.json` records
`shared_cache_hits` beside `cache_misses`. A build of your own can use a store too:

```bash
cmake --preset macos-clang-debug -DLUDUS_SHADER_STAGE_CACHE="$HOME/.cache/ludus-shader-stages"
```

Remove the directory to compile everything again.

## Analysis and timing

**Clang static analysis** starts with `./scripts/build --generated-sources <preset>`.
That lists the build graph's custom commands with Ninja and builds each C or C++ file they
write, with the tools that write them. Clang-tidy parses sources itself, so it needs no
other object, library or executable. A generated file the command misses fails the
analysis with a missing include. The Editor job compiles every default target of the same
preset with warnings as errors, and the batch also builds it without the Editor.

Until 2026-12-28 two shards each built the whole preset first. Over 24 hours of pull
requests that build took a median 7.5 minutes per shard and the analysis 3 minutes, so
each pull request compiled the engine two more times. One job now does both halves.

`LUDUS_TIDY_JOBS` sets the maximum number of concurrent native clang-tidy
processes. The local default is one; CI uses four on Linux and three on macOS. Diagnostics are saved per
compile command and printed in source/variant order.
Workflow steps that analyze an explicit source list, such as the Editor
production and regression sources on Linux and macOS, run
`./scripts/check <preset> --tidy-sources <source>...` instead of one serial
`clang-tidy` command line. Each listed source keeps its ordinary
`compile_commands.json` lookup and the repository `.clang-tidy` policy, so the
diagnostics match the direct invocation; the sources only run
`LUDUS_TIDY_JOBS` at a time under the same bounded execution and evidence
directory as the inventory check. A listed source the preset does not compile,
a repeated source or a missing database fails before analysis starts.
The selected preset's CMake File API codemodel is reconciled with its compilation
database. All compiled first-party C, C++, Objective-C and Objective-C++ sources
under `modules/`, `apps/`, `tools/`, `tests/` and `examples/` are inventoried;
platform-disabled sources are outside that configured scope. CMake-declared
generated sources and prepared/external dependencies are reported as exclusions.
This does not claim coverage of optional targets or separately configured SDK
consumers absent from that preset; their existing dedicated checks remain.

Missing files, malformed/stale databases, missing source or target variants, and
empty required scopes fail. Exact duplicate commands are deduplicated; distinct
commands for the same source are analyzed using separate single-entry databases.
`LUDUS_TIDY_SHARD_COUNT` and `LUDUS_TIDY_SHARD_INDEX` select deterministic shards
only after the full inventory is validated. Empty shards fail.

Ignored `out/quality/analysis/run-*/` contains `inventory.json`, the exact
single-entry compile databases, original combined stdout/stderr byte prefixes
and `results.json`. Each process has a 300-second deadline and a 1 MiB diagnostic
limit; the invocation has a shared 100 MiB raw-log budget. A timeout, truncation,
missing log, launch failure or omitted result fails even if the process returns
zero. Independent commands still report findings. CI always uploads the
available evidence with 14-day retention; a missing artifact fails the upload.
These are Q0 inventory/control records, not the proposed Q2 full run schema.

### Platform-only sources

Pull-request analysis reads the Linux compile database. A changed translation
unit that Linux does not compile, such as Cocoa and Metal Objective-C++ (`.mm`)
or a Direct3D 12 source, is absent from it. `--tidy-changed` now names each such
file instead of dropping it: it prints the file and, under GitHub Actions, emits
a `::warning` annotation on it that names the job that analyzes it.

Changed Objective-C++ is analyzed before it reaches a batch. When an integration
PR adds, modifies or renames a `.mm` source, change routing sets `objcxx_changed`
and the **macOS Objective-C++ analysis** job runs on one `macos-15` runner:

```bash
./scripts/check macos-clang-development --tidy-changed-objcxx --base origin/develop
```

The job prepares the `macos-clang-development` preset with the batch's restored
dependency and compiler caches and saves neither. It prepares Qt only when a
changed source is under `apps/editor/`. The command builds the object of each
changed `.mm` source that the preset compiles, so its generated headers exist,
then runs clang-tidy on it with the repository `.clang-tidy` policy and warnings
as errors. This is the policy that the batch's Cocoa, Metal and Editor analysis
steps apply. It analyzes the whole file, including lines moved by the change,
and it analyzes changed `.mm` sources that those steps do not list. Because the
whole file is analyzed, a change to such an unlisted file must also fix the file's
existing findings. A changed
`.mm` file that the preset does not compile, such as an SDK consumer, is reported
and not analyzed. Every other PR skips the job: it uses no macOS runner, and the
`Ubuntu Clang` gate requires the skip. Batches and full-tier PRs analyze
Objective-C++ in the macOS native jobs instead.

The 2026-11-19 batch failure that prompted this check came from a Cocoa test that
the Linux analysis could not see. Its lambda had adjacent `int32` and `float64`
parameters, which `bugprone-easily-swappable-parameters` rejects. The check does
not cover changed lines' naming rules in `.mm` sources (`source_policy.py`
still applies) or Apple-only `.cpp` sources such as `hosted_mach.cpp`. Those
remain analyzed only in macOS batch jobs.

### Platform-only warnings

Pull requests compile on Linux. The MSVC and Emscripten builds run only in
batch validation, so a warning that only they report reaches `develop` and
fails the next batch. From October to November 2026 at least 16 such build
errors had one of the causes below, and these checks catch them before review:

- **A symbol used only inside an `#if` branch.** A build that compiles another
  branch reports it as unused (`-Wunused-const-variable`, `-Wunused-function`,
  `-Wunused-parameter`, MSVC C4100). `source_policy.py` reports an
  internal-linkage constant or function, or a parameter, whose every use sits
  in a preprocessor branch that does not enclose its declaration. It checks
  each combination of the conditions around those uses, so uses in every arm
  of an `#if`/`#else`, or in separate blocks under complementary conditions,
  count as unconditional. An arm that stops the build with `#error` selects no
  configuration. Declare the symbol under the same condition as its uses, or
  discard a parameter in the other arms with `static_cast<void>(name)`.
- **A symbol read only by an assertion.** `LUDUS_ASSERT` and `LUDUS_ASSERT_F`
  compile to nothing when assertions are off, as in Profile, Release and the
  browser builds, so their arguments are unused there. The same rule reports a
  constant, internal function, parameter or local variable whose only uses are
  inside those macros. Mark it `[[maybe_unused]]`. `LUDUS_REQUIRE` and `LUDUS_CHECK` stay in
  every build and count as ordinary uses.
- **Constant conditions and unreachable code.** MSVC reports a run-time `if`
  or `while` whose condition is constant as C4127, and unreachable code as
  C4702. `source_policy.py` reports a condition that names only UPPER_CASE
  constants; use `if constexpr`, with an `else` when the true arm returns, so
  that the code after it stays reachable. Linux Clang builds, including the
  pull request build, also enable `-Wunreachable-code` and
  `-Wunreachable-code-loop-increment` (`cmake/EngineCompilerWarnings.cmake`),
  which reject unreachable code that Clang can see. Browser and Apple builds
  leave them off: code that only those builds compile never reaches MSVC, and
  the warnings there would fail only batches. MSVC also follows calls that it
  inlines, such as one to a function that never returns, so declare such
  functions `[[noreturn]]`.
- **Floating-point truncation.** MSVC reports a `float64` value passed or
  assigned to a `float` as C4305 or C4244, an error under `/WX`; Qt's `F`
  colour setters such as `QColor::setAlphaF` take `float`. Linux Clang builds
  enable `-Wimplicit-float-conversion` for the same reason as the reachability
  warnings. Spell such a value as `float32`.

Both source rules apply to changed lines; a conditional use is reported at
its declaration when the declaration or any use changed. They do not
evaluate the preprocessor: a branch counts as selectable even if no supported
build selects it, as in a file that only Linux compiles. For such a deliberate
case, append `// ludus-style: conditional-use <reason>` or
`// ludus-style: constant-condition <reason>` to the reported line, or mark
the declaration `[[maybe_unused]]`. A local counts only when it is declared
with `=` or `{` at the start of a statement. Neither rule covers private
fields, or code that compiles only in another build, such as a stale name in
a browser-only `#else` branch. Those still need the browser or MSVC build.

### GPU correctness test boundaries

Ordinary raster checks keep their short CTest boundary. GPU reference-compute,
render-graph lifecycle/capture and template cases are registered individually
through Catch2 discovery before CTest runs. Their names start with
`ludus_renderer_reference:`, `ludus_render_graph_ray:` and `ludus_render_graph_template:`;
renderer/GPU/ray labels and explicit unsupported-adapter skips remain available.
Capability skips use the uniform form that the
[GPU coverage ledger](gpu-coverage-ledger.md#skip-a-test-on-a-missing-capability)
defines, so a run's log can be turned into ledger rows.
Reference-compute and graph lifecycle/capture cases default to a 300-second deadline
(900 seconds with ASan/UBSan); each template case has a
600-second deadline (900 with ASan/UBSan) for its convergence captures. Each raw-AOV camera, lighting
and optical fixture is also an independent case, preserving its samples, seed,
CPU oracle and numerical assertions. The monochromatic UTD raw-AOV case has
1,200 seconds on Linux with ASan/UBSan, where the two cold optical captures for
the LUSL and Slang comparison reached the 600-second deadline. Polygon sampling, Metropolis
and physical-optics parity also have separate named tests. Metropolis parity has
a 300-second case deadline (900 seconds with ASan/UBSan), allowing its
material/estimator variants to share the cold shader setup. The Metropolis and scalar wave parity tests allow
180 seconds for cold shader/pipeline preparation and the first submission
(300 seconds with ASan/UBSan); buffer readiness and readback retain their
30-second bounds. Failed readiness
reports the operation, status, elapsed time and deadline, and retires the RHI
even when a test assertion aborts the case. The numerical and
image assertions are unchanged by this partition.

The captured `native-setup` action sets `GALLIVM_PERF=nopt` for the Linux
Development/SDK, sanitizer and Editor job/preset pairs. This placement also
repairs batches using older trusted workflow definitions on `main`: the action
comes from the captured candidate and needs no new caller input. Other jobs and
presets retain their driver environment. The action's real shell regression
checks all admitted pairs and excludes profiling, release and other platforms.
Thanks to the Mesa authors,
[Gallivm's optimization flags and pass manager](https://chromium.googlesource.com/chromiumos/third_party/mesa/+/refs/heads/stabilize-13982.70.B-chromeos-amd/src/gallium/auxiliary/gallivm/lp_bld_init.c)
provide this mode to reduce shader compilation time. The default LLVM
SROA/memory-promotion work can consume the entire test deadline before the first
reference sample. The CI profile retains actual Vulkan shader execution,
validation layers, sample counts and independent CPU/GPU comparisons, while
bounding driver optimization work. Engine shader artifacts and driver defaults
are unchanged; performance qualification uses its own normal driver profile.
The unchanged reference artifact took 111 seconds in a fresh-cache raw-AOV run
with this profile. Its readiness window has 180 seconds of cold allowance
(300 with ASan/UBSan), leaving room for capture within the existing case deadline.

The profile also compiles with LLVM's `CodeGenOpt::None`, so a compute shader's
stack frame grows with its kernel, and llvmpipe's compute workers use the
default thread stack without stack probes. The reference kernel outgrew glibc's
8 MiB default (a SIGSEGV in shader code and "stack smashing detected" in another
thread). On Linux, each test executable that runs reference-compute kernels
calls `ludus_add_software_vulkan_thread_stack`, whose objects
(`modules/graphics/renderer/tests/software_vulkan_thread_stack.cpp`) raise the
process default to 64 MiB before any device starts. The renderer render, wave
graph, render-graph ray and editor tests call it; a new executable with
`[reference-compute]` cases must call it too.

These correctness deadlines include shader preparation on software adapters.
Independent deadlines keep growth in the number of reference captures from
consuming the raster test's deadline. `--durations yes` identifies completed
cases when a deadline fails. GPU math/transport oracle cases use the
`[reference-compute]` tag to receive independent discovery, including wave kernel
parity. Wave template cases are discovered separately with the existing
template deadline; the supplied-scene manual fixture stays hidden.
Their single-sample captures yield while polling and give initialization and
first capture separate cold windows. Each authored scene wave scenario has its
own case; its four-pass graph allows 300 seconds (600 with ASan/UBSan) for cold preparation, including
lavapipe LLVM compilation observed beyond 120 seconds. This does not change
sample counts, geometry or pixel assertions. Render-graph capture tests allow 120 seconds for the
first submitted ray sample after initialization or a scene/camera reset, including
first-use software shader work. ASan/UBSan cases allow 600 seconds for that cold
work, including driver allocation interception: hosted runners differ by up to
three times on the same case, and batch 52253218714 spent the former 300 seconds
on one first sample. Subsequent samples retain the
10-second completion bound. A private frame capture allows 180 seconds including
graph preparation and readback. The interactive graph preview allows 120 seconds
for the first sample while keeping its last presented frame.

Raw-reference capture tests yield between advances and distinguish preparation
and first committed samples from the remaining capture. Their cold window uses
the same ordinary/instrumented allowance; after any samples commit, the complete
remaining capture retains its 60-second window. Failures include sample coverage
and elapsed time. Ordinary raster cases retain 60 seconds, with 180 seconds under
ASan/UBSan. No sampling count, estimator, tolerance or unsupported-adapter rule
changes with these scheduling allowances. Performance qualification remains in
its own lane.

Outside Windows ASan, the offscreen editor suite runs as four serial Catch2
shards (eight under macOS ASan) and the canvas configuration suite as two. Both
use declaration order.
The ordinary deadlines are 600 and 180 seconds per shard, respectively. CTest resource locking
keeps those GPU and shader-worker owners serial even under a parallel CTest run.

The Linux ASan/UBSan job is a four-way matrix, **ASan and UBSan (1/4)** to
**(4/4)**. Serially, its CTest suite took 95-100 minutes of a two-hour job, 83% of
it in render-graph, renderer and wave-graph cases on lavapipe. Each shard builds
the same sanitized tree (one shard writes the Conan and compiler caches). Before
any step that differs between shards, **Select this shard's tests** lists that tree
with `ctest --show-only=json-v1`, in registration order, and writes every fourth
name from the shard's number on for `ctest --tests-from-file`. New tests join the
rotation without a list to maintain. The step summary records the listing's size
and SHA-256, which match on all four shards when they split one suite.

The selection comes first because shard 1's sweeps reconfigure its tree and
register more tests. A stride over each shard's own test numbers
(`--tests-information <shard>,,4`) shifted shard 1's numbering: in one run the
four shards made 362 test runs over 275 test names, ran 87 twice and never ran
others under the sanitizers. Tests that only the sweeps register run in the
sweeps' own steps. `scripts/python/ctest_shard.py` makes the selection, and
`test_ci_scope.py` rejects a shard-specific step, other than an artifact upload,
before it.

Within a shard, tests still run one at a time: each case keeps a whole runner,
so the cold software-shader deadlines above see the same CPU as before. Running
cases concurrently on one runner would split lavapipe's CPU between them instead.
With the measured durations, the shards took about 20, 21, 31 and 28 minutes
of tests before the shared selection.

Shard 1 also uploads the sanitizer-control evidence and runs the S0-S7 scripting,
L0 ICU and L2 localization sweeps, and `ludus_game_host_reload_tests` with
`LUDUS_RELOAD_METRICS`. The sharded run excludes that test, so the required reload
evidence always comes from shard 1. All shards run the sanitizer controls before
their tests, and the Ubuntu Clang gate requires every shard. Tests that assert
wall-clock bounds or record timing evidence remain `RUN_SERIAL`, and tests that
share a device or worker owner use `RESOURCE_LOCK`, as the Editor shards do, so a
later parallel CTest run keeps their results stable. The scheduled batch runs the
workflow definitions on `main`, so this takes effect after the first promotion
that includes it.

#### Nightly sanitizer suites

Two software-GPU suites run under Linux ASan/UBSan in the nightly run instead of in every
batch: the CPU/GPU reference transport cases (`ludus_renderer_reference`) and the wave-graph
template cases (`ludus_wave_graph_pixels`). In batches 51655871011, 52022263836 and
52087983308 they took 188-223 of the 323-366 minutes that the four shards spent on tests.
Replaying those times, a batch shard keeps 21-46 minutes of tests instead of 71-114.

Both suites still run without the sanitizers in every batch: **macOS GPU reference oracle**
runs both on Metal, and **Vulkan pixels with validation layers** runs the reference cases on
lavapipe. The wave-graph cases' lavapipe run is now nightly only. A memory error, undefined
behavior or a Linux-Vulkan wave-graph failure that only these cases reach can therefore enter
`main` with a promotion and be reported by the next night. The render-graph ray and template
suites (`ludus_render_graph_ray`, `ludus_render_graph_template`) stay in the batch although
they are slow, because the sanitizer shards are the only batch jobs that run them.

`config/nightly_sanitizer_suites.txt` names the suites. `ctest_shard.py --suites exclude`
leaves them out of the batch shards and `--suites only` selects them for **Nightly ASan and
UBSan (1/2)** and **(2/2)**, so together the two jobs run every test once. A listed suite that
has no test fails the nightly selection. `test_ci.py` rejects a listed suite that
`scripts/ci/macos_reference.py` does not run or whose executable the nightly plan does not build.

The nightly job's commands are in `scripts/ci/nightly_sanitizers.py`. It builds only the two
suites' executables and the sanitizer controls. It also runs on nights whose commit a batch
validated, since no batch runs these cases; a failure fails the night. After a fix, or to
check a branch before review, run only this job:

```bash
gh workflow run ci.yml --ref <branch> -f evidence_job=nightly-sanitizers
```

Until `main` has this workflow, batches call the selection without `--suites` and run
everything as before.

#### Compare one shared sanitizer build with four independent builds

Dispatch both experiment modes on the same branch commit. Each runs the same four
test shards, sanitizer controls and shard 1 evidence steps. The `shared` run first
builds the preset on one runner, then restores that run's build tree and test
inputs on four fresh runners with the same workspace path. The tar preserves
symlinks, modes and source timestamps for CTest and for shard 1's SDK and probe
steps. The runner installs the system prerequisites before using the bundle.

```bash
gh workflow run ci.yml --ref <branch> -f sanitizer_experiment=rebuild
gh workflow run ci.yml --ref <branch> -f sanitizer_experiment=shared
```

Compare elapsed time from the first job start to the last shard completion and
the sum of job runtimes. Record the archive size, archive/upload and
download/extract times, and whether the producer and baseline jobs hit their
Conan and compiler caches. Repeat with comparable cache states before adopting the
shared build. Both experiments are manual. Pull requests and promotion continue
to use the existing four independent builds.

In the November 11, 2026 warm-cache comparison, the shared build reduced runner
time before the sanitizer controls from 31m 37s to 15m 25s. The full run took
58m 53s and used 132m 29s of runner time, compared with 34m 37s and 124m 57s for
independent builds. The shared job serialized the initial build and shard 1 spent
more time on its subsequent probe builds and CTest cases.
[Independent builds](https://github.com/The-Ludus-Project/Ludus/actions/runs/43127809603)
· [Shared build](https://github.com/The-Ludus-Project/Ludus/actions/runs/43127813584)

The `ludus_editor_tests` build entry point also builds every executable target
ending in `_tests` in the editor's own CMake directory, including optional preview
suites. A real-CMake contract regression checks optional suites enabled and
disabled, and excludes helper objects, benchmarks and other directories. This
keeps older trusted batch workflows complete when a new editor suite is added.

The [Vulkan pixel job](#vulkan-pixel-job) selects `[render-graph]` and rejects skipped
cases. Portable bilinear upscaling stays in that set; optional MetalFX variants
use `[render-graph-metalfx]` and remain in the full GPU and macOS suites.
The offscreen blocker test for raster shadows and RT1 also stays in that set.
Its hybrid shadow comparison uses `[native-ray-queries]` and runs in the full GPU
suite and on macOS, where it skips only if the required device is unavailable.

### CTest timeout headroom

A CTest `TIMEOUT` bounds a whole test process, so a Catch2 executable that gains
cases can approach its deadline unnoticed until a batch fails on it. The batch
CTest runs (Linux Debug, Development, the four ASan/UBSan shards and the Editor
unit/Editor suite; the macOS native and ASan/UBSan suites) write
`ctest --output-junit` reports. A following **Report CTest timeout headroom** step
runs `scripts/python/ctest_headroom.py`, even after a failed test step. It compares
each test's measured time with its `TIMEOUT` property from
`ctest --show-only=json-v1`, or with the build tree's default (1500 seconds, from
`DartConfiguration.tcl`) for a test without one. A test above 75% of its timeout
gets a `::warning` annotation that names the elapsed time, timeout and fraction.
The job summary tabulates the ten tests closest to their timeouts.

The check only warns: missing reports, an unavailable listing and tests without a
timeout never fail the job. When a warning appears, split the suite into
separately registered CTest entries (by tag or shard), or raise its `TIMEOUT`
with the measured durations in the pull request. Run it locally after any CTest
invocation:

```bash
ctest --preset linux-clang-asan-ubsan --output-junit "$PWD/out/tests.xml"
python3 scripts/python/ctest_headroom.py out/build/linux-clang-asan-ubsan --junit "$PWD/out/tests.xml"
```

Give `--output-junit` an absolute path: CTest resolves a relative one against the
build tree. The scheduled batch runs the workflow definitions on `main`, so the
annotations appear in batches after the first promotion that includes the step.

## Scheduled runtime profiling

The separate `performance` workflow runs runtime profiling scenarios nightly on
hosted Ubuntu and macOS runners, and on manual dispatch. It is not a pull-request
or batch check: scenario correctness failures fail that workflow, and
timings are report-only. Reports, Perfetto traces and logs are kept as artifacts
for 90 days. See [Runtime profiling](runtime-profiling.md). The hosted macOS
lane also runs the RHI, renderer and native editor viewport GPU scenarios on its paravirtual Metal GPU,
for correctness and rough trends rather than hardware timing.

Its opt-in `device` job adds self-hosted machines with a declared physical GPU,
where the same GPU scenarios produce hardware timings. Lanes are listed in the
`LUDUS_PERF_DEVICE_LANES` repository variable; without it the job is skipped.
The job runs only scheduled or manually dispatched `main` code, never pull
requests or forks. Each device runner's job-started hook
(`tools/ci/perf-runner-job-started.sh`, installed outside the workspace) refuses
any other job before it runs, so admission does not depend on pull-request YAML.
Registration steps and the trust boundary are in
[Controlled device lane](runtime-profiling.md#controlled-device-lane).

The `gpu-device` workflow runs the physical GPU test suites the same way: on
self-hosted runners listed in `LUDUS_GPU_DEVICE_LANES`, for scheduled or
dispatched `main` runs only, behind its own hook
(`tools/ci/gpu-runner-job-started.sh`). It tests the newest promoted commit
that has a [published SDK](#publish-prebuilt-sdks-after-promotion) instead of
building the engine on the device. See
[Physical GPU suites](runtime-profiling.md#physical-gpu-suites).

## Sanitizer failure controls

`LUDUS_ENABLE_UBSAN=ON` propagates `-fno-sanitize-recover=undefined` through the
same project options as sanitizer instrumentation. Recoverable UB therefore
fails the invoking test. Thanks to LLVM's
[Clang 23 UBSan usage contract](https://releases.llvm.org/23.1.0/tools/clang/docs/UndefinedBehaviorSanitizer.html#usage)
for the fatal recovery policy and signed-overflow control.

Enabled ASan, UBSan and TSan builds register `sanitizer-control` CTest tests.
Their deliberately defective children live only in `tests/quality/`; they are
never installed or called by production. Each Python driver requires clean
startup to exit zero, then requires a separate defect process to exit nonzero
and emit the specific bounds/overflow/race diagnostic. A recovery exit, unrelated
crash, runtime startup failure, truncated output or timeout is a failed control.
`WILL_FAIL` alone is insufficient and is not used.

Run the controls after building the selected sanitizer preset:

```bash
./scripts/build linux-clang-asan-ubsan
out/host-tools/venv/bin/ctest --preset linux-clang-asan-ubsan --label-regex sanitizer-control --output-on-failure --no-tests=error
```

On macOS use `macos-clang-asan-ubsan`. TSan remains a separate build tree;
its existing CI job now builds and runs `ludus_tsan_control_child` before the
concurrency acceptance suite. It follows LLVM's [Clang 23.1.0 ThreadSanitizer
usage example](https://releases.llvm.org/23.1.0/tools/clang/docs/ThreadSanitizer.html#usage):
parent and worker write one shared global volatile slot before joining, using
direct `pthread_create`/`pthread_join` calls with explicit error checks. The
worker polls a separate relaxed atomic gate set after the parent's write. This
forces the conflicting access to follow the live parent's write in wall-clock
time without a release/acquire happens-before relationship. Using release/acquire
for this gate would remove the intentional defect. Volatile stores remain
visible in optimized builds. CI requires 16 consecutive successful clean/fault
control pairs with `--repeat until-fail:16`; any failure stops acceptance rather
than retrying to obtain a pass. Native Clang controls explicitly locate the
compiler's LLVM symbolizer; missing symbolizers fail configuration. Control
children receive explicit sanitizer options with no inherited suppression/log
redirection; UBSan requests runtime recovery to prove the compiler policy still
terminates. This environment applies only to the test children.

Each child has a 15-second deadline and 1 MiB log ceiling; each two-process
control has a 2 MiB raw-log ceiling. Its unique run directory under
`out/build/<preset>/tests/quality/<kind>-evidence/` retains clean/fault logs and
`results.json`. Sanitizer and TSan CI jobs preserve that evidence even on failure.
The macOS sanitizer preset runs and preserves controls before native runtime and
Behavior acceptance, so a later application failure cannot prevent their capture.
Its separate Debug diagnostic configure retains its startup/decision tests.
The `ludus_editor_tests` build target also prepares the split editor test executables
registered alongside it. This keeps the sanitizer job's `editor` label runnable
when a captured candidate introduces a new test executable before its workflow
definition reaches `main`. Keep that dependency closure current when splitting suites.

## Q1 analysis and host tooling

Platform/tooling owns the new baseline checks and finding triage. They remain
advisory for at least two weeks; promotion requires reviewed Linux/macOS/browser
inventories and findings, an accountable maintainer and measured runtime cost.
Existing format, tidy, compiler, sanitizer and source-inventory gates stay
required. Advisory commands still exit unsuccessfully for findings, missing
tools, omissions, timeouts or incomplete output; CI explicitly tolerates their
step failure during rollout and preserves their evidence. Artifact failures are
not advisory. Complete macOS source admission has a separate required
`--inventory` step; Linux/browser inventories run inside their required tidy
checks. Analyzer findings cannot excuse source omissions.

```bash
./scripts/setup-quality-tools   # explicit network install into ignored out/
./scripts/check --tooling       # no installation, configure or engine build
./scripts/check linux-clang-development --analyzer
```

`config/tool_versions.json` pins Ruff and actionlint, including SHA-256 checksums
for actionlint's Linux/macOS x86_64/arm64 archives. Checks verify exact executable
versions and record executable digests. `ruff.toml` enables selected syntax,
undefined-name, duplicate-definition/key and invalid-control-flow rules. It
does not introduce formatting or import-order churn. The command inventories
tracked Python files and Python entry points without extensions; vendor code is
excluded explicitly. Stage new files before a local check to include them.
actionlint checks every `.github/workflows/` YAML workflow's syntax and expression
contracts. Embedded Python/ShellCheck adapters are disabled so optional unpinned
tools cannot silently change the check. Composite action YAML is not claimed as
actionlint coverage. ShellCheck remains a separate future rollout.

`config/clang-analyzer.yml` selects stable LLVM 23 `core`, `cplusplus` and `unix`
families. Experimental/opt-in checkers are not enabled.
The released Move check uses `WarnOn=KnownsOnly`: it models known standard types
without treating Ludus' documented empty/reusable moved-from states as errors.
`--analyzer` uses the same
complete per-configuration native inventory and bounded execution as required
tidy. Browser checks now reconcile their database with the independent CMake
File API too, retaining explicit Emscripten flags. Linux shards, the complete
macOS Development build and both browser profiles produce advisory baselines;
no baseline suppression file is generated. Fix a finding or justify a narrow
source suppression before promotion.

The initial local macOS Development scan examined 267 sources / 291 compile
commands, including fault-test variants, with no inventory omissions. After
reviewing the Move model, four commands report findings in three sources:
`diagnostic_format.cpp` (null argument/count relationship), `namespace.cpp`
(empty span versus entry allocation, two variants), and `jobs.cpp` (graph
destruction/initialization). These remain unsuppressed advisory findings for
maintainer path review; this scan does not establish that they are defects or
that other supported-platform baselines are clean. The same build passes its
native headless tests; device availability is reported separately.

Unique `out/quality/tooling/run-*/` directories retain Ruff/actionlint logs,
commands, versions, digests, source counts and status. Analyzer evidence remains
under `out/quality/analysis/run-*/`. CI uploads both for 14 days, including failed
checks. Regression controls prove actual Ruff/actionlint/analyzer diagnostics
reject known-bad inputs and cover checksum, empty/missing scope and editor setup
boundaries. [VS Code setup](building.md#vs-code) uses the same prepared preset
for clangd and Ludus tasks without rewriting custom editor files.

## Measuring feedback

GitHub's separate setup/build/test/analysis steps expose phase durations.
Compiler jobs publish cache statistics, and the budget job uploads its detailed
profile. The budget, Linux editor and macOS native jobs also run the
[build graph check](build-profiling.md#build-graph-check), which counts
compilations instead of timing them and fails when several targets compile the
same source. Compare cold and warm runs across several commits when evaluating
changes; parallel jobs can lower completion time while increasing runner minutes.
The browser workflow continues to test the exact packaged Release ZIP and
cancels superseded pull-request runs independently. Renderer browser coverage runs
in separate baseline (L0–L4) and scaling (L5) jobs, each with a ten-minute
budget and its own evidence artifact. All image oracles and backend cases remain
required; the packaged browser lane retains RHI, camera and scripting coverage.
