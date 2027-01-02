# Pool attachments and merge passes

Reduce attachment memory and render pass boundaries, and check what the compiler decided.
See [Save, validate and build render graphs](render-graph-authoring.md) for other render graph tasks.

## Pool transient attachments (RG4)

RG4 is delivered as individually measured optimizations, each with a serial
control that issues legal commands. RG4a is the first: exact-descriptor pooling
of transient attachments, with proof of RHI completion before reuse. Physical heap
aliasing, pass merging, parallel recording and async queues are later, separate
slices; none of them is part of RG4a. The contract is in the
[architecture](../architecture/render-graph-authoring.md#pipeline-readiness-and-execution).

### Choose the allocation mode

`RenderGraphActivation::Initialize` takes a `RenderGraphAllocation`:

- `ExactPool` (the default) gives every staged generation one shared
  `RenderGraphAttachmentPool`.
- `SerialControl` is the diagnostic control. Each generation creates all of its
  attachments and destroys them on Reset, exactly as before RG4.

Both modes encode the same commands. `GetPoolReport` copies the pool counters, and
`TrimPool` destroys idle allocations between frames, for example under memory
pressure. A directly owned `RenderGraph` takes an optional pool in `Initialize`.
Pass null for the control; otherwise pass a pool initialized on the same device
that outlives the graph and is Reset before the device is destroyed.
`GetAllocationReport` reports a graph's export and transient allocations and how
many it created or reused.

### What is pooled

A transient backing is an allocation behind logical resources that are neither
exported nor the presentation surface. On Reset the graph returns it to the pool.
A later acquisition reuses an idle allocation only when both of these hold:

- Its complete RHI texture description (format, extent, sample count, mips,
  layers, dimension, attachment usage and private depth/stencil) is equal.
- `RasterTextureState::Dependency`, the ordered submission of its last frame use,
  has completed. A completed later submission also covers earlier ones.

If every exact match is still in flight, the acquisition creates an allocation and
counts as `DeferredAcquisitions`. An entry whose proof fails (failed submission or
lost device) is destroyed instead of reused. Exports are never pooled, because
their consumers may keep views or bindings beyond the graph. Surfaces allocate
nothing. A pool keeps at most its `idleCapacity` idle entries (default and maximum
`RENDER_GRAPH_POOL_CAPACITY`, 32) and evicts the least recently released one. Idle
entries keep their RHI texture records and bytes, which count against
`StorageLimits::ResourcesPerKind` (default 128) and `ResourceBytes`. Choose a
smaller capacity, or trim, when those budgets are tight.

A depth-only backing keeps its compatibility RGBA8 image, at 4 logical bytes per
pixel. The RHI private-depth contract cannot express a depth-only attachment:

- Attachment textures always pair a color image with private depth.
- `RasterPassDescription` has no depth-only form.
- Every raster pipeline targets one to four color formats.

Removing the image needs RHI support for depth-only attachments and color-less
pipelines on every backend, which is outside this slice.

### Which graphs benefit

In a cooked [bilinear upscale](render-graph-output.md#run-a-bilinear-upscale), the smaller scene color
and its private depth share a backing. The upscale pass samples the color and
writes a separate destination. When neither aspect of the scene backing is
exported, activation can pool it. The destination follows its own Export or
Present contract.

The original RG2 fixtures in the pooling suite lease nothing from the pool.
For the RG4a measurements below, `tests/sdk_consumer/render_graph_scratch.h`
rewrites one such offscreen `.lurgrt`:

- every pass approves repeated coverage;
- unexported scratch color + depth backings follow, each drawn by one more pass;
- all resources take a chosen extent, so a resize is a reload of a generation with
  another extent, as a re-cooked graph would be.

### Qualify an authored bilinear intermediate on Metal

The saved document in `tests/sdk_consumer/rg2/authored_bilinear` shares the
offscreen fixture's raster subgraph, manifest and shader sources. The raster
pass writes color and private depth to one half-resolution backing. The
bilinear pass samples its color and writes a full-resolution export. The SDK
consumer embeds the runtime package emitted by the installed graph compiler.
The editor test saves the same document through the Renderer workspace.

With the native Mac development SDK installed and the standalone
`tests/sdk_consumer/renderer` CMake project configured in `out/renderer-sdk`
against that SDK, run from the repository root:

```sh
cmake --build out/renderer-sdk --target ludus_sdk_authored_pooling
cmake --install out/renderer-sdk --component AuthoredPooling --prefix "$PWD/out/packaged-consumer"
out/packaged-consumer/bin/ludus_sdk_authored_pooling
QT_QPA_PLATFORM=cocoa out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.authored-pooling-viewport]'
```

The standalone executable runs the serial control first and keeps its complete
RGBA8 exports. The pooled run must match every byte for the same camera,
geometry, material and extent. Each mode captures six same-descriptor stages,
six resizes alternating 95 × 127 and 127 × 95, and six replacements immediately
after submitting another frame. Alternating the triangle color distinguishes
a retained export from its replacement. The comparison covers 217,170 pixels
(868,680 bytes) per mode.

The consumer checks the actual attachment and export handles, both aspects of
the scene backing, the intermediate's sampled state and the completion of its
last use. It creates a private depth view of each exported backing and checks
that no later acquisition reuses that backing. During replacement it holds a
native read lease over staging, drains it before activation can publish, and
keeps the old export's completed readback ticket across publication. It compares
that ticket's full image with the original after rendering the replacement.
The renderer's `[render-graph][bilinear][pool]` test controls completion of the
submission containing both the producer and sampler. It checks the deferred
allocation and subsequent reuse of the original intermediate.

On November 18, 2026, the native Cocoa World viewport presented the saved
project's `Main/upscale` output on an Apple M5 (8 GPU cores, macOS 26.6,
build 25G72). Orbit changed the presented frame. Resizing changed both the
graph target extent and the captured framebuffer. The editor used shared Metal
textures throughout. The manifest carries both Metal and WGSL vertex layouts
to match the Mac editor's compiled CPU interface. The run executed on Metal.

A standalone consumer built against the Development SDK installed from
`fd7a6d3eb` ran twice from outside the project directory. Both runs matched
every export byte and gave these allocation results:

| Mode | Created, reload / resize / in-flight | Reused, same phases | Deferred | Pending at replacement, of 6 | Idle backings |
| --- | --- | --- | ---: | ---: | ---: |
| SerialControl | 12 / 12 / 12 | 0 / 0 / 0 | 0 | 6 | 0 |
| ExactPool | 8 / 7 / 6 | 4 / 5 / 6 | 0 | 6 | 2 |

| Mode | Logical high-water bytes across runs | Sampled peak logical / Metal API bytes | Steady logical / API bytes | Idle logical / API bytes released by trim |
| --- | ---: | ---: | ---: | ---: |
| SerialControl | 243,216–243,660 | 242,748 / 393,772 | 121,652 / 197,164 | 0 / 0 |
| ExactPool | 267,792 | 267,324 / 442,924 | 170,804 / 295,468 | 49,152 / 98,304 |

The logical high-water mark includes overlap throughout the RHI storage epoch.
The paired logical and API samples cover RHI buffers and textures. Steady is
the final drawable generation before trim. The pool retained one 64 × 48 and
one 48 × 64 backing. Metal reports allocation sizes including padding. Physical
residency and allocator-block bytes were unavailable.

| Mode | Mean CPU Stage (µs), run 1 / 2 | Mean CPU submit (µs), run 1 / 2 | Mean GPU frame (µs), run 1 / 2 |
| --- | ---: | ---: | ---: |
| SerialControl | 998 / 864 | 183 / 120 | 452 / 807 |
| ExactPool | 567 / 644 | 89 / 99 | 164 / 167 |

CPU Stage covers the 12 stages. CPU submit and GPU frame time cover the 18
captured frames. Each process ran the serial control first. Timings describe
these runs only. The acceptance checks use pixel equality, allocation identity
and completion. A separate package built against the earlier installed SDK
at `bba94d877` also passed on the M5 with the same creation and reuse counts.

### RG4a acceptance evidence

What each fixture establishes:

- Renderer `[render-graph][pool]` unit tests (deterministic reference RHI, where
  submissions complete only when the test says so):
  - reuse only after the last frame's completion, with two frames in flight;
  - exact descriptors under alternating extents;
  - exports, of either aspect, never pooled;
  - least-recent eviction, trimming, and an unbound or stale-device pool;
  - identical draw and pass counts in the pooled and control paths;
  - generation reloads through `RenderGraphActivation`, including reuse deferred
    while a retired generation's frame is in flight, a superseded candidate
    returning its transients, alternating-extent reloads, and the serial control.
- `[render-graph][gpu][pool]` runs the scratch generation through
  `RenderGraphActivation` in both modes on the host GPU: six captured reloads
  alternating two extents, four reloads that each retire a generation with its
  frame in flight, and a final captured reload. Every exported RGBA8 byte of the
  pooled run must equal the control's, over an image that differs from the clear
  color.
- The installed measurement consumer
  (`tests/sdk_consumer/render_graph_pooling.cpp`) is built against the installed
  SDK for the host's single target: Metal, SPIR-V, or WGSL in the browser. Run it
  natively, or in Chromium with `render-graph-pooling-browser-test.mjs`. It runs
  two workloads at the named 640×360 profile: export-only (the cooked offscreen
  generation) and scratch-2 (two scratch backings). Each workload runs first with
  the serial control, then pooled. A run has six reloads, then six alternating
  360×640 and 640×360, then six in flight, then one final reload, and then times
  120 `Encode` calls. Every captured export of the pooled run is compared with the
  control's byte for byte, and the run fails on any mismatch or on reuse where none
  is expected.

The consumer logs one `RG4 run` line per run. Its fields are:

- attachments created and reused in each phase (counts include exports);
- the pool's deferred acquisitions;
- RHI `GetAllocationTelemetry` logical bytes and, where the backend exposes them,
  API allocation bytes: sampled after each completed capture (steady) and the
  maximum sampled after staging (peak);
- idle pool bytes, measured as the telemetry drop on `TrimPool`;
- p50/p95 CPU microseconds of `Stage` (graph initialization, including pipeline
  prewarm and attachment allocation or reuse) and of `Encode`.

Measured on macOS 26.6 / Metal, Apple M5 (10 cores), Clang 23.1.3, installed
SDK built RelWithDebInfo, five consecutive runs on October 18, 2026. Counts and
bytes were identical in all five runs except where a range is shown.

| Workload | Mode | Created (reload / resize / in flight) | Reused | Deferred | Logical bytes steady / peak | Metal API bytes steady / peak | Idle pool bytes (logical / API) |
| --- | --- | --- | --- | --- | --- | --- | --- |
| export-only | serial control | 6 / 6 / 7 | 0 | 0 | 1,843,668 / 3,686,892–5,530,536 | 1,982,932 / 3,965,420–5,948,328 | 0 / 0 |
| export-only | exact pool | 6 / 6 / 7 | 0 | 0 | 1,843,668 / 3,686,892 | 1,982,932 / 3,965,420 | 0 / 0 |
| scratch-2 | serial control | 18 / 18 / 21 | 0 | 0 | 5,530,452 / 11,060,076 | 5,948,244 / 11,895,660 | 0 / 0 |
| scratch-2 | exact pool | 10 / 8 / 7 | 8 / 10 / 14 | 0 | 12,903,252 / 14,746,476 | 13,878,100 / 15,860,588 | 7,372,800 / 7,929,856 |

Medians of the per-run p50 / p95 CPU times (µs), with the range of the per-run
p50 over the five runs in parentheses:

| Workload | Mode | Stage p50 / p95 | Encode p50 / p95 |
| --- | --- | --- | --- |
| export-only | serial control | 558 (551–578) / 750 | 17.0 (16.6–17.6) / 20.0 |
| export-only | exact pool | 564 (545–577) / 635 | 17.1 (16.5–17.8) / 18.8 |
| scratch-2 | serial control | 604 (598–618) / 641 | 38.8 (38.7–39.1) / 43.1 |
| scratch-2 | exact pool | 592 (590–603) / 658 | 38.7 (38.6–39.1) / 40.2 |

What these numbers show:

- Allocations: pooling cuts scratch-2's attachment creations from 57 to 25 over
  the 19 generations. After warm-up, each reload creates only its export.
- Memory: the cost is retained memory. Steady logical bytes rise from 5.5 MB to
  12.9 MB because both extents' scratch sets stay idle, and the sampled peak rises
  from 11.1 MB to 14.7 MB. Trimming returns the 7.4 MB idle pool.
- CPU time: there is no CPU-time claim. `Stage` is dominated by pipeline prewarm,
  and the export-only pair, which does identical work in both modes, differs by as
  much as the scratch pair. `Encode` is unchanged.
- In flight: no deferred acquisition was observed locally, because this small
  workload's frames completed before the next staging. Deferral is covered
  deterministically by the reference-backend tests, and was observed in CI below.

One run of the same consumer in the CI macOS job (GitHub `macos-15` runner,
"Apple Paravirtual device", October 18, 2026, ci run 39144503034):

| Workload | Mode | Created (reload / resize / in flight) | Reused | Deferred | Logical bytes steady / peak | Idle pool bytes (logical) | Stage p50 / p95 µs | Encode p50 / p95 µs |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| export-only | serial control | 6 / 6 / 7 | 0 | 0 | 1,843,668 / 5,530,536 | 0 | 1458 / 2127 | 30.1 / 104.6 |
| export-only | exact pool | 6 / 6 / 7 | 0 | 0 | 1,843,668 / 5,530,536 | 0 | 1513 / 2457 | 35.7 / 129.0 |
| scratch-2 | serial control | 18 / 18 / 21 | 0 | 0 | 5,530,452 / 16,590,504 | 0 | 2621 / 4563 | 68.9 / 311.3 |
| scratch-2 | exact pool | 10 / 8 / 9 | 8 / 10 / 12 | 2 | 16,589,652 / 20,276,904 | 11,059,200 | 1644 / 4484 | 73.8 / 316.2 |

On this virtual device two in-flight acquisitions found only unfinished exact
matches, created new attachments instead, and left six entries idle. Exports
stayed byte identical. The single virtualized run's CPU times vary too much to
support a timing claim either way.

The same consumer also ran once in Chromium WebGPU on October 18, 2026, in the
"Renderer browser tests (pooling)" job of browser run 39166437459. It used the
pinned headless Chromium 140.0.7339.186 on a GitHub `ubuntu-24.04` runner, with
the SwiftShader adapter, which reports itself as software and exposes no adapter
name or IDs. The run built `develop` 9de35f00 plus the
one-line OBJ reader wasm32 tidy fix ([#380](https://github.com/The-Ludus-Project/Ludus/pull/380)), which does not touch the renderer.
The page was cross-origin isolated, and the smallest observed `performance.now()`
step was 5 µs, so the CPU times are quantized to 5 µs. WebGPU telemetry exposes
no API allocation bytes:

| Workload | Mode | Created (reload / resize / in flight) | Reused | Deferred | Logical bytes steady / peak | Idle pool bytes (logical) | Stage p50 / p95 µs | Encode p50 / p95 µs |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| export-only | serial control | 6 / 6 / 7 | 0 | 0 | 1,843,668 / 3,686,868 | 0 | 805 / 1135 | 145 / 185 |
| export-only | exact pool | 6 / 6 / 7 | 0 | 0 | 1,843,668 / 3,686,868 | 0 | 800 / 835 | 145 / 195 |
| scratch-2 | serial control | 18 / 18 / 21 | 0 | 0 | 5,530,452 / 11,060,052 | 0 | 950 / 1040 | 280 / 365 |
| scratch-2 | exact pool | 10 / 8 / 7 | 8 / 10 / 14 | 0 | 12,903,252 / 14,746,452 | 7,372,800 | 850 / 935 | 275 / 340 |

The allocation counts and the 7.4 MB idle pool match the local Metal runs, and
every captured export of the pooled runs was byte identical to the control's. Every
peak is 24 bytes below the local Metal one. No deferred acquisition was observed: the
SwiftShader frames completed before the next staging. The scratch-2 `Stage` p50 is
100 µs lower pooled, but this is a single run on a software adapter, and the
export-only pair, which does identical work in both modes, differs by 300 µs at
p95. That supports no CPU-time claim. `Encode` is unchanged.

Platform status:

| Platform | Established | Evidence |
| --- | --- | --- |
| macOS / Metal (Apple M5; GitHub paravirtual device) | Unit and GPU byte parity, ASan/UBSan, and the measurement consumer above | Local runs, October 18, 2026; the CI macOS job runs the consumer and uploads `rg4-pooling-metal` (ci run 39144503034) |
| Linux / Vulkan (Mesa llvmpipe) | Not yet established. The GPU byte-parity cases are part of the existing `[render-graph]` validation-layer step; the measurement consumer step is pending | The consumer step and its `rg4-pooling-vulkan` artifact exist only in `develop`'s `ci.yml`. Batches and the nightly run use `main`'s workflow files, and `main` (5d8d2090 on October 18, 2026) predates RG4a, so no run has produced the artifact. A branch dispatch skips "Development and SDK", because its source-policy step compares against `main`. The numbers arrive with the first batch or nightly run after promotion |
| Browser / WebGPU (Chromium 140 SwiftShader) | Byte parity between the pooled and control runs, and the measurement consumer above, in the "Renderer browser tests (pooling)" suite | Browser run 39166437459, October 18, 2026; the suite uploads `report.json` in `renderer-browser-pooling-evidence` |

Unsupported or not established:

- Authored bilinear pixel parity and retained memory have been measured on Metal.
  Equivalent authored-workload measurements on other backends remain open.
- The depth-only compatibility RGBA8 image remains.
- Physical heap aliasing, pass merging, parallel recording and async queues are
  separate RG4 slices with their own controls.
- The Vulkan measurement is not established yet (see the platform table).
  WebGL 2 / GLSL ES is not measured. Linux and browser CI use software
  adapters, so no physical-GPU numbers will exist for Vulkan or WebGPU.
- Idle entries are bounded by count, not bytes: a large-extent workload retains
  correspondingly more memory until it is trimmed.

## Lower an offscreen pass to the ordered graph (pilot)

The RG2 runtime normally records each raster pass through its Renderer path.
`RenderGraph::SetExecution(RenderGraphExecution::OrderedGraph)` instead lowers
the drawable scene to one RHI ordered graph per frame. It is a pilot for the
[execution boundary](../architecture/render-graph-authoring.md#logical-resource-uses-and-submitted-work)
and records the same commands; `Direct` stays the default and the comparison
control.

### What it admits

`SetExecution` checks the cooked plan and returns `Unsupported` for anything else,
keeping the current mode. The plan must be outside the forward, clustered deferred,
visibility-buffer and light-transformer profiles, with an offscreen color export
and no shader textures, work items or storage textures. Each pass is one of:

- a `ColorAndDepth`-family pass (opaque, masked or transparent selection) whose
  color and depth share one RGBA8 backing, and which either clears both aspects or
  loads both from a backing an earlier pass wrote;
- a bilinear upscale whose source backing an earlier pass wrote and differs from
  its own.

`PrepareEncoding`, which `Render` calls, then checks the drawable scene between
frames, before the graph is created:

- the view holds only flat opaque packets: no materials, per-draw uniform values,
  overlays or world grid (`Unsupported` otherwise);
- the draw packets fit the device's `StorageLimits::DrawsPerPlan`;
- the attachment backings, each pass's instance table and each distinct mesh's
  vertex and index buffers fit `StorageLimits::ResourcesPerGraph`, which also
  bounds one pass's declared uses (`CapacityExceeded` otherwise).

A rejection records no command. The last output, its export and
`GetOutputSceneRevision` stay valid, and the next `Render` retries. To repair a
capacity rejection, draw fewer distinct meshes or request larger storage limits
before device creation. Switch back to `Direct` to keep rendering the scene
meanwhile.

### Read the lowering report

`GetExecutionReport` copies the latest lowering, kept after encoding consumes the
graph:

| Field | Meaning |
| --- | --- |
| `Result`, `FailedPass` | `Ready`, or the rejection and the cooked pass that raised it. |
| `DrawCount` / `DrawLimit` | Required draw packets and the device's plan limit. |
| `ResourceCount` / `ResourceLimit` | Required RHI resources and the device's graph limit. |
| `GraphPasses[pass]` | RHI pass ordinal of each cooked pass, or `ABSENT`. |
| `GraphResources[resource]` | RHI resource of each logical resource's physical backing, or `ABSENT`. |
| `FirstPass`, `LastPass` | Cooked passes of the backing's RHI lifetime. |
| `RasterPasses`, `DependencyCount` | Physical raster passes after any merging, and semantic dependencies. |
| `MergedPasses` | Cooked passes the RHI merged into the physical pass before them (RG4b). |
| `PhysicalPasses[group]` | Each physical pass: its first and last cooked pass, backing, first loads, last stores, a later pass that samples the backing (`SampledBy`) and whether it is the final writer of an export. |
| `PhysicalPassOf[pass]` | The physical pass of each cooked pass. |
| `Boundaries[pass]` | Why the cooked pass starts a physical pass, or `Merged`; see [Qualify pass merging](#qualify-pass-merging-rg4b). |
| `BoundaryOperation`, `BoundaryResource`, `BoundaryVersion` | The cooked operation, logical resource and plan-dump version that force that boundary. |
| `PlannedLoadBytes`, `PlannedStoreBytes`, `PlannedSampledBytes` | Attachment bytes the physical passes' loads and stores and the upscales' reads would move, from the allocated extents. Planned, not measured counters. |
| `PassNames[pass]` | The GPU scope name of each cooked pass, so a saved report stays readable after a reload. |

Pass indices are cooked serial operations, so they compare with the intervals of
the [plan dump](render-graph-packages.md#initialization-versions-and-order). Logical color and depth
share one backing and therefore one RHI resource, which reports the union of their
intervals. An export stays in use after its last pass, until its consumers finish.

### Consumers and lifetime

The export is imported with its exact RHI state and ends ready for fragment
sampling. Both paths share the RHI state and completion ledger:

- a consumer encoded after `Encode` in the same frame samples the written image;
- a consumer in a later frame reads the completed export, and the next graph frame
  overwrites it only after that read;
- `Render` refuses with `NotReady` while the previous frame is in flight, so the
  graph never rewrites a pending export.

Each frame builds a new graph between frames. A published scene, camera or
resized generation discards a prepared, unencoded graph, and so does a mode change.

### Pilot acceptance evidence

`[render-graph][gpu][ordered-graph]` in `ludus_renderer_render_tests` runs the
cooked `rg2_offscreen` fixture on the host GPU:

- Direct and ordered frames export identical color bytes and stored depth bits,
  before and after a moved triangle, and report one pass, one raster pass, four
  RHI resources and the shared color/depth backing.
- On a device limited to four graph resources, a second mesh is rejected with
  `CapacityExceeded` and the required and limit counts. The previous export and
  scene revision stay valid, and removing the mesh renders again.
- Same-frame and later-frame compositor consumers, and back-to-back renders with
  frames in flight, give identical pixels in both modes.
- Generations alternating two extents, some retired with frames in flight, export
  identical bytes in both modes.

Widening the profile to materials or uniform values needs the declared uses of
material textures and uniform ranges.

## Qualify pass merging (RG4b)

`RenderGraphExecution::MergedOrderedGraph` compiles the ordered-graph lowering
with the RHI's raster pass merging. Two adjacent passes on the same backing merge
when the second loads the color and depth the first stored, both write color,
their depth access, viewport and scissor match and their declared uses match
except for the attachment chain (see
[RHI pass groups](../architecture/rhi-gdi.md#attachment-lifetime-and-pass-groups)).
The group keeps the first pass's loads and the last pass's stores, so an authored
final depth `Discard` ends the group and the intermediate depth is never stored.
The serial `OrderedGraph` lowering is the control: it differs only in the compile
option. Both stay opt-in; `Direct` remains the default for every target.

Select it per graph instance, or through `RenderGraphActivation::SetExecution`,
which applies the mode to the drawing generation and to every generation it
activates later, across resize and reload:

```cpp
static_cast<void>(activation.SetExecution(renderer::RenderGraphExecution::MergedOrderedGraph));
// After the next Render: one physical pass per merged group.
const renderer::RenderGraphExecutionReport report = activation.GetActiveOrNull()->GetExecutionReport();
```

### Read a boundary

`Boundaries[pass]` says why a cooked pass starts its own physical pass:

| Value | Meaning | `BoundaryOperation` / `BoundaryResource` / `BoundaryVersion` |
| --- | --- | --- |
| `Merged` | Joined the physical pass before it. | The group's first pass. |
| `Cleared` | Clears, or is an upscale. | — |
| `FirstUse` | First writer of its backing. | — |
| `MergingDisabled` | The serial control: the writer is adjacent and would merge. | The writer, the loaded color and its version. |
| `InterveningRead` | Another pass samples the loaded color between the writer and this pass. | The sampling pass, the sampled color and the version it read. |
| `InterveningOperation` | Another operation runs between the writer and this pass. | The writer, the loaded color and its version. |
| `Incompatible` | Adjacent to its writer, which the RHI refused to merge. | The writer, the loaded color and its version. |

Versions are the `@N` of the [plan dump](render-graph-packages.md#initialization-versions-and-order) with
`--resource-uses`, so a reviewer can find the forcing use in the dump of the same
cooked plan:

```bash
./scripts/ludus render-graph dump tests/sdk_consumer/rg2/merge_split/main.lurender.json --resource-uses
```

### In the Editor

Open a saved World whose graph is in the ordered profile, then turn on **Stats**.
In the viewport's **Rendering** menu, turn on **Ordered graph** for the serial
control and **Merge passes** for the candidate. The Stats **Execution** row names
the mode, the cooked and physical pass counts, the planned store, load and sampled
bytes, each merged pass, and each split pass with the operation, resource and
version that keep it split. The pass rows show one GPU scope per physical pass,
named after its first cooked pass, so they show the merged group directly. A graph
outside the profile keeps recording directly and the status says so. A World the
ordered lowering refuses, for example one with materials or per-draw values, keeps
the shown frame; the status names the refused pass and says to turn off **Ordered
graph**. Ordered recording draws the scene only: the viewport's ground grid is an
editor overlay and is left out, and the Execution rows say so. The choice is
session-local and survives resize and graph reload.

### Fixtures

- `tests/sdk_consumer/rg2/merge`: an opaque pass clears color and depth; a
  transparent pass loads both, tests depth without writing it, and discards depth
  at the end. Loaded depth decides which pane pixels are hidden.
- `tests/sdk_consumer/rg2/merge_split`: an opaque pass, a bilinear upscale that
  samples its color to a second export, then an opaque `overlay` pass with its own
  technique that loads color and depth. Transparent draws are admitted only in
  graphs whose operations are all raster passes, so this control draws the opaque
  scene alone. The overlay pass must stay split, and its boundary names the upscale
  and color version 1.

### RG4b acceptance evidence

`[render-graph][gpu][ordered-graph][merge]` in `ludus_renderer_render_tests` runs
both fixtures on the host GPU in Direct, the serial control and the candidate:

- every export is byte-identical across the three modes, and moving a pane in
  front of the opaque item changes the image, so loaded depth decides pixels;
- the serial control reports two physical passes and a `MergingDisabled` boundary
  at color version 1; the candidate reports one group with Clear/Clear loads, a
  color Store and a depth Discard, ending at the export;
- the split control keeps three physical passes in both ordered modes, with an
  `InterveningRead` boundary naming the upscale, the opaque color and version 1,
  the color's lifetime extended to the overlay pass, and the sampled bytes;
- same-frame and later-frame compositor consumers and back-to-back frames in
  flight give identical pixels in every mode;
- generations reloaded through `RenderGraphActivation::SetExecution` at two
  alternating extents, some retired with frames in flight, keep the mode, their
  group counts and planned bytes, and export identical bytes.

`[editor][render-graph][preview][ordered-graph]` drives the World preview through
the three modes on the merge fixture, a reload and the split control, comparing
each presented image with the direct one and checking the Stats summary.

The packaged SDK app `ludus_sdk_render_graph_merging`
(`tests/sdk_consumer/render_graph_merging.cpp`) is built against the installed
SDK on macOS:

```bash
cmake --build out/renderer-sdk --target ludus_sdk_render_graph_merging
cmake --install out/renderer-sdk --component RenderGraphMerging --prefix "$PWD/out/packaged-consumer"
out/packaged-consumer/bin/ludus_sdk_render_graph_merging
```

For each fixture at 1920×1080 it compares every export in the three modes with
Direct, again after a reload to 1080×1920 staged with a frame in flight and after
a reload back, and counts the raster operations the RHI timed in one frame of
each mode. It then alternates 200 serial and merged frames in one process, after
warm-up, and logs GPU frame and CPU `Render` p50 and p95 times, the paired
serial-minus-merged GPU difference and RHI logical bytes.

Results on an Apple M5 (macOS 26.6, Metal), December 19, 2026. There were six
runs, each with 200 frame pairs per workload. One ran on a lightly loaded host;
five ran while other builds held the load average at 83 to 126.

| Measure at 1920×1080 | Serial control | Merged candidate |
| --- | --- | --- |
| `merge`: physical raster passes (timed) | 2 | 1 |
| `merge`: planned load / store bytes | 16,588,800 / 24,883,200 | 0 / 8,294,400 |
| `merge`: GPU frame p50, range over runs | 312.4–335.8 µs | 235.5–239.2 µs |
| `merge`: paired GPU gain p50 | — | 76.9–92.5 µs, merged faster in 161–198 of 200 pairs |
| `merge-split`: physical raster passes | 3 | 3 |
| `merge-split`: paired GPU gain p50 | — | −0.1 to 3.5 µs, merged faster in 100–108 of 200 pairs |

Every export matched Direct byte for byte at both extents and across both
reloads in every run. The split control named `Main/upscale`, `Main/color` and
version 1 in both ordered modes. In the lightly loaded run, GPU p95 was within
1.5 µs of p50, and the merge pair's paired gain ran from 71.7 µs (p5) to 78.3 µs
(p95). Under load, p95 reached several milliseconds in both modes alike, so read
the paired p50 rather than p95. CPU `Render` time showed no
consistent difference: its paired p50 changed sign between runs. Merging leaves
allocations unchanged: the graph still owns the shared color and depth backing,
so merging removes only the intermediate store and load traffic, not memory. The
RHI logical peak over a run, both modes together, was 33,178,728 bytes for
`merge` and 66,356,224 bytes for `merge-split`.

The candidate meets the gate for this workload: the GPU gain repeats in every run
and the control shows none. `MergedOrderedGraph` is still opt-in, because the
ordered-graph profile is itself a pilot that `Direct` precedes, and only Metal has
measured it.

The remaining experiments have their own issues:
[reviewer traceability of a boundary](https://github.com/The-Ludus-Project/Ludus/issues/3856),
[a reviewer study separating eligibility from measured benefit](https://github.com/The-Ludus-Project/Ludus/issues/3857),
[attachment lifetimes across two legal pass orders](https://github.com/The-Ludus-Project/Ludus/issues/3858)
and, when a measured attachment budget justifies reuse within a frame,
[the final reader after pruning](https://github.com/The-Ludus-Project/Ludus/issues/3859).
Physical Vulkan, D3D12 and WebGPU evidence is
[its own issue](https://github.com/The-Ludus-Project/Ludus/issues/3869).
