# Composing rendering algorithms across geometry representations

[Initial design #3681](https://github.com/The-Ludus-Project/Ludus/issues/3681) · [Stage 2 proposal](#stage-2-operation-contracts)

A developer should be able to add a surface representation once and reuse an
existing path tracer wherever that representation can answer its queries.
A developer changing the tracer should get every compatible representation,
including several in the same World. The first test is a mesh room, an
analytic sphere, an infinite plane and a bounded signed distance field (SDF)
that can move behind the camera and still cast a shadow.

This page owns the composition and planning decisions. Names and examples
below describe proposed contracts. For shipping syntax use the
[authoring guide](../development/render-graph-scene-shaders.md).
The current [custom traversal](../development/render-graph-ray-passes.md#reuse-ray-callbacks-in-compute-pipelines)
still returns a packed World triangle. Adding a new traversal flag alone
cannot represent this scene.

Follow the [proposed Editor workflows](rendering-workflows.md) to see
how contributors author an implementation, inspect its consumers and hand
a reproducible comparison to another developer.

## Where an algorithm belongs

| Author decision | Expression | When it is resolved |
| --- | --- | --- |
| Share work across passes, order writes or persist results | Subgraph, resource ports, uses and explicit effects in `.lurender.json` | Graph build and execution planning |
| Exchange an implementation within a program | Named, typed slot and finite choices in `.lushader.json`, concrete LUSL functions | Offline package build |
| Select participating objects and interactions | Named domain per role, explicit inclusions, exclusions and quality policy | Scene preparation, then view or query selection |
| Pick a cheaper way to visit eligible candidates | Declared full scan, acceleration or conservative culling strategy | Prepared resources and bounded per-frame work |
| Change a value without changing code or layout | Material, instance or graph setting | Runtime data update |

Use an operation as the unit of reuse. One graph can combine forward light
subpaths, sensor-driven paths and a raster first hit. One call has a particular
input measure, material response, transport quantity and result. One scene can
supply many implementations of that call. Avoid a global Cartesian product of
direction, visibility method, carrier, geometry, transport, material and sampling.

A path integrator owns path construction, termination, emission, next-event
estimation (NEE), continuation and multiple importance sampling (MIS). A light
connection at a later vertex can contribute indirect illumination. Splitting
execution into queues must preserve the same path probabilities, random
addresses and weights. A render graph never adds another direct-light estimate
merely because the first hit came from rasterization. Thanks to Matt Pharr,
Wenzel Jakob and Greg Humphreys, *Physically Based Rendering*, fourth edition,
[§13.4, A Better Path Tracer](https://www.pbr-book.org/4ed/Light_Transport_I_Surface_Reflection/A_Better_Path_Tracer),
for the example of integrating light sampling and continuation in one loop.

## Stage 2 operation contracts

**Partly implemented** · [Implementation milestone #4707](https://github.com/The-Ludus-Project/Ludus/issues/4707)
· [Editor exercise](rendering-workflows.md#follow-a-stage-2-binding-from-the-world-to-lusl)

The [exclusive direction proposal](../development/render-graph-ray-passes.md#bind-a-direction-proposal)
supports [nested role and class resolution](../development/render-graph-ray-passes.md#resolve-proposals-by-scene-role)
for scene compute. [Mixed query collections](../development/render-graph-scene-shaders.md#reduce-mixed-scene-queries)
bind the built-in surface and blocker reducers. Editor inspection below remains proposed.

A researcher supplies a second
direction proposal in an installed project. Selecting it replaces both sampling
and density evaluation. The graph wiring, integrator source, geometry providers
and engine stay unchanged. The second test adds an optical operation that
requires a different implementation for each boundary representation.

### What authors can rely on

| Available in the authoring guide | Stage 2 extends it to |
| --- | --- |
| [Exclusive triangle traversal slots](../development/render-graph-ray-passes.md#bind-triangle-query-providers) and their component dependencies | [A project direction proposal with paired density evaluation](../development/render-graph-ray-passes.md#bind-a-direction-proposal) in shader manifest v2 |
| [Scene query v2](../development/render-graph-scene-shaders.md#query-scenes-through-interface-v2) with a finite list of built-in representations | Independently authored providers and reducers over admitted data |
| [Scene roles](../development/render-graph-scene-shaders.md#declare-scene-domains-per-role) and [empty raster work](../development/render-graph-scene-shaders.md#empty-work) in direct, ordered and merged execution | Effect checks for other operations and custom reducers |
| [Matched primary visibility](../development/render-graph-scene-shaders.md#share-primary-interactions-between-hybrid-visibility-and-ray-only-paths) and [separate detector power](../development/render-graph-diffraction-templates.md#measure-a-field-on-a-virtual-detector) | Checked composition of estimates of a common measurement |

A project can implement operations over data it can already read. A new
World storage format, acceleration build command or GPU binding still needs
a compatible producer, lifetime owner and reader. Registering a function
alone cannot introduce a new resource kind.

### Who decides what runs

The following records describe information exchanged at each boundary.
They are design notation. Shader manifest v2 implements exclusive proposals
through a program assignment or a class map with versioned dependencies.
Readers preserve the meaning of existing packages.

| Owner | Decision and output |
| --- | --- |
| Graph author in `.lurender.json` | Choose subgraph instances, named role domains, legal technique tuples, measurement outputs and observable effects. Keep a caller path for each use of a shared graph. |
| Package author in `.lushader.json` | Give an operation a package-qualified ID, revision, cardinality and LUSL interface. List admitted implementations, defaults, role and representation constraints, requirements, resource access, effects and target profiles. Declare the measure, units, spaces and supported sample family where relevant. |
| LUSL author | Implement callable members together. Use [interfaces and concepts](shading-language.md#interfaces-concepts-and-templates) for signatures and compile-time constraints. A sampling policy owns sample generation, probability replay and null-event semantics. The integrator owns how it uses the probabilities. |
| Offline graph builder | Expand the selected tuple using the [resolution procedure](#resolution-procedure). Emit concrete entry points, reflected layouts and a bounded table mapping each caller and obligation to its implementation, dependencies and source. Preserve this mapping when two callers share compiled code. |
| Loader and scene preparation | Reject incompatible versions, indices, budgets and capabilities before activation. Join the table to the current World, check coverage and publish a consistent generation. Count changes select work within that plan. |
| Editor and experiment runner | Read the same binding table and participation report. Save the selected tuple, resolved IDs and revisions alongside measurement and device evidence. |

### Resolve one choice or many

Consider one root graph with camera, optical and inspection subgraphs.
The camera pass requests a direction proposal and a closest interaction.
The table shows one admissible result of the offline build.

| Requirement | Participating implementations | Combination |
| --- | --- | --- |
| One direction proposal at a scattering vertex | The selected material proposal or the project proposal | Bind exactly one sample and replay pair for this call |
| Closest surface along a continuation ray | One of triangle scan or BVH, plus analytic and bounded field queries | Minimum accepted world distance with the [v2 identity rules](../development/render-graph-scene-shaders.md#query-scenes-through-interface-v2) |
| Visibility of a connection | Every admitted blocker class, including the field | Any certified blocker within the segment |
| Optical boundary candidates | Mesh feature extraction and analytic screen contours | Ordered union by physical feature identity with explicit seam ownership |

For a concrete build, give the camera two legal tuples. Both select the
triangle BVH, analytic provider and field marcher. One selects the material
proposal and the other selects the project proposal. Emit two camera
variants with the same three-way closest query. Do not emit a variant for
every subset of resident objects. If camera and optical callers share a
blocker implementation, share code only when its complete specialization
key matches. Keep their role membership and caller paths distinct.

Resolve exclusivity **within** each obligation before combining providers.
A scan and a BVH covering the same triangles would duplicate ownership.
Require an explicit choice or a unique declared default. For a collection,
name its reducer, allowed overlap, empty result, ordering and failure rules.
No surface gives a miss, no blocker gives a clear segment and no eligible
boundary gives an empty list. Those identities apply only after coverage
succeeds. Propagate failed queries and overflow. Permit early exit only
when the reducer contract makes the remaining calls and effects irrelevant.
Keep distinct edges even when their projected positions coincide.

For example, an optical caller requests a slice map for an analytic line.
Bind the line adapter for that operation and boundary model. A mesh adapter
must check the stationary point against the segment and identify unsupported
endpoint physics. Both return roots, branch probabilities, Jacobians and a
replayable density under the same declared measure. Reuse the connection
estimator wherever those contracts match. Never substitute a mesh segment
for an infinite line merely because their tangents match.

A rounded field can still block both legs. If the author also requires it
to diffract and no feature adapter exists, report the failed chain, for example
`Bench / Optical / Connections → boundary → Field → enumerate edges`.
Offer to bind a compatible feature model or explicitly narrow the boundary
domain. Keep the blocker obligation. Changing the proposal cannot repair
missing geometry.

### Execute several subgraphs safely

1. Check the union of declared roles against the World before camera
   selection. Preserve the distinction between an absent class, pending
   content and an unsupported obligation. Keep the full transport view for
   continuation, shadow and optical segments. Camera culling proves nothing
   about those queries.
2. Resolve a matching raster and procedural sample or select the authored
   ray route. Feed one first interaction to the same path estimator. Direction
   belongs to path construction. A light subpath or bidirectional connection
   can request its own candidate set without inheriting the camera frustum.
3. When the last field disappears, substitute its defined empty result.
   Walk backwards from exports, inspection, history and other effects.
   Skip a producer only if every consumer still receives its required value.
   Recompute attachment lifetimes and barriers before merging or aliasing.
   Keep a required clear even when no intersections remain. An unknown effect
   keeps its producer live.
4. Invalidate affected history and publish updated bindings, counts and
   diagnostics together. On reinsertion reuse the cooked variants. On
   failure keep the last drawable generation and identify the failed revision.
   Compare to an unpruned plan with the same inputs.

### Test contribution ownership

The [host measurement audit](../development/render-graph-diffraction-templates.md#audit-measurement-ownership)
checks finite partitions and calibrated channels in the SDK. Automatic
graph composition and Editor controls remain proposed.

Use two outputs initially. The camera estimates linear RGB. A virtual detector
reports relative power. Restrict the optical calculation to its selected
receiver, emitter and event while retaining every required blocker. These
outputs can share geometry and appear side by side. Adding their values has
no defined meaning.

For a positive combination test, supply a calibrated sensor and a reference
with two wavelength bands. Integrate both routes over the same footprint,
time interval and spectral response with the same quadrature weights.
Within each coherent group combine complex amplitudes before measuring
power. Sum independent groups in power. Apply the sensor response once.
For example, let the two bands have independent powers 2 and 4 in the
same units. With effective weights 0.25 and 0.75 for one channel, the
combined result must be 3.5. Replacing the second band with two coherent
amplitudes of 1 in matched field units preserves 3.5. Reversing the phase
of one amplitude cancels that band and leaves 0.5. Compare each band and
the final linear channels to a direct reference.

For each eligible event record which estimator owns it. When replacing a
term, remove every competing way the old estimator produces that term,
including NEE and continuation hits. Preserve both techniques for the
complement. Reject gaps, duplicate ownership and incompatible measures
unless a declared estimator accounts for the overlap. A missing calibration
keeps the separate outputs available and rejects a requested combined output.
The [transport rules](#combining-transport-results) apply at every vertex.

### Stage 2 delivery order

| Work | Requires | Evidence to move on |
| --- | --- | --- |
| [#4708 Operation contracts](https://github.com/The-Ludus-Project/Ludus/issues/4708) | Existing traversal control | Swap a project sampling policy and replay its density in an installed project |
| [#4709 Offline resolution](https://github.com/The-Ludus-Project/Ludus/issues/4709) | #4708 | Deterministic bindings and bounded variants with useful ambiguity, cycle and missing-provider diagnostics |
| [#4710 Collections](https://github.com/The-Ludus-Project/Ludus/issues/4710) | #4709 | Match full-scan hits and shadows after permuting providers |
| [#4711 Diffraction adapters](https://github.com/The-Ludus-Project/Ludus/issues/4711) | #4710 | Compare analytic and mesh cases within shared validity and replay the slice density |
| [#4712 Empty work](https://github.com/The-Ludus-Project/Ludus/issues/4712) | #4709 | Preserve outputs and history across removal and reinsertion in every execution mode |
| [#4713 Measurement ownership](https://github.com/The-Ludus-Project/Ludus/issues/4713) | #4708 | Pass a calibrated control and reject incompatible or duplicated contributions |
| [#4714 Algorithm Library](https://github.com/The-Ludus-Project/Ludus/issues/4714) | #4709 | Repair a binding from the canvas and reproduce the CLI selection |
| [#4715 Installed comparison](https://github.com/The-Ludus-Project/Ludus/issues/4715) | #4711–#4714 and [#3687](https://github.com/The-Ludus-Project/Ludus/issues/3687) | Reopen and replay the mixed World with the [required evidence](#delivery-and-evidence) |

Use the conservative scan as the control throughout. The programmable
camera candidate benchmark [#3688](https://github.com/The-Ludus-Project/Ludus/issues/3688)
can replace that selection in a separate comparison. Record coverage and
cost before changing a default.

## Work through one World

The root graph composes reusable subgraphs. Arrows below carry values from
one immutable generation. Names identify logical ports, not new GPU pipeline
stages. The primary pass can be replaced by a full scene ray query.

```text
World extraction
  +-- primary domain + view --> conservative candidates
  |                               +-- mesh raster hits -----+
  |                               +-- procedural hits ------+--> nearest interaction
  |                                                                  |
  +-- transport domain --> prepare scene queries -------------------> path tracer
  |                              |                                   |
  +-- optical receivers ---------+--> optical connections             |
                                     |                               |
                                  measured result ---- ownership --> output
```

1. **Select.** The view admits all four representations. The optical
   measurement targets a selected detector. Emitters, blockers, scattering
   surfaces and diffraction boundaries each have their own membership.
   A mesh without optical material data can still block an optical segment.
2. **Prepare.** Bind a triangle BVH, sphere bounds, bounded field and an
   unbounded plane list. Start with separate providers and a full-scan control.
   A common hierarchy is an optimization with its own evidence.
3. **Resolve visibility.** The mesh raster pass covers only its declared
   subset. The procedural pass traces the same camera samples. Reduce their
   hits in a shared space with the [v2 query rules](shared-scene-shader-contract.md#mixed-geometry-queries-proposed-v2).
   Match projection, clipping, sample position, time, lens, sidedness, opacity
   and coverage. A pinhole visibility buffer cannot serve arbitrary thin-lens
   or shutter samples. Select an authored ray route for those samples or
   reject the configuration. A light-driven pass can bypass camera hits.
4. **Trace.** Feed one primary interaction per sensor sample and a separate
   transport query view to the integrator. Moving the SDF behind the camera
   removes its primary work only when safe. It still blocks shadow rays and
   appears in reflected paths. Removing it from the World empties both roles.
5. **Measure.** Start with a separate optical export. In a combined camera
   output, choose one estimator for each declared contribution, as described
   [below](#combining-transport-results). A missing optical implementation
   cannot silently switch the measurement to RGB.

### Domains and candidate selection

For a query family, define the **domain** from author intent before checking
provider compatibility. For query `q`, let `A(q)` contain every eligible
primitive that can change the requested answer. An exact candidate set
`C(q)` must satisfy `A(q) ⊆ C(q) ⊆ domain`. The full domain is a valid first
implementation. Record the view, pose, origin, interval, masks and sample
envelope that make a tighter bound valid. Reuse across views requires a proof
that the retained set covers both.

An approximate range limit, proxy, LOD or diffraction envelope belongs to
the declared model or quality policy. Compare against a full scan under that
same policy. Report approximation error against the unrestricted case
separately. Classification by representation does not define visibility.
One source with both a proxy and a full representation needs an explicit
selection or disjoint partition per role.

## Bind implementations at build time

Keep [typed shader extension points](render-graph-authoring.md#typed-shader-extension-points-proposed)
and [LUSL constraints](../modules/tooling/shader-language.md#concepts-and-specialization).
The package supplies concrete types. The compiler can emit calls for several
providers in one wrapper. LUSL interface values do not need runtime dispatch.

**Delivered first profile.** [Triangle query providers](../development/render-graph-ray-passes.md#bind-triangle-query-providers)
([#3683](https://github.com/The-Ludus-Project/Ludus/issues/3683)) implement
steps 1–5 below for one exclusive `SceneTraversal` slot over packed World
triangles. A finite explicit tuple, or the slot default, binds one provider and
its `Component` dependencies. The build generates and lowers one concrete LUSL
entry per binding and checks conformance, role, stage, profiles, declared
resources against reflected engine calls, and the specialization budget. The
pass cooks as a `Custom` traversal, so the runtime format is unchanged.
[Scene compute collections](../development/render-graph-scene-shaders.md#reduce-mixed-scene-queries)
bind engine-owned representations per role in manifest v2. Projects can also
keep the shared manifest list `scene_query_providers`
([Trace analytic spheres and planes](../development/render-graph-scene-shaders.md#trace-analytic-spheres-and-planes)).

Here is a proposed slot binding for the worked example. The names are local
to the package. This is design notation, **not accepted JSON**.

```text
Program      TracePaths
Input        primary : InteractionBuffer<SurfaceV2>
Input        queries : SceneQueries<Transport>
Slot         continuation : DirectionProposal = SampleBsdf
Slot         scene : SurfaceQueries = MixedWorld
Provider     MixedWorld.Closest = Nearest(MeshBvh, Analytic, BoundedField)
Provider     MixedWorld.Opaque = AnyBlocker(MeshBvh, Analytic, BoundedField)
Requires     MeshBvh -> TriangleData, BvhNodes, MaskCoverage
Requires     Analytic -> Spheres, UnboundedPlanes
Requires     BoundedField -> FieldBounds, DistanceEvaluator
Output       camera : LinearRadiance<Rec709>
```

Here is the corresponding LUSL call shape. The interface syntax exists.
`SurfaceQueries`, `Interaction` and the adapter are proposed library definitions.

```cpp
interface SurfaceQueries
{
    SceneQuery Trace(in Ray ray, inout RayQueryContext queries,
                     out Interaction hit);
};

template <SurfaceQueries Geometry>
SceneQuery TraceContinuation(in Geometry geometry, in Ray ray,
                             inout RayQueryContext queries,
                             out Interaction hit)
{
    return geometry.Trace(ray = ray, queries <=> queries, hit => hit);
}
```

The generated concrete entry binds a `MixedWorld` adapter and calls the
template. The adapter validates once, forwards the same invocation state,
visits participating providers and applies the named reduction. The
integrator switches on surface, miss or failure. A second provider for
triangles is an alternative to `MeshBvh`, not another copy of that domain.

### Resolution procedure

1. Starting from exported results and required effects, expand subgraphs
   and the selected legal technique tuple. Retain source paths and program
   IDs. Resolve any finite choices before instantiating shader calls.
2. For each required operation, resolve one implementation per admitted
   representation and role. An exclusive slot needs a unique binding.
   A collection needs an explicit reducer with identity, overlap, ordering
   and failure rules. Follow declared data, stage, effect and capability
   dependencies recursively. Reject cycles with the dependency path.
   Iterative transport belongs inside a bounded algorithm or declared history.
3. Bind explicit choices, then declared defaults where allowed. Use LUSL
   overload ordering within the bound implementation. Reject ambiguity,
   incompatible signatures and missing obligations. A pair-specific adapter
   can implement one operation without forking a whole graph. Reflection
   checks actual resource access and stage layout. Tests establish physical
   equivalence, which signature checks cannot prove.
4. Materialize each reachable specialization once per compatible build
   identity. Include resolved bindings, implementation source closure, layouts,
   stage, target profile, settings that affect code and tool versions in
   cache keys. Enforce existing specialization, binding, query, memory and
   program budgets. Report the chain that exceeds a limit. Changing a binding
   layout or required capability requires its own admitted recipe.
5. Cook resolved artifacts, resource uses, domain descriptors, coverage
   obligations and source mappings. Validate versions, ranges and references
   on load. Object counts, camera motion and empty lists are runtime data.
   Never compile shaders or resolve new types while drawing.

An optional representation absent from a scene can bind an empty list.
An unsupported mandatory device feature fails package admission even if that
list happens to be empty. To run without the feature, supply a separately
qualified configuration whose closure excludes it.

### Graph resources and owners

Extend the existing [connection domains](render-graph-authoring.md#connection-domains-and-supporting-operations)
with logical schemas as each consumer lands. Reuse buffers and existing
bindings when their profiles suffice. Resource edges declare versions,
read/write access, size source, lifetime and initialization.

| Proposed resource | Producer and consumer | Required metadata |
| --- | --- | --- |
| Geometry selection | World adapter or selection pass → preparation | Generation, domain, role, representation, bound and live count |
| Prepared queries | Renderer or authored preparation → shader adapter | Provider set, revision, supported query families, bound resources |
| Interaction buffer | Visibility → integrator | Hit codec, source domain, view and sample identity |
| Measurement | Estimator → export or composition | Quantity, units, space or spectrum, measure, normalization and ownership |

LUSL owns callable types and conformance. Host shader tooling owns the closed
implementation inventory, adapter generation, diagnostics and reflection
checks. Use the same generated declarations for builds and language services.
Keep shared reusable functions in their engine owners and expose them to the
installed SDK and Shader API panel. Templates own the chosen technique.

The graph compiler lowers resource uses through the shared execution planner.
Extend the neutral RenderGraphFormat plan and runtime package together.
Version any new serialized records, encode explicit fixed-width fields and
validate old and new readers. Renderer owns scene extraction adapters,
prepared bindings and coverage. GDI orders work and RHI retains native
resources through completion. The Editor and packaged game consume the same
validated plan. No editor-only resolver or parallel shader language is needed.

## Prepare, validate and prune

Check [scene coverage](render-graph-authoring.md#cameras-reusable-raster-graphs-and-scene-coverage)
before visibility culling. Extend its key to include generation, view or
detector, source instance and material slot, role, operation and route.
Allow overlap across roles. Require an owner or declared reducer within
a role. An authored exclusion remains visible in the report. Keep unresolved
dynamic coverage unknown until checked. Never infer success from zero pixels.

| Situation | Required behavior |
| --- | --- |
| SDF is eligible for shadow queries but has no occlusion provider | Reject required coverage. Identify the source, role, graph path and missing operation. Offer to bind a provider or change the explicit domain. |
| Two routes own one light connection | Reject the conflict unless an explicit combination rule accounts for both. |
| SDF is outside this camera envelope | Skip only the proved-empty primary work. Retain other query roles. |
| No SDF is resident because streaming is pending | Distinguish pending input from an empty authored domain. Wait for required data or use an explicitly admitted proxy policy. |
| Last SDF was deleted | Remove work with no remaining observable effects. Supply defined empty results and invalidate dependent history. |
| An export, debug preview, readback or history still consumes an empty pass | Preserve its required effect, including clearing a previous frame's output. Unknown effects keep the work live. |

A zero-count dispatch, eliminating a graph branch and deleting its shader
from a package are three different decisions. Keep source nodes and wires
intact. Record the reason and saved work for each skipped operation. In the
Editor expose the dependency path, covered and excluded counts, active
provider and suggested repair at the affected node, including modal Details.
Canvas and Properties share validation, undo and save. Preserve the accepted
draft on error. See the [World feature disclosure](../development/render-graph-scene-shaders.md#world-features).

**Implemented** ([#3685](https://github.com/The-Ludus-Project/Ludus/issues/3685)):
receiver, blocker, surface and boundary intent on the Scene node, checked at
build time and reported per object at runtime. Its rules and limits are in
[Declare scene domains per role](../development/render-graph-scene-shaders.md#declare-scene-domains-per-role).
Intent per primitive, provider or detector remains proposed.

### Updating a prepared generation

- Reuse static geometry by revision. Transform changes refresh instance
  bounds and affected views. Topology, displacement or opacity changes
  invalidate incompatible structures, coverage and history. Refit only when
  build flags and bounds permit it. A camera edit alone can reuse a compatible
  full-scene structure. Track view-dependent candidate sets separately.
- For programmable preparation, start with a bounded candidate buffer,
  explicit count and overflow status. Order producer writes before traversal.
  A zero count has a defined empty value. On overflow use a declared complete
  scan if available or fail visibly. Never truncate eligible work. Native
  builds and refits require device operations and capability checks. See
  [acceleration ownership](renderer-systems.md#scene-and-acceleration-structure-ownership).
- Prepare an immutable candidate. Publish bindings, tables, coverage and
  compatible histories atomically when ready. Pending, rejected, cancelled
  or superseded work leaves the last drawable generation intact. Label its
  diagnostics separately. Retire old resources after all producers and
  consumers complete. Reinsert the first SDF without rebuilding shader source.

### Raster camera preparation

The host can select a preparation method per raster view without recooking
the graph. Set `ViewDescription::Preparation.Traversal` before submitting the
view. This is a host program for mesh receivers. It adds no shader stage,
serialized pointer, native acceleration build or reference transport path.
The RHI still owns native builds and their lifetime.

| Method | Work before sorting |
| --- | --- |
| `FullScan` | Test each receiver against the frustum and margin. Use this as the correctness control. |
| `SharedGroups` | Reuse the snapshot's group bounds, testing individual bounds for intersecting groups. This remains the default. |
| `Compact` | Produce a complete ordered list of indices in the existing sort workspace. Consume this prefix before sorting can overwrite it. |

In `Compact`, an optional `ViewDescription::SelectCameraGeometryOrNull`
receives batches of up to `CameraPreparationPlan::BATCH_CAPACITY` records
in extraction order. Each record pairs a source ID with conservative World
bounds. Read only the supplied live extent. Write one retain bit per entry.
A missing program uses the engine frustum test. A supplied program is
checked against that same test, including the view's cull margin. This
qualification cost is part of traversal.

`CameraPreparationReport::InputCount` counts all eligible receivers in
the pass. Empty input invokes no program and produces zero candidates.
The compact output capacity is the smaller of the requested capacity
and the renderer's reserved slots. Zero capacity is valid. If another
receiver is needed, discard the prefix and rescan the full pass.
`HasOverflow` identifies exhaustion. `FirstFalseNegative` records the first
unsafe rejection and its bounds. `Retained` always describes the complete
result, including fallback. An invalid method rejects the update.

Each camera or resize prepares a new selection. A mesh revision change
invalidates cached local bounds. With unchanged geometry the participation
table can refit instance bounds after a transform edit. A content update
rebuilds the raster snapshot. Neither a failed reload nor a pending update
replaces the drawing generation's results. In-flight views keep their own
packets. Overlays, foliage, light views and ray queries retain independent
traversal. The [Editor inspector](../development/render-graph-scene-shaders.md#see-how-one-object-takes-part)
looks up the drawing extraction on demand.

#### Reproduce the comparison

Run `ludus_renderer_tests "[camera-candidates]"`, the Editor test
`"World edits reproduce*"` and the installed SDK's
`ludus_sdk_render_graph_runtime_consumer`. Both hosts replay
`tests/sdk_consumer/scene_lifecycle.h` at 96 × 64. Start empty, insert the
plate, add a transparent pane, move the pane out, mirror it on return,
turn the camera away, return without the pane, reinsert it and remove
everything. The expected triangle covers exactly 384 pixels when present.
Every pixel must match the background or the expected color within one
RGBA8 code after blending. The Editor repeats with object inspection off.

Run `ludus_renderer_render_tests "[camera-candidates]"` to compare
clustered raster shadows against the analytic projection independently
of the RT1 reference captures. On Linux with llvmpipe, use the CI setting
`GALLIVM_PERF=nopt` for this correctness check.

Set `ShouldMeasurePreparation` to record snapshot and receiver times.
Camera zero also requests CPU submission timing from preparation for
encoding through the single-call `Render` submission, excluding readback.
The installed consumer checks six captures per edit across execution modes
and pruning settings. It emits a single camera sample from the direct
capture with pruning enabled, after the unpruned control. Each host emits
27 samples per replay. The original measurements below predate this
additional execution-mode comparison.

Each `camera,` line gives method, edit, inputs, retained count, snapshot
and traversal nanoseconds summed across passes, CPU submission nanoseconds,
whole-submission GPU nanoseconds (−1 if unavailable), peak RHI logical
resource bytes, peak RHI host bytes and leaf tests. Peaks span the device
storage epoch. They measure neither process RSS nor physical VRAM.

#### Software Vulkan measurements

On 2026-12-30, revision `af836df96` ran on Debian 13 with Mesa 25.0.7
llvmpipe (LLVM 19.1.7, 256 bits). The focused offscreen Qt preview and
relocated SDK consumer each ran nine times. Each process ran FullScan,
SharedGroups and Compact in that order. Each row contains 81 frames with
object inspection disabled. Across each nine-frame sequence all methods
retained 9 of 12 receiver occurrences, with identical pixel checks and
no overflow. The two passes hold at most one receiver each. SharedGroups
resolved every group without a leaf test. The other methods each made
12 leaf tests per sequence.

| Host | Method | Snapshot µs | Traversal µs | CPU submission µs | GPU p50 / p95 ms | Peak logical / host bytes |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Editor | FullScan | 12.90 | 4.45 | 154.31 | 16.87 / 95.15 | 50,808 / 2,977,528 |
| Editor | SharedGroups | 10.36 | 4.10 | 139.97 | 11.14 / 103.94 | 50,808 / 2,977,528 |
| Editor | Compact | 11.94 | 4.79 | 143.44 | 8.01 / 54.69 | 50,808 / 2,977,528 |
| SDK | FullScan | 11.21 | 4.00 | 151.76 | 9.04 / 47.80 | 100,560 / 2,977,218 |
| SDK | SharedGroups | 11.38 | 4.28 | 152.77 | 7.94 / 55.48 | 100,560 / 2,977,218 |
| SDK | Compact | 10.39 | 4.61 | 148.21 | 12.46 / 67.78 | 100,560 / 2,977,218 |

CPU columns are medians. GPU p95 uses nearest rank. Peak bytes include
earlier work in the same process. The Editor inspection run deliberately
rejects the mirrored pane once and verifies that its identity and pixels
survive fallback. The timed replay uses the built-in selector.

A separate focused replay of the clustered raster shadow fixture compared
the three methods with a visible blocker, then an offscreen blocker, then
the same offscreen blocker translated 0.4 m vertically. The images matched
across methods at each pose and the shadow moved. The initial cold run
with default Mesa settings exceeded the 180-second submission deadline.
The standalone raster case passed all 121 assertions both on a warm cache
and with an empty Mesa shader cache under `GALLIVM_PERF=nopt`. It
misclassified none of the 5,456 visible-pose or 5,932 offscreen-pose
interior pixels. The separate RT1 capture exceeded its deadline. Native
reflection testing skipped because this adapter lacks inline ray queries.

**Keep SharedGroups.** Compact increased median CPU traversal on both
hosts. Its GPU median improved in the preview and regressed in the app.
These software submissions shared CPU time with builds. The fixed order,
cold starts and tiny scene limit what can be inferred about total cost.
No physical speedup is established. See the
[GPU coverage ledger](../development/gpu-coverage-ledger.md#ledger) for
hardware gaps.

## Combining transport results

Declare the target measurement and who estimates each contribution. For a
mixed RGB and wave experiment define a disjoint set of eligible connections
by receiver, emitter and path event. One implementation evaluates the
complement. The other replaces the selected terms, including any competing
way of generating the same path. If this partition cannot be established,
keep the outputs separate. Overlapping estimates of the same integral need
an explicit estimator with common measures, support and weights.
[Proposal and estimator contracts](renderer-sampling.md#proposal-and-estimator-contracts)
own the probability rules. A texture format cannot establish compatibility.

For example, place a virtual detector behind a zero-thickness half-plane.
Generate points from a finite measurement window and pixel footprint. There
is no receiver BSDF. A point sample of relative field power differs from
integrated flux. Label the quantity. Use the same screen for direct blocking
and diffraction. Within a coherence group, sum the complex direct and
diffracted fields before measuring power. Add powers across independent
groups. Convert to a common sensor response, units and linear color space
before any image combination. Apply display conversion once.

The [virtual detector](../development/render-graph-diffraction-templates.md#measure-a-field-on-a-virtual-detector)
ships this example for one coherent light and absorbing half-planes, as a separate
output in relative units. It does not combine with camera radiance.

For Uniform Theory of Diffraction (UTD), a mesh supplies adjacency and an
analytic half-plane supplies one unbounded line. A finite wedge and an
infinite line have different admissible stationary points. Share the
coefficient only for matching boundary conditions. A bounded SDF with no
feature model may occlude without contributing edges when the author
explicitly selects that model.

**Implemented** ([#3686](https://github.com/The-Ludus-Project/Ludus/issues/3686)):
one bounded field, a rounded box, that keeps its occlusion role while its edges
are excluded or reported as unsupported. See
[Trace bounded distance fields](../development/render-graph-scene-shaders.md#trace-bounded-distance-fields).

For [slice sampling](../development/render-graph-templates.md#sample-a-directional-luminaire-with-slice-sampling),
first choose the random variable and measure. Sampling the emitter point
for an incoherent extended source can leave all coherent edge terms inside
one deterministic connection. Sampling one edge and squaring its weighted
field generally loses interference or introduces bias. Require a derived
estimator before admitting that alternative. Specialize only the auxiliary
map, root enumeration, branch weights or Jacobian that depend on the
geometry and transport pair. Account for null outcomes and verify density
replay. An unavailable map rejects that proposal. Ordinary integration can
remain a separate authored choice.

The [knife-edge slice experiment](../development/render-graph-diffraction-templates.md#qualify-an-incoherent-source-at-a-knife-edge)
audits a proposed replacement with `CheckOpticalOwnership`. The selected
emitter, detector centre and direct event would require removing both camera
NEE and continuation hits. Every other connection retains the camera pair.
Even a disjoint assignment fails the unit check. The detector has no camera
response, and the relative field model has no equivalent RGB estimator.
The camera keeps all its paths and the experiment exports power separately.

### Camera aperture diffraction in Wave Tracing

**Implemented on Apple M5 Metal** · [Design #3802](https://github.com/The-Ludus-Project/Ludus/issues/3802)
· [First implementation #3803](https://github.com/The-Ludus-Project/Ludus/issues/3803)
· [Vulkan, D3D12 and WebGPU follow-up #4699](https://github.com/The-Ludus-Project/Ludus/issues/4699)

What changes when the camera pupil turns while the scene stays still?
Keep diffraction by scene edges in Wave Tracing. Give the camera a separate,
optional sensor output. Preserve the original optical, geometric and
transmission images for comparison. A World slit remains scene geometry.
[Presentation glare](https://github.com/The-Ludus-Project/Ludus/issues/1457)
has its own brightness and contrast tests.

Start with a single in-focus plane, a small field of view, spatially
independent emitters and one physical wavelength. Use the
[physical camera](camera-systems.md#physical-camera-model) to map the
pupil response to sensor pixels. Record wavelength in metres independently
of any scene wavelength scale used to make edge diffraction visible.

1. Retain a floating-point image of the pinhole samples. Specify the
   conversion from scene radiance to the linear input energy per cell,
   including the pixel footprint and the chosen exposure convention.
   The current ray dispatch fuses [accumulation](../development/render-graph-scene-shaders.md#accumulate-ray-samples-explicitly)
   and [tone mapping](../development/render-graph-scene-shaders.md#tone-map-ray-output-explicitly).
   A spatial pass needs an explicit resource before display conversion.
2. Sum complex amplitudes across the pupil for **one** input point, then
   square the magnitude to obtain its intensity point-spread function.
   Normalize to unit energy before cropping so the camera accounts for
   throughput once. Integrate over sensor pixels and add the intensities
   from independent points. Pad for linear convolution and report energy
   outside the frame.
3. Accumulate the resulting linear sensor samples once. With a fixed
   linear response, filtering the converged input gives the same mean.
   For a future spectral mode, apply each wavelength's response before
   combining wavelengths into RGB. Apply the [colour stage](camera-systems.md#colour-stage-order)
   once. Reject unavailable profiles with a reason and an explicit bypass.

**Why the mean suffices.** Let `E[j]` be the input energy in cell `j` and
`H[p,j]` its complex propagation coefficient to sensor sample `p`. Assign
each cell amplitude `sqrt(E[j])` and an independent uniform phase per
realization. Average the squared magnitude of the propagated sum. Cross
terms between cells vanish in expectation, leaving
`sum_j E[j] |H[p,j]|²`. Only when the response is shift invariant can
one kernel represent that sum by convolution.

Thanks to Yuxiang Sun, Gladimir V. G. Baranoski, Frank Fan and Scott
Steinfield, [*A Phasor-based Camera-Space Construction for Making Radiometric
Accumulation Assumptions Explicit*](https://doi.org/10.2312/sr.20261012),
EGSR 2026, §§3.4 and 4.3, Eqs. 8–9, §§8.4–8.5 and Fig. 10. Use their
randomized fields as a statistical check on the mean. If an experiment
needs [individual realizations](https://github.com/The-Ludus-Project/Ludus/issues/3805),
propagate depth layers coherently
through the pupil and lens within each realization, then average sensor
intensities. The assigned phases cannot recover source coherence. A pinhole
depth image also omits surfaces visible only from another part of the pupil.
Keep [aperture visibility](https://github.com/The-Ludus-Project/Ludus/issues/1423)
as a separate test before extending this model to defocus.

**Acceptance.** Check the circular pupil against the Airy profile at two
f-numbers. Rotate a regular hexagon by 30° and compare the spike directions
with direct pupil integration. Render two unequal points independently and
together. Their overlapping intensities must add, while deliberately adding
the fields at equal phase must fail the same test. Compare the seeded
ensemble and deterministic mean on identical inputs as sampling increases.
Require [paired CPU and GPU evidence](renderer-systems.md#cpu-and-gpu-reference-implementation-requirement)
on raw linear output and repeat the capture with the saved Editor graph and
its independently cooked SDK counterpart.

## Reusable UTD test bench

**Proposed in [#4164](https://github.com/The-Ludus-Project/Ludus/issues/4164).**
The first experiment changes one thing at a time. Measure a knife edge,
swap in a slit, then change only the detector. Run a different estimator
on the same physical samples. The [control scenes](scene-source-format.md#analytic-diffraction-controls)
specify the sizes and expected shadow locations. The first implementation
depends on [the half-plane and virtual detector](https://github.com/The-Ludus-Project/Ludus/issues/3689).
Keep the existing finite scenes available throughout.

### What the World owns

| Owner | Saved inputs | What another graph can ask for |
| --- | --- | --- |
| Source | Pose, emission and coherence group | One incident complex field with a declared phase convention |
| Screen | Rigid frame, open regions, boundary condition and stable identity | Segment visibility, oriented boundaries and the domain of each edge |
| Detector | Centre, axes, physical window, resolution, footprint, wavelength and response | A sample position and area weight, or the cell containing a landing |
| Graph | Estimator, proposal, solver tolerances, random dimensions and draw budget | A separate measurement output with validity and provenance |
| Viewer | Inspection camera, exposure and displayed quantity | A view of an existing result |

Start with one coherent point light, one wavelength, a thin absorbing mask
and a passive planar detector. The [World optical queries](../development/render-graph-world-data.md#resolve-world-optical-geometry)
use the detector control in metres. A source or graph wavelength of zero
inherits it. Reject a conflicting explicit wavelength before measuring. The
measured wavelength applies to the incident field and every path and stays
with the result.
For relative power use the same medium in both fields. An absolute electric
field conversion must declare the medium's wave impedance and amplitude
convention. A soft conducting screen has a different coefficient and reference.
Changing that law is an explicit experiment change.

Resolve query implementations at graph build time. At World preparation,
bind the selected source, screen and detector records from one generation.
Require the graph to declare blocking, diffraction and measurement roles.
An ordinary mesh can block a path outside the detector view. A graph that
omits diffraction from a blocker must declare that approximation or mark
the result unresolved. The passive detector never blocks a segment.
Preserve diagnostics for missing providers, unknown geometry, exhausted
budgets and unsupported boundary laws. Keep the last accepted result
identified by its revision while a replacement is pending or rejected.

### Select diffraction candidates independently of blocking

Use a query over all eligible boundaries or a selected subset. For the
first project, one tagged half-plane yields one line. Keep a checked mapping
from each row to its owning primitive and scene generation for endpoint
visibility. Two coincident instances have different owners. Exclude only
proved contact at the owned endpoint. Test both legs against other geometry.
A passive plane supplies the detector frame and never joins the blocker set.

For an analytic mask derive membership and oriented boundaries from the same
parameters before tessellation. Mesh selection can later use cooked local
adjacency and instance transforms. Preserve finite endpoints and incident
faces, and flag ambiguous seams or unsupported topology. A stored subset
needs stable source identities and repair on incompatible reimport. Selection
only supplies candidates. The solver still checks the diffraction point,
silhouette, coverage and visibility per connection. Compare any acceleration
against exhaustive enumeration before claiming a speedup.

### One screen answers two questions

Use a screen-local frame with coordinates `u,v` in metres and normal
`n`. For the initial family the mask is invariant along `v`. Store
ordered, non-overlapping open intervals along `u`. A knife has one semi-infinite
opening, a slit one bounded opening, and a double slit two. Derive both queries
from those same regions.

1. **Does this segment cross opaque material?** Intersect the supporting
   plane in the caller's ray interval. Transform the crossing to local
   coordinates and test membership once. The gap between two openings
   remains opaque. Specify parallel, coplanar and exact-edge cases in the
   provider, with a consistent limiting convention in the field solver.
2. **Which boundaries diffract?** Each finite endpoint supplies a line
   along `v`, its opaque side, condition and identity derived from the
   screen, opening and endpoint. Preserve orientation after a transform.
   For a point source, let `r_s,r_d` be perpendicular distances to that
   line. The stationary coordinate is
   `v_s + (v_d - v_s) * r_s / (r_s + r_d)`. Treat degenerate incidence explicitly.
   Check both path legs against the scene, excluding only the owned endpoint.
   Keep segment endpoints and mesh adjacency for finite representations.

Two outward-facing half-planes suffice for one slit. Four independent
opaque half-planes would cover the openings of a double slit. Its centre
strip has **two boundaries and one opaque interior**. Do not compose
visibility by treating each local edge face as an independent blocker.
Avoid artificial endpoints, bounding boxes for infinite lines and
additional seams from tessellation. Reject overlapping, touching or
inverted openings in a supplied interval list. For constructed screens,
[evaluate the operands first](#evaluate-the-region-before-enumerating-edges).

### One detector supports two directions

The plane is unbounded. Its active window and sample count are finite.
For unit column and row axes `U,V`, centre `C`, width `W`, height
`H` and `N_x,N_y` cells, the centre of cell `(i,j)` is

```text
P = C + W ((i + 0.5) / Nx - 0.5) U + H ((j + 0.5) / Ny - 0.5) V
cell area = W H / (Nx Ny)
```

A sensor-driven estimator samples within that cell. An edge-driven estimator
first intersects the full plane, including during root finding, then maps a
landing back through the same frame. Use a half-open window to give every
accepted point one owner. Reject out-of-window deposits without renormalizing
away misses. A camera move or viewport resize changes display only.

A forward sampler needs finite probability mass even on an unbounded line.
For this point source the stationary coordinate lies between the source
and detector coordinates along the line. Project the full window onto the
line and include the source projection for a conservative interval. Prove
coverage before tightening it. This proposal bound never clips the geometry.
Count edge selection, roots, branch probability, the landing area Jacobian
and null draws in the estimator. For multiple proposals reaching a cell,
account for their combined density or prove a partition of the integral.
A provider that supports field evaluation may still lack a sampling map.
Reject that sampler with a supported alternative before the first draw.

### What a comparison measures

For each sample and coherence group, evaluate the direct term once and
sum its complex field with all supported edge fields at that point.
Use one phase origin, wavelength, normalization and boundary convention.
For relative field `F`, relative power is `abs(F)^2`. For an isotropic
point source of radiant intensity `I`, distance `r` and detector
incidence cosine `c`, the benchmark irradiance is
`I * max(0,c) * abs(F)^2 / r^2`. State whether intensity is calibrated or in
relative units. Weight power by area to integrate the window. Average
power over finite footprints separately from retaining a centre field.
Add powers across independent groups.

Keep the untransformed complex field, measured quantity, units, coherence
group, validity, frame, footprint and source revision with each result.
Keep intercepted power in a separate channel. A window total cannot establish
global flux conservation. Compare only matched measures before display.
Record a failure reason for each unresolved cell and exclude it from claims
of complete coverage. Never treat missing contributions as measured zeros.

Start with a sensor-driven reference summing all edges. Sampling one edge
and squaring its weighted field loses interference or biases self-products.
A new stochastic method must show its target integral, support, unbiased
power construction and convergence against the reference. Reset accumulation
when inputs, grid, response or estimator change. Keep a fixed seed for replay
and independent trials for uncertainty.

### Extension tests

- **New aperture.** Replace interval membership and boundary enumeration
  together. For example, a rectangular opening has finite sides and corners.
  Require explicit endpoint, corner and multiple-diffraction support or a
  labelled limitation. An unsupported feature must never silently become
  four infinitely long edges.
- **New sensor.** First vary sensitivity on the same grid and test it with
  a uniform field and a gradient. A curved detector also needs a position,
  local normal, area measure, valid domain and inverse landing map for
  forward sampling. Expose unsupported directions independently.
- **New estimator.** Reuse the saved World and measured quantity. Replace
  only the proposal or field evaluation in the graph. Report whether a
  discrepancy is geometric, a boundary-law mismatch, numerical or statistical.

The [Editor workflow](rendering-workflows.md#compare-utd-experiments) and
[control suite](scene-source-format.md#analytic-diffraction-controls) define
the first deliverables. Complex apertures and detector responses can evolve
independently after the same simple scenes pass.

## Planar CSG for slit screens

[FoundationGeometry evaluates parallel strips](../modules/foundation/geometry.md#evaluate-a-parallel-slit-screen)
and [rectangular openings](../modules/foundation/geometry.md#evaluate-a-rectangular-opening)
in plane coordinates. A [World construction](../development/editor-workspace.md#save-a-planar-construction)
can publish parallel strips through the [planar mask provider](../development/render-graph-diffraction-templates.md#read-a-planar-mask-in-a-graph).
[Edit strips in the viewport](../development/editor-workspace.md#edit-strips-in-the-viewport)
describes parallel cuts. Rectangular cutters remain a separate step in
[#4213](https://github.com/The-Ludus-Project/Ludus/issues/4213).

The [slit workflow](rendering-workflows.md#build-single-and-double-slits-in-the-viewport)
uses constructive solid geometry (CSG) operations on regions of a common
supporting plane. The result is a zero-thickness surface. Subtracting a
rectangle makes an opening with no side walls. A thick plate with a tunnel
requires a solid model and a different boundary description.

### Keep the construction editable

Save the supporting frame, stable operand and modifier IDs, local parameters,
enabled flags, order and operand references in a versioned World document.
Keep the analytic half-plane available on its own. Accept opaque strips
as geometry and strips as cutters. The operation determines their role.
Union includes points in either region. Intersection keeps their common
part. Ordered difference keeps the first region outside the second.
Only the evaluated root participates in the scene. Its operands
remain editable without also becoming independent blockers or edges.

For parallel slits use a rigid orthonormal frame with coordinate `u` across
the openings and `v` along them, in metres. An infinite strip centred at
`c` with width `w` spans `c − w/2` to `c + w/2` for every `v`. A centred
linear array unions copies of the operand before the parent operation.
For count `N`, pitch `d` and zero-based index `i` use

```text
centre(i) = c + (i − (N − 1)/2) d
gap       = d − w                     for equal adjacent widths
screen    = Plane − Union(Strip(centre(i), w) for i in [0, N))
```

Use real division, including the half step for even counts. Pitch is centre
spacing. For an uncentred array start at `c` and advance by `d`. Require a
positive integer count, finite centre, positive finite width and positive
finite pitch for repeats. Check tree depth, cycles, expanded copies,
endpoint arithmetic, storage and provider budgets before expansion. Treat
a count above the negotiated limit as an error with the supported count.
Do not silently truncate or create a large finite surrogate for infinity.

### Evaluate the region before enumerating edges

1. Resolve the expression in plane coordinates. When all operands are
   invariant along the same axis, reduce the problem to one dimension.
   A common in-plane rotation preserves this property. A separately tilted
   strip requires a two-dimensional evaluator. Reject unsupported input
   with **Align to strip frame** or a compatible provider choice.
2. Evaluate membership on the spans between ordered endpoint coordinates,
   including both unbounded tails. Group simultaneous events before
   comparing the result on either side. In general Boolean mode discard
   isolated zero-width remnants. Touching cuts merge, duplicate cuts
   produce one opening and a nested cut inside an opening adds no edge.
   A fully covered and a fully open plane both have zero edges but opposite
   membership. Keep that distinction explicit.
3. **Strict slits** additionally requires disjoint openings separated by
   positive opaque gaps. Validate the requested copies before simplification.
   Reject contact and overlap here. The [planar mask provider](https://github.com/The-Ludus-Project/Ludus/issues/4166)
   still accepts only canonical, ordered, disjoint open intervals. Never
   repair malformed direct interval input by merging it. Check that packing
   preserves endpoint order and gaps. Report precision loss instead of
   deleting a thin strip with a tolerance.
4. Emit a boundary only where the evaluated membership changes. For each
   finite opening endpoint use the line along `v`, a point on it and the
   occupied direction (−`u` at the lower end, +`u` at the upper end).
   Apply the [screen convention](#one-screen-answers-two-questions) for
   exact hits, tangencies and both legs. A ray crosses one supporting
   plane and tests the evaluated region. Two boundaries of a central strip
   must never act like two independently opaque half-planes.

Preserve the root identity, generating operand, array copy and endpoint
side for inspection. Keep contributing sources at coincident transitions.
Use a stable copy key across placement and pitch edits. A packed ordinal
is local to one publication. If a merge, split or removal makes a saved
selection ambiguous, mark it unresolved and offer **Rebind**. A suppressed
seam contributes no diffraction even if its original operand is selected.

### Publish the evaluated result

Reuse local intervals for a rigid screen transform. Recompute the affected
expression when width, pitch, count or operand order changes. One selected
entity can yield a different number of records without any tag change.
Feed [World Data extraction](https://github.com/The-Ludus-Project/Ludus/issues/4221)
with the evaluated boundary domain. The [double-slit binding](rendering-workflows.md#send-the-double-slit-from-csg-to-lusl)
uses one screen as follows.

| Stage | Double-slit result |
| --- | --- |
| Select | One tagged root. The two cutter copies are private operands. |
| Extract | Enumerate four surviving lines in ascending local `u` with stable side and copy keys. |
| Transform | Apply the root frame once to the point, tangent and occupied direction. Preserve local order as the screen rotates. |
| Filter | Keep the four infinite lines or a deliberate subset. A missing capability fails a complete measurement. |
| Pack | Map each retained line to the shared `KnifeEdgeData` record. Carry checked scene identities alongside the mapped values. |
| Publish | Import the immutable array, active count and ownership map with the corresponding visibility generation. |

Use explicit oriented lines for the first estimator. A project that prefers
intervals or a parametric array can declare a different projection and pay
the reconstruction cost in its shader. Neither representation changes the
opaque region. Test the direct path and both legs of each diffracted path
against the full geometry. Exclude only proved contact with the owning
boundary. A stale lookup or unsupported domain cannot count as a clear ray.

Freeze visibility, oriented records, checked ownership, active count and
sensor inputs together for a render. Never mix old line positions with
new openings. Retain the previous identified view on rejected edits or
pending transfers, and retire old storage after its last reader completes.
Only admitted physical changes invalidate measurement accumulation.
Measure local evaluation, changed rows, transferred bytes and update latency
separately from the estimator.

### Bounded openings and other representations

Plane minus rectangle has four finite segments. A larger finite rectangular
screen minus a strictly interior rectangle also has four outer segments.
Preserve endpoints, contour orientation, corners and provenance. Clip
segments to the surviving contours of overlapping cuts. Never send a
finite side to an infinite-line solver. A disk has a curved boundary and
an annulus has two. Exact geometry does not imply a supported diffraction
coefficient or sampler.

Keep intersection, region membership, boundary enumeration and boundary
sampling as separate capabilities. A mesh or signed distance field might
support visibility without exact analytic edges. Require a declared
approximation or reject an unsupported request. Curves, general polygon
arrangements, solid mesh or field CSG and mixed-dimensional sectioning
are outside the parallel-strip evaluator.

#### Boundary topology for rectangular openings

[FoundationGeometry evaluates these contours](../modules/foundation/geometry.md#evaluate-a-rectangular-opening).
The generated World and LUSL sources that expose them are still proposed.
A rectangular cut varies along both screen axes. Evaluate membership in
the supporting plane and keep the **oriented contours of the result**.
The [rectangular aperture walkthrough](rendering-workflows.md#send-a-rectangular-aperture-from-csg-to-lusl)
uses this topology twice, once for segments and once for corners.

1. Intersect and split coplanar operand sides in screen coordinates.
   Classify the open spans on both sides against the final Boolean
   expression. Discard hidden seams, retain a coincident transition once
   with its contributors, and join straight continuations where compatible.
   Carry provenance over the joined spans. Bound intersections, temporary
   storage and output before publication. Reject unresolved precision,
   zero-length sides and point contacts with ambiguous incidence.
2. Connect surviving spans by their construction and intersection keys.
   Each simple loop has a closed sequence of directed segments. Each
   vertex has one incoming and one outgoing segment on that loop.
   Classify a change of direction as one corner. A straight subdivision
   can carry ownership information without producing a corner. Never weld
   nearby positions in a shader or infer adjacency from compacted rows.
3. Use a right-handed local frame. Viewed from the positive normal, walk
   with opaque material on the **right**. An opening runs counterclockwise
   and the outside of a finite plate runs clockwise. For unit tangent
   `t = normalize(end - begin)` and unit normal `n`, the covered direction
   is `cross(t, n)`. At a corner emit the outgoing tangent first and the
   negated incoming tangent second. Both point away from the vertex.
   The positive sweep about `n` from first to second spans the open sector.
   It measures 90° at a rectangular hole and 270° at a plate's outer corner.
4. Preserve the root, contributing operands, sides, intersections and
   incidence in stable element keys. Choose a deterministic local loop
   start and traversal order that survive rigid motion. A topology edit
   can split or remove a selection. Resolve it by provenance or request
   **Rebind**. A world-space sort would change identities on rotation.

Expose **Enumerate Boundary Loops** for contour ranges, **Enumerate
Boundaries** for individual segments, **Enumerate Vertices** for incidence
and **Enumerate Corners** for the turning vertices. Advertise each supported
operation separately. For visibility, intersect the supporting plane once
and classify the crossing against the whole region. A segment's covered
direction only describes its local side. Keep the outer contour in the
scene even when a project selects only the inner loop for diffraction.

#### Separate finite geometry from diffraction support

Check the [bounded opening controls](scene-source-format.md#rectangular-aperture-controls)
before evaluating a field. A side from `a` to `b` has domain
`a + t * (b - a)` with `0 ≤ t ≤ 1`. An interior stationary-point solver
must establish that the whole numerical interval lies strictly between
the endpoints. An outside point gives no interior stationary event.
An interval touching an endpoint needs the model's endpoint treatment.
Never clamp a line solution onto a corner.

Declare support for finite sides, endpoint treatment, corner terms and
higher diffraction orders separately. A model that includes endpoint
effects must identify any overlap before adding a separate corner term.
Reject an incompatible complete measurement. Label intentional omissions
in a partial experiment. A corner can still be inspected with no corner
solver. `CheckPlanarConsumer` compares declared finite-side and corner support
with an evaluated boundary. A checked visibility query may exclude only the owned contact
in the frozen generation, leaving unrelated blockers in force.

### Planar geometry delivery

Keep [the original optical controls](scene-source-format.md#analytic-diffraction-controls)
usable without the modifier editor. The [tracking issue](https://github.com/The-Ludus-Project/Ludus/issues/4213)
links the implementation dependencies.

| Issue | Acceptance boundary |
| --- | --- |
| [Parallel strip evaluation](https://github.com/The-Ludus-Project/Ludus/issues/4214) | Independent membership checks, centred arrays and surviving oriented lines |
| [World and provider integration](https://github.com/The-Ludus-Project/Ludus/issues/4215) | Editable saved expression and one evaluated visibility and boundary provider |
| [Viewport authoring](https://github.com/The-Ludus-Project/Ludus/issues/4216) | Handles, numeric edits, provenance, repair and undo |
| [World Data projection](https://github.com/The-Ludus-Project/Ludus/issues/4217) | Variable-length output and coherent publication under motion |
| [Slit qualification](https://github.com/The-Ludus-Project/Ludus/issues/4218) | Editor and installed SDK reproduce the independent controls |
| [Boundary topology](https://github.com/The-Ludus-Project/Ludus/issues/4219) | After #4214, clipped segments, oriented loops and unique turning vertices |
| [Rectangular cutters](https://github.com/The-Ludus-Project/Ludus/issues/4222) | After #4219 and #4216, editable saved cuts and evaluated visibility |
| [Finite data extraction](https://github.com/The-Ludus-Project/Ludus/issues/4223) | After #4219 and #4217, two typed arrays from one evaluation |
| [Rectangular aperture qualification](https://github.com/The-Ludus-Project/Ludus/issues/4224) | After #4222, #4223 and #4207, installed Editor and LUSL controls |

## Delivery and evidence

Track implementation and dependency edges on the
[design issue](https://github.com/The-Ludus-Project/Ludus/issues/3681)
and [Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1).
Start with a compute full scan and one reusable integrator. Defer native
procedural intersections, arbitrary device-side code selection and a
general-purpose scheduling optimizer. Require a second real implementation
before generalizing a slot.

| Decision to qualify | Evidence that permits the next use |
| --- | --- |
| Change the hit contract | Load the same v1 package unchanged. Compare v2 triangle queries and reconstructed primary hits. Reject mismatched codecs and generations. |
| Bind mixed geometry | Add analytic and bounded SDF providers without editing the tracer. Compare closest, visibility, material and raw linear path results to independent controls. Remove one provider and verify the diagnosed obligation. |
| Share primary work | Compare ray-only and raster plus procedural visibility for identical camera samples. Include occlusion in both orders, cutouts, a mirror, an off-camera blocker and a lens mismatch. |
| Optimize preparation | Compare full scan, shared structure and camera candidates over a fixed edit and navigation sequence. Exercise empty, added, moved and deleted objects, overflow, resize, failed reload and frames in flight. |
| Admit optical combinations | Verify screen visibility, field phase, interference and sensor units against independent fixtures. Test disjoint ownership, missing terms and duplication. Compare a sampled integral with deterministic quadrature. |

Run the same saved World and cooked graph from a clean checkout and an
installed SDK consumer. Report the selected plan and invalidation reasons,
cold and warm preparation, build/refit and traversal times, CPU submission,
GPU frame distribution, candidate and query counts, peak live bytes and
shader variant costs. Include camera motion and scene edits. Keep the
control available. Enable an optimization only after repeatable end-to-end
benefit on its named workload at equivalent results.

Every reference change follows the [paired CPU and GPU requirement](renderer-systems.md#cpu-and-gpu-reference-implementation-requirement).
Set numerical or statistical tolerances before comparison. Use matched raw
linear data without denoising or history. Record qualification by backend
and capability in the [GPU ledger](../development/gpu-coverage-ledger.md).
An unavailable device is a reported gap. A successful shader build alone
cannot qualify transport or performance.
