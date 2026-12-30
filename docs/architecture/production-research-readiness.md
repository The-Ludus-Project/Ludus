# Production and research readiness review

**Recommendation for the next planning cycle.** Protect authored work and
installed games first. In parallel, make it possible to reject an invalid
measurement before it enters a comparison. Use one game and one rendering
experiment to prove those improvements end to end. The main risk across
these workflows is accepting success from the wrong operation, revision,
device or attempt.

This is a review of [develop at afaf9a20e](https://github.com/The-Ludus-Project/Ludus/tree/afaf9a20e95420dec7fb8634edb3a5339e9134ca)
on 2026-12-26. The validated branch was [8de1a98f6](https://github.com/The-Ludus-Project/Ludus/tree/8de1a98f6f33a27d6e9094bf5b26a1c64da09f4f).
The review follows selected paths through the Editor, runtime, renderer,
host tools and installed consumers. It includes small host-side probes.
It gives no engine-wide release verdict and changes no CI gates.

## What remains

As of 2026-12-29, fixes for all 13 follow-ups below (#4253 to #4265) are
merged into `develop`. [#4259](https://github.com/The-Ludus-Project/Ludus/issues/4259)
and [#4262](https://github.com/The-Ludus-Project/Ludus/issues/4262) still wait
for validation evidence. The tables keep the original findings and acceptance
as a record. Read the linked issues for current state.

The production trial remains open. The rendering comparison has a decision.

- **Production:** people new to Ludus going from **New Project** to a
  standalone app, in [#4656](https://github.com/The-Ludus-Project/Ludus/issues/4656).
  The [starter and second-app evidence](playable-world-workflow.md#starter-and-second-app-evidence)
  covers macOS on Metal without participants.
- **Research:** [replayed Apple M5 measurements](renderer-systems.md#opacity-layout-decision)
  for [#4632](https://github.com/The-Ludus-Project/Ludus/issues/4632) rejected
  the speedup claim. The native preview returns to CPU BVH order.

On 2026-12-30 the maintainer put a rendering trial with people new to Ludus
([#4743](https://github.com/The-Ludus-Project/Ludus/issues/4743)) ahead of the
production trial. See the
[current outcomes](../wiki/contribute/index.md#current-outcomes) for choosing work.

## Where to spend the next review

Before these follow-ups, [Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1)
had 844 open, unarchived issues from this repository. Of those, 736 were in
Backlog, 4 Ready, 18 In Progress, 7 In Review and 79 In Validation. Of the
736, **531 were P4 or P5**. All five P1 items were already In Validation.
These are counts of cards, without an estimate of cost or completion.
A new technique needs a concrete decision it can change. Several important
decisions already have implementations waiting for evidence.

| Existing work | What the evidence still needs to decide |
| --- | --- |
| [Published project SDKs #2952](https://github.com/The-Ludus-Project/Ludus/issues/2952#issuecomment-8104633297) | The generated Linux project installed its published SDK, then CMake missed Wayland. Repeat with the same pin on a clean host. A successful build from source cannot establish the published path. |
| [Playable World #1609](https://github.com/The-Ludus-Project/Ludus/issues/1609#issuecomment-8054556345) | Separate the demonstrated macOS Metal edit, Play and export route from the unrun first-player trials. Decide their scope with the maintainer before calling the template usable by a new author. |
| [Project BRDF #1310](https://github.com/The-Ludus-Project/Ludus/issues/1310#issuecomment-7447948906) | Inspect the actual saved-World provider case on a capable device. Keep its result distinct from the passing transport case and hosted skips. |
| [Wave artifacts #2626](https://github.com/The-Ludus-Project/Ludus/issues/2626#issuecomment-7447963472) | Confirm repeated exports on the revised solver and isolate cold preparation on the named Intel device. Repetition of the earlier solver does not qualify its replacement. |
| [Atmosphere #2674](https://github.com/The-Ludus-Project/Ludus/issues/2674#issuecomment-7447951903) | Inspect upsampling artifacts and the named Stats subpasses in the same authored Editor view. Preserve the image and pass breakdown together. |
| [Detached debugging #1260](https://github.com/The-Ludus-Project/Ludus/issues/1260#issuecomment-7599213551) | Test whether a second reviewer can distinguish an emissive edit from exposure. A black pixel satisfies both exposure equations. Use the [deciding sample and controls](graphics-debugging.md#review-the-clustered-deferred-exposure-and-texture-fixture). |

The links record the evidence reviewed. Recheck newer comments, merged
changes and actual prerequisites before assigning work. Keep the
[ordered Ready queue](../wiki/contribute/index.md#prioritize-roadmap-work).
The following proposals are independent Backlog items. Their ordering
expresses risk, without introducing dependency edges.

## Production decision

**Can a team edit, recover, build and distribute the same game?** Use the
[locked-door example and First Person template](playable-world-workflow.md#start-a-first-person-project)
for the macOS Metal route. Start from an installed toolchain and a clean
project. Keep a second project selecting the same engine. Record the
starting World, spawn, expected interaction and saved inputs. Change the
interaction, save it, use Play, then launch the extracted Release away
from the sources and caches. Compare the expected action sequence and
observable result, allowing for the declared differences between profiles.
Use the separate [hosted World](engine-loop.md#3-the-engine-game-path-cannot-draw-a-world)
fixture for module suspension. The first-person player cannot qualify that ABI.

### Protect the author and the installation first

| Owner and issue | Evidence at the reviewed revision | Decisive counterexample to rule out |
| --- | --- | --- |
| [Voxel draft #4258](https://github.com/The-Ludus-Project/Ludus/issues/4258) | Source review. Close clears a draft, yet replacing the World can leave it attached. | Discard A, save B, then find edits in A's grid. Also try Cancel and a rejected B. |
| [SDK references #4253](https://github.com/The-Ludus-Project/Ludus/issues/4253) | Fixture reproduced. Project creation succeeded with a nondefault store. Its selected engine appeared in the prune preview. | Prove both projects retain a usable engine until the last selection is cleared. |

Use disposable roots for destructive tests. Confirm the exact bytes before
and after reopening. Treat an unexplained write to another document or
removal of a selected engine as a reason to withhold the affected workflow
from a release. This is a recommendation for that workflow, independent
of the branch promotion checks.

### Carry the correct revision across each boundary

| Owner | Next change and acceptance |
| --- | --- |
| [Voxel persistence](voxel-worlds.md#recovery-contract) | [#4259](https://github.com/The-Ludus-Project/Ludus/issues/4259) Inject failure after World JSON publication. Reopen and retry without overwriting an external grid edit. |
| [Preview and import](editor-gui-systems.md#which-completion-may-accept-an-import) | [#4260](https://github.com/The-Ludus-Project/Ludus/issues/4260) Implemented with [regressions and images](../development/editor-workspace.md#import-frame-evidence). Only a matching frame of B may authorize B. [#4414](https://github.com/The-Ludus-Project/Ludus/issues/4414) owns the physical adapter runs. [#4261](https://github.com/The-Ludus-Project/Ludus/issues/4261) Lose a response after a durable write and reconcile it without publishing again. |
| [GameHost](engine-loop.md#script-suspension-and-world-extraction) | [#4262](https://github.com/The-Ludus-Project/Ludus/issues/4262) Implemented with [headless regressions](engine-loop.md#script-suspension-and-world-extraction). A module suspended after a partial mutation is not extracted, and its earlier frames still retire. Device pixels during suspension remain to be recorded. |
| [Installation and repair](project-sdk-workflow.md#proposed-recovery-contracts) | [#4254](https://github.com/The-Ludus-Project/Ludus/issues/4254) Require explicit repair on every retry and preserve an interrupted installation. [#4255](https://github.com/The-Ludus-Project/Ludus/issues/4255) Make the command suggested by Check Setup work after a checkout disappears. |
| [Build and release](project-sdk-workflow.md#match-configured-built-and-packaged-sdk-inputs) | [#4256](https://github.com/The-Ludus-Project/Ludus/issues/4256) Inspect the actual compiler, package and linked inputs after an override or header change. [#4257](https://github.com/The-Ludus-Project/Ludus/issues/4257) Prove a bound graph and player come from the intended Release resolution with Development absent. |

Keep ownership local. The document owns the accepted revision, the
renderer owns completion and image leases, the host owns completed updates,
and the installer owns published prefixes. A common test sequence is useful
across all four. Start from accepted A, request B, delay or reject B,
interleave a later request, retry, and reopen. Compare the requested,
accepted, visible and durable identities where applicable. They may
legitimately differ during preparation. State exactly when each advances.
A single global generation counter would lose independent lifetimes such
as a renderer still presenting A after a module reload to B.

## Research decision

**Can another engineer reject a false improvement from the saved artifacts?**
Require an independent rerun of one comparison before using it to pick a
default. Keep the existing [scene catalog](../development/benchmark-scenes.md#adding-and-running-a-case)
and [quality evidence contract](engineering-quality.md#8-evidence-and-error-report-contract).
Start with the opacity comparison because it already has two layouts, a
shared integrator and a correctness fixture.

1. **Bind the experiment.** State the claim, competing explanation, exact
   build and content, estimator, seed schedule, view, device, quality
   tolerance and minimum useful gain before measuring. Name the decision
   if the result is inconclusive. Keep private inputs out of published bundles.
2. **Prove the observation.** [#4263](https://github.com/The-Ludus-Project/Ludus/issues/4263)
   tests whether both offline readers retain [optical settings](renderer-systems.md#raw-capture-and-installed-sdk).
   [#4264](https://github.com/The-Ludus-Project/Ludus/issues/4264) tests whether a
   [ledger row](../development/gpu-coverage-ledger.md#check-the-source-attempts-before-accepting-a-row)
   refers to the right adapter and attempt. These checks serve optical and
   hardware claims respectively. A layout study can exercise its own saved
   records independently.
3. **Challenge the result.** For [#4265](https://github.com/The-Ludus-Project/Ludus/issues/4265),
   remove a sample file and replace one record with an uncommitted pixel.
   A report accepting either pair cannot establish equivalent work.
   Restore the corpus and compare the baseline against itself, then run
   balanced orders on the same physical adapter. Keep the original attempt,
   per-run medians, warm p95, quality deltas and setup cost separate.
4. **Make the decision.** Use independent paired runs as repetitions.
   Consecutive frames in one run share clock, thermal and cache state.
   Report effect size and uncertainty across runs. Retain the baseline if
   the gain disappears on order reversal, falls within repeat variation,
   misses the declared minimum or costs unacceptable quality. A negative
   result closes the experiment when its decision is recorded.

For reference transport, require [matched CPU and GPU integrals](renderer-systems.md#cpu-and-gpu-reference-implementation-requirement)
and an independent control. Both implementations can share a bias. The
[bare filament study](../development/benchmark-scenes.md#rt1-and-the-bare-filament)
shows why a repeatable frame alone is weak evidence. Judge raw linear
values by region, sample counts and the declared error model before any
display transform. Keep denoising and temporal reuse out of this decision.

## Reproduce the review findings

These probes used Python 3.12 on macOS, the checked-out host modules and
temporary fixture data. No installed player, actual adapter or customer
project participated. The linked issues include exact inputs and expected
acceptance. The remaining findings above are source traces or previous
issue evidence.

| Fixture and operation | Observation |
| --- | --- |
| [SDK prefix helper](../../scripts/python/test_ludus_tools.py), two store roots and a tooling-owned entry | The override selected the explicit root. Its reference list was empty and dry-run prune proposed one removal. No prune was applied. |
| [Corrupt archive fixture](../../scripts/python/test_ludus_failure_scenarios.py), replace the manifest with `{}`, then repeat ordinary installation | `SdkCorrupt` followed by success without `--repair`. Cancellation safety still needs a fault test. |
| [SDK stamp](../../scripts/python/ludus_tools/resolve.py), change only the fixture's public header | The stamp stayed equal. Whether a real game links stale output requires a consumer build. |
| [HDR decoder](../../scripts/python/capture_hdr.py), complete one-pixel optical record at 550 nm | Angular spectrum and single-edge UTD decoded. Multiple-edge UTD was rejected at the header mask. |
| [Ledger fixtures](../../scripts/python/test_gpu_coverage.py), reverse the order of two sections for one test | Last result won. The mismatched adapter control emitted a warning alongside a passing row. |

## Review a proposed change

Bring the smallest failing example to the owning issue, then rerun it
through its actual consumer. Record revision, supported target, command,
expected and observed state, failure control and evidence link. Separate
coverage of a component, an integrated journey and a physical device.
Update the owning design when the behavior or limits change. Keep new
ideas conditional until a named workload exposes a cost or failure.
The [A3 animation](skeletal-animation.md#a3-review-before-implementation)
and [F1 foliage](foliage.md#decision-order-for-direct-raster) plans show
how to bound acceptance before adding more techniques.
