# Render graph authoring, shader builds and pipeline management

Status: RG0 contracts, RG1 bounded offline shader builds and RG2 static opaque
Renderer execution implemented, October 13, 2026; RG3a editing, mapped
diagnostics and runtime activation implemented, October 15, 2026; RG3b node canvas
and trusted in-editor preview implemented, October 16, 2026; execution profile widened
to per-draw uniform bindings and authored masked coverage, October 17, 2026; RG4a
exact-descriptor transient pooling with a serial control implemented, October 18,
2026; RG4b raster pass merging implemented as an opt-in candidate beside its
serial control, December 19, 2026; the remaining RG4 optimizations remain proposed.
With [live graph reload](../examples/world-demo.md#live-graph-reload) enabled,
`ludus_world_demo` calls `ReloadSession::Service` on the renderer owner thread
between frames. It passes the monotonic nanoseconds sampled by `Application::Frame`
after pumping events. Delivery runs after World extraction and before
`RenderGraphActivation::Poll`, scene update and surface acquisition.
The Editor's Live Preview drives its own reload path.

Design update, October 19, 2026: GPU work uses graphics, compute and ray tracing
pipeline nodes with customizable interfaces and node-owned shaders/state. This
authoring records, editor controls and explicit raster conversion are implemented.
Graphics nodes lower through the existing qualified raster profile. Ray tracing
nodes, and compute nodes with a Scene input, run in the native triangle ray profile.
Generic compute execution and broader stage/state support remain capability-gated. The delivered
profiles listed below retain their documented limits.
This defines the renderer authoring/compiler contract; it does not claim
unrestricted shader composition or new RHI capability.
The November 2026 reference review proposes a
[build cost report](#attribute-variant-cost-before-optimizing-proposed) as the
first delivery step and a [shader extension contract](#typed-shader-extension-points-proposed)
to qualify on an existing coverage fixture.
Baseline design: `5c44d19`. See [usage and source formats](../development/render-graph-authoring.md).
The existing [Renderer](renderer-systems.md), [RHI/GDI](rhi-gdi.md),
[editor](editor-architecture.md) and [game reload](project-live-reload.md) retain
their implementation and lifetime contracts.

The proposed [composition of rendering algorithms](rendering-algorithms.md)
applies the typed extension points and coverage rules to a World with
multiple geometry representations. It separates package choices from
scene preparation and per-view work.

## Decision and scope

Author rendering through reusable typed graphs. GPU work is authored through
three pipeline node types: Graphics Pipeline (raster), Compute Pipeline and
Ray Tracing Pipeline. Each node owns its customizable inputs, outputs, shader
assignments, pipeline state and invocation description. A shader function is the
smallest programmable unit inside that pipeline; graph connections describe
resource flow and dependencies between invocations.
Compile the authored documents into immutable shader packages and an inspectable
execution plan. The GPU runtime executes that plan through the existing RHI. The proposed
[CPU](#cpu-execution-of-a-graph) and [multi-device](#heterogeneous-multi-device-execution)
paths consume the same graph without traversing editor objects or generating
shaders during a draw.

**Authors define the legal compilation space. Users select within it. Connecting
or disconnecting a port never creates a shader configuration.** The compiler can
optimize a chosen program without changing its observable behavior; it cannot
invent techniques, remove declared effects or expose new permutations.

Start with raster, explicit serial pass order, ordinary resource bindings and a
local incremental build. Keep async compute, native heap aliasing, bindless,
distributed cooking and a visual shader-expression language conditional on a
measured requirement and separately implemented backend contracts. Advanced ray
nodes use the [ray milestones](renderer-systems.md#ray-tracing-and-path-tracing)
and [RHI capability gates](rhi-gdi.md#resource-and-command-contracts); a visible
editor node does not establish platform support.

This is the owner of graph composition, compilation choices, shared shader
schemas, build provenance, camera/scene coverage and their editor workflow.
Backend synchronization, handles, completion and command legality stay with RHI;
scene extraction and shading policy stay with Renderer. Detailed rendering
algorithms remain in their existing owners.

Thanks to Donald Revie, "Designing a Data-Driven Renderer," *GPU Pro 3*, V.4,
sections 4.4-4.8, pp. 307-317, for separating shared representation from rendering
context, exposing techniques and documenting data-driven optimization/editing
costs. We retain complete immutable inputs and move interpretation into cooking;
his context-stack traversal is not our resource-hazard graph. The
[follow-up review](renderer-systems-gems-review.md#render-graph-and-shader-authoring-follow-up)
records source evidence and explicit departures.

## CPU execution of a graph

[Roadmap #3947](https://github.com/The-Ludus-Project/Ludus/issues/3947) covers ordinary rendering,
headless jobs and debugging. This section is the execution contract. The offline package
builder and [`Ludus::RenderGraphCpu`](../modules/graphics/render-graph-cpu.md), which runs
ordered compute and raster passes over host memory, are available today. So are
[scene compute passes](../modules/graphics/render-graph-cpu.md#run-scene-compute-passes) with
ComputeBvh or TriangleLoop queries. The CLI and installed SDK can
[run complete offscreen configurations](../modules/graphics/render-graph-cpu.md#capture-a-configuration-on-the-cpu)
with one explicitly selected CPU executor. Player and Editor selection remain separate work.

### One graph across devices

Every supported device that meets the selected configuration's requirements must execute
the same graph, stage sources, settings and resource contracts. A caller chooses a device
outside the asset. A graph never names a CPU replacement function. Native binary64 can
make a wave calculation practical on a machine whose GPU lacks it. Both the precision
and the algorithm still come from the shader. Replacing binary64 with two floats, changing
a reduction order specified by the program or switching devices silently is invalid.

Start with one executor for the whole configuration. Share the immutable plan, frozen
World extraction, camera, query budgets, sample addresses and output declarations.
The GPU executor retains its RHI commands. The CPU executor consumes the same ordered
passes with host-owned storage, without bootstrapping a graphics device. Both paths must
also implement the built-ins between programmable stages. A headless caller can read the
outputs without presentation. An Editor display upload is a separate consumer.

### Compiler choice

Keep the [typed LUSL front end](shading-language.md#compiler-architecture) and existing Slang
modules. At the offline build boundary, branch on the requested artifact **before** GPU
profile validation, using the same source snapshot, include closure, manifest schemas,
settings and selected programs. Split GPU-specific checks out of
`render_graph_build.prepare_sources` before admitting a CPU package. Avoid compiling
unused drafts or demanding compilation for a GPU the caller will never use.

| Route | Decision and test that could change it |
| --- | --- |
| Slang compute ABI via `host-callable` | First choice for testing execution. The pinned compiler exports workgroup-range functions and target reflection for both languages. Start offline packaging experiments with `shader-sharedlib` and the same checked ABI. Tools that load a compiled file use `shader-sharedlib` too: `host-callable` compiles in memory when `slangc` can load its bundled LLVM and then writes no file. Qualify dependencies on each OS before shipping. |
| Slang-generated C++ | Keep as an offline option for native debugging and compiler control. It shares Slang's shader semantics and limitations. Qualify prelude headers, flags and source mapping with the pinned host compiler before selecting it. |
| Emit C++ from typed LUSL IR | Revisit if required group operations remain unavailable. Demonstrate ordered evaluation, signed wrapping, masked shifts, bounds checks, diagnostics and interoperation with existing Slang modules before adopting a second emitter. Similar syntax alone does not supply these semantics. |
| SPIR-V then translate | Do not require this round trip. GPU resource layouts and stage built-ins would still need translation. SPIRV-Cross marks its C++ backend deprecated. Reconsider a maintained translator if it demonstrates correct synchronization and both fixture languages at comparable build cost. |

Thanks to the Slang contributors, [*Slang CPU Target Support*, v2026.1.2](https://github.com/shader-slang/slang/blob/v2026.1.2/docs/cpu-target.md)
(Features, Limitations, Host callable and the compute invocation ABI), for the range
dispatch and target-layout model. Thanks to the Khronos Group,
[*SPIRV-Cross*, Features](https://github.com/KhronosGroup/SPIRV-Cross/blob/2275d0efc4f2fa46851035d9d3c67c105bc8b99e/README.md#features), for
documenting the status of C++ output. The shader compiler supplies neither a software
rasterizer nor the graph scheduler.

### Admission and native boundary

1. Resolve the requested configuration and derive per-node operations, limits and precision
   from declared requirements and reachable shader use. Match semantics, not language
   keywords in unused functions. Check every pass and built-in before any work starts.
   A portable ray query can use equivalent software traversal. A hardware-only query
   cannot. Report configuration, node, program and mapped source, required and available
   capability or limit, and a repair such as selecting a capable device. Track missing
   baseline operations as implementation gaps.
2. Include the source and settings digests, compiler and prelude identities, adapter
   version, optimization and floating-point flags, host OS, architecture, ISA and ABI
   in the artifact key. Include the host C++ compiler that `slangc` runs as well: its
   family, version text and target, without install paths. `slangc` chooses that compiler
   itself, so the build identifies it from a small probe library and reads the bytes
   without loading them. Record the same identity in the plan and each stage descriptor.
   Fail before compiling any stage if it cannot be resolved.
   Keep the portable plan separate from executable bytes. Reject
   mismatched targets, symbols, versions and layout digests. Compile only in a trusted
   build. Native shader code has the authority of the host process. A matching hash
   does not establish trust. Never load executable bytes from an arbitrary graph or
   project cache. Require trusted application linkage or authenticated deployment and
   isolate authoring execution from the Editor. Establish that boundary before opening
   execution to user inputs.
3. Ludus owns a versioned dispatch record with fixed-width group bounds, typed resource
   indices, access, counts, strides and byte extents. A private adapter resolves leased
   resources into Slang's reflected globals and entry parameters. The native call takes
   half-open XYZ group ranges, entry parameters and globals. Structured buffers carry
   a pointer and element count, constant buffers a pointer to host-layout data. Validate
   field offsets, scalar types, alignment, array stride and access independently of GPU
   reflection. Repack by field where necessary. No serialized pointers, exceptions,
   standard-library objects or compiler types cross the Ludus boundary.
4. Check dimension products, byte ranges, binding counts, scratch, history and peak live
   storage against explicit budgets before allocation. Own color, depth, sampled and
   storage textures with format, row and slice pitch, mip range and sample count.
   Implement sampler filtering, addressing, LOD and format conversion according to the
   graph contract. Preserve read-only scene views for the dispatch lifetime. Validation
   of bindings alone does not bound shader indexing. Require checked accesses and
   propagated failures for authoring, including raw Slang.

### Execution and publication

- **Compute.** Start with a deterministic single-worker reference schedule. Split independent
  group ranges into FoundationThreading jobs. Keep scratch private to each group.
  A barrier requires all participating lanes to reach a phase before any can continue.
  A serial loop over whole invocations or a fence between jobs cannot emulate it.
  Require a verified phased lowering with live lane state or reject before dispatch.
  Preserve the specified atomic scope and ordering. Test tail groups and multiple workers.
- **Raster.** Wrap the ordinary vertex and fragment functions as callable kernels. Run
  vertices, clip in homogeneous space, transform to the selected viewport, bin triangles
  in draw order and give each tile one writer. Apply winding, culling, top-left coverage,
  perspective and flat interpolation, depth and blend state. Preserve fragment discard
  and depth semantics. Use 2×2 quads including helper lanes for derivatives and implicit
  LOD, or reject these operations while unavailable. Passing stage tests alone proves
  neither coverage nor interpolation.
- **Scene compute and rays.** Bind the same frozen scene records. Dispatch the existing
  launch, intersection, miss, visibility and shading logic with ComputeBvh or TriangleLoop
  as permitted. Preserve failures and query limits. Record traversal and device in evidence.
  Reflect Buffer record layouts for the CPU exactly as for a GPU, so both address the same bytes.
- **Frames.** Join producers before consumers and reuse storage only after the final reader.
  Implement operations such as Accumulate and ToneMap with the specified formats. Stage
  next-frame writes separately from committed history. Cancel between bounded chunks,
  join jobs before releasing leases, and publish history and outputs together only on
  success. Preserve the previous drawable on failure. Respect reset and resize semantics.

### Acceptance and delivery

[CPU1](https://github.com/The-Ludus-Project/Ludus/issues/4170) tests compilation.
[CPU2](https://github.com/The-Ludus-Project/Ludus/issues/4171) owns admission and artifacts.
[CPU3](https://github.com/The-Ludus-Project/Ludus/issues/4172) supplies
[dispatch and resources](../modules/graphics/render-graph-cpu.md), with its
[baseline gaps](../modules/graphics/render-graph-cpu.md#baseline-gaps).
[CPU4](https://github.com/The-Ludus-Project/Ludus/issues/4173) adds
[raster passes](../modules/graphics/render-graph-cpu.md#rasterize-authored-stages) and their
[comparison with a GPU](../modules/graphics/render-graph-cpu.md#compare-with-a-gpu), which rejects derivatives
instead of evaluating quads. [CPU5](https://github.com/The-Ludus-Project/Ludus/issues/4174) adds
[scene compute passes](../modules/graphics/render-graph-cpu.md#run-scene-compute-passes).
[CPU6](https://github.com/The-Ludus-Project/Ludus/issues/4175) joins them in the CLI and
installed SDK. [CPU8](https://github.com/The-Ludus-Project/Ludus/issues/4177) compares unchanged
raster, starter, UTD, history and binary64 graphs with Metal, Vulkan and Direct3D 12 devices.
The guide holds the [bounds](../modules/graphics/render-graph-cpu.md#bounds-and-edge-rules),
[results](../modules/graphics/render-graph-cpu.md#results) and
[reproducibility limits](../modules/graphics/render-graph-cpu.md#reproducibility).
[Editor capture and stepping](https://github.com/The-Ludus-Project/Ludus/issues/4176) exercises
that same operation.

Compare unchanged secondary-ray-starter and float32 UTD configurations, including raw identity,
depth, ray results, history and final outputs. Specify edge masks and error bounds before
comparison. Check native binary64 with values that lose information at binary32 and verify
rejection on incompatible targets. Record matched timing and
[physical backend evidence](../development/gpu-coverage-ledger.md) separately.
An executor running the same shader cannot replace the independent CPU reference path tracer.

## Heterogeneous multi-device execution

[Multi-device roadmap #4179](https://github.com/The-Ludus-Project/Ludus/issues/4179)
builds on the [single CPU configuration](https://github.com/The-Ludus-Project/Ludus/issues/4175).
The SDK reports eligible executors, preflights explicit or automatic placement,
tracks versioned copies and executes serial or concurrent frames across
independent owners. Existing single-device entry
points still select one executor. The graph, configuration, settings and
shader sources stay unchanged.

### Inspect eligible executors

Use the installed host tools to describe one configuration at the intended view
size. For example, a trusted CPU deployment can inspect which passes have
admitted host stages without installing a GPU package.

```python
from pathlib import Path
from ludus_tools import render_graph_executors as executors

description = executors.describe_executor_plan(
    manifest, configuration="Default", view=(1280, 720),
    helper=sdk / "lib/cmake/Ludus/shaders", compiler=slangc, luslc=sdk / "bin/luslc",
    cpu_package=cpu_generation, trust_policy=policy, expected_project_id=project_id)
Path("selected_graph.hpp").write_text(executors.executor_header(description), encoding="utf-8")
```

If another pass requires hardware queries, first describe the graph without
packages. Pick the live shader node IDs for which `CanRunOnCpu` is true.
Pass those IDs as `stage_nodes` to `render_graph_cpu.build_cpu_package`.
This builds only those stages under `output/stages` and preserves the current
whole-frame package. Sign the returned generation and supply it as
`cpu_package` above. A stage package cannot run as a single-device CPU frame.

Supply the [CPU trust policy](#admission-and-native-boundary) for the deployment
and the same sources used to build the package. To include GPU artifacts, supply
`gpu_package` and an independently trusted `expected_gpu_generation` digest.
Omit a package to leave its stage sets unavailable. The tool checks the selected
configuration, source hashes and package integrity. It never loads executable
code. Keep the returned plan with the header for node names and dependencies.

Link `Ludus::GraphicsRenderer`, include the generated header and call
`DescribeGraphExecutors(selected_graph::PLAN, request, result)` in
`ludus::graphics::renderer` between frames on the RHI owner thread. Set
`request.IsCpuAllowed` to include the host and pass only the RHI sessions
the caller permits in `request.Devices`. For presentation, also supply
`request.Presentation`. The snapshot borrows these handles. Keep them alive
and call `IsGraphInventoryCurrent` with the current plan identity before reuse.

Read `result.Decisions[pass][executor]` in the order of `description["passes"]`,
with the CPU first when allowed, then devices in request order. A value of
`GraphExclusion::None` means the candidate passed these checks. `NoCandidate`
retains all rows so the caller can identify a missing stage, feature or limit.
`GraphExclusion::Operation` includes a GPU without the clustered deferred profile,
RGBA16Float rendering, the target's sample count or the optional denoiser when
the pass needs one. The renderer refuses the same graphs on that GPU.
`Ready` establishes candidates only. It says nothing about transfer feasibility,
simultaneous storage, shader pipeline readiness or launch success. Two sessions
can have the same physical identity. `CompareGraphAdapters` reports unknown
when identities are unavailable or incomparable.

### Preflight an explicit schedule

Use the same generated header and eligibility result. The following example
places the entire graph on the first permitted executor. Supply the effective
limits after other live allocations and a new frame number for each attempt.

```cpp
const GraphOwnerLimits owner{.Generation = sessionEpoch, .Bytes = availableBytes};
const GraphScheduleRequest request{
    .Frame = {frameNumber, sceneRevision, settingsRevision, true},
    .DefaultOwner = 0,
    .Owners = {&owner, 1},
};
GraphSchedule schedule;
GraphPlanFailure failure;
if (PlanGraphSchedule(selected_graph::TOPOLOGY, result, request, schedule, failure) == false)
{
    ReportPlacementError(failure, GetGraphPlanRepair(failure.Error));
}
```

For multiple owners supply one `GraphOwnerLimits` per executor and a
`GraphPin` for each override. Use a full node ID from the selected description,
or pass `groups={node_id: "lighting", other_id: "lighting"}` to
`executor_header` and pin `"lighting"` with `IsGroup` set. Fused transforms
share their producer's group. An explicit export retains its copy on the
export pass owner. A presentation target must stay on the surface owner.
Pins, groups and limits are external to the authored graph.

Declare exact transfer masks with `GetGraphFormatBit`, row alignment and a
host `StagingBytes` limit. Give owners sharing a budget the same `Heap`
index and provide `Heaps` in bytes. Include any additional per-pass working
storage in `Scratch` and subtract persistent scene and pipeline allocations
from available budgets. Serial plans use inclusive lifetimes. With
`CanOverlap`, admission conservatively reserves every pass's scratch and
every outstanding copy together. Equal nonzero `Aliases` on one owner may
share storage only for matching layouts with proven disjoint lifetimes.
Device storage limits also cap each GPU reservation.

Use `Inputs` for ready import and prior history versions, including the owner
generation, revision and padded row pitch. Ordered ray `Buffer` slots and
accumulation keep history on one owner. The separate `StructuredBuffer`
profile starts with per-job storage. On the first frame set
`ShouldResetHistory`. For a later reset supply the old committed allocation
too, so its storage stays charged until publication. The planner freezes the
view in the selected identity and includes the frame revisions, assignments,
dependencies, layouts and budgets in `Digest`. Rebuild when they change.

On rejection the previous schedule survives. Look up `failure.Pass`,
`Predecessor` and `Resource` in the topology, and `Owner` and `Pin` in the
request, ignoring `GRAPH_ABSENT`. Inspect `Exclusion` for an ineligible pass.
On success inspect `Order`, each pass's `Waits`, the local bindings in
`Uses`, the routes in `Copies` and the reserved bytes in `Peak`.

Keep the schedule immutable while `GraphResidency` tracks completion. Call
`Begin` once and report observed owner completions through `CompletePass`
and `CompleteTransfer` on the tracking thread. Check `IsReady` before running
a pass, `CanRelease` before recycling storage and `CanPublish` against the
current frame before committing. The application owns session epochs and
must retire an abandoned attempt before reusing storage. These checks do
not allocate RHI resources, transfer data, run passes or publish a frame.

### Transfer versions between owners

Include `<ludus/graphics/renderer/graph_transfer.hpp>` and use one
`GraphTransferQueue` on the thread that services the devices. It owns its
residency tracker. Keep the admitted schedule immutable. For each entry in
`Copies` that sends or receives a transfer, set the matching
`GraphTransferBinding` generation and one of the following.

- Supply CPU rows in `Host` with exactly `Bytes` bytes at the scheduled
  `RowPitch`. Readback clears destination padding.
- Supply a local `Buffer` of exactly `Bytes` bytes for word-aligned rows.
  Depth planes, floating-point color and binary64 records move as raw words.
  Private depth attachments require a producer that exports a buffer.
- Supply a local single-sample, single-mip RGBA8Unorm 2D `Texture` for
  `Rgba8`. Initialize the mip before a partial upload. Co-locate uses of
  opaque resources or provide a transferable representation upstream.

Call `Begin(schedule, bindings)` before submitting any pass. A local plan
takes an empty view and uses no transfer storage. The queue checks bindings
against their owners and reserves packed host bytes within `Peak.Staging`.
Keep destination storage private until publication. The queue splits a row
wider than a device slot into smaller requests. It never hands an RHI
ticket or native resource from one device to another.

Between RHI frames, call `Poll` and run passes admitted by `IsReady`.
After observing a pass completion, call `CompletePass` with the frame,
owner, generation and next observation ordinal on that owner
(`GetLastOrdinal(owner) + 1`). Retry `Pending` and service outstanding
device tickets on `Busy`. `GetProgress` distinguishes completed source
readback from destination readiness. All readers on a destination share
one replica. `Ready` covers transfers only. Use `CanRelease` to recycle
backing and `CanPublish` to check the complete frame.

Inspect `GetReport` for the rejected or blocked copy and the RHI result.
`LogicalBytes` counts delivered payload once per destination.
`StagedBytes` counts accepted device requests including both legs of a
GPU copy and native texture row alignment. A cancellation preserves these
counters. On failure or cancellation, call `Drain` until it returns true
before reusing storage. Another route may still be running. Use `Cancel`
to drop the tickets when abandoning the storage before teardown. Start a
fresh frame after loss or cancellation.

### Run a serial frame

Include `<ludus/graphics/renderer/graph_frame.hpp>` and keep a
`GraphFrameRunner` for each independent history. Use the same selected
topology and executor plan for the single-owner control and the mixed run.
Choose the assignments outside the asset. Plan with `CanOverlap = false`
and a strictly increasing `Frame.Frame` on every admitted attempt.

Supply a `GraphTransferBinding` for **every** scheduled copy, including
local storage. Reserve private backing for the new exports and history.
Keep the previous publication alive, and deduct live allocations from
available memory if they are outside this plan. Pass each committed
history's `DescribeInput()` to the planner and rebind that exact allocation
to its `IsPriorHistory` slot. A retired owner returns `IsReady = false`.
A different view, lost owner or incompatible history needs a fresh plan
with `ShouldResetHistory`. A reset clears a separate CPU or GPU buffer
seed before the first pass. The old history remains intact until commit.

Set one `GraphFrameProgram` per original pass ordinal. The runner walks
`Order`, completes incoming transfers and supplies only the versions
local to the selected executor. Slots follow the topology's use order,
with the input before the output of a read/write use.

- A host kernel in `RunOrNull` reads const rows, writes private output rows
  and joins any workers before returning. Return false to abort.
- For a storage-buffer dispatch, set `ComputeOrNull` to the admitted shader
  and `Groups` to the dispatch dimensions. Match slot order to reflection.
  The runner validates the layout and counts up front, then creates the
  binding set after uploads finish.
- For other GPU work, supply `EncodeOrNull` to append a whole operation,
  including roots, to a fresh RHI ordered graph. The runner compiles and
  submits it. Supply the owner's surface and logical target extent for
  either GPU path. Set `ShouldPresentToSurface = false` for intermediate
  work. Only a final Present encoder can submit to the presentation surface.
- For a built-in export leave the three implementation fields empty.
  Assign the export pass to the CPU for a final asynchronous readback.

Call `Begin(schedule, programs, bindings)` on the owner thread. Keep the
schedule immutable and the borrowed implementations and storage live.
Between RHI frames call `Poll(currentFrame)` while the status is
`Pending` or `Draining`. Each poll advances at most one pass. An older
epoch returns `Stale` without changing the active attempt. Changed
revisions invalidate the current attempt. Read `GetReport()` for the
active pass, submission count, device result and transfer bytes.

On `Committed`, `GetPublished()` exposes the new outputs and history
together. A failed attempt leaves the previous set in place. Check
`DescribeInput()` before reusing a GPU lease after device loss. To stop
an attempt call `Cancel()` and keep polling through `Draining` before
recycling its storage. A submitted presentation cannot be recalled.
Retry explicitly with a new epoch after re-admission.

The `ludus_graph_frame_device_tests` control uses the same four passes
for both placements. A depth comparison produces surface IDs, a CPU
resolve accumulates binary64 increments of 2⁻⁴⁰ or 2⁻³⁹, and a GPU
dispatch packs the resolved low bits into RGBA8 for CPU export. The test
compares every raw history and image byte with the CPU-only run, including
the second accumulated frame, a reset and a resize.

### Overlap independent passes

Set `GraphScheduleRequest::CanOverlap` before planning. Keep the same
placement, programs and frame inputs as the serial control. The planner
reserves simultaneous storage and checks aliases against dependency paths.
Changing the flag on an existing schedule invalidates that proof.

Call the same `GraphFrameRunner` methods on the device owner thread.
Each poll collects active passes, advances transfers, then scans the
stable plan order for ready work. There is one active pass slot per
executor. A pass needs every predecessor and its exact local versions.
A delayed upload holds back its readers while unrelated branches can
proceed. A join reads slots in authored use order regardless of which
branch finished first. Present also waits for every other pass to finish,
even when it has no data edge from an independent branch.

The runner starts a reusable Foundation worker on first admission of a
concurrent host kernel. `WorkerUnavailable` means no work was submitted.
Choose a native host with a worker or explicitly plan a serial run. The
kernel must finish without calling the runner, touching an RHI session,
or waiting for another pass. Give it immutable inputs and private writable
state. GPU encoding and completion polling stay on the owner thread.
Cancellation stops dispatch. Keep the context and all backing alive
through `Draining`, including while a running host kernel returns.

Read `GetIntervals()` by original pass index and `GetReport().PeakInFlight`
to inspect progress. Worker intervals bound callback execution. Queue
intervals include submission overhead, scheduling and observation latency.
Overlapping queue intervals establish concurrent requests only.

`ludus_graph_fork_device_tests` checks four frames of history against
serial execution with identical assignments. One case also runs a CPU-only
control. The second binds two independent GPU owners, which may share a
physical adapter. For a separate timing experiment run
`ludus_graph_transfer_device_tests "[.graph-fork-timing]" -s` on a host
with GPU timing enabled. The test requires a positive RHI frame sample
with both submission and observed retirement inside the independent host
kernel's interval. This establishes GPU execution during that invocation
without comparing clock origins. It does not measure simultaneous busy
cycles, prove a speedup or qualify two physical GPUs.

### Choose and replay a placement

Include `<ludus/graphics/renderer/graph_placement.hpp>` to opt in. Supply the
same topology, eligibility inventory, limits, inputs and hard pins as for
explicit planning. The search ignores `DefaultOwner`. Keep `CanOverlap` fixed
when comparing layouts. Only admit owners for which you can bind the selected
programs and storage.

```cpp
GraphPlacementCosts costs{};
costs.Identity = result.Identity;
costs.Passes = observations; // One GraphPassCosts row per original pass.
costs.Links[host][gpu] = upload;
costs.Links[gpu][host] = readback;
GraphPlacementReport report;
GraphSchedule schedule;
if (PlanAutomaticGraphSchedule(topology, result, request, costs, schedule, report) == false)
{
    return GetGraphPlanRepair(report.Failure.Error);
}
const GraphPlacementTrial& choice = report.Trials[report.Selected];
```

Use measurements for the same graph digest, workload, owner order and
sessions. Each pass row uses the executor ordinal as its column. For an
[identified GPU scope](graphics-debugging.md#scope-placement-and-pairing),
match the capture, plan, frame, generation and qualified pass first. For one
physical operation use `GetGraphPassCost(sample, scopeIdentity)`. Leave
unavailable observations missing. Never split a merged duration among
members. Host callback intervals measure execution. Mark GPU queue envelopes
and between-kernel transfer gaps as estimates because they include polling.

For each directed link provide a sample size in padded bytes and its time in
nanoseconds. The model scales that duration to each replica, rounds up to
whole nanoseconds and adds fixed latency and synchronization once. For GPU
pairs include both staged legs. Count any given overhead once. Supply
`QueueDelays` for initial owner backlogs. With no profile, pass an empty
`GraphPlacementCosts` and inspect `Missing` before relying on the selection.

The search intersects eligibility and pins across named groups and users of
owner-local storage. It prefers each owner in turn, then tries the fastest
groups, a spread across owners and stable permutations, up to 64 distinct
assignments. Every feasible single-owner control is included. Inspect
`SingleOwner`, the per-pass `Owners` and each trial's `Failure`. A truncated
search can miss a cheaper or feasible combination. If no trial succeeds,
check the rejection details, adjust the limits or pin a known layout and
preflight again. Failure preserves the previous schedule.

For concurrent execution the model advances one queue per owner in stable
topological order. Dependencies and queues gate start times. A transfer
reserves both endpoints at its first consumer and subsequent readers reuse
that copy. Serial execution also waits for the previous pass. The model
prefers fewer missing terms, then earlier completion, smaller summed owner
and staging peaks, fewer transferred bytes and finally the first trial.
Shared heaps remain hard admission limits. `Estimated` counts approximate
terms. `CriticalPath` excludes missing durations and unmodeled host work.
Compare the prediction with observations using
`ludus_graph_transfer_device_tests "[graph-placement]" -s`. The test reports
the selected estimate, observed kernel span and total wall time separately.
Timing varies with load and polling. No speedup is assumed.

After the frame retires, call
`ReplayGraphSchedule(topology, result, nextRequest, schedule, failure)`
with current imports and budgets. It rebuilds the fixed owners and checks
the order before replacing the schedule. A stale session or incompatible
pin requires a new selection. Replan explicitly between frames, then
rebind programs and copies for the accepted schedule.

### Control and inspect execution

Use `<ludus/graphics/renderer/graph_execution.hpp>` to inspect the same
request that drives a frame. Select the live CPU and GPU sessions in
`Allowed`, supply the frame, limits and pins in `Schedule`, and opt in to
`GraphPlacement::Automatic` with `Costs` when desired. The default
`GraphPlacement::Single` requires exactly one executor. An explicit
request uses the default owner for unpinned passes. All three modes check
the same admitted stages and versions before any submission.

```cpp
GraphExecutionRequest controls;
controls.Placement = GraphPlacement::Explicit;
controls.Allowed = allowed;
controls.Schedule = request;
controls.Schedule.CanOverlap = true;
GraphPlacementReport decisions;
GraphSchedule admitted;
if (PlanGraphExecution(plan, topology, controls, admitted, decisions) == false)
{
    return GetGraphPlanRepair(decisions.Failure.Error);
}
```

Stop here for validation, or bind the accepted schedule to
`GraphFrameRunner`. Call `WriteGraphExecution` with the topology, controls,
schedule, report, a writable byte view and an output length. Its JSON
lists targets in executor order, the configuration and plan identity,
ordered pass indices, hard assignments, direct waits, resident versions,
incoming copy sources, logical and allocated bytes, and staging charges.
The automatic report counts missing and estimated costs. A zero estimate
with missing observations makes no timing prediction.

For an exact replay, pin each exported pass to its owner, use explicit
placement and set `Expected` to the exported digest. Reopen the required
devices and supply matching inputs. The digest checks driver and adapter
identity, limits, frame revisions, placement, overlap and resource layout.
To advance an animation with new frame revisions use
`ReplayGraphSchedule` instead.

#### Run a trusted offscreen capture

The installed host capture and [World inspector](../development/editor-workspace.md#pause-the-world-graph-and-inspect-a-pixel)
use this planner through `GraphCapturePlacement`. Their native package
supplies host raster and scene kernels. A GPU can own an offscreen Export
of a supported image. The capture uploads the final bytes once per GPU
replica and reads the assigned buffer back in bounded slices for the file
or inspector. Concurrent mode permits independent device exports to
progress together after host rendering. A host-only run opens no GPU
session. For device shading, bind the admitted GPU programs and host
callbacks directly through the SDK frame runner.

Start with a trusted offscreen `secondary-ray-starter` and write this
request to `controls.json` outside the asset tree.

```json
{
  "placement": "explicit",
  "allowed": ["cpu", "gpu:0"],
  "schedule": "concurrent",
  "default": "cpu",
  "pins": [{"pass": "Main/output", "executor": "gpu:0"}]
}
```

List `cpu` first and each desired RHI adapter catalog index once. Select
`serial` to service one owner at a time. Choose `automatic` to search
without relaxing pins. Use `group` in place of `pass` for a co-located
group. For CPU only, keep just `cpu`, remove GPU pins and select `single`.
The original `--executor cpu` path remains available without planning.

```sh
ludus render-graph run starter/main.lushader.json inspection \
  --execution controls.json --validate-only --width 192 --height 128 \
  --sdk "$SDK" --compiler "$SLANGC" --trust-source
ludus render-graph run starter/main.lushader.json capture \
  --execution inspection/execution.json --width 192 --height 128 \
  --sdk "$SDK" --compiler "$SLANGC" --trust-source
```

Validation builds and authenticates the reviewed source in a private tree.
It writes only `execution.json` and exits before loading stage libraries
or submitting a frame. The second command freezes all assignments from
that file. It publishes the report and raw frames together on success.
A missing adapter or a changed digest rejects replay. Reconnect the
original device or edit the external request and validate a new plan.
A replay file never authorizes native code.

### Keep the first CPU delivery small

Preserve the [selected dependency graph](#pipeline-readiness-and-execution)
alongside its stable serial order. Within the frame instance, bind each live
pass to an executor and each logical input version to a local resource lease.
A single-device request can represent the binding once for the entire plan.
The CPU path needs no adapter discovery, GPU packages, inter-device copies or
multi-device scheduler. Existing GPU callers keep their selected owner.

| Milestone | What to preserve for later placement |
| --- | --- |
| [CPU2](https://github.com/The-Ludus-Project/Ludus/issues/4171) | Keep requirements, source mappings and artifact keys per live program and pass. Check all of them against the one selected CPU. |
| [CPU3](https://github.com/The-Ludus-Project/Ludus/issues/4172) | Separate logical resource versions from host addresses. Retain each binding through its last completed use. |
| [CPU6](https://github.com/The-Ludus-Project/Ludus/issues/4175) | Resolve one executor outside the asset. Preserve semantic edges, imported readiness, output ownership and a single frame commit. |

### Placement and admission

The graph planner resolves the caller's allowed executors against a frozen
inventory. Each GPU executor uses an [independent RHI owner](rhi-gdi.md#linked-adapters-and-multi-gpu-work).
Record enabled features, artifact target, memory limits, identity and generation.
Two owners can share a physical adapter and its failure domain. Distinguish them
from two GPUs. RHI retains sole responsibility for native handles, barriers,
queues, submission and completion within each GPU owner.

1. **Select a policy.** A single-device request pins every pass. Explicit placement
   maps stable invocation paths and pass IDs to allowed devices, with a named default
   for remaining passes. Reject stale, ambiguous or conflicting pins. Automatic
   placement is opt-in and respects hard pins. A request can choose a serial or
   concurrent schedule independently of placement.
2. **Find eligible executors.** Enforce configuration-wide constraints first.
   For each live pass, including built-ins, check its reachable operations, exact
   precision, limits and compatible trusted artifacts on each candidate. A CPU
   cannot supply FP64 to a shader executing on a GPU. A CPU can run the entire
   FP64 pass if allowed. A required hardware query still needs a capable executor.
   A raster pass stays intact. Co-locate users of non-transferable resources or
   reject the assignment. Pin presentation to the surface owner.
3. **Validate the entire assignment.** Insert transfers and waits for versioned
   inputs. Preserve explicit order, side effects, read/write hazards and imported
   readiness. A stable ordinal breaks ties without creating a dependency. Check
   cycles, routes, pitches, layouts, staging capacity and peak live storage on
   each owner and shared heap, including simultaneous copies and history.
   Before submitting any work, reject infeasible plans with the configuration,
   pass or edge, requested owner, unmet condition and a repair. Never silently
   widen the allowed set, change precision or discard work.
4. **Freeze and inspect.** For automatic placement compare a bounded set of legal
   assignments, including single-device controls. Estimate the critical path with
   queue waits, computation, transfer latency and bytes, and synchronization.
   Report unknown costs and use a stable tie break. Record reasons, routes, planned
   bytes and joins. Key the schedule by graph and artifact digests, policy, device
   profiles, topology and resource compatibility. Replay fixes assignments and
   order, then revalidates current generations, imports and budgets. A changed
   inventory invalidates the binding. Replan only at an explicit frame boundary.

### Copies, overlap and failure

Each write produces one logical version. Track its producer, range, resident
copies by owner and generation, pending completions and outstanding readers.
Reuse a ready copy for fan-out. An overwrite creates a new version even when
storage can later be reused. Freeze the frame's view, settings, scene and
history reads across all executors. Retain backing until every reader and
outbound copy finishes. Respect the existing transient pool and export rules.

A CPU-to-GPU edge uploads. A GPU-to-CPU edge waits for readback. Between GPUs,
start with bounded host staging through both operations. Validate the declared
representation and repack rows or fields without losing information. Reject a
format or opaque resource with no legal route. A destination becomes readable
only after its own completion. Never share handles or compare completion ordinals
across owners. Shared memory or peer copies need separate qualification.

For example, consider an optical graph with independent ray branches.
The following is one possible execution request for that graph.

| Pass | Placement | Inputs that must be ready |
| --- | --- | --- |
| Visibility | GPU A | Frozen scene and camera |
| Direct rays | GPU A | Local visibility and depth |
| Secondary rays | GPU B | Visibility and depth copied from A, local scene bindings |
| FP64 diffraction | CPU | Readbacks of both ray outputs |
| Accumulation and presentation | GPU A | Uploaded diffraction result and committed local history |

The serial control runs the same placements and copies in topological order.
The concurrent schedule may overlap direct rays with the transfer to B and
then with secondary rays. Each branch can start its readback independently.
Diffraction waits for both. Release work from completion notifications without
blocking workers needed for progress. Keep merge order stable. Restrict overlap
when storage leases or hazards require serialization.

Keep history on its chosen owner across frames. Changing ownership requires an
admitted migration or an explicit reset. On cancellation or loss, stop releasing
work, drain or retire submitted operations under each owner's loss rules, and
ignore stale callbacks. Publish outputs and next history together only on success.
Keep the last drawable where still valid and report lost history explicitly.
Retry requires a new admitted request.

### Qualification

Compare serial and concurrent runs of the same placement against each eligible
single-device control. Check exact identity data, declared floating-point
tolerances, edge masks, history and final images. Exercise late transfers,
unavailable devices, cancellation and loss. Record the plan, actual device
identities, raw outputs, transferred bytes, peak memory, end-to-end latency,
throughput and measured overlap. Concurrent submission alone cannot prove
overlap. Qualify CPU plus one GPU and CPU plus two distinct GPUs separately in
the [coverage ledger](../development/gpu-coverage-ledger.md). Synthetic owners
exercise scheduling without establishing hardware coverage.

This milestone distributes whole passes and co-located groups. Splitting one
dispatch, alternating frames and linked-adapter APIs remain separate decisions.

#### Reproduce the optical comparison

Build `ludus_graph_transfer_device_tests` and `ludus_render_graph_cpu_parity_tests`
in the native test preset. From its build directory, run

```sh
ctest -V -R '^ludus_(graph_(transfer_device|frame_device|fork_device|qualification)_tests|render_graph_cpu_parity_(host|starter))$'
modules/graphics/renderer/ludus_graph_transfer_device_tests "[graph-qualification]" --reporter compact -s
```

The second command prints device identities, feature flags, transfer
and storage counters and nanosecond intervals. Use the executable in the
configuration directory on multi-configuration builds. The test uses the
default device first. For a second owner it prefers a different integrated
or discrete adapter with the backend baseline. Check both actual identities
and kinds. Only `GraphAdapterRelation::Distinct` establishes a physical pair.
Two sessions sharing the Apple M5 exercise host staging on one adapter.

The fixture places 64 receivers 1/4096 m apart, 64 m from two coherent
apertures at ±1/256 m. The wavelength is 550 nm. Each ray computes the squared transverse offset in integer
spacing units. The join takes the difference of binary64 path lengths
and computes the normalized interference power. The independent check
divides the difference of squared lengths by the sum of lengths to avoid
cancellation. The absolute power bound is 10⁻⁶. Narrowing the paths to
binary32 must introduce an error greater than 0.5 somewhere in the row.

| Pass | CPU control | One GPU owner | Two GPU owners |
| --- | --- | --- | --- |
| Place apertures and trace the left ray | CPU | A | A |
| Trace the right ray | CPU | CPU | B |
| Combine paths and accumulate history | CPU | CPU | CPU |
| Encode grayscale | CPU | A | A |
| Export RGBA8 | CPU | CPU | CPU |

With one GPU owner, read back the right aperture, left ray and final
image and upload the intensity. With two, stage the right aperture from
A to B through the host, read back both rays and the final image and
upload the intensity to A. Each row is 256 bytes. The A-to-B route counts
once in logical bytes and twice in staged bytes. The CPU control has no
transfers. A GPU pin for the join must fail preflight. Metal lacks shader
binary64 and this fixture supplies only a host artifact for that pass.

Replay each placement before execution. Require identical ray terms,
power, binary64 history and final bytes on four frames, then cancel a
fifth attempt and verify that frame four remains published. For GPU
placements cancellation starts after the first submission. The CPU control
cancels before dispatch. These rows have no raster edge exceptions.

For the unchanged starter, use the [single-device raster bounds](../modules/graphics/render-graph-cpu.md#bounds-and-edge-rules)
and the [offscreen capture](#run-a-trusted-offscreen-capture) above.
Run two frames at 192 × 128 with `--executor cpu`, serial and concurrent
output placement and a replay of the concurrent report. Compare all three
`.raw` files in each frame byte for byte. When a second adapter is present,
add its catalog index to `allowed` and pin `Main/visibilityOutput` there.
This capture exercises export placement. The optical fixture runs the
compute passes on the assigned devices.

Measure from `Begin` through commit with programs and backing prepared.
Divide committed frames by their total duration for throughput. The
reported critical path sums the aperture, diffraction and image intervals
with both rays in serial mode or the longer ray in concurrent mode.
Transfers, dispatch gaps and publication contribute to wall time.
The intersection of the ray intervals measures host-observed overlap.
Use the [separate timing experiment](#overlap-independent-passes) to verify device
execution during host work. Per-owner budget peaks include staging charges.
The RHI reports storage-epoch high-water marks for host metadata and
logical resources. Neither figure measures physical VRAM.

On one [physical Apple M5](https://github.com/The-Ludus-Project/Ludus/issues/4188#issuecomment-8235653044),
the largest absolute power error was 3.11443 × 10⁻⁸ across all
placements. The binary32 control missed by 0.9985. CPU-only execution
was fastest on this small row. In 15 warm frames the one-GPU concurrent
schedule had two overlapping ray intervals, at most 1.083 µs. Two
sessions on the same adapter had none. The shared host showed substantial
scheduling delays. Use the linked per-pass and end-to-end measurements
to check accounting. A throughput claim for a full diffraction workload
requires running that workload on the intended devices. The
[coverage ledger](../development/gpu-coverage-ledger.md#ledger) tracks
the remaining physical pairs.

## Owners and representations

| Owner | Responsibility | Boundary |
| --- | --- | --- |
| Project documents / editor core | Graph, schema and technique sources; stable IDs, versions, selection, undo and explicit save | Qt/browser panels project this data; widget state never defines rendering semantics |
| Offline authoring tools | Graph validation/lowering, schema generation, shader cooking, dependency keys and reports | Shared CLI and editor job path; no engine dependency on the GUI or compiler |
| Renderer | Immutable view/scene extraction, draw-item routing, material technique selection and coverage diagnostics | Receives typed values and leases; does not depend on GameplayWorld |
| GDI services / current RHI graph seam | Plan instantiation, imported resources, bounded uploads, pipeline requests and transient reuse | Use current implemented seams first; do not introduce a second handle/state registry |
| RHI/backend | Pipeline creation, bindings, actual resource state, barriers, command submission and completion | One authoritative submission/lifetime implementation |
| GameHost / reload coordinator | Version admission and frame-boundary activation | No callbacks or pointers into unloadable game code in persistent plans |

Keep four explicit representations: authored document, validated/lowered graph,
cooked package and frame instance. They have different lifetimes. A text editor
and the visual editor modify the same bounded, versioned source format; generated
headers, target shaders, caches and reports are build products, not parallel
authored truth. Start with canonical JSON records and stable IDs, using the
existing parsing/configuration owners; file extensions and SDK API spellings are
implementation decisions. Reject unknown schema versions rather than guess.

The lowering representation needs only typed tables, graph edges, pass records,
configuration IDs and source mappings. Use concrete functions and Ludus-owned
containers with explicit allocation/status contracts. Do not create a universal
runtime interpreter, a polymorphic object per shader instruction, or a public
pass class per effect. Bound nodes, ports, nesting, expansion, resources, source
sizes and build jobs before admitting a document.

## World and scene graph bindings

**WB1 to WB5 implemented.** The native Editor job and installed project tools share
the [binding resolver and file format](../development/render-graph-authoring.md#resolve-a-world-or-scene-graph).
The Editor [authors and repairs bindings](../development/render-graph-authoring.md#bind-a-graph-to-worlds-and-scenes),
the [native viewport](../development/render-graph-authoring.md#choose-a-bound-viewport-graph)
uses the resolved choices, [cooking](../development/render-graph-authoring.md#cook-bound-graph-choices)
packages them and the macOS first-person player
[plays each World with its bound graph](playable-world-workflow.md#play-a-world-with-its-bound-render-graph).
An author wants the title screen to run the Menu graph, the gallery to start
with Main and either World to use a shared illustration graph. A new World
must never pick Menu just because its package sorts first.

Without bindings the [native viewport](editor-gui-systems.md#project-graph-owns-native-world-output)
opens a [project graph](../development/render-graph-authoring.md#start-customizing-the-renderer).
Discovery prefers `graphs/Main/main.lurender.json`, then the first named package,
then the engine default. The [first-person player](playable-world-workflow.md)
currently supports Engine Raster. Saving a binding changes the native viewport selection.

### One project owns the assignments

Store an optional, versioned `ludus.rendering.json` beside `ludus.project.json`.
One project edit can move a graph from shared use to two specific Worlds. Keep
the graph package reusable and the project descriptor, launch file, World and
scene readers compatible. Source control carries the assignments across machines.
A workspace layout, recent document or local camera bookmark cannot grant access.

A target is a project-relative World (`.world.json`) or a project-local
[scene source](scene-source-format.md) (`.luscene.json`) selected directly by
a project rendering tool. The **outermost target** decides. Importing a scene
into a World, instancing a mesh or streaming a cell never changes the World's
graph. Two Worlds can therefore import the same scene and draw it differently.
A direct scene binding does not make that source playable. Loose files outside
a project and custom applications that supply their own renderer are out of scope.

Version 1 example. Each short name in `graphs` identifies one root
within this project. Each default names a root and its exact configuration.

```json
{
  "version": 1,
  "graphs": {
    "main": "graphs/Main/main.lurender.json",
    "menu": "graphs/Menu/main.lurender.json",
    "ink": "graphs/Illustration/main.lurender.json"
  },
  "shared": {
    "allowed": ["main"],
    "default": { "graph": "main", "configuration": "Default" }
  },
  "targets": [
    {
      "world": "assets/title.world.json",
      "allowed": ["menu", "ink"],
      "default": { "graph": "menu", "configuration": "Flat" }
    },
    {
      "world": "assets/gallery.world.json",
      "allowed": ["main", "ink"],
      "default": { "graph": "main", "configuration": "Default" }
    },
    {
      "scene": "assets/study.luscene.json",
      "allowed": ["ink"],
      "default": { "graph": "ink", "configuration": "Outline" }
    }
  ]
}
```

| Open or render | Starts with | Other selectable roots |
| --- | --- | --- |
| Title World | Menu / Flat | Illustration |
| Gallery World with Study imported | Main / Default | Illustration |
| Study as the direct project target | Illustration / Outline | None |
| A new World or unlisted scene | Main / Default | None |

### Resolve a choice

1. With **no file**, preserve today's discovery, editor state and launch behavior.
   With a file, use only its declared roots. Unassigned graphs remain editable.
   A malformed or unreadable file is an error. Never retry legacy discovery
   after a validation failure.
2. Resolve the requested target by kind and canonical project-relative path.
   An exact row **replaces** the shared choices. An unlisted target inherits
   `shared`. To make a graph exclusive, omit it from `shared` and include it
   only in its intended rows. Directory order and the graph's file name confer
   no priority.
3. On entry use the effective default. An explicit request must select a member
   of that same set. When switching roots without naming a configuration, use
   the binding's default for its default root and the package's declared default
   for another root. Admit only configurations the root exposes. Version 1
   restricts entire roots. Selecting a default configuration leaves the root's
   other legal configurations selectable.
4. Check the selected configuration's existing target, capability and scene
   contracts. Membership alone cannot guarantee a graph draws every World
   feature. Retain [World feature reporting](../development/render-graph-scene-shaders.md#world-features)
   and existing configuration rules. Explain an unavailable choice and offer
   eligible alternatives. Never silently choose a different root.

Reserve `engine:raster` as a built-in choice with configuration `Default`.
It needs no project source entry and must appear in the effective set to be
a normal selection. Imported libraries, nested graphs and shader manifests
remain dependencies. They cannot serve as alternate entry points. This controls
project rendering choices, not access to source files.

The project tools own the schema, bounds and resolution rules. Require exactly
one target kind per row, unique targets, unique graph keys and roots, nonempty
duplicate-free lists and a valid default in each list. Reject duplicate JSON
keys, unknown fields or versions, absolute paths, dot segments, escaping links
and ambiguous aliases including case collisions. Use portable `/` paths and
the graph format's configuration IDs. Bound file size, counts and strings
before allocation. Validate referenced files and configurations before use.
Report the field, target, bad value and repair. Preserve the last valid revision
on failure and block publication from the invalid draft. Native and installed
tools must agree on a common set of valid and invalid fixtures.

### Bind from either end

**WB2 implemented.** The Editor workflow is in
[Bind a graph to Worlds and scenes](../development/render-graph-authoring.md#bind-a-graph-to-worlds-and-scenes).
Supported removals and configuration renames stop with a repair instead of
updating references. Missing files are shown with **Rebind** repairs. Play
and World Release use the saved result.

1. From **World → Render Graphs** choose **Customize for this World**.
   Start with a copy of the shared choices. Add an existing project root,
   choose its starting configuration and select **Make Default**. The same
   controls in **Project Settings → Render graph bindings** accept a World or
   direct scene.
2. From the root canvas context menu choose **Bind to World or Scene…**.
   Show where the graph is already available, including through inheritance.
   **Only selected targets** removes it from shared and all other lists.
   Preview which targets lose access or need a replacement default. Require
   replacements for empty lists or removed defaults before applying.
3. Review the effective result, undo or redo the whole assignment, then save
   Project Settings. **Use shared choices** removes a target row. Show newly
   admitted choices as well as removals. Opening a graph for editing never
   changes the saved binding.

Both routes use one Project Settings edit with Properties hidden or visible.
On first setup propose the current project roots as shared, with the current
discovery default. Show how Play would change and offer Engine Raster.
Only explicit save writes the file. New graph packages and copies start
unassigned after setup. A duplicated World inherits shared choices unless
the author explicitly copies its row.

Use a stable project graph key across package moves. For supported moves,
renames and removals, update affected references atomically or stop before
changing files and offer **Rebind…**. Include configuration renames and
external edits. A missing bound World must be repaired or explicitly removed,
so an external move cannot silently turn it into an inherited World. Preserve
dirty drafts on conflict. Confirm changes to authored data with the affected
targets listed and Cancel selected. Keep the cause and repair where the action
started, including modal Details. Clear the error after successful repair.

### Present, play and package

The native viewport uses the resolver, the cook (WB4) is implemented and Play and
World Release honour the bindings (WB5) on the macOS Metal player.

**Viewport.** Keep source editing independent of activation. List only eligible
roots for the active target. A request from Build & Preview, Live Preview,
workspace restore or capture goes through the same check. A temporary switch
lasts only for the current target session. Revalidate it on a binding change
and reset to the authored default on re-entry. **Force raster** remains a
labelled editor diagnostic. It cannot change the binding or supply a disallowed
graph to Play, capture or export.

Prepare a candidate from the target identity and revision, camera, binding
revision, root, configuration and graph generation. Publish the matching
extraction and graph together at a frame boundary when Ready. While pending
or failed, label the last complete image with its actual source and report the
requested pair separately. Never feed the next World's data to the previous
restricted graph. With no prior image, show preparation or repair status.
Discard late completions, reset incompatible history even when Worlds share a
root and retire GPU resources only after outstanding reads and submissions
complete. Retry after repair without losing the camera or accepted draft.

**Play.** Resolve the [Starting World](playable-world-workflow.md) for ordinary
Play and the explicitly requested World for Play This World. Use saved bindings
for both. A bound project takes its default from the effective row. The legacy
`ludus.start.json` renderer field cannot override it. Until a player supports
the selected graph, stop before launch and explain which profile is missing.
Offer an explicit one-run Engine Raster choice only if allowed, or open the
binding for repair. A running player checks every switch against the destination
World, commits the pair together and keeps the old pair on failure.

WB5 implements this for the macOS Metal first-person player. Play cooks the
World's single admitted choice for `metal` and runs the player's
`--check-bound-graph` admission before the window opens. Each World owns its
renderer, so a doorway prepares the destination's graph, extraction, camera
and history together and swaps them at a frame boundary only when its first
frame succeeds. A shared root still starts with fresh history. The player
admits only cooked graphs with Engine Raster's CPU interface; another
interface is reported as an unavailable choice. See
[Play a World with its bound render graph](playable-world-workflow.md#play-a-world-with-its-bound-render-graph).

**Cook.** Freeze the policy revision, targets, choices, exact sources and build
profile. A full export includes the reachable choices for its included targets.
A single-output job such as [Play on Device](playable-world-workflow.md)
checks the requested or presented pair and emits only that choice. Reject stale
or unsupported inputs before replacing a good package. Preserve the existing
graph compiler's imports, configuration and shader dependency closure.

Write a deterministic versioned table of target IDs, admitted root and
configuration IDs, defaults and artifact references. A single-choice package
uses that choice as its local default. Share identical cooked artifacts by
build identity without merging permissions. The Qt-free player validates table
references and membership before activation, even when another World shipped
the requested bytes. It needs no editor state, source paths or shader compiler.

The [cook command](../development/render-graph-authoring.md#cook-bound-graph-choices)
implements this boundary. It addresses each runtime by the SHA-256 of its
bytes and records each root's generation and source digests in the table.
It reports the targets whose choices changed since the previous package.
Its verifier performs the membership check a player needs. Play on Device admits its
root and configuration through the bindings and records their revision.
Legacy projects keep discovery, and Engine Raster choices carry no artifact.

### Delivery and acceptance

Use a redistributable project with the four cases above. Give each root a
distinct observable output. Compare resolved identities and actual images
after a clean reopen and after moving the installed build away from its sources.
Test a denied request for Menu in Gallery even when both packages are present.

| Work item | Evidence |
| --- | --- |
| [WB1 · Project resolver](https://github.com/The-Ludus-Project/Ludus/issues/3881) | Legacy projects, the selection matrix, invalid records and deterministic round trips in native and installed tools |
| [WB2 · Editor authoring](https://github.com/The-Ludus-Project/Ludus/issues/3882) | Bind from both surfaces with Properties hidden, restrict a shared graph, undo, repair and reopen |
| [WB3 · Preview](https://github.com/The-Ludus-Project/Ludus/issues/3883) | Rapid Title → Gallery → Title, delayed and failed builds, retry, live edits, navigation and resize |
| [WB4 · Cooking](https://github.com/The-Ludus-Project/Ludus/issues/3884) | Clean and incremental packages agree, shared artifacts retain separate permissions, failed cooks preserve prior output |
| [WB5 · Play and runtime](https://github.com/The-Ludus-Project/Ludus/issues/3885) | Hosted and relocated players agree on startup, transitions, rejection and recovery with an authored raster graph |

WB2, WB3 and WB4 can proceed independently after WB1. WB5 consumes WB4's
table. Record GPU evidence per backend and capability in the
[coverage ledger](../development/gpu-coverage-ledger.md).

## World Data inputs

**Designed in [#4201](https://github.com/The-Ludus-Project/Ludus/issues/4201).
The [delivery table](#world-data-delivery) lists what is available.**
A World Data declaration selects entities, maps fields to one typed value
or a bounded array, and supplies a read-only version to named graph inputs.
[Send tagged knife edges to LUSL](rendering-workflows.md#send-tagged-knife-edges-to-lusl)
walks through the first consumer. A spinning knife keeps its query membership
while changing its record. An unrelated camera edit changes neither.

Reuse [graph assignments](#world-and-scene-graph-bindings),
[variable scheduling](#dependency-tracking),
[staged writes](../development/render-graph-authoring.md#stage-script-writes-and-optional-gpu-work)
and [named buffer access](../development/render-graph-ray-passes.md#access-an-ordered-buffer-by-port-name).
WD1 resolves queries and WD2 [packs typed host rows](../development/render-graph-world-data.md#pack-world-data-from-typed-host-values).
WD3 [refreshes host records](../development/render-graph-world-data.md#refresh-world-data-after-world-transforms)
from committed changes. WD11 [expands one entity into several elements](../development/render-graph-world-data.md#expand-entities-into-elements)
before packing. WD4 [publishes the records to the GPU](../development/render-graph-world-data.md#publish-world-data-across-frames-in-flight)
across frames in flight. WD5 [binds published records to named inputs](../development/render-graph-world-data.md#publish-world-data-to-a-named-graph-input).
WD6 [maps World fields and inspects live records in the Editor](../development/render-graph-world-data.md#map-world-fields-in-the-editor).
A host can [bind a snapshot by name](../development/render-graph-world-data.md#bind-a-snapshot-by-name).
A resource grant authorizes access. A variable can name a revision, but it
cannot carry an RHI handle into project code.

### Resolve a World query

WD1 provides selection in the [World Query window](../development/editor-workspace.md#create-a-project-tag-and-inspect-matches)
and through `Ludus::ContentIdentity`. `Ludus::WorldData` schedules extraction for
one record per match, or for the elements that a provider extracts from each match.
`Ludus::WorldDataPublication` uploads the records.

Include `<ludus/content/identity_records/world_query.h>` and use
`ludus::content::identity_records::ResolveWorldQuery`. Supply borrowed
`foundation::parsing::JsonValue` roots for the active validated World and
its matching effective schema. For each project tag, include a component
definition with its stable `id` and an empty `properties` array. The Editor
performs this extension when it loads the project. Keep all JSON documents
alive during the call. The result owns its keys and revisions.

| WorldQuery source | Binding |
| --- | --- |
| `Component` | Set `Component` to a declared component ID. Each entity carrying it is a candidate. |
| `Entities` | Set `Bindings` to a JSON array of scoped IDs for version 1 or UUIDs for version 2. |
| `Collection` | Set `Collection` to a name and `Bindings` to an object such as `{"cast":["left","right"]}`. |

For explicit and collection bindings, supplying `Component` requires that
type on every target. The optional `Tag` predicate tests for a zero-field
component. `Enabled` filters a boolean `enabled` property. `Kind` filters
a declared enum choice in `kind` or, if absent, `shape`. Unknown definitions
fail even for empty lists. Repeated keys collapse into one match, ordered
by key bytes. A successful array can be empty. Set a positive `Capacity`
or request `ExactlyOne`. On error the caller retains the previous result
and receives an `IdentityRecordError` with a repair.

Compare `MembershipRevision` within one World and query. Compare each
`FieldRevision` by stable key. These are content digests, so undoing an
edit can recover the original revision. A field digest covers the selected
component, transform and inherited scene placement inputs. A tag-only
query therefore tracks pose. A display rename or an unrelated camera edit
does not affect membership. Changes to object field order may conservatively
invalidate a field digest. The window displays shortened digests for inspection.
Use the full digests for comparisons.

### Select, project and bind

| Owner | Contract |
| --- | --- |
| Project | Save a versioned declaration with stable ID, selection, cardinality, mapped fields, producer, scope, triggers and budgets. Resolve explicit entity assignments per target using the existing binding resolver. Keep World IDs out of reusable graph packages. |
| World | Own component schemas, tag membership, object identities, source revisions and the resolved transforms used by visibility. Keep templates independent of project tag names. |
| Graph package | Declare a named read port, shared record type, capacity bound and permitted access. Check compatibility at Apply and cook. Two graphs can read the same compatible publication. |
| Renderer and RHI | Own device placement, imports, transfers, barriers, bindings and completion. Retain one resource lifetime ledger. |

Use the same compiled plan in preview, Play and installed consumers. Extend
the saved contract explicitly. Loading older projects without declarations
adds no producer or transfer. Preview upgrades and incompatible binding changes
before saving. Keep saved and live versions intact on failure.

### World Data extraction pipeline

One matching entity need not mean one shader record. The knife uses
**Read Component**. A double-slit screen uses **Enumerate Boundaries**
and yields four lines. The same typed port can consume either result.
Compile these six operations into one plan. They describe data dependencies
and need no separate GPU pass or intermediate buffer per step.

`WorldDataSession` runs all six for host records. Providers implement
`WorldElementProvider`. `WorldBoundaryProvider` in `Ludus::WorldBoundaries`
enumerates the [boundaries of evaluated screens](../development/render-graph-world-data.md#enumerate-the-boundaries-of-a-screen).
The Editor controls below are [#4207](https://github.com/The-Ludus-Project/Ludus/issues/4207).

1. **Select** entities by component predicate, collection or explicit list.
   Resolve stable IDs and deduplicate instances. A zero-field tag tests
   membership only. Reject a missing explicit reference with **Rebind**.
2. **Extract** zero or more elements per source. A provider declares its
   supported operations, input geometry, output schema, coordinate space,
   ordering, revision sources and expansion bound. List compatible choices
   in the Editor. Read the evaluated surface after Boolean operations.
   A missing enumeration capability is an error even if no rows are returned.
3. **Transform** positions and directions into the requested space once.
   Apply the resolved parent pose to local geometry. Translation affects
   points only. Preserve unit directions and orientation, and reject
   unsupported transforms. Pass world-space properties through unchanged.
4. **Filter** elements by their typed properties or a saved subset. Entity
   selection happens before expansion. Element filtering cannot edit
   visibility. If complete coverage is required, reject unsupported domains
   or missing contributions. Mark intentional omissions for partial coverage.
5. **Pack** each retained element into a built-in or project record. Map
   element fields, declared source properties and constants. Check units,
   spaces, explicit precision conversions and exactly one assignment per
   destination. Use target reflection for types, offsets, stride and layout
   identity. Generate one authoritative declaration from a visual layout.
   Write fields explicitly, initialize padding and test sentinel values
   through shader loads. Never infer compatibility from host size or names.
6. **Publish** one immutable version with element type, active count,
   capacity, packed storage and source identities.
   [`GetActiveCount()`](#bind-a-named-read-only-input) travels with the binding. `GetCount()` remains allocated
   capacity. Bound loops and checked loads by the active range. For an empty
   set, bind a valid empty view with zero active elements. Reject overflow
   without truncation and offer to narrow the selection or explicitly raise
   the bound. Expose identity separately for checked geometry queries.

Check expansion work and temporary storage **before** filtering, then
check the retained count and total packed bytes before allocation. Apply
exactly-one cardinality to the final rows. Offer a picker if that contract
receives zero or many. A compatible empty array is a successful publication.

#### Keep identity across expansion

Order by stable source identity, then the provider's deterministic local
order. Carry the source instance and provider element key through filtering
and compaction. Resolve an active row to that pair in the frozen scene
generation. Never persist an array offset as identity. For example, hiding
the first of four lines shifts the other three rows. Rebuild the affected
indices together with the records. Do the same if the count stays four but
one owner changes. A removed or ambiguously merged saved element needs
**Rebind**. An outdated generation fails the checked lookup.

Track query membership, local expansion, pose and predicate revisions
separately. A count edit invalidates expansion without a membership change.
Rigid motion can reuse local elements but must refresh world-space filters
and mapped values. A filter edit can reuse the transformed set. Declare
every field read by a custom operation. If the provider exposes only a
coarse revision, reevaluate conservatively.

The host session keeps one cache entry per matched entity. Each part names
the inputs that it was derived from, so a failed or dropped extraction leaves
nothing to undo.

| Part | Reused while | Repeated by |
| --- | --- | --- |
| Inspection | No committed change reaches the source or an entity it derives from | An edit to a component that the operation declares, a moved dependency, or any entity added or removed |
| Local elements | The provider returns the same revision | A new revision |
| Placed elements | The local elements and the resolved pose are the same | Motion of the source or an ancestor |
| Kept elements | The placed elements and the filter are the same | New elements, motion or a replaced declaration |

A row is identified by its entity and element key. Rows of an unaffected source
are copied from the published version, even when they shift.

#### Identify a boundary of an evaluated screen

One evaluation of a screen yields both its visibility mask and its boundary list.
Each boundary carries three identities with different lifetimes:

| Identity | Made from | Lifetime |
| --- | --- | --- |
| Element key | The generating operand's node ID, its side and the enclosing array copies | Survives motion, spacing, width, another root and an added Boolean operation |
| Boundary index | Position in the evaluated mask | One evaluation. It matches the edge that a visibility query excludes |
| Row | Position after filtering and compaction | One published version |

Operand sides that end at the same line share one boundary, whose key combines
theirs. A saved key of a single side then resolves to **Ambiguous** instead of
picking the merged line. A seam covered by another operand has no boundary, so
it is never listed. A resolved owner also names the evaluation it was read from,
and a lookup after the next evaluation reports it as stale.

Show **Matched entities → Extracted elements → Active records → Capacity**
and explain any reduction. Keep a **Locate** path from a packed row to the
source and generating element. Compare incremental results with a full
rebuild after a reorder, empty result, error and recovery.

Use the existing named view over structured storage or packed words according
to the compiled profile. A compatible resident scene table can instead supply
a checked index view for the same generation. Share only identical selections,
mappings, versions and compatible placements. Account for copies across
devices in the [execution plan](#heterogeneous-multi-device-execution).

#### Publish related projections together

A consumer can require several outputs of one evaluated source. The
[finite screen provider](../development/render-graph-world-data.md#publish-finite-segments-and-corners)
implements this contract for host sessions. For the
[rectangular aperture](rendering-workflows.md#send-a-rectangular-aperture-from-csg-to-lusl)
select the screen once logically. Share its immutable
[boundary topology](rendering-algorithms.md#boundary-topology-for-rectangular-openings)
between two extraction operations. **Enumerate Boundaries** supplies
finite segments. **Enumerate Corners** visits turning vertices once each.
Deduplicate evaluation by source and revision even when the canvas shows
two nodes. Each projection owns its filter, layout, count, capacity and
row-to-element map. A corner retains both incident directions when one
edge is filtered out. Never zip the arrays by row.

Use self-contained records first. Projects can omit unused fields.
A future indexed projection would need explicit vertex and segment tables,
checked remapping for retained references and a policy for removed targets.
Stable source keys remain independent of storage in either representation.

| Changed input | Work before the next compatible publication |
| --- | --- |
| Sensor or light only | Refresh the measurement inputs. Reuse both geometry arrays. |
| Rigid screen pose | Reuse local topology. Transform points, directions and normals once, rerun affected predicates and refresh visibility. |
| Cutter dimensions, pose or Boolean order | Reevaluate the region and incidence. Refresh both projections and their ownership even if counts stay fixed. |
| Edge subset only | Repack that selection. Reuse compatible corner and scene data. Mark any incomplete coverage. |

Stage the scene, required arrays, counts and ownership maps against one
source snapshot. Validate bounds, layouts and upload readiness for the
whole set before exposing it to a pass. Reuse unchanged storage with
checked revision dependencies. A late or failed corner upload must never
pair new edges with old corners. Retain the last complete view with its
revision and report the pending or failed replacement. A frozen capture
keeps its original bindings until its last reader finishes.

### Bind a named read-only input

**Implemented by WD5.** The package declares an external input, and the host
[publishes its records](../development/render-graph-world-data.md#publish-world-data-to-a-named-graph-input).
A `RenderGraphExternalInput` owns a host upload or shares an immutable snapshot.
The renderer defines the read-only `RenderGraphExternalInputSnapshot` interface.
The runtime implements it in `WorldDataSnapshot`, keeping extraction, patching
and coherent multi-input publication outside the renderer.

One storage buffer holds a 16-byte header and the packed records. The header is
`ExternalInputHeader`: active count, capacity and the revision's two words.
Keeping the count in the same buffer means a frame can never pair new records
with an old count. The generated view clamps the count to the declared capacity
and compares every index with it. Shaders that name the binding directly fail to
build, because that would skip the comparison.

Two compute slots, 18 and 19, hold the inputs of a pass. They are read-only in
the shader, the binding layout and the graph plan. The plan marks the resource as
imported, so the graph never allocates, clears or versions it. Passes with a
different number of inputs use separate kernels.

| Checked at | What |
| --- | --- |
| Apply and cook | Declaration version, World Data record, read-only port, compute invocation, inputs per pass and per configuration, WebGPU storage limit |
| Package load | Table bounds, a layout digest for each cooked kernel target, unique names, no unread row or slot gap |
| `Publish` | Whole records, active count, buffer range, nonzero revision |
| `Import` | Snapshot owner, nonzero stream version and activation, layout bounds, allocation covering the header and active rows, device storage limit and readiness |
| `SetExternalInput` | Device, target, layout digest, capacity, expected revision, storage readiness |
| `Update` | Every declared input has a publication before any pass is recorded |

The digest covers the contract version, record type, stride and fields for one
shader target. It leaves out the Buffer's name, the header path and the capacity,
so graphs that name the input differently can share a publication. Capacity is
compared separately. The host interface identity also leaves external inputs out:
a running host can accept a graph with a new input and learn from the rejection
which publication it needs.

Graphs and hosts share ownership of a publication. An accepted `Update` retains
the publications it prepared, and the RHI retires the buffer after the last
submission that read it completes. The activation keeps publications by name and
layout, so a hot-reloaded graph receives the current records without a new
upload.

An import retains the snapshot and binds its actual byte range. A buffer can be
shorter than its declared capacity because generated loads check the active count.
For a work-item pass, a change of buffer, stream version or World activation
replaces the binding. Otherwise the graph adopts the new snapshot owner and
reuses the binding. Releasing the last owner lets the publisher consider the
buffer for later patches once the RHI reports it free.

### Schedule construction and updates

Default to **World** (the existing `Target` activation), **Inputs Changed**
and automatic dependencies. Use [the narrowest scope](#scope-and-lifetime)
covering all consumers. Share World records across views and graphs using
a target-owned producer. A graph instance owns its binding. Re-entering a
World creates a fresh activation. Keep preview, Play and captures isolated.

Compile predicates, watches, layout and reverse dependencies on Apply or
cook. Run first extraction before admitting the first dependent render.
At [presentation](frame-update.md#presentation-and-rendering), coalesce
committed edits and completed ticks, resolve parent and interpolated transforms
once, then evaluate affected producers before render admission. Use the same
presented pose for visibility. A paused view uses the inspected tick. Only a
producer reading time watches a clock. Simulation-driven motion already
changes its transform.

| Change | Selection and extraction | Upload or reuse |
| --- | --- | --- |
| Static frame, other view, camera orbit, viewport resize | Skip a clean World query. A view-sized texture can separately watch extent. | Reuse the published version. |
| Move a knife or its parent | Reevaluate affected world-space fields. Retest membership only for predicates reading those fields. | Compare packed values and mark changed rows. |
| Add or remove a tag, change shape, duplicate, delete or undo | Update membership, moved rows and identities. Preserve unaffected records. | Publish changed data, remap and count together, including the last removal. |
| Move the sensor or light | Update those inputs. Revisit knives only if a mapping reads the changed field, such as distance to the source. | Invalidate dependent measurement history. |
| Edit a mapping, producer or record layout | Revalidate the affected plan and rebuild derived data. Recompile shader bindings only for changes that require it. | Prepare a compatible replacement before switching. |

Allow activation, per-presentation, per-view render and explicit Run through
the [operation schedule](#when-code-runs). A requested lower cadence needs
a declared age and missing-result policy. Never silently throttle a required
physical input. Coarse source revisions must invalidate conservatively and
appear in the inspector. Skip publication when values, layout, count and
identity are unchanged. Record the accepted input revisions even on reuse.

`WorldDataSession` in `Ludus::WorldData` is the presentation owner for host
records. Each declaration is one Inputs Changed operation in a
[render variable schedule](../development/render-graph-authoring.md#schedule-operations-from-changes-and-render-events).
It caches four things separately, so each change repeats only its own work.
An expanding declaration also caches [elements](#keep-identity-across-expansion).

| Cache | Contents | Rebuilt by |
| --- | --- | --- |
| Plan | Query, columns and compiled record mapping | A replaced declaration |
| Membership | Sorted keys, which also map identity to row, and the ancestors each row inherits from | An entity, tag, parent or predicate change |
| Shared values | Lanes read from a named entity such as a light | A change to that entity or its ancestors |
| Packed shadow | The last published bytes, at most capacity times stride | Rows whose packed bytes differ |

A version carries the first and last World revision that it represents.
A render names the revision of its frozen scene and is admitted only if every
declaration covers it. While a packing job runs, later commits wait in the
session. The job finishes its frozen rows, and one further extraction carries
everything that waited. Continuous motion therefore cannot starve a job.
A job from a replaced declaration or an ended activation is Stale.

### Publish a consistent render

Freeze a snapshot of all required inputs for each logical execution,
including retries and bands. For example, World revision 42 may reuse light
v2 and require knife v8, sensor v4 and visibility v16. Check that each
version represents the frozen inputs. If the sensor finishes first, do not
combine it with an earlier knife or its earlier visibility geometry.

1. Keep a bounded CPU shadow and track which revision each physical backing
   contains. Choose a full copy or coalesced ranges by measured cost. If the
   free buffer holds v10 and the next publication is v12, replay changes
   from both v11 and v12, copy a current base then patch, or refresh in full.
   A v11-to-v12 patch alone loses edits.
2. Use [completion-scoped replacements](renderer-systems.md#implemented-l2-mutable-versions-and-overlays).
   Only mutate storage released by CPU bindings, graph imports, transfers
   and GPU consumers. Retain in-flight versions through actual completion.
   Grow within the declared peak budget. Use upload tickets and import ready
   versions, or order GPU generation before consumption in the graph.
   Never block the normal editor loop on device-wide completion.
3. Commit the complete candidate atomically. During motion, bound work in
   flight. Reserve one frozen input set for preparation and coalesce queued
   changes into the newest pending request. Finish the reserved set even as
   newer poses arrive. Validate results against that set's versions and
   reject late results for superseded jobs or a retired activation.
   Do not cancel every frame on the next animation tick.
4. On pressure or failure retain the last drawable view with its actual
   revision. Report the pending resource or error and repair. A requested
   capture holds its exact inputs until completion or explicit failure.
   Reset accumulation when a physical input or estimator changes. Display
   and diagnostic reads leave it intact.

`WorldDataPublisher` in `Ludus::WorldDataPublication` implements this for
record buffers. See the [usage guide](../development/render-graph-world-data.md#publish-world-data-across-frames-in-flight).
Accumulation resets and scene input preparation stay with the host. The RHI
remains the only lifetime ledger.

The Editor viewport applies the same rule to a scene and its records. Each
extracted scene names the World state that it came from, and World Data packs
that state. The next graph update binds both. While records upload, the
viewport keeps the previous image with its own records. It also keeps that
image while a mapping fails for the changed World, or until a graph that
refuses the new records is built again, because the old records describe
another World.

| State | Held | Ends when |
| --- | --- | --- |
| Waiting | At most one submission, copied to host memory | A newer complete submission replaces it, or it is frozen |
| Preparing | At most one frozen submission and its uploads | It is published, fails or is cancelled |
| Drawable | The last complete snapshot | A newer one replaces it. Views and captures keep their own owners |

Each buffer records which rows it is missing. A row stays recorded until an
upload into that buffer completes, so a buffer two versions behind receives both
changes. A cancelled upload returns its rows to the record, and a failed one
discards its buffer.
The active count is in the same buffer as the records, so a reader cannot pair
one version's count with another's rows.

Before writing, the publisher skips buffers that a snapshot owns. The RHI then
refuses any that a binding, graph, transfer or unfinished frame still uses, and
the publisher tries another. It polls and never waits for the device.

Streams that pack on a worker can lag behind the others. The publisher then
gathers records for one older revision that every stream represents, instead of
combining revisions or waiting for all streams to settle.

### Extend the producer

WD9 supplies [native project C++ extraction](../development/render-graph-world-data.md#compute-world-data-in-project-c).
The generated adapter runs in the preview worker or through the player's static
registry. The plan copies column metadata and the producer digest. A host owns
the executor separately. A record producer keeps incremental row selection.
A collection producer reads the whole affected selection and writes keyed
elements. Its source dependency index stays separate from the published element
keys so a removed output cannot hide a later source change. Both use the usual
checked packing plan and publish atomically. Only World columns can be inputs.
Luau, visual producers and related multi-buffer writes remain future work.

WD10 adds an optional [GPU preparation subgraph](../development/render-graph-world-data.md#prepare-world-collections-on-the-gpu).
One World activation owns the producer. It joins two streams of a frozen
snapshot by row after checking their ordered owners. First use or a changed
stream version creates a new persistent output. Views, resize and camera
motion do not trigger work. The RHI ordered graph imports both streams for
reading and exports a new version of the output after one compute pass.
Only a completed submission can replace the shared named input. Each graph
and capture retains its own copy of the publication. A declared asynchronous
readback is the only path back to the host.

This boundary admits a single writer and no feedback from a consuming graph.
A future texture producer needs its own format, extent, access and
initialization checks. Use [ordered readback](#resource-access-and-ownership)
for explicit later-render feedback.

### World Data delivery

The first end-to-end milestone ends at WD8. GitHub **Blocked by** tracks
prerequisites. WD9 and WD10 extend the producer choices. WD11 adds bounded
expansion without requiring a custom script. It works on host records with any
provider. The [evaluated screen adapter](https://github.com/The-Ludus-Project/Ludus/issues/4217)
is the first one.

| Issue | Review boundary |
| --- | --- |
| [WD1 · Tags and queries](https://github.com/The-Ludus-Project/Ludus/issues/4202) | Stable membership through edits and reload |
| [WD2 · Record layout](https://github.com/The-Ludus-Project/Ludus/issues/4203) | Checked packing and reflected shader round trip |
| [WD3 · Incremental extraction](https://github.com/The-Ludus-Project/Ludus/issues/4204) | Compare dirty updates to full extraction, including one move among 10,000 records |
| [WD4 · Snapshot publication](https://github.com/The-Ludus-Project/Ludus/issues/4205) | Lagged readers, stale backing, bounded memory and sustained motion |
| [WD5 · Named ports](https://github.com/The-Ludus-Project/Ludus/issues/4206) | Count and read-only binding in two graphs |
| [Snapshot imports](https://github.com/The-Ludus-Project/Ludus/issues/4408) | Two graphs, short buffers, activation changes, capture replay and upload bytes during motion |
| [WD6 · Editor](https://github.com/The-Ludus-Project/Ludus/issues/4207) | Author, inspect, repair and reopen with Properties hidden |
| [WD7 · Optical geometry](https://github.com/The-Ludus-Project/Ludus/issues/4208) | [Oriented half-plane, source and passive frame](../development/render-graph-world-data.md#resolve-world-optical-geometry) in the SDK and [Editor](../development/editor-workspace.md#measure-a-field-on-a-virtual-detector) |
| [WD8 · Moving knife](https://github.com/The-Ludus-Project/Ludus/issues/4209) | [Tagged half-planes and a passive detector](rendering-workflows.md#send-tagged-knife-edges-to-lusl) in the native Editor and [installed SDK](rendering-workflows.md#reproduce-the-knife-in-an-installed-project), with raw CPU and GPU comparisons |
| [WD9 · Custom extraction](https://github.com/The-Ludus-Project/Ludus/issues/4210) | Replace a field mapping without changing consumers |
| [WD10 · GPU preparation](https://github.com/The-Ludus-Project/Ludus/issues/4211) | [Share a prepared array across graphs and measure its cost](../development/render-graph-world-data.md#prepare-world-collections-on-the-gpu) |
| [WD11 · Element extraction](https://github.com/The-Ludus-Project/Ludus/issues/4221) | Expand, transform and filter several elements per source while preserving ownership |

## Project render scripts and debug text

**RS1 metadata and DT1 gameplay text are implemented.** See the
[hosted Play walkthrough and limits](playable-world-workflow.md#show-project-debug-text-in-play)
for the available display controls. The
[project tools](../development/render-graph-authoring.md#declare-and-check-render-script-access)
validate grants. The [Qt-free RS2 host](../development/render-graph-authoring.md#run-a-scalar-callback-in-a-source-build)
runs scalar callbacks and exposes lifecycle events in source builds. RV1 adds
[project declarations and scoped native storage](../development/render-graph-authoring.md#declare-project-render-variables).
RS3 adds [asynchronous reads of completed results](../development/render-graph-authoring.md#read-gpu-results-with-a-render-script)
with bounded copies and CPU reductions.
RS4 adds [staged writes, an optional GPU branch and later-render feedback](../development/render-graph-authoring.md#stage-script-writes-and-optional-gpu-work)
as native building blocks. RS5 adds
[canvas authoring and live runs in the Rendering workspace](../development/render-graph-authoring.md#author-render-scripts-in-the-rendering-workspace)
over a separate worker process. RS6 cooks the declarations and their schedule
and [runs them in the player](../development/render-graph-authoring.md#run-render-scripts-in-a-player),
without development scripts in shipping builds.
RV4 adds [C++ callbacks built, run and repaired in the Editor](../development/render-graph-authoring.md#write-a-render-callback-in-c).
The remaining editor interactions below
are proposals from [#3888](https://github.com/The-Ludus-Project/Ludus/issues/3888)
and [#3916](https://github.com/The-Ludus-Project/Ludus/issues/3916).
Give a project two independent tools. A **render script** reads declared
results or supplies typed inputs to an eligible graph. **Debug text** lets
any enabled development script post an event or replace a named value in
one view. The viewport can show either without opening a second window.
The remaining render controls and example render APIs below are proposed.

### How the Editor runs a script

The parts below are private to the Editor. Each owns one kind of state.

| Part | Owns |
| --- | --- |
| `RenderGraphDocument` (`CommitScripts`) | The one undoable draft of graph, sidecar and new callbacks |
| `RenderScriptActions` | Add, edit, rebind, remove and run, shared by the canvas, Details and Scripts |
| `RenderScriptSources` | Text drafts of callbacks and their external conflicts |
| `RenderScriptController` | Checks through `render-graph describe-scripts`, cadences and the shown problems |
| `RenderScriptSession` | Activation, coalescing, staleness and faults, without a process or device |
| `RenderScriptWorker` | The provider process and its JSON lines |
| `RenderGraphPreview` | Live pass inputs and non-blocking result copies between frames |

A render that the World, camera or graph causes asks each writer once. A changed
answer replaces the pass inputs of the drawing generation and renders once more.
That second render does not ask again. The generation, its pipelines and its
shaders stay. A replacement generation draws first with the values it inherits.
Every answer carries the serial, target and version it belongs to, so a late one
is dropped instead of applied.

### Three author journeys

**Change the renderer without drawing text.** In the
[Rendering workspace](editor-gui-systems.md#rendering-workspace-composition),
right-click the exposure input and choose **Drive with script…**. Pick the
Gallery World, Main / Indoor and **Before each render**. The editor creates a
project script, connects a typed write port and opens the function next to
the live image. Adjust exposure, apply the draft and orbit the camera.
Compare with the authored default using **Bypass**. Bypass requires a valid
default or previous producer. A required input without one explains how to
supply it. Switching to another World that shares Main ends the override.

**Show text without customizing a graph.** In a gameplay script, call
`Debug.Print("Door opened")` on the transition and
`Debug.Watch("door.distance", "Door distance", distance, "m")` as the
player moves. Play with Stats closed. The event expires, the number updates
in place and `Debug.Clear("door.distance")` removes it. Select the value
in **Debug text** to freeze the display, copy the full value or open the
emitting line. Freezing the display leaves the running simulation alone.

**Measure a render.** Select an output and choose **Read with script…**.
Pick **Once after accumulation**, add the other outputs needed for the
comparison, then **Run**. Keep navigating while a private capture works.
Inspect one identified result, adjust a tolerance and **Replay last inputs**
without tracing again. Changing wavelength or camera requires a fresh run.
See [the power example](#measure-diffraction-without-a-special-editor-panel).

```text
Rendering  /  Slit.world.json  /  Waves  /  PEC             [Run] [Cancel]
┌ Graph ─────────────────────────────┬ Live view ─────────────────────────┐
│ Sensor integral ──┐                │ Project · Power · capture 17      │
│ Aperture flux ────┼─ Read results  │   Balance          +0.30 %       │
│ Slice integral ───┘  after 256 spp │   Sampling         −0.08 %       │
│                      3 × float32   │   Verdict    Refine grid         │
├ Code · power.luau ─────────────────┴───────────────────────────────────┤
│ OnResults     [Replay last inputs]    Capture 17 · 256 spp · 12 B    │
└────────────────────────────────────────────────────────────────────────┘
```

The wireframe uses illustrative values and a three-scalar payload. Separate
sample counts, run identity and transfer accounting are host metadata.
A completion can arrive while a different frame is visible. Label the
capture and mark it **Previous** on input changes. Never pass it off as a
live reading. A missing or incompatible input disables replay with a repair.

### Author once and bind explicitly

Project tools own a versioned list of attachments alongside the rendering
settings. Keep it in a separate optional `ludus.render-scripts.json` so a
script edit cannot change [graph eligibility](#world-and-scene-graph-bindings).
Use the existing script workspace for source and apply the existing project
path rules. Leave the [gameplay manifest](behavior-s5.md) unchanged.
Opening a project reads metadata only. Running code requires an enabled
provider and an explicit trusted preview or launch.

1. Resolve the outermost World or directly opened project scene first.
   An import, library instance or streamed cell cannot start a script.
   Take the admitted root and configuration from the same resolver used for
   preview, capture and Play. With legacy discovery use the resolved canonical
   root path until a project key exists. Force raster grants no project ports.
2. Match attachments by stable ID, explicit target set, root and configuration.
   Default to this target and configuration. **All eligible targets** is an
   explicit choice. Show affected targets before widening access. A shared
   graph has separate state per activation and view. An attachment cannot
   launch a denied root or bypass its capabilities.
3. The graph author exposes typed endpoints on the canvas. The attachment
   requests a subset. Only the intersection is available. Resolve by root,
   exact caller path, node, port and version. Check type, field layout,
   dimensions, element stride, byte range, allowed phase and access. Display
   names are for people. A renamed display label cannot grant a new binding.
4. Compile attachments to ordered invocations and declared resource uses.
   A canvas card shows where the host exchanges data with the graph. Pure
   host events need no dummy GPU pass. Both **Scripts → Add render script**
   and the canvas edit the same attachment. The card shows target, trigger,
   access arrows, transfer size, producer, last result and **Go to code**.
   Details and the context menu expose the same edits with Properties hidden.

Save bindings and graph changes as one undoable project transaction.
Keep drafts on conflicts. Offer **Rebind…** on rename, removal or a changed
layout with the affected instances and targets. Confirm authored changes
with Cancel selected. For example, “Power expects 3 floats. Summary now
exports 2. Rebind Summary or restore Slice.” Show that repair in the
originating dialog as well as on the card. Clear it on success.

### User-defined render variables

**RV1 and RV2 implement the declaration, storage and scheduling portions of [#3916](https://github.com/The-Ludus-Project/Ludus/issues/3916).**
The [installed tools and native contract](../development/render-graph-authoring.md#declare-project-render-variables)
cover explicit build and host admission. The
[dependency schedule](../development/render-graph-authoring.md#schedule-operations-from-changes-and-render-events)
compiles watched sources and reverse edges and runs operations from changes and
render events. Scalar inputs reach Luau and native callbacks through the RS2 host.
RV4 implements the C++ iteration part in the Editor's
[Logic window](../development/render-graph-authoring.md#write-a-render-callback-in-c).
Its worker process announces the digest of the generated plan before it receives
data, exchanges bounded little-endian frames over pipes and is replaced after a
crash, a timeout or a stop. A player links the same registry statically. RV3 adds
the Editor's [Variables view](../development/render-graph-authoring.md#author-variables-and-events).
Private parts divide its work.

| Part | Owns |
| --- | --- |
| `render_graph_variables` | Coherent sidecar edits: declaration, grants and bindings change together |
| `render_logic_catalog` | Ready-made operations and the numbering of a callback's inputs and outputs |
| `RenderLogicActions` | Every undoable edit, shared by the canvas, Details, World fields and the view |
| `RenderLogicSources` | World fields, watched changes and Graph settings as channels |
| `RenderLogicSession` | The live and the candidate plan, reasons, reuse, logs and replay |

`RenderLogicSession` drives the same `render_callbacks::Session` as a player. It
hands each Luau event to a worker process of its own, so a slow event cannot stop
the scripts that only fill graph inputs. A candidate replaces the live plan after
all of its changed scripts loaded. A completed render can feed the next one once;
it never starts a loop.
A project declares a value once and binds it wherever it is needed. The engine
knows the type, lifetime and allowed operations. Names such as `AperturePower`
and `ExposureGain` belong to the project. No field is added to World, a
camera or a snapshot type. See the
[editor walkthrough](editor-interaction-design.md#author-render-logic-in-the-editor)
for creating, running and inspecting the example without a terminal.

Answer three questions independently for each value.

- **Where does it live?** Scope selects an instance and its reset boundary.
- **What produces it?** A default, an editable input, a host operation or a
  declared graph result supplies a value. Its trigger controls when it runs.
- **Who can use it?** Explicit bindings grant read or write access. Visibility
  in a picker grants neither. CPU or GPU placement is a separate decision.

#### One declaration, several ways to use it

Extend the optional project sidecar with a new schema version. Keep
[version 1 grants](../development/render-graph-authoring.md#declare-and-check-render-script-access)
valid and unchanged. Use its existing resolver, ports and budgets. Upgrade
only on explicit save of a new feature, preview the diff and preserve the
old file on cancellation or failure. Older tools reject the new version.
No attachment still means no provider, slot table, dispatch or transfer.

A declaration has a stable opaque project ID, namespace and display name,
type, optional unit, scope, initialization policy, bounds and source owner.
An operation has a stable ID, implementation, trigger, typed read set,
one writer per output version and explicit target permissions. Store
references by ID. Renaming a label preserves consumers. Duplication creates
a new ID. Duplicate IDs, ambiguous names in a namespace and two sources
claiming one declaration are errors. The editor shows all affected users
before removal, narrowing access, changing type or moving scope.

| Authoring route | Editable source | Other views |
| --- | --- | --- |
| Variables panel or canvas | Project declaration | Generated typed C++ and Luau views plus canvas pins |
| C++ first | Project-owned declarative contract in source | Checked metadata, generated accessors and a linked row with **Go to declaration** |
| Reusable operation | Typed ports and an existing project declaration | The same operation can feed another script, a graph input, a watch or a log |

For C++ first, let an author insert a declaration from Code. Use an
extractable, versioned declaration syntax with literal IDs and types.
The installed build tool emits a checked manifest without executing a
project callback. Opening a project reads only saved metadata. Mark
outdated generated views and offer **Build & Apply**. Never parse arbitrary
C++ expressions at project open or keep two writable copies. Luau users can
define values in the editor and consume the generated contract directly.

Start with Boolean, fixed-width integers, Float32, Float64, typed vectors,
bounded records and fixed-capacity arrays with a checked active count.
A computed slot starts **Unset** until its producer succeeds. An authored
default is a real typed value. Missing, zero, pending and failed are
distinct. Validate size, element count, nesting, total live instances,
retained versions and upload cost before allocation. Host Float64 does
not imply a double-precision shader port. Require a supported explicit
conversion and show its precision cost. Keep textures and buffers behind
versioned graph grants. A value cannot smuggle a device handle across scopes.

#### Scope and lifetime

| Scope | Instance key and end of life | Typical value |
| --- | --- | --- |
| Project | One running project session, cleared on close. Play and preview have distinct sessions | Quality preset |
| World or direct scene | Outer target activation, cleared on exit even on A → B → A | Aperture integral |
| Graph | One accepted graph instance and configuration, retired on replacement | Prepared lookup data |
| View | Target and view identity, reset on view destruction or target change | Exposure history |
| Frame | Session and presentation serial, shared by its views | Animation phase |
| Render | View, graph instance and logical execution serial, shared by retries and bands | Current sensor sum |
| Capture | One frozen run spanning its own samples and renders, retired on completion or cancellation | Reference estimate |

Use the narrowest lifetime that covers the consumers. A capture forks
the selected inputs and keeps private mutable state. No write leaks back
to the live view. A graph and a view can be replaced independently.
Resolve every instance from the invocation context. A frame-wide value
cannot pick an arbitrary view's result. Require an explicit selection or
reduction for many-to-one writes, with a policy for skipped views.

A shorter-lived invocation may read an admitted longer-lived value.
To reuse a render result in another frame, publish a **copy** to a named
view or target slot at a declared boundary. Specify the first value,
producer serial and missing-result behavior. Never extend a slot by
retaining a borrowed reference. Freeze the exact read versions for a
submitted render. After its frame ends, retire writable storage and keep
only the bounded immutable inputs needed by outstanding work. Retire
those copies on delivery, failure or cancellation. Reject stale generations.
Preserve compatible state across a body-only reload by ID, type, unit,
scope and instance. Recompute derived values on a producer change. Preview
resets for incompatible edits and publish the validated replacement atomically.

#### Dependency tracking

Compile declarations, bindings and event order to typed slots, stable
topological order and reverse edges at Apply or cook. Keep document IDs
and labels off the hot path. Use the same validated plan in preview, Play
and installed tools. The project host owns slot versions. World extraction
publishes committed change sets. The graph compiler owns device resources,
hazards and lifetimes. The UI consumes immutable inspection records.

1. Pick a stable entity or a filtered collection and the exact fields to
   watch. Offer **Any light** and **Any geometry** as explicit broader
   choices. Distinguish membership, topology, deformation, placement,
   material and light parameter changes. Track transformed inputs through
   parent motion and imported asset revisions. A deleted required input
   becomes unavailable and offers **Rebind**. Never follow a reused name.
2. Evaluate once on first admitted use. At a commit boundary, coalesce
   changed input revisions and enqueue only affected operations. Undo,
   redo, a new collection member and an accepted source edit follow the
   same path. Camera motion need not change a light-to-slit integral.
   A trusted source lacking fine-grained revisions declares a coarser
   dependency in the inspector. Do not silently miss changes.
3. A derived operation reads only its declared snapshot. Cache by operation
   revision, scope instance and input versions. Require explicit time,
   random seed and history inputs for repeatable results. Skip an unchanged
   key. Publish all outputs together, advancing consumer versions only for
   changed typed values. Keep event effects such as logging separate so an
   explicit Run still reports an unchanged result.
4. Reject undeclared reads, competing writers, incompatible lifetimes and
   same-execution cycles. Report the dependency path and offer **Use previous
   result** only with a valid initial value and a later consumer boundary.
   An earlier phase cannot read a future result by changing list order.
5. For slow work, start one bounded job and keep only the newest pending
   revision per instance. Observe cancellation and check every input version
   again before publication. Required inputs gate their new render candidate.
   Keep the last complete view while preparing, with its actual identity.
   An optional diagnostic can stay pending independently. Never mix a
   previous integral with new geometry to fill a missing result.

### When code runs

The Qt-free host dispatches typed events. Keep the renderer independent of
Luau and UI code. Give built-in operations, project C++ and optional
strict Luau the same typed event and command contract. Reuse
[script provider](scripting.md) tooling and isolated generations. Native
desktop preview runs project code in a trusted, separate worker. The player
can register the corresponding provider statically. Never block encoding
on a worker round trip. Batch independent operations on one snapshot.
Prepare required values before admitting a render and label a pending
candidate. An operation that needs guaranteed same-render execution after
encoding starts must be GPU work. Keep bulk data on its producing side
when possible and transfer only requested ranges or summaries.

| Editor trigger | Scope and timing | Example |
| --- | --- | --- |
| Graph activated | Once per accepted target, graph and script generation, after preparation | Initialize an exposure curve |
| When inputs change | First use and coalesced committed changes, before the next dependent invocation | Update only the selected light's integral |
| Host frame | Once per active project presentation callback, after ticks, before view preparation | Compute one shared animation value |
| Before each render | Once per scheduled view and logical graph execution, before encoding | Stage a camera-dependent parameter |
| After render submission | Once on accepted logical submission, with identity and metadata only | Record the source serial |
| Accumulation complete | Once per completed epoch, after the final sample | Request the final summary |
| Results ready | Once per completed request, after the last required transfer | Compute a residual or queue a later update |
| Run once | Explicit, isolated invocation with frozen inputs | Recheck one calculation |
| Deactivated | Stop new work, invalidate commands and retire owned state | Clear the old view's watches |

Use [presentation time](frame-update.md#presentation-and-rendering) from the
editor viewport service or player host. Pass a bounded delta, frame serial,
view and render serial. No simulation mutation. A skipped view receives no
render event. Two views in one frame share frame values and each get their
own render event. Retried submission and row bands reuse the same commands.
Paused presentation has zero simulation delta. Servicing a completion,
repainting text or opening a dock never advances animation or wakes an
idle renderer. A private capture freezes time and frame inputs and owns a
separate run ID, sample index and script state.

**Results ready** has a request policy. Default to **On demand**. Also allow
**Once after accumulation**, **Every N renders** and **Every render**.
Count successful logical renders per view. Latch completion once per
accumulation epoch. Show expected bytes per request and estimated bytes
per second before enabling continuous reads. A manual run on an idle view
may request one render. Suppress duplicate clicks while pending.

#### Scheduling and reuse

At a safe boundary, retire stale work and admit completed results with
their original identities. Publish an accepted target and initialize its
slots. Batch committed scene changes before host-frame consumers. Propagate
derived dependencies before their first legal consumer in each phase.
Freeze per-view inputs before encoding, then run graph work, optional
reductions and requested copies in dependency order. Submission can
publish metadata only. Deliver CPU values on a later service turn after
completion. A job finishing mid-frame cannot change frozen inputs.
Tie-break independent operations by saved order. Preserve version 1's
one cadence per attachment and its ordered grants. A version 2 event
selects a host operation. It cannot change an endpoint's permitted cadence.

For a CPU integral followed by GPU rendering, use one host producer and
separate write and read attachments. A GPU integral can stay resident as
a declared dependency for the same render. The CPU receives it with the
matching sensor summary when requested. A graph branch used once on
accumulation completion precedes that result's readback. A CPU reduction
over a snapshot runs off the viewport thread. In all cases the owner
checks the run ID before comparing or carrying data forward.

**Example trace.** A World owns `AperturePower`. The first run computes
version 7 from the light, aperture, relevant blockers, polarization,
wavelength and solver settings. Frames 41 and 42 reuse version 7 in both
views. A slit edit produces version 8. Frame 41's late sensor result can
complete its isolated capture with version 7 or be discarded if cancelled.
It cannot be compared to version 8 or replace frame 42's live watch.
A display-only tolerance edit replays the comparison with frozen values.
A changed sampling domain requires fresh inputs.

#### Save an accepted reference

[Delivered](../development/render-graph-authoring.md#save-and-compare-a-baseline)
for the desktop Editor and the command line. One comparator,
`ludus_tools/render_results.py`, owns the `ludus.render-result` version 1 record,
its checks and the verdict. The Editor only freezes the live values and shows the
report. Scene, unit, fixed input and fixed view changes reject a comparison;
graph, shader, event and free input changes need consent; samples and machine
are evidence. The host exposes no seed of its own, so a seed is compared as the
Graph setting or variable that holds it.

Use **Save as baseline** on a completed result. Reuse the
[render comparison workflow](../development/editor-workspace.md#capture-the-render-graph)
and its frozen capture identity. Add a versioned project result record
containing the selected typed values, units, schema and method revisions,
physical input and domain fingerprints, sample evidence, uncertainty and
tolerances. Keep immutable evidence separate from the live slot store.
Offer a new name by default. Confirm replacement with Cancel selected and
preserve the old record on failure.

On reopen, compare stable field IDs and compatible physical inputs. Allow
an explicitly selected method change, such as exhaustive to slice sampling.
List every difference, including seeds and sample counts. Distinguish
allowed estimator differences from incompatible physics, units, receiver
extent or quadrature conventions. A missing input, nonfinite value,
unresolved uncertainty or near-zero reference prevents a relative pass.
Report the absolute difference and the repair when possible. A replay can
update inspection text but cannot upload, overwrite history or promote
itself to a baseline. The headless comparator consumes the same records.

### Resource access and ownership

| Declared port | Author sees | Enforced boundary |
| --- | --- | --- |
| Read | Immutable typed snapshot, extent, units and source serial | Captured after the named writer, before overwrite or alias reuse |
| Write | Staged parameter or upload into a declared range | Validated before its first consumer, with one writer per range and version |
| Read and write | Prior completed snapshot and a distinct next input | Explicit feedback edge to a later render, with initial value and reset policy |
| GPU work | Named optional branch and typed parameters | Precompiled compute passes with ordinary graph dependencies and barriers |

For example, render 41 emits a luminance summary. While its copy is pending,
render 42 uses the last accepted exposure. A valid result arriving before
render 43 can drive 43. Record both serials. Reject out-of-order feedback.
If a pass needs the result **in render 41**, express the dependency as GPU
work in the graph. Waiting for a CPU callback halfway through encoding
would serialize the queue.

- **Prepare.** Check capability, typed range arithmetic, initialization,
  overlap, ordering and cycles before publishing. Independent callbacks run
  in stable attachment order within their phase. Stage writes into bounded
  host storage. Validate and commit each command batch atomically on the
  owner thread. Reject conflicting writers at build time. A changed input
  invalidates only affected history. Diagnostic reads never reset it.
- **Copy.** Begin with explicit persistent buffers, completed accumulation
  and supported final texture exports. Use the existing
  `RenderGraph::GetPersistentBuffer`, accumulation and export lifetime rules.
  Schedule ordered copies through the RHI. A borrowed handle alone cannot
  preserve old contents. Reserve the exact version until the copy is ordered
  before reuse, or keep the capture graph private until readback finishes.
  An intermediate needs a compiler-planned snapshot before its last use.
  Reject unsupported transient reads with **Export this result**. Never
  inspect an aliased allocation later by name.
- **Deliver.** Poll bounded readback tickets between frames without waiting.
  Group all requested fields from one producer epoch. Deliver only a complete
  set. Tag it with session, target and binding revision, graph and script
  generation, view, run, camera, extent, sample count and producer serial.
  Decode using the declared schema. Scripts receive read-only data for the
  callback and no device handles. Limit replay to one size-capped snapshot
  per tool. A compatible script-only edit may replay it explicitly with
  writes disabled and the original provenance visible.
- **Budget.** Reserve bytes and ticket slots before requesting a copy.
  Start with one in-flight set per attachment and view under a shared device
  budget. Coalesce periodic requests to the latest eligible render and count
  skips. Manual and completion requests reserve capacity or report the
  required bytes and offer a smaller range or GPU summary. Never combine
  chunks from different renders. Release every ticket on completion,
  cancellation and failure, retaining GPU storage through retirement.
- **Recover.** Apply instruction, memory, command and time budgets. A failed
  callback discards its pending writes. Show the source line and **Retry**
  or **Disable**. Native callbacks are trusted and measured, never forcibly
  interrupted. Build script-only edits off the render path without rebuilding
  shaders. Swap a valid candidate at a frame boundary. A failed candidate
  leaves the previous script and drawable image labelled and usable.
  World change, incompatible edit, resize, stop or device loss invalidates
  outstanding deliveries. Even A → B → A gets a new generation.

### Two text actions in one viewport

An event needs attention briefly. A measurement needs a stable place to
compare digits. Putting every update into a scrolling message stream buries
events. Requiring the performance panel for a single variable enables
unrelated instrumentation. Use the existing
[viewport layout](https://github.com/The-Ludus-Project/Ludus/issues/3538)
with a separately switchable **Debug text** entry in the Rendering menu.

- **Print** uses the existing message area above the legend. Start with
  two lines for three seconds of monotonic host time. Collapse repeated
  messages with a count. Build and render failures take precedence. Offer
  the full text in a bounded recent list when space runs out.
- **Watch** updates a keyed **Project** group below the top-left Stats chip
  or in its place when Stats is off. Keep first-seen order, tabular digits,
  right-aligned values and visible units. Start with four rows and **+N more**.
  Pin important rows. Collapse to a chip before colliding with controls or
  higher-priority messages. Show state in words as well as color.
- Scope keys by session, view and emitting owner. An updated key replaces
  one row. Remove it on clear, detach or stop. A script can group a set of
  related values under one run ID. Expiring events and persistent watches
  never overwrite engine diagnostics. Display plain text only.
- Let the layout owner place overlays after scene rendering. Keep pointer
  navigation and picking available outside controls. Support keyboard focus,
  copy, freeze, resume, clear and source navigation from the expanded panel.
  Store pins and visibility locally. Keep overlays out of linear captures,
  exports and ordinary screenshots unless explicitly requested.
- Bound messages, UTF-8 bytes, keys and queued updates per owner and session.
  Coalesce latest values before formatting. Report truncations and drops.
  Refresh changed watches at most ten times per second initially. Post an
  event on the next UI turn and use a deadline for expiry. Hidden text
  schedules no paints or timing queries. Hiding text never cancels required
  renderer logic. **Disable** stops optional producers and their transfers.

### Measure diffraction without a special editor panel

Use a monochromatic point source, a rectangular aperture in an ideal
conducting plane and a parallel absorbing receiver. Freeze geometry,
polarization, wavelength, source normalization, quadrature weights and
seeds. Compare the exhaustive and slice estimators on identical sensor
points, including the same eligible edges and visibility terms. The
exhaustive result is a reference for the sampler. It can itself lose power.

1. At each point sum coherent contributions first. Measure signed normal
   flux from the total fields, using the same convention and units on both
   planes. For peak electromagnetic phasors use half the real part of
   `(E × conjugate(H)) · n`, with both normals facing away from the source.
   For a stochastic field estimator use independent unbiased replicas for
   the two factors at that point, averaging the swapped pair as well.
   A direct unbiased flux estimator can bypass this step. Check independent
   seeds, including a case with destructive interference.
2. Average **flux** over spatial samples, then sum with physical area
   weights once. An already averaged output needs no second sample divisor.
   Integrate transmitted flux at the opening independently. The unobstructed
   solid angle estimate is a geometric control only. Validate the aperture
   field near the edge with an independent reference or report that physical
   conservation is unresolved. A camera RGB image cannot supply these fields.
3. Start with a small typed snapshot and a native compensated sum in double
   precision. For large runs, enable a parallel reduction branch once at the
   final sample. Reduce tiles, then partials until one record remains. Read
   only that record. Compare both paths with the same frozen data.

In the editor, declare World-scoped `AperturePower`, capture-scoped
`ExhaustivePower` and `SampledPower`, and capture-scoped comparison outputs.
Bind them to the operation's local inputs `aperture`, `exhaustive` and
`sampled`. Use **Compare** twice and wire each output to **Watch** and
**Log**. The slot names and local aliases are chosen by the author.
An independently verified exhaustive result can become a
[saved reference](#save-an-accepted-reference) for a later slice run.

Equivalent optional Luau for three finite powers in watts, using the run's
minimum resolvable power as a guard. The host publishes the watches together.

```lua
function OnResults(run)
    local aperture = run:Scalar("aperture")
    local exhaustive = run:Scalar("exhaustive")
    local sampled = run:Scalar("sampled")
    if aperture <= run.minimumPower or exhaustive <= run.minimumPower then
        Debug.Clear("balance")
        Debug.Clear("sampling")
        Debug.Print("Insufficient reference power. Check illumination and units.")
        return
    end
    Debug.Watch("balance", "Balance", 100 * (exhaustive - aperture) / aperture, "%")
    Debug.Watch("sampling", "Sampling", 100 * (sampled - exhaustive) / exhaustive, "%")
end
```

Reject incomplete or nonfinite snapshots before invocation. Widen the
receiver, refine both grids and repeat independent runs. Report **Inconclusive**
until omitted flux, discretization and statistical uncertainty are bounded.
Compare each absolute residual and its uncertainty with its own predeclared
tolerance. Pass only if the upper bound fits, fail if the lower bound exceeds
it and otherwise request refinement. A finite screen also admits paths
around its perimeter. Use the existing
[closed-box check](../development/editor-workspace.md#measure-wave-power-around-a-pec-screen)
for that model. Keep per-pixel differences available because opposite
errors can cancel in an integral.

### Delivery and performance checks

These are proposed acceptance targets. Compare the same scene, backend,
resolution and build with the feature absent, disabled, text only, a
scalar read and a full diagnostic run. Record raw transfer bytes, GPU work,
owner-thread p50/p95, completion latency, queue drops and peak memory.
Aim for zero added dispatches, readbacks and timers when unused. For four
active watches and one small result, target less than 0.1 ms additional
owner-thread time at p95 on the named reference machine. Report the actual
hardware and variance. Target under 100 ms from a warm script-only Apply to
acknowledgement and measure first eligible effect separately. Never hide
a blocking wait in a percentile. Use the
[GPU ledger](../development/gpu-coverage-ledger.md) per backend and capability.

| Work | Acceptance evidence |
| --- | --- |
| [RV1 · Variable declarations](https://github.com/The-Ludus-Project/Ludus/issues/3917) | Stable IDs, scoped storage, generated bindings and installed-tool round trips |
| [RV2 · Dependency scheduling](https://github.com/The-Ludus-Project/Ludus/issues/3918) | First use, coalesced changes, phase ordering, publication and stale work |
| [RV3 · Editor authoring](https://github.com/The-Ludus-Project/Ludus/issues/3919) | Variables and Events, field picking, reusable operations and inspection. [Delivered](../development/render-graph-authoring.md#author-variables-and-events) for Luau events in the desktop Editor |
| [RV4 · Native iteration](https://github.com/The-Ludus-Project/Ludus/issues/3920) | Author, build, run and repair C++ entirely in the desktop editor. [Delivered](../development/render-graph-authoring.md#write-a-render-callback-in-c) for variable callbacks |
| [RV5 · Baselines](https://github.com/The-Ludus-Project/Ludus/issues/3921) | Save, relocate, reopen, verify provenance and compare scalar results. [Delivered](../development/render-graph-authoring.md#save-and-compare-a-baseline) in the desktop Editor and the command line |
| [RS1 · Resource contracts](https://github.com/The-Ludus-Project/Ludus/issues/3889) | Resolver matrix, typed permissions, invalid ranges and deterministic installed tooling |
| [RS2 · Callback host](https://github.com/The-Ludus-Project/Ludus/issues/3890) | Native and Luau traces agree through two views, pause, rejection and reload |
| [RS3 · Readback](https://github.com/The-Ludus-Project/Ludus/issues/3891) | Exact snapshot, bounded overload, delayed completion, cancellation and resize |
| [RS4 · Writes and GPU work](https://github.com/The-Ludus-Project/Ludus/issues/3892) | Same-render GPU dependency, next-render feedback and zero idle dispatches |
| [DT1 · Debug text](https://github.com/The-Ludus-Project/Ludus/issues/3893) | Text-only gameplay with Stats closed, narrow views, high DPI, flooding and teardown |
| [RS5 · Editor workflow](https://github.com/The-Ludus-Project/Ludus/issues/3894) | Canvas-only creation, repair, undo, reopen and switching Worlds during a pending read |
| [UTD · Project example](https://github.com/The-Ludus-Project/Ludus/issues/3895) | Matched CPU and GPU raw flux, replay, clipped receiver and biased estimator controls |
| [RS6 · Player delivery](https://github.com/The-Ludus-Project/Ludus/issues/3896) | Hosted and relocated builds agree on required effects and omit debug-only work in shipping. [Delivered](../development/render-graph-authoring.md#run-render-scripts-in-a-player) for the macOS player |

Measure a cold activation, 1,000 unchanged presentations, a burst of slit
edits, one unrelated camera move and a delayed result in two views. Count
invocations, invalidations, allocations, retained bytes and transfers per
operation. Require zero evaluations of clean derived operations, zero
full-scene polling and no per-frame allocation for the steady-state slot
plan. A burst committed together produces one evaluation per affected
instance. Record how much of the graph was revisited. Measure native build
and worker costs separately from the warm acknowledgement target.

Cook required render behavior through the admitted target and provider
profile. Reject unsupported required dependencies before replacing a good
build. Separate diagnostic roots from required outputs. Remove unreachable
debug callbacks, formatting, resources, transfers and passes in shipping.
Reject required logic that depends on a removed result. Development players
opt into text explicitly. A project without attachments needs no script VM.

## Node and connection contracts

### Three GPU pipeline node types

Creating a GPU work node means choosing Graphics Pipeline, Compute Pipeline or
Ray Tracing Pipeline. The new node starts as a draft with no authored inputs or
outputs; Scene, View, Color and Depth are additions, not mandatory built-in ports.
A template may populate the same fields explicitly. An incomplete node can be
edited and saved. It must satisfy shader, resource, invocation and capability
contracts when selected for execution. Unused draft branches do not block another
valid route; structural source and wire validation still covers the whole library.

| Pipeline node | Customizable inputs and outputs | Node-owned shaders, state and invocation |
| --- | --- | --- |
| Graphics Pipeline (raster) | Scene/draw selection, View, typed values and readable resources; color/depth attachments and other declared written resources | Vertex and fragment/pixel shader assignments, optional admitted geometry/tessellation stages; vertex interface, topology, rasterization, depth/stencil, per-attachment blending, write masks and multisampling; draw source and viewport/scissor policy |
| Compute Pipeline | Typed values, readable textures/buffers and writable storage resources | Compute shader assignment, resource interface and admitted specialization; thread-group size and dispatch dimensions or admitted indirect dispatch source |
| Ray Tracing Pipeline | Typed values, View, acceleration structures and readable/writable resources | Ray generation, miss, hit-group and optional callable shader assignments; payload/attribute interfaces, bounded recursion and shader-table configuration; launch dimensions |

All three types use the same port identity, schema, access, versioning,
configuration and readiness rules below. Outputs describe produced resource
versions, not shader return values: a compute or ray tracing node can publish an
image through storage writes without a fragment stage or a color attachment.
Resource read/update access declares both the previous version dependency and
the new written version. Raster attachment outputs additionally declare format,
aspect, extent, samples and clear/load/store/resolve intent.

Pipeline state belongs to the node's authored record and inspector. Named
configurations may select complete shader/state combinations within its bounded
manifest; reusable shader sources can be referenced without duplicating their
text. Attachment operations and draw/dispatch/launch parameters belong to the
same node's execution description, even where they are dynamic rather than part
of a device pipeline key. The compiler derives dependency ordering from declared
resource uses; the existing RHI boundary owns hazard lowering and barriers.
Blending and rasterization are fields for now. Separately connectable
pipeline-state blocks are deferred, as is stream output.

Shader rows create one registered `.slang` draft each. Renaming a generated row
renames its program and source; renaming the Program field to a new identity
moves the existing source and updates graph and technique references. Selecting
an existing Program reuses it. Stage edits update the same manifest entry and
replace an untouched template with the new stage template. Authored source text
is preserved and may need its function signature adjusted for the new stage.
A shared program's stage cannot change while other assignments or techniques
still require its previous stage. These edits share one undo/redo transaction;
Save checks external changes before publishing file moves.

Raster coverage family and shader-pair identity are separate. The historical
`DefaultStaticOpaque.ColorAndDepth` and other family/mode records retain their
numeric runtime IDs. Additional explicitly assigned pairs use separate manifest
records under that family, such as
`DefaultStaticOpaque.ColorAndDepth.Geometry.GBuffer`; the suffix is a stable
identifier and may retain an older name after program renaming. The builder
resolves each GraphicsPipeline by its exact stage program IDs and validates its
complete recipe. Different entry points in one source are distinct programs.
Legacy Raster nodes continue to select their unsuffixed records.

Numeric plan version 5 and runtime package version 7 carry bounded additional
raster pair/stage slots, preserving the earlier role IDs and record widths.
The existing eight-technique manifest budget still applies. Older native ray
packages (version 6) and supported older raster packages remain readable; older
versions cannot carry extended roles. Uniform bindings are keyed by the exact
pair, while material eligibility is checked against its coverage family. Built-in
color/depth geometry parity checks remain on their historical pairs; independent
pairs own their vertex functions and make no implicit depth-parity guarantee.
Distinct same-family/mode shader passes for one view explicitly permit repeated
scene coverage. Duplicate routes using the same pair retain duplicate-coverage
rejection. Driver preparation and generation publication keep their existing
Pending/Ready/failure transaction.

Unused, untouched generated templates left by earlier editor versions are
reclaimed during pipeline edits. Edited or shared sources are preserved.
The manifest is also the registry for unfinished shader drafts: programs need
not belong to a technique until selected for execution. Builds validate the
registry and compile only programs selected by explicit techniques. Incomplete
pipelines still report their missing stages, resources or unsupported state.

Scene and View are engine-level inputs, not implicit global shader variables.
Their declared schemas map scene extraction/draw selection and per-view values
to the node's shader resource interface. Inputs may be used by any legal stage;
adding Scene or View does not require a geometry shader. Geometry and other
optional stages must pass the selected backend profile's capability checks.
Likewise, adding Depth does not require a fragment shader to write depth:
ordinary rasterized depth is valid under the admitted profile. Custom fragment
depth or alpha coverage requires the corresponding authored shader behavior.
Color outputs must agree with fragment output locations/types and attachment
state. Port edits expose missing bindings and stage mismatches as diagnostics;
they do not synthesize shader bodies or silently choose another technique.

A typical raster authoring sequence is:

1. Create a Graphics Pipeline node, initially with no inputs or outputs.
2. Add Scene and View inputs, define their schemas/draw contract, and author or
   assign the vertex shader and any explicitly needed optional geometry stages.
3. Add Color and/or Depth outputs with attachment descriptors. Author or assign
   a matching fragment shader where required; retain the selected profile's
   depth-only and coverage rules.
4. Set rasterization, depth/stencil, blending and other pipeline state in the
   node, then connect providers and output consumers.
5. Validate and build a candidate, prepare its required device pipelines, and
   activate only when Ready. Pending or invalid edits retain the last drawable
   generation.

Compute and ray tracing follow the same interface/shader/state workflow, with
their own dispatch or launch contracts instead of raster stages/attachments.
Declaring either type does not admit it on every target. Unsupported stages,
resource kinds, shader tables or state combinations produce explicit capability
errors; no graphics fallback or ignored setting is invented.

### Upscaling operations and presets

`Upscale` is a version-2 supporting operation. Bilinear is an executable spatial
method; MetalFX Spatial executes through the native Metal RHI adapter.
Authoring-only presets cover DLSS SR, FSR 1/2/3 upscaling, MetalFX Temporal and XeSS SR.
Its fixed typed interface is chosen by `algorithm`; it owns no shader program or
pipeline-state record. Input color and output destination are distinct resource
ports. Spatial presets expose two texture inputs; temporal presets additionally
expose depth, motion, jitter, motion scale, exposure and reset values. The output
is the destination's written color version. Presets are small node records,
rather than duplicated full renderer configurations.

The remaining vendor presets admit source inspection and editing only. Selecting one for
execution reports an unavailable-backend diagnostic at the authored node,
including inside nested graphs. Unused drafts are culled from execution while their source shape
and wires still undergo structural validation. No placeholder dispatch, implicit
copy or automatic fallback may stand in for a vendor SDK. Backend availability,
texture precision, dynamic sizing and temporal history ownership require a
Renderer/RHI adapter before those presets can produce runtime work.
Bilinear lowers to an explicit image pass after its source producer. It samples
an initialized offscreen RGBA8 allocation into a distinct full-target destination,
with one propagated camera route, no scene coverage and no temporal state. The
private renderer-owned program reuses the installed composition shader recipe,
with an explicit linear-clamp sampler. Scene generations own immutable source
bindings while the graph retains reusable shader/pipeline/quad setup. RHI owns
resource hazards and completion leases. Resize preparation follows the existing
Pending/Ready publication transaction, retaining the previous drawable generation.
Numeric plan version 11 and runtime package version 15 add SourceColor and append
BilinearUpscale after all existing scene technique IDs; shader-stage IDs remain
unchanged. Older runtime versions decode with no image source, including version
14's independent explicit ToneMap policy. Both compiled headers and runtime
packages carry the same serialized source resource and authored pass name.
Numeric plan version 13 and runtime package version 17 append two MetalFX Spatial
roles (Linear and Perceptual) after BilinearUpscale, preserving scene/stage IDs and
the 19-field version-16 pass layout, including OIDN denoising quality. Versions 15/16 still decode bilinear; older
versions cannot select MetalFX roles. `color_processing` is optional only on
`metalfx-spatial` and defaults to Linear. The compiler records its interpretation
explicitly in the chosen image role. Both roles use the same distinct initialized
RGBA8 source/destination, camera routing and no-scene-coverage contract.

The RHI owns prepared spatial scalers in its existing generation registry and
submission ledger. Creation occurs outside frames on a supported Metal device;
encoding closes the preceding raster pass and records native work in the same
command buffer. The frame retains the effect and both textures until completion.
Only a successful operation defines destination color, invalidating its private
depth/stencil. A subsequent raster draw begins a new pass. Non-Metal backends
and unsupported devices report Unsupported without substituting another method.

Effects belong to attachment generations, independently of scene/camera snapshots.
Resize candidates prepare their own scalers and optional surface intermediate;
publication swaps these with the attachments only when the replacement scene is
Ready. Offscreen targets already satisfy MetalFX's private storage and declared
usage requirements. Presentation uses a private RGBA8 intermediate followed by
the shared installed composition recipe; swapchain usage is unchanged. Color
interpretation is explicit; neither mode inserts AA, tone mapping or encoding.
Vendor-private memory is opaque and is not fabricated into texture byte accounting;
the normal per-kind resource bound limits effect instances.

See [upscaling presets](../development/render-graph-authoring.md#upscaling-presets)
for the interface, references and editing workflow.

### Output and render size ownership

OutputSize owns final physical image dimensions, either the current drawable or
fixed offscreen dimensions. RenderSize can explicitly scale that output reference
with a bounded positive fraction. Native-resolution rendering uses 1/1; upscaling
presets wire scene attachments at 1/2 and destination storage at full output size.
Each provider's saved graph record is the settings owner, editable through the
same controls in Properties and the canvas dialog. Project/build descriptors and
machine preferences do not duplicate those values.

Both nodes expose the existing RenderSize graph value, including across subgraph
interfaces. Viewport policies lower to the current runtime view numerator and
denominator; fixed policies lower to fixed resource extents. Runtime resolution
uses physical drawable pixels, integer ceil and existing extent limits. No new
GPU pass or native texture representation is introduced. Existing legacy
RenderSize records retain their meaning. Output-derived rendering rejects a
scaled view as its output reference, avoiding hidden chains of rounding.

Upscaling presets add their providers and paired targets as one document/history
transaction, preserving existing execution paths and capacity-failure rollback.
They remain authoring-only. See [resolution settings](../development/render-graph-authoring.md#output-and-render-resolution)
for source examples and configuration controls.

### Connection domains and supporting operations

The graph retains different connection domains:

| Node/edge domain | Meaning | Compiler treatment |
| --- | --- | --- |
| Shader function / value | Typed computation, stage inputs/outputs and logical resource requirements | Compose within legal stage boundaries and generate entry wrappers |
| Pipeline execution | Graphics, compute or ray tracing pipeline node | Validates node-owned interface, shaders, state, invocation and profile; lowers declared uses and ordering |
| Supporting operation | Copy, clear, resolve or presentation | Explicit resource/target operation with its own legal uses; not a fourth programmable pipeline type |
| Resource | Texture/buffer versions, imported targets, persistent history and exported results | Validates descriptor, access, initialization and lifetime requirements |
| Scene/view | Scene snapshot, camera/view, query and draw-item stream | Renderer supplies CPU values and draw selection; not a GPU texture |
| Subgraph | Immutable referenced graph plus exposed interface and chosen configuration | Lower through the same rules, preserving the nested source path |

`VSMain`, `PSMain` and `RayGen` identify shader functions assigned within a
pipeline node. A future shader-expression view may expose function nodes inside
that composition; they are not separate GPU work nodes or independently
schedulable frame passes. Rasterization/interpolation connects
vertex outputs to fragment inputs; these edges do not allocate intermediate
textures. Stage inputs, derivatives, built-ins, payloads and invocation rules
need stage-aware validation. Ray function tables and recursion remain an
optional backend profile, not arbitrary ordinary-function links.

Each assigned shader function declares a signature, stage eligibility, parameter
schema, logical resources/access and effects. The shader author writes
computations and resource accesses against that interface. The graph binds actual resources;
generated wrappers assign physical bindings and target semantics. Handwritten
entry points may supply the equivalent manifest, checked against reflection.
Neither path requires hand-authored descriptor numbers, barriers or per-frame
resource wiring in shader code. Reflection checks declarations; it cannot prove
every dynamic resource index or hidden effect. Restrict access to declared
interfaces, reject unverifiable patterns or require conservative explicit uses.

Offer typed value-provider nodes for standard engine inputs (view transforms,
draw transforms, frame time and declared scene textures). A provider has a schema,
update frequency and explicit data/resource dependencies; generated bindings
resolve it before encoding. Cache derived CPU values once at their declared
view/draw frequency and invalidate on input revision, rather than hiding a mutable
global state behind convenient uniform names. Thanks to Patrick Cozzi,
"A Framework for GLSL Engine Uniforms," *Game Engine Gems 2*, chapter 6,
sections 6.2-6.6, pp. 83-92, for automatic inputs with explicit state and derived
value caching. We adapt that contract, not its string maps or per-uniform virtual
factories; see the [reading evidence](renderer-systems-gems-review.md#render-graph-and-shader-authoring-follow-up).

A port carries stable identity, direction/domain, type/schema version, required
or optional connection policy and configuration availability. GPU resource ports
add format/class, extent/layers/mips, samples, access and aspect/range constraints.
State color space and alpha convention where meaningful. Describe requested
resource usage as a checked union of legal producers/consumers; unsupported
attachment-plus-sampling/resolve combinations reject. Extents are data or bounded
expressions, not compile-time shader switches by default.

The current triangle ray profile supports target-derived launch sizing: its
`invocation.dimensions` may be `"ColorTarget"`, resolving to the connected writable
color target's `[width, height, 1]` for each graph instance. This derives execution
coverage without selecting another shader or pipeline configuration. Explicit
dimensions remain supported as a checked equality contract. See the [authoring guide](../development/render-graph-ray-passes.md)
for the source representation and editor controls.

Version-2 `RenderSize` nodes own graph-only size values: fixed pixel dimensions or
the dimensions of a connected color/depth texture. Targets may consume those
values, and subgraph interfaces may pass them between caller instances. The
compiler resolves size dependencies before publishing nominal resource extents;
metadata-only target descriptions need no GPU allocation. The same explicit edge
and cycle rules apply to size dependencies. Fixed array extents remain compatible.
The [size workflow](../development/render-graph-authoring.md#share-render-sizes)
owns the source syntax and editor instructions. A view-relative RenderSize carries
an integer scale ratio into numeric plan version 3 and runtime package version 4.
The per-instance drawable reference comes from the viewport/export request, with
ceil rounding and bounded resolution. It never enters shader recipe identity.
Resource initialization resolves it before device admission. Extent-only resize
stages an owned attachment set and a fresh scene using the existing pipeline
contexts. They publish together only after readiness; the old scene/output remains
available while pending or on failure. A newer request discards the unactivated
set and its scene. GPU retirement and pooling remain in their existing owners.
Fresh ray jobs reset any explicitly authored color accumulation. Ordered ray sequences may bind graph-owned
persistent uint4 buffers. Fixed capacities and their contents survive scene/camera/size
replacement. Pixel-sized buffers follow a connected RenderSize policy and stage zeroed
replacements when capacity changes. Their shaders own history validation; external texture/history imports
remain outside the admitted profile. See the [ordered-ray contract](../development/render-graph-ray-passes.md#order-ray-passes-and-share-persistent-buffers). The editor supplies pre-render-scale physical viewport pixels,
keeps its last completed image across replacement, and updates inspection metadata
from the published resource descriptions.

Editor connection preflight resolves known target descriptors through paired
resource outputs and nested subgraph bindings, checking each supported operation's
attachment extent, format and sample contracts. It rejects newly provable
mismatches without mutating the document, while bounded/unknown inference defers
to concrete build validation. No global equal-size constraint is imposed on
sampled textures, and a texture connection never selects another shader recipe.

Each GPU resource output names a logical resource version. Writes produce a new
version; preserve/load requires a dependency on initialized previous contents.
External targets are imports supplied to the root graph, including an acquired
back buffer. An output edge exposes the written version, not an instruction to bind
an arbitrary GPU object after execution. Multiple writers must use explicit
version/order edges or a composition node. Clear/load/discard, store, depth,
stencil, blend and resolve intent are part of the execution contract.

Reject incompatible connections, multiple unresolved writers, uninitialized
reads, recursive imports and within-frame execution cycles. Previous/next-frame
history is an explicit persistent import/export with reset/invalidation policy;
it is not a cycle hidden inside the current frame graph. A subgraph exposes its
interface and effect summary, not permission to rewrite its internals.

### Authored pass insertion

Thanks to Tobias Persson, [*High-Level Rendering Using Render Graphs*](https://ruby0x1.github.io/machinery_blog_archive/post/high-level-rendering-using-render-graphs/index.html#modules-and-sub-modules),
Our Machinery, August 28, 2017, for the idea of exposing a deliberate place
to insert a reusable group of passes. In Ludus, the caller places a typed
Subgraph between its producer and consumer. Child configurations with the same
interface can forward the existing resource version or produce a new one. The
saved choice is resolved during lowering, where output reachability and
resource validation already apply. See the
[optional post-process workflow](../development/render-graph-authoring.md#add-an-optional-post-process-subgraph).

Persson also describes material-triggered work inside a draw layer for layered
refraction. The [clear-glass raster trial](https://github.com/The-Ludus-Project/Ludus/issues/1387)
can establish whether one declared scene-color input gives acceptable overlap
for an authored consumer. Revisit per-draw scheduling only if that comparison
shows a visible gap and a bounded copy/filter schedule fits the target's frame
time and transient-memory budgets.

## Cameras, reusable raster graphs and scene coverage

Every active presentation camera must have at least one valid graph route to its
designated presentation target and Present operation. Creating one assigns the
default raster graph. Inactive cameras need no executing route; texture cameras
terminate at an exported offscreen texture. Loading a saved broken assignment
reports it and preserves the document instead of silently replacing it.

The saved `RasterizeGraph` is a reusable subgraph/template containing a Graphics
Pipeline node, not a fourth pipeline type. It exposes scene, view/camera, material
policy, vertex contract and target requirements, plus Color and Depth outputs.
Its target is supplied/requested by the parent; its implementation does not hardcode a surface.
The default initially uses a documented default-material override on admitted
vertex layouts. It does not promise compatibility with arbitrary mesh layouts.
Later scene-material selection uses explicit compatible technique interfaces.

```text
Scene + View + material policy + compatible target
                         |
                         v
                 [RasterizeGraph]
                   |          |
                 Color      Depth
                   |
        Export texture, compose, or Present
```

Reuse a graph definition across cameras with separate view inputs, instance IDs
and resource/history ownership. Multiple cameras sharing a surface declare
viewport rectangles and clear/composition order. Two independent producers
connected to one back buffer do not implicitly blend or preserve one another.

Graph legality and scene coverage are separate validation results. Coverage is
per draw item (submesh/material slot/LOD representation), required rendering role
and view, rather than one Boolean per entity. Renderer adapters extract those
records from World/Scene/Level without a dependency from RHI to gameplay.

First determine which items the view intends to render from explicit visibility,
layer and authoring rules. Then find compatible active routes to the required
output. Keep intention separate from compatibility: a layout/material mismatch
must not disappear inside a query filter. Depth coverage alone does not satisfy
color/presentation coverage. Shadow and color participation are legitimate
distinct roles; unexpected duplication within a role is diagnosed unless the
author declares additive/compositional participation.

Report Covered, Unsupported (reason and rejected route), Conflicting, or
IntentionallyExcluded, and Unknown or Pending where the declarations or the
stream do not settle it. A Scene
[declares its classes per role](../development/render-graph-scene-shaders.md#declare-scene-domains-per-role).
Ordinary visibility/occlusion culling is an execution
outcome, not proof of an unsupported layout. Report against graph, scene, view,
material/schema and capability revisions; streaming/new content invalidates
affected coverage. Cache by compatible render signature and update changed
items, with a full reference scan for validation. Dynamic selection that cannot
be proved complete remains explicitly Unknown until evaluated.

An error route is an authored, ready editor technique for the same rendering
role. Use visible error geometry only when its position/layout path is valid;
otherwise draw a bounds/marker proxy and retain the original reason. It cannot
make required depth correct for unknown deformation/coverage, and cannot turn
missing capability or failed pipelines into success. Shipping policy explicitly
rejects required incomplete coverage or admits a named fallback; it never
silently hides required objects.

## Author-owned compilation choices

An asset declares an explicit finite list of legal configuration tuples, default
selection, admitted target profiles and child-configuration mappings. Users choose
only those entries. Runtime values, scene size, camera count and connection count
do not become shader configurations. Prefer a named mode over independent
Boolean switches; independent dimensions are allowed only with a bounded,
reviewable legal-tuple set. Specialization constants, generic/type substitutions
and link-time choices are configurations too, not ways around the manifest.

The editor implements finite typed `options` on pipeline records and configuration
interfaces, with `overrides` on pipeline/Subgraph uses. Pipeline targets select
existing scalar state/invocation fields or declared shader program references;
configuration targets explicitly forward `node.OptionId`, including through nested
Subgraphs. Defaults live with the author; absent overrides inherit them, while an
explicit value remains local to its instance. Validation and lowering copy each
instance before applying defaults/overrides, preserving shared library documents.
The selected effective pipeline still passes the existing shader/recipe and backend
admission checks. This adds no raw macro injection, automatic shader generation or
new RHI capability. Source options and overrides participate in source/plan identity;
resolved pipelines use the existing package/runtime formats. Declaration changes
reject incompatible existing callers in the editor; source-authored invalid drafts
receive explicit validator errors. See the [authoring workflow and bounds](../development/render-graph-authoring.md#expose-finite-choices-on-reusable-nodes).

Browser hosts resolve the requested configuration after RHI has admitted the
actual device. WebGL 2 may select a separately cooked raster configuration
from the application's explicit fallback order. Admission uses the chosen
device's compute, storage and attachment capabilities and the package's
target-specific artifacts. The device selection is independent of authored
state. Activation reports preparation failures for the selected candidate and
keeps the previous drawable generation. See
[Choose a browser raster fallback](../development/render-graph-authoring.md#choose-a-browser-raster-fallback).

Keep connection policy, compilation choice and effects separate:

| Declaration | Result |
| --- | --- |
| Color may be unused in `ColorAndDepth` | Execute the authored program and retain its effects; unused result has no external consumer |
| Color must be consumed in `ColorAndDepth` | Missing consumer is a graph error |
| Author exposes `DepthOnly` | User can select that separately authored/validated technique |
| Author exposes an automatic selection rule | Rule may choose a listed configuration; the UI/build report displays that choice |
| No depth-only choice exists | Disconnecting Color never synthesizes a depth-only shader |

Example interface, conceptual rather than a new file-format promise:

```text
RasterizeGraph configurations:
  ColorAndDepth: Color optional-consumer; Depth optional-consumer
  DepthOnly:     Depth required-consumer; Color unavailable

Default: ColorAndDepth
Selection: explicit
DepthOnly technique: authored geometry + coverage/depth implementation
```

Unconsumed Color does not mean free color rendering. Allocate/store what the
chosen technique requires and show that cost. Removing a shader stage, changing
attachment topology or selecting another material technique requires an authored
configuration. Backend optimization of dead calculations or irrelevant stores
within the same observable contract does not expose an additional configuration.
Validate effect summaries when deciding whether whole unreachable passes can be
culled: presentation, exports, history writes, externally observable storage
writes, readbacks and declared required effects are roots. A write to an unused
transient resource is not independently observable, provided the declared effect
contract proves it has no other effects. Unknown effects retain work or reject
it. Debug
preview of an output is an explicit extra consumer and may change resource
retention/culling; it must never silently request a shader permutation.

`DepthOnly` must preserve deformation, alpha clipping/sample coverage and custom
depth where required. Transparent materials do not automatically enter a pre-Z
role. A depth-only pass is a pre-Z pass only when the later shading technique
declares matching geometry, coverage, samples and depth comparison/write state.
Authors may share geometry/coverage functions between techniques; the compiler
does not derive semantic equivalence from arbitrary `PSMain` code. Enforce this
with parity fixtures, not just matching signatures. `[[nodiscard]]`-like port
warnings cannot establish these semantics.

Nested graphs map parent choices to child choices explicitly. Composition
validates all selected tuples against a project/target budget; it does not take
an unrestricted Cartesian product. Count declared tuples, selected reachable
tuples, unique stage programs, emitted target artifacts and pipeline recipes
separately. Deduplicate identical canonical programs across graph instances;
never count deduplication as permission to expose an unbounded source space.
Budget failure reports the authoring nodes/choices responsible, without silently
dropping profiles, outputs or features. Changes to supported build-service ceilings
require measured review. Explicit shader creation may grow the authored program
budget within those ceilings; target artifacts and pipelines are derived from programs,
recipes and profiles rather than authored, see the [authoring workflow](../development/render-graph-authoring.md).

An exposed shader-function/material slot is an author-declared extension point,
with stage/schema/effect and technique constraints. List the concrete project
implementations and legal combinations in the package closure before cooking.
Implementing new shader code creates a new authored asset revision; connecting
an ordinary value, adding an instance or selecting an imported graph does not
create a new shader. An open interface is not permission to compile arbitrary
new per-object types at runtime. All nested/extension contributions enter the
same count and budget report.

Thanks to Arseny Kapoulkine, "Writing an Efficient Vulkan Renderer," *GPU Zen 2*,
IV.4, sections 4.5-4.6.3, pp. 239-245, for complete technique state and the warning
that shader plus fixed-state combinations multiply. Review whether a small
computation can remain runtime data/work, or a rare effect can have a separate
authored pass, before adding another static tuple. This is an author decision
with measured cost, not a compiler-created permutation or a promise that every
pipeline can cheaply remain resident. Detailed [source findings](renderer-systems-gems-review.md#render-graph-and-shader-authoring-follow-up)
record the departures.

### Typed shader extension points (proposed)

Today the [triangle query binding](../development/render-graph-ray-passes.md#bind-triangle-query-providers)
implements the exclusive traversal case. The [Stage 2 operation contracts](rendering-algorithms.md#stage-2-operation-contracts)
extend this design to project sampling policies and per-representation
collections. Keep graph dependencies visible to the planner even when the
compiler inlines a provider.

A graph connection supplies a resource or orders invocations. A shader
extension point substitutes code **inside** an authored program. Keep these
two operations separate in the manifest and the editor. Ludus already has
typed graph options, explicit program assignments and
[LUSL interfaces and templates](shading-language.md#interfaces-concepts-and-templates).
The proposal uses those pieces rather than adding a second component language
or a shader expression canvas.

| What an author wants to change | Where the choice belongs |
| --- | --- |
| Tint, roughness, cutoff or a texture using an existing binding | Typed material or graph setting data. A value edit reuses the program, layout and pipeline. |
| Algorithm behind an existing stage interface | A named implementation selected by an explicit legal technique tuple. Specialize offline with the concrete implementation. |
| Stage IO, resource layout, attachment/coverage contract or required backend capability | A separately authored technique and pipeline recipe with its own validation. |

The program or technique that exposes a slot owns its stable name, shader
stage, typed signature (including coordinate space where applicable), required
and optional bindings, allowed resource uses and effects, and compatible
profiles. The package lists concrete implementations and maps each legal
tuple to one implementation per required slot. Resolve this mapping in host tooling before compilation;
report the graph node, technique, slot and implementation on a mismatch.
Conformance checks the callable interface. Target reflection checks the
emitted bindings and stage IO. Neither proves semantic equivalence: fixtures
must check effects such as clip, depth and sample coverage. A substitution may
use fewer inputs internally but cannot change the slot's declared external
contract. The runtime receives resolved artifacts and recipes with no slot
lookup or shader linking during drawing.

The [masked color and depth fixtures](../development/render-graph-authoring.md#masked-coverage)
stage one authored coverage function in each cooked package. Both fragments call
it through their explicit entry points. Editing the function rebuilds the
dependent fragments and reuses the vertex stage. An invalid field reference
reports the line in the shared source and preserves the published generation.
Changing only the per-draw cutoff reuses the prepared pipeline.

The pixel test compares the depth exports byte for byte and checks that colored
pixels coincide with covered depth samples. This catches a change to the
silhouette even when both shaders still compile with identical interfaces.
The installed SDK consumer also checks kept and discarded pixels after loading
the cooked masked color graph. See the [qualification evidence for issue
#1315](https://github.com/The-Ludus-Project/Ludus/issues/1315).

[Godot 3](https://godotengine.org/article/godot-3-renderer-design-explained/#shader-abstraction)
used shader effects such as vertex displacement and fragment discard
to decide when geometry could share an opaque depth shader. Ludus expresses
coverage in its techniques. The built-in clustered graph preserves cutouts in
both **Default** and **ZPrepass**. In the prepass, opaque draws use the depth
fragment and masked draws use the shadow coverage fragment with color writes
disabled. A replacement must preserve the same holes in depth and color.
[Check masked coverage in the built-in graph](../development/render-graph-authoring.md#check-masked-coverage-with-zprepass).

The first manifest slot shipped for scene traversal:
[triangle query providers](../development/render-graph-ray-passes.md#bind-triangle-query-providers)
bind one of several `TriangleQueries` implementations per pass through a
generated LUSL entry, with the diagnostics and identity rules above.

Add a manifest slot when a second concrete implementation needs to be selectable
under the same contract. Cross-stage interpolation, stage placement and effect
inference remain separate design questions.
The [renderer sampling proposal](renderer-sampling.md#project-authored-proposals)
uses a project include for its first template and follows this contract when a
graph offers multiple selectable sampling implementations.

Thanks to Simon Taylor, [“Flexible and Extensible Shader Authoring in Frostbite
with Serac”](https://advances.realtimerendering.com/s2024/index.html#serac),
SIGGRAPH Advances 2024, slides 29–39, 44, 47–48 and 55, for typed component
replacement and explicit domains. Ludus keeps stages, bindings and interpolation
under the existing authoring and RHI contracts; it does not adopt Serac's
automatic domain placement or interpolation. Thanks to Navjot Garg,
[“Appearance Editor in Dragon Age”](https://static.graphicsprogrammingconference.com/public/2025/talks/appearance-editor-in-dragon-age/Garg-appearance-editor-in-dragon-age.pdf),
GPC 2025, slides 12, 17 and 36–40, for keeping appearance overrides in shader
parameter data. Ludus starts with its existing typed values; layered character
appearance blocks are outside this proposal.

## Shared schemas and CPU/GPU layout

The [shared scene, material and lighting shader contract](shared-scene-shader-contract.md)
describes typed scene/light access, geometric mesh-emitter sampling and bounded
intersection/visibility queries for authored raygen and closest-hit shaders.
The delivered scene-ray profile keeps NEE and bounce policy in user shader sources.
A full Scene connection selects every data group; expanded Geometry, Materials and
Lights wires retain one scene identity and select the pass's data mask. The
[authoring guide](../development/render-graph-scene-shaders.md#connect-or-expand-a-scene-bundle)
owns the exact delivered workflow and limits.

Define fields, stable IDs, units/defaults, resource kinds and packing policy once
in an authoritative schema. The editor is a view/controller for that source; an
equivalent text source is accepted under the same rules. Generate C++ value
definitions, shader declarations, serialization/upload packing, inspector
metadata and interface/layout identities. Derived files are regenerated and
verified in CI. Do not manually maintain a second shader-side struct.

A restricted shared header is optional when both compilers accept it and every
supported target proves the layout. Single-source semantics do not promise
identical C++/shader bytes. Verify scalar representation, offsets, alignment,
array/matrix strides, matrix order and resource categories from each emitted
target. Use generated target packing where representations differ. Reject
unverified types, unbounded arrays, native pointers and accidental host `bool`
or object layouts at the GPU boundary. CPU generated code follows Ludus types,
include boundaries and exception-free explicit errors.

Separate logical schema identity from target binding/byte-layout identity.
Compatibility is a checked descriptor comparison, not a name/hash match or
equal total byte size. Stable field IDs support diagnostics and declared
migration; they do not authorize reinterpreting old bytes. Logical View/Material/
Draw grouping remains an update-frequency convention, lowered to the verified
Vulkan/Metal/WebGPU/WebGL profile rather than requiring identical descriptor sets.

Engine graph interfaces belong to versioned SDK schemas; game graphs may extend
them through declared material/function interfaces. Ship built-in graph templates
and required shader sources or pin-compatible modules in the authoring SDK so a
game can build a legal composition without recompiling the engine binary.
Shipping runtimes consume cooked packages and need no Slang compiler. Engine
ABI changes still require a host rebuild/restart; custom game schema changes
use a declared adapter/migration or reject activation.

## Deterministic shader and graph build

```text
Saved source snapshot: graph + dependencies + schemas + shader functions
  -> validate configurations/profiles and calculate count/budget report
  -> lower graph and generate schema/binding/entry wrappers + source map
  -> compile selected programs with the pinned shader chain
  -> reflect and validate each emitted target, stage interface and effect uses
  -> package shaders, graph plan, layouts, pipeline recipes and diagnostics
  -> prewarm device pipelines -> admit compatible immutable generation
```

Reuse [the existing pinned shader toolchain](../decisions/0010-shader-toolchain-feasibility.md)
and [GLSL ES lowering](../decisions/0013-browser-glsl-es-shader-toolchain.md).
Extend the current offline helper at its owning boundary; do not replace it with
a second editor compiler. The [native worker](#persistent-native-compilation-boundary)
already reuses an unchanged source snapshot. Independently cached Slang modules
across edits would be a separate optimization with its own qualification gate.
Module/link-time specialization still uses the authored configuration list.

Build keys include canonical semantic graph/configuration data, transitive source
and import hashes, schema/layout policy, entry functions, emitted binding maps,
target/profile/features, all code-generation flags, debug/optimization mode and
compiler/tool/generator versions. Keep editor positions/selection, timestamps,
absolute machine paths and camera/object counts out of shader identity. Separate
per-stage keys, graph-plan keys and pipeline keys so moving a node, editing a
runtime parameter or changing only pass order does not rebuild unrelated shader
code. Source maps/debug-path remapping have their own deterministic inputs.

Preserve source-to-intermediate-to-target provenance and expose Open Source from
generated diagnostics/selected artifacts. Generated-source views are read-only;
editing the owner regenerates intermediates instead of losing changes on the
next cook. Thanks to Rémi Arnaud, "The Game Asset Pipeline," *Game Engine Gems 1*,
chapter 2, sections 2.2-2.3, pp. 24-30, for readable intermediate data, tracked
dependencies and source-directed editing. We use a local shared build service;
COLLADA, DCC round trips and automatic source rewriting are not dependencies.

Use local content-addressed immutable outputs first. Concurrent jobs share only
validated immutable cache entries; each build owns its staging directory and
writable tool state. Hashes are checked against full identities at lookup and
artifact integrity at load. Publication is atomic after all dependencies match
the captured source snapshot. Cancellation/stale revision discards the candidate;
partial output cannot replace the last good package. A missing/corrupt cache
entry causes a rebuild, never a false ready state.

The package records configuration IDs and why selected, dependencies/provenance,
schema and target layout descriptors, shader entry artifacts, declared uses and
effects, pipeline recipes, required capabilities, resource/plan bounds and stable
authored-node mappings. Keep validation/source diagnostics and compilation time/
artifact bytes in a readable sidecar report. Runtime encoding uses resolved
numeric records; no source parser or string search per draw.

| Edit/action | Expected invalidation |
| --- | --- |
| Move a node or change panel layout | Presentation metadata only |
| Change a runtime material value or add a camera using the same graph/profile | Values/frame instance; no new shader configuration |
| Disconnect optional Color without changing the selected technique | Consumer/resource plan; same stage programs and authored pipeline attachment contract |
| Select declared DepthOnly | Select/build its listed programs/recipes; no additional inferred tuple |
| Change pass order only | Validate/rebuild affected plan; reuse unchanged stage programs |
| Connect shader value functions while authoring a new graph revision | Rebuild affected authored stage composition and verify its manifest/budget |
| Change a shared schema or imported shader source | Invalidate transitive affected programs, layouts and bindings; coordinate CPU interface if changed |
| Resize an ordinary target | Resource instance; pipeline only if format/samples/state actually changes |

Package every configuration that content may select during execution; explicit
configuration switching selects a cooked/prewarmed entry or waits outside drawing
for a newly admitted generation. Observed use can prioritize prewarm work, but
observations alone cannot prove the completeness of all runtime choices.

### Attribute variant cost before optimizing (proposed)

**Status.** The host-tool inventory below is delivered in `build-report.json`;
see [Attribute shader variant costs](../development/render-graph-authoring.md#attribute-shader-variant-costs)
for its fields and the masked color and depth fixture record. The
Renderer/RHI device preparation report is delivered as
`RenderGraph::GetPipelineReport`, keyed by the same recipe keys; see
[Device pipeline preparation](../development/render-graph-authoring.md#device-pipeline-preparation).
Cooked runtime generations carry recipe keys for the same lookup. The native
[Qt edit trace](../development/editor-workspace.md#trace-a-shader-edit-to-its-first-paint)
follows a replacement through the selected generation's first paint. Cold and
warm qualification across the consumer journeys remains open.

Today the graph build report records aggregate cache hits/misses, elapsed time,
counts and LUSL lowering details. The authored budget counts bound admission
before cooking; they do not say which root choice caused a costly emitted stage,
or how much device pipeline preparation costs. Keep the distinction visible.

Extend the existing host-tool report with an inventory that links a root
configuration and qualified graph node instance to its effective technique,
stage program, target artifact key and recipe key. Include manifest techniques cooked without a root
route and registered programs that emit nothing. Report distinct authored
choices, resolved stage/target requests, unique compiled keys and recipe keys
separately. Distinguish a cache hit from reuse of a stage already requested in
the same build. Attribute each artifact's bytes once and record compile
duration only for work performed in this build. Keep timing, hit/miss data and
host paths out of package identity. Retain the current admission limits; this
inventory does not introduce a new authored budget.

Report device prewarm duration, first-use misses and resident pipeline count
separately at the Renderer/RHI boundary, keyed by recipe and qualified device.
Report driver memory only when it can be measured; package or shader binary
size is not a proxy for device residency. When a choice adds too many artifacts
or recipes, point to the responsible tuple and show which keys are shared.
A repair can reuse a compatible program, move a value into an existing
parameter, or split an explicitly chosen technique. Dropping a profile or
silently selecting a different technique is never a repair.

Start with the existing build-report and graph-build tests. Check a cold build,
an unchanged warm build, a shared-include edit, an isolated stage edit and a
pass-order change that leaves the selected stages unchanged. Use one fixture
with two configurations sharing a stage and check that both routes remain
visible while the stage is charged once. Check
that a runtime value change does not request another compile or device
pipeline. Then record cook duration, artifact bytes and first-use/prewarm
evidence for the same fixtures plus a representative project on the same
host, device, toolchain, and profiles. Keep local artifact cache state separate
from driver cache state. Use those results to select work; this proposal sets
no performance threshold without a baseline.

Thanks to Lukas Feller,
[“Lessons Learned from Shipping a GPU Particle System”](https://static.graphicsprogrammingconference.com/public/2025/talks/lessons-learned-from-shipping-a-gpu-particle-system/Feller-lessons-learned-from-shipping-a-gpu-particle-system.pdf),
GPC 2025, slides 38–51, for separating compile cost, binary size and pipeline
memory. Enshrouded's numbers are workload- and device-specific. Its attempt to
combine all expressions also produced oversized, unstable shaders. Compare a
data-driven version and a bounded specialized version when the choice affects
GPU work; neither a larger shared shader nor more variants wins by default.

### Particle parameter iteration

Brandon Whitley’s
[*The Destiny Particle Architecture*](https://advances.realtimerendering.com/s2017/Destiny_Particle_Architecture_Siggraph_Advances_2017.pptx)
(SIGGRAPH 2017, slides 62–74, 82–85, 96–106, 109–124 and 153) separates
simulation state from appearance. Bungie hot-reloaded valid parameter
expressions as bytecode and baked costly expressions into shaders offline.
Adding or removing nodes still incurred shader compilation, and baking
increased shader count. On Bungie’s GPU, evaluating eight splines for 10,000
particles took 0.620 ms through the interpreter and 0.023 ms with baked HLSL
(slides 106 and 119). Those figures measure expression evaluation only.
Thanks to Whitley and the Bungie FX and graphics teams for documenting the
distinction between edit latency and execution cost.

For Ludus, keep emitter lifetime and motion state with the particle consumer
and evaluate appearance from explicit inputs. The
[World demo’s first burst](https://github.com/The-Ludus-Project/Ludus/issues/1427)
will establish a bounded CPU and direct-raster baseline using presentation
events from completed ticks under the
[gameplay presentation contract](gameplay-foundations.md#calls-commands-events-and-asynchronous-results).

A value edit stays on the existing parameter path. If a named effect needs live
expression edits beyond typed values or curves, or evaluation has a measured
frame cost, compare a bounded data evaluator for one appearance parameter with
the direct path. Use the same typed expression and inputs if a cooked Slang
version is justified. Keep structural edits on the existing graph build and
publication path. Measure edit-to-visible latency in the selected World
viewport, then check the same saved effect independently through Play and a
Release app built with the [installed SDK](../development/project-sdk-workflow.md#configure-build-run).
For shader specialization, apply the cook, artifact and prewarm measures above.
The [particle expression experiment](https://github.com/The-Ludus-Project/Ludus/issues/1514)
owns the acceptance criteria.

## Pipeline readiness and execution

Separate shader configurations from pipeline recipes and device pipeline objects.
Different vertex layouts, attachment formats, sample counts or fixed state can
require distinct pipelines without another shader program. Authors bound their
admitted pipeline state/profile combinations too. Pipeline keys include exact
shader versions, binding layouts, vertex interface, topology, raster/depth/blend
state, formats, samples and permitted specialization values; compare complete
canonical descriptions after hashing. Extent, camera ID, target handle and
ordinary uniform values normally do not belong in the key.

A portable recipe manifest supplies prewarm requests. Driver caches are optional
device/driver-qualified accelerators, not portable source truth or a promise of
zero cold compilation. Track Missing/Pending/Ready/Failed independently from
shader-package status. Required pipelines must be Ready before activating the
candidate route. Optional effects use an authored ready fallback or explicit
pending/unsupported status. The diagnostic error route itself must be prewarmed.
Draw encoding never blocks on compilation or constructs a new pipeline key.

The [pipeline and pass resource contract](renderer-systems.md#render-pipeline-and-pass-resources)
defines reuse across graph instances, acquisition of device pipelines and
retirement when a graph generation is replaced. The graph retains ownership
of invocation bindings and dependencies.

Select observable execution dependencies before checking bound inputs or lowering
pipeline capabilities. Export/Present operations, root interface outputs and
explicit active-camera routing obligations are roots. Retain nested effects;
expand only consumed subgraph output branches while preserving the retained
subgraph's declared input contract. Required-output consumer checks count live
consumers. Pruning never edits source nodes or wires, and never changes a live
pipeline's declared attachment/shader contract. Structural cycles, invalid wires
and imports remain source errors even outside the execution selection.

Lower the selected dependency graph to a deterministic author-visible serial order first:
dependencies constrain order, explicit order edges express semantic order, stable
authored ordinals break remaining ties. Reflection and declared uses must agree.
Widen conservative ranges when exact uses are unavailable. Keep streaming
outside the frame graph with explicit imported readiness.

Cache plans by topology/configuration/profile/resource compatibility. Bind fresh
scene/view data and imported resources each frame, retaining exact versions.
Extent-only resize updates checked resource descriptors/pools; shader rebuild is
unnecessary unless an authored specialization depends on it. Still validate
actual imported state, readiness, format/sample changes and completion obligations
on execution. Frame histories are per graph instance/view with explicit reset
conditions. Warm paths reuse reserved arenas and tables; capacity exhaustion
returns a bounded diagnostic rather than allocating without limit or dropping
required draws.

Use exact-descriptor transient pooling with completion proof first. Native memory
aliasing, pass merging/reordering, parallel recording and multiple GPU queues
are later independent optimizations with a serial/non-aliasing control, image/
effect parity, memory measurements and schedule diagnostics. WebGPU pooling
does not imply physical heap aliasing. Every optimization retains source mapping
and can be disabled in a diagnostic execution mode that preserves legal commands.

RG4a delivers that first slice in Renderer's `RenderGraphAttachmentPool`. A
transient backing is an allocation behind logical resources that are neither
exported nor the presentation surface. A graph given a pool leases each transient
backing from it and returns it on Reset; `RenderGraphActivation` owns one pool for
all of its generations. An idle allocation is reused only when its complete RHI
texture description is equal and the ordered submission of its last frame use
(`RasterTextureState::Dependency`) has completed; otherwise the acquisition
creates a new allocation and is reported as deferred. Exports never enter the
pool, because their consumers may retain views or bindings beyond the graph, and
surfaces allocate nothing. Idle capacity is explicit and evicts the least recently
released entry; idle entries keep their RHI records and bytes until reused, evicted
or trimmed. The null-pool `SerialControl` path is the pre-RG4 allocation behavior
and encodes the same commands.

The compatibility RGBA8 image of a depth-only backing is kept. RHI attachment
textures always pair a color image with private depth, `RasterPassDescription`
has no depth-only form, and every raster pipeline targets one to four color
formats. Removing it needs a depth-only RHI attachment and color-less pipelines
on every backend, which is RHI work outside this slice. The original RG4a
measurement used cooked generations rewritten with unexported scratch backings.
A cooked [bilinear upscale](../development/render-graph-authoring.md#run-a-bilinear-upscale)
now has a sampled intermediate. Its color and private depth share a backing
that can enter the pool when both aspects stay internal.

Hans-Kristian Arntzen's [“Render graphs and Vulkan — a deep dive,” August 2017, “Render target aliasing”](https://themaister.net/blog/2017/08/15/render-graphs-and-vulkan-a-deep-dive/#render-target-aliasing)
describes reusing an image within a frame when logical lifetimes do not overlap.
Ludus's current pool returns a backing when its graph releases it and checks
submission completion before reuse. The
[authored bilinear Metal qualification](../development/render-graph-authoring.md#qualify-an-authored-bilinear-intermediate-on-metal)
compares the full exported image with the serial control and records the cost
of retaining those intermediate backings across generations.

### Logical resource uses and submitted work

The authoring compiler and the [RHI ordered graph](rhi-gdi.md#pass-declarations-and-deterministic-compilation)
answer different questions at different points in a frame's preparation.

| Boundary | Records and authority |
| --- | --- |
| Validated authoring plan | Expanded instance IDs, selected operations, logical resource versions, declared uses and output roots. The compiler owns source validation, initialization and camera-route checks. |
| Cooked plan | Bounded numeric records, pipelines and source labels. Profile lowering owns compatibility, including the mapping of logical color and depth to a shared attachment backing. |
| Prepared frame and RHI | Renderer supplies ready pipelines, scene/view data, physical bindings and leases. RHI validates supported commands and uses, owns backend synchronization and tracks accepted submissions through completion. |

The text plan dump derives the first and last serial operation that touches
each logical resource from the same records that keep resources in the plan.
It lists Export and Present roots separately, with the versions they observe.
An initialized import may go directly to a root without a pass. A texture used
only to compute an extent supplies metadata and has no GPU use in the plan.
The intervals are inclusive operation numbers for the selected configuration.
Logical color and depth can share backing, and histories, exported views and
presentation can remain in use beyond the last listed operation. Use actual
physical bindings, consumer leases and completion to establish retirement.
See [the plan dump](../development/render-graph-authoring.md#initialization-versions-and-order).

Execution is currently profile-specific. The authored ray sequence already
builds an `OrderedGraph` through `BuildGpuGraphSequence`, including a visibility
raster producer when required. `RenderGraph::State::EncodePasses` also issues
standalone raster and upscale commands through their own renderer paths. The
offline plan therefore covers more than any single runtime `GraphReport`.

**Ordered-graph pilot.** `RenderGraphExecution::OrderedGraph` lowers a cooked
offscreen chain of static ColorAndDepth passes and bilinear upscales with their
Exports to the existing RHI ordered graph; the direct path stays the default
comparison control. `RenderGraphExecution::MergedOrderedGraph` compiles the
same lowering with the RHI's adjacent raster pass merging (RG4b), so the serial
ordered graph is its control and the two differ only in that compile option.
Renderer builds the pass from the prepared view's retained draw packets and
declares the uses of the actual bound attachment, instance and mesh buffers.
`RenderGraphExecutionReport` keeps the mapping from cooked pass index to RHI pass
ordinal, and from each logical resource to its physical RHI resource and the
cooked passes of its lifetime. It also reports the physical pass groups (first
loads, last stores, a later sampling pass and whether an export ends the group),
the reason each cooked pass starts a physical pass, with the operation, logical
resource and plan-dump version that force a boundary, and the planned attachment
load, store and sampled bytes. Packet and use limits are checked against the
device's storage limits between frames, before the graph exists, so a rejection
records nothing and the last drawable output remains. The plan is rebuilt for each
frame and uses the existing RHI state and completion ledger with the direct path.
GPU tests qualify color/depth readback parity, the source-mapped report, the
capacity rejection and repair, same-frame and delayed export consumers, frames in
flight and resized generations. See
[the pilot guide](../development/render-graph-authoring.md#lower-an-offscreen-pass-to-the-ordered-graph-pilot).

Passes that a merge could join declare the union of their chain's read-only
buffer uses, because the RHI merges only passes whose declared uses match; the
union is deduplicated across passes and changes no submitted draw. Widening the
profile to materials and uniform values needs declared uses for every material
texture and uniform range. Measure CPU preparation and recording cost before widening. Native
aliasing still requires physical lifetime and memory evidence under the RHI
contract.

## Editor interaction, diagnostics and hot reload

Provide one Renderer workspace over the shared document/command core. The graph
canvas, node inspector, schemas and shader source editor use stable IDs and one
save/undo/conflict policy. Show function, execution and resource domains visually;
reject illegal links with actionable reasons. Double-click a subgraph to navigate
its source; edits create a draft/new asset version rather than secretly mutating
all imported runtime instances. Expose configuration choices and their count/cost
before build. Create GPU Work offers the three pipeline types. The selected node's
canvas Details and inspector share Inputs, Outputs, Shaders, Pipeline State and Invocation editing;
adding/removing/retyping ports is a semantic edit with stable IDs, undo and
mapped validation diagnostics. Diagnostics carry stable node/port/direction or
field keys, independently of human-readable labels. The shared validator collects
bounded independent failures between validation phases and stops before dependent
analysis can produce cascades. Resource lowering remains transactional and
fail-fast. The editor displays each structured issue once with expected/actual
values and repair guidance, and navigation rings its port or focuses the shared
canvas field control without editing the document. See the
[mapped diagnostics contract](../development/render-graph-authoring.md#mapped-diagnostics)
for payload fields and limits. Removing a connected port reports the affected
links and requires an explicit draft edit rather than silently retargeting them.
Shader assignments open their source in the existing source editor. Stage
interfaces remain inside the pipeline node instead of appearing as independently
scheduled passes on the execution canvas. Completed edits enter the undoable
package draft directly. **Convert to Graphics Pipeline** is an explicit legacy
conversion. **Save** publishes the draft. Layout-only edits do not compile.
Parameters follow their declared runtime update paths. See the
[current pipeline controls](../development/render-graph-authoring.md#author-pipeline-nodes).

For the proposed [rendering workspace](editor-gui-systems.md#rendering-workspace-composition),
derive Shader API, completion and binding navigation from the same accepted
draft, caller and program context. Invalidate affected results on port, link,
variant, include or assignment changes. While analysis catches up, mark prior
results stale and reject completions from the previous context. Distinguish
draft declarations from reflection verified for a particular compiled artifact.
Only offer navigation when a binding maps unambiguously in that context.

Adding a stage can create a manifest program and source or explicitly reuse a
compatible assignment. Check generated IDs and paths across the whole package
on creation and rename. Show all affected users before changing shared code.
Preserve authored bytes when an interface changes. Preview a required repair
as a diff, name the affected files and links, and default to Cancel. Commit an
accepted repair and initiating edit as one undo step. On rejection keep the
accepted draft, report the cause and repair in the initiating control (including
modal Details), and clear it after success. An incomplete but admitted draft
can still fail validation. Keep its diagnostics separate from the visible frame.

Configuration-interface editing prepares a bounded package snapshot before
publication. Existing row identities supply explicit input/output rename maps;
array order never implies a rename. Preparation rewrites both ends of affected
links before checking candidate endpoint types, including links between two
instances of the same child. Removed or incompatible uses disconnect; compatible
uses survive. Affected configuration output sources clear when incompatible,
while their declarations and required-consumer flags remain stable. Repairs do
not recursively change enclosing output contracts or alter pipeline declarations.
All direct callers in every loaded graph file/configuration participate in the
same document-history commit, undo/redo and multi-source save. Unaffected draft
links and unchanged file bytes are preserved. Malformed graph JSON, ambiguous
rename maps and package byte-limit failures reject without mutation. The dialog
previews the same preparation before Apply, with bounded details in a scrollable
area; Cancel makes no document edit. Canvas activation and the inspector use
the same dialog and document command. Raw Source edits and changes to an
instance's selected asset/configuration remain explicit, separately validated
edits. See the [interface editing guide](../development/render-graph-authoring.md#edit-configuration-inputs-and-outputs)
for the authoring workflow and identity restrictions.

Canvas annotations are a read-only projection of the displayed draft. A bounded
activity inspector mirrors observable-root selection (including nested effects,
active cameras and the retained-subgraph input contract), with compiler-selection
parity regressions. Standalone library inspection assumes every exposed output
is requested. Structural uncertainty and import recursion produce Unknown rather
than a false inactive claim; this projection never admits execution. Size labels
reuse connection-check resource inference through writable targets and nested
bindings. View-relative dimensions use the current World drawable reference,
runtime integer-ceil rounding and extent bounds, or stay symbolic when that
reference is unavailable. They do not describe the last presented generation.
Port hover during a drag calls the existing connection pre-check, caches its
result until the hovered endpoint changes, and displays its reason before drop.
Annotations and hover state own no document history, compiler jobs or GPU state.

Build, Preview and Apply to Session are explicit actions. Background compilation
is an opt-in preference and never implicitly saves drafts or applies stale output.
Jobs capture project epoch, document/dependency revisions, target and request ID;
the GUI thread never waits for a compiler, device or host shutdown. Unsaved preview
uses an explicit immutable draft snapshot visibly distinct from saved content.
The trusted authoring preview owns a separate scene/view/resource instance; live
gameplay rendering remains behind the existing out-of-process GameHost boundary.

Three inspectors make failures traceable:

| Inspector | Required information |
| --- | --- |
| Build/configurations | Declared/selected configurations, per-target shader and pipeline counts, cache hits/misses, rebuild reason, provenance and source diagnostics |
| Compiled plan/resources | Authored-to-lowered path, execution order, resource versions/ranges, initialization, clear/load/store/resolve, lifetimes/retained bytes and hazards |
| Coverage/frame | Camera/output routes, missing draw items and rejection reasons, chosen material/technique, pending pipelines, fallback usage, CPU/GPU timings and capture labels |

Generated code diagnostics map to authored function/file/line and nested node
path. Retain an inspectable generated-source view, configuration comparison and
machine-readable plan dump for regression reproduction. Label GPU captures with
asset/configuration/node IDs and generation; resource previews explicitly show
format/color/depth interpretation and any extra readback/retention cost. Keep
instrumentation bounded/opt-in and use existing logging/profiling rather than
another telemetry service. A diagnostic serial execution mode aids comparisons
but cannot conceal declared effects or invalid initialization.

Preview and live execution use the same cooked configuration, Renderer/RHI
contract and target profile, with explicit scene/view differences. Compare a
frozen fixture through both paths; a thumbnail-only approximation is not live
parity evidence. Share immutable shader packages and resource leases across
preview instances where the device permits; clone small parameter values, not
textures or GPU programs. Preserve intentional shared parameters through explicit
versioned bindings. Thanks to Curtiss Murphy, "Support Your Local Artist: Adding
Shaders to Your Engine," *Game Programming Gems 7*, section 7.4, pp. 541-554,
for in-engine iteration, program/parameter separation and the duplicate-texture
failure example. We use typed versions and existing host lifetimes instead of
his singleton/prototype class hierarchy and direct reload/reassignment.

Reload stages a consistent graph + shaders + layouts + bindings + pipeline set.
Require complete dependencies, profile/coverage admission and ready required
pipelines; publish at a frame boundary. Failure keeps the prior generation and
its diagnostics visible. Retire old GPU resources through RHI completion and old
game callbacks through GameHost quiescence separately: neither proves the other
is safe. Host-owned copied values/validated handles survive module unload;
persistent plans never retain pointers into game memory.

If a CPU schema changes, rebuild its generated game interface and stage a
compatible game generation/adapter before activation. If coordinated activation
is not available, return RestartRequired instead of publishing incompatible
halves. Built-in engine schemas stay compatible with the running SDK; loading a
new game shader package cannot mutate a compiled engine ABI. Browser dynamic
game-module reload remains subject to its existing documented limitations.

Activation runs beneath the browser host's frame on emscripten's default 64 KiB
stack. `RenderGraphPrograms` is tens of KiB, so `Stage` builds it in heap storage,
and the browser build rejects `render_graph_activation.cpp` frames over 16 KiB.
Hosts should hold compiled-header programs the same way. The RG3 browser
consumers link with `-sSTACK_OVERFLOW_CHECK=2`, so an overflow names its frame
instead of silently corrupting the allocator's static state.

Parameter migration retains a value only when stable field identity, type,
meaning/units and declared conversion agree. A renamed label is metadata; a
changed semantic field requires explicit conversion/default and a visible diff.
Do not match by similar names or reinterpret bytes. Preserve the saved document
and last valid runtime values on conflict. Thanks to Christopher Maughan,
"The Design of FX Composer," *GPU Gems*, chapter 30, sections 30.3.1 and
30.6.2-30.6.4, for parameter reconciliation and separate device-independent
compilation/device instantiation. We retain strict migration and prewarm
admission instead of its COM plug-ins, separate device per panel and lazy
ApplyToDevice path; see the [review](renderer-systems-gems-review.md#render-graph-and-shader-authoring-follow-up).

## Contemporary cross-checks

These are focused documentation checks, not proof that another engine's complete
architecture fits Ludus or that current features exist on our pinned tools.

- Thanks to Yuriy O'Donnell, **FrameGraph: Extensible Rendering Architecture in
  Frostbite**, GDC 2017, PDF pp. 17–18 and 26–27. The pass/resource visualization
  and first/last-use scan motivate the logical use report. Frostbite computes
  its intervals from a per-frame setup. Ludus derives the offline spans from
  a saved configuration and checks physical uses at execution.
  [GDC session](https://www.gdcvault.com/play/1024045/FrameGraph-Extensible-Rendering-Architecture-in)
- Thanks to Natalya Tatarchuk, **Evolution of Programmable Models for Graphics
  Engines**, HPG 2017, PDF pp. 67–71, 107–128 and 139–150, for placing pass-level
  iteration in project space while retaining native culling, batching and
  command generation. Ludus uses typed graphs and offline shader packages for
  this boundary. A host-tool regression reorders two independent raster passes
  and checks that the cooked plan changes while stage artifacts, recipe keys
  and CPU interface identity stay stable. The Destiny examples also motivate
  measuring whether skipping an empty skin diffusion pass saves GPU time on a
  representative scene. Any prototype must define which initialized resource
  version later passes read on the skipped route.
  [HPG slides and speaker notes](https://www.highperformancegraphics.org/wp-content/uploads/2017/Special-Session/HPG2017_EvolutionProgrammableModels.pdf#page=67)
- Thanks to Zhenglong Zhou and Huabin Ling, **Render Graph, a Data Oriented
  Approach**, GDC 2023, slides 15–19, 22 and 27–29. The command/dependency
  layers and debug-copy example show how an inspectable description can support
  tooling independent of command encoding. Ludus derives a read-only report
  from its existing plan and uses profile lowering to bind execution. A capture
  that needs a new consumer must declare it in a checked candidate so its lifetime
  reaches RHI. Consider broader graph abstractions or layout changes after
  measuring pressure on the current bounded records.
  [Cocos presentation](https://forum.cocos.org/uploads/short-url/sw7bwJFORQLAJ2p5ezFZQJwOgs3.pdf)
- Thanks to Arseny Kapoulkine, **Writing an Efficient Vulkan Renderer**,
  *GPU Zen 2*, §4.6. Declared dependencies in a predictable order and readiness
  imports from streaming fit the existing serial baseline. Backend-specific
  barrier placement remains with RHI.
  [Author's edition](https://zeux.io/2020/02/27/writing-an-efficient-vulkan-renderer/#frame-graphs)
- Thanks to Epic Games, [Render Dependency Graph](https://dev.epicgames.com/documentation/unreal-engine/render-dependency-graph-in-unreal-engine),
  especially Debugging and Validation: declared resource dependencies, lifetime
  visualization and individual optimization controls inform our compiled-plan
  inspector and serial control. We keep checked lowering/RHI validation active;
  an optimization-disabled run can change memory/timing and mask concurrency
  failures, so repeat the optimized path separately. We do not import its
  immediate-mode C++ setup API or infer shader variants from graph liveness.
- Thanks to Epic Games, [PSO Precaching](https://dev.epicgames.com/documentation/en-us/unreal-engine/pso-precaching-for-unreal-engine),
  Global Shader PSO Precaching: authored compile eligibility and narrower precache
  eligibility are distinct. Ludus reports selected required recipes versus the
  full legal build manifest and measures first-use misses. Runtime observation
  audits manifest completeness; it cannot manufacture undeclared shader choices.
- Thanks to the Slang authors, [Using the Reflection API](https://shader-slang.org/slang/user-guide/reflection.html)
  and [Link-time Specialization and Module Precompilation](https://shader-slang.org/slang/user-guide/link-time-specialization):
  type versus target/context layout motivates generated packing; module reuse is
  a later build optimization under the same manifest. Keep our own compiler,
  options and dependency compatibility checks for distributed precompiled SDK
  modules; a source-absent module's freshness result is insufficient. Qualify
  these APIs on pinned Slang before adoption; no toolchain update is implied.
- Thanks to the Khronos Group, [Vulkan Fragment Operations](https://docs.vulkan.org/spec/latest/chapters/fragops.html),
  shader termination, depth replacement and multisample coverage: depth-only
  techniques must preserve relevant fragment work. Separately verify each
  admitted backend; Vulkan stage omission does not establish portable support.
- Thanks to Tim Cooper, **Scriptable Render Pipeline Overview**, Unity Blog,
  31 January 2018, sections "Culling in SRP", "Filtering: Render Buckets and
  Layers" and "Draw Settings: How things should be drawn". SRP builds each draw
  request from a camera's cull result, a filter (a material render-queue range
  and a layer mask) and draw settings (sort order, per-object data, instancing
  and a shader pass name), then issues it as one batched call. Ludus likewise
  keeps culling, batching and command generation native, and routes items to
  techniques by material family and role. It does not derive the filter from a
  material's queue number: coverage class is a required contract that a query
  filter must not hide (see [scene coverage](#cameras-reusable-raster-graphs-and-scene-coverage)).
  In a flat `RendererStatic` graph, a second Graphics Pipeline can
  [select `Transparent` items in `BackToFront` order](../development/render-graph-authoring.md#select-and-order-draw-items).
  It loads the opaque pass's color and depth, blends premultiplied color and
  leaves depth unchanged. The default lit graph cannot use this unlit pass.
  Coverage still reports intended items that no pass draws. The scene-interface
  functions a compiled kernel calls determine which per-object data it needs.
  [Archived post](https://web.archive.org/web/20180202205816/https://blogs.unity3d.com/2018/01/31/srp-overview/)
- Thanks to Aras Pranckevičius, [**Programmability of Graphics Pipelines**](https://aras-p.info/texts/files/2018-i3D-ProgrammabilityOfGraphicsPipelines.pdf#page=58),
  I3D 2018, slides 58–66, for separating project control of passes from native
  culling and drawing, and illustrating pipelines with different hardware
  requirements. In Ludus, the project can author a compute configuration and
  [ordered raster alternatives](../development/render-graph-authoring.md#choose-a-browser-raster-fallback)
  over the same World. When WebGL 2 cannot run the request, the renderer selects
  the first compatible alternative or reports the missing capabilities. The
  saved request survives so a later WebGPU launch can use it again.

## Delivery, optimization gates and acceptance

| Stage | Deliverable | Required acceptance |
| --- | --- | --- |
| RG0: contract vertical slice | Saved/imported raster graph, explicit ColorAndDepth/DepthOnly choices, camera target routes and CLI validator | Same graph to offscreen/Present; recursion/type/initialization failures; no implicit variant on disconnected Color; serial plan dump |
| RG1: build integration | Shared schemas, existing shader-helper extension, packages and local incremental cache | Target layout/entry fixtures; deterministic clean builds; correct transitive invalidation; corrupt/cancelled/stale build preserves prior output; configuration and pipeline bounds |
| RG2: Renderer integration | Scene matching, coverage reports, ready pipeline admission and error route | Mixed layouts/material slots; missing/conflicting roles; alpha/deformation/depth parity; capability rejection; no compile during draw; streaming/resize/history invalidation |
| RG3: editor and reload | Graph/schema/source editing, preview, undo/save, diagnostics and atomic version activation | CLI/editor equivalent result; mapped errors; draft/save separation; failed reload old pixels preserved; pending pipelines; CPU schema mismatch/migration and unload/completion lifetime fixtures |
| RG3a (delivered) | Typed document/undo/save, source editing, mapped diagnostics, runtime generations and native activation | All RG3 acceptance fixtures above, without visual canvas or in-editor GPU preview |
| RG3b (delivered) | Node canvas and trusted in-editor preview of the activated generation | Preview/live parity on a frozen fixture; pending/failed preview keeps the last drawable view |
| RG4: measured scheduling/memory work | Optional pooling improvements, merging/aliasing/parallel paths individually | Identical serial-control pixels/effects and actual retained memory; named native/browser profiles; repeated resize/reload and frames in flight; unsupported paths explicit |
| RG4a (delivered) | Exact-descriptor transient pooling with completion proof and a serial control | The RG4 acceptance above for pooling alone; no heap aliasing, pass merging, parallel recording or async queues |
| RG4b (delivered, opt-in) | Merging of adjacent compatible offscreen raster passes, selected per graph beside its serial ordered-graph control | The RG4 acceptance above for merging alone, plus a sampled-read control that stays split and names the operation and resource version that force its boundary; enabled for a workload only on repeatable GPU benefit |

RG0 is delivered in `ludus_tools.render_graph` and the installed `ludus
render-graph` CLI. It saves/imports a reusable raster asset, selects explicit
ColorAndDepth/DepthOnly configurations, validates typed connections, defined
resource versions and active camera routes, and emits an inspectable deterministic
serial plan. The same asset connects to offscreen Export or Present contract
roots; no implicit shader configuration arises from an unused Color output.
All closure interfaces are checked; resource initialization and camera routes
require a selected closed root. The plan reports ShaderBuild, DeviceCapabilities,
SceneCoverage and GpuExecution pending. ShaderBuild is discharged by the bounded RG1 package build; the other checks are RG2 integration gates,
not checks that an offline contract validator can establish. RG2 now maps logical
depth to RHI private depth allocations and qualifies completion-gated depth exports.

RG1 is delivered in `ludus_tools.render_graph_build`, the installed CLI and the
existing SDK shader-helper boundary. It generates scalar/vector shared schemas,
read-only uniform bindings and entry wrappers, independently validates target
packing/stage links, cooks explicitly enumerated raster techniques and bounded
portable pipeline recipes, and publishes content-addressed generations through
one atomic pointer. Program caches check full identities and artifact integrity;
source/tool snapshots, cancellation and failed jobs preserve prior publication.
See [source format, admitted profile and acceptance](../development/render-graph-authoring.md#build-explicit-shader-packages-rg1).
This initial profile rejects unqualified matrix/array/resource/stage extensions;
shader packages do not establish device pipeline readiness or GPU execution.

RG2 is delivered in Renderer’s `RenderGraph`, the neutral `RenderGraphFormat`
records and the shared `render_graph_execution` lowering service. It admits one
bounded static opaque configuration, prewarms the existing Renderer contexts,
scans every intended item/material slot per camera/role before visibility culling,
and serially encodes Ready views. Reports distinguish covered, unsupported,
conflicting and explicitly excluded items. The editor policy can use existing
prewarmed magenta overlay geometry or explicit bounds proxies; these remain
unsupported and never establish depth coverage. The shipping policy rejects
incomplete coverage while preserving the prior drawable extraction.

The execution profile uses RGBA8, Depth32, one sample, conventional Less with
depth writes and the Renderer’s six-location static instance interface. A finite
reverse-Z camera draws the mirrored Greater comparison when every pass is a raster
scene pass outside the visibility codec or an image operation
(`RenderGraph::CanUseReverseDepth`), and the exactly equivalent conventional camera
otherwise; see the [World viewport preview](../development/render-graph-authoring.md#preview-a-cooked-generation).
Within a material family, ColorAndDepth and DepthOnly share the exact geometry stage;
opaque depth fixtures qualify the authored void coverage function. Transparency,
deformation, arbitrary vertex layouts, infinite-far cameras, imported images and
history remain explicit admission failures. Extent-only resize uses the staged
resource/scene replacement described in the size workflow. Thus an exported depth graph is not
automatically a compatible pre-Z for an arbitrary subsequent shading pass. No
error shader or output-driven permutation is synthesized. The installed CMake
helper and CLI emit identical typed plans with static shader storage, without a
runtime JSON parser or shader compiler.

Techniques may read RG1 scalar/vector uniform bindings. Lowering merges each
technique's per-stage reflected layouts into neutral binding, per-target block
and per-target field records; a slot shared by both stages must have one schema
and layout. Items supply logical float values laid out by uniform schema, and the
generated header names each field's offset. Renderer packs them with the selected
backend's target layout, deduplicates equal value sets into immutable uniform
buffers and binding snapshots, and keeps equal sets instanced. Values are runtime
data: changing them republishes an extraction, never a shader configuration.
Per-view values, matrices, arrays and raster texture/storage bindings remain unqualified.
Native ray storage uses the separate graph-owned interface described below.

An explicitly authored `DefaultMasked` raster material selects
`DefaultStaticMasked` techniques. Its DepthOnly fragment is a separately authored
coverage function. Build, lowering and Renderer admission all reject the opaque
void depth function in that role, and masked color and depth must share their
family's geometry stage. Coverage is matched per family: masked techniques cover
only `Masked` items, opaque techniques only `Opaque` items, and an item is never
redirected to the other family. Depth parity fixtures compare the two techniques'
exported depth byte for byte and their color coverage pixel for pixel. Equal-depth
pre-Z followed by shading still needs an `Equal`/`LessEqual` recipe profile, which
is not admitted.

Scene/camera replacements publish only when their retained resources are Ready.
Candidate reports and the last drawable revision are distinct, including when a
newer rejection arrives while an older candidate is pending. A view-relative extent
change stages replacement attachments and a fresh extraction in the same graph,
without preparing shader/pipeline contexts again. Caller-reported physical surface
extent is checked before acquisition and actual extent is checked again afterward. History/import modes
are rejected instead of retaining stale resources. RG2 bounds three retained
scene candidates (current, pending, preparation), plus RHI retirement of actual
GPU uses. It conservatively completion-gates reuse of export allocations; export
consumers must complete before another render, resize publication or reset.

Current RHI private depth is physically paired with color: depth-only offscreen
allocates a compatibility RGBA8 image alongside depth (kept by RG4a, see above). Renderer contexts also
prewarm their existing finite surface/offscreen, overlay, reverse-Z and composite
states; package recipe counts describe authored recipes, not those additional
physical Renderer PSOs. Export consumers can be prewarmed against allocation/aspect without claiming
valid pixels. Encode contributes to the caller’s existing frame; that caller
confirms the actual submission after composing the consumer. Whole-frame Render
uses existing RHI surface acquisition/clear/presentation rules. Distinct logical
depth images cannot share one physical depth, and a plan has one surface owner.
RG2 itself claims no aliasing, pooling, async scheduling, reduced allocation or
performance improvement; RG4a's measured pooling results are recorded separately. See
[RG2 usage, qualified scope and evidence](../development/render-graph-authoring.md#execute-cooked-static-graphs-rg2).

RG3a is delivered in the shared `render_graph_authoring` service, `render-graph
cook-runtime`/`schema-diff`/`migrate`, the neutral `runtime_package.h` layout,
Renderer's `RenderGraphPackage`/`RenderGraphActivation` and the editor's Renderer
tab. CLI JSON failures map graph errors to their package-relative source,
configuration, node and expanded instance, and shader-compiler lines to authored
function files; generated-wrapper lines map to their owning manifest program.
The editor edits typed drafts by stable ID with bounded undo and conflict-checked
explicit save, and runs the same CLI backend on immutable draft snapshots, so a
draft and its saved equivalent produce identical plans and errors.

A `.lurgrt` runtime generation carries the RG2 numeric plan, cooked stages and a
CPU interface identity; decoding copies the bytes, so an unloadable module can
release its buffer immediately. Activation stages a candidate beside the drawing
generation, prewarms it, requires it to prepare the latest accepted extraction,
and publishes it only inside `Poll` between frames with no unconfirmed encoding.
The CPU interface identity covers the vertex/instance schema, the static inputs,
and the per-draw uniform schemas with every target layout that packs them, so a
changed uniform schema or layout returns RestartRequired. The exact built-in
visibility extension (`Primitive` and `DrawInstance`, both `Float2` at locations
6/7 with semantics `TEXCOORD4`/`TEXCOORD5`) shares the static host contract: the
renderer already owns and fills both vertex stream layouts. Cooking retains the
base schema verbatim, normalizes only that complete suffix, and counts identical
vertex inputs once, whatever the shader pair or target: the host packs one stream
for every target, so a manifest's `profiles` list does not change the identity
and a Metal-only graph matches a Metal/WGSL host. Shader artifacts
and serialized input records retain all eight visibility locations. Other field
names, types, semantics, locations, order and extensions remain distinct; uniform
schemas, bindings and target layouts are still included without normalization.
A pending, failed or coverage-rejecting candidate leaves the active generation,
its pixels and output revision unchanged; a CPU interface mismatch returns
RestartRequired and stages nothing. The replaced generation is Reset at the
boundary and its GPU uses retire through RHI completion; GameHost quiescence
remains a separate obligation. Parameter migration keeps values only for equal
field identity and type, requires explicit defaults for added or changed fields
and reports dropped values; it never writes sources. See
[RG3 usage and evidence](../development/render-graph-authoring.md#edit-and-reload-graphs-rg3).
Version 4 extends each resource with a view scale numerator/denominator; zero
numerator preserves fixed extents. Versions 2 and 3 decode as fixed-size plans.
Version 3 appends a bounded UTF-8 name for each executable authored pass, shared
by native GPU annotations and Perfetto counters. Version 2 remains readable with
fallback labels. Names are debug metadata, not source expressions; they are
validated and copied without invoking a runtime graph parser. Version 50 carries
one compute kernel per ray program when the ray technique sets
`scene_interface.kernel_linking` to `"PerProgram"`, so each kernel stays under the
2 MiB artifact limit with only its own callbacks; see
[Link one kernel per ray program](../development/render-graph-ray-passes.md#link-one-kernel-per-ray-program).
The byte layout and limits are owned by `render_graph_format/runtime_package.h`.

RG3b is delivered in the editor's Render Graph document, with its node inspector in
the Properties tool window and its preview in the Render Preview tool window. The
node canvas is another view
of the same typed draft: drags commit one layout edit per gesture, links are
pre-checked with the validator's Port/MultipleWriters/TypeMismatch/Cycle codes
before Connect, and double-clicking a Subgraph opens its source. The trusted
preview owns its own RenderGraphActivation on the World viewport's existing
device, fed by that World extraction; it stages a cooked `.lurgrt` only on an
explicit request and replaces its image only with a complete copy of an active
generation's frame, so pending, failed and restart-requiring candidates and a
stopped device keep the last drawable view. The editor host is compiled against
the RendererStatic offscreen fixture's interface; preview/live parity compares
that frozen fixture's cooked generation with its compiled header byte for byte.
Presentation-surface roots stay in the game host. See
[RG3b usage and evidence](../development/render-graph-authoring.md#node-canvas-and-preview-rg3b).

### Pipeline-node authoring migration and qualification

Version-2 graph documents and the editor support all three pipeline record types,
custom port names/types, shader program references, state and invocation editing.
Empty drafts can be saved; execution validation requires complete admitted inputs
and shaders. Compute/ray dispatch, optional graphics stages, procedural draws,
additional resources and arbitrary state remain outside the current graph build
profile and fail explicitly. Existing version-1 documents stay readable without
rewriting on load. The explicit conversion maps each raster execution record and
its selected technique/recipe to a Graphics Pipeline node, preserving stable identities,
connections, shaders, state and configuration choices. Keep `RasterizeGraph` as
its reusable subgraph wrapper. Unsupported or ambiguous conversions report an
error and preserve the source; do not guess defaults or rewrite assets on load.

The shared authored record, CLI validation and editor commands precede further
execution qualification per pipeline type/profile. Acceptance covers empty
saved drafts, adding/removing/retyping ports with undo/save, shader/interface
mismatches, complete state round trips, existing raster asset migration and
unchanged pixels, and failed/pending candidate preservation. Raster fixtures
include procedural input-free draws, Scene/View bindings, color/depth outputs
and per-attachment blending as those execution extensions are admitted. Current
compute/ray fixtures validate bounded draft settings and explicit capability
rejection. Future execution fixtures must verify storage read/write versions,
dispatch bounds, acceleration-structure readiness, shader-group/payload
compatibility and launch/recursion limits. Backend rejection
must be explicit, including targets without optional geometry or ray support.
Existing RG0-RG4 delivery evidence does not qualify these new capabilities.

Run representative native and browser raster fixtures under pinned tools, SDK
consumer checks, warning/format/tidy gates and sanitizers for implementation.
Ray nodes require their own independently negotiated tests. Measure cold/warm
shader builds, invalidation fan-out, unique programs/PSOs, driver creation time,
first-use misses, CPU plan/encoding time, allocations, GPU time and transient/
retained bytes, including p50/p95 and workload/tool/device metadata. Compare
against current Renderer output before claiming improvement. These are acceptance
metrics, not unsupported claims that this proposal is already faster.

The initial design above precedes the targeted article review. Source-informed
refinements and their exact evidence are recorded in the existing
[renderer reference review](renderer-systems-gems-review.md); detailed contracts
remain here rather than duplicated in an editor guide or wiki mirror.

## Persistent native compilation boundary

Runtime shader iteration is supported above RHI through one headless native Slang
worker, shared by editor and native application clients. Build-time and live
requests use the same compiler core and portable packages. Graph/schema lowering
and independent layout validation remain in host tooling; neither CI cooking nor
compiler initialization starts an editor, game session or graphics device.

The compiler owns one thread-confined global session and one bounded immutable
source snapshot. A byte-identical snapshot may reuse its module/session across
target requests. Any source edit replaces the session, preventing Slang's module
cache from returning stale source. A closed in-memory filesystem admits only
captured dependencies. Wire/version/bounds and request identities are validated;
source/compiler errors publish no artifacts. Native compiler identity and library
digest participate in graph cache identity. This follows the Slang authors'
[compilation API session guidance](https://docs.shader-slang.org/en/latest/compilation-api.html),
with a deliberately bounded latest-snapshot cache rather than an unbounded set of
live sessions.

Source preparation, portable artifact publication, runtime-package delivery,
device pipeline preparation and frame-boundary activation remain separate owners.
The native development-game `ReloadSession` owns asynchronous file delivery and
supersession only; Renderer still owns readiness, scene coverage and activation,
and RHI still owns GPU lifetime retirement. The editor applies a background draft
only if its captured semantic source/configuration identity is current. Existing
CPU-interface mismatch continues to mean RestartRequired. Portable shader
compilation does not guarantee device pipeline readiness or remove driver work.
See [native worker setup, limits, workflow and measurements](../development/render-graph-authoring.md#native-shader-worker-and-live-development-builds).

### Module reuse across edits (experiment only)

Thanks to Shannon Woods,
[“Getting to Know Slang”](https://static.graphicsprogrammingconference.com/public/2025/slides/getting-to-know-slang/Woods-getting-to-know-slang.pdf),
GPC 2025, slides 5–13 and 17–21, for using module boundaries to limit repeated
front-end work and interfaces to make specialization explicit. The graph cooker
currently rejects authored module imports and captures literal local includes.
The compiler's normal worker path compiles a translation unit per request.
Its source records that the pinned Slang 2026.1.2 `loadModule` route hung on
graph wrappers. The talk establishes a candidate optimization, not support on
that pin or a reason to relax the source closure.

Use the [cost report](#attribute-variant-cost-before-optimizing-proposed) to
locate repeated expensive cooks, then profile them to separate front-end work
from code generation and validation. Try module reuse only if repeated front-end
work accounts for a material share. Start with one leaf helper shared by two
wrappers. Resolve it from the captured package or installed SDK
snapshot; reject unresolved, ambiguous or uncaptured inputs. A module identity
must cover its resolved transitive source, compiler/backend inventory and
options that affect module compilation. Link/stage identity also includes the
wrapper, entry, concrete specialization, schema and target code generation.
Keep module entries bounded by count and bytes. An edit invalidates all
dependent module and stage entries. Reuse must preserve target reflection,
source mapping, stale-build rejection and package publication.

Compare the existing translation-unit path and the experimental path under a
deadline on the pin. Require equivalent target layouts and behavior, deterministic
artifacts within each path, the expected hit/miss pattern after leaf and wrapper
edits, and a measured improvement on the affected build workload. Run the
source and installed SDK paths. If either route hangs or reflection/coverage
changes, keep the current compiler path and record the reproducer. This gate
does not authorize a toolchain upgrade, a shared compiler service, or a
distributed cache.

## Ordered ray sequences and persistent storage

The editor's ReSTIR configuration importer owns one unpublished package snapshot:
canonical renderer library data supplies its passes/ports; prefixed program/source
records and typed settings merge into the shared manifest. Root insertion also
creates the library and a Subgraph reference. The document owns the single history
commit and subsequent Save transaction. Existing callbacks remain byte-identical;
legacy signatures use the builder's adapters and a custom payload retains fields
while gaining the launch state required by ReSTIR. Collisions/nonempty destinations
fail before publication. Source-tree and canvas menus call this same operation.
The whole-package creator instantiates that same canonical library, avoiding a
second maintained copy of the three-pass wiring. See the
[editor workflow and ports](../development/render-graph-restir-templates.md#use-the-built-in-restir-di-template).

Numeric plan version 6 and runtime package version 9 append a callback-set index
and two persistent buffer-resource indices to each pass. Buffer resources use the
existing resource table with an explicit Buffer aspect: Width is byte capacity,
Height is one, and export/surface flags are forbidden. Runtime package version 11
and numeric plan version 8 add BytesPerPixel to each resource. Zero preserves fixed
capacity; a positive aligned stride with a view policy resolves byte capacity from
the scaled reference pixel count. Resizing stages buffers beside attachments and ray
jobs and publishes them together only at readiness. Versions 9 and 10 remain readable
with fixed-capacity buffers. Serialized
widths derive from the field schema, with no host-padding copies. Earlier hardware
package version 6 remains readable with callback zero and absent buffer slots.
The persistent compute stage role independently selects the extended eight-binding
ABI; legacy compute/image artifacts retain their existing ABI.

The offline builder captures the node-owned callback sets and links a bounded
selector into one compute kernel. Engine interface/payload types and reusable
headers are global; unique callback sources occupy distinct namespaces. A job's
immutable parameters select its callback set without changing shader artifacts
or descriptor layouts per frame. The extended kernel writes current-frame
radiance and advances a uint32 counter. Color averaging and its stop limit require
an explicit [Accumulate node](../development/render-graph-scene-shaders.md#accumulate-ray-samples-explicitly).
Display conversion likewise requires an explicit
[ToneMap node](../development/render-graph-scene-shaders.md#tone-map-ray-output-explicitly).
The logical plan retains both operations and their color resource versions;
execution fuses them into the ray producer in linear-mean, exposure, Reinhard,
sRGB order before the RGBA8 write. Without ToneMap, the graph clamps linear RGB
at that write. In-place version ownership rejects readers of an intermediate
raw version alongside a transformed version. This bounded profile accepts ray
color only; it does not promise a general HDR raster post-processing pipeline.

An [Antialias node](../development/render-graph-scene-shaders.md#antialias-raster-output)
follows ToneMap for a clustered deferred pass and is fused into it: the plan keeps the
node, its order and its resource version, and `Pass::Antialiasing` carries the mode. The
renderer draws the pass into a private image and filters that into the output, so the
graph allocates nothing for it and Off is byte-identical to a graph without the node.
A ray or scene compute image passes through the node with no operation in the plan.
Runtime package version 55 appends one `SpatialAntialiasing` word per pass and is written
only when a pass filters. It implies every earlier capability, so repackaging a generation
that predates version 54's per-face point shadows is rejected with a rebuild request.

Runtime package version 57 declares that the package's lit stages sample
[layered terrain](terrain.md#layered-materials-in-world). It has the version 56
layout and is written when the graph's authored lit shaders reflect that support.
A graph from an earlier package, or one whose ray passes read scene materials,
rejects a World with layered terrain as `RenderGraphSceneRejection::TerrainLayers`
and keeps the shown frame. Worlds without layers still draw with earlier packages.

Runtime package version 58 appends the external input table: a contract version,
stride, capacity, target mask, layout digests and qualified name per input, then
two input slots per pass. It is written only when a pass reads an
[external input](#bind-a-named-read-only-input), so other graphs keep their
package version and bytes.

A [Switch](../development/render-graph-scene-shaders.md#switch-between-color-inputs)
selects a one-based color input during graph compilation. Structural validation
covers all inputs before route selection. Only the selected input creates a
dependency for this consumer. Its initialized value reaches downstream nodes
with the original resource version, camera and producer, so Accumulate can
still fuse into the selected transport. A Switch adds no runtime operation.

Any node can be [disabled](../development/render-graph-scene-shaders.md#disable-a-node).
The compiler checks the authored graph before resolving requested outputs
for each instance. It skips disabled effects and descends only into retained
Subgraphs. Consumers of a disabled output use the paired input's existing
value, with its original producer, resource version and camera provenance.
Ambiguous, missing and undefined sources fail validation. Disabled nodes need
no runtime opcode or package version change.

Numeric plan version 10 and runtime package version 14 append the float32
ToneMappingExposure field after AccumulationSamples. Zero bypasses conversion;
a finite positive multiplier in the format owner's range selects Reinhard and
sRGB. The existing shader parameter exposure component carries that policy,
without a shader ABI expansion. Older packages preserve scene-ray display
conversion at unit exposure and ordinary-ray clamping. Version 13's explicit
accumulation field remains independently decoded; earlier versions keep their
historical accumulation defaults.

RenderGraph owns zero-initialized storage allocations alongside its attachment
ledger. Scene candidates borrow those allocations during preparation, which does
not encode writes. GPU command assembly belongs to the private compiled
`gpu_preview_graph` component: one import/version ledger spans the consecutive
sequence, and only final versions become export/history roots. RHI retains the
actual resources and derives whole-buffer hazards; Renderer does not duplicate
backend barriers or native lifetime state. Discarded/failed candidate preparation
preserves the current generation and buffers. Encoded shader effects are not a
transaction that can roll back individual pixels.

The [authoring guide](../development/render-graph-ray-passes.md#order-ray-passes-and-share-persistent-buffers)
owns capacity, reset, ping-pong, editor and scheduling instructions. This change
provides ordered storage access without qualifying arbitrary authored reservoir
algorithms. [Scene compute passes](../development/render-graph-ray-passes.md#author-scene-compute-passes)
are members of the same sequence: a Compute Pipeline with a Scene input lowers to an
ordinary `RayTracing` pass record whose callback set is one authored kernel, so
package formats and runtime execution are unchanged.
The renderer-owned [ReSTIR DI template](../development/render-graph-restir-templates.md#use-the-built-in-restir-di-template)
uses that storage contract and manifest-owned typed shader constants. Template
creation uses the shared transactional backend; Properties and canvas controls
edit the same draft manifest and require Save/rebuild before activation.
A proposed `ris-projected-solid-angle` template follows the four-pass
`veach-guibas-mis` shape for many-area-light direct lighting; see its
[estimator review](many-area-light-sampling-reference-review.md#template-ris-projected-solid-angle).

### Native structured Buffer ports (proposed)

Ordered scene compute supports one shared structured Buffer per configuration
on Metal, Vulkan and WebGPU. WebGPU uses software traversal. The cooker links readers and writers into separate
shader artifacts and stores the reader callback mask and reflected record
stride. The renderer binds the same allocation through the two layouts and
records the reader against the writer's latest resource version. Metal
hardware ray callbacks can also read the shared record. See
[Buffer sizing and shader access](../development/render-graph-ray-passes.md#access-an-ordered-buffer-by-port-name).

A graph author can pass `resources.Edges` to a helper taking
`RWStructuredBuffer<EdgesData>` and write `resources.Edges[0].Weights[edgeIndex]`
directly. A consumer with a read-only connection receives
`StructuredBuffer<EdgesData>` and can read the same field. Both passes use the
same graph-owned allocation. This extends the
[named Buffer workflow](../development/render-graph-ray-passes.md#access-an-ordered-buffer-by-port-name)
and builds on [the original named Buffer issue](https://github.com/The-Ludus-Project/Ludus/issues/2131).
WebGPU cooks the software writer and reader directly to WGSL. The cooker verifies
the emitted nested members, array strides and storage access against reflection.

Direct3D 12 runs the same software writer and reader as DXIL (issue 2222). DXIL
limits a structured element to 2,048 bytes (`kMaxStructBufferStride` in DXC's
`DxilConstants.h`), and the Sample edge table is 9,232 bytes. A larger record
therefore keeps its authored struct, fields and arrays in LUSL, and the compiler
lowers each access path to a byte address in `{RW}ByteAddressBuffer` storage
([byte-address records](../modules/tooling/shader-language.md#byte-address-records)).
The cooker generates the offsets, strides and word loads and stores from the
authoritative SPIR-V std430 layout, so the bytes match the structured record on
every other target. The ray wrapper selects the lowering with a preprocessor
condition (`LUDUS_DXIL` and a record past the limit), and LUSL callbacks are
lowered both ways and combined under that condition. Records within the limit
stay structured on Direct3D 12. Slang callbacks cannot address a byte-address
record, so the cooker rejects them with a repair: port the callback to LUSL or
choose **Packed words**. The renderer marks the record binding
`RasterBinding::IsByteAddressed` from the cooked stride on every backend. Direct3D
12 then creates writable and read-only raw views of the one graph allocation;
other backends ignore the flag.

**Authoring.** Keep the existing Buffer node, struct picker and named ports.
For a newly configured struct Buffer, **Structured** is the default once the
selected targets and shader languages qualify. **Packed words** selects the
existing view with record `Load`/`Store` and byte-offset helpers. Existing graphs
keep their saved access behavior and can switch explicitly. A Buffer owns the
choice for every connected pass. Port direction supplies the access type.
**Shader API** and completion show the actual shader type, and Go to Definition
opens the shared struct declaration.
Show declared element count, reflected stride and total bytes in Buffer Details.
The shader needs the declared element count for bounds checks. Carry it as
per-dispatch data, accessible by name, so editing capacity can reuse shader
artifacts. `EdgesData.EdgesCount` remains authored data written by the producer.

The canvas and Properties use the same controls and undo operation. An explicit
access change stages the candidate graph with its affected ports and callbacks.
Open those sources with completion for the candidate type so the author can
update a producer and its consumers before Build validates the combined draft.
Publish the validated graph and shader snapshot together. When validation fails,
identify the pass, port, record and target at the point of action, and offer
navigation to the source or access setting that needs repair. Keep the candidate
editable and preserve the last accepted generation and its drawable view.
Test the workflow from the canvas with Properties hidden.

**Linking and binding.** Start with one generated compute artifact per compatible
group. Group by the existing scene pipeline requirements and by each slot's
record declaration, reflected layout identity, access and binding.
Use stable slot assignment for named ports so rearranging their rows can reuse an
artifact. Preserve positional slot identities for legacy callbacks. Reflected,
unused slots can share a group with an otherwise compatible pass. A one-member
group can call its callback directly. This separates the two declarations when a
writer and reader require different resource types. Slang 2026.1.2 rejects an
implicit conversion from `RWStructuredBuffer<T>` to `StructuredBuffer<T>`.
Slang also warns when different resources declare the same binding, and its
direct Metal output gives them distinct arguments. SPIRV-Cross can lower those
aliases to one Metal pointer. That approach needs an alias-aware validator and
native Metal stage lowering, so the first slice uses explicit groups.

Extend the cooked pass with a reference to the deduplicated compute recipe and
its callback selector. Older packages decode to their existing single recipe.
Keep graph scheduling, traversal, resource versions and barriers with their
existing owners. Bind each pass's existing allocation according to the recipe
and activate prepared recipes together at the frame boundary. An access or
layout change uses the existing generation reset and retirement policy. Both
layout and access participate in reflection checks. Require each target's
storage stride and field offsets to agree with the selected layout before
admitting the Buffer. Check the SPIR-V storage decorations and the native Metal
storage declaration, including vector alignment, fixed-array stride and nested
members.
Report an incompatible field with its target-specific offsets and a path to the
shared declaration. Store the verified binding requirements in the cooked recipe.
Validate pass recipe indices, storage access, allocation coverage and existing
limits when opening the cooked package.
The Slang and LUSL authoring paths must agree on resource direction and shape.
LUSL can mirror structured buffer handles in `extern slang` structs. Generate
those declarations for typed graph ports and verify member indexing, helper
calls and read-only rejection before enabling the mode for LUSL callbacks.
The LUSL scene interface exposes the array form of `SampleSceneWeightedIndex`
so callbacks can pass a fixed array of weights directly.

**Cost and acceptance.** Reuse the same allocation for all passes and calculate
its size from the reflected stride and count. Key shader artifacts on the actual
code and binding contract. Keep allocation identity, element count, pass order
and graph instance names out of stage keys. Reuse the existing preparation
cache and reports. Record cold and warm compile time, unique stage and recipe
keys, artifact bytes, device preparation, edit-to-first-paint, resident Buffer
bytes and GPU command p50/p95. For a camera or capacity edit, check that no new
shader artifact is compiled. For a shared layout edit, check that only groups
whose code depends on that layout change keys. Compare against the same project,
target, toolchain, scene, inputs and cache state. Report pipeline residency
independently from Buffer bytes and artifact bytes.

An Apple M5 probe used Slang 2026.1.2 and the SDK's SPIRV-Cross to update one
weight in each of 1,024 `EdgesData` records with 32 threads per group. All three
paths used the same 9,453,568-byte allocation. GPU readback checked both the
updated weight and an adjacent weight. The table shows ranges over three runs
with rotating case order, 10 warmups and 90 measured commands per case per run.

| Access | SPIR-V bytes | Static stores / loops | Median GPU command time | p95 GPU command time |
| --- | ---: | ---: | ---: | ---: |
| Generated view, whole-record update | 5,576 | 28 / 4 | 340.6–413.3 µs | 652.8–702.5 µs |
| Generated view, byte-offset store | 948 | 1 / 0 | 1.5–2.4 µs | 6.7–35.9 µs |
| Native structured field assignment | 1,360 | 1 / 0 | 1.3–2.3 µs | 14.5–359.5 µs |

The native field assignment and byte-offset store both lower to one scalar
store. Their median ranges overlap and command tails vary substantially. This
probe establishes field-level code generation and shared storage behavior. The
full graph still needs cook, pipeline preparation, device residency and Vulkan
execution measurements.

Begin with the UTD edge producer and ordered reader, then add a pass that uses
a different struct in the same slot and mix in an existing positional callback. Verify a
field write and the adjacent fields by GPU readback, and verify read-only
rejection, mixed-layout grouping, port reordering, capacity edits, deterministic
cooking, and a pending or failed replacement. Exercise native Metal hardware ray
generation, Vulkan query and software traversal on an installed SDK. Test
materialization and preparation of every used recipe, including the optional ray
path capture for a selected pass. Use the existing
[variant cost reporting plan](#attribute-variant-cost-before-optimizing-proposed)
to decide whether further group coalescing is worth the complexity. Establish
time budgets from the complete workload measurements before changing defaults.

### Structured storage in the native ray profile

Native triangle-ray jobs admit two named structured buffers in user slots 6/7.
Authored `StructuredBuffer` nodes own stride and fixed/per-color-pixel count;
pipeline input names match manifest storage bindings. Paired Load/Store outputs
declare in-place read/write versions; input-only ports declare reads. Offline
lowering checks unique allocations, complete wiring, reflected names, access and
identical element strides across carried targets. Numeric StorageBuffer records
remain separate from image resources and from CPU-visible per-draw uniforms.
Runtime package version 8 carries these records after stages and before pass names;
versions 6 and 7 remain readable without storage. Storage changes do not change the host
vertex/uniform interface identity, but activation creates a fresh job and history.

The per-job storage owner validates bounded checked sizes and device ranges,
uploads complete zeroed bytes and retains distinct physical allocations until
release. Its buffers participate in compute binding snapshots, in-place versions
and History roots of each RHI graph. Total GPU allocation and peak zero-upload
scratch obey existing budgets; the RHI additionally enforces resource limits.
Storage is private to current/pending scene jobs, so failed or pending replacement
cannot mutate the current job. Replacement scene/camera/extent/generation starts
fresh storage; RHI retirement protects outstanding producer uses on release.
Shader code owns bounds and races, including ping-pong choice and zero-history
handling. This adds no global dispatch synchronization, buffer exports or arbitrary
compute/raster execution. See the [authoring workflow](../development/render-graph-scene-shaders.md#create-structured-reservoir-buffers).

## Ray path inspection (proposed)

**Status: the renderer, builder and editor slices are implemented** for one pixel
at 16 samples. Vulkan parity is established by batch CI. The
[authoring guide](../development/render-graph-scene-shaders.md#capture-ray-paths-for-inspection)
documents usage. [Decisions](#ray-path-inspection-decisions) records the answers to
the review's open questions and how the implementation differs from this design.

Ray path inspection records the rays that a chosen ray-producing node actually
traces for selected pixels. It freezes them in world space and draws them over the
3D scene, which the author then explores with the editor's free (RMB fly/noclip)
camera. It answers "where did this pixel's paths go?": camera rays, bounces,
visibility rays, misses and hits on named World objects. It is not a GPU frame
debugger such as PIX or Nsight, and it is not a traversal-cost heatmap.

### Scope and what the kernel can observe

The scope is `RayTracingPipeline` nodes, in both the triangle and scene callback
profiles, and scene `ComputePipeline` nodes. All of them lower to one persistent
compute kernel. Every traversal in that kernel goes through `Trace()` in
`renderer_gpu_preview.slang`, whose callers are:

- the triangle-profile wrapper's `EvaluateGraphRay` (`render_graph_ray.py`);
- `TraceClosest` and `TestVisibility` (`scene_shader.slang`), which are used by
  scene callbacks, `TraceAndShade` and authored compute kernels.

`LoadVisibilitySurface` (`visibility_buffer.slang`) replaces a camera query with a
raster first hit and performs no traversal. Capture records that raster first hit
as its own event, so paths starting from a visibility buffer still begin at the
camera.

`Trace()` dispatches to the pass's traversal strategy. With `NativeQuery`,
traversal uses inline `RayQuery`. The driver owns the acceleration structure, so
box tests, node visits and traversal order are not observable. The kernel does see
each non-opaque candidate triangle in the `Proceed()` loop, its alpha-test
decision, and the committed result; see Khronos,
[Vulkan Ray Traversal](https://docs.vulkan.org/spec/latest/chapters/raytraversal.html).
The software strategies (`TriangleLoop`, `ComputeBvh` and an authored `Custom`
traversal) run in the same kernel and return through the same `Trace()`, so the
capture variant records their rays and committed results identically. Their
engine alpha tests count rejected candidates as the native loop does. A `Custom`
traversal owns its own acceptance and reports none. Capture records one event per
submitted ray for every strategy. It does not record node visits, even where
software traversal could observe them. The built-in GPU preview integrator (`Integrate`) shares `Trace()`
and could adopt the same capture later; it is out of scope here.

### Capture records

A capture records each `Trace()` call made by a selected invocation:

| Field | Meaning |
| --- | --- |
| Pixel, sample, pass | Launch pixel, progressive sample index, and ray pass index (`Sampling.z` pass bits) |
| Sequence | Zero-based order of this event within the invocation |
| Kind | `Closest`, `Visibility` or `RasterFirstHit` |
| `OriginWorld`, `DirectionWorld` | The ray exactly as submitted to `TraceRayInline` |
| Min/max distance | Submitted interval in world meters |
| Outcome | `Miss`, `Hit` or `Failure` (the failed-triangle sentinel or an invalid ray) |
| Hit distance, triangle, instance, primitive | Committed hit identity |
| `SourceId` | World extraction identity of the hit, read from the packed triangle words |
| Rejected candidates | Count of candidates refused by the alpha test before the commit |

Scene shaders can also [report estimator decisions](../development/render-graph-scene-shaders.md#capture-ray-paths-for-inspection).
The version 2 diagnostic buffer shares the six-word event prefix and the
22-word record size across rays and decisions. The high bits of the kind word
identify the active callback. The capture sidecar maps the expanded pass and
that role to the authored manifest program, including merged kernels. The
Editor checks the package digest and, for a rebuilt source snapshot, the
frozen generation before accepting the mapping. A decision records its own
bounce because a shadow query or a reconstructed surface need not advance
the path. The overlay skips decision records when counting ray segments.

Each selected invocation also writes one summary: the final sequence count,
`HasFailed`, and the sample radiance passed to accumulation.

Records have a fixed width. Their tags, widths and offsets are named in
`renderer_gpu_preview_layout.h`, which the host decoder and the shader share; the
host decodes field by field, not by copying structs.

The capture buffer has three parts:

- a CPU-written header: the selected pixel rectangle, the sample range, the
  record capacity, an appended-record counter and a dropped-record counter;
- a summary region sized to selected pixels × samples × passes, so summaries are
  never dropped;
- the event records.

The selection lives in the buffer header, so the 224-byte parameter block stays
unchanged. `ComputeMain` sets per-invocation `static` state: whether the
invocation is selected, its sample index, and a sequence counter. `Trace()`
appends only for a selected invocation. Records are reserved with an atomic add,
so their order across invocations is arbitrary. The host sorts them by pixel,
sample, pass and sequence.

When capacity is exhausted, earlier records are kept and the dropped counter
increases. A path is complete only when its recorded sequences are contiguous up
to the summary's count. The inspector labels any other path as truncated and
never draws it as complete.

Capture must not change transport. It writes only its own buffer and consumes no
random dimensions or query budget. For the same scene, camera, seed and sample,
color and accumulation output must match the uncaptured kernel bit for bit.

Samples are traced only while accumulation is below its limit (`shouldSample`). A
capture therefore starts a new history epoch for the frozen camera and captures
samples `[0, N)`.

### Instrumented program variant

The capture needs one more storage binding. Slot 10 is the proposal: it lies after
the visibility slots 8–9, below `RASTER_BINDING_COUNT`, and clear of the runtime
slots 14–15. It raises the storage-binding count from six to seven, within the
negotiated `MaxStorageBindings`. There are two ways to provide it:

| Option | Effect |
| --- | --- |
| **A. On-demand diagnostic artifact (recommended)** | The native shader worker compiles the same source snapshot with `LUDUS_RAY_PATH_CAPTURE` defined when a capture starts. The capture flag joins the cache identity. Packages, formats and ordinary frames are unchanged and pay nothing. The first capture waits for compilation and pipeline preparation. |
| B. Always-bound capture buffer | Every editor-cooked ray artifact carries slot 10, and its header gates capture. This changes the persistent ABI and the runtime package version for every graph, and every `Trace()` pays a branch. |

Option A keeps numeric plan and runtime package formats unchanged. Shipping
packages never contain the variant.

### Editor workflow

1. The World viewport shows the project's ray graph from the editor camera, as it
   does today.
2. Choose what to capture. Selecting a ray or scene compute node in the Renderer
   canvas captures that node's pass. Selecting the graph captures every ray pass
   of the active configuration (up to `MAX_RAY_PASSES`). Up to `MAX_RAY_PROGRAMS` callback sets may be shared across
   configurations; capture reserves a summary slot for each callback set, independently
   of the active invocation count. Recorded pass indices map back to node names through the runtime package's pass names.
3. Start **Capture ray paths**, then click a pixel in the graph output. A small
   rectangle is possible within the record capacity. Also choose the sample
   count N.
4. **Freeze.** The editor copies the graph camera (`ClipToWorld`, position,
   projection, extent), the scene revision, the generation identity and the
   sampling seed. While frozen, `RenderGraphPreview` stops forwarding navigation
   to the graph camera. A World edit, resize or generation activation marks the
   capture stale. It is never mixed with a newer generation.
5. **Run.** The diagnostic variant traces N samples with the frozen camera. The
   records are read back with `RequestBufferReadback`/`CopyReadback`, which are
   polled between frames without waiting.
6. **Inspect.** `PreviewViewport` switches its frame source (`SetFrameSource`)
   to the built-in raster `RenderPreview` of the same World, rendered from the
   free editor camera. The paths are drawn over it, and existing navigation
   applies: RMB fly with WASD, Alt orbit, F to frame. Leaving inspection restores
   the live graph from the current editor camera.

The inspection view is rasterized because the free camera must move
independently of the frozen trace camera. Raster navigation must also never
depend on ray hardware. Software-traversal graphs capture on any GPU that runs
their compute kernel. When a native-query graph falls back to raster on a device
without a native ray profile, raster navigation still works and capture reports
that it is unavailable.

### Drawing and inspection

- **Frozen camera:** its frustum, and the selected pixel's footprint on its
  image plane.
- **Events:** each event is a segment from `Origin + Min·Direction` to the hit
  distance. A miss is drawn to the scene bounds with a fading end. A visibility
  ray is drawn as occluded or unoccluded. A raster first hit runs from the frozen
  camera to the reconstructed surface. Hits get markers; failures use the error
  color.
- **Color:** by kind, or by bounce depth. Bounce depth is the event's index among
  closest queries within its sample.
- **Filters:** pass, sample, depth range and kind. A scrubber steps through one
  path in sequence order.
- **Depth:** segments are depth-tested against the raster scene by default, with
  an X-ray (`OverlayDepth::Always`) toggle.
- **Inspector panel:** events grouped by sample, then pass, then sequence.
  Selecting a row highlights its segment. Selecting a segment shows its fields
  and the summary radiance. A hit's `SourceId` selects the World object through
  the existing selection. Truncation, failure and staleness are explicit states.

The first slice uses `OverlayRenderer` composed onto the `RenderPreview` target,
depth-testing against its retained depth. Because the camera moves, the CPU
re-expands the clip-space lines each frame.

`OverlayList::MAX_VERTICES` (3072) limits one prepared version to 512 segments.
One pixel at 16 samples with eight bounces and one visibility ray per bounce is
about 256 segments, which fits. Larger rectangles need a world-space line pass
that uploads the segments once per capture and expands them in the vertex
shader. That pass is a separate change, not a raised overlay limit.

### Ownership

- **Renderer** owns the record layout, capture-buffer allocation within the
  existing GPU budgets, the variant selection and dispatch, and the bounded
  readback and host decode. It exposes this as a `RenderGraph` request/poll pair
  with Pending/Ready/failure outcomes. The request preserves the current drawable
  generation and never replaces drawable output.
- **The ray builder and native worker** emit the capture variant from the
  identical source snapshot.
- **The editor** owns the freeze state in `RenderGraphPreview`, presentation
  switching in `PreviewViewport`, the overlay and the inspector panel.

No RHI contract changes. Usage instructions go in the
[authoring guide](../development/render-graph-authoring.md) when this is
implemented.

### Acceptance evidence

- On Metal and Vulkan, capture and plain kernels produce bit-identical color and
  accumulation output for the same inputs.
- A known scene reports the expected origin, direction, distance and `SourceId`
  for a camera hit, a miss, an occluded and an unoccluded visibility ray, and an
  alpha-rejected candidate.
- Each node form is covered: `RayTracingPipeline` triangle profile, scene
  profile, scene profile with a visibility buffer, and scene `ComputePipeline`.
- A multi-pass sequence reports pass indices mapped to node names.
- When capacity overflows, the dropped count is reported, affected paths are
  marked truncated, and summaries stay intact.
- In the editor: navigation keeps the frozen paths; a World edit marks the capture
  stale; leaving inspection restores the live graph; a device without native rays
  reports capture as unavailable while raster navigation keeps working.
- Warning-clean builds, ASan/UBSan, format, tidy and source-policy checks pass.

<a id="ray-path-inspection-decisions"></a>

### Decisions

The review's open questions were decided as follows:

1. **Option A.** The diagnostic `LUDUS_RAY_PATH_CAPTURE` variant is compiled from
   the same snapshot on demand. Runtime packages never carry it: `cook_runtime`
   refuses capture builds.
2. **16 samples, one pixel** for the first slice.
3. **Counts only** for rejected candidates.
4. The inspection view uses the **built-in raster preview**.
5. The frozen graph image is **not** shown on the frozen camera's image plane.

The implemented slice differs from the design text in these ways:

- The capture runs in its own diagnostic `RenderGraph` instance, initialized with
  the capture variant. `RequestRayPathCapture` precedes that graph's first
  `Update`, and the capture buffer is shared by every ray pass. The live graph is
  never involved, so its drawable output cannot change.
- Records carry the cooked callback-set index (`Sampling.z` pass bits), which the
  host maps to the plan pass. A request is `Unsupported` when two ray passes share
  one callback set.
- RenderGraph scene inputs have no masked materials yet, so the alpha-rejection
  counter is covered by decoder tests only.
- **Transport of the variant.** The editor runs `render-graph ray-path-capture`
  on the drawing generation. It rebuilds the variant from that immutable
  generation's saved `sources/` snapshot, never from newer project edits, so the
  identical source snapshot is guaranteed rather than assumed. The native shader
  worker is used when it is running, and the capture flag keeps its own stage
  cache identity. The result is a diagnostic package: the runtime layout under its
  own magic, `RAY_PATH_CAPTURE_PACKAGE_MAGIC`. The runtime decoder rejects that
  magic, `RenderGraphActivation::Stage` rejects a diagnostic package, and only
  `RenderGraphPackage::DecodeRayPathCapture` admits it. This reuses the package
  decoder and its validation instead of adding a second artifact format, and
  shipping runtime packages stay unchanged.
- **Editor ownership.** `RenderGraphPreview` owns the freeze: it copies the graph
  camera, World and content revisions (the revision seeds sampling), reference
  and output sizes, generation serial and identity. It holds back later cameras
  and extractions until inspection ends and submits no live frames meanwhile. It
  also owns the capture run (`RayPathCapture`), which is advanced between live
  frames. `RayPathInspection` owns the workflow, `PreviewViewport` the presentation
  switch and pixel picking, and the **Ray Paths** panel the event tree.
- **Overlay composition.** `RasterViewport::SetOverlay` composes a prepared
  `OverlayRenderer` version into the scene target after the scene pass, which now
  keeps its depth while an overlay is set. The target must be linear RGBA8, so
  `RenderPreview` selects `ViewportColorMode::Linear8` while inspecting. Overlay
  colors therefore pass through the same exposure and display conversion as the
  scene. `RenderPreview` re-expands the world-space lines with the free camera
  whenever that camera changes.
- **Not yet implemented:** the depth-range and kind filters, the path scrubber, and
  selecting a segment directly in the viewport (selection goes through the
  panel's rows). A hit selects a World entity; objects of an imported scene that
  are not entities are named but not selected.

## Forward scene generations

ForwardLit adds a bounded material-aware raster execution profile using the existing
scene submission boundary and renderer-authored shader recipes. Offline lowering
carries the shared flat setup stages and six explicit forward/lighting support
roles. These renderer-owned support stages do not change the caller's vertex/uniform
interface identity, so compatible flat and forward templates share the existing editor
extraction boundary. Runtime package version 12 appends those roles without changing older IDs.
Forward stage records additionally carry verified GLSL combined texture/sampler
names after their uniform-block names. Package versions 2 through 11 retain their
previous decoding contracts; pixel-derived storage remains a version-11 feature.
The compiler validates resource interfaces before publication, and native shader
reflection/material prewarming independently checks the fixed ABI at preparation.

`ForwardSceneResources` privately owns the exact-content cache, while each
`ForwardSceneGeneration` owns its pins, material candidates and prepared draw
inputs. Current/pending graph scenes retain distinct generations. Forward passes
share the existing opaque renderer context, and camera-only updates reuse its
snapshots and resources. Changed revision domains stage replacements; unchanged
meshes/textures can be reacquired without upload. Domain promises never substitute
for exact-content identity when admitting a new asset. General raster scene buffers,
GPU light assignment, arbitrary material interfaces and cross-device caches remain
separate extensions. See the [canonical workflow](../development/render-graph-templates.md#use-the-forward-lit-template)
for limits, shader editing and installed-SDK usage.

The forward surface-chart profile makes the optional `SceneBakedLighting`
connection explicit on the canvas. Package version 34 adds a realtime
fragment role with no chart texture slot, and an optional chart fragment role.
A connected configuration stages both programs. Scene preparation validates
the chart's placement identity and geometry layout, expands triangle chart
coordinates, and selects the material program before submitting draws. Current
and pending scenes pin their chart textures through the existing resource
cache. Earlier forward packages keep their original fragment ABI.

The default `ClusteredDeferred` profile retains this scene-generation boundary and
adds renderer-owned G-buffer targets and immutable per-view resolve bindings.
Version 24 appends material, fullscreen lighting and prepass depth-copy stage roles;
all four must exist for every clustered target. Mixed or partial profiles fail
decoding. Geometry uses the exact authored forward vertex entry. Material sampling
and GGX/environment lighting remain shared shader functions, with material and
lighting callbacks separated by three RGBA16F targets. The logical output keeps
its RGBA8/private-depth contract. See the [default deferred workflow](../development/render-graph-authoring.md#default-clustered-deferred-lighting)
for layout, capabilities, optional prepass, precision and memory limits.

A deferred pass with a connected `SceneBakedLighting` input adds the optional
`DeferredProbeGBufferFragment` role in package version 36. It must be present for every
deferred target or none. The renderer prewarms a second material program that differs
from the ordinary one only in this G-buffer fragment. Scene preparation pins the probe
atlas through the same resource cache and assigns that program to receiver draws. The
fragment adds the probe diffuse term to the emission target, so the resolve ABI and its
sixteen bindings are unchanged. Package version 37 adds the optional
`DeferredSurfaceChartGBufferFragment` role under the same all-or-none rule. A third
material program differs from the ordinary one only in this G-buffer fragment, and
scene preparation assigns it to draws with a matching surface chart. The fragment adds
the chart diffuse term to the emission target and writes emission alpha 2. The resolve
reads that value as the existing `IsBakeValid` input, so it omits the baked lights'
diffuse there exactly once without another binding. The resolve takes its light words
from a chart material, because only those mark the baked lights. A forward-profile
color context therefore prewarms at most three material programs, and one technique
row enumerates up to four renderer pipeline sets. See
[Baked lighting: probe GI and surface charts](../development/render-graph-authoring.md#baked-lighting-probe-gi-and-surface-charts).
