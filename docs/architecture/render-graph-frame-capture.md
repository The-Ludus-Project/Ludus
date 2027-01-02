# Render graph frame capture

Status: proposed October 29, 2026. Phase 1, the engine capture and its file, is
implemented as of October 30, 2026, with the departures listed under
[Phase 1 implementation notes](#phase-1-implementation-notes). Phase 2, the editor
source and comparison, is implemented as of October 30, 2026; see
[Phase 2 implementation notes](#phase-2-implementation-notes). Phase 3, the capture
budget decision, was measured and decided the same day; see
[Phase 3: capture budget decision](#phase-3-capture-budget-decision). Phase 4a, the
capture budget and its package, is implemented as of October 30, 2026; see
[Phase 4a implementation notes](#phase-4a-implementation-notes). Phase 4b, the tiled
submission, is implemented as of October 30, 2026; see
[Phase 4b implementation notes](#phase-4b-implementation-notes). The editor's
automatic use of the capture profile, split out of phase 4b as phase 4c, is
implemented as of October 30, 2026; see
[Phase 4c implementation notes](#phase-4c-implementation-notes). Phase 5, capturing
a library output the viewport does not draw, is implemented as of November 1, 2026;
see [Phase 5: library captures](#phase-5-library-captures). The Editor's frame
interval during captures was measured on Metal on December 19, 2026, and automatic
bands are now sized from measured time; see
[Editor frame interval during captures](#editor-frame-interval-during-captures).

A render graph is the project's rendering scheme. Today it runs in only two ways:
as the World viewport's interactive renderer, or for one frame as the raster side
of a [reference comparison](../development/editor-workspace.md#compare-with-the-viewports-render-graph).
Neither way produces a saved, converged image of the graph's own estimator. This
design adds a third way: **capture a frame** with a chosen graph, configuration and
output, at a target sample count. The capture freezes the scene and camera, runs
off the display loop and saves linear HDR.

The motivating case is the
[polygonal-light-sampling template](../development/render-graph-templates.md#compare-brdf-importance-sampling-for-polygonal-lights).
Its four outputs compare Peters' estimators. Comparing their variance requires
converged images, and the viewport can show those but not save them.

## Estimator warm-up

A scene compute program may declare `capture_warmup_setting` in its shader manifest,
naming an existing UInt32 graph setting. The cooked package carries that setting's
value per callback set. A capture follows the selected output to its ray pass and
runs that many startup invocations **before** the requested collection budget.
For example, 64 requested MH samples with 128 burn-in steps runs 192 invocations.
The progress text distinguishes warm-up from collection; it never calls a capture
complete after only the 64 discarded startup invocations.

This adds scheduling metadata, without changing shader transport, estimator
weights, random addresses or interactive accumulation limits. IID programs default
to zero. A zero-valued warm-up setting adds no work. The requested count plus
warm-up must fit the existing capture limit; an oversized request names both counts
and asks for fewer requested samples or a lower authored warm-up setting.

Runtime package version 33 appends `MAX_RAY_PROGRAMS` uint32 warm-up counts after
the scene resource word. Earlier versions decode with zero. Generated C++ programs
and runtime packages carry the same values. Raw LURGCAP sample counts and the
capture's `TargetSamples` still count **all invocations**, including warm-up, so
the existing file layout and latest-ratio arithmetic remain unchanged. MCMC counts
are not independent samples or an effective sample count. Pending RB tours keep
the estimator's existing behavior; the capture does not invent a final tour weight.

Older imported copies of the shipped MH/Jump Restore template are recognized by
the exact unchanged chain-source SHA-256, entry point and UInt32 `MH_BURN_IN`
setting. Rebuilding adds the same metadata without rewriting authored files.
Customized copies need the explicit declaration; they are never guessed from a
program name or from a black output.

## Goals and non-goals

The proposed [sequencer image capture runner](sequencer-cinematics.md#capture-execution)
orchestrates this frozen-frame operation at successive exact sequence times.
That design owns multi-frame timing, scene overrides and run manifests; this
page continues to own one render-graph image's convergence and readback.

Goals:

- Capture any cooked project graph, not only the one the viewport draws, using
  the same package, configuration, output route and renderer choice semantics as
  the viewport.
- Reach an exact, user-chosen sample count per pixel. The image is the graph's own
  compensated linear mean, with exact counts when the capture stops early.
- Save linear HDR with the identity of everything that produced it: package bytes,
  configuration, output, scene, camera and sample count.
- Leave the interactive viewport untouched. Its drawable view, accumulation and
  device work continue as they would without the capture.
- Keep the capture loop in the engine so the editor, an installed-SDK tool and CI
  can share it.

Non-goals:

- **The capture is not a reference.** A graph capture is the graph's estimate. It
  does not satisfy the
  [CPU and GPU reference requirement](renderer-systems.md#cpu-and-gpu-reference-implementation-requirement),
  and it does not replace RT1.
- **It does not relax compiled contracts.** Query budgets, payload sizes and
  package limits are compiled into the package. A capture runs the package as it
  was built; see [Budgets](#budgets-the-polygonal-light-case).
- **No new render-graph node kinds.** The capture reads what the graph already
  produces.

## Current building blocks

| Piece | What it already does | What a capture needs from it |
| --- | --- | --- |
| `ViewportRasterCapture` (`apps/editor/src/internal/viewport_raster_capture.h`) | Loads the viewport's package, fallback, output and **Force raster** choice into a private `RenderGraphPreview` on the viewport's device, with a frozen camera. Renders offscreen, reads the output back and never presents. Draws until the graph's shadow maps are complete. Stops waiting for an accumulating graph after `RASTER_CAPTURE_MAXIMUM_FRAMES` (64). | The producer model; a sample target instead of a frame cap; any graph, not only the live one. |
| `ViewportReferenceCapture` and the **Reference…** window | Progress, **Stop**, partial saves with exact counts, `LUHDR01` plus PNG, time-sliced `Service(budget)` on the GUI thread. | The window, its life cycle and its save path. |
| **Accumulate** node | A compensated running mean of linear radiance in an FP32 structured buffer (sum/count and compensation per pixel), fused into the producing ray dispatch. It stops at its sample limit, at most `MAX_ACCUMULATION_SAMPLES` (4096, `render_graph_format/plan.h`), and restarts on camera, scene, extent or shader replacement. | Its FP32 mean and count, rather than the RGBA8 or RGBA16F texture written after it. |
| `RenderGraph::HasPendingSamples()` | Tells the host that a final ray writer is still averaging. | Also the committed sample count. |
| `LUHDR01` ([raw capture](renderer-systems.md#raw-capture-and-installed-sdk)) | FP32 RGB mean plus a uint32 count per pixel. The header is specific to RT1: profile, sampler, depth, roulette and light-sampling flags. | The pixel record; a header that identifies a graph instead of RT1. |

## Design

### Capture source

A capture source names:

- the cooked runtime package, bound by its runtime identity (the SHA-256 of its
  bytes, which already binds the configuration);
- the root configuration;
- the output route: an exported color, or another attachment the viewport's output
  list offers;
- the raster fallback package and the **Force raster** choice, with the viewport's
  meaning.

The capture window defaults the source to the World viewport's current selection.
It can name any built package in the project. A source that is not built, is
stale or does not match its saved draft is rejected with the existing build
diagnostics. The capture never builds implicitly.

### Frozen inputs

`Start` copies everything the capture depends on: scene snapshot and revision,
camera (view description), extent, source and settings. Later edits, navigation,
rebuilds or a change of graph in the viewport do not affect a running capture;
capture again to include them. This is the reference capture's
[existing rule](../development/editor-workspace.md#reference-capture-of-the-viewport).

### Samples

The capture's target `N` ranges from 1 to the capture maximum. The proposal uses
the reference window's `MAXIMUM_REFERENCE_SAMPLES` (65,536) so both sources admit
the same range.

- **The captured route must have an Accumulate on it.** The capture resolves the
  last Accumulate upstream of the selected output and reads that operation's mean.
  A ToneMap after it still produces the PNG.
- **Raster-only routes** are deterministic. They capture one frame and record
  `N = 1`.
- **A ray route without an Accumulate is rejected.** The repair message says to add
  one. Averaging is an authored statement that the output is a Monte Carlo mean, and
  a capture should not infer it.
- **Sample limit override.** The private producer gets a new
  `RenderGraph` capture option: an accumulation limit that replaces the authored
  Accumulate limit, up to the capture maximum. It applies only to that producer. The
  authored package, the live viewport and `MAX_ACCUMULATION_SAMPLES` for
  interactive rendering stay unchanged. Without this override, a target above the
  authored limit is rejected with the limit named.
- **Seeds.** Graph sampling is already deterministic for an identical camera and
  scene revision. The capture records that revision. An explicit seed setting needs
  a renderer option and is listed under [Open questions](#open-questions).

### Readback

The linear image comes from the Accumulate's FP32 mean and count, not from its
output texture. That texture may be RGBA16F, which rounds radiance to about three
decimal digits. A new `RenderGraph` operation copies the mean and the committed
count of one Accumulate. It follows the GPU-compute reference's schedule: after the
first sample, every 16th sample and at the end. A copy is a separate readback that
never stalls the frame that produced it.

Every pixel of an accumulating route has the same count, so the per-pixel counts in
the file are uniform. They stay in the record so partial and complete captures share
one layout.

### Execution

The engine owns the loop. A new `graphics::renderer::RenderGraphCapture` class
provides `Start`, `Service(budgetNanoseconds)`, `Release`, `GetInfo`, `CopyPixels`
and `Encode`. It drives a private `RenderGraph` on a borrowed device. It renders to
offscreen targets and never presents. `Service` submits at most one frame per call,
never waits for the GPU and returns its phase:

- `Preparing`
- `Rendering`
- `Complete`
- `Failed`

The editor wraps it as the reference window wraps `ViewportReferenceCapture`. An
installed-SDK tool can use it with a scene snapshot and a camera, without the
editor.

- **Isolation.** The capture has its own producer, resources and accumulation. The
  live viewport keeps drawing, and its drawable view and accumulation history are
  unchanged by a capture's start, failure or cancellation.
- **Cancellation.** **Stop**, closing the window and stopping the viewport device
  cancel the capture. Committed samples stay readable for a partial save, as with
  the reference capture.
- **Failures.** A latched shader failure (`queries.HasFailed`), a nonfinite or
  negative estimate, or an exhausted query budget makes the graph draw its failure
  colour. The capture counts latched pixels at each readback. Any latched pixel makes
  the capture `Failed`, with the count, rather than `Complete`. The reason depends on
  the separate failure-reporting work that carries a failure code from the shader to
  the host. Until that lands, the capture reports the count and the first pixel's
  coordinates.

### Budgets: the polygonal-light case

A capture does not lift the 8-emissive-triangle limit of polygonal-light-sampling.
That limit comes from the
[scene interface's query budget](shared-scene-shader-contract.md#build-history-and-rollout).
`visibility_queries` is a per-sample bound, at most 16, compiled into the package,
and `TestVisibility` enforces it per launch invocation. It is not a frame-time
setting, so running off the display loop leaves it unchanged. The repository does
not record why the maximum is 16.

Removing the limit for capture is a contract decision, separate from this design.
The options, in order of preference:

1. **A capture profile in the scene interface.** The manifest declares interactive
   and capture query budgets, and the cook compiles a capture variant of each ray
   stage. Larger budgets make each dispatch longer, so the capture variant
   dispatches the image in tiles to keep each command buffer below the GPU watchdog
   (seconds on macOS and Windows). Tiled dispatch needs a renderer extension, and
   its measured cost sets the capture maximum.
2. **A batched or emitter-scaled visibility query** whose budget follows the scene's
   emitter count. This changes the contract for every traversal, interactive
   included.
3. **Raising `MAX_VISIBILITY_QUERIES`** for every technique. This is simplest, but
   the limit stays and every interactive graph pays for it.

Peters' method still costs two shadow rays per light per pixel, so a scene with
thousands of emitter triangles stays expensive with any option. The
[RIS template](many-area-light-sampling-reference-review.md) covers many lights by
selecting among them.

### File format

`LUHDR01`'s header describes RT1 settings that a graph does not have. A graph
capture uses its own header with the same pixel record (three FP32 mean channels and
a uint32 committed count, top-left order):

- magic and version;
- runtime identity (SHA-256), configuration name, output route and Accumulate
  operation id;
- extent, committed and target samples, scene digest and revision;
- world-to-clip matrix, eye position and projection flags (orthographic, reverse-Z,
  infinite far);
- flags: partial, failed, raster-only and sample-limit override.

Following the module layout rule in [AGENTS.md](../../AGENTS.md),
the record layout lives in a header-only format target that the encoder,
`scripts/reference-hdr` and readers share. `scripts/reference-hdr` learns the second
header, and comparisons accept either file. The PNG beside it uses the graph's own
display output, with its ToneMap, so it matches what the viewport shows.

### Editor workflow

The **Reference…** window becomes **Capture…**, with a **Source** choice:

- **RT1 reference**, the current behaviour.
- **Render graph**, with package, configuration and output defaulting to the
  viewport's selection.

Long side, samples, **Stop** and **Save…** keep their meaning. Scattering depth and
traversal apply only to RT1. The comparison can then put a graph capture against an
RT1 capture of the same frozen camera. That replaces today's frame-capped raster
side (`RASTER_CAPTURE_MAXIMUM_FRAMES`) with a converged graph image, and the
difference statistics keep their meaning.

## Acceptance

1. **Determinism.** Two captures with identical inputs produce bit-identical files
   on one device and build.
2. **Sample count.** A capture with target `N` commits exactly `N` samples, both
   below and above the authored Accumulate limit (the latter with the override). A
   capture stopped early saves exact counts and the partial flag.
3. **Linear parity.** The captured mean equals the graph's displayed mean after
   the same sample count, up to the output texture's rounding. The FP32 file is
   never rounded through RGBA16F.
4. **Isolation.** Regression tests show the live viewport's drawable generation,
   accumulation count and pending samples are unchanged by a capture's start,
   success, failure and cancellation.
5. **Failure.** A route with latched pixels, such as polygonal-light-sampling on a
   scene with more than eight emissive triangles, ends `Failed` with the latched
   count. It is never `Complete`.
6. **Rejections.** A ray route without an Accumulate, a target above the limit
   without the override, and a stale or unbuilt package each reject with a repair
   message and change nothing.
7. **Format.** Encode, decode and `scripts/reference-hdr` conversion round-trip, and
   an RT1 `LUHDR01` file still converts unchanged.
8. **Platforms.** Metal first, Vulkan in batch CI. The browser editor has no project
   graph viewport, so graph capture is unavailable there and the window says so.

## Phases

1. **Engine capture and file.** `RenderGraphCapture`, the Accumulate mean/count
   copy, the sample-limit override for a private producer, the graph capture
   header and `scripts/reference-hdr` support. Includes acceptance items 1–7, with
   tests on the existing template fixtures.
2. **Editor.** The **Capture…** window with its source choice, and a graph capture
   as the comparison's raster side.
3. **Capture budgets.** Decide among the [budget options](#budgets-the-polygonal-light-case),
   measure tiled dispatch against the GPU watchdog, and revise the scene interface
   contract if that decision requires it. Decided:
   [Phase 3: capture budget decision](#phase-3-capture-budget-decision).
4. **Capture profile.** Implement the decision. This covers:
   - `capture_visibility_queries` in the scene interface, with the build admission
     and the editor control;
   - the cooked capture variant of the ray stages;
   - tiled dispatch for the capture's graph, sized from the measured cost per light;
   - the polygonal-light template's capture budget.

   Show it on a scene with more than eight and at most 128 emissive triangles.
   Delivered in two parts:
   - **4a:** the budget, the capture profile package and the template;
   - **4b:** tiled submission and the editor's use of the profile.

## Phase 1 implementation notes

Phase 1 delivers `graphics::renderer::RenderGraphCapture`
(`modules/graphics/renderer/include/ludus/graphics/renderer/render_graph_capture.hpp`),
two `RenderGraph` operations it uses, the `.lurgcap` layout
(`modules/content/render_graph_format/include/ludus/content/render_graph_format/capture.h`)
and `scripts/reference-hdr` support. Acceptance items 1–7 are tests tagged
`[render-graph-capture]` in `render_graph_ray_tests.cpp`, using the
polygonal-light-sampling template on the Cornell and many-emitter rooms, and the
`GraphCaptureExportTests` in `scripts/python/test_ray_reference.py`.

**Graph operations.**
- `RenderGraph::SetAccumulationLimitOverride` replaces every positive authored
  Accumulate limit for one graph instance, up to `MAX_RENDER_GRAPH_CAPTURE_SAMPLES`
  (65,536). Like a ray path capture request, it is called after initialization and
  before the first scene. Interactive graphs keep `MAX_ACCUMULATION_SAMPLES` (4096).
- `RenderGraph::GetAccumulation` borrows a ray pass's FP32 accumulation buffer after
  its producer completes. This promotes the test-only accessor to a supported
  operation.

**Departures from the design above.**
- **Raster routes are rejected, not captured as one frame.** A raster writer stores
  display-encoded 8-bit colour, which is not linear radiance. The capture reports
  `RasterRoute`.
- **The route can be checked without a device.** `FindRenderGraphCaptureProblem`
  applies `Start`'s route check to a plan alone. The editor records it for every
  resource when it loads a generation, so the reference window can explain a
  rejected output, and disable capturing it, before anything is created.
- **The scene is submitted separately.** `RenderGraph::Update` needs an initialized
  graph and borrows its inputs only for the call, so `Start` resolves the route and
  initializes, and `SubmitScene` follows once the phase is `AwaitingScene`. The
  scene and camera are frozen from then on.
- **`Service()` takes no time budget.** It submits at most one frame per call and
  never waits. The graph cannot render again before its previous producer finishes,
  so a budget could not admit more frames.
- **Read-back happens only at the end.** The accumulation is copied when the target
  is reached or after `Stop`. Reading it mid-capture would stall the next frame, so
  progress previews belong to phase 2.
- **The override is always set.** The capture sets it to the target even below the
  authored limit, so the number of submitted frames equals the committed count. The
  file sets `LimitOverride` when the target differs from the authored limit.
- **The file carries identities instead of names.** The configuration is bound by the
  caller's package identity (the SHA-256 of the cooked bytes), and the scene by an
  optional caller-supplied scene identity. The header has no configuration name or
  scene digest. Latched pixels are counted from the accumulation's odd history tag,
  and the count is stored with the `Failed` flag.
- **The surface is the caller's.** Frames are submitted to it as with
  `RenderGraph::Render`. Phase 2 must give the editor's capture a surface that does
  not present over the viewport.

## Phase 2 implementation notes

Phase 2 adds `ViewportGraphCapture`
(`apps/editor/src/internal/viewport_graph_capture.h`) and the reference window's
**Source** choice, documented in
[Capture the render graph](../development/editor-workspace.md#capture-the-render-graph).

- **Engine additions.**
  - `RenderGraphCaptureSettings::PreviewInterval` adds progress read-backs after the
    first sample and every interval; the editor uses 16. Each one pauses rendering
    until the slices are copied, then resumes. A latched pixel found by a progress
    read-back ends the capture.
  - The capture now rejects a surface-backed output, since rendering it would present
    the capture's frames.
- **Surface.** The capture submits through the viewport's surface, as the existing
  raster comparison does. The editor previews only exported offscreen colour, so no
  frame reaches the viewport.
- **Comparison.** With **Compare** on, the window first tries a graph capture at the
  reference's sample count. If the output cannot be captured, it falls back to the
  frame-capped raster capture and states the reason.
  `CompareGraphCaptureWithReference` shares one per-pixel core with the raster
  comparison and compares in linear space.
- **Departures.**
  - The toolbar keeps **Reference…** rather than becoming **Capture…**, which keeps
    the toolbar within its width budget.
  - **Stop** discards a graph capture like a reference capture.
  - A graph capture inherits the viewport's single camera for every plan camera, as
    the preview does.
  - It rejects incomplete scene coverage instead of drawing the diagnostic colour.

## Phase 3: capture budget decision

### What the budget bounds

`visibility_queries` is a count and nothing more. The generated wrapper stores the
technique's value in `RayQueryContext::MaximumVisibilityQueries`
(`scripts/python/ludus_tools/render_graph_ray.py`). `TestVisibility` in
`scene_shader.slang` compares a per-invocation counter with it and latches failure
when the count is reached. No storage, register or record size scales with the
budget, so raising the maximum costs nothing until a shader issues more queries.
The maximum of 16 arrived with the shared scene contract (`3f1ecd53`, October 20,
2026), and neither that commit nor the contract records a reason. What the bound
does in practice is cap the work one pixel can do in one dispatch.

### Measurement

The hidden test "Measure the GPU cost of polygonal-light shadow queries per
emissive triangle" (`[.capture-budget-measurement]` in
`render_graph_ray_tests.cpp`) measures this. It renders the polygonal-light
template at 288 × 192 (55,296 pixels) in the many-emitter room with 2, 4, 6 and 8
emissive triangles: same geometry, only the first tiles emit. It reports the
median per-pass GPU time over 64 frames after 8 warm-up frames, from
`rhi::GpuPassTimings`. Apple M5, Metal, two runs:

| Emissive triangles | Clamped MIS (ms) | Balance (ms) | Projected solid angle (ms) | LTC (ms) |
| --- | --- | --- | --- | --- |
| 2 | 1.59 / 1.56 | 1.50 / 1.51 | 0.81 / 0.81 | 0.94 / 0.93 |
| 4 | 3.03 / 3.18 | 2.94 / 3.18 | 1.68 / 1.73 | 1.88 / 1.92 |
| 6 | 5.06 / 4.72 | 5.27 / 4.59 | 2.90 / 3.22 | 3.03 / 3.26 |
| 8 | 6.93 / 6.38 | 6.86 / 6.27 | 3.63 / 3.38 | 4.09 / 3.79 |

The cost is linear in the number of lights.
- **Two-sample passes:** each emissive triangle adds about 0.8 ms, about 15 ns per
  pixel. This covers both samples and both shadow queries.
- **Single-sample passes:** about 0.45 ms, or 8 ns per pixel.

**Caveat.** These are lower bounds. The room's BVH is tiny, and deeper geometry
makes every shadow query more expensive. GPU clocks on this machine also vary
between runs, so compare within a run.

### What the numbers imply

- **Per-sample cost.** At 1920 × 1080, one clamped-MIS sample costs about 31 ms per
  emissive triangle:
  - at today's maximum (8 triangles), about 0.25 s;
  - for the staircase's thousands of emissive triangles, about a minute for one sample
    per pixel of one pass.
- **Budget cost.** Raising the budget costs nothing in itself. The time an author
  actually spends is pixels × lights × about 8 ns per shadow-sampled light per
  technique.
- **Dispatch time.** That time is bounded per dispatch by the platform's GPU timeout.
  Windows resets the display driver after two seconds by default (TDR). Metal ends a
  command buffer that runs too long with `MTLCommandBufferError.timeout`, but
  documents no fixed limit.
- **Interactive graphs.** For an interactive viewport the bound protects frame time
  and the watchdog. A viewport of 2.6 megapixels with 64 triangles would already take
  about 2.5 s per frame. So the interactive maximum should stay low.

### Decision

**Adopt option 1, a capture profile in the scene interface.** Phase 4 implements it.

- **Manifest.** A technique's `scene_interface` may declare
  `capture_visibility_queries`, defaulting to `visibility_queries`, up to a separate
  capture maximum. 256 is proposed: 128 triangles for two-sample estimators.
- **Cook.** It produces a capture variant of the ray stages with that budget, as the
  ray path capture already cooks a capture variant. Only `RenderGraphCapture` loads
  the variant; the viewport keeps the interactive budget.
- **Tiled dispatch.** The capture's graph renders the image in tiles. Each tile's
  estimated time, at the measured cost per light per pixel times its pixels, stays
  under a dispatch target of about 0.25 s, well under the two-second TDR default. This
  needs a renderer extension: a pass dispatched over a pixel sub-rectangle with
  accumulation unchanged. The target protects the watchdog, not Editor
  responsiveness: a band on the viewport's device can delay the Editor's next
  frame, and a second or high-priority queue does not guarantee preemption.
  [#3214](https://github.com/The-Ludus-Project/Ludus/issues/3214) measured the
  Editor's frame interval during a capture, and replaced the estimate with
  [bands sized from measured time](#editor-frame-interval-during-captures).
- **Polygonal-light template.** It declares `capture_visibility_queries: 256`. Peters'
  protocol then covers up to 128 emissive triangles in a capture. At 512 × 512 and 64
  triangles, one clamped-MIS sample is about 0.25 s, and 1024 samples of the four
  passes about 10 minutes.

**Why not the other options.**
- **Option 2**, a batched or emitter-scaled query, removes the count but not the
  linear time. It is a contract change for every traversal, interactive included.
- **Option 3**, raising `MAX_VISIBILITY_QUERIES` for every technique, would let an
  interactive graph exceed the GPU timeout with one authored number.
- **Many-light scenes** such as the staircase remain impractical for Peters' protocol
  under any option, by its own linear cost. The RIS template is their estimator.

## Phase 4a implementation notes

**The contract.** `scene_interface.capture_visibility_queries` is optional, and
admitted from `visibility_queries` up to `MAX_CAPTURE_VISIBILITY_QUERIES` (256,
`render_graph_ray.py`).
- `build_package(capture_profile=True)` replaces `visibility_queries` with it in a
  copy of the ray technique, so every ray wrapper of that build, plain and
  persistent, links the larger budget.
- The recipe carries `capture_profile`. `cook_runtime` refuses such a build, and
  `cook_capture_profile` writes it under `CAPTURE_PROFILE_PACKAGE_MAGIC` ("LURC").

**Packages and entry points.**
- CMake: `ludus_compile_render_graph(... CAPTURE_PROFILE_PACKAGE)` cooks
  `<NAME>.lurgcp`. It cannot be combined with `RUNTIME_PACKAGE` or
  `RAY_PATH_CAPTURE`.
- `RenderGraphPackage::DecodeCaptureProfile` is the only entry point that admits the
  magic. `RenderGraphActivation::Stage` refuses a capture profile, as it refuses a
  ray path capture.

**The template.**
- The polygonal-light template declares `capture_visibility_queries: 256`.
- Its shader now checks the light count against the linked
  `MaximumVisibilityQueries`, two per triangle, instead of a fixed 8. Its random
  layout bound rises to 128 triangles, which is 2 + 4 × 128 dimensions, inside the
  addressed-random range.
- Interactive behaviour is unchanged: eight triangles, then the failure colour.

**The editor.**
- The compute-template merge raises `capture_visibility_queries` like the other
  budgets.
- Editing **Visibility queries** keeps a declared capture budget at least as large.

**Evidence.** "A capture profile lets a frame capture shade the 32-emitter room that
the interactive budget rejects" (`render_graph_ray_tests.cpp`):
- `Decode` refuses the cooked `.lurgcp`, and `DecodeCaptureProfile` admits it;
- `RenderGraphCapture` completes two samples of the 32-emitter room with no latched
  pixel, which the interactive package fails.

Python tests cover the field's admission and the build, cook and refusal paths.

**Phase 4b** tiles the submission; see the next section.

## Phase 4b implementation notes

**Why separate submissions.** Tiles inside one frame would share one command buffer,
and Metal's timeout applies per command buffer. So each band of a sample is its own
submission: one `RenderGraph::Render`, one command buffer.

**The ABI.**
- The ray uniform grows from 224 to 240 bytes with a named `Tile` region: origin x
  and y, then the exclusive end x and y. The C++ `GpuPreviewUniform`, both Slang
  `Parameters` blocks and the cook's reflection check (`PARAMETERS_BYTES`) agree.
- `ComputeMain` adds the origin to the dispatch thread and returns outside the
  region. Pixel indices, sample streams and accumulation are therefore those of a
  whole-image dispatch. The polygonal-light template's hit record, indexed by the
  full extent, keeps working, because every pass of a frame dispatches the same band.
- **Package version 28.** It marks kernels that read the region.
  - Older packages still load for interactive use. Their kernels read only the first
    224 bytes and cover the whole image on every dispatch.
  - `RenderGraphPrograms::HasRayTiles` is true for version 28 packages and for every
    generated header. `RenderGraph::SetRayTileCount` refuses more than one band
    without it.

**The graph.**
- `RenderGraph::SetRayTileCount` splits every sample into up to
  `MAX_RENDER_GRAPH_RAY_TILES` (128) row bands. Band edges are
  `floor(band × height / count)`. When bands outnumber rows, an empty band
  dispatches one group row whose threads all return.
- Before each frame, the renderer prepares for every ray pass one uniform copy
  whose region selects the cursor's band, and its binding set. It builds them from
  the committed camera and replaces the previous band's pair, which retires with
  its completed producer. One pair per band would not scale to 128 bands: the RHI
  bounds live buffers and binding descriptors per kind, by default 128 records and
  512 descriptors. A camera commit releases the pair.
- A ray pass that reads a visibility buffer gets its bindings only once the raster
  producer's color and depth views are attached to its job. Preparing a band attaches
  them first, so a capture can start with any band count.
- A sample counts once its last band is submitted. This applies to
  `GetSubmittedRaySamples`, `HasPendingSamples` and the capture's
  `SubmittedSamples`. The band layout changes only at a sample boundary.
- `GetRayWorkload` reports the pixels of one sample, summed over ray passes, and
  the largest pass scene's emissive triangles plus analytic lights.

**The capture.**
- `RenderGraphCaptureSettings::TileCount` defaults to zero, which means
  `ComputeRenderGraphCaptureTileCount` of the scene's workload. #3214 replaced
  this with bands sized from measured time and raised `MAX_RENDER_GRAPH_RAY_TILES`
  to 1024, and #3829 sizes each band from a grid of cells. See
  [Column tiles for costly rows](#column-tiles-for-costly-rows).
- That estimate charges each pixel one camera query plus two shadow queries per
  light. The shadow queries are capped at the capture maximum of 256, since a
  kernel cannot exceed its linked budget. Each query costs the measured 8 ns, and
  each band targets 0.25 s.
- At 1920 × 1080 with 32 triangles that is five bands per pass.
- A sample that needs bands from a pre-28 package fails with `UntiledPackage`.
- **Stop** between bands keeps exact per-pixel counts. Rows of the finished bands
  then hold one more sample than `SubmittedSamples`.

**Evidence** (`render_graph_ray_tests.cpp`, `render_graph_tests.cpp`):
- "A tiled render graph capture accumulates exactly the pixels of an untiled one"
  compares the polygonal-light template's four-pass capture at 1, 5 and 128 bands
  of 64 rows, bit for bit.
- "A tiled render graph counts a sample once every band was submitted" checks the
  counters and the per-pixel counts after one round.
- "A render graph capture bands a ray pass that starts from a visibility buffer"
  captures the `visibility_secondary_rays` and `tiled_vbuffer_nee` templates whole, in
  two bands and in automatic bands, bit for bit.
- Further cases cover the refusal of bands from an untiled package, and the band
  estimate.

**Phase 4c**, the editor's use of the capture profile, follows.

## Phase 4c implementation notes

**The rebuild.**
- `render-graph capture-profile <generation> <profile-build> <destination>` compiles
  a published generation's capture profile, in `render_graph_reload.rebuild_capture_profile`.
  Like `ray-path-capture`, it uses the generation's saved `sources/`, never newer
  edits, so the profile renders what the viewport's generation renders.
- A graph whose `capture_visibility_queries` equals its interactive budget, or is
  absent, compiles nothing. The rebuild reports `"capture_profile": null`, because
  the runtime package already is the capture package.

**The editor.**
- `RenderGraphCaptureProfile` holds the profile of one generation: Building, Ready
  (with a path, or empty for the runtime package) or Failed. A newer generation
  supersedes a build, and a later request retries a failure.
- `RendererWorkspace` answers its requests with the `capture-profile` job.
  - Profiles live in `out/render-graph/<graph>/capture-profiles/<generation>.lurgcp`
    and are reused per generation. A new profile removes earlier ones.
  - A generation without saved sources, such as the prebuilt engine default, is
    Ready with the runtime package.
  - The workspace runs one job at a time, so a request during another job fails
    with that reason, and the next request retries it.
- The Reference window requests the profile while it is shown with **Render graph**
  or a comparison selected, and again when the viewport's generation changes.
  - It reads the generation identity from the runtime package, decoding it again
    only when the file changes.
  - **Capture** waits while the profile builds, so the frozen camera is
    the one current when the capture starts, not one from before a long compile.
  - `ViewportGraphCapture::Load` decodes the ready profile with
    `DecodeCaptureProfile` in place of the runtime package. The profile shares the
    package's plan, so the output resource and pass indices carry over. The
    capture file's package identity names the profile's bytes.

**Evidence.**
- Python: "test_capture_profile_rebuilds_a_generation_only_when_it_declares_a_larger_budget"
  covers both the compile-nothing case and the saved-sources rebuild.
- Editor: "A viewport graph capture decodes its generation's capture profile in
  place of the runtime package" completes a capture from a cooked profile fixture.
- Further editor cases cover the request state machine and the refusal of a
  missing profile or a runtime package named as one.

## Phase 5: library captures

The goal "capture any cooked project graph, not only the one the viewport draws"
was left at the viewport's own selection by phases 2 to 4. In practice the graphs
worth capturing offline are slow reference estimators, such as the
`salesin-jarosz-lines` template, applied as library configurations beside the
interactive graph. Making one of them the viewport's output to capture it is
impractical: it runs at a few frames per second.

**The source.** The window's **Graph** list offers **Viewport output** and every
ColorTexture output of every library configuration in the package's saved graphs
(`ListCaptureTargets`). A library output is a `RenderGraphCaptureTarget`: library
graph, configuration and output.

**The package.** `render-graph capture-library <generation> <output> <destination>
--library L --library-configuration C --library-output O`
(`ludus_tools.render_graph_library_capture`) rebuilds the published generation's
saved sources, like `capture-profile`, so the capture renders exactly what that
generation was built from. It copies them into its own build tree and adds a
generated root, `capture.lurender.json`, with a copy of the build manifest:

- Scene, Camera and a RenderSize colour Target feed the library's Scene, View and
  ColorTexture inputs, as in the built-in template roots. Other input types are
  rejected with a repair.
- The chosen output goes through Accumulate (at `MAX_ACCUMULATION_SAMPLES`) and
  ToneMap to the `output` Export. An output whose producer is already an Accumulate,
  ToneMap or Denoise goes straight to it.
- Every other required output feeds its own Export, so the graph validates.

It cooks the runtime package to `destination` and, when the build declares a larger
capture budget, the capture profile beside it. The viewport's generation, build
tree and runtime package are never written.

**The editor.** `RenderGraphLibraryCapture` holds one request (generation and
target): Building, Ready or Failed, like `RenderGraphCaptureProfile`.
`RendererWorkspace` answers with the `capture-library` job and keeps packages in
`out/render-graph/<graph>/library-captures/`, named by generation and target and
reused per generation. A finished build removes other generations' packages. The
window requests the package while it is shown with that output selected, waits for
it before capturing, and loads it with its own capture profile. The root's other
Exports, for required outputs, can come first in execution order, so the window
names the captured Export (`LIBRARY_CAPTURE_EXPORT`, `LibraryCapture/output`) and
resolves its resource through the package's names sidecar
(`ViewportGraphCapture::FindExportResource`).

**Limits.**
- Only libraries the root graph imports are saved with a generation. Another
  library fails with a request to insert it on the root canvas and build again.
- The first build of a generation compiles every program of the package in its own
  build tree, since it does not share the viewport build's cache.
- **Force raster** and the raster fallback do not apply to a library capture.

**Evidence.**
- Python `test_render_graph_library_capture.py`: generated roots compile for each
  `salesin-jarosz-lines` output, accumulated outputs skip Accumulate, unknown
  names and unsupported inputs explain the choices, and, with the shader tools, a
  package is cooked from a generation that later edits and the build tree do not
  change.
- Editor `render_graph_library_capture_tests.cpp`: target listing and the request
  state machine. "The Reference window offers each saved library output, and a
  library capture needs a built generation" covers the Graph list and the
  unbuilt-generation repair.
- Editor GPU test "A library capture names its captured Export rather than the
  package's first exported colour": a configure-time fixture writes the
  `salesin-jarosz-lines` capture root with `write_capture_sources`, and the capture
  resolves `LibraryCapture/output`, which differs from the required colour's Export,
  and completes.

**Resource names fix.** The cooker's names sidecar left out every Buffer resource,
while the runtime plan keeps per-pixel Buffers such as a template's hit record. The
editor then rejected the sidecar for listing a different number of resources, so
every graph with a per-pixel Buffer showed numeric resource names and no Export
could be found by name. `lowered_resources` now gives `lower_plan` and
`encode_resource_names` one list; only structured buffers, which have no record,
are left out.

## Editor frame interval during captures

[#3214](https://github.com/The-Ludus-Project/Ludus/issues/3214) measured whether a
capture band holds up the Editor. The Editor's graph and RT1 captures submit on the
World viewport's device. On Metal, Direct3D 12 and Vulkan that device submits to
the same queue as Qt Quick (`QtViewportDevice`, `apps/editor/src/qt_viewport_device_*`),
so Qt's next frame waits for the band in flight. Direct3D 12 has the shared queue but
[no such capture yet](#backend-coverage). Matt Pettineo found that a long
dispatch was not preempted for a compositor on the Nvidia GPU he measured, even on a
separate queue (*Breaking Down Barriers*, parts 4 and 6; see the
[RHI reference review](rhi-gdi-gems-review.md#synchronization-attachments-and-schedules)).
So the bound that matters is the length of each submission, not its queue.

### Budget

Stated on the issue before measuring. While a capture runs and the author drags a
splitter or types in a field, with one input event every 16 ms:

1. **Widget frames.** No interval between repaints of the dragged or edited widget
   exceeds 100 ms.
2. **Viewport frames.** No interval between Qt Quick frames of the World viewport
   exceeds 100 ms while the drag resizes it.
3. **Stop.** From **Stop** to the next repaint of a field typed into afterwards, and
   to the next viewport frame, at most 100 ms each.

The maximum decides; median and p95 are reported beside it. The control is the same
interaction without a capture.

### Harness

The hidden editor test "Measure the Editor's frame interval while a capture shares
the viewport's GPU" (`[.capture-ui-frame-interval]`,
`apps/editor/tests/capture_ui_frame_interval_tests.cpp`) builds the Editor's
arrangement on screen:

- A `PreviewViewport` presents a lit World on its Qt-shared device, beside a panel
  with a field, divided by a `QSplitter`.
- Mouse events on the splitter handle move it 12 pixels per event; key clicks type
  into the field. Paint events of the panel and the field are the widget frames, and
  `QQuickWindow::frameSwapped` gives the viewport frames. Both drags start from the
  same splitter position ([why](#a-harness-artifact)).
- A **graph** capture is serviced as the Reference window services one: a
  zero-interval GUI timer that yields to an open viewport submission, with the
  viewport's preparation paused (`RenderPreview::BeginGpuCapture`). Stop releases
  it.
- An **RT1** capture runs through the Reference window itself: its controls, its
  service loop and its **Stop** button. The same goes for the window's Render graph
  source and its comparisons, which use the compute ray-tracing template.

The viewport shows the live-edit sample World with its 12 point lamps, which RT1
captures. The polygonal-light template samples emissive triangles, so the graph
capture freezes its own scene instead: a 120 × 80 m wall facing the camera and a row
of small emissive triangles 1.5 m in front of it. Each run measures the control,
then the interaction during a capture, waits for the capture to finish, then starts
it again and presses Stop after two seconds of rendering. It prints a JSON record
and writes it to `LUDUS_CAPTURE_UI_RECORD` when set. The graph record lists each
sample's band count and the longest band of the sample before it, and a SHA-256
digest of the captured means and counts, so runs with different bands can be
compared bit for bit.

Run it with the native platform plugin, not `offscreen`, and keep the display awake:

```bash
cmake --build out/build/macos-clang-development --target ludus_editor_tests
# The polygonal-light capture profile, cooked by the renderer's ray tests:
cmake --build out/build/macos-clang-development --target ludus_render_graph_ray_tests
export LUDUS_CAPTURE_UI_GRAPH_PROFILE="$(find out/build/macos-clang-development -name 'rg2_polygonal_light_sampling_capture*.lurgcp' | head -1)"
LUDUS_CAPTURE_UI_SCENARIO=graph caffeinate -u -d out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.capture-ui-frame-interval]'
LUDUS_CAPTURE_UI_SCENARIO=rt1-gpu-compute caffeinate -u -d out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.capture-ui-frame-interval]'
```

`LUDUS_CAPTURE_UI_SCENARIO` is `graph`, `rt1-gpu-compute`, `rt1-native-queries`,
`rt1-cpu-oracle`, `window-graph`, `comparison-graph` or `comparison-raster`. The last
three run the Reference window's [other refreshes](#graph-and-comparison-refresh). Further variables set the lamp count (`_LAMPS`), the graph extent
(`_GRAPH_WIDTH`, `_GRAPH_HEIGHT`), the RT1 long side and depth
(`_REFERENCE_LONG_SIDE`, `_REFERENCE_DEPTH`), samples (`_SAMPLES`) and the window
length (`_WINDOW_MILLISECONDS`), each prefixed `LUDUS_CAPTURE_UI`. Without a capture
profile the graph uses the interactive package and eight lamps.

The record is written only after the capture completes, within 30 minutes by default.
On a slower GPU raise `LUDUS_CAPTURE_UI_COMPLETION_MINUTES` (at most 1440), or the run
fails and its measurements are lost. The graph record's `longestBandMilliseconds` is
the longest band of every measured sample; compare it with the two-second TDR default.

### Backend coverage

| Scenario | Metal | Vulkan | Direct3D 12 |
| --- | --- | --- | --- |
| `graph` | [Measured](#measurements-metal) | Not measured | Not available: the `dxil` profile refuses the template |
| `rt1-gpu-compute` | [Measured](#measurements-metal) | Not measured | Not available: the Windows Editor has no reference compute kernels |
| `rt1-native-queries` | [Measured](#measurements-metal) | Needs an adapter with inline ray queries; otherwise the case skips | Not available: no ray query backend |
| `window-graph`, `comparison-graph`, `comparison-raster` | [Measured](#graph-and-comparison-refresh) | Not measured | Not available: as for `graph` and `rt1-gpu-compute` |

**Vulkan.** Run the harness on a Linux machine with a physical adapter, in a Wayland or
X11 session with the display on and the Editor window visible. The project's only such
machine is the maintainer's Intel UHD Graphics 620 laptop, which has no inline ray
queries. Its first two scenarios are
[#3831](https://github.com/The-Ludus-Project/Ludus/issues/3831). Prepare the
[Linux Editor build](../development/editor-workspace.md), then:

```bash
cmake --build out/build/linux-clang-development --target ludus_editor_tests ludus_render_graph_ray_tests
export LUDUS_CAPTURE_UI_GRAPH_PROFILE="$(find out/build/linux-clang-development -name 'rg2_polygonal_light_sampling_capture*.lurgcp' | head -1)"
export LUDUS_CAPTURE_UI_COMPLETION_MINUTES=480
for scenario in graph rt1-gpu-compute; do
  LUDUS_CAPTURE_UI_SCENARIO=$scenario LUDUS_CAPTURE_UI_RECORD="$PWD/out/capture-ui-$scenario.json" \
    out/build/linux-clang-development/apps/editor/ludus_editor_tests '[.capture-ui-frame-interval]'
done
```

Check that the record's `host` names the physical adapter and not `llvmpipe`. Save open
work first: a long dispatch has already caused a
[context reset on this GPU](https://github.com/The-Ludus-Project/Ludus/issues/3194#issuecomment-7790046250).

**Direct3D 12.** No capture can share Qt Quick's queue on Windows yet, whatever the
adapter, so there is nothing to measure and the harness is not built there. The
template's `ComputeBvh` passes have no ordered native record, which the `dxil` profile
requires. [#3242](https://github.com/The-Ludus-Project/Ludus/issues/3242) adds compute
traversal and the GPU RT1 reference, and
[#3243](https://github.com/The-Ludus-Project/Ludus/issues/3243) adds inline ray queries.
Measuring the interval then also needs the harness in the Windows Editor tests and a
physical adapter. Take the driver version from the
[Windows inventory](windows-direct3d12.md#physical-runtime-evidence), because the
harness's `driver` fields are empty on Direct3D 12.

### Measurements: Metal

**Machine.** Apple M5, macOS 26.6 (25G72), whose Metal driver ships with the OS.
Qt 6.12.0 with its Metal backend and the `basic` render loop, so Qt Quick renders
on the GUI thread. `macos-clang-development` preset (RelWithDebInfo), with the
display kept awake. Other agents shared the machine; the load average ranged from 4 to 30.

**Settings.**
- **Graph:** the polygonal-light template's capture profile at 1920 × 1080 with 32
  emissive triangles, 16 samples per pixel, all four estimator passes. One sample
  takes about 26 s, so the capture needs bands.
- **RT1:** the sample World at 2048 × 1314, 256 samples per pixel, depth 8, with GPU
  compute and with native ray queries. The CPU oracle does not trace on the shared
  GPU and was not run.

Each interval is milliseconds as median / p95 / maximum, over a 4 s drag or 4 s of
typing. Over budget means a maximum above 100 ms.

| Run | Drag: widget | Drag: viewport | Typing: field | Stop: field | Stop: viewport | Total |
| --- | --- | --- | --- | --- | --- | --- |
| No capture (control) | 16.2 / 18.1 / 27.8 | 15.9 / 17.3 / 34.3 | 16.0 / 17.0 / 31.2 | — | — | — |
| Graph, estimated bands (18 per sample) | 1289 / 1669 / **1669** | 1299 / 1673 / **1673** | 16.0 / 16.1 / 32.4 | 37.8 | **1407** | 380.6 s |
| Graph, measured bands (1024 per sample) | 16.1 / 20.4 / **112.3** | 16.6 / 22.4 / **110.6** | 16.0 / 16.1 / 32.5 | 14.4 | 59.7 | 414.1 s |
| RT1, GPU compute | 18.5 / 83.6 / **157.7** | 20.3 / 89.6 / **165.8** | 16.6 / 79.3 / **114.4** | 22.3 | 43.2 | 13.7 s |
| RT1, native ray queries | 15.2 / 62.0 / **170.1** | 15.5 / 65.3 / **170.4** | 16.5 / 70.1 / 72.7 | **110.1** | **168.4** | 919.7 s |

**Graph with estimated bands.** `ComputeRenderGraphCaptureTileCount` chose 18 bands
per sample, but each took 1.3 to 1.4 s: the estimate was about six times too low for
this scene. A drag delivered six input events in four seconds. Typing stayed smooth,
because a field repaint needs no viewport frame. Each band was also within 0.7 s of the
two-second Windows TDR default, so the quarter-second target did not protect the
watchdog either.

**RT1.** GPU queue time does not explain these misses. Typing was also over budget
with GPU compute. Timing the Reference window's service loop showed that its display
refresh every 250 ms copies the 2.7-megapixel image from the capture and tone maps
it on the GUI thread. That takes 43 to 86 ms, followed by about 10 ms of status and
control updates. At the time of this measurement each GPU-compute sample took one
dispatch of about 54 ms. RT1 now [splits large samples into row bands](renderer-systems.md#gpu-compute-reference).
The refresh itself is now [spread over service ticks](#rt1-display-refresh).

### Trial: bands sized from measured time

The trial changed how automatic bands are chosen. The first sample renders one band
per row, up to `MAX_RENDER_GRAPH_RAY_TILES`, now 1024. The capture times each band
from recording to observed completion. At every sample boundary it scaled the band
count so the longest band would take `RenderGraphCaptureSettings::TileNanoseconds`;
[column tiles](#column-tiles-for-costly-rows) have since replaced that. A viewport graph
capture targets `VIEWPORT_GRAPH_CAPTURE_TILE_NANOSECONDS`, 33 ms, a third of the
budget. Other captures keep the quarter second, now measured rather than estimated.
Fixed band counts tried before the trial showed the trend:

| Bands per sample (3 samples) | Drag: widget max | Drag: viewport max | Stop: viewport | Total |
| --- | --- | --- | --- | --- |
| 18 (estimated) | 1848 | 1850 | 69 | 78.0 s |
| 128 | 337.5 | 337.6 | 260 | 80.0 s |
| 540 | 92.2 | 74.3 | 68 | 79.8 s |
| measured (1024) | 111.4 | 111.4 | 64 | 84.7 s |

- **Images.** Every three-sample run, at 18, 128, 540 and measured bands, produced the
  same digest of means and counts (`4a6bb51f2d8c6e5f…`). Bands change only
  submission boundaries.
- **Overhead.** Measured bands took 8.8% longer over 16 samples, and 8.6% over
  three: about 2 ms per added band. The GPU waits between bands while the GUI thread
  observes one band's completion and records the next.
- **TDR margin.** The longest band was 72 ms in the first sample and 56 to 61 ms
  afterwards. That is 30 times below the two-second TDR default, where the estimated
  bands were 1.4 s.
- **Remaining miss.** Every sample's longest band took about 57 ms, twice the mean of
  25 ms, so some rows of this scene cost twice the others. One band per row was the
  finest layout, and the maximum stayed near 110 ms: 10% over budget on this stress
  scene. Median and p95 match the control. #3829 found that costly rows were only
  one of three causes; see [the next section](#column-tiles-for-costly-rows).

### Decision

**Adopt measured bands for every automatic capture.** They are the default for
`TileCount` zero. The Editor's graph capture targets 33 ms bands because it shares
Qt Quick's queue. The estimate stays only where a graph cannot be split. A pre-28
package or a pass that bands cannot split renders whole samples when the estimate
needs one band, and fails as before when it needs more.

The misses that remain have their own causes:
- **Rows costlier than the target.** A band could not be smaller than a row, and on this
  scene a row takes up to 57 ms. [#3829](https://github.com/The-Ludus-Project/Ludus/issues/3829)
  splits them; see [Column tiles for costly rows](#column-tiles-for-costly-rows).
- **RT1 display refresh.** RT1 copied and tone mapped its whole image on the GUI
  thread. The next section describes the fix.
- **Vulkan and Direct3D 12.** Neither is measured. [Backend coverage](#backend-coverage)
  states what each needs, the
  [GPU coverage ledger](../development/gpu-coverage-ledger.md) records the gaps, and
  [#3831](https://github.com/The-Ludus-Project/Ludus/issues/3831) owns the runs.

### RT1 display refresh

The Reference window shows an RT1 capture while it traces. Every 250 ms it copies the
capture's means, tone maps them and scales the result to the preview. No step may hold
the GUI thread for a whole image:

- **Copy and tone map.** `ReferenceDisplayPass`
  (`apps/editor/src/internal/reference_display_pass.h`) converts four rows at a time.
  While the capture traces, conversion gets half of each 8 ms service tick and tracing
  gets the rest. The previous image stays on screen until every row is converted.
- **Scale to the preview.** `CapturedImageView` scales the finished image on a worker
  thread. Qt's smooth scaling blocks its caller until pool threads finish, and on a busy
  machine that wait reached 110 ms for 0.2 ms of GUI-thread work.
- **Final image.** Once the last sample is in, the window converts the image again from
  the first row, with the whole tick for conversion. It reports the capture as finished
  only after that. The final image therefore equals `CopyDisplayImage` exactly, and
  **Stop** can no longer discard a finished capture. A progressive image can mix sample
  counts, because samples may arrive between two groups of rows.

**Save…** still encodes the full-resolution HDR and PNG from the capture itself. The
rows and the saved PNG share one conversion, `EncodeDisplayRows`, so the refresh does
not change saved images.

The first measurement's slow Stop with native queries probably had the same cause: the
old refresh could run while the window handled the click. The comparison below did not
reproduce it with either refresh. The window's own work on Stop takes about 5 ms, and
native ray queries submit one small tile at a time, so they leave little GPU work to
wait for.

**Results.** Machine load changes these maxima, so one build held both refreshes and
alternated them, five runs each, on the same Apple M5 (Metal, macOS 26.6). GPU compute
captured 256 samples per pixel and native queries 6, at a 2048-pixel long side and depth 8.
Each cell gives the lowest and highest of the five run maxima, in milliseconds.

| Run | Typing: field | Stop: field | Stop: viewport | Drag: widget | Drag: viewport |
| --- | --- | --- | --- | --- | --- |
| GPU compute, whole image | **109–184** | 9–36 | 14–78 | **112–258** | **105–248** |
| GPU compute, sliced | 26–37 | 12–25 | 12–42 | 62–**161** | 54–**221** |
| Native ray queries, whole image | 91–**219** ¹ | 6–35 | 16–33 | **109–211** | 92–**220** |
| Native ray queries, sliced | 29–47 | 8–35 | 22–67 | 55–**149** | 52–**159** |

¹ Without one 2.4 s outlier. Some control windows, which have no capture, had gaps of
0.5 to 37 s too, so something outside the capture interrupted the display.

- **Typing and Stop** are within the 100 ms budget in all ten sliced runs, taken at a load
  average of 9 to 24. A sliced native-query run at the original 256 samples took 56 ms for
  typing, 30 ms for the field after Stop and 15 ms for the viewport after Stop. The first
  measurement took 73, 110 and 168 ms.
- **On an overloaded machine the budget does not hold.** Ten more sliced runs at a load
  average of 30 to 80 took two to three times as long to capture. Typing stayed below
  100 ms in eight of them, with maxima of 122 and 465 ms in the other two. The field
  answered Stop within 100 ms in nine, and the viewport in six.
- **Drag** improved but still exceeds 100 ms in four of the ten sliced runs: two of five
  for each traversal. Its viewport p95 fell from 53–187 ms to 30–43 ms. For GPU
  compute, RT1's row bands have a [250 ms target](renderer-systems.md#gpu-compute-reference)
  per dispatch, and every drag maximum was below it.
- **Capture time** did not change measurably. Five alternating pairs of five-sample
  native captures averaged 29.4 s with the old refresh and 29.3 s with the sliced one.
  One sliced run is missing: the harness had dragged the panel to zero width, so its field
  could not repaint. Each drag now restores the splitter; the table predates that fix.
- **The harness now uses the Editor's own style.** It had drawn the Reference window with
  the platform style. On macOS 26 that style renders each control through SwiftUI, and
  sampling the GUI thread showed those repaints taking most of the time after Stop. The
  [first table](#measurements-metal) used the platform style, so compare the rows above
  with each other rather than with it.

The window's Render graph source and comparisons had the same problem. The next section
covers them.

### Graph and comparison refresh

The Reference window has two more progressive refreshes. The **Render graph source** tone
maps the graph's means. A **comparison** copies RT1's means, compares them with a graph
capture or one raster frame, and draws the difference image. Both used to do this for the
whole image in one step on the GUI thread.

They now run in the same slices as RT1. A refresh converts the captured image, then the
compared graph image, then compares the two, all within one share of each service tick:

- **Graph image.** `ReferenceDisplayPass` also converts graph captures. Its rows and the
  saved PNG share `ViewportGraphCapture::EncodeDisplayRows`.
- **Comparison.** `ReferenceComparisonPass`
  (`apps/editor/src/internal/reference_comparison_pass.h`) copies and compares four rows
  at a time. The sums run in pixel order, as in a whole-image comparison, so the metrics
  are equal to the last bit however the rows are grouped.
- **Showing the result.** The images and metrics of one refresh replace the previous ones
  together. While a capture runs they can mix sample counts, as RT1's progressive image can.
- **Final result.** After the last sample the window repeats the whole refresh from the
  first row. The final images and metrics therefore equal the whole-image conversion.
  **Stop** and **Save…** stay disabled until then, so a file never holds final pixels
  beside an older comparison.

**Results.** One build held the old and new refreshes and alternated them, three runs each,
on the same Apple M5 (Metal, macOS 26.6) with GPU compute. Images were 2048 × 1460. The
graph scenarios took 4 samples per pixel and the raster comparison 256. The load average
was 6 to 33. Each cell gives the lowest and highest of the three run maxima, in
milliseconds. The first column is GUI-thread CPU time in one tick's refresh, which machine
load hardly changes; the others are wall time.

| Run | Refresh in one tick | Typing: field | Stop: field | Stop: viewport | Drag: widget | Drag: viewport |
| --- | --- | --- | --- | --- | --- | --- |
| Graph source, whole image | 106–123 | **115–137** | 16–80 | 45–**143** | **129–139** | **130–137** |
| Graph source, sliced | 8 | 28–39 | 14–86 | 35–**131** | 32–57 | 35–92 |
| Raster comparison, whole image | 225–383 | **260–294** | 24–**442** | 51–**691** | **246–263** | **249–255** |
| Raster comparison, sliced | 8–9 | 35–43 | 27–**307** | 50–**365** | 36–59 | 41–54 |
| Graph comparison, whole image | 393–434 | **397–921** | 38–39 | 55–60 | **330–2903** | **332–3040** |
| Graph comparison, sliced | 8–9 | 40–68 | 28–42 | 46–59 | 35–44 | 44–46 |

- **Typing and drag** are within the 100 ms budget in all nine sliced runs, and over it in
  all nine whole-image runs.
- **Stop** did not improve reliably. One sliced run of the graph source and one of the
  raster comparison exceeded the budget, as whole-image runs did. In the slowest sliced
  run, 155 of the 307 ms passed inside the window's own Stop handler, which releases the
  capture. No refresh runs there.
- **Capture time** did not grow: 46–59 s against 53–56 s for the graph source, 32–42 s
  against 46–49 s for the raster comparison and 69–77 s against 97–131 s for the graph
  comparison.
- **Single long ticks remain.** Starting a comparison takes one tick of 106 to 203 ms of
  CPU time, and starting a graph capture one of 61 to 85 ms. Completing the raster frame
  takes 53 to 68 ms, and a graph read-back 16 to 46 ms. They happen with both refreshes
  and are not part of either.

### Column tiles for costly rows

[#3829](https://github.com/The-Ludus-Project/Ludus/issues/3829) set out to bring the
graph scenario's drag maximum under 100 ms. Three separate causes set that maximum:
rows costlier than the target, the first use of a compute pipeline, and the harness
itself.

**Layout.** `RenderGraph::SetRayTileGrid` lays a grid of cells over every ray pass's
image. A cell is at least 64 pixels of whole workgroups: 64 × 1, or 8 × 8 for an
8 × 8 kernel. A band is a run of cells in row-major order, either whole rows or part
of one row, and every pass of a frame dispatches the same rectangle of its image.
`SetRayTileCells` may change the size of each band, because the bands still cover
every pixel once.

**Sizing.** `CaptureTilePlan` (`render_graph_capture_tiles.h`) keeps the latest time
per cell and sizes each band toward `TileNanoseconds`. The capture only learns that a
band has completed when the Editor next calls `Service`, so it keeps two bounds: when
the band was last seen running, and when it was first seen complete.

- A row whose lower bound exceeds the target is split into equal parts. Rows whose
  upper bounds fit the target together are merged. Between the two, a row is one band.
- Before a cell is measured, its prediction is the upper bound of the last band's time
  per cell or of the cell above, whichever is longer. Unmeasured bands start at 8 cells,
  at most double and stop at 32 cells.
- Unless the row's upper bound fits the target, its parts at most double from one sample
  to the next. A part that finishes before the first look has a lower bound of zero, so
  without this limit a costly row would merge back into one band in every other sample.
- No band has fewer than 8 cells (512 pixels). The time includes waits behind other GPU
  work, so without a floor a busy queue would shrink the bands without end.

An earlier version of this change judged both decisions by the upper bound. Bands of 10
and of 30 cells were then both seen complete after about 23 ms, so a row that had once
been split behind other work looked too costly to merge again. A 16-sample capture on a
loaded machine used 1,708 to 2,286 bands per sample instead of about 1,024 and took
680 s, against 412 s with one band per row.

The floor comes from a sweep of the band size on the scene below. The median observed
band time was 12 ms for every size from 64 to 960 pixels, then 23 ms at about 1,800
pixels, 34 ms at 3,840 and 60 ms at 7,680. Smaller bands add submissions without
shortening the observed time.

**Why not queue a second band.** The issue's alternative keeps the next band queued so
the GPU never waits for the GUI thread. A Qt frame would then wait behind two bands
instead of one, which lengthens the interval this change is meant to shorten.

#### First use of a pipeline

The first command buffer that used the graph's path-tracing kernel waited in the Metal
driver before its GPU work started, between `kernelStartTime` and `kernelEndTime`. The
wait was 50 to 196 ms, even for a band of 512 pixels, and later dispatches of the same
pipeline took about 5 ms. The commands behind it on the queue wait too, including Qt
Quick's frame, so smaller bands cannot remove it.

`MetalComputePreparation` now uses each compute pipeline once on a queue of its own
when the pipeline is created, on the preparation worker. The dispatch has zero
threadgroups, taken from an indirect buffer because Metal's API validation rejects a
zero count passed directly. A zeroed placeholder fills every buffer binding. Encoding the
pipeline without a dispatch was not enough. Pipelines that also bind textures,
samplers, threadgroup memory or acceleration structures skip this step.

Each variant below ran twice, alternating, on the scene of the table below:

| At pipeline creation | First band of the capture |
| --- | --- |
| Nothing | 378 and 189 ms |
| Pipeline encoded, no dispatch | 185 and 109 ms |
| Indirect dispatch of zero threadgroups (adopted) | 62 and 73 ms |

#### A harness artifact

Some gaps of 112 to 122 ms had nothing to do with the GPU. The capture's drag started
where the control's drag had left the splitter. From there the handle could reach the
panel's minimum width and stay there for six events, so nothing needed a repaint.
The harness now restores the splitter before the capture, and the record's
`maximumOffsetMilliseconds` tells where in the window the longest gap started. The
112.3 ms of the #3214 table is the same length as this artifact, so that run may have
overstated the miss.

#### Measurements

The scene is that of the #3214 trial: 1920 × 1080, 32 emissive triangles, Apple M5,
Metal, macOS 26.6, AC power, 2026-12-23 and 24. "Old" is one band per row without the
first use at pipeline creation. Other work ran on the machine throughout, so each table
names its load.

**One sample, moderate load, final build.** The final build (`3e78c6f10`) alternated
with the old behaviour in three pairs. The CPU was 36 to 54% idle and the load average 7
to 17 when the runs started, and the screen was locked throughout:

| Behaviour | Drag: widget | Drag: viewport | Total |
| --- | --- | --- | --- |
| Old | 86, **101, 168** ms | **129, 139, 224** ms | 27.6–28.6 s |
| Final | 36, 72, 73 ms | 40, 76, 85 ms | 27.2–28.3 s |

**One sample, moderate load, each cause.** An earlier build held every variant and
alternated them. The load average was 9 to 19 and the CPU 30 to 50% idle when the runs
started. Each cell gives the lowest and highest run maximum in milliseconds:

| Bands | Pipeline used at creation | Runs | Drag: widget | Drag: viewport | Total |
| --- | --- | --- | --- | --- | --- |
| One per row (#3214) | No | 3 | 72–**164** | **119–236** | 29.7–30.4 s |
| One per row | Yes | 2 | 55–64 | 69–88 | 29.5–30.3 s |
| Column tiles | No | 2 | **203** | **238–250** | 31.5–39.0 s |
| Column tiles (adopted) | Yes | 3 | 38–60 | 57–91 | 30.5–31.9 s |

This build (`d70bc5cc6`) preceded the two bounds above, which only change later samples:
over 736,639 bands of simulated first samples with random band times, both versions
chose the same size every time. The last run of the second and third rows started at a
load average of 24 and 42, so the table leaves both out; they reached 188 and 355 ms.

**One sample, saturated machine.** The final build alternated with the old behaviour.
The CPU was 0% idle and the load average 31 to 71 when the runs started:

| Behaviour | Runs | Drag: widget | Drag: viewport | Total |
| --- | --- | --- | --- | --- |
| Old | 3 | **372–602** | **310–497** | 30.7–34.1 s |
| Final | 3 | 93–**151** | **129–242** | 31.7–62.6 s |

**Sixteen samples, saturated machine.** The final build and the old behaviour alternated
in three pairs at 0% idle CPU. The saturated one-sample runs above and pair 1 used
`743880366`, pairs 2 and 3 `3e78c6f10`, a later merge of `develop` with the same capture
code:

| Pair | Load at start: final, old | Final | Old | Drag, final: widget, viewport | Drag, old |
| --- | --- | --- | --- | --- | --- |
| 1 | 67, 94 | 490.5 s | 1483.0 s | 628, 620 ms | 2472, 3195 ms |
| 2 | 69, 80 | 416.7 s | 402.1 s | 123, 160 ms | 234, 262 ms |
| 3 | 66, 66 | 408.4 s | 411.2 s | **63, 84 ms** | 327, 319 ms |

- **Drag.** At moderate load the adopted behaviour stayed under 100 ms in all six runs.
  Most of the gain comes from using the pipeline at creation: the ranges of column tiles
  and of rows overlap once both have it.
- **A saturated machine can still miss the budget.** Five of the six saturated final
  runs exceeded 100 ms in the viewport, though each was below the old run of its pair.
  The control, which has no capture, reached 109 ms in one of the one-sample runs and
  321 ms in pair 1.
- **Images.** Every one-sample run with 32 triangles gave the same digest of means and
  counts (`618d7955…`), whatever the bands and the load, and every 16-sample run gave
  `45afb0ef…`.
- **Screen lock.** Besides the first table, the screen was locked in the first run of
  three variants of the second, all but column tiles without the first use, in the first
  pair of the third and in pair 2 of the fourth.
- **128 triangles.** This scene was only measured on a saturated machine with the
  earlier build, where both layouts exceeded 100 ms in both runs. One run with column
  tiles had frame gaps and bands of 1.0 s, whose cause was not established. It has no
  usable comparison.
- **TDR margin.** The longest band of the final 16-sample runs took 155, 335 and 621 ms,
  including the wait behind other GPU work, against the 2 s default of Windows' GPU
  watchdog. The earlier build's saturated 128-triangle run reached 1.0 s, so a busy
  queue can use up half of the margin.
- **Capture time.** Pairs 2 and 3 average 412.6 s for the final build and 406.7 s for
  the old behaviour, 1.5% less, against 414 s for the measured bands of #3214. The first
  sample used 1,147 to 2,089 bands, and later ones settled at 1,080 to 1,096. Pair 1 ran
  while the load rose from 67 to 147 and says little about either layout.

## Open questions

- **Why 16?** No reason is recorded; see [what the budget bounds](#what-the-budget-bounds).
  The capture profile above leaves 16 as the interactive maximum. A future change
  could derive both maxima from a frame-time target instead.
- **Seed control.** Should a capture accept an explicit seed, as RT1 does, beyond
  the camera and scene revision that already determine graph sampling?
- **Several outputs.** Should one capture save every output of a configuration,
  such as polygonal-light-sampling's four estimators, sharing the same frozen
  inputs?
- **Memory.** Readback buffers at the 2,048-pixel long side cost about 64 MiB each.
  Should captures share the reference capture's 1 GiB CPU budget, or have their own?
