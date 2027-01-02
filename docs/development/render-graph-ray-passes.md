# Execute a triangle ray pipeline

A `RayTracingPipeline` can run authored ray-generation, miss and closest-hit
functions over the selected World's static opaque triangles. The renderer freezes
an immutable World extraction, builds native triangle BLAS/TLAS structures during
scene preparation, and uploads geometry and camera inputs. A GPU shader uses native
ray queries for accelerated traversal and invokes the authored shading functions; a
renderer-owned image pass transfers GPU-produced colors to the graph's attachment.
There is no CPU tracing or pixel readback in this path. The editor's World/camera
updates create replacement inputs, retaining the last drawable view until they
are ready, just as raster graph updates do.

The default native-query profile requires Vulkan acceleration structures and
`VK_KHR_ray_query`, or Metal acceleration structures/intersection queries on Apple
GPU family 9 or newer. Metal API availability alone does not admit older GPUs
without dedicated ray hardware. Software/CPU Vulkan adapters are excluded. The
shader uses native traversal inside a compute invocation; dedicated ray stages or
shader tables are not required for hardware acceleration. The default
RayTracingPipeline traversal is native. The explicit triangle-loop and compute-BVH
strategies described below use ordinary GPU compute and do not require ray hardware.
Native queries are available on Metal and Vulkan. Packages can also carry WGSL
for eligible [ordered structured-buffer configurations](#access-an-ordered-buffer-by-port-name)
that use software traversal. The package's `capability_profiles.ray_tracing`
lists the targets for which it emitted scene compute or hardware ray recipes.
Metal cooking
requires the SDK-pinned SPIRV-Cross translator (`LUDUS_SPIRV_CROSS` in CMake or
`--spirv-cross` for the package builder).

Request `DeviceDescription.Preferred.RayQueries = true` when creating a device
for a renderer with optional RT, then inspect `GetRayCapabilities` on that actual
device/API. A capable physical GPU is insufficient when its logical device has
not enabled the ray profile. In particular, the currently adopted Vulkan editor
device does not expose ray queries; engine-owned Vulkan device negotiation is a
separate path. Use `Required.RayQueries` for an application that requires native
queries. Software-only configurations do not request this feature. An unavailable native
profile returns `Unsupported` before scene retention or ray dispatch; a failed
replacement preserves the prior drawable view. Old software-ray runtime packages
must be rebuilt; they are rejected rather than reinterpreted as accelerated graphs.

## Reuse ray callbacks in compute pipelines

Assign the same `ray_generation`, `miss` and `closest_hit` manifest programs to
both a **RayTracingPipeline** and a **ComputePipeline** with a Scene input. Keep
the shader sources, ScenePayload and query budgets shared. Choose the pipeline in
each graph configuration; only the node kind and its state differ. Scene compute
nodes use `"state": {}` and inherit the bundle workgroup (64×1×1 when no pass overrides it). A callback compute node
must have all three callbacks and no `compute` shader. Existing single-kernel
compute nodes remain supported.

The graph node is a logical ray program. **Invocation → Invocation type** in the
pipeline editor, accessible from both Properties and the canvas pipeline editor,
selects its execution model without changing the node kind or its callbacks:

| Invocation type | Contract |
| --- | --- |
| Hardware RT pipeline (`RayTracing`) | Uses Metal native intersectors, an intersection function table for alpha acceptance, and visible function tables for ray-generation, closest-hit and miss callbacks. Requires hardware ray traversal and function pointers. Other backends reject this invocation explicitly; it never selects inline-query compute as a fallback. |
| Compute pipeline (`Compute`) | Runs the ray callbacks through a compute entry and selects their query implementation with **Ray traversal**. |

An omitted `invocation.type` retains the legacy compute execution model. Selecting
an explicit Compute invocation defaults to the engine's triangle loop when no
traversal is specified. A logical RayTracingPipeline may select either invocation;
a scene ComputePipeline remains a compute invocation. Metal uses a native function-table backend because the pinned Slang compiler
does not emit Metal ray-generation stages directly. The offline compiler retains
the authored Slang callbacks and lowers the reserved stage/table ABI to native MSL.
Hardware invocation requires the scene callback interface (`scene_interface.version: 1`);
legacy callback signatures use that interface's existing adapters. The driver
independently compiles and links all stages. This does not promise a
performance improvement over inline queries; measure the same scene and settings.

Use **Invocation → Ray traversal** to choose the compute intersection strategy:

| Selection | Behavior |
| --- | --- |
| Automatic | An explicit Compute invocation uses `TriangleLoop`. Legacy documents without an invocation type retain their defaults: shared callbacks in a ComputePipeline use `TriangleLoop`; a RayTracingPipeline and existing single-kernel compute passes use `NativeQuery`. |
| Triangle loop (`TriangleLoop`) | Renderer-owned two-sided ray/triangle intersections scan the selected World's packed triangles. Closest queries retain the nearest accepted hit; visibility queries stop at the first accepted hit. |
| Compute BVH (`ComputeBvh`) | Ordinary GPU compute walks the renderer's packed binned-SAH BVH and tests triangles with float32 edge functions. Closest queries retain the nearest accepted hit; visibility queries stop at the first accepted hit. |
| Native ray query (`NativeQuery`) | Inline native acceleration-structure queries perform triangle traversal. On Metal, each query runs in an out-of-line renderer function rather than in the merged kernel (see below). |
| Custom traversal (`Custom`) | The package-relative **Traversal source** implements closest and visibility queries in compute. No native acceleration structure is created or bound. |

The optional JSON field is `invocation.traversal`:

```json
"invocation": {"type": "Compute", "dimensions": "ColorTarget", "traversal": "ComputeBvh"}
```

Every strategy applies to `TraceClosest`, `TestVisibility` and `TraceAndShade`,
including queries issued by closest-hit and miss callbacks. The wrapper dispatches
the same authored callbacks and preserves payload, query budgets and failure
status. Passes sharing the same callbacks can select different strategies in one
package; the cooked variant includes the strategy so one pass cannot overwrite
another's selection. Changing it rebuilds the wrapper without rewriting shaders.

On Metal, a graph's passes compile into one merged kernel, and inlining native queries into it
corrupted live state on an Apple M5. In the `steinberg-physical-optics` template, camera paths with
several surface and visibility queries per invocation returned infinite radiance, or failed without a
reason, in pixels that varied between identical runs. Every native query therefore runs in the renderer's
`TraceNative` or `TraceNativeVisibility` function, which the Metal translation keeps out of line. The
build rejects a native-query kernel that would inline a query. Callbacks reach these functions through
`TraceClosest`, `TestVisibility` and `TraceAndShade`; they need no change.

The Metal translation also keeps every other function that Slang emits as `[noinline]` out of line in
a ray kernel. That is not safe for every function: on the same GPU, out-of-line calls to some
functions corrupted their callers' live state instead. The `ris-projected-solid-angle` template's MIS
image was 3–4% dark with an out-of-line `SampleBsdfStrategy`, and the guided FG templates latched
garbage failure counts with an out-of-line camera tracer or path record accessors. Those functions
are therefore inlined. Validate a new `[noinline]` in a ray callback with its Metal GPU tests, twice,
since this corruption can vary between identical runs; remove the attribute where it fails.

For custom compute queries, supply a source implementing this function:

```slang
Hit TraceWorld(float3 originWorld, float3 directionWorld,
               float nearDistanceWorld, float farDistanceWorld, bool isVisibility)
{
    return TraceTriangleLoop(originWorld, directionWorld,
                             nearDistanceWorld, farDistanceWorld, isVisibility);
}
```

Select it with
`"invocation": {"type": "Compute", "dimensions": "ColorTarget", "traversal": "Custom", "traversal_source": "queries/custom.slang"}`.
The example delegates to the engine default; replace its body with the desired
query algorithm. Custom traversal can access the selected World's packed geometry.
The custom source must return a packed World triangle index, distance in world
meters and barycentrics through `Hit`. Return `LUDUS_GPU_PREVIEW_INVALID_TRIANGLE`
for a miss or `LUDUS_GPU_PREVIEW_FAILED_TRIANGLE` for failure. Closest queries
return the nearest accepted triangle; visibility queries may return any accepted
triangle. The implementation owns interval bounds, alpha acceptance and bounded
traversal storage; the engine does not substitute another query on failure.
Procedural geometry that cannot identify a packed World triangle is outside this
callback contract. Each pass retains its own source selection, even when callbacks
are shared. Sources and literal includes enter the immutable build snapshot, cache
identity and compiler diagnostics. Shader compilation or publication failure keeps
the preceding active generation.

The loop uses the same fixed-mip material alpha acceptance as native traversal.
Its relative parallel tolerance rejects degenerate and nearly parallel triangles;
its far endpoint is exclusive, and equal-distance hits retain the first packed
triangle. Edge, tolerance and tie behavior can differ from hardware intersection.
It is a linear scan intended for small scenes and comparison, not an acceleration
structure. Strategies are added at this shared traversal boundary rather than in
each author's callbacks.

`ComputeBvh` uses the BVH that scene preparation already builds for every ray
graph; it adds no structure and no preparation work. The kernel shares its node
walk and float32 port of Woop, Benthin and Wald's watertight triangle test with the
[GPU-compute RT1 reference](../architecture/renderer-systems.md#gpu-compute-reference)
(`ray_bvh_traversal.slang`, which reads nodes through `ray_bvh_nodes.slang`, shared
with the [line query](render-graph-scene-shaders.md#find-the-visible-parts-of-a-segment)). Its ray interval is closed: a hit exactly at the
maximum distance is accepted, and equal-distance hits keep the lowest packed
triangle. Candidates pass the same fixed-mip material alpha acceptance as the other
strategies. Each ray's traversal stack holds 64 nodes, and the builder's 48-level
depth limit keeps admitted scenes within it; an overflow would fail the query rather
than return a partial result. Use it for scenes larger than a few hundred triangles,
and `TriangleLoop` for small comparisons. Edge, tolerance and tie behavior can differ
from hardware intersection and from the loop's Moller-Trumbore test. A shader compiler
may fuse the watertight test's edge products into multiply-adds; each edge function is
therefore evaluated in a canonical vertex order, so triangles sharing an edge still
compute opposite values for the same edge. This prevents cracks caused by
multiply-add contraction. For small, distant triangles, an edge value can round
to zero. The paper resolves that ambiguity in double precision and accounts for
rounding in the ray-space transform when testing BVH bounds. The GPU kernel
keeps the zero edge value and widens slab exits. Its shared-edge tests therefore
establish coverage for the tested meshes and rays only.
[Woop, Benthin and Wald, §§3.2–3.3](https://jcgt.org/published/0002/01/05/paper.pdf#page=7)

The `ludus_render_graph_ray_tests` traversal parity test renders a
[fixture](../../tests/sdk_consumer/rg2/traversal_parity/main.lurender.json) with
the three strategies over one set of callbacks. Each pixel encodes the camera
ray's triangle, a secondary closest query's triangle and a visibility result. On
a room with nested blocks, `ComputeBvh` must match `TriangleLoop` and, on devices
with native ray queries, `NativeQuery`. Camera rays sample off the pixel center so
none lies exactly on a corner line, where strategies may break an equal-distance tie
differently. On native Metal (Apple M5) all three images are identical; the test
allows one pixel in a thousand for other backends. Vulkan compiles and first runs
these tests in batch CI. The
compiled kernel uses no native ray constructs; the build test also compiles it to
WGSL with the pinned Slang compiler. WebGPU execution is not part of this profile
yet, so no browser ray recipe is emitted.

A configuration whose ray passes all select `TriangleLoop` or `ComputeBvh` runs on native Metal
or Vulkan devices with the required ordinary compute/storage capabilities, including
GPUs without RT hardware and Vulkan software adapters. Its cooked compute artifact
has no ray-query instructions or acceleration-structure binding. Preparation uploads
the World triangle, BVH and material data without creating BLAS/TLAS resources. Callback
sources, payloads, query budgets, persistent buffers, camera updates and transactional
publication use the same contracts as native queries.

A configuration containing any `NativeQuery` pass still requires enabled native ray
support. An unavailable explicit native strategy returns `Unsupported`; it is not
silently changed to another traversal. Native and software configurations can share
one package and the same authored callback functions. Cooking a configuration selects
its matching compute artifact and records each pass's traversal requirement in
version 18 runtime packages. Earlier package versions retain native-ray requirements.
Version 19 additionally records custom software traversal distinctly from the
engine triangle loop. Version 20 carries a separate native Metal stage artifact
and records hardware invocation per pass, allowing mixed native/compute sequences.
Version 22 admits `ComputeBvh` in the same traversal field without a layout change.
Older runtimes reject the new package versions.
Browser rendering remains outside this profile. The legacy RayTracingPipeline
invocation uses inline queries in a compute wrapper. Explicit hardware invocation
uses native stage and intersection function tables on supported Metal devices.
Profiling labels those operations **Native RT** (`gpu.raytracing`); Metal submits
them through a compute encoder, so physical encoder type alone does not identify
the traversal or callback execution model. The final image copy remains raster. Any-hit, procedural intersection and callable stages
remain outside this triangle callback profile.

## Bind a direction proposal

A scene compute program can select a project sampler and its probability
density together. Use shader manifest version 2 for this feature. Existing
version 1 manifests, traversal slots, graph files and runtime package formats
keep their meaning. Selection happens during the offline build.

The example in `tests/sdk_consumer/rg2/direction_proposals` integrates
$\cos(\theta)/\pi$ over the upper hemisphere. Its `Uniform` and `Cosine`
graph configurations assign different compute program IDs to the same node.
Both program declarations name `main_shaders/estimate.luslh` and the function
`Estimate`. The following fragment shows the second program's complete choice.

```json
"operation": {"id": "Bounce", "version": 1, "provider": "Cosine"}
```

In the manifest's `operations` array declare the allowed providers. For
example, a Metal build of this graph uses the following record.

```json
{
  "id": "Bounce", "interface": "BounceProposal", "version": 1,
  "role": "DirectionProposal", "cardinality": "Exclusive", "stage": "compute",
  "space": "Tangent", "measure": "SolidAngle", "units": "InverseSteradian",
  "resources": [], "effects": [], "capabilities": ["compute-storage"],
  "profiles": ["metal"],
  "providers": [
    {"id": "Uniform", "type": "UniformHemisphere", "source": "main_shaders/uniform.luslh",
     "measure": "SolidAngle", "profiles": ["metal"]},
    {"id": "Cosine", "type": "CosineHemisphere", "source": "main_shaders/cosine.luslh",
     "measure": "SolidAngle", "profiles": ["metal"]}
  ]
}
```

The project owns the local operation ID, interface name, provider types and
headers. The SDK's `render_graph_operations.py` owns the v1 signature. It
generates the named LUSL interface and checks the selected struct against it.
Implement both methods in one self-contained header, for example
`struct CosineHemisphere : BounceProposal`.

| Method | Contract |
| --- | --- |
| `DirectionSample Sample(in float32x2 unitSample)` | Map two uniform coordinates in [0, 1) to a unit `DirectionTangent` above the positive tangent Z hemisphere and a positive `Density` per steradian. A null draw returns the zero record and contributes zero without resampling. |
| `float32 EvaluateDensity(in float32x3 directionTangent)` | Replay the unconditional density at any unit direction, including the probability of selecting this event. Return zero outside support. |

Call `SampleDirection(unitSample)` and `EvaluateDirectionDensity(directionTangent)`
in the estimator. It owns the random dimensions, weighting, null handling and
any scene access. Only continuous proposals are supported. Keep material
values and runtime settings out of the binding. A provider uses arithmetic
and the supplied FoundationMath imports. Move extra includes, resource access
and observable effects to the caller. The compiler checks signatures and
declarations. Test normalization and replay numerically for each new provider.

The operation admits Metal and Vulkan (`spirv`) scene compute with
`compute-storage`. Each chosen provider must cover every package profile.
Use an explicit tuple for each program. There is no discovery order or
implicit default. A missing method, resource binding or incompatible declaration
rejects the build before it changes `current.json`. Correct the named provider
or select a compatible one. Look in `build-report.json` under
`operation_bindings` for the package-qualified implementation, source revision,
estimator, program, generated entry and profiles. Each entry becomes an ordinary
compute kernel through the existing graph linker.

The `ludus_sdk_ray_storage_direction_proposals` test runs both configurations
from source or the installed SDK. It checks one sample per pixel at 16 stratum
centers. Raw accumulation holds half the importance weight, sampled density
and replayed density. For horizontal coordinate $u$, uniform sampling gives
$1-u$ and $1/(2\pi)$, while cosine sampling gives $1/2$ and
$\sqrt{1-u}/\pi$. Each channel must agree with the CPU formula within
$2\times10^{-6}$ absolute error. This checks a graph extension and leaves
the reference path tracers unchanged.

## Resolve proposals by scene role

Use this form in a manifest v2 compute program when the implementation depends
on the [declared Scene classes](render-graph-scene-shaders.md#declare-scene-domains-per-role). For example,
admit `Opaque` and `Analytic` receivers and give the program this binding.

```json
{
  "operation": {
    "id": "Project",
    "version": 1,
    "scene_role": "receiver",
    "selections": [
      { "id": "Bounce", "class": "Analytic", "provider": "Cosine" }
    ]
  }
}
```

Declare `Project` and `Bounce` as exclusive direction proposals. Give
`Project` a provider with `"requires": [{"id":"Bounce","version":1}]`.
Inside its header, initialize `PROPOSAL_Bounce child = 0;` and delegate
both methods to that concrete type. Set `"default": "Uniform"` on the
`Bounce` operation. This makes the analytic receiver use cosine sampling
and the opaque receiver use uniform sampling.

In the estimator call `SampleDirectionForAnalytic` and
`EvaluateDirectionDensityForAnalytic` together. The compiler emits the
same pair for each class. Unsuffixed calls are available when every
class binds the same specialization. The estimator supplies the dispatch
logic. One program ID has one static class map across configurations.

- A provider may narrow its scope with `"domains": {"receiver": ["Opaque"]}`.
  Requirements inherit the role and class. An explicit selection wins over
  the operation default. A program-level `provider` selects the root for all
  classes. With neither choice, exactly one provider must cover the domain.
  A bad choice fails even if another provider would work.
- Every binding must support all package profiles. Provider `capabilities`
  can only name capabilities already supplied by the operation. Even an
  empty class retains its `compute-storage` requirement. Supply
  `available_capabilities` to Python `cook_runtime` to check a known device
  before publishing. Runtime admission still checks the actual device.
- Each operation admits eight providers and each provider four direct
  dependencies in a manifest of up to eight operations. Set
  `budgets.operation_specializations` to limit distinct concrete providers
  including their dependencies (default and maximum 128). The compiler
  shares identical bindings across callers and configurations. Changing
  counts or the camera leaves the bindings alone. Changing a header or
  child binding changes its parent key. The linked stage cache also
  includes layouts, compiler inputs and target.
- On failure follow the shortest reported path from configuration and
  nested pass through role, class and provider requirements. Repair the
  named edge or choice and rebuild. A rejected build keeps the published
  generation. Inspect `operation_inventory` in the build report or verified
  offline package for caller paths, per-class roots, resource and capability
  obligations, source revisions, generated wrappers and target kernel keys.
  The runtime resource names file carries the selected subset.

To reproduce the two nested configurations, build the installed SDK
consumer in `tests/sdk_consumer/direction_proposals`. Put the SDK's
`lib/cmake/Ludus/render_graph` and the checkout's `scripts/python` on
`PYTHONPATH` in that order. Set `LUDUS_RG1_HELPER` to the SDK's
`lib/cmake/Ludus/shaders`, `LUDUS_RG1_SLANG` to the pinned compiler and
`LUDUS_RG1_CROSS` to the pinned Metal translator. From the consumer build
directory use a fresh output path.

```sh
python -c "from test_render_graph_operation_plan import cook_study; cook_study('study', 'metal')"
./ludus_sdk_direction_proposals study/Uniform.lurgrt study/Cosine.lurgrt
```

The consumer also moves the camera, inserts one analytic sphere and removes
it, checking that all three draws reuse the active generation.
For Linux Vulkan use `spirv` and set `LUDUS_RG1_VALIDATOR` to the pinned
validator. Both runs use the raw controls and tolerance above.

## Bind triangle query providers

A **query slot** names a typed LUSL interface in the build manifest. A
**provider** is a concrete struct that implements it. A compute ray pass binds
one provider of a slot, and the offline build generates the pass's traversal
entry from it. Several implementations of the same closest and opaque triangle
queries can therefore share one package and one set of callbacks. The choice is
a finite, explicit build tuple. No type is resolved, and no shader is linked,
while drawing. This delivers the first slot role of the
[build-time binding design](../architecture/rendering-algorithms.md#bind-implementations-at-build-time)
([#3683](https://github.com/The-Ludus-Project/Ludus/issues/3683)).

Declare slots in the build manifest's optional `query_slots` list:

```json
"query_slots": [{
  "id": "SceneTriangles",
  "interface": "TriangleQueries",
  "role": "SceneTraversal",
  "stage": "compute",
  "resources": ["Triangles", "BvhNodes"],
  "default": "Loop",
  "providers": [
    {"id": "Loop", "type": "LoopTriangleQueries",
     "source": "main_shaders/loop_queries.luslh", "resources": ["Triangles"]},
    {"id": "Bvh", "implementation": "Ludus.ComputeBvh"}
  ]
}]
```

| Field | Contract |
| --- | --- |
| `id` | Unique slot name. The generated entry defines `QUERY_SLOT_<id>` as the bound provider type. |
| `interface` | The LUSL interface each provider implements. A `SceneTraversal` slot uses `TriangleQueries` from the SDK header `scene_triangle_queries.luslh`. Any other interface needs `interface_source`, a package-relative `.luslh` that declares it. |
| `role` | `SceneTraversal` slots are bound by a pass. `Component` slots are bound by another provider through `requires`. |
| `stage` | `compute`, the only stage of this profile. |
| `resources` | The prepared resources the slot admits: `Triangles` and `BvhNodes`. Each provider lists the subset it reads. |
| `profiles` | Optional subset of the manifest profiles. A provider may narrow it further. |
| `default` | Optional provider used when a pass names none. |
| `providers` | At most 8 per slot, each with an `id`, a unique LUSL `type`, a package-relative `.luslh` `source`, its `resources` and optional `requires` (up to 4 `Component` slot IDs) and `profiles`. An SDK provider is only an `id` and the `implementation` it references. |

`Loop` is project-owned; `Bvh` references an implementation that the SDK
installs. The SDK provides `Ludus.TriangleLoop` and `Ludus.ComputeBvh`, listed
in `query_providers.json` beside its shader helpers. A reference takes its type,
source and resources from the SDK that cooks the package, and the build stops
with the missing ID when that SDK does not install it. The easiest way to add
either kind is the [Algorithm Library](#use-the-algorithm-library).

A provider header includes `scene_triangle_queries.luslh` and implements both
queries. This one wraps the engine triangle loop:

```cpp
#pragma once
#include "scene_triangle_queries.luslh"

struct LoopTriangleQueries : TriangleQueries
{
    Hit Closest(in float32x3 originWorld,
                in float32x3 directionWorld,
                in float32 nearDistanceWorld,
                in float32 farDistanceWorld)
    {
        return TraceTriangleLoop(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld, false,
                                 uint32x2(QUERY_MISS_TRIANGLE, QUERY_MISS_TRIANGLE));
    }
    Hit Opaque(in float32x3 originWorld,
               in float32x3 directionWorld,
               in float32 nearDistanceWorld,
               in float32 farDistanceWorld)
    {
        return TraceTriangleLoop(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld, true,
                                 uint32x2(QUERY_MISS_TRIANGLE, QUERY_MISS_TRIANGLE));
    }
};
```

The header declares `Hit`, `QUERY_MISS_TRIANGLE`, `QUERY_FAILED_TRIANGLE`,
`TraceTriangleLoop` (reads `Triangles`) and `TraceComputeBvh` (reads `Triangles`
and `BvhNodes`). Its signatures are checked against compiler reflection with the
other [SDK declarations](../modules/tooling/shader-language.md#sdk-declarations).
`Closest` returns the nearest accepted triangle in the interval; `Opaque` returns
any accepted triangle, or a miss when the segment is unoccluded. A provider can
call its own code instead of an engine traversal, under the same packed-triangle
contract as a [custom traversal](#reuse-ray-callbacks-in-compute-pipelines).

Bind a provider on a compute ray pass with **Invocation → Ray traversal → Query
provider**, then set **Query slot** and, optionally, **Query provider**, or press
**Choose from Library…** to compare the available ones. Both the Properties panel
and the canvas pipeline editor show these fields. In JSON:

```json
"invocation": {"type": "Compute", "dimensions": "ColorTarget",
               "traversal": "Provider", "query_slot": "SceneTriangles", "query_provider": "Bvh"}
```

An omitted `query_provider` selects the slot `default`, or the slot's only
provider. To choose per use, expose the field as a node
[option](render-graph-authoring.md#expose-finite-choices-on-reusable-nodes) with
`"target": "invocation.query_provider"`; each configuration's override then
selects one provider for that configuration.

The build resolves every provider pass before compiling anything:

1. Find the slot and check that it is a `SceneTraversal` slot.
2. Bind the explicit choice, else the default, else the only provider. Then
   bind each `requires` slot the same way, recursively. A repeated slot on the
   path is a cycle.
3. Check that each bound provider admits every manifest profile and that its
   source exists.
4. Generate `_ludus_query/<slot>/<provider>.lusl`. It defines the `QUERY_SLOT_`
   macros, includes the provider sources in dependency order, checks each type
   against its interface with `static_assert`, and defines `TraceWorld` through
   the slot's provider. A pass then uses it as its `Custom` traversal source.
5. Lower the entry with `luslc` under the package's style and specialization
   budget. Compare the engine queries that the lowered entry calls with the
   provider's declared `resources`.

The generated entry, its lowered Slang module and the provider sources enter the
build snapshot and cache identity. Equal declarations produce the same entry
bytes. Changing one provider rebuilds only the kernels that bind it; with
`"kernel_linking": "PerProgram"` the other programs keep their artifact keys. A
comment-only change keeps every key, since comments do not reach the lowered
entry. `build-report.json` lists each binding under `query_bindings`: its ID,
slot, provider, type, generated entry and module, resources, reflected uses,
specializations and the configuration and graph path of each pass.

A failure stops the build before publication, so the active generation remains.
Each diagnostic names the graph file, configuration, node path and field
(`invocation.query_slot` or `invocation.query_provider`), and the repair:

| Failure | Message and repair |
| --- | --- |
| Unknown slot | Lists the declared slots. Declare the slot or correct the name. |
| Missing provider | Lists the slot's providers. Choose one of them. |
| Ambiguous choice | Names the matching providers. Set the slot `default`, or choose one with `invocation.query_provider`. |
| Dependency cycle | Prints the path, for example `A.p -> B.q -> A`. Remove one `requires` entry. |
| Profile mismatch | Names the provider's profiles and the package profile it lacks. Bind another provider, or remove the profile. |
| Non-conforming type | The `static_assert` text, with the generated entry as its source. Implement the interface. |
| Undeclared resource | Names the resource that the provider's engine calls read. Add it to the provider and slot, or call another query. |
| Specialization overflow | The `luslc` budget error. Increase `budgets.specializations` or reduce the provider's template uses. |

### Use the Algorithm Library

The **Algorithm Library** lists the query providers and direction proposals a scene pass can bind, from
the open package and the selected SDK. Open it in one of these ways:

- Right-click a scene ray pass on the canvas (or press the Menu key) and choose
  **Choose Query Provider...**. Properties can stay hidden.
- In Properties or modal Details, press **Choose from Library…** in the
  Invocation part.
- Choose **View → Shader Tools → Algorithm Library** for a tool window that stays open, or run
  **Show in Algorithm Library** in the Code tab of a provider source.

Bind a provider from a clean project:

1. Create a graph from the **Compute ray tracing** template, enter its
   `transport` Subgraph and select the `primary` pass.
2. Choose **Choose Query Provider...**. **Pass** names the graph file,
   configuration and node, and what it binds now.
3. Select `Ludus.ComputeBvh` or `Ludus.TriangleLoop` and press Return or
   **Bind**. The first binding also declares a `SceneTriangles` slot.
4. The template's pass offers its traversal as a public option, which a provider
   replaces. The confirmation lists each option and override it removes and the
   passes that share the node. **Cancel** is the default and changes nothing.
5. Build, or let Live Preview build. Save publishes the binding.

Each choice is one Undo step across the manifest and the graphs.

**Read a choice.** Compatible providers come first; the one the pass binds is
marked *Bound*. The details show the full implementation ID, owner, source and
source revision, interface, role, stage, resources, targets, result, fixture and
every pass that uses it. Three separate lines state the evidence:

| Line | Meaning |
| --- | --- |
| Source check | `luslc` accepted the provider in this draft against its interface and declared resources. |
| Compiled | The package's last published build contains it, for the listed targets. |
| Measured | A recorded run compared its results on a device. The line names the backend, device, date and record. Without one, neither other line shows that the results are correct. |

A build or measurement of an older source revision is marked as such. Providers
under **Not compatible** stay selectable: they name the missing requirement
(interface, role, stage, resource, target, source, dependency or installation),
the shortest path of `slot.provider` steps to it and the repair.

**Make it your own.** **Create Project Draft…** copies the selected provider into
a new `.luslh` file of the package, under a new provider ID and struct type, and
can bind the pass to it. SDK sources are never edited; **Open Source** shows them
read-only. For a project provider that several passes use, **Open Source** lists
those passes first, because an edit changes all of them. Renaming or moving the
file updates its provider declaration.

**Share it.** Every pass can name the provider explicitly, including a pass in
another configuration: select it under **Pass** and bind again. **Set Slot
Default…** changes the passes that name no provider, after listing them.
Adding a second provider never changes those passes: the slot keeps the previous
one as its `default`.

**Repair a broken binding.** If a provider or slot was removed, the library shows
the pass's failure and dependency path above the list. Bind another provider, or
correct **Query provider** in Details. While a replacement fails to build, the
viewport keeps drawing the last accepted generation; the library names that
generation and the candidate's diagnostic separately.

The list describes the draft it was read from. After another edit, editing
buttons wait for the new list, which starts by itself while the window is open.

The same inventory is available without the Editor:

```bash
ludus render-graph providers graphs/Main/main.lushader.json --project .
```

Add `--json` before `render-graph` for the Editor's structured form, and
`--build-directory` to include compiled generations. The Editor builds with the
same command as the CLI, so both bind the same implementations;
`build-report.json` records each binding's implementation ID, owning package and
source revision under `query_bindings`.

The library lists the open package and the selected SDK. Pasting a pass
into another package does not copy its query slot. Bind it again there.

### Inspect and repair a direction proposal

For a manifest v2 [direction proposal](#bind-a-direction-proposal), start
with **Show Render Participation** on a World object. Note the role and
class of the drawing extraction. Open its pass, then choose **Choose Query
Provider...** on the canvas or **Choose from Library…** in modal Details.
These paths also work with Properties hidden.

1. Filter by the full program ID, class, implementation or package-relative
   source path. Read **Draft binding** and **Dependency path**. For example,
   a receiver can reach `ProposalStudy.Bounce.Cosine` through
   `ProposalStudy.Project.Delegate`. Selecting the entry exposes the stage,
   measure, units, capabilities and target profiles. **Open Source** goes to
   the project header. SDK traversal headers open read-only.
2. Check the manifest program ID and affected root configurations and call
   paths. A node ID belongs to a graph. A program ID belongs to the package
   manifest. All calls to that program share the selection for the given
   role and class. Assign a distinct program to a caller that should differ.
3. Choose an available implementation and press Return in the list. Review
   the calls and choose **Cancel** or **Bind all**. One edit changes sampling
   and density evaluation together. Other classes keep their previous
   choices. Undo and Redo apply to the complete manifest change.
4. If the dependency is missing, inspect **Not compatible** and the cause
   above the list. Select a provider covering the named class and all target
   profiles. Restore a missing declaration in the manifest or fix a broken
   header if no single choice resolves the chain. Refresh and build the
   draft. The preview names its drawing generation separately and retains
   the last drawable view on failure. Save and reopen the project.

Compare the result with `ludus --json render-graph providers` using the
same manifest, helper and build directory. Each `operation_choices` row
includes the accepted or rejected choice and the program it would edit.
`key` identifies a scoped specialization in the build report. Published
target keys describe a matching wrapper in the selected build directory.
A successful source check alone does not establish a compiled target or
a measurement. A build may be newer than the frame on screen.

When the selected build report supplies `query_collections`, inspect each
published reducer, member list, empty and failure behavior and caller in
the same window. This read-only view covers the last published package.
Edit the collection in the manifest and rebuild to refresh it. Creating
project copies and changing slot defaults apply to traversal slots only.
The library edits declared exclusive scene compute proposals, including
[nested role-specific choices](#resolve-proposals-by-scene-role). It
does not synthesize new operation declarations or edit wave adapters.

### Query provider limits

- `TriangleQueries` takes no excluded triangles. Callback queries that exclude
  triangles, such as a visibility test that skips its own surface, use the
  engine triangle loop under any `Custom` traversal, including a provider.
- `Custom` traversal validation reports a hit at or beyond the interval's far
  end as a traversal failure. `TraceComputeBvh` accepts a hit exactly at the far
  end, so a provider that wraps it can fail where the `ComputeBvh` strategy does
  not. Shorten the interval or clamp the distance in the provider.
- The resource vocabulary is closed (`Triangles`, `BvhNodes`), and the
  reflected-use check recognizes calls to the engine queries only.
- At most 8 slots per manifest and 8 providers per slot. `Component` slots bind
  through `requires` only; their providers reach each other through the
  `QUERY_SLOT_<id>` macros.
- No runtime package format changes: a provider pass cooks as `Custom`
  traversal, so runtimes that load custom traversal packages load these.
- A merged kernel compiles every configuration's traversal at each query call
  site, and each provider adds its entry to the merged custom traversal. A
  package that binds several providers beside built-in strategies can exceed
  the 2 MiB artifact limit on SPIR-V while the Metal kernel cooks. The fixture
  below, with four configurations and three query sites, reaches 3.0 MB merged
  and about 264 KB per program. Set `"kernel_linking": "PerProgram"`, as it
  does (see [Link one kernel per ray program](#link-one-kernel-per-ray-program)).

The `ludus_render_graph_ray_tests` query provider test cooks the
[query provider fixture](../../tests/sdk_consumer/rg2/query_providers/main.lurender.json)
with the slot default (`Loop`), an explicit option choice (`Bvh`), and the
`TriangleLoop` and `ComputeBvh` strategies as controls over the same callbacks.
Each provider's image must equal its control's byte for byte, with surface
hits, secondary hits and both visibility outcomes present.
`scripts/python/test_render_graph_query_slots.py` covers declarations,
resolution failures and, with compilers, artifact identity and generation
preservation. The installed SDK consumer cooks both choices through the
installed helper. Results by backend are in the
[GPU coverage ledger](gpu-coverage-ledger.md).

## Qualify dedicated ray stages

The Metal triangle pipeline uses three visible function records for generation,
closest hit and miss, and one intersection record for coverage. The device must
enable hardware ray traversal and function pointers. Vulkan can expose inline
queries independently. Direct3D 12, WebGPU and WebGL 2 also leave dedicated
pipeline admission disabled. The viewport selects its authored raster fallback
when dedicated stages are unavailable and identifies the missing capability.

Native shader admission checks the reflected binding slots for both function
tables. The cooker checks that the visible stage indices fill the fixed table
and that triangle geometry uses intersection record zero. The triangle profile
admits recursion depth one, zero bytes of authored native payload and eight
bytes for barycentrics. A flat, shader-local `ScenePayload` can carry up to
4,096 conservatively counted bytes, or the lower limit declared by the project.
Each dispatch creates its own intersection table with the prepared scene and
alpha bindings. The Metal command buffer retains that table until GPU execution
finishes. The visible table stays immutable for the lifetime of its pipeline.

The [dedicated-ray fixture](../../tests/sdk_consumer/dedicated_ray/main.lurender.json)
cooks explicit hardware and inline-query configurations from the same callbacks.
It compares the raw output for two overlapping triangles with distinct material
records. A transparent foreground lets the rear record shade the sample. An
opaque foreground shades from its own record and occludes an interval that ends
before the rear triangle. Different payload values survive the closest-hit call,
and a held Metal queue keeps the first trace pending while the second binds a
new intersection table. The source-tree `ludus_dedicated_ray_acceptance` and
installed `ludus_sdk_dedicated_ray_acceptance` checks exercise these cases. The
Editor journey uses the saved one-cube World and its authored camera to exercise
viewport selection and the raster fallback.

## Support developers and players without RT hardware

The World viewport selects its renderer automatically. An authored project graph
with native-query raytracing passes runs only when the current logical device has enabled native
triangle acceleration structures, inline ray queries and the required compute
profile. A bound project reports an unsupported choice. Select another eligible
graph or use **Force raster** for diagnosis. Without bindings the viewport uses
the engine's authored raster graph and keeps
rendering the current World and camera. A raster project graph continues to run as
a raster graph. The preview status identifies the selected renderer and explains
when hardware raytracing is unavailable on the current GPU/API.

Turn on **Force raster** in the viewport toolbar to draw the engine's default
raster graph instead of the selected project graph, whatever that graph contains:
a raytracing graph, a graph that traces rays in authored compute pipelines, or an
authored raster graph. Use it to exercise the raster path on RT hardware, or to
see a World whose inputs the project graph cannot draw, such as an Atmosphere,
which needs the default graph's clustered deferred programs. This local diagnostic
leaves the graph and shader manifest unchanged. Only unbound projects restore it
with navigation settings. Turn it off to return to Automatic and
re-evaluate the requested project graph. Device restarts
also re-evaluate selection against the new device's enabled capabilities. Pending
or failed replacements keep the last completed image until the new renderer
presents. Automatic renderer selection never changes the authored traversal strategy or invokes CPU raytracing.

When a renderer update fails, the viewport and render graph tab show what to do
next. **Open shader** jumps to the reported source line, and **Show graph node**
selects the node identified by the current build report. **Show diagnostics**
explains the next step and lets you expand **Technical details** or use **Copy
diagnostics** to share the report.

If the viewport says the graph's vertex interface differs from the one the
editor supplies, the editor cannot draw that runtime package, and restarting
Ludus does not change it: the editor's vertex interface is compiled in. The
shader targets in the manifest's `profiles` list do not matter. Either the
graph's `RendererStatic` vertex schema or vertex shader inputs differ from the
engine's, or another engine version cooked the package. **Build & Preview**
recooks it with the editor's own tools; if the message remains, restore the
`RendererStatic` schema and vertex inputs from a render graph template. The last
completed image stays visible meanwhile.

If the graphics processor stops drawing, **Restore preview** starts a new
graphics session and uses the standard raster renderer when available. The view
may briefly go blank during this reset. If the graphics session still works,
**Use raster preview** can switch renderers while keeping the last rendered
image visible. If that switch fails, **Use project renderer** returns to the
project renderer selection.

When a project graph is too slow to navigate, the viewport offers the engine's
default raster graph itself. After three consecutive frames that each take at least one second,
from the camera update before submission to presentation, a **Slow viewport**
message names the measured frame time and asks whether to switch. The first
frame of every generation is not counted, because it includes cold preparation
such as pipeline and acceleration-structure builds. **Switch to raster** turns on
**Force raster**, exactly as the toolbar button does; **Keep current renderer**
(Escape) changes nothing. Either way the message is not shown again for that
runtime package until the editor restarts, so turning **Force raster** back off
keeps the project graph without asking again. The message never appears for
the engine's default raster graph itself, while **Force raster** is on, or while
the viewport is hidden.

### See which nodes cannot run here

The graph canvas compares each enabled node with the viewport device's enabled
capabilities, probed with the same renderer selection the preview uses, and greys
out what cannot run there. Such a card is dimmed, gets a grey header and a dashed
border, and shows a badge below it. Its tooltip names the cause and the fix. A
notice across the top of the canvas summarizes the configuration, and the
Renderer outline greys the configuration and node rows with the same tooltips.
These marks are view-only and never change the draft, selection or undo history.

| Badge | Cause | Fix |
| --- | --- | --- |
| Needs RT hardware | `NativeQuery` traversal (including legacy RayTracingPipeline nodes without an invocation type) on a device without enabled native ray queries | Right-click › **Use Compute BVH Traversal…**, or preview on RT hardware |
| Needs RT pipeline | Hardware RT pipeline invocation on a device without native ray stages | Right-click › **Use Compute BVH Traversal…** |
| Needs GPU compute | Software traversal on a device without compute and storage buffers | Preview on a GPU with compute support |
| Bypassed · no denoiser | A Denoise node in an editor set up without OIDN; the preview skips it | Run init with `--with-denoiser` |
| Not supported yet | A ComputePipeline without a Scene input, or a GraphicsPipeline with stages other than vertex/fragment or a vertex layout other than `RendererStatic`; Build rejects these on every device | Right-click › **Add Scene and View Inputs**, or remove the other stages |
| Desktop editor only | A native ray stage, native ray query or Denoise node requires a desktop device or tool | Open the project in the desktop editor, or cook software traversal for WebGPU when the node supports it |
| N nested nodes can't run | A Subgraph whose imported configuration holds any of the above | **Open Subgraph** and repair the named nodes |

Disabled nodes are not marked, because the compiler bypasses them. Before a viewport
device starts, the canvas makes no device claim and marks only **Not supported yet**
settings. **Use Compute BVH Traversal…** asks first, with Cancel as the default. It
changes only the node's invocation type to Compute and its traversal to `ComputeBvh`,
keeping its callbacks, ports and wires, in one undoable edit. The right-click menu
also lists the cause, so the explanation stays visible with Properties hidden.

Runtime applications ship an authored raster package alongside an optional native
RT package and use `RenderGraphActivation::StageSelected`. After initializing the
activation and setting its drawable reference size, pass ownership of both decoded
packages:

```cpp
const ludus::graphics::rhi::RasterStatus status = activation.StageSelected(
    ludus::foundation::core::Move(rasterPackage),
    ludus::foundation::core::Move(rayPackageOrNull),
    shouldForceRaster == true
        ? ludus::graphics::renderer::RenderGraphPreference::ForceRaster
        : ludus::graphics::renderer::RenderGraphPreference::Automatic);
```

The optional ray package may instead be a software-only `TriangleLoop` or `ComputeBvh` configuration.
Automatic then stages it without requiring native ray capabilities; its normal compute
admission still applies. Force raster continues to select the raster package. Activation
reports `ComputeRayTracing` for the software configuration and `HardwareRayTracing` when
any pass requires native queries.

The raster package is mandatory and must contain no raytracing pass. An omitted
ray package selects raster even on RT hardware. For native-query packages, selection
queries enabled native capabilities before preparing any ray shader or acceleration structure, releases
the unselected package and then follows normal asynchronous activation. Use
`GetReport().ActiveRenderer` to identify the drawing renderer and
`CandidateRenderer` for a staged selection. Re-stage fresh packages to change the
runtime preference. `SelectRenderGraphRenderer` exposes the same capability policy
for hosts that manage their own package loading. Packages still need artifacts for
the selected backend and the host's compiled CPU interface. Malformed packages,
shader/scene errors and allocation failures remain explicit errors; selection does
not hide them by rewriting a graph.

Keep World, gameplay and material inputs shared; only renderer-specific effects
and quality settings should depend on RT. Software traversal configurations keep
the same World, camera and material inputs on devices without native ray support. Raster can use authored shadow maps,
probes, baked lighting and reflection approximations. Validate both renderer
selections and the explicit unsupported-RT case in CI; native ray pixel tests
require a qualified physical GPU. An RT-only host can instead use `Stage` and
report the unsupported-hardware error as its minimum requirement. Browser backends
select raster and perform no raytracing.

Author three manifest programs with these built-in function interfaces:

| Stage | Manifest input / output | Authored function |
| --- | --- | --- |
| `ray_generation` | `RayLaunch` / `Ray` | `Ray GenerateRay(RayLaunch launch)` |
| `miss` | `Ray` / `Color` | `float3 ShadeMiss(Ray ray)` |
| `closest_hit` | `RayHit` / `Color` | `float3 ShadeClosest(RayHit hit)` |

Each program still declares `id`, `stage`, package-relative `source`, `function`,
`input`, `output` and an empty `bindings` array. The builder supplies these input
types. `Ray` contains `OriginWorld`, `MinDistanceWorld`, `DirectionWorld` and
`MaxDistanceWorld`, in world meters; directions must be finite unit vectors and
distances finite, nonnegative and ordered. `RayLaunch` supplies `PositionPixel`,
`ExtentPixel` and `CameraRay`, a center ray clipped to the current camera's near/far
planes. Return that ray or author another one. `RayHit` supplies `IncomingRay`,
`PositionWorld`, `DistanceWorld`, geometric `NormalWorld`, packed world triangle
`Primitive`, vertex-one/two `Barycentric` weights and `Color` (RGB material tint;
its W component is reserved). Hit/miss functions return linear RGB, clamped into
RGBA8 with opaque alpha. Invalid/nonfinite/negative colors or invalid rays show
magenta error pixels. This profile performs exactly one trace per pixel; it adds
no lights or automatic transport model.

Declare the linked technique alongside the manifest's existing static opaque
setup technique:

```json
{
  "id": "RendererTriangles.RayTracing",
  "configuration": "RayTracing",
  "ray_generation": "Generate",
  "miss": "Miss",
  "closest_hit": "Closest",
  "recipes": [
    {"id": "Triangles"}
  ]
}
```

Select those exact program IDs in the node's Shaders table. New ray nodes use
`"state": {}`: the selected execution profile derives its limits automatically.
The triangle profile resolves to `max_recursion: 1`, `payload_bytes: 0` and
`attribute_bytes: 8`. Attributes are the intersection's `float2` barycentric
coordinates; normals, UVs and material data come from the triangle and scene.
There is no byte count to maintain when editing ordinary shader code.

**Pipeline State → Overrides** exposes the explicit limits in both
Properties and the canvas node editor. Each field can remain **Automatic**;
**Use automatic settings** clears all overrides in one undoable edit. Collapsing
Overrides retains authored values. Existing numeric state and recipe records stay
compatible and are never silently rewritten; invalid overrides receive a build
diagnostic. In particular, old drafts with `attribute_bytes: 0` can be repaired
with **Use automatic settings**. Omitted limits in a manifest triangle recipe
resolve identically, and built packages record the concrete effective state.
Explicit overrides must match the supported profile. Custom intersection
attributes require a procedural geometry profile; procedural execution is not
currently supported. Trace recursion is independent of an integrator's bounce
count.

Declare exactly one input each of type Scene, View and ColorTexture, and one
RGBA8Unorm color output naming that color input as its `target`, with `Clear` and
`Store`. In the editor, add the color through **Writable Resources**; its paired
input and target association are automatic. Port names are authored, not fixed.
New ray nodes use **Invocation > Launch size > Match color target**
(`"dimensions": "ColorTarget"`). The compiler derives `[width, height, 1]` from
the connected writable color target separately for each graph instance; the
Plan lists the resolved launch dimensions. Reusing the subgraph with a different
target extent requires no edit to its ray node. **Explicit size** launches the
entered `[width, height, 1]` even when the target resizes. The renderer clears the
target and stores returned colors at the corresponding texels from the top-left
origin, clipping writes to the target bounds. A larger target keeps its clear
color beyond the launch rectangle. A visibility-driven pass requires one
invocation per visibility texel, so use **Match color target** for a
view-relative visibility input.
The same launch-size controls are available from the canvas node editor with
Properties hidden. Feed Scene and Camera into those inputs,
the target into both Camera's designated target and the ray node, and the ray
color output into Export. Use a single-sample offscreen target. Raster and ray
versions of a renderer can be separate configurations; do not branch physical
writes from the same attachment version.

An execution plan includes only dependencies of Export/Present operations,
root configuration outputs, and explicit active-camera routing obligations.
Disconnected pipeline/subgraph drafts do not require shader assignments, bound
inputs or execution-profile support until a live route consumes them. Inside a
retained subgraph, only consumed interface output branches and explicit effects
are expanded. A retained subgraph still requires its declared interface inputs;
an unused interface output does not change the selected pipeline's attachment or
shader contract. Nested Export/Present operations and active cameras are explicit
effects and are retained even without an interface-output consumer.

All saved configurations still receive structural validation: malformed fields,
missing ports, type-mismatched wires, duplicate incoming connections, import
recursion and cycles remain errors, including on unused branches. Required-output
consumer checks apply to retained subgraphs and live consumers. Library inspection
can report an incomplete draft's interface without requiring execution-ready inputs.
Compilation never removes or rewrites unused authored nodes, ports or wires.

The target-derived launch mode uses each target's resolved extent, including
[shared and view-relative render sizes](render-graph-authoring.md#share-render-sizes). Runtime launch coverage
follows the instantiated color extent; adaptive resolution remains separate work.

The profile admits up to four consecutive ray invocations per configuration, up to
eight distinct callback sets across a package's configurations, and the existing graph
mesh/item limits. Callback selection and invocation count are separate limits; switching
configurations does not spend another invocation in the active plan. Multiple invocations or persistent buffers require the scene callback interface. It rejects native ray payloads, recursive tracing, additional hit groups,
any-hit/intersection/callable stages, resources beyond the two persistent buffer slots and optional visibility/depth pair, masked/transparent or
deformed geometry and infinite-far cameras. A finite reverse-Z camera is drawn with
its exactly equivalent conventional camera, as described for the
[World viewport preview](render-graph-authoring.md#preview-a-cooked-generation). Color is the only produced
aspect; no ray depth output is inferred. Ray preparation has renderer-owned
4 GiB CPU and 6 GiB GPU limits on 64-bit hosts (2 GiB each on 32-bit hosts)
across retained jobs; device storage limits can be tighter. The existing static opaque setup technique remains in the manifest
for shared mesh/snapshot ownership and is never used to rasterize ray scene
geometry. A complete source example is the
[SDK ray fixture](../../tests/sdk_consumer/rg2/raytracing/main.lurender.json) and its
[manifest](../../tests/sdk_consumer/rg2/raytracing/main.lushader.json.in).

Build, cook and activate it through the same graph commands as a raster package.
SDK callers using `RenderGraph::Render` need no separate ray job. Callers composing
an acquired frame call `PrepareEncoding()` between frames before `Encode()`, then
`ConfirmSubmission()` with their actual `EndFrame` token. Preparation and failed
candidates preserve the last drawable scene; an exported color is valid only
after its tracked producer completes. Shader changes continue through immutable
packages and atomic graph activation.

## Order ray passes and share persistent buffers

This ordered profile uses raw `Buffer` nodes and fixed `uint4` shader slots.
The separately described `StructuredBuffer` profile retains typed schemas and
per-job reset behavior for a single ray pass; the profiles cannot share one
executable configuration.

Create up to four Ray Tracing Pipeline nodes for candidate generation, temporal reuse,
spatial reuse and final shading. Give each node its own registered ray-generation,
miss and closest-hit programs. They share the manifest's `scene_interface` payload
and query budgets, while each invocation receives its selected callbacks. Callback
sources are isolated in generated namespaces, so different files may use the same
function names. Reusable type/helper headers are included globally; do not make a
callback source depend on declarations hidden in another callback source. All ray
nodes must form one consecutive sequence in the lowered execution plan; raster
passes may precede or follow it.

Add a **Buffer** node from the canvas Add Node menu or Properties. **Edit Node** on
its canvas context menu edits the same byte-capacity field, with undo and explicit
Save. A buffer starts with sixteen zero bytes. Set `bytes` to the required capacity,
a positive multiple of sixteen, at most 256 MiB per buffer. For example, a
96 × 64 image with one `uint4` per pixel needs:

```json
{"id": "reservoirs", "kind": "Buffer", "bytes": 98304}
```

In each ray node, add up to two **Buffer** Read Inputs. Pair each with a **Buffer**
Writable Resource using `Bytes`, **Load**, and **Store**. Connect `reservoirs.buffer`
to the first writer, then connect that writer's buffer output to the next pass's
input. Continue through the sequence. Connect the color outputs in the same way
and route the final color to Export. Branching two writers from an earlier version,
within-frame cycles, and binding the same allocation in both slots of one pass are
errors. Unconnected optional Buffer inputs are not an executable binding: remove
an unused declaration. Missing slots receive private dummy storage.

Use the Buffer input names from the node. A port named `history` becomes
`resources.History` on the callback's final `<FunctionName>Resources resources`
parameter. In LUSL include `graph_resources.luslh`. The compiler owns the
descriptor bindings. Direct references to `GraphBuffer0` and `GraphBuffer1` fail
in authored shaders and their includes, even when a callback accepts Resources.

For raw storage each record is a sixteen-byte word. Check `GetCount()` before
indexing. For example, copy a pixel between two named ports after checking capacity.

```slang
uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
uint4 previous = resources.History.Load(pixel);
resources.Reservoir.Store(pixel, previous);
```

Pass a writable raw port's `.Words` to helpers taking an
`RWStructuredBuffer<uint4>`. Read-only views omit that handle and `Store`.
Hit and miss callbacks can declare their own final Resources parameter to
access the same named ports as their ray generator.

A build compiles every program in the manifest, including programs whose passes the
selected route skips. For a pass outside every selected plan, the build takes the
record of a structured Buffer port and the type of a named texture port from the
graph document. The callback therefore compiles against the same Resources fields
whichever route is selected.

For spatial reuse, read neighbours from one allocation and write the other, then
swap their input order in the next pass. Separate passes establish GPU visibility;
there is no cross-thread synchronization between arbitrary pixels inside a dispatch.
The graph conservatively declares both slots read/write, even if a particular
callback only reads one. Native RHI dependencies track the final storage versions
as history roots. The sequence compiles into one ordered graph, so shared resources
are imported once and RAW/WAR/WAW hazards span every invocation. The default RHI
logical-resource ceiling is 64; explicitly smaller device limits may reject a
sequence. Resource and byte budgets still include all retained scenes/jobs.

Buffers belong to the graph instance. They are zeroed once on creation, survive
frames, camera/World replacements and attachment-only resize, and are released
with the graph through normal GPU retirement. Shader edits that activate a new
graph instance create fresh buffers. Fixed `bytes` capacities stay unchanged on
resize: allocate for the intended maximum or rebuild with larger capacity. For
automatic capacity, use `bytes_per_pixel` (a multiple of 16, at most 4096) and
`extent: "RenderSize"`, then connect a size output to the buffer's `size` input.
Pixel buffers stage zeroed replacements when capacity changes, publishing beside
the matching attachments and scene. The
shader owns history validation, reprojection, and reset metadata, including changes
to scene generation, camera, extent or reservoir layout. A previous-frame resource
is the persistent allocation's contents; do not draw a cyclic edge back into the
same frame's first pass.

Without an [Accumulate node](render-graph-scene-shaders.md#accumulate-ray-samples-explicitly), this profile
executes every frame and presents that frame's radiance without color averaging. `launch.SampleIndex` is a bit-preserved
32-bit invocation counter that starts at zero with each new scene job and wraps;
it is not a persistent-buffer validity flag. `HasPendingSamples()` stays true for
individual-sample output; an explicit final Accumulate node supplies a stop limit. Finish the
previous producer and export consumers before the next frame. Pending or failed
candidate preparation cannot write the live buffers; GPU shader writes in an
encoded frame are ordinary persistent effects and are not rolled back.

The [ordered-ray fixture](../../tests/sdk_consumer/rg2/ordered_ray/main.lurender.json)
and its [shaders](../../tests/sdk_consumer/rg2/ordered_ray/main_shaders/initial.slang)
exercise independent callbacks, inter-pass writes and cross-frame accumulation of
buffer values. They establish the storage/ordering seam for an authored ReSTIR
implementation; reservoir sampling, temporal reprojection and disocclusion logic
remain shader policy.

## Link one kernel per ray program

By default the builder links every ray program of an ordered sequence into one
compute kernel, `GraphRayCompute` or one of its variants, and each pass selects its
callbacks by its program index. Each cooked artifact is limited to 2 MiB, both by
the builder ("file byte limit exceeded") and by the runtime package
(`MAX_ARTIFACT_BYTES` in `runtime_package.h`). SPIR-V reaches the limit first, at
about 1.6 times the Metal size, and only Linux cooks SPIR-V, so a kernel that cooks
on a Mac can still fail in Linux CI.

When the merged kernel nears the limit, set `kernel_linking` in the manifest's
`scene_interface`:

```json
"scene_interface": {"version": 1, "surface_queries": 4, "visibility_queries": 4,
                    "kernel_linking": "PerProgram"}
```

`"Merged"`, the default, keeps the single kernel. `"PerProgram"` cooks one kernel
for each program of a configuration, holding only that program's callbacks, and
each pass dispatches its own program's kernel. The ordered sequence, its buffers
and its hazards are unchanged: each pass was already a separate dispatch.

Programs are counted per configuration. Configurations with the same programs
share their kernels, and a configuration's runtime package carries only its own.
A sequence that writes and reads an ordered native record keeps one writer and one
reader layout, and each program's kernel uses the layout of its access.
`"PerProgram"` rejects a **Hardware RT pipeline** invocation, whose native Metal
stages stay one pipeline; select **Compute pipeline** for those passes or keep
`"Merged"`.

Trade-offs:

- **Artifact size.** Each kernel holds one program's callbacks plus the renderer's
  scene, material and traversal code. The largest kernel shrinks to the largest
  single program. The wave-tracing measurements below show the effect.
- **Package size.** The shared renderer code is cooked once per program, so the
  total package grows with the number of programs. The runtime package is still
  limited to 16 MiB.
- **Pipeline count and preparation.** The graph creates one compute pipeline per
  program kernel, instead of one, and reports Ready only after all of them are
  ready. Each kernel compiles separately and in parallel on the shader worker.
  Configuration switching is unchanged: each configuration is a separately
  prepared runtime package, so a switch never compiles a pipeline while drawing.
- **Format.** Version 50 introduced per-program kernels. Current packages also carry
  program IDs for GPU captures. See [Edit and reload graphs](render-graph-authoring.md#edit-and-reload-graphs-rg3)
  for the runtime package contract.

The [wave-tracing template](wave-optics-rendering.md) uses
`"PerProgram"`. Its single configuration runs four ordered programs:
`MeasureTransmission`, `Primary`, `ShadeGeometric` and `ShadeWave`. Their SPIR-V
kernels in bytes, against the 2,097,152-byte limit
([issue 2626](https://github.com/The-Ludus-Project/Ludus/issues/2626)):

| Template cook | Merged | `MeasureTransmission` | `Primary` | `ShadeGeometric` | `ShadeWave` |
| --- | ---: | ---: | ---: | ---: | ---: |
| Default (lattice) | 1,309,544 | 443,960 | 92,216 | 444,632 | 793,896 |
| `WT_BIDIRECTIONAL` `1` | 1,916,584 | 443,944 | 92,216 | 444,632 | 1,400,412 |
| `WT_BIDIRECTIONAL` `1`, `WT_OPTICAL_CONNECTION` `1` (UTD) | 2,079,724 | 472,632 | 92,216 | 444,632 | 1,518,740 |
| `WT_BIDIRECTIONAL` `1`, `WT_OPTICAL_CONNECTION` `2` (Fraunhofer) | 2,000,196 | 452,592 | 92,216 | 444,632 | 1,459,032 |
| `WT_BIDIRECTIONAL` `1`, `WT_OPTICAL_CONNECTION` `3` (then gated) | over the limit | 526,208 | 92,216 | 444,632 | 1,678,420 |

Bidirectional UTD's largest kernel keeps 578,412 bytes of headroom, against 17,428
merged. Its SPIR-V runtime package grows from 2,089,348 to 2,538,104 bytes (21%). On
Metal its largest kernel shrinks from 1,338,747 to 966,141 bytes, and its runtime
package grows from 1,349,448 to 1,590,000 bytes (18%). The last row was measured with
the template's gate for that combination removed from a scratch copy.

The table records the change that introduced per-program kernels. Since then, the
template compiles bidirectional multiple-edge UTD and declared
[distant coherence widths](wave-optics-rendering.md#distant-and-environment-emission)
([issue 2283](https://github.com/The-Ludus-Project/Ludus/issues/2283)). The current
kernels, in bytes, before and after that change:

| Template cook | `MeasureTransmission` | `Primary` | `ShadeGeometric` | `ShadeWave` |
| --- | ---: | ---: | ---: | ---: |
| Default (lattice) | 444,836 → 453,624 | 92,208 | 445,640 | 795,124 → 815,124 |
| `WT_OPTICAL_CONNECTION` `1` (UTD) | 473,524 → 482,296 | 92,208 | 445,640 | 868,640 → 888,624 |
| `WT_OPTICAL_CONNECTION` `2` (Fraunhofer) | 453,484 → 462,272 | 92,208 | 445,640 | 828,752 → 848,752 |
| `WT_OPTICAL_CONNECTION` `3` (multiple-edge UTD) | 527,100 → 535,872 | 92,208 | 445,640 | 975,268 → 995,252 |
| `WT_BIDIRECTIONAL` `1` | 444,820 → 453,608 | 92,208 | 445,640 | 1,401,544 → 1,430,304 |
| `WT_BIDIRECTIONAL` `1`, `WT_OPTICAL_CONNECTION` `1` | 473,508 → 482,280 | 92,208 | 445,640 | 1,519,872 → 1,548,616 |
| `WT_BIDIRECTIONAL` `1`, `WT_OPTICAL_CONNECTION` `2` | 453,468 → 462,256 | 92,208 | 445,640 | 1,460,164 → 1,488,924 |
| `WT_BIDIRECTIONAL` `1`, `WT_OPTICAL_CONNECTION` `3` | 121,744 → 535,856 | 92,208 | 445,640 | 1,018,308 → 1,708,296 |

Before the change, the last row's kernels held the gate's failure path instead of the
chained operator. Its largest kernel now keeps 388,856 bytes of headroom. The coherence
draws add about 9 KB to `MeasureTransmission` and 20–29 KB to `ShadeWave`; no
out-of-line helper was added.

[Deeper light subpaths](wave-optics-rendering.md#deeper-light-subpaths) (`WT_BIDIRECTIONAL` `2`) estimate scalar
transport, so they were measured against the scalar `WT_BIDIRECTIONAL` `1` cook, both with
`WT_POLARIZATION` `0` and the lattice operator: `ShadeWave` grows from 1,464,088 to
1,765,408 bytes, keeping 331,744 bytes of headroom, and the other three kernels keep their
sizes. A first version was 2,325,320 bytes. Light subpaths therefore trace every vertex
through one closest-hit site and evaluate a vertex's five BSDF values in one loop, since
each inlined `TraceClosest` or `EvaluateStandardBsdf` adds its whole traversal or material
model to the kernel. No out-of-line helper was added.

To measure a kernel's SPIR-V size on a Mac, copy the staged graph inputs
(`<build>/modules/graphics/renderer/rg2-inputs/<graph>`) and set
`"profiles": ["spirv"]` in the copied manifest. Cook the copy with
`cmake/render_graph/build.py`, using the arguments from `build.ninja`, and read the
`.spv` sizes under the output package's `programs/` directory. The pinned
`spirv-val` is Linux-only, so for a scratch measurement only, cook with a copied
helper whose SDK-pin checks are removed.

### Intel Mesa shader uploads

An unpatched Intel ANV Mesa 26.0.8 build can lose the Vulkan device or produce
incorrect results when a compiled native kernel crosses a shader-heap buffer
boundary. The package's 2 MiB limit measures the cooked artifact; the driver also
allocates its compiled native code. A successful SPIR-V cook and validation do
not establish that the driver's upload is correct.

Update to a distribution Mesa build carrying the upstream fix, then restart
applications that loaded the old driver. The fix is included in
[Mesa 26.1.8](https://docs.mesa3d.org/relnotes/26.1.8.html) and
[26.2.1](https://docs.mesa3d.org/relnotes/26.2.1.html). Ubuntu 26.04's updates
archive offers `26.2.4-1ubuntu1~26.04.1` as of December 2, 2026. Verify the driver
actually loaded with `vulkaninfo --summary`; retain its version, PCI device ID
and selected ICD with qualification evidence. An isolated comparison can select
an installed, compatible ICD for one process:

```sh
VK_DRIVER_FILES=/absolute/path/to/intel_icd.json vulkaninfo --summary
VK_DRIVER_FILES=/absolute/path/to/intel_icd.json ./scripts/test linux-clang-development
```

Keep the graph, inputs, artifact limits and test deadlines unchanged when
comparing drivers. A smaller kernel can avoid the faulty upload without fixing
the driver. Thank you to mmes for Mesa's
["anv: fix upload of shader kernels spanning more than one heap BO"](https://chromium.googlesource.com/external/gitlab.freedesktop.org/mesa/mesa/+/769b2d6ab13ca509487ff38f12a0bdb892343c17),
which corrects the source offset and tail copy across those buffers.

## Size an ordered Buffer from a shader struct

On the canvas, open the Buffer's **Edit Node…** dialog or select it in
Properties. Choose **From shader struct…**, select a package-relative `.luslh`
or `.slang` file, and choose the struct it declares. **Edit Declaration…**
opens the declaration in the main Code workspace. Edit the file, then choose
**Return to Buffer Sizing**. The form restores your pending values and refreshes
the struct choices from the current source draft. If the file declares one
struct, the picker selects it automatically. Set **Element capacity** and click
**Apply** to update the Buffer.

To start a file, choose **New Shared Shader File…**, enter its path, and define
the struct in the creation dialog. The dialog defaults to a LUSL header and also
offers Slang. Source and sizing edits have separate undo steps. **Save Render
Graph** publishes both, and Cancel in Buffer sizing dismisses the pending sizing
values.

For a shared declaration, **Storage size** in Buffer sizing and the Buffer's
**Shader struct** summary show the reflected bytes per element and total bytes
from the current draft. The preview multiplies the stride by the element
capacity and rounds up to a 16-byte word. The total updates as you change
**Element capacity**, even when an unrelated shader prevents the graph from
building. Save the sizing and declaration changes and run **Compile Shaders** to
apply the new allocation.

An ordered Slang shader can declare the struct in its existing program file.
Select that file and the type in **Buffer sizing**. Previewing an inline
declaration requires its linked shader context. Ordered Slang callbacks
linked in the same shader context can use that layout, including through named
Buffer ports. Use a shared declaration across separate contexts or with a named
LUSL Buffer port. Named LUSL shaders get the linked type through
`graph_resources.luslh`. Positional Slang shaders sharing a separate `.slang`
declaration include it with a quoted path relative to the shader source.

For a UTD edge table, choose **one** element because the table already contains
its own fixed-capacity array.

```slang
#pragma once

static const uint MAX_EDGE_COUNT = 256;

struct EdgeRecord
{
    float4 BeginWorldAndLength;
    float4 EndWorldAndCumulativeLength;
};

struct EdgeTable
{
    uint4 Header;
    EdgeRecord Edges[MAX_EDGE_COUNT];
};

static const uint EDGE_RECORD_WORDS = sizeof(EdgeRecord) / sizeof(uint4);

EdgeRecord LoadEdgeRecord(RWStructuredBuffer<uint4> words, uint edgeIndex)
{
    uint firstWord = 1 + edgeIndex * EDGE_RECORD_WORDS;
    EdgeRecord edge;
    edge.BeginWorldAndLength = asfloat(words[firstWord]);
    edge.EndWorldAndCumulativeLength = asfloat(words[firstWord + 1]);
    return edge;
}

void StoreEdgeRecord(RWStructuredBuffer<uint4> words, uint edgeIndex, EdgeRecord edge)
{
    uint firstWord = 1 + edgeIndex * EDGE_RECORD_WORDS;
    words[firstWord] = asuint(edge.BeginWorldAndLength);
    words[firstWord + 1] = asuint(edge.EndWorldAndCumulativeLength);
}
```

```json
{
  "id": "edges",
  "kind": "Buffer",
  "shader_struct": {
    "source": "main_shaders/edge_table.slang",
    "type": "EdgeTable",
    "count": 1
  }
}
```

This layout allocates 8,208 bytes. Read the table with `resources.Edges.Load(0)`.
Check the populated count in the header before reading an edge, and bound all
writes by `MAX_EDGE_COUNT`.
Wire the Buffer into the
producer and the producer's updated output into the consumer, with the same
paired **Load**/**Store** resource as for a fixed-byte Buffer.

## Access an ordered Buffer by port name

Connect a Buffer to a scene compute or radiance ray-generation shader. New
shaders created in the Editor include a final `<FunctionName>Resources resources`
parameter. Its members follow the connected ports. Open **Shader API** to see
their element types and access, or complete after `resources.` in either LUSL
or Slang. The Editor supplies the generated LUSL resource include in the source
template and links the selected layout for both languages.

For a port named `edges` and a function named `BuildEdges`:

```slang
float3 BuildEdges(SceneContext scene, RayLaunch launch, inout RayQueryContext queries,
                  BuildEdgesResources resources)
{
    uint index = launch.WorkItemIndex;
    if (index < resources.Edges.GetCount() && index < GetSceneInfo(scene).TriangleCount)
    {
        TriangleData triangle = GetTriangle(scene, index);
        Edge edge;
        edge.BeginWorld = triangle.Position0World;
        edge.EndWorld = triangle.Position1World;
        resources.Edges.Store(index, edge);
    }
    return float3(0);
}
```

This example writes the first side of each processed triangle. Put `Edge` in
`edge.slang` with `float3 BeginWorld` and `float3 EndWorld`, then choose that
file and type in **From shader struct…** and set the element capacity. Configure
the producer with **Work items** and an `edges` **Writable Resource**. Connect
its output to an `edges` **Read Input** on the consumer. The graph supplies
the type to both programs. The consumer reads a record with
`Edge edge = resources.Edges.Load(index);`. Check the populated count as well
as the allocation capacity returned by `GetCount()`.

For an existing scene callback, open its source and choose **Shader API → Add
Buffer Access…**. Review the change and apply it to add the final Resources
parameter and the generated include for LUSL as one undoable draft edit.
Shader API lists compatible connected Buffer fields while the upgrade is
pending. If a read-only Buffer needs this upgrade, activate the build error to
open the affected callback with Shader API visible. **Save** publishes the edit.
Replace positional accesses in the body with the named field's `Load` or `Store`.
Pass the field or its writable word handle to any shared helpers.

You can also add the final Resources parameter yourself. In a LUSL callback,
add `#include "graph_resources.luslh"` alongside the scene include and declare
the parameter as `in BuildEdgesResources resources`. The generated interface
already exposes the selected Buffer layout to named callbacks.

The member name capitalizes the port's first letter and preserves the remaining
spelling. Named views load and store whole records using the reflected layout.
Supported fields are 32-bit scalars and vectors, nested records and fixed arrays.

Choose **Native structured buffer** in Buffer sizing for an ordered scene
compute writer and a read-only consumer. The same graph allocation is bound
as `RWStructuredBuffer<EdgesData>` in the writer and
`StructuredBuffer<EdgesData>` in the reader. Use a shared declaration and
named Buffer access in both shaders. A second named port can use raw word storage.

Use **Compute** invocation for the ray-generation reader on Metal, Vulkan,
and WebGPU. Include the shader profiles your project targets (`metal`, `spirv`,
and `wgsl`, respectively). For WebGPU, set traversal on every scene pass in the
configuration to **Compute BVH**. The WebGPU package binds the same structured
allocation as read/write storage in the writer and read-only storage in the
reader. Metal also supports a hardware ray reader.

Direct3D 12 runs the same ordered writer and reader. List the `dxil` profile,
which builds on a Windows host with the pinned DXC, and set traversal on every
scene pass in the configuration to **Compute BVH**, as for WebGPU. These passes
cannot write shader textures or read the visibility buffer on Direct3D 12.
A record of at most 2,048 bytes binds as a structured buffer there too. DXIL
limits a structured element to 2,048 bytes, so a larger record, such as the
9,232-byte `EdgesData` below, is held in byte-address storage: the writer binds
the graph allocation as `RWByteAddressBuffer` and the reader binds the same
allocation as `ByteAddressBuffer`. Your LUSL callbacks keep their record types,
fields and arrays; the build turns each access into a byte offset taken from
the reflected layout (see
[byte-address records](../modules/tooling/shader-language.md#byte-address-records)).
Write callbacks that access an oversized record on Direct3D 12 in LUSL. For
those stages the build asks you to port Slang callbacks to LUSL or choose
**Packed words**. Metal, Vulkan and WebGPU keep the structured record and
accept Slang callbacks. `Interlocked` operations on the record are a LUSL build error.

WebGL 2 has no compute or writable shader storage, so it needs an authored
raster configuration.

In the LUSL reader, include `graph_resources.luslh` and
`scene_shader.luslh`. For an `EdgesData` table with capacity one, read the
record at index zero and pass its fixed-size weights array to the scene sampler.

```c
EdgesData edges = resources.Edges[0];
Edge first = edges.Edges[0];
uint32 sampledIndex = SampleSceneWeightedIndex(queries <=> queries, weights = edges.Weights);
```

Keep unused weights zero and check the populated edge count before indexing.

With **Packed words** access, a named LUSL buffer view for a shared record with
a fixed array of structs exposes `Load<Field>(recordIndex, elementIndex)`. Writable views expose
`Store<Field>(recordIndex, elementIndex, value)`. For an `EdgesData` buffer
with capacity one and a member `Edge Edges[256]`, use
`Edge edge = resources.Edges.LoadEdges(0, edgeIndex);` and
`resources.Edges.StoreEdges(0, edgeIndex, edge);`. The first index selects a
buffer record, and the second selects an element of its array. Shader API lists
the methods and the declared array capacity. Check both indices against their
capacities before accessing the buffer and use the populated count when reading
a partially filled array. Each call accesses the selected element's fields
using the reflected offsets and stride, so writing it preserves the table
header and neighboring entries.

Structured views also expose `GetByteSize()` and `LoadWord(byteOffset)` in Slang
and LUSL. Writable views add `StoreWord(byteOffset, word)`. Use these methods in
your own shader helpers to encode records or update individual 32-bit fields
without loading and storing the whole struct. For example, a Slang helper for a
Buffer sized from `EdgesData` can write a single float at an authored offset:

```slang
void StoreEdgeWeight(in GraphWritableEdgesDataView edges, uint byteOffset, float weight)
{
    uint byteSize = edges.GetByteSize();
    uint wordBytes = sizeof(uint);
    if (byteOffset % wordBytes == 0 && byteOffset < byteSize)
    {
        edges.StoreWord(byteOffset, asuint(weight));
    }
}
```

Offsets are relative to the start of the allocation, must be multiples of four,
and must fit a full 32-bit word within `GetByteSize()`. This size is the reflected
record stride times the declared record count. The calls leave alignment and
bounds checks to the shader. If a shader also uses typed access, its custom
offsets and encoding must agree with the reflected storage layout for those
fields. Read-only views can use `LoadWord` with the same layout. The generated
Slang editor context labels its layout-dependent placeholders. The package build
emits the actual reflected accessors.

Fixed-byte Buffer ports expose four unsigned integers per element. A reused
function needs matching fields, types and access. The same callback variant
also shares one slot and capacity mapping. Named Buffer ports work in scene
compute kernels and in the ray-generation callback of either invocation type.
**Hardware RT pipeline** requires a Metal package profile and a supported Metal
device. When the package targets Vulkan, use **Compute pipeline** with **Native
ray query** for hardware-accelerated intersections on supported devices. If
a native ray pass reads a record defined in a separate compute shader, move
the record declaration to a shared `.slang` or `.luslh` file and select that
file under **From shader struct** in the Buffer's sizing settings.

## Author scene compute passes

A **ComputePipeline** with a **Scene** input is a *scene compute pass*. It accepts
either one authored compute function returning linear radiance per pixel, or the
[shared ray callback set](#reuse-ray-callbacks-in-compute-pipelines). A single-kernel
pass has no hit or miss callbacks. Its queries use native traversal by default;
`invocation.traversal` selects the strategy explicitly. It joins the [ordered ray sequence](#order-ray-passes-and-share-persistent-buffers)
as a member like a Ray Tracing Pipeline node, so it uses the same traversal profile,
the same renderer selection and the same post-processing. A package that contains
one is a ray package: `SelectRenderGraphRenderer`, `StageSelected` and the
viewport's automatic and **Force raster** choices fall back to the authored raster
graph when the selected configuration requires unavailable native queries.
An explicitly selected `TriangleLoop` or `ComputeBvh` configuration runs through ordinary
compute; renderer selection does not substitute another traversal strategy. Existing kernel
passes keep their native default unless `invocation.traversal` selects a compute strategy.
The [simple triangle-loop template](render-graph-templates.md#use-the-simple-triangle-loop-template) implements
its own intersection tests and can select this compute-only runtime too. A ComputePipeline
without a Scene input is still a draft and returns the `Capability` diagnostic.

The node accepts the same ports as a Ray Tracing Pipeline node:

- exactly one Scene input and one View input;
- exactly one writable RGBA8Unorm ColorTexture with **Clear**/**Store**;
- up to two **Buffer** ports, with **Load**/**Store** for writable ports. See
  [named access](#access-an-ordered-buffer-by-port-name) for the shader interface;
- up to three [sampled color inputs](#read-a-color-texture-from-an-earlier-pass) or the read-only visibility color and depth pair.

`StructuredBuffer` inputs are rejected: connect a `Buffer` node instead. Set
`invocation.dimensions` to `"ColorTarget"`, or to the exact `[width, height, 1]` of
a fixed color target. Use `"state": {}` for automatic grouping, or
`"state": {"group_size": [8, 8, 1]}` to opt into square groups. The admitted
explicit shapes are `[64, 1, 1]` and `[8, 8, 1]`. All explicit overrides across
all configurations in one shader bundle must agree; automatic passes inherit
that choice. With no override the bundle uses 64×1×1. Conflicts and unsupported
shapes fail the build without rewriting sources. The renderer rounds the
dispatch up to whole workgroups. The generated compute entry point filters out
invocations outside the launch region before calling your shader. In the callback,
use `launch.PositionPixel` for the pixel coordinate and `launch.ExtentPixel` for
the full image dimensions. Use `launch.PositionPixel.y * launch.ExtentPixel.x +
launch.PositionPixel.x` for a flat per-pixel buffer sized to that extent.
Derive any logical tile coordinate from the pixel and the algorithm's tile size
so it stays stable across workgroup overrides. See the [measured scope and
reproduction workflow](../architecture/renderer-systems.md#authored-graph-workgroup-experiment)
and the [dispatch ID guide for standalone kernels](fullscreen-rendering.md#choose-a-compute-dispatch-id).

The pixel callback runs only for pixels that need a sample. At image or capture-tile
edges, some invocations return before the callback. Even inside a full workgroup,
individual pixels can have finished accumulating samples. A whole-workgroup
barrier in the callback or any helper it calls would require those invocations
to reach it too. For a reduction across a workgroup, use a standalone compute
entry point where every invocation reaches each barrier and out-of-range lanes
contribute the reduction's identity value (for example, zero for a sum).
Subgroup (wave) operations have the same problem: they combine only active
invocations, so in a callback the result would depend on edge filtering,
finished pixels and the workgroup shape. Ludus does not admit subgroup
operations yet; see [subgroup operations](../architecture/rhi-gdi.md#subgroup-operations).
Thanks to Mark Harris and Kyrylo Perelygin for the helper-call example in the
“Modularity” section of [*Cooperative Groups: Flexible CUDA Thread Programming*](https://developer.nvidia.com/blog/cooperative-groups/).

Runtime package version 21 stores reflected X/Y/Z dimensions after the six fixed
fields of every ray compute stage. All target artifacts for a role must agree.
Earlier packages retain their implicit 64×1×1 grouping. Cooked headers and runtime
packages dispatch the same reflected dimensions; device limits still apply.

Runtime package version 28 links ray kernels against a 240-byte ray uniform. Its
last 16 bytes name the dispatched tile region. A frame capture can then submit
each sample as bands of rows or column tiles, below the GPU timeout; see
[tiled submission](../architecture/render-graph-frame-capture.md#phase-4b-implementation-notes).
Authored callbacks see the same `RayLaunch` pixel and extent either way. Rebuild an
older graph to capture it in bands; it still runs interactively unchanged.

```json
{
  "id": "info", "kind": "ComputePipeline",
  "inputs": [{"id": "scene", "type": "Scene", "required": true},
             {"id": "view", "type": "View", "required": true},
             {"id": "color", "type": "ColorTexture", "required": true}],
  "outputs": [{"id": "color", "type": "ColorTexture", "target": "color",
               "format": "RGBA8Unorm", "load": "Clear", "store": "Store"}],
  "shaders": [{"id": "compute", "stage": "compute", "program": "SceneInfo"}],
  "state": {}, "invocation": {"dimensions": "ColorTarget"}
}
```

Register the kernel in the build manifest with `"stage": "compute"`,
`"input": "RayLaunch"`, `"output": "Radiance"` and an empty `bindings` array. The
generated wrapper supplies the scene resources and slots. The `RendererTriangles.RayTracing`
technique must declare `scene_interface`, which sets the query budgets and payload for
every member of the sequence. Its default `ray_generation`, `miss` and
`closest_hit` programs are optional as a group. Omit all three when every ray pass
is owned by a node, as in a graph that has only scene compute passes.

```json
{"id": "SceneInfo", "stage": "compute", "source": "main_shaders/scene_info.slang",
 "function": "ShadeSceneInfo", "input": "RayLaunch", "output": "Radiance", "bindings": []}
```

The function has the ray-generation signature and the whole
[scene shader API](render-graph-scene-shaders.md#read-surfaces-sample-sources-and-trace-visibility):

```slang
float3 ShadeSceneInfo(SceneContext scene, RayLaunch launch, inout RayQueryContext queries)
{
    SurfaceHit hit;
    SceneQuery status = TraceClosest(scene, queries, launch.CameraRay, hit);
    return float3(status == SceneQuery::Surface ? 1 : 0, 0, float(GetSceneInfo(scene).TriangleCount));
}
```

The return value is handled like a ray-generation result. Accumulate, Denoise
and ToneMap accept the pass as their producer under the same rules as a ray pass. Nonfinite or
negative radiance, an exhausted query budget and a latched failure show the
magenta error color. A pass whose color is only an intermediate returns
`float3(0)`, and a later pass that Clears/Stores the color replaces it.
`TraceAndShade` stays declared so shared helper headers compile. A compute pass
has no hit or miss callback, so a call to it latches `queries.HasFailed` and the
pixel shows the error color. Use `TraceClosest`, `TestVisibility` and the
material and light helpers directly.

Scene compute and ray passes can be mixed in one sequence. The limits do not
change: at most four consecutive passes per configuration, and the existing
hazard tracking for color and Buffer versions. Every sequence that contains a scene compute pass compiles
to the persistent ray wrapper, even a single pass, because only that wrapper
provides persistent storage and `GetGraphPassIndex()`. The cooked plan and runtime
package formats do not change: a scene compute pass is an ordinary numeric
`RayTracing` pass record, so runtimes that read the current package version run it
unchanged. The readable plan summary names the source with a
`source: ComputePipeline` line.

**Random streams in multi-pass sequences.** Every pass of a sequence is seeded
identically, and each pass's automatic stream starts at dimension zero. Two passes
that both draw automatic samples (`SampleUniformFloat01(queries)`, `SelectLight(scene,
queries)`) therefore see the same values at each pixel. Decorrelate them with one
of two patterns:

- **Explicit dimension ranges.** Give each pass a disjoint, documented range and
  draw with `SampleUniformFloat01(launch, dimension)` and
  `SelectLight(scene, launch, dimension)`. For example, a primary pass draws its
  subpixel jitter from `[0, 2)`, and a shading pass draws its light selection and
  light sample from `[2, 6)`. These calls do not advance or reset
  `RayQueryContext`. Use this pattern when each pass needs a fixed number of draws.
- **Pass-scoped addresses.** Address draws with `(pixel, GetGraphPassIndex())`, as
  `SampleReuseRandom` in the ReSTIR DI template's
  [reservoir.luslh](../../modules/graphics/renderer/render_graphs/restir_di/main_shaders/reservoir.luslh)
  does. Use this when a pass's draw count is unbounded or depends on data.

**Author a scene compute pass in the editor.** Each step works from Properties
or from the canvas with Properties hidden. The canvas actions are on the node's
right-click menu, and **Edit Node...** opens the same controls in a dialog. Both
surfaces make the same undoable document edit, and **Save** publishes it.

1. Create a **ComputePipeline** from the node type picker, **Create Node** or
   **Quick Add**. A new compute node is a generic draft with `group_size` and
   `dimensions` of `[1, 1, 1]`.
2. Choose **Add Scene and View Inputs** (a Properties button and a canvas
   action). In one undoable edit it adds the `scene` and `view` inputs, sets
   `"state": {}` and sets Launch size to **Match color target**. Adding a Scene
   row in **Read Inputs** has the same effect. Removing the last Scene input
   makes the node a generic draft again with `[1, 1, 1]` group size and
   dimensions.
3. Connect the Scene node's `scene` output to `scene`, or use
   [Expand Scene Bundle](render-graph-scene-shaders.md#connect-or-expand-a-scene-bundle) to connect only
   some members. Connect the active camera's `view` output to `view`.
4. In **Writable Resources**, add the RGBA8Unorm color row with **Clear**/**Store**,
   and up to two **Buffer** rows with **Load**/**Store**. Connect them as for a
   Ray Tracing Pipeline node.
5. **Invocation → Launch size** offers **Match color target** or **Explicit
   size**, as for ray nodes. An explicit `[width, height, 1]` remains fixed across
   target resizes. Returned colors are stored in the overlap with the target.
6. **Pipeline State → Overrides → Group size** offers **64 × 1 × 1**
   and **8 × 8 × 1**. The same form is available from the canvas with Properties
   hidden. All explicit overrides in the bundle must agree; automatic passes
   inherit that choice. An unsupported saved size opens unchanged with a warning.
   **Use automatic settings** clears the override; with no overrides the bundle
   uses 64×1×1.
7. Add a row in **Shaders**. The editor creates the program with `"stage":
   "compute"`, `"input": "RayLaunch"`, `"output": "Radiance"` and empty
   `bindings`. It also writes a C03 stub that traces the camera ray with
   `TraceClosest` and returns the material base color. If the package has no
   `RendererTriangles.RayTracing` technique, the same edit adds one with the
   automatic `Triangles` recipe and the default `scene_interface`. Properties
   then shows the shared **Scene query budgets**. If the package's ray technique
   still uses legacy callbacks, use **Enable Scene Materials** on a ray node first.
   Otherwise the new kernel uses the generic compute stub.
8. The **Shader API** panel beside the source lists the kernel signature, the
   scene types and the query functions. It notes that `TraceAndShade` fails in a
   compute pass.

A compute node that gains its Scene input replaces an unchanged generated kernel
with the C03 stub. A node that loses its Scene input restores the generic stub.
Edited kernel sources keep their bytes and manifest signature. Generic compute
drafts that never get a Scene input keep their `state`, `invocation` and sources
byte for byte.

Two fixtures show complete examples. The
[scene compute fixture](../../tests/sdk_consumer/rg2/scene_compute/main.lurender.json)
is a single pass with Accumulate and ToneMap, plus a raster configuration for
renderer selection; see its [kernel](../../tests/sdk_consumer/rg2/scene_compute/main_shaders/scene_info.slang).
The [mixed sequence fixture](../../tests/sdk_consumer/rg2/compute_mixed/main.lurender.json)
has a scene compute primary pass that records per-pixel hits in a Buffer, followed
by a ray pass that resolves them. `ludus_render_graph_ray_tests` renders both on
native ray hardware.

## Read a color texture from an earlier pass

In a scene **ComputePipeline**, add up to three **ColorTexture** ports under
**Read Inputs**. Connect each port to an earlier scene compute or ray pass's
color output. For example, connect `utd.diffraction` to the `diffraction`
input on `shade`. Each source must be an offscreen, single-sample RGBA8Unorm
texture written earlier in the same ordered sequence. Keep a separate
allocation for each texture this pass writes.

Use **Shader API → Add Resource Access** or add a final
`<FunctionName>Resources resources` parameter to the shader. **Compile Shaders**
generates a read-only texture member from each connected port, with its first
letter capitalized. For example, Slang exposes `diffraction` as
`Texture2D<float4> Diffraction` in `resources`. The graph owns the binding.
For matching source and dispatch extents, read the launch pixel:

```slang
float3 diffraction = resources.Diffraction.Load(int3(launch.PositionPixel, 0)).rgb;
```

In LuSL, include `graph_resources.luslh` and declare the final parameter as
`in <FunctionName>Resources resources`. Read with
`resources.Diffraction.Load(launch.PositionPixel)`. Existing Slang shaders
can continue to read the first sampled input through `GraphColorInput`.

The load returns the stored normalized color, including any color processing
applied before the wire. Query `GetDimensions` and bound coordinates against
the source extent if the targets differ. The renderer orders the producer's
color write before the consumer's read on Metal and Vulkan.

A RayTracingPipeline producer can use **Compute** invocation or native Metal ray
stages. Scene visibility/depth inputs and tiled frame capture require a separate
configuration or whole-frame capture, respectively.

## Write a texture by port name from a ray shader

On a **RayTracingPipeline** or scene **ComputePipeline**, add a writable
**ColorTexture** for each texture. In **Writable Resources**, set each row's
**Texture access** to **Shader read/write**. Connect a separate offscreen,
single-sample **RGBA8Unorm Target** to each paired input. Connect downstream
passes to the corresponding outputs. Targets can have different fixed or
view-relative extents. In **Writable Resources**, select **Load**/**Store**
to retain the texture contents or **Clear**/**Store** to reset the entire
texture to transparent black immediately before each dispatch. The GPU clear
uses the target extent, including after a resize. In graph source, set
`"access": "ShaderReadWrite"` and select `"load": "Load"` or `"load": "Clear"`
on the output record. Both choices use `"store": "Store"`.

For a pass with only shader-writable textures, choose **Launch size → Explicit
size**. A grid of `[64, 1, 1]` gives 64 invocations. Each invocation can trace
as many rays as the scene query budget allows. If the pass also has a **Store
returned RGB** output, it can match that target's extent or use an explicit
grid. **Work items** is also available for scene compute. The settings are
available in Properties and in **Edit Node** on the canvas.

Add the final `<FunctionName>Resources resources` parameter to your Slang
callback. **Shader API → Add Resource Access** can add it for you. Each texture
appears under its paired input port name, with the first letter capitalized.
For example, after tracing, checking visibility, and projecting the visible hit:

```slang
uint width;
uint height;
resources.Diffraction.GetDimensions(width, height);
if (all(positionPixel < uint2(width, height)) == true)
{
    resources.Diffraction[positionPixel] = float4(radiance, 1);
}
```

With LuSL, include `graph_resources.luslh` and add an
`in <FunctionName>Resources resources` parameter. Query the view for bounds,
then load or store at an integer pixel:

```c
uint32x2 extentPixel = resources.Diffraction.GetDimensions();
if (all(positionPixel < extentPixel) == true)
{
    resources.Diffraction.Store(positionPixel, float32x4(radiance, 1));
}
```

Each pass can bind up to three named shader-writable textures. Dispatch indices
describe the dispatch grid. Query each texture's own bounds before addressing
it, and coordinate writes if multiple invocations can reach the same texel.
New allocations start at zero. Texels retain their contents while the allocation
lives. A later scene compute pass can sample a written texture through its
named read-only input in `resources`. Connect the previous writer's output if the next pass also
needs to read and write it.

This mode uses the native Vulkan or Metal tier-2 read/write texture profile and
requires a whole-frame dispatch. Use separate configurations for visibility/depth
reconstruction, ray-path capture, or the legacy `GraphStorageTexture` binding.
Accumulate, denoise, or tone-map the automatic image output, or sample a shader
texture into a later image pass before applying image processing.

## Trace rays in a buffer-only scene dispatch

A scene `ComputePipeline` can launch a fixed number of work items independently
of the viewport. In the pipeline editor, select **Invocation → Launch size →
Work items**. Use one Scene input and connect buffers or shader-writable
textures as your kernel requires. Remove View, sampled textures and the
automatic color output. Assign a Slang or LuSL compute program with the usual
`RayLaunch` / `Radiance` signature.

```json
{
  "id": "trace", "kind": "ComputePipeline",
  "inputs": [{"id": "scene", "type": "Scene", "required": true},
             {"id": "hits", "type": "Buffer", "required": true}],
  "outputs": [{"id": "hits", "target": "hits", "type": "Buffer",
               "format": "Bytes", "load": "Load", "store": "Store"}],
  "shaders": [{"id": "compute", "stage": "compute", "program": "TraceWorkItems"}],
  "state": {}, "invocation": {"work_items": 7000, "traversal": "ComputeBvh"}
}
```

`launch.WorkItemIndex` runs from zero to `launch.WorkItemCount - 1` on each
execution. Construct a `Ray` in world space with a unit direction and finite
distance bounds, then call `TraceClosest` or the other scene query helpers. Use
the index to read a ray record or write one result per invocation. The engine
skips hardware padding. Size the Buffer for your record layout and bound
all reads and writes against its actual capacity. Return `float3(0)` on success.
Query failures feed the graph's failure summary. The launch supplies a seed
and item-indexed random stream. Camera and pixel fields and `SampleIndex` are
zero for this launch. Use your own buffer records and explicit random addresses
to carry state across batches.

Connect the dispatch's Buffer output to a later scene pass to order writes
before reads. Keep an Export or Present route in the enclosing graph. The
dispatch runs with the ordinary ray sequence and supports the same compute
traversal strategies and query budgets. The count must be positive and at most
16,777,216, subject to the device's dispatch limits. Larger workloads can be split
into batches. This launch has no color accumulation, pixel ray-path capture,
or frame-capture row bands. A ray sequence that uses the visibility/depth input
pair needs a separate configuration. Rebuild the package with an SDK that
supports runtime generation 39.

The [work-items fixture](../../tests/sdk_consumer/rg2/scene_compute/main.lurender.json)
traces 7,001 rays before a 96 by 64 resolve and verifies that the resolve sees
every hit and miss and that the padded invocations leave the following record
untouched.
