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
with the [line query](render-graph-authoring.md#find-the-visible-parts-of-a-segment)). Its ray interval is closed: a hit exactly at the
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
on the [declared Scene classes](render-graph-authoring.md#declare-scene-domains-per-role). For example,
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

Without an [Accumulate node](render-graph-authoring.md#accumulate-ray-samples-explicitly), this profile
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

## Resolve World optical geometry

Use `<ludus/graphics/renderer/world_optics.hpp>` and
`<ludus/graphics/renderer/render_graph.hpp>` from `Ludus::GraphicsRenderer`.
Resolve each role from the **same** immutable World and scene extraction.
`WorldQueryMember::SourceId` is the renderer key for that entity. Keep the
original key for diagnostics. Assign a nonzero `SourceGeneration` to the
description and renew it when the scene changes. Capture it with the match.
A hinge edit changes the child's field revision even when membership stays fixed.

```cpp
// member and generation were captured together when publishing the World query.
renderer::WorldKnifeEdge edge;
if (renderer::TryGetWorldKnifeEdge(scene, {member.SourceId, generation}, edge) == false)
{
    return false;
}
```

A unique half-plane supplies the same `ShapeToWorld` used for visibility and
the GPU detector. Pack `OriginWorld` (metres), `DirectionWorld` (unit local +Y)
and `CoveredDirectionWorld` (unit occupied X) into the project row. The line
extends both ways. Keep `Owner` and `Index` on the host. `NormalWorld` follows
local +Z even after covered-side reversal. The query admits rigid frames with
either handedness, including the X reflection used for reversal. It rejects
scale, shear, singular or nonfinite transforms and ambiguous or stale matches.
General analytic visibility still accepts invertible affine transforms.

`TryTestWorldEdgeLeg` takes the checked edge, a signed distance along it in
metres and the other endpoint. A noncoplanar segment can touch its own plane
only at the constructed start. All other analytic surfaces participate over the
closed segment, including at that start. Check the return value before reading
the blocked flag. Test mesh visibility separately.

Resolve the point light with `TryGetWorldPointSource` and the passive plane
with `TryGetWorldSensorPlane` using each entity's own identity. The plane's
centre and orthonormal axes define the frame. Width and height bound sampling,
independent of the camera. The detector never enters the blocker list.
Call `ValidateDetectorMeasurement(scene.Inputs, graphWavelengthWorld)` when
a graph sets its own wavelength. Zero on the light or graph inherits the
detector control. Nonzero values must agree in metres before CPU measurement
or GPU preparation. See the [detector workflow](render-graph-diffraction-templates.md#measure-a-field-on-a-virtual-detector).

## Pack World Data from typed host values

Use this SDK path when a project already has typed rows and needs the bytes
that a named shader `Load` reads. The [knife-edge example](../architecture/rendering-workflows.md#declare-and-pack-just-three-fields)
defines `KnifeEdgeData` once in a shared LUSL header. Select that struct on
an ordered Buffer and opt into the generated layout in the graph file.

```json
{
  "id": "edges",
  "kind": "Buffer",
  "shader_struct": {
    "source": "main_shaders/knife_edge.luslh",
    "type": "KnifeEdgeData",
    "access": "PackedWords",
    "count": 16,
    "world_data": true
  }
}
```

Connect the Buffer to a [named reader](#access-an-ordered-buffer-by-port-name).
Build with `ludus_compile_render_graph`, link `Ludus::RenderScriptStaging`
and include `<ludus/runtime/render_script_staging/world_record.hpp>` and
the generated graph header. Select the `WORLD_RECORDS` entry by `Resource`
(for example `Main/edges`) and `Key.Target` in the generated graph namespace.
Only targets with a cooked scene kernel get entries. A manifest profile
alone does not guarantee that kernel. Use the following code inside a
function that receives the selected `layout` and a writable byte view
`output` and returns `WorldRecordResult`.

```cpp
using namespace ludus::runtime::render_script_staging;
constexpr ludus::foundation::usize LANES = 3;
const WorldRecordInput inputs[] = {
    {"Edge.Position", HostType::Float64, LANES, "m", "World"},
    {"Edge.DirectionWorld", HostType::Float32, LANES, {}, "World"},
};
const HostValue covered[] = {{HostType::Float32, 1}, {HostType::Float32, 0}, {HostType::Float32, 0}};
const WorldRecordMapping mappings[] = {
    {.Destination = "OriginWorld", .Source = "Edge.Position", .Unit = "m", .Space = "World",
     .Convert = Conversion::RoundToNearest},
    {.Destination = "DirectionWorld", .Space = "World"},
    {.Destination = "CoveredDirectionWorld", .Constant = covered, .Space = "World"},
};
WorldRecordPlan plan;
const WorldRecordResult compiled = plan.Compile(layout, inputs, mappings);
if (compiled.Code != Status::Ready)
{
    return compiled;
}
const HostValue row[] = {
    {HostType::Float64, 0}, {HostType::Float64, 0}, {HostType::Float64, 0},
    {HostType::Float32, 0}, {HostType::Float32, 1}, {HostType::Float32, 0},
};
return plan.Pack(layout.Key, 1, row, output);
```

Compile once and reuse the plan. Supply each row in input order, including
unused columns. Automatic projection matches the final name after a dot.
A missing or ambiguous name needs a full source ID or a typed constant.
Each destination accepts one mapping. The mapping declares the destination
unit and coordinate space because shader types alone carry neither.
Both IDs must match exactly. Transform or rescale the source before mapping.
Omitted annotations mean dimensionless and non-spatial. Constants use the
destination unit and space.

The first profile accepts up to `MAX_RECORD_FIELDS` source columns and
as many destinations, each a scalar or a vector of two to four lanes.
Use `float32`, `int32` or `uint32`. Float64 inputs require exact binary32
representation unless the mapping opts into rounding. Integer conversions
across types, nested records, arrays and native structured storage are
outside this profile. The three vectors above start at bytes 0, 16 and 32
and occupy a 48-byte stride. Use the generated offsets and stride in code.
Packing writes little-endian lanes, clears padding in active rows and leaves
unused capacity alone.

On a failed compile keep the old plan. On a failed pack keep the old bytes.
Inspect `Code`, `Repair`, `Field` and `Row` before retrying. Pass the active
target key on every pack. Rebuild the host when the interface identity
changes, even for a reorder that preserves stride. This operation ends at
host bytes. To keep them current, [refresh World Data after World transforms](#refresh-world-data-after-world-transforms).
To draw them, [publish them to the GPU](#publish-world-data-across-frames-in-flight)
or [bind them to a named graph input](#publish-world-data-to-a-named-graph-input).

The installed SDK regression in `tests/sdk_consumer/world_records` checks
the exact bytes of two edges and a mixed record. After building that
standalone CMake project, run `verify_loads.py <build-directory> <slangc> --target metal`
with Swift on macOS or `--target wgsl` with Python's `wgpu` package.
The probe dispatches the generated named views over those bytes and checks
all 13 returned lanes. It tests the load functions independently of the
graph's scene and presentation capabilities.

## Refresh World Data after World transforms

Use `WorldDataSession` when a host selects entities with a World query and
needs their packed records to follow the World. It extracts only what a
committed change reaches and publishes host bytes. Link `Ludus::WorldData`
and include `<ludus/runtime/world_data/session.hpp>` and
`<ludus/runtime/world_data/authored_world_source.hpp>`.

1. Derive a source from `AuthoredWorldSource` and implement `ReadPose` with the
   pose that visibility uses this frame, parents and interpolation included.
   Call `Bind` with the validated World and its schema, and again after every
   committed edit. A host without an authored document implements
   `WorldDataSource` instead.
2. Declare a query, a generated `WORLD_RECORDS` layout, one column per source
   field and the same mappings as `WorldRecordPlan`. A column reads a component
   property, the World position or a World axis. Set `Entity` to read one shared
   entity, such as a light, into every row.
3. Call `Activate` once for each World that the host enters. Entering the same
   World again also needs a new activation. Give the preview, Play and each World
   their own session.
4. In the [presentation phase](../architecture/frame-update.md#presentation-and-rendering),
   commit what changed, call `Present`, then `Prepare` for each view.

```cpp
using namespace ludus::runtime::world_data;
using ludus::runtime::variables::Progress;

bool PresentKnives(WorldDataSession& inoutSession, ludus::foundation::uint64 frame, bool hasKnifeMoved)
{
    const WorldChange moved{.Entity = "knife"};
    if (hasKnifeMoved == true && inoutSession.Commit({&moved, 1}) != Progress::Ready)
    {
        return false;
    }
    constexpr ludus::foundation::uint64 MAIN_VIEW = 1;
    return inoutSession.Present(frame) == Progress::Ready &&
           inoutSession.Prepare({.View = MAIN_VIEW, .Render = frame, .Revision = inoutSession.GetRevision()}) ==
               Progress::Ready;
}
```

`GetRecords` then returns the bytes, the entity behind each row, the changed
row ranges, the removed keys and whether rows moved to other entities. Patch
the ranges only onto the version directly before it. Copy in full from any
other base. The views last until the next `Present`, `Complete`, `CompleteProducer`, `Replace` or
`Activate`. Use `WorldDataCapture` to keep a version longer.

Choose the change kind by what happened. The session derives the affected
rows, including descendants and shared entities.

| Host event | Commit | Work at the next `Present` |
| --- | --- | --- |
| A tick, interpolation or edit moved an entity | `Placement` for that entity only | Its rows and those of its descendants |
| A property changed | `Component` with the component ID | Its row. Selects again if the query filters on that component's `enabled` or `kind` |
| Added, deleted, duplicated, reparented or restored by undo | `Structure` for each entity | Selects again and reads new or changed rows |
| Added or removed a tag or component | `Structure` with that component's ID | Selects again if the declaration uses it |
| Reloaded, or the changes are unknown | `Invalidate()` | Everything |
| Paused, another view, camera orbit or resize | Nothing | Nothing |

A move changes no membership, so it never repeats the query. A change to an
entity that no declaration reads costs one lookup. If the packed values, layout,
count and owners all stay the same, the version number stays too.

On failure `Present` returns Blocked, `GetError` names the entity and repair,
and the last complete version stays published. The failed work is kept.
A later relevant commit retries it, or call `Retry` after freeing memory.
A selection above capacity is rejected without truncation.

To pack on a worker, set `DeferredRows` and pass a `WorldDataJobRunner`.
Rows are still read on the owner thread. `Present` returns Pending until the
owner calls `Complete`. Report every accepted job before destroying the session.
Meanwhile `Prepare` still admits a render of a World revision that the published
version covers.

`GetCounters` separates fine changes from broad invalidations and reports
selections, row visits and bytes. For one moved record among 10,000 with a
48-byte stride, the regression requires one visit, 48 packed and changed bytes,
no selection and no allocation once earlier edits have sized the arrays. Moving
a parent of half the records visits 5,000 rows. A selection allocates, because
the World query does.

To get several rows from one entity, [expand entities into elements](#expand-entities-into-elements).

`modules/runtime/world_data/tests` drives the session from a fixed-tick host
loop and compares each settled version with a full extraction. The installed
fixture is `tests/sdk_consumer/world_data.cpp`. The Editor packs its previews with
the same session. See [Map World fields in the Editor](#map-world-fields-in-the-editor).

## Compute World Data in project C++

Keep the query, reflected record, graph port and LUSL loads when a value needs
arithmetic. Use the ordinary column mapping for direct reads. For example,
a direct mapping might read a knife's stored distance. A project callback can
instead compute that distance from the presented positions of the knife and
the light. Moving either then changes the value.

In a native SDK project, save this declaration as `distance.json`. The input
capacity must cover the query bound. The output capacity must fit the graph
layout. For a `Record` producer the two capacities are equal.

```json
{
  "version": 1, "name": "Distance", "mode": "Record",
  "input_capacity": 16, "output_capacity": 16,
  "reads": [
    {"name":"OriginWorld","kind":"PositionWorld","type":"Float32","lanes":3,"unit":"m","space":"World"},
    {"name":"SourceWorld","kind":"PositionWorld","entity":"light","type":"Float32","lanes":3,"unit":"m","space":"World"}
  ],
  "outputs": [{"name":"Distance","type":"Float32","unit":"m"}]
}
```

Add the following to the project after `find_package(Ludus CONFIG REQUIRED)`.
Replace `player` with your executable target. Use a distinct C++ name for
each producer. CMake generates the header during configuration and watches
the declaration and the project source.

```cmake
ludus_add_world_data_producer(distances SCHEMA distance.json SOURCE distance.cpp PREVIEW)
target_link_libraries(player PRIVATE distances)
```

In `distance.cpp`, implement the generated signature. The input and writer
last for this call only. A failed status discards the entire candidate.

```cpp
#include <ludus/foundation/math/vector.hpp>
#include <ludus_world/Distance.hpp>

namespace ludus_world::Distance
{
callbacks::Status Evaluate(const Input& input, Writer& inoutWriter) noexcept
{
    const ludus::foundation::math::Vector3 deltaWorld{
        input.OriginWorld[0] - input.SourceWorld[0],
        input.OriginWorld[1] - input.SourceWorld[1],
        input.OriginWorld[2] - input.SourceWorld[2]};
    if (inoutWriter.Emit({ludus::foundation::math::Length(deltaWorld)}) == false)
    {
        return callbacks::Fail(callbacks::Outcome::Failed, "Emit one distance per knife.");
    }
    return callbacks::Succeed();
}
}
```

Include the generated header in the player. Keep the executor alive for
the session. Starting with the declaration from the previous section, keep
the destination mapping for `Distance` with `Unit = "m"` and its source empty
for automatic name matching. Change the source before `Activate` or `Replace`.

```cpp
ludus::runtime::render_callbacks::StaticExecutor executor(ludus_world::Distance::GetRegistry());
declaration.Columns = {};
declaration.ProducerOrNull = &ludus_world::Distance::PRODUCER;
declaration.ExecutorOrNull = &executor;
```

- **Reads.** Use `Property` with `component` and `property`, or a pose kind
  (`PositionWorld`, `AxisXWorld`, `AxisYWorld`, `AxisZWorld`). Omit `entity`
  for a per-match value. Each list has 1–32 named fields with 1–4 lanes of
  `Float32`, `Float64`, `Int32` or `UInt32`. Units, spaces and conversions
  on the result follow the [packing rules](#pack-world-data-from-typed-host-values).
  Invalid fields and missing reads fail the operation. Producers cannot read
  other producers or their own result, so feedback cycles are rejected at generation.
- **Record.** The adapter calls the function once per dirty match. Emit exactly
  once. A match keeps its entity key even when its row moves.
- **Collection.** Set `mode` to `Collection` and implement
  `Evaluate(BorrowedView<const Input> inputs, Writer& inoutWriter)`. Any relevant
  change supplies the complete selection in ascending entity-key order.
  Call `inoutWriter.Emit(sourceIndex, localId, value)` zero or more times.
  The first two arguments are unsigned 32-bit integers. Choose a stable ID
  for each element of that source, independent of emission order. The host
  appends `#` and eight lowercase hex digits to the source key and sorts by
  the result. Reserve nine bytes of the entity key limit for this suffix.
  `SourceId` continues to identify the source entity. An empty selection can
  publish zero elements. A duplicate key, invalid index, nonfinite value or
  overflow rejects the entire update, even if project code ignores a failed emit.
  See `modules/runtime/world_data/tests/distance.cpp` for a variable count.
- **Preview.** Link a native preview host to `distances_schema`. Launch
  `distances_worker` with the [render callback worker](render-graph-authoring.md#write-a-render-callback-in-c),
  the generated `PRODUCER.Digest` and one operation. Use that worker as the
  declaration's dedicated executor. Forward its completion to
  `CompleteProducer(run, status, outputs)` on the session thread. Use
  `CancelProducer(declarationIndex)` to stop a pending run and resnapshot at the next
  presentation. For a code edit, rebuild, check the new worker handshake,
  then call `Replace` with the new producer and executor. A late reply from
  the retired run returns Stale. During motion, a valid older reply covers
  only its frozen revisions. Check `Prepare` before drawing. After a fault,
  fix the producer and replace it or use `Retry` for a transient error.
- **Limits.** Each callback direction fits 16 KiB including the full reserved
  rows, a four-byte count, a 64-byte digest on input and eight bytes per
  collection output identity. The worker runs trusted project code in a
  separate process. The installed player runs it synchronously. Omit
  `PREVIEW` to build only the static path. This is a native C++ host API.
  There is no World Data canvas command for project code, Luau or visual
  producer, browser worker, GPU preparation callback or device-handle access.
  The existing publication and named input paths consume the resulting bytes.

The Editor worker regression compares computed and stored distances during
motion. The installed `tests/sdk_consumer/external_inputs` project compares
the record producer with direct packing before submitting the project bytes
to the unchanged directions and probe shaders.

## Expand entities into elements

Use an element plan when one selected entity should yield zero, one or many
rows, such as the edges of every slot in a rack. A provider supplies the
elements. The session places, filters and packs them. Without a plan each
entity stays one row, and existing declarations need no change.

Use a [producer collection](#compute-world-data-in-project-c) instead when
project C++ computes the rows. One declaration uses either an element plan or
a producer, not both. `Replace` can switch between them.

The engine includes a provider for the [boundaries of evaluated screens](#enumerate-the-boundaries-of-a-screen).
A host can add its own by implementing `WorldElementProvider` from
`<ludus/runtime/world_data/elements.hpp>`.

```cpp
using namespace ludus::runtime::world_data;

void SelectRightEdges(WorldElementProvider& inoutRacks, WorldDataDeclaration& inoutDeclaration)
{
    static constexpr WorldElementPredicate IS_RIGHT{.Field = "Edge.Side", .Value = 1};
    constexpr ludus::foundation::usize MAX_EDGES = 64;
    inoutDeclaration.Elements.ProviderOrNull = &inoutRacks;
    inoutDeclaration.Elements.Operation = "slot-edges";
    inoutDeclaration.Elements.InputDomain = "rack";
    inoutDeclaration.Elements.ElementType = "edge";
    inoutDeclaration.Elements.MaxElements = MAX_EDGES;
    inoutDeclaration.Elements.Filter.Predicates = {&IS_RIGHT, 1};
}
```

Map an element field with an `Element` column whose `Property` names the field.
Every other column reads the source entity or a shared entity as before.

| Step | Contract |
| --- | --- |
| Select | The query matches entities. Its capacity and cardinality count entities, not rows. |
| Extract | `Inspect` returns a revision and an upper bound. `Extract` runs only for a new revision, in the entity's own space. |
| Transform | With `Space` World, the session applies the resolved pose once. Points follow the full pose. Directions follow the rotation. Values pass through. |
| Filter | Every predicate must pass, and a saved subset keeps only its elements. Predicates read placed values. |
| Pack | The columns and mappings of `WorldRecordPlan` apply to each kept element. |
| Publish | Bytes, row owners and counts change together. An empty result is a valid version. |

**Write a provider.** List each operation with its input domain, element type,
fields, the components that affect it and a bound per source. Follow these rules:

- Derive each element key from what generates it, such as a slot ID and side.
  An array position is not an identity.
- Change the revision whenever the elements, their order, dependencies or omissions
  change. Leave out the entity's own pose.
- Call `TryAddDependency` for every other entity that you read, such as a cutter,
  and for each parent that can move it relative to the source.
- Return Ready without elements for an empty source, Unsupported for geometry
  without this operation and Unresolved for a missing entity.
- Call `AddOmission` for each part that has no element. Set `CanProveCoverage`
  only if every such part is reported.

**Read the result.** `GetActiveCount` returns the rows. `Members` holds the
matched entities, and `Elements` the entity and element key behind each row.
`FindElement` locates a row by that pair, and `FindRows` the rows of one entity.
Compare `Members`, `ExtractedCount`, `GetActiveCount` and `Capacity` to see where
elements were dropped. Store the entity and element key to save a selection, then
pass the pairs as `Filter.Subset`.

| Failure | Cause | Repair |
| --- | --- | --- |
| `Unsupported` | The provider lacks the operation, cannot prove coverage, or an entity has other geometry | Choose another operation, accept partial coverage or exclude the entity |
| `Unresolved` | A saved element or a dependency is gone, or exactly one row was required | Rebind the element or pick one |
| `Incomplete` | Coverage is Complete and a source reported an omission | Repair the entity or accept partial coverage |
| `Limit` | The inspected bounds exceed `MaxElements`, or the kept elements exceed the record capacity | Narrow the selection or raise the bound |
| `InvalidValue` | A pose that mirrors, shears or scales unevenly moves directions, or the provider wrote invalid lanes | Repair the transform or the provider |

`GetError` names the entity, and the element if there is one. The last complete
version stays published. `MaxElements` is checked against the inspected bounds
before any source is extracted. A filter that would discard the excess does
not relax it.

Commit changes as in the table above. Name a changed component by the ID that the
operation declares. Moving an entity places its elements again without extraction.
Replacing only the filter reuses the extracted and placed elements. Any affected
declaration visits all of its matched entities to compact the rows. It reads
and packs only the affected ones.

These cases are not supported:

- Custom filters or transforms in code, sorting by value, merging elements and
  reductions. A provider can only add its own fields.
- Directions under mirroring, shear or uneven scale. Points accept any finite pose.
- Lengths that follow scale. Send two points instead.
- World-space points from a provider. Write them in the entity's own space.
- Two related element arrays in one version. Declare each one and compare revisions.
- Extraction on a worker. `DeferredRows` moves only the packing.
- An element plan together with a [project C++ producer](#compute-world-data-in-project-c)
  in one declaration. Activation rejects it.

The tests in `modules/runtime/world_data/tests` use a synthetic fence provider.
A provider that finds several generating parts at one place calls
`WorldElementWriter::TryAddMerged` for each part's own key. A saved selection of
such a key then asks for a rebind that names the merge.

## Enumerate the boundaries of a screen

For [finite contours](#publish-finite-segments-and-corners), choose **Planar Contours**.
The default **Enumerate Boundaries** operation lists the infinite lines that remain after a planar
screen is evaluated, one element per edge. Use it to give a diffraction graph
its edges without placing or tagging each one. The visibility of the scene comes
from the same evaluation, so both describe the same openings.

| Analytic Surface | Edges |
| --- | --- |
| Half Plane | 1 |
| Planar Mask with authored openings | 1 or 2 per opening |
| Planar Mask with a [saved construction](editor-workspace.md#save-a-planar-construction) | Every edge between an opaque and an open part. Covered seams are absent |
| Plane, or any surface with **Enabled** off | 0 |
| Sphere, mesh, finite or curved shape | Refused with the entity's name |

Each element has these fields. Origins and directions are in the requested space.

| Field | Lanes | Meaning |
| --- | --- | --- |
| `Origin` | 3 `Float32`, metres | Point of the edge at local y = 0 |
| `Direction` | 3 `Float32` | Unit vector along the edge, local +Y |
| `CoveredDirection` | 3 `Float32` | Unit vector in the screen, from the edge into its opaque side |
| `Domain` | 1 `UInt32` | 1 for an infinite line. The separate finite provider returns 2 |
| `Surface` | 2 `UInt32` | Source ID of the scene's surface, low word first |
| `BoundaryId` | 1 `UInt32` | Edge of that surface for `GetSceneScreenEdge`. Do not save it |

**In the Editor.** Follow [Map World fields in the Editor](#map-world-fields-in-the-editor)
with these choices:

1. In **Selection**, choose **Analytic Surface** and, for a World that also has
   spheres, a **Kind or shape** or a **Required tag**.
2. In **Extraction**, choose **Evaluated Geometry → Enumerate Boundaries**. Keep
   **World** as the target space. Add the condition `Domain` = 1 if the shader
   handles only infinite lines.
3. In **Mapping**, map `Origin`, `Direction` and `CoveredDirection` to the three
   vectors of the shader struct. The Transform of the screen has one position
   and cannot stand in for several edges.

**In a host.** Link `Ludus::WorldBoundaries` and implement `WorldScreenSource`
from `<ludus/graphics/renderer/world_boundaries.hpp>`. `ReadScreen` returns the
authored shape of one entity. Set `ScreenToEntity` for a common angle of its lines. Then select the operation:

```cpp
namespace renderer = ludus::graphics::renderer;

// Component IDs whose edits can change a screen. The provider borrows both arguments.
static constexpr std::string_view SCREEN_COMPONENT = "screen";
renderer::WorldBoundaryProvider boundaries(screens, {&SCREEN_COMPONENT, 1});

declaration.Elements.ProviderOrNull = &boundaries;
declaration.Elements.Operation = renderer::ENUMERATE_BOUNDARIES_OPERATION;
declaration.Elements.InputDomain = renderer::EVALUATED_GEOMETRY_DOMAIN;
declaration.Elements.ElementType = renderer::BOUNDARY_ELEMENT;
declaration.Elements.MaxElements = MAX_BOUNDARIES;
```

Build the visibility of the same World state from the provider's evaluations:

1. After `WorldDataSession::Present`, call `GetEvaluationOrNull` for each screen.
2. Call `TryMakeWorldScreenSurface` with the presented pose for every index below
   `GetSurfaceCount`. The count is zero for a screen without opaque parts.
3. When the records are uploaded, call `SetExternalInput` and then
   `RenderGraphActivation::Update` with the new `SceneShaderInputs::AnalyticSurfaces`.
   One update binds both. Until then keep drawing the previous pair. A capture
   keeps its own copy of both.

Motion places the stored edges again without another evaluation. An edit of the
shape evaluates only that screen. A filter or subset changes the records, never
what blocks light.

**Follow one edge.** Save the entity and element key of a row, not its index.

| Call | Result |
| --- | --- |
| `ResolveRows` | One owner per packed row, with its key, surface and boundary index |
| `FindBoundary` | **Found**, **Lost** when the edge no longer exists, or **Ambiguous** when it merged with another edge |
| `CheckOwner` | **Stale** after the screen was evaluated again. Look the edge up by its key |

A width, spacing or pose edit keeps the keys. Turning copies off removes their
edges, and turning them on again restores the same keys. After **Lost** or
**Ambiguous**, let the user pick another edge.

Limits:

- The default provider accepts infinite lines on parallel strips. For rectangles,
  use the [finite provider](#publish-finite-segments-and-corners).
- A scene surface holds two openings. The Editor gives every opaque interval of a
  larger version 2 construction its own surface, and `Surface` names the one that
  has the edge. A host does the same by filling `WorldScreen::IntervalSourceIds`.
  Without those IDs the construction is refused.
- Directions need a pose without shear or uneven scale. A mirrored pose is
  refused. Turn the entity instead.
- The Editor uses authored poses. A playing Sequence does not move analytic
  surfaces in the viewport, and World Data does not move their edges either.

`tests/sdk_consumer/world_boundaries` is a complete installed host. It compares
the shader's loads with the packed bytes and traces both sides of every edge.
They compare edits, motion, failures and repairs with a full extraction.
The installed fixture is `tests/sdk_consumer/world_elements.cpp`.

## Publish finite segments and corners

A host can expose a plane with a rectangular hole or a plate with clipped
cuts through two graph inputs. Link `Ludus::WorldBoundaries` and
`Ludus::WorldDataPublication`. Return `WorldScreenKind::Contours` from
`ReadScreen` and supply the node table, root, stable surface ID and byte
budget. The provider evaluates the local construction once per shape
revision and packs the visibility mask from the same directed segments.
An empty region contributes no surface. A full plane blocks rays even
though both arrays have zero rows.

```cpp
renderer::WorldBoundaryProvider provider(screens, components,
                                         renderer::WorldBoundaryDomain::FiniteSegment);
renderer::WorldContourDeclarations pair = provider.MakeContourDeclarations();
pair[0].Query = selection;
pair[1].Query = selection;
pair[0].Layout = edgeLayout;
pair[1].Layout = cornerLayout;
pair[0].Elements.MaxElements = maxSegments;
pair[1].Elements.MaxElements = maxCorners;
```

Use the [two shader structs](../architecture/rendering-workflows.md#map-two-arrays-on-the-canvas)
and their reflected layouts for the active target. Keep the provider alive
through session use. The bounds above apply before filtering. Each layout
has its own row capacity and active count.

| Operation | What it returns |
| --- | --- |
| Enumerate Boundaries, Finite Segment | Ordered endpoints in metres and the direction into the occupied side |
| Enumerate Corners | Turning vertices, outgoing and reverse-incoming directions and supporting normal |
| Enumerate Vertices | Every vertex including straight subdivisions, with incident segment and loop indices |
| Enumerate Boundary Loops | First segment, segment and corner counts, and opening flag |

The last two operations index the original local topology. To follow a
filtered row use its entity and construction key. Never use a row number
as an incidence index. Rebind a missing selection after a split or removal.
Ambiguous repeated provenance fails evaluation. A rigid pose change keeps
the topology and transforms both projections.

1. Activate the pair in one session. After a ready `Present`, call
   `provider.PrepareContours(session, consumer, coverage, scene)`. Declare
   finite sides and corner terms explicitly. An infinite-line consumer is
   unsupported. Complete coverage rejects filtered rows. Use partial coverage
   for intentional subsets. Filtering one array preserves the other and
   the entire visibility mask.
2. Submit both records and a required `WorldSceneInput::Visibility` at
   `scene.Revision` to a single publisher. Keep the scene and row owners in
   the visibility resource. Preparation checks the provider revision and
   recovers each member's extracted pose with `TryGetElementPose`.
3. Import both streams from the same ready snapshot. Bind its surfaces and
   both inputs in one graph update. Keep the previous snapshot during a
   pending or failed replacement. A frozen view holds its own snapshot.

The [canvas example](../architecture/rendering-workflows.md#send-a-rectangular-aperture-from-csg-to-lusl)
uses the same layouts as the installed `world_boundaries` consumer. The
Editor registers one `planarContours` provider for the two nodes. Select
**Partial** explicitly for filters that leave out features. This changes
only the selected records. A line projection still refuses a version 3
rectangle construction.

After [installing the SDK](project-sdk-workflow.md#install-an-sdk), configure
`tests/sdk_consumer/world_boundaries` as a separate CMake project with
`CMAKE_PREFIX_PATH` set to the installed prefix and the native SDK compiler
settings. Build it and run `ctest --test-dir <consumer-build> -V -R ludus_sdk_ray_storage_world_boundaries`.
The consumer compares every active GPU word bit for bit with the packed
host value. It also checks signed positions against independent rectangle
coordinates within 2 × 10⁻⁶ m per component, and directions within
2 × 10⁻⁶. Counts, spare zeros and visibility results must agree exactly.
The two views exercise a detector move, frozen replay, a transformed
opening, the finite plate and independent filters. This checks geometry
and visibility. It supplies no finite diffraction estimator. See [paired publication](../architecture/render-graph-authoring.md#publish-related-projections-together)
for the revision rules.

## Publish World Data across frames in flight

Use `WorldDataPublisher` to draw the records of a `WorldDataSession` while
earlier frames still read older ones. It uploads into buffers that nothing
reads and exposes a snapshot only when all of its inputs are complete. Link
`Ludus::WorldDataPublication` and include
`<ludus/runtime/world_data_publication/publisher.hpp>`. The device must admit
compute storage.

Between frames, call `Submit` after every `Present`, then `Advance`. Draw every
view from `GetSnapshot`.

```cpp
using namespace ludus::runtime::world_data;
using ludus::runtime::variables::Progress;
using SnapshotOwner = ludus::foundation::SharedPtr<const WorldDataSnapshot>;

bool PublishKnives(const WorldDataSession& session, WorldDataPublisher& inoutPublisher, SnapshotOwner& outSnapshot)
{
    const WorldDataRecords records = session.GetRecords(0);
    if (inoutPublisher.Submit({.Revision = session.GetRevision(), .Records = {&records, 1}}) == Progress::Denied)
    {
        return false;
    }
    if (inoutPublisher.Advance() == Progress::Blocked)
    {
        ReportToUser(inoutPublisher.GetStatus().Message);
    }
    outSnapshot = inoutPublisher.GetSnapshot();
    return outSnapshot.Get() != nullptr;
}
```

`ReportToUser` stands for the host's own error display. A Blocked result
keeps the previous snapshot, so the function still returns something to draw.

For a [named graph input](#bind-a-snapshot-by-name), import the snapshot
directly. For a hand-written binding, import `GetStream(i).Buffer` with
`ImportGraphBuffer` and bind it as read-only storage. It starts with the
16-byte `WorldDataBufferHeader`, then the packed
records. Bound shader loops by its active count. Later rows can hold bytes of an
older version. An empty selection still has a valid buffer with a count of zero.
Never write the buffer.

A browser validates new bindings asynchronously, so `CreateBindingSet` can return
Pending. Keep the snapshot together with the bindings that name its buffer, poll
them and draw both once they are Ready. Publication continues meanwhile.

Hold the snapshot until the view has submitted its frame. The device keeps the
buffer alive for the GPU after that. A capture that must repeat keeps its own
owner. `GetRevision` returns the World revision of the snapshot, and `FindRow`
maps an entity to its row in that version. When the declaration
[expands entities](#expand-entities-into-elements), use `FindRows` for an entity
and `FindElement` for one element. The active count is then the number of
elements, which `Elements` of the stream names row by row.

### Match the scene inputs

A snapshot also carries versions of the visibility, light and sensor inputs of
the same World revision. The host prepares them.

1. Pass the versions that already represent the revision in `SceneInputs`, in
   `WorldSceneInput` order.
2. Read `GetPreparation` and start the work for each input it marks as missing.
3. Report each result with `CompleteSceneInput` or `FailSceneInput` and the
   preparation's `Id`. A result for a replaced preparation returns Stale. A
   version that does not represent the revision returns Denied.

Derive from `WorldSceneInputResource` to keep an input's resources alive as long
as its snapshots. In `IsSceneInputRequired`, turn off inputs that no graph reads.
All three are required by default.

### Read the outcome

| `Advance` | Meaning | Next step |
| --- | --- | --- |
| Ready | The newest submission is drawable | Draw |
| Pending | `GetStatus().Wait` names what is missing | Draw the last snapshot and call again next frame |
| Blocked | `GetStatus()` has the cause, stream, byte counts and repair | Draw the last snapshot. Repair, then submit again or call `Retry` |

At most two submissions are held. The one being prepared always finishes, and
newer ones replace the one that waits. Continuous edits therefore cannot starve
publication. After a lost device there is nothing to draw. Create a new device,
call `Restore` and submit again.

### Choose the bounds

- Keep `BackingsPerStream` at least one above the number of different versions
  that views and captures hold at once. With fewer, publication waits for one to
  be released.
- `MaxBufferBytes` covers all buffers, including pinned ones.
- `MergeBytes` trades bytes for latency. Changes closer than this share a
  transfer, because transfers into one buffer run one after another. Zero writes
  only changed rows.
- `MaxTransfers` leaves upload ring slots for other work.

`GetCounters` reports bytes written, the bytes that full uploads would write,
transfers, waits and the latency in polls and nanoseconds. Set
`ShouldUploadInFull` to compare the two paths.

These runs move eight of 2,048 records of 32 bytes per World frame, delete one
and restore it, and draw 90 frames. `MergeBytes` is 1,024. Vulkan runs on
llvmpipe (Mesa 25.2.8) and polls once per millisecond. WebGPU runs on SwiftShader
in Chromium 159 and polls once per animation frame.

| Backend | Upload | Submissions | Snapshots | Bytes written | Same snapshots in full | Transfers | Longest latency |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Vulkan | Full | 90 | 29 | 1,900,752 | 1,900,752 | 26 | 5 polls, 8.2 ms |
| Vulkan | Changed rows | 90 | 27 | 473,808 | 1,769,680 | 59 | 7 polls, 8.9 ms |
| WebGPU | Full | 181 | 34 | 2,228,640 | 2,228,640 | 31 | 9 polls, 134 ms |
| WebGPU | Changed rows | 181 | 31 | 551,216 | 2,032,016 | 72 | 10 polls, 153 ms |

Changed rows write 27% of the bytes and need more transfers. The times describe
these loops on software adapters, not a physical GPU.

`tests/sdk_consumer/world_data_publication.cpp` is that run. Two views digest
the buffers in a compute shader, and the host compares each digest with the
bytes that it extracted. The browser runs the same source through
`tests/sdk_consumer/world-data-publication-browser-test.mjs`. `modules/runtime/world_data_publication/tests` controls
when each transfer and frame completes, so it covers late completion,
cancellation, exhausted buffers and device loss without a GPU.
[Hardware coverage](gpu-coverage-ledger.md#ledger) is tracked per backend.

## Publish World Data to a named graph input

A shader can read records that the host publishes without a compute pass that
writes them first. Declare the Buffer as an external input. It must use World
Data, a shared `.luslh` record and packed words.

```json
{
  "id": "edges",
  "kind": "Buffer",
  "shader_struct": {
    "source": "main_shaders/knife_edge.luslh",
    "type": "KnifeEdgeData",
    "count": 16,
    "world_data": true,
    "external_input": { "version": 1 }
  }
}
```

Connect `edges.buffer` to a Buffer port of a scene compute pass and do not add
a Writable Resource for that port. Read it through the
[named member](#access-an-ordered-buffer-by-port-name):

```text
for (uint32 index = 0; index < resources.Edges.GetActiveCount(); ++index)
{
    KnifeEdgeData edge = resources.Edges.Load(index);
    // Use edge.OriginWorld and edge.DirectionWorld.
}
```

`HasProvider()` is false for a placeholder supplied by `UseEmpty` and true for a
publication, including one with zero matches. A placeholder reserves revision
zero in the GPU header. Rebuild the graph and update the runtime together
before using this distinction. `GetActiveCount()` is the number of published records. `GetCount()` is the
declared capacity, 16 here, and never a loop bound over the records. `Load`,
`LoadWord` and the element accessors return zero at or beyond the active count,
so unused records stay unreachable. **Shader API** and completion after
`resources.Edges.` list the same members.

The `external_inputs` SDK sample paints each active edge's direction as a color.
The unused part of the capacity stays black:

![Four strips of raw pixels from the external input sample with 0, 1, 2 and 4 of 4 active records: each active record fills one colored block from the left, and the rest of the strip is black](images/world-data-external-input.png)

On the host, pack the records, publish them and bind the publication by name.
`layout` is the `WORLD_RECORDS` entry from
[host packing](#pack-world-data-from-typed-host-values) and `revision` is a nonzero number that changes whenever the records do.

```cpp
using namespace ludus::graphics;
renderer::RenderGraphExternalInput edges;
rhi::RasterStatus status = edges.Publish(device, {
    .Target = layout.Key.Target,
    .LayoutDigest = layout.Key.Digest,
    .Stride = layout.Stride,
    .Capacity = layout.Capacity,
    .Revision = revision,
    .ActiveCount = activeCount,
    .Records = packedBytes,
});
while (status == rhi::RasterStatus::Pending)
{
    status = edges.GetStatus(); // Return to the frame loop here on WebGPU.
}
if (status == rhi::RasterStatus::Ready)
{
    status = activation.SetExternalInput(layout.Resource, edges, revision);
}
```

Call these between frames on the RHI owner thread. The next `Update` binds the
records and their count together and restarts accumulation. `RenderGraph` has the
same call by input index. Include
`<ludus/graphics/renderer/external_input.hpp>` for the publication type.

### Bind a snapshot by name

When a [World Data publisher](#publish-world-data-across-frames-in-flight)
already holds the records on the device, call `Import` on the RHI owner thread.
It shares the storage without copying records or uploading them again. Here
`edges` is a persistent `RenderGraphExternalInput` and stream zero is the
declaration that matches the graph's `layout`.

```cpp
using namespace ludus::graphics;
using namespace ludus::runtime::world_data;
const ludus::foundation::SharedPtr<const WorldDataSnapshot> snapshot = publisher.GetSnapshot();
if (snapshot.Get() != nullptr)
{
    const WorldDataBufferView stream = snapshot->GetStream(0);
    rhi::RasterStatus status = edges.Import(snapshot, 0);
    if (status == rhi::RasterStatus::Ready)
    {
        status = activation.SetExternalInput(layout.Resource, edges, stream.Version);
    }
    // Update the graph only on Ready. Keep drawing the accepted frame otherwise.
}
```

Use the stream's `Version` for the expected revision. The snapshot's World
revision can advance while the records stay the same. A new World activation
can also restart the version sequence. Pass each new snapshot to the graph,
even if the version repeats. The graph reuses a work-item binding while its
buffer, version and activation match. The host still
[matches the scene inputs](#match-the-scene-inputs) to the snapshot.

If `Import` returns `NotReady`, retry between frames. A failed import leaves
`edges` intact. The generated `GetActiveCount` and `Load` work unchanged,
including when storage holds just the header or fewer rows than `count`.

Each imported owner pins the entire snapshot. Keep a copy to replay a capture.
Call `Reset` on unused copies and `ClearExternalInputs` when a graph or
activation no longer needs its requests. Prepared frames keep their own owners
until replaced or destroyed. Leave enough free buffers in `BackingsPerStream`
for publication to continue while captures are held.

### Share and validate inputs

- **Share it.** Two graphs, or two instances of one subgraph, can bind the same
  publication when their record type, stride, fields and `count` agree. The
  graph's name for the Buffer does not matter. Each binding keeps the storage
  alive until its frames finish.
- **Publish an empty set.** Zero active records is a valid publication. An input
  with no publication is not: `Update` returns `InvalidDescription` before any
  dispatch and draws nothing new.
- **Without a producer.** Call `SetMissingExternalInput(UseEmpty)` on the
  activation, or `BindEmptyExternalInputs()` on a graph. The Editor preview, the
  browser Editor and the sample players do this. The Editor's viewport status
  names each input that it draws with 0 records.

| Rejection | Repair |
| --- | --- |
| `Missing`, `Uninitialized` | Publish the records, or bind an empty set. |
| `NotReady` | Retry when the publication's `GetStatus()` is `Ready`. |
| `StaleRevision` | Publish the records of the revision that the caller expects. |
| `LayoutMismatch`, `TargetMismatch` | Rebuild the host with the graph's generated header and select the active target's layout. |
| `CapacityMismatch` | Use the same `count` in the graph and the publication. |
| `DeviceMismatch` | Publish again on the graph's device. |
| `CapacityExceeded` from `Publish` | Raise `count` in every graph that reads the input. Records are never truncated. |

`GetLastExternalInputRejection()` names the cause and the input. A rejected call
keeps the previous publication. While another graph draws,
`RenderGraphActivationReport::CandidateExternalInput` describes the replacement.
The build rejects a writable port, a hardware ray pipeline, a third external
input in one pass and more than eight in one configuration.

A pass can read two external inputs and two graph-owned Buffers. WebGPU
guarantees eight storage buffers per stage, so a `wgsl` build admits one external
input per pass and reports the limit for a second one. CPU graph execution
rejects external inputs. [Map World fields in the Editor](#map-world-fields-in-the-editor)
adds the Buffer for you. **Edit buffer sizing** keeps its `external_input`.

`tests/sdk_consumer/external_inputs` is a complete host. One graph paints each
active edge's direction as a color, a second stores what every accessor returned,
and both read one publication with 0, 2 and 4 of 4 records active. The sample
moves one edge while holding a capture, compares the raw GPU results with the
extracted records and reports the bytes uploaded with patches and full uploads.

## Prepare World collections on the GPU

Use the optional `Ludus::WorldPreparation` SDK target when several graphs
need the same derived records. The native example in
`tests/sdk_consumer/external_inputs` transforms local knife edges into
`KnifeEdgeData` once. The Directions and Probe graphs keep their existing
read-only ports. The Editor's World Data mapping continues to pack on the CPU.

1. Declare two streams in one [World Data publisher](#publish-world-data-across-frames-in-flight).
   Use identical capacity, activation and ordered entity keys. If both expand
   entities, match the element keys and owners too. For a rigid knife, stream
   zero holds the local origin, tangent and covered direction. Stream one holds
   the three rotation columns and translation. Keep their versions independent
   so moving a knife only stages the changed poses.
2. Compile a one-dimensional compute shader with `ludus_compile_shader`.
   In `orient.lusl` every field occupies one padded `uint32x4`. Element zero of
   each buffer holds the four header words. Guard the final group by the active
   count. Transform the origin as a point and the two directions as vectors.
   Write all active rows and padding. Leave the output header intact. The
   scheduler validates the slots and access modes. The kernel owns indexing,
   complete writes and the interpretation of the packed lanes.
3. Include `<ludus/graphics/renderer/world_preparation.hpp>`. Initialize once
   per World activation, device and shader. Select the two input keys from the
   source declarations and `layout` from the consuming graph's `WORLD_RECORDS`.
   Use the slots generated with the shader.

```cpp
using namespace ludus::graphics;
namespace slots = ludus::shaders::orient_edges::slots;
renderer::WorldPreparation producer;
renderer::WorldPreparationDescription plan;
plan.Reads[0] = {0, slots::GEOMETRY, local.Key, local.Stride};
plan.Reads[1] = {1, slots::POSES, poses.Key, poses.Stride};
plan.Output = {2, slots::ORIENTED, layout.Key, layout.Stride};
plan.Capacity = layout.Capacity;
plan.IsPersistent = true;
plan.Shader = ludus::shaders::orient_edges::Compute();
const rhi::RasterStatus setup = producer.Initialize(device, plan);
```

After setup returns `Ready`, call `Prepare(surface, snapshot)` on the device
thread during presentation, between frames, after the publisher has a
coherent snapshot. Use an offscreen surface. The producer submits its own
ordered graph. On `Pending` or `NotReady`, keep the previous view and poll
again next presentation. A zero-sized target skips submission and preserves
the graph for retry. An empty collection publishes a zero count without a
dispatch. A failed replacement leaves the last publication intact.

On `Ready`, get `producer.GetPublication()` and pass the same owner and its
`GetRevision()` to each activation's `SetExternalInput` before `Update`.
Check both binding results. Keep the snapshot with the publication for a
frozen capture. Replay the saved pair directly. Feeding an older snapshot
back into the live producer is rejected. `GetWorldRevision()` identifies
the last admitted snapshot. When the publisher itself reuses that snapshot,
`GetRepresentedRevision()` on the publisher tells how far it remains current.

**Limits and recovery**

- The admitted schedule is `Target` and `InputsChanged`. Use one persistent
  output with an index outside the snapshot table. A read of that index,
  another writable slot, an input with different owners or a transient
  output fails admission. Correct the declaration or selection and retry.
  Recreate the producer after re-entering a World or changing a shader.
- Each array must fit both the graph's 256 MiB buffer limit and the device
  storage range. The dispatch must fit the device's X group limit. At most
  three output versions can have live owners, including the candidate.
  Release unused captures or reduce capacity on `CapacityExceeded`. The RHI
  retains submitted uses through completion.
- A shader load requests no host copy. For diagnostics set `HasReadback`
  before initialization. Call `RequestReadback` on a nonempty publication,
  poll the returned ticket, copy the active rows and release the ticket.
  The copy must fit the device's transfer ring. This path excludes the header.
- The native sample builds SPIR-V on Linux and Metal on macOS. The producer
  needs compute storage and a matching cooked target. WebGL2 and CPU graph
  execution cannot run it. The browser would need event-loop polling and a
  single external input per consuming pass. See the
  [GPU coverage ledger](gpu-coverage-ledger.md) for physical device evidence.

**Compare the paths**

Run `ctest -R ludus_sdk_ray_storage_external_inputs -V` in the configured
consumer build. Each run starts with a full collection, then moves and turns
one more knife per presentation. The two CPU paths transform and pack either
all rows or just the changed row with `WorldRecordPlan`. Both publish through
the same staging service as the GPU inputs. The GPU recomputes every active
row when a pose changes. The test compares the raw GPU result with both CPU
results on every frame, including padding. Integer-valued positions and
quarter turns make this comparison exact.

On an Intel UHD Graphics 620 (WHL GT2) running Vulkan with Mesa 26.2.4,
the [installed SDK run](https://github.com/The-Ludus-Project/Ludus/issues/4211#issuecomment-8166966630)
gave these median totals over three runs of 32 presentations each, with
validation off. Wall time includes packing or staging, submission and
waiting for publication. Device time covers the preparation submissions
when timestamps are available. Both exclude the separate verification
readbacks of 49,152 and 6,291,456 bytes respectively.

| Rows | Path | Wall ms | Device ms | Groups | Resident input bytes | Output bytes per version | Staged bytes | Output initialization bytes |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 32 | Full CPU | 18.72 | — | 0 | 3,104 | 0 | 49,664 | 0 |
| 32 | Incremental CPU | 40.74 | — | 0 | 3,104 | 0 | 6,464 | 0 |
| 32 | GPU | 69.15 | 1.26 | 32 | 5,680 | 1,552 | 10,000 | 49,664 |
| 4,096 | Full CPU | 152.23 | — | 0 | 393,248 | 0 | 6,291,968 | 0 |
| 4,096 | Incremental CPU | 93.16 | — | 0 | 393,248 | 0 | 396,608 | 0 |
| 4,096 | GPU | 133.33 | 4.79 | 2,048 | 720,944 | 196,624 | 725,264 | 6,291,968 |

Resident bytes count publication buffers including headers. The CPU
publishes the packed input directly. GPU replacement holds the previous
output and a candidate, plus any retained capture within the version limit.
These figures exclude host scratch and driver allocations. Each dispatch
uses 64 lanes per group and initializes a full output buffer on the host.
That initialization cost remains even when staging a single changed pose.

For this sparse animation, full CPU packing won at 32 rows and incremental
packing won at 4,096. Keep CPU packing as the default. Measure with the
intended device, kernel and edit density before opting into GPU preparation.

## Map World fields in the Editor

The **World Data** window fills a named graph input from entities of the open
World, without host code. It saves `ludus.world-data.json` beside
`ludus.project.json`. The graph package keeps the shader struct and capacity,
so it stays free of World IDs and project tags.

Before you start, save the record struct in a
[shared `.luslh` file](render-graph-authoring.md#create-a-shared-shader-file) of the package and open a
project graph named `main.lurender.json`. Open a World too.

1. Right-click the empty canvas and choose **World Data → New World Data…**, or
   use **Tools → World Data**. For a Buffer that is already an external input,
   right-click its node and choose **Map World Data…**.
2. In **Selection**, choose a **Component** and optionally a **Required tag**,
   **Kind or shape** and **State**. **Listed entities** with **Use World
   Selection** binds exact entities of this World instead. **Locate** selects
   one match in the World and **Highlight All** selects every match.
3. In **Extraction**, keep **Read Component** for one record per entity. An
   operation of a registered provider yields several elements per entity. Set
   its target space, coverage, limit and conditions before mapping.
4. In **Output Layout**, name the **Graph input**, choose the struct and set the
   **Capacity**. The table lists each field's type and byte offset.
5. In **Mapping**, drag a **World source** onto a **Shader field**. With the
   keyboard, select both and press Return. The field's context menu has
   **Map From**, **Constant…** and **Clear**. **Auto Map…** proposes
   sources and gives the reason for each one. It maps only the rows you accept.
6. Check the records at the bottom of the window. Select a row and choose
   **Locate Source** to find the entity, and the element, that it came from.
7. Choose **Apply** (Ctrl+Return, or Command+Return on a Mac). Connect a new
   Buffer to a scene compute pass, then **Build & Preview**. **Save** writes the
   declaration. Saving the project writes it as well.

The Buffer's node then shows its active record count and capacity. Its context
menu edits the declaration and finds the matched entities, so none of these
steps needs the Properties panel.

![The graph canvas with Properties hidden: the edges Buffer feeds a compute pass and is labelled World Data, 2 of 4 records](images/world-data-canvas.png)

![The Mapping tab with World sources on the left and shader fields on the right: OriginWorld reads the World position, DirectionWorld the World X axis and Side a constant, with two packed records listed below](images/world-data-mapping.png)

Three lines above the records tell the states apart:

| Line | What it describes |
| --- | --- |
| **Draft** | Whether your edits are applied and saved |
| **Packed preview** | The version, active count, bytes and reason for the last pack of the draft |
| **Admitted render** | The version, active count and upload size that the drawn graph reads |

The counts read **Matched sources → Extracted elements → Active records →
Capacity**. Too many records are an error, never a truncated array. After a
failed mapping edit the window and the drawn graph keep the last valid version.

The viewport draws a World and its records together. After a World edit it keeps
the previous image until the new scene and its records are both ready. If the
mapping fails for the edited World, or the graph must be built again to read its
records, the viewport keeps the last complete image until you repair that.

![The Extraction tab with a test provider's operation, target space, coverage and one element condition, which keeps three of the six elements from two sources](images/world-data-extraction.png)

### Repair a mapping

A schema or shader edit can leave a mapping that no longer fits. The field names
the cause and offers a repair when one is known, such as **Move to PointWorld** for a
renamed field. The confirmation lists what changes and
**Cancel** is its default. The repair is one Undo step.

![The Mapping tab after a shader edit renamed OriginWorld: the old mapping needs repair, and the button offers to move it to PointWorld](images/world-data-repair.png)

| Message | Next step |
| --- | --- |
| The drawn graph was built with another capacity or record layout | **Build & Preview Graph** in **Output Layout**. The previous image stays until then. |
| More records than the capacity | Raise **Capacity**, or narrow the selection. |
| The file changed on disk or cannot be read | **Reload** to use the file, or **Replace File** to keep the declarations open here. |

### Know the limits

- Every declaration has **World** scope and follows **Inputs Changed**. The
  Editor packs after an edit has resolved parents and poses. Poses of a playing
  Sequence are not included.
- **Apply** can change the graph's Buffer and the declaration. Each document
  keeps its own Undo step, and the window says when both changed.
- The window selects by component or by listed entities. Named collections and
  sources on a second entity need [host packing](#pack-world-data-from-typed-host-values).
- A vector field needs a vector source. The window does not combine three number
  properties into one vector.
- The World axes follow the Transform. Select **Analytic Surface** with
  **Kind or shape → halfPlane** to map **World covered direction**. This
  unit vector follows visibility through **Flip Covered Side**. Keep **World
  X axis** for the unflipped axis. **World Y axis** gives the tangent.
- **Evaluated Geometry** is the only provider. It lists the
  [boundaries of planar screens](#enumerate-the-boundaries-of-a-screen).
- The [moving knife host](../architecture/rendering-workflows.md#reproduce-the-knife-in-an-installed-project)
  declares the same mapping in C++. Loading the Editor's `ludus.world-data.json`
  automatically in a player remains outside this workflow.
- The browser Editor cannot reflect a struct, so it neither packs nor draws
  records.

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
The [simple triangle-loop template](#use-the-simple-triangle-loop-template) implements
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
[scene shader API](render-graph-authoring.md#read-surfaces-sample-sources-and-trace-visibility):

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
   [Expand Scene Bundle](render-graph-authoring.md#connect-or-expand-a-scene-bundle) to connect only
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

## Select emitters per screen tile (tiled vbuffer NEE)

The **Tiled vbuffer NEE — many-light direct lighting** template (`tiled-vbuffer-nee`)
amortizes emitter importance over screen tiles. Scoring every emitter triangle for
every pixel costs O(emissive triangles) per sample; this template scores each emitter
once per 16 × 16 tile and leaves the pixel an O(log emitters) CDF lookup. Create it from
**New Render Graph → Template**, the CLI command above, or **Apply Configuration
Template...** (also in Quick Add), which inserts the `TiledVbufferNee` configuration with
the [visibility template ports](render-graph-authoring.md#raster-first-hits-and-secondary-rays).

The library holds the visibility raster producer, one `table` **Buffer**
(`bytes_per_pixel: 32`, `extent: "RenderSize"`) and three visibility-driven ray
passes. The table chains `table.buffer → tiles.table → prefix.table → shade.table`
and provides `resources.Table` in each pass:

| Pipeline node | Ray-generation source | Work |
| --- | --- | --- |
| `tiles` | `main_shaders/tiles.slang` | Reconstruct four representative surfaces of the tile with `LoadVisibilitySurface` (a `RayLaunch` whose `PositionPixel` is the representative pixel); each invocation scores whole `uint4` words of four emitters, so no atomics are needed |
| `prefix` | `main_shaders/prefix.slang` | The tile's first invocation turns the weights into an inclusive CDF in place and publishes the tile header |
| `shade` | `main_shaders/shade.slang` | Load the pixel's surface; pick an emitter from its tile's CDF and a triangle by area; one `TestVisibility` query plus one BSDF-sampled `TraceClosest` ray, combined with the power heuristic |

An emitter's weight is the sum over its triangles of area × clamped inverse-square
distance × receiver/emitter cosines, averaged over the representative surfaces. A
per-triangle orientation floor and a floor of 1% of the tile's mean bin keep every
emitter with positive area selectable from every pixel. A BSDF ray that hits an emitter
reads that emitter's probability from the **same** tile table in O(1), so sampling and
MIS evaluation always agree within a frame and the estimator stays unbiased. Tables
that cannot be built (no emitters, invalid weights, a stale header, or an image too
small to hold every tile record) fall back to uniform emitter selection in both places.

Each tile record is 256 `uint4` words: a header with the bin count, emitter count,
total weight, layout tag and scene generation, then 1,016 binary32 bins. With more
emitters than bins, the last bin is an overflow bucket at the mean scored weight whose
emitters are chosen uniformly. At 32 bytes per pixel the table is about 66 MB at
1920 × 1080 and fits the 256 MiB buffer limit at 3840 × 2160. The template uses one
surface query and one visibility query per invocation; the tiles and prefix passes
issue none. It covers registered mesh emitters only: no analytic lights,
environment importance sampling or indirect bounces, and pixels that
`LoadVisibilitySurface` cannot reconstruct are rejected. The final shade output
feeds an **Accumulate** node.

Thanks to Ola Olsson and Ulf Assarsson, *Tiled Shading*, Journal of Graphics, GPU,
and Game Tools 15(4), 2011, and to Jan Boksanský, Paula Jukarainen and Chris Wyman,
*Rendering Many Lights with Grid-Based Reservoirs*, Ray Tracing Gems II, 2021, whose
per-tile and per-cell light work this template adapts to one exact emitter CDF per tile.

### Profile tile preparation

`prefix` launches over the color target. Only the first invocation of each
16 × 16 tile builds its CDF, so 255 of 256 pixel invocations in a full tile
skip the scan. Thanks to Andrew Lauritzen for the distinction between sparse
work within a dispatch and gaps between dependent dispatches in
[*Future Directions for Compute-for-Graphics*](https://openproblems.realtimerendering.com/s2017/04-Future%20Compute%20SIGGRAPH%202017.pptx),
SIGGRAPH 2017, slides 24–31.

1. In an optimized native Editor build with profiling enabled, open a scene with
   many mesh emitters and a few-emitter control. Keep the camera, render extent
   and sample budget fixed for each comparison. Include an extent with partial
   edge tiles and record the adapter, driver, extent and emitter count.
2. [Record GPU profiling](editor-workspace.md#recording-cpu-and-gpu-profiling)
   after graph preparation. Match the physical `tiles`, `prefix` and `shade`
   operations by their scope and ordinal. Record their durations and total
   frame GPU time. Use calibrated execution slices or a native GPU trace to
   measure gaps. Duration counters alone cannot locate gaps, and incomplete
   pass coverage leaves their cost unknown.
3. If `prefix` is a material frame cost, compare the current graph with a direct
   launch of one invocation per tile. The scene pipeline currently ties launch
   extent to its color target. Tile count is known from image dimensions, so the
   experiment needs a separate launch extent and can use direct dispatch. Keep
   `tiles` and `shade` unchanged so the comparison isolates the launch change.

Require a repeatable frame-time improvement beyond baseline variation and check
that CDFs and output still match for full and partial tiles, including the
overflow bin and uniform fallback. Use the
[two-emitter quadrature regression](../../modules/graphics/renderer/tests/render_graph_ray_tests.cpp)
as an independent lighting check. Keep the current launch until the trace
identifies a cost worth changing the scene pipeline to address.

Build `ludus_render_graph_ray_tests` with the `macos-clang-profile` preset to
run the native baseline and lighting control.

```sh
out/build/macos-clang-profile/modules/graphics/renderer/ludus_render_graph_ray_tests '[.tiled-emitter-profile]'
out/build/macos-clang-profile/modules/graphics/renderer/ludus_render_graph_ray_tests '[tiled-nee]'
```

The profiling case loads the cooked template and renders a fixed orthographic
receiver with one triangle per mesh emitter. It sweeps emitter counts through
the 1,016-bin cap at 257 × 145, repeats two counts at 513 × 289, and exercises
uniform selection for tiles without a complete table record at 17 × 17. It
discards 12 warmup frames and records 32 one-sample frames per scene. The
`tiled-profile` row reports the admitted emitter count, unpadded image
invocations, scheduled lanes, tile counts, and scored bins and packed CDF words
per admitted tile. A separate readback after timing checks the first and last
admitted tile records. The two-emitter quadrature remains an independent
lighting check.

Each `tiled-sample` row gives nanoseconds for the whole acquired GPU frame,
`tiles`, `prefix` and `shade`, then the signed end-to-start separation and
uncovered time for each adjacent kernel pair. Uncovered time excludes intervening
recorded operations and can include work outside the recorded slices. The last
column gives the per-timestamp CPU-clock uncertainty bound. Two timestamps
contribute to the uncertainty of their difference. A missing calibrated interval
is reported as `unavailable`. Run the
profiling case in separate processes to check whether the result repeats. Keep
the emitter-count sweep separate from the extent sweep so the launch size and
effective bin work can be interpreted independently. This follows the input-size
distinction in Coppa, Demetrescu and Finocchi's
[*Input-Sensitive Profiling*](https://season-lab.github.io/papers/pldi055-coppa.pdf),
PLDI 2012, §2.

The native baseline at `9b3fefea6` used an Apple M5 (8 GPU cores), macOS 26.6
build 25G72, AGXG17G 353.14, Clang 23.1.3, and Slang 2026.1.2. The Metal
Profile build used `RelWithDebInfo` (`-O2`). Each row includes 96 measured
frames from three independent processes after warmup. GPU frame time covers
the cooked graph and its acquired offscreen frame, with a fixed 96 × 64
surface. The varying extent is the graph's view-relative color target.

| Render extent | Emitters | Padded lanes | Admitted tiles | Scored bins / packed words per admitted tile | Tiles ms | Prefix ms | Shade ms | Frame ms | Frame p10–p90 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 17 × 17 | 2 | 1,088 | 2 | 2 / 1 | 0.088 | 0.027 | 0.162 | 0.353 | 0.275–1.779 |
| 257 × 145 | 0 | 46,400 | 170 | 0 / 0 | 0.125 | 0.113 | 0.325 | 0.654 | 0.517–1.871 |
| 257 × 145 | 2 | 46,400 | 170 | 2 / 1 | 0.184 | 0.103 | 1.440 | 1.864 | 0.965–3.170 |
| 257 × 145 | 508 | 46,400 | 170 | 508 / 127 | 1.796 | 0.301 | 0.927 | 3.749 | 1.893–6.381 |
| 257 × 145 | 1,015 | 46,400 | 170 | 1,015 / 254 | 3.941 | 0.506 | 0.953 | 5.911 | 3.725–9.139 |
| 257 × 145 | 1,016 | 46,400 | 170 | 1,016 / 254 | 4.188 | 0.515 | 0.970 | 5.836 | 4.902–7.907 |
| 257 × 145 | 1,017 | 46,400 | 170 | 1,015 / 254 | 4.450 | 0.577 | 1.162 | 6.386 | 5.004–8.697 |
| 513 × 289 | 2 | 166,464 | 627 | 2 / 1 | 0.375 | 0.286 | 3.607 | 4.673 | 3.607–7.887 |
| 513 × 289 | 1,017 | 166,464 | 627 | 1,015 / 254 | 4.313 | 0.839 | 2.621 | 8.322 | 5.073–15.333 |

GPU durations are medians across frames. The 1,017-emitter rows use the overflow
bin. Two of four tiles at 17 × 17 have no record and select uniformly. The
zero-emitter row has no distribution. At fixed launch size, the median prefix
rose from 0.103 ms at two emitters to 0.515 ms at the cap. At two emitters,
increasing the extent from 170 to 627 tiles raised the median from 0.103 ms
to 0.286 ms. These comparisons show costs that grow both with the launch and
with the effective bin work.

Every measured frame had all three compute intervals at ordinals 1–3 of
`Main/lighting/tiles`. Calibrated adjacent intervals were available for 858
of 864 measured frames. The two typical uncovered gaps were each below
1 µs in every workload's median, near the clock uncertainty. In the
1,017-emitter runs, the larger of the two gap p90 values was 1.24 µs at
257 × 145 and 21.09 µs at 513 × 289. Occasional larger gaps occurred on
the shared host. The steady cost in the 1,017-emitter cases was the prefix
kernel, roughly 9–10% of the frame, which warranted a direct-launch comparison.
The independent two-emitter quadrature passed on the same adapter.

The direct-launch prototype derives a tile grid by rounding each render
dimension up to a multiple of 16, then launches one callback at each tile's
original pixel origin. Both variants use the same score and shade passes,
visibility input, table layout and sample addresses. The GPU encodes 640
padded lanes at 257 × 145 and 1,216 at 513 × 289 for the direct prefix, compared
with 46,400 and 166,464 for the current prefix.

Each of three processes warmed each graph for 16 frames, then measured 80
frame pairs, alternating which graph ran first. Only the frame timer was
enabled in the paired comparison. A second diagnostic batch of 16 pairs
measured the prefix with pass timestamps. The sparse/sparse control ran
the same work in both graphs.

| Render extent | Emitters | Direct paired frame gain | Sparse/sparse paired frame gain | Sparse prefix ms | Direct prefix ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| 257 × 145 | 2 | 4.18% to 7.36% | 0.54% to 10.19% | 0.092–0.122 | 0.022–0.029 |
| 257 × 145 | 1,017 | 6.06% to 7.93% | 1.37% to 3.71% | 0.487–0.522 | 0.276–0.306 |
| 513 × 289 | 2 | 4.80% to 9.33% | −0.80% to 0.66% | 0.279–0.328 | 0.023–0.031 |
| 513 × 289 | 1,017 | 6.86% to 7.50% | −1.19% to 1.61% | 0.716–1.416 | 0.179–0.428 |

Ranges span the three process medians. Frame gains are the medians of
per-pair savings as a percentage of the sparse frame. On the many-emitter
fixture, the direct launch improved the whole GPU frame beyond the observed
sparse/sparse variation at both extents. The small two-emitter frame gains
overlapped that control's variation.

The complete GPU tile buffers and raw linear accumulation matched byte for
byte after 96 samples at every paired extent. The comparison included full
and partial tiles, the 1,016-bin limit, the overflow bin, a zero-emitter case,
and positive-emitter uniform fallback through the undersized table. The
prototype also passed the independent two-emitter quadrature.

The same cooked ray package presented in the native Editor World viewport
on Metal with a cooked World containing 1,017 mesh emitters. The viewport
reported the hardware-ray generation as its presented generation. It
published a new frame after camera movement and presented the resized
273 × 161 target.

A standalone app built against the installed Profile SDK and activated the
same cooked ray package through `RenderGraphActivation::StageSelected`. At
257 × 145 and 1,017 emitters, the app recorded 64 GPU frames after 16 warmup
frames. The separately run direct and sparse routes had medians of 5.477 ms
and 5.460 ms, with p10–p90 ranges of 4.517–8.340 ms and 4.695–8.275 ms.
The paired benchmark above is the basis for the gain estimate. The app also
selected and drew its separately authored visibility-buffer raster package
automatically when its test capability profile reported no native ray
queries. The raster app's GPU frame median was 0.034 ms. The capability
profile was controlled at the SDK's ray query admission boundary on the same
Metal device.

The complete direct prefix interval, including the wrapper and publication,
accounted for at most 4.9% of a many-emitter frame at 257 × 145 and 2.9% at
513 × 289, using matching process medians. These are ceilings on the
possible gain from changing the serial bin loop. The prototype established
a launch-size effect. Loop-specific cost remains unresolved within that
envelope. The profiling decision stops at the direct launch. A
workgroup scan would need loop-specific evidence to justify comparing its
scratch and synchronization costs, and fusion depends on a qualifying scan
and observed scored-weight traffic.

## Use the built-in ReSTIR DI template

In an open graph, right-click the canvas or a configuration in **Outline**
and choose **Apply Configuration Template... → ReSTIR DI — mesh emitter lighting**.
In a library such as `raytracing.lurender.json`, enter `RestirDi` to add that
configuration or populate an existing empty `#RestirDi`. Existing nonempty
configurations are never overwritten. In the root graph, the same action creates
a new library file and inserts a Subgraph node into the selected parent
configuration. Cancellation and failed imports preserve all authored files.

The reusable configuration exposes these ports:

| Parent connection | ReSTIR Subgraph port |
| --- | --- |
| Scene output | `scene: Scene` input |
| Camera view (camera targets the same color texture) | `view: View` input |
| Initialized or writable RGBA8 color target | `color: ColorTexture` input |
| Subgraph `color: ColorTexture` output | Next pass or Export input |

For an existing Subgraph node, choose `raytracing.lurender.json` and configuration
`RestirDi` in its fields; the same field editor is available from its canvas
context menu. Connect the three inputs and route its color output. The library
contains the initial, temporal and spatial/shading pipeline nodes, both reservoir
buffers and a texture-derived RenderSize node. Opening `#RestirDi` shows the full
editable wiring. Import, shader/manifest changes and any inserted Subgraph are
one undo step; **Save** publishes them together. New shader programs have `Restir`
prefixed IDs and sources under `restir_di/main_shaders/`. No shader copying or
pasting is required. Import captures every declared ray shader and its transitive
local includes before committing the draft. If an embedded source is missing,
application fails with its path instead of publishing a manifest that cannot build.
Explicit **Compile Shaders** includes these new files in its immutable draft snapshot
before Save; building does not publish them to the project. Existing callbacks remain unchanged; a shared custom payload
keeps its fields and gains `RayLaunch Launch`. Importing upgrades unchanged Raster
admission defaults to the ReSTIR template capacity of 16 programs, so an existing
ray pipeline can coexist with the imported programs. Custom
admission limits are retained unless you approve a program-budget increase. If the
merged programs exceed `budgets.programs`, the template picker shows the current
and required counts and offers **Increase and apply** or **Cancel**. Approval raises
only that limit to the required count in the same undoable edit; Cancel preserves
the draft. A shared ray technique that also permits visibility-buffer inputs is
shared as is: ReSTIR's passes keep their ordinary bindings. An incompatible payload
or other insufficient admission budget reports a repair and preserves the draft; a program capacity error
gives the required count and `budgets.programs` limit. Sources, programs or settings
that already use the template's names never block it: see
[When template names are already in use](#when-template-names-are-already-in-use).
Undo restores the previous budgets along with the graph and shader edits.
Settings are shared by this package's ReSTIR
configurations. A manifest holds up to 128 settings, enough for every built-in
template together. Float32 settings admit signed finite values within +/-1,000,000;
UInt32 settings remain nonnegative. Spatial positions and directions can therefore
be edited directly in Graph settings. If a template's settings would exceed that limit and removing
authored settings that no `.slang` source names would make room, the picker lists
those settings and offers **Remove and apply** or **Cancel**. Approval removes only
the listed settings in the same undoable edit as the template; a template's own
settings and every setting a shader names, even in a comment, are kept. When no
removal can make room, the error gives the counts and the draft is preserved.
Keep explicit payload byte caps large enough for the extended
payload; the compiler remains authoritative for that admission check.

To start a whole package instead, choose **New Render Graph → Template → ReSTIR DI**.
It creates `graphs/<name>/` with a root graph instantiating the same reusable
[library](../../modules/graphics/renderer/render_graphs/restir_di/library.lurender.json).
The default New Render Graph choice remains Raster. Both workflows use your
World and camera when built/selected. ReSTIR DI requires native Metal or Vulkan
ray tracing; it cannot execute in the browser.

Change **Graph settings** in Properties, or right-click the canvas and choose
**Edit Graph Settings...** with Properties hidden. Both use the same controls and
undoable document edit. **Save** publishes changes, then rebuild (or let Live
Preview rebuild the saved graph). Cancelling graph creation writes nothing;
existing graph folders are never replaced. Created shaders belong to your project.

| Setting | Default | Range |
| --- | --- | --- |
| Initial candidates | 8 | 1–32 |
| History candidate limit | 128 | 1–1024 |
| Temporal reuse | Enabled | Enabled/disabled |
| Spatial neighbours | 4 | 0–4 |
| Minimum normal cosine | 0.95 | 0–1 |
| Maximum neighbour distance (world units) | 0.25 | 0–1000 |

These are typed `settings` in the build manifest. The offline builder validates
their ranges and emits shader constants, including them in stage/cache identity.
They are compile-time settings, so changing one requires a shader rebuild and
starts a new runtime generation with empty history. No shader text parsing is
used to discover settings. You can also create the same template with the CLI:

```bash
ludus render-graph new graphs/Lighting --template restir-di --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for a Vulkan build. The canonical [template sources](../../modules/graphics/renderer/render_graphs/restir_di/main.lurender.json)
and manifest are shipped with the SDK. Its raster declarations provide the graph
package's required static setup; the three ray callbacks own direct lighting.

| Pipeline node | Closest-hit source | Shader slots and work |
| --- | --- | --- |
| `initial` | `main_shaders/initial.lusl` | Generate eight mesh-light candidates and write initial RIS into scratch |
| `temporal` | `main_shaders/temporal.lusl` | Read old history, merge with this pixel's initial RIS, update scratch in place |
| `shade` | `main_shaders/spatial.lusl` | Read scratch neighbours, write history, test final visibility and output radiance |

All three use `generate.lusl` and `miss.lusl`. The ray-generation callback
copies `RayLaunch` into the shared payload and traces the camera ray once, so the
closest-hit callbacks have the pixel/extent and current receiver. Misses clear
the current pass's destination record. Emissive primary hits retain their authored
emission; misses return black, matching the supplied direct-light estimator's
registered-mesh-emitter scope. Analytic lights, environment lighting, indirect
bounces and the old separate BSDF-light sampler are not included.

Use **Buffer** nodes for this ordered profile. Its named shader resources are
`resources.History` and `resources.Reservoir`; this is distinct from
the single-job **StructuredBuffer** schema profile. `reservoir.luslh` defines a
named logical `Reservoir` and explicitly encodes it into four sixteen-byte words
per pixel, preserving full binary32 barycentrics and weights:

| Word | Contents |
| --- | --- |
| 0 | Light triangle index, two barycentrics, finalized normalization weight |
| 1 | Effective candidate count, receiver triangle index, two receiver barycentrics |
| 2 | View direction in world space, layout/version tag |
| 3 | Scene generation and image extent |

The graph always connects **history first** and **scratch second**, binding them
to `resources.History` and `resources.Reservoir` respectively. Its exact buffer-version wires
are `history.buffer → initial.history → temporal.history → shade.history` and
`reservoir.buffer → initial.reservoir → temporal.reservoir → shade.reservoir`.
The library color chain ends at its `color` output, connected by the parent to
`output.texture` or a later pass. History persists through the
frame boundary in the same allocation; no cyclic graph wire is needed.
The final `shade.history` and `shade.reservoir` outputs may remain unconnected:
those output ports name the updated logical resource versions; they do not allocate
copies or control retention. All declared pass reads/writes and their resource
hazards remain in the execution plan. The graph owns both persistent allocations
through the frame boundary, until their generation is replaced or destroyed.
Expose a Buffer output from the library only when a later parent pass needs it;
that consumer must connect to the updated version. Do not
swap the two buffer input positions between these particular passes. Temporal
reuse writes only each invocation's own scratch record; spatial reuse reads only
scratch while writing history. Thus neither pass races a neighbouring reader.

The standalone root connects a view-relative **RenderSize** to its output Target.
Inside the reusable library, a texture-derived **RenderSize** reads the parent's
`input.color` and sizes both Buffer nodes. Its extent and scale therefore follow
the connected target, including a parent's view-relative policy. Each buffer declares `"extent": "RenderSize"` and
`"bytes_per_pixel": 64`, with a `size` input; it has no fixed `bytes` field.
The runtime computes **each** capacity as `ceil(width × scale) × ceil(height × scale) × 64`.
For 1920 × 1080 at full scale this is 132,710,400 bytes per buffer. Change the
RenderSize scale to change output resolution and both reservoirs together.

Growing or shrinking capacity stages zeroed replacement buffers and matching ray
jobs. They publish with the ready scene/output size; pending or failed preparation
keeps the last drawable generation. An unchanged capacity retains its allocation,
and the shaders' extent/scene/receiver checks still govern history reuse. Fixed
Buffer nodes with a `bytes` capacity remain supported.

Every dispatch checks buffer capacity with `GetDimensions`; Metal supplies the
SPIRV-Cross auxiliary length table from the bound ranges. Four-word records at
3840 × 2160 exceed the current 256 MiB per-buffer limit. Reduce the connected
RenderSize scale (for example to 1/2); oversized requests fail without replacing
the working view. Automatic sizing does not bypass resource budgets. Merely
changing `RESERVOIR_WORD_COUNT` or buffer stride does not redesign the encoding.

The original emitter-selection and uniform/area-weighted triangle proposal modes
remain in `emitter_sampling.luslh`. All RIS densities use area measure:
`q = emitterSelectionPmf × conditionalPdfArea`. The target is the luminance of
`emission × BSDF × cosReceiver × cosEmitter / distanceSquared`, with a small
positive floor to retain proposal support at other receivers. Visibility is
excluded from selection and queried for the final selected sample. Initial
normalization is `W = sum(target / q) / (M × target(selected))`; reuse streams
`targetAtCurrentReceiver(selected) × source.W × source.M`, then normalizes again.
The effective count is capped only after normalization, leaving finalized `W`
unchanged. Reuse selection coins use FoundationMath addressed-random scopes
separated by pass index, so they do not repeat the initial proposal stream.
This is a bounded-history ReSTIR template, not a full unbiased spatiotemporal
reference implementation. The
original light/BSDF power or balance MIS weights cannot be applied to these
resampled light estimates; the template uses a light-only estimator with reservoir
normalization. Debug emitter-index display is not part of these passes.

Temporal reuse is deliberately conservative: generation, extent, layout tag,
receiver triangle/barycentrics and view direction must match exactly. A zeroed
buffer is empty history; `launch.SampleIndex` is not used as its validity flag.
Moving the camera normally rejects that pixel's history and starts with fresh RIS.
There is no motion-vector reprojection or history reuse across World generations.
Spatial reuse checks the four immediate axial neighbours, matching material,
normal cosine and world-space distance. The thresholds and history/candidate
limits are named constants in `reservoir.luslh`; tune distance in your scene's
world units. Reprojection, denoising and reduction of correlations from overlapping history remain
separate shader improvements.

Initial proposal generation evaluates the distance-weighted emitter geometry once
per receiver, sharing those weights across all eight initial candidates. For up
to 16 emitters it builds a
[prepared cumulative table](../architecture/renderer-sampling.md#prepared-emitter-selection-in-restir-di).
Larger sets use independent weighted reservoir selections over one shared
emitter stream. Each candidate uses the prepared selection mass and the
conditional triangle/area proposal in its RIS weight. The new random schedule
produces statistically comparable images under a different draw sequence.
Conditional triangle sampling scans the chosen emitter's triangles per
candidate, and three passes trace their camera rays.

That proposal is the default of a project binding. To draw initial candidates
your own way, add a LUSL provider under `main_shaders/` and set
`INITIAL_CANDIDATE_PROPOSAL` to its type in
`main_shaders/initial_candidate_proposal.luslh`. Keep the standard provider
include for the interface. The provider prepares its shared state once per
receiver, then returns each candidate's emitter point with its joint area
density: the emitter's selection mass times the density of the point on that
emitter. The template keeps the target, the candidate weight, visibility and
temporal and spatial reuse. Default and StochasticPairwise use the binding.
Production keeps its presampled light pool. Rebuild the graph after editing the
binding, the provider or a table inside it. Each such edit starts a new runtime
generation with empty history. The Editor's shader diagnostic identifies the
authored source and line for a bad binding, and the previous drawable graph
remains available while you repair the candidate. See the
[interface contract and the authored-weight example](../architecture/renderer-sampling.md#bind-restir-dis-initial-candidate-proposal).

Created template shaders are project-owned copies. Upgrading the SDK updates the
built-in template for future imports, but does not overwrite those copies. To
upgrade an existing package, save and close its graph in the editor, then use the
updated SDK's CLI (preview first):

```bash
ludus --json render-graph update-template graphs/Main/main.lushader.json
ludus --json render-graph update-template graphs/Main/main.lushader.json --apply
```

This operation recognizes shipped initial-RIS callbacks, emitter selectors,
initial-reservoir helpers and default providers by exact content hash. It also
replaces an unedited `emitter_sampling.luslh` and leaves one with your sampling
mode as it is. It updates standalone and imported/prefixed programs
and publishes the emitter selector and initial-reservoir helper before replacing
an older callback. It adds the default provider and, when the package has none,
the proposal binding. An existing `initial_candidate_proposal.luslh` is never
replaced, so a project keeps its bound provider. The JSON report lists customized callbacks for manual adaptation.
A conflicting helper aborts the update. Backups preserve relative paths under
`out/template-updates/restir-initial-sampling-v7/`. Earlier backups are retained.
Repeated application is harmless; a missing helper beside an already-current
callback is repaired. Failed publication rolls back this operation's writes if
those bytes have not changed externally. Keep the graph closed during the update,
then reopen it and rebuild so the editor captures the updated include closure. If the package predates
named arguments, run [`migrate-arguments`](render-graph-authoring.md#migrate-calls-to-direction-operators) before rebuilding: the
new helpers name the parameters of the package's other copied helpers.

The opt-in native editor test `[.restir-benchmark]` compares baseline/candidate
runtime packages against a supplied project's `assets/staircase2.world.json`.
Set `LUDUS_RESTIR_BENCHMARK_PROJECT`, `LUDUS_RESTIR_BASELINE_RUNTIME`,
`LUDUS_RESTIR_CANDIDATE_RUNTIME` and `LUDUS_RESTIR_BENCHMARK_OUTPUT` to explicit
paths. It uses the same extracted scene/camera at 640×480, three warmup and sixty
measured frames per round in baseline/candidate/candidate/baseline order. It writes
raw GPU frame and first-compute durations plus adapter identity; preparation is
excluded. Compare matching workloads, rather than treating a different viewport's
profiler capture as the baseline.

Thanks to Benedikt Bitterli, Chris Wyman, Matt Pharr, Peter Shirley, Aaron Lefohn
and Wojciech Jarosz, [*Spatiotemporal reservoir resampling for real-time ray tracing
with dynamic direct lighting*, ACM TOG 39(4), 2020](https://doi.org/10.1145/3386569.3392481),
and its [supplemental reservoir-combination algorithms](https://benedikt-bitterli.me/restir/bitterli20restir-supplemental.pdf).
The authored source retains the supplied emitter-sampling attribution to Pharr,
Jakob and Humphreys, PBRT 4e, Appendix A.2. The previous alias baseline adapts
[Appendix A.1, “The Alias Method”](https://pbr-book.org/4ed/Sampling_Algorithms/The_Alias_Method).
The current selector uses FoundationMath's cumulative inversion and retains the
shared emitter stream based on [Appendix A.2, “Reservoir Sampling”](https://pbr-book.org/4ed/Sampling_Algorithms/Reservoir_Sampling).

## When template names are already in use

Every configuration template is owned by the engine, and applying it never asks you
to rename your own sources, programs or settings. An import first uses the
template's own names: sources under its directory (`restir_di/`), programs with its
prefix (`Restir…`) and its Graph settings. Existing copies with identical contents
are shared, so applying the same template twice adds only the new configuration.

When one of those names already holds different content, for example sources from an
earlier editor version of the template or sources you edited, the import uses the
first free numbered copy instead: `restir_di_2/` with `Restir2…` programs, then
`restir_di_3/`, and so on. A Graph setting whose definition differs is kept, and the
import adds `NAME_2` (or the next free number) and uses it in its copied sources; a
visibility varying schema becomes `VisibilityRasterVarying2`. Existing files,
programs, settings, schemas and configurations are never changed, so configurations
built from an earlier copy keep rendering exactly as before. The status bar names
the numbered copy and any renamed settings. Up to 16 copies are tried; when all
differ, the error asks you to delete copies the package no longer uses (**Delete
Subgraph and Library** removes a library with the sources only it uses).

The numbered copy adds programs. When they exceed `budgets.programs`, the picker
offers **Increase and apply** as above. The proposed configuration name in **Apply
Configuration Template** is also free: if `RestirDi` already names a library file,
root node or nonempty configuration, the dialog proposes `RestirDi2`.

Names that describe shared behaviour rather than a copy are not renamed: a shared
ray payload without the fields the template needs, or an unsupported ray scene
interface version, still reports its repair and preserves the draft.

## Use stochastic pairwise MIS for large spatial kernels

Newly created **ReSTIR DI** and **ReSTIR GI** packages provide the **StochasticPairwise**
configuration in its root graph and reusable library. Select this configuration
on the ReSTIR Subgraph (the configuration field is available on the canvas),
then **Compile Shaders** and select the built graph for the viewport. From the CLI,
create the editable package with `--template restir-di` or `--template restir-gi` and build with
`--configuration StochasticPairwise`. Existing copied packages keep their authored
sources; create a fresh package to obtain this configuration.

This implements Hedstrom, Kettunen, Lin, Wyman and Li's
[*Stochastic Pairwise MIS for Unbiased Large-Kernel Reuse in Real-Time*,
Computer Graphics Forum 45(2), 2026](https://doi.org/10.1111/cgf.70391),
equations 16, 18 and 19 and the confidence adjustment in section 4.3, for **direct
lighting from mesh emitters**. It uses common emitter-area coordinates, so shifts
have unit Jacobian. It does not extend the reference path tracer or implement
multi-bounce ReSTIR PT, environment sampling, motion reprojection or temporal reuse.
Fresh initial RIS samples feed this configuration every frame; the existing
Default and Production configurations retain their separate reuse policies.

The configuration uses three ordered scene compute kernels with native ray
queries. Camera misses explicitly clear the appropriate reservoir region,
independently of the configuration's indices in a containing ray sequence.

1. **initial** generates a positive-support reservoir at each nonemissive receiver.
2. **cells** builds one inclusive selection CDF per 8×8 screen tile, using
   `confidence * source target * source UCW`. One invocation owns each tile and
   evaluates each source target once; partial edge tiles use only in-bounds pixels.
3. **shade** excludes the canonical pixel and draws neighbors with replacement.
   Each draw receives its actual `1 / (draw count * selection probability)`
   correction. An independent uniform set of cell pixels estimates the canonical
   MIS weight. Duplicate selections retain their multiplicity. Neighbor confidences
   are scaled by `min(draw count / neighbor count, 1)` before either MIS calculation.
   The selected reservoir's UCW is the streaming weight sum divided by its target,
   without an additional candidate-count division. Final shading traces visibility.

**Graph Settings** exposes `RESTIR_PAIRWISE_SAMPLES` (default 3) and
`RESTIR_PAIRWISE_CANONICAL_SAMPLES` (default 1), each from 1 to 8. The shared setting IDs and ranges are identical in both packages;
together the draws fit GI's 16-query visibility budget. The scalar API itself
does not impose this graph-preset draw limit. These settings
control expensive shifted target evaluations, independently of the tile's up to
63 neighbors. Selection mixes the cached importance CDF with 5% uniform sampling;
this preserves selection support even when tiny positive CDF increments round to
zero. Empty neighbors have zero confidence; empty and single-pixel cells retain
the canonical estimator. Visibility is excluded from the positive target and is
reevaluated for the final sample, so source-side darkness does not remove samples
that can contribute elsewhere.

The immutable cell records occupy a 16-byte-per-pixel tail after the 64-byte
history region in the `history` buffer (80 bytes per pixel total). `reservoir`
remains 64 bytes per pixel. Final reservoir writes touch only the history region;
no invocation overwrites cell data or initial reservoirs that another invocation
reads. The graph orders initial sampling, CDF construction and shading, and
resizes both buffers with RenderSize. Capacity failures are reported before indexing.

This first implementation uses fixed screen tiles. It does **not** implement the
paper's normal/object classification, hashed multimaps or expanding-radius
neighbor-cell search in section 5. Tile boundaries can therefore remain visible
in noise and dissimilar surfaces can increase variance. Scalar CDF scans are
bounded by tile size; only the selected samples need BSDF reevaluation. No
real-time performance improvement is claimed without scene/device measurements.
Unbiasedness refers to the raw direct-light estimator with valid input UCWs and
full emitter proposal support, before display tonemapping and finite precision.

Validation includes an independent CPU enumeration of a finite three-element
integral, and native GPU evaluation of the production MIS helpers and cell sampler
against that integral, with 1, 3 and 8 draws, unequal confidences, zero targets,
sparse cells, canonical exclusion and repeated selections (`[pairwise-reuse]` in
`ludus_renderer_render_tests`). The graph fixture also covers mesh-emitter energy,
undersized storage, resize and scene replacement (`[restir]` in
`ludus_render_graph_ray_tests`). These tests establish the implemented DI scope;
they do not qualify the paper's full path-space implementation.

The GI configuration uses four ordered passes: fresh initial sampling into a
64-byte reservoir, cell construction, stochastic spatial reuse, and the existing
GI shading pass. Its spatial buffer uses 80 bytes per pixel: a 64-byte result
followed by the immutable 16-byte cell record. A valid receiver retains confidence
one even when its initial ray misses; dropping those null proposals would change
the canonical correction. It honors GI's source distribution, target, path-bounce
and spatial-enable settings. Temporal settings and the legacy neighbor-count/M
settings do not control this fresh pairwise configuration.

GI evaluates solid-angle reconnection Jacobians. Both neighbor MIS and canonical
correction use `sourceTarget / abs(forwardJacobian)`; resampling multiplies by the
forward Jacobian. A canonical correction also checks whether the neighbor's
hemisphere and visible first-hit distribution could have proposed that sample.
Each shifted neighbor tests destination visibility before entering the reservoir.
These support checks apply regardless of the legacy `IS_RESTIR_GI_UNBIASED`
setting. `[restir-gi]` compares raw linear accumulation against the independent
GI estimator without reuse; it does not use denoising to establish convergence.
The maximum-draw regression also exercises cosine sampling, the scattered target,
maximum path depth and triangle-edge reconstruction with no latched failures.

### Use the method in custom shaders

The installed SDK exposes the scalar operations independently of any graph:

```slang
#include "stochastic_pairwise_mis.slang"

float proxy = 0;
float mis = 0;
float corrected = 0;
if (TryComputePairwiseShiftedTarget(sourceTarget, forwardJacobian, proxy) == true &&
    TryComputePairwiseNeighborMis(confidence, confidenceSum, canonicalConfidence,
        proxy, destinationTarget, mis) == true &&
    TryComputeStochasticMisWeight(mis, selectionPmf, drawCount, corrected) == true)
{
    // Stream this occurrence using TryComputePairwiseResamplingWeight.
}
```

Compile standalone shaders with the installed `ludus_compile_shader` helper,
which supplies the installed shader include directory. C++ callers include
`<ludus/foundation/math/stochastic_pairwise_mis.hpp>` and link
`Ludus::FoundationMath`. See the [Math API contracts](../modules/foundation/math.md#stochastic-pairwise-mis)
for status and output-preservation behavior. The Shader API panel and completion
also expose these functions in scene compute programs.

Scene compute programs receive both the scalar API and Renderer-owned
`stochastic_reuse.slang` automatically. A custom `IPairwiseCellReader` supplies
immutable inclusive CDF prefixes through `ReadPrefix(absolutePixel)`; it can read
the caller's own bound buffer without adopting the supplied DI/GI record layout.
`GetReuseCellExtent`, `GetReuseCellPixel` and `GetReuseCanonicalSlot` describe the
clipped tile. `ComputeReuseCellMass` recovers prefix differences, and
`SampleReuseCellNeighbor` returns a noncanonical slot plus its mixture PMF.
Supply the sum of recovered noncanonical masses, reserve three disjoint random
dimensions per call and use a separate reservoir coin. `GetGraphPassIndex()` is
the package program index and can change when programs are added or renamed;
use caller-owned stable scope constants for streams that must survive graph edits. Cells need at least two
pixels; single-pixel cells keep only their canonical estimator. The reader's
storage must stay alive and immutable throughout reuse. Custom kernels using
Renderer's scene types can explicitly include `stochastic_reuse.slang` after
those types are declared. Neither helper allocates resources or binds buffers.

## Run the production ReSTIR DI configuration

A newly created `restir-di` package also contains **Production**, in both
`main.lurender.json` and `library.lurender.json`. Select **Production** in the root
configuration picker, or instantiate the library's **Production** configuration
with the same `scene`, `view` and `color` inputs. **Default** still instantiates
`RestirDi`. The configuration-template snippet imports that original configuration;
create a complete package to get both variants. Existing project-owned shader copies
are preserved; the initial-sampling updater above does not install this configuration.

Thanks to Chris Wyman and Alexey Panteleev, [*Rearchitecting Spatiotemporal
Resampling for Production*, High-Performance Graphics 2021](https://doi.org/10.2312/hpg.20211281).
This configuration adapts their sections 5.2, 6.2, 6.4 and 7:

| Pass | Work |
| --- | --- |
| `presample` | Generate 128 light-point pools of 1024 records once per frame, independently of receivers. An 8 × 8 pixel tile shares one randomly chosen pool; each pixel draws its initial candidates uniformly from that pool. |
| `shade` | Trace one primary ray, perform initial RIS, reuse this pixel's and neighbours' previous-frame reservoirs, shade the three candidate groups, and select one reservoir for next frame. |

The light proposal is uniform over emitters and then their triangles, with uniform
area sampling on the selected triangle. Each pool record retains its inverse area
PDF. This deliberately replaces the paper's power proposal; it preserves support
and avoids receiver-dependent emitter scans in the pixel loop. Initial candidates
still use the **Initial candidates** setting. Pool size and tile width are named
shader constants, matching the paper's example values. Pool records occupy a fixed
2 MiB buffer, refreshed every frame, including when the image has fewer pixels than
the number of records.

History occupies 128 bytes per pixel: two banks of 64-byte records. Frame parity
selects the read and write banks, so all spatial reads see the completed previous
frame. Only the owning pixel writes its current-bank record. Scene generation,
extent, layout and the immediately preceding sample index must match. Zeroed,
failed, skipped-frame and resized histories are rejected. Temporal reuse additionally
requires the original exact receiver/view match; there is no motion reprojection.
Spatial reuse retains the original material, normal and world-distance tests, using
random axial neighbours. This is a smaller spatial footprint than the paper's
implementation and can converge more slowly after motion.

| Production-only setting | Default | Range |
| --- | --- | --- |
| Previous-frame spatial taps | 1 | 0–4 |
| Approximate visibility reuse distance (world units) | 0 | 0–1000 |

Decoupled shading evaluates the fresh, temporal and spatial candidate groups even
when the final reservoir coin discards them. Contributions are weighted by the
resampling probabilities: with `Z = sum(M)`, the conditional estimate simplifies
to `sum(f_i × V_i × W_i × M_i) / sum(M_i)`. If multiple spatial taps are requested,
they first form one spatial reservoir, so only its selected sample needs a shadow
ray. Only the fresh candidate's visibility affects resampling weights; temporal
and spatial visibility affect shading alone, avoiding repeated visibility rejection
inside the stored weights (section 7.2).

A valid exact temporal match reuses cached visibility. Spatial visibility is
retested unless the selected source receiver falls within the visibility-distance
threshold. At zero, only an identical world-space receiver can reuse it. Positive
thresholds apply section 7.3's biased quality/cost tradeoff and can leak light or
lose contact shadows; the cached result never changes resampling weights. World
edits invalidate all history, so visibility is never reused across scene generations.
The kernel needs at most two shadow queries plus its primary ray, independently of
the spatial tap count. The pool pass traces none.

This is the paper's **biased DI variant**, including fresh-candidate visibility
reuse. It is not an unbiased reference profile. The scope remains registered mesh
emitters and direct lighting; analytic/environment lights, indirect transport,
motion reprojection and denoising are not added. No paper speedup is claimed for
Ludus. At 1920 × 1080 history alone is 265,420,800 bytes, just below the 256 MiB
per-buffer limit. Larger images must reduce RenderSize scale; an oversized request
preserves the last drawable view.

## Use the built-in Guided ReSTIR FG+ template

Choose **Guided ReSTIR FG+ — photon guiding and caustics** when creating an offscreen
Renderer graph, or insert its configuration from the graph canvas. Its identity is
`guided-restir-fg-plus`, and the reusable configuration is `GuidedRestirFgPlus`.
The installed SDK and editor copy the same canonical sources from
`modules/graphics/renderer/render_graphs/guided_restir_fg_plus/`. CLI creation is:

```bash
ludus render-graph new graphs/Photons --template guided-restir-fg-plus \
  --output offscreen --renderer-static --profiles metal
```

Select `spirv` for Vulkan instead. This is compute-BVH transport on the GPU and
does not require hardware ray queries. Connect `scene`, `view` and `color` when
inserting the configuration into another graph. Accumulate and ToneMap remain
editable nodes outside the library. The new graph defaults to half the view
resolution to keep its storage modest. Changing RenderSize resizes all path and
caustic records together.

The implementation thanks René Kern, Felix Brüll, Jonas Kastning and Thorsten
Grosch, **Guided ReSTIR FG+: Photon Resampling for Large Scenes and Many Lights**,
Eurographics Symposium on Rendering 2026, sections 3–4,
[DOI 10.2312/sr.20261001](https://doi.org/10.2312/sr.20261001).
It is an independent, bounded implementation of their reflective, static-history
subset. It does not reproduce the paper's entire material, motion or performance
profile. The authors' [implementation](https://github.com/TU-Clausthal-Rendering/Guided-ReSTIR-FG-Plus)
provided additional algorithm context; no Falcor implementation code is included.

The ten ordered compute passes are:

| Pass | Operation |
| --- | --- |
| Guide directions | Normalize the previous frame's finalized reservoir contributions and update each light's 4×4 directional histogram with an exponential moving average. |
| Guide lights | Reduce contributions, update light probabilities, reserve a photon for every finite source and construct an integer prefix distribution. |
| Reset map | Clear hash-grid and camera-backprojection heads. |
| Trace photons | Emit mesh, point and spot photons; trace up to four surface events; link diffuse endpoints into the spatial map and visible caustics into pixel lists. |
| Initial paths | Trace a glossy camera prefix, sample a BSDF final gather and select a proxy photon with RIS. A caustic density estimate behind a glossy prefix also competes in this reservoir. |
| Temporal paths | Replay the glossy prefix, reconnect at the diffuse gather endpoint, and merge history using a reconnection Jacobian and binary GRIS balance weights. |
| Spatial paths | Merge one neighboring temporal reservoir with forward and reverse shifts and visibility checks. |
| Caustics | Resample backprojected caustic photons and the previous temporal caustic reservoir. Caustics never enter spatial path reuse. |
| Record guiding | Record the finalized path reservoir's photon contribution; the caustic pass records its own finalized reservoir. |
| Shade | Sum emission, MIS direct lighting, the path reservoir estimate and backprojected caustics in raw linear RGB. |

Every pass declares its writable Buffer dependencies. A later pass sees complete
photon records and linked lists; reservoir readers never read a concurrently
written neighbor. Both photon and path records preserve the original emission UV,
source random key, light/cell identity and flux scale. The density estimate sums
`BSDF × photon flux / (pi × radius²)` before RIS selects its proxy. Hash collisions
are filtered by the original grid cell before the distance/normal test, so they
never count a photon twice.

Guiding follows Algorithm 1 with smaller directional maps and a serial bounded
light-prefix reduction instead of a mipmapped quadtree. Each light's integer
quotas can leave uniform-direction leftovers. This implementation evaluates their
combined mixture density for **both** guided and leftover samples: a cell with
`n` guided photons and `r` uniform leftovers uses flux scale `1 / (16*n + r)`.
This preserves emitted energy even when floor rounding leaves a remainder.
Contributions are discretized with factor 255 and capped at 255 per reservoir;
two reservoirs per pixel cannot overflow the unsigned histogram sum at the
admitted pixel count. Clipping changes the proposal, whose actual density is
still accounted for in photon flux.

Graph Settings, available in Properties and the canvas menu, expose photon count
and depth, glossy camera-prefix depth, gather radius in World units, glossy
roughness threshold, guiding EMA, confidence limit, and independent guiding,
temporal and spatial switches. Direct light uses NEE plus a BSDF sample with
power MIS. **Radiance output** selects combined (0), emission and direct (1),
final gather (2), directly visible caustics (3), or caustics after a glossy
camera bounce (4). The fourth diagnostic component exports the part of final
gather selected from caustic-density candidates. Selection happens in the
production Shade callback after transport. Read its linear accumulation for
numerical comparison. The normal color export applies ToneMap.

The photon pool is 64 MiB. Three path buffers use 192 bytes per render pixel each;
the double-buffered caustic history uses 256 bytes, for 832 bytes per pixel in
addition to the pool and renderer scene/film resources. A 320×240 render therefore
uses about 125 MiB for these five buffers. The pool admits up to 32,768 light
records, 65,536 photon paths, four stored endpoints per path and 2,097,152 pixel
heads. The shared per-buffer byte ceiling can reject a smaller image first.
Requested photon paths are clamped to render pixels and increased to at least one
per finite light. If there are fewer render pixels than finite lights, the shader
reports `PhotonCapacity`: increase RenderSize or reduce the finite source count.
A shortened pool reports the same repair. Per-pixel storage failures name the
ordinary storage-size repair; no photons are silently dropped on overflow.
The ordered ray/scene-compute ceiling is 12 invocations per configuration,
which admits all ten passes with headroom. Renderer job slots derive from that
ceiling for current, candidate, idle and retiring generations. The RHI's default
per-kind record ceiling is 128, admitting the current and replacement ten-pass
generations together. A World edit can therefore prepare a replacement while
the last view remains drawable. The package callback ceiling is 16,
matching the overall plan pass ceiling, with four
selector bits below the camera-history epoch. Older eight-callback packages
remain admissible; rebuild shader packages with the matching SDK.

The following limits are deliberate and visible:

- Perspective cameras only. Orthographic views report `PhotonCamera` and suggest
  a perspective camera or another graph.
- Reflection only: diffuse, metallic/roughness and isotropic conductors use the
  existing scene BSDFs. Coated diffuse reports the material-profile repair.
  Dielectrics shade through their legacy opaque fields; external transmission and
  glass caustics are unavailable to this graph. Photon continuation in
  `photons.slang` and camera continuation in `path.slang` share
  `TrySampleFgBsdf`, which uses the reflection BSDF, shading cosine and
  proposal density. This profile has no importance correction for tilted
  shading normals. See the [adjoint scattering conventions](../architecture/renderer-systems.md#adjoint-scattering-conventions)
  for the transport contract a future light-side implementation would need.
  Low-roughness conductors use random replay. Other surfaces reconnect.
- Indirect photons originate from finite mesh, point and spot sources. Environment
  and directional sources contribute through direct lighting and terminal camera
  emission, not through indirect photon transport.
- Camera rays use pixel centers. Camera/World edits and resize restart the sampling
  epoch, histograms and reservoirs. There are no motion vectors, moving-geometry
  photon replay, cross-camera splats or motion-history confidence interpolation.
  Static reprojection reduces caustic confidence interpolation to the same pixel's
  confidence, independent of the number of backprojected photons.
- The gather radius is fixed and the transport depth is bounded. The output is a
  biased photon-density approximation, not an unbiased or consistent full rendering
  equation solver. No denoiser or temporal reconstruction establishes parity.
- Global-map construction, spatial reuse and guiding require a whole-image dispatch.
  Keep ray tile count at one. A row-band dispatch reports `PhotonDispatch` and
  suggests reducing capture resolution or selecting another graph; it cannot
  publish a partial photon map as a correct whole-image estimate.
- The hash grid and 4×4 atlas are correctness-oriented bounds. Million-photon,
  large-scene performance, animated glass and the paper's quality/speed claims
  require separate qualification; a populated viewport alone establishes none of them.

The independent CPU oracle in `guided_fg_oracle.cpp` traces reflection paths with
CPU reference BSDFs and brute-force triangle intersections, then performs disc
photon density estimates. CPU tests cover diffuse flux, glossy-to-diffuse caustic
classification, empty/support rejection, guiding energy conservation and reversible
reconnection. The GPU parity test executes the template's own core functions for
flux density, reconnection, balance weights and backprojection against float64
checks. Graph execution tests compare raw linear emission with CPU intersection,
exercise all ten callbacks and scene-history reset, and compare guided/reused image
means with independent sampling. A 64-frame test splits one point source into 64
coincident, equal-total-intensity sources and checks raw linear image means within
15%, exercising per-light quota normalization.

The `[guided-fg][template]` image case reads
`tests/scenes/reflective_caustics/reflective-caustics.luscene.json`. Import this
source into a World to use its authored camera, finite one-sided emitter,
diffuse panel, finite glossy reflector, isolated receiver strip and shielded
receiver. The image comparison uses 24×16 pixels, a 0.25 m disk, two photon
events, zero glossy camera-prefix events and 32 complete samples per seed
(1, 17 and 43). Each frame launches 384 uniform photon paths. Guiding and both
forms of reuse are off. The CPU traces triangles independently and sums the
disk estimate and the visible-caustic splats separately. The GPU reads the
production Shade accumulation. The receiver crop uses columns [6, 17) and
rows [4, 12), and the blocked control uses column 20 and rows [7, 9), in
top-left pixel coordinates. Directly visible caustics use a perspective pixel
splat. The gather radius controls the final gather and caustics behind a
glossy camera prefix.

The frozen guide math test uses 53 paths in each schedule. The skewed histogram
allocates 50 guided paths and leaves three uniform paths. It checks the assigned
cell and flux of every path, probes the leftover weight in every cell, and
integrates the combined proposal's power in each cell. A zero-score cell still
has support. The analytic edge test uses uniform unit incident flux on a
half-plane. It checks the disk's expected edge response and exposes leakage
to a disconnected parallel probe inside the plane tolerance. The no-reuse
image fixture uses the same scene source as the Editor capture below.

A Metal run on Apple M5 completed all 32 samples per pixel for each component.
These are linear red-channel crop means. The paired standard error is computed
from the three GPU-minus-CPU differences.

| Component | CPU mean | Metal mean | Paired standard error |
| --- | ---: | ---: | ---: |
| Final gather | 0.00046985 | 0.00049891 | 0.00003733 |
| Directly visible caustics, uniform | 0.00388400 | 0.00380145 | 0.00014964 |
| Directly visible caustics, frozen guide | 0.00497193 | 0.00476042 | 0.00074978 |

The CPU retained 4,479, 4,476 and 4,424 diffuse photon records out of 12,288
launched paths per seed. It projected 198, 180 and 184 visible-caustic records,
respectively. Under the frozen histogram each frame assigns 376 paths to
cells and leaves eight uniform paths. Cell 14 has zero input weight. Across
the three seeds that cell emitted 43, 53 and 56 paths and contributed 4, 6 and
8 visible caustic samples in the CPU record. The standalone installed SDK
read the cooked World and returned a seed-1 visible-caustic crop mean of
0.00386326, with all 384 pixels completed and zero failures. The blocked
crop returned zero in both hosts. For seed 1, graph setup took 7.20 s for final gather and 8.07 s for visible caustics. The first
32-frame captures took 1.45 s and 1.41 s, respectively. The five photon and
reservoir buffers for this extent occupy 64 MiB plus 312 KiB of logical storage
per live graph. This figure excludes scene, film, and backend allocations.

To capture the saved World, run the Editor's hidden `[.guided-fg-world]` case
with `LUDUS_FG_WORLD_PACKAGE` set to the native no-reuse visible-caustic
`.lurgrt`, `LUDUS_FG_WORLD_PATH` set to the saved World, and
`LUDUS_FG_WORLD_OUTPUT` set to a fresh directory. The test opens the saved
World and exports its resident scene, then records the graph capture and a pair
of 4,096-sample RT1 captures at four scattering events.
The paired CPU and Metal RT1 captures returned a red-channel indirect crop
mean of 0.00531172 with 4,096 completed samples per pixel. The RT1 indirect
channel combines later-surface paths. Treat the comparison with the photon
channels as a transport comparison. The independent CPU photon estimates
check the actual disk and splat estimators. The Editor and installed-SDK
graph captures used identical cooked scene bytes. Their raw caustic outputs
differed by at most 2.10 × 10⁻⁹ in any channel.

### Glossy camera parity and physical receiver edge

The glossy-camera regression uses the same reflective-caustics World. Its
24×16 perspective view looks from `(-3, 1.1, 1.9)` toward `(0.92, -0.25, 0.53)`
with a 0.17 rad vertical field of view. The camera samples one finite glossy
event and the photons trace two events. Each frame launches 384 photon paths.
The 0.25 m gather disk uses uniform emission with guiding and both forms of
reuse off. The CPU traces the glossy bounce independently and evaluates the
fixed-radius caustic density through its sampled BSDF throughput. Metal runs all
ten production graph passes and reads component 4 from the raw accumulation.

The installed SDK on Apple M5 captured the same cooked World bytes at three
budgets for seeds 1, 17 and 43. Every pixel completed and all pass failure
counters were zero. All three RGB channels met the paired tolerance at each
budget. The tolerance is five paired standard errors plus 3% of the CPU mean
for projections and gather-boundary differences. The table shows the red
channel and the paired standard error across seeds.

| Samples per pixel | Launched paths per seed | CPU image mean | Metal image mean | Paired standard error |
| ---: | ---: | ---: | ---: | ---: |
| 32 | 12,288 | 0.00113276 | 0.00116721 | 0.00004916 |
| 128 | 49,152 | 0.00114900 | 0.00111945 | 0.00006107 |
| 512 | 196,608 | 0.00113887 | 0.00112590 | 0.00002776 |

At 128 samples the regression also compares red means in pixels where the
CPU path landed on the disconnected strip in at least one eighth of samples
and at least half of reflected receiver hits. The region contains 6–7 pixels
per seed and its red means are 0.00091173 on CPU and 0.00073361 on Metal, with a
paired standard error of 0.00018846. At 512 samples the CPU retained 2,989,
2,931 and 2,934 caustic records and counted 2,161, 2,199 and 2,096 camera samples
reaching the strip through the reflector. In the repeated SDK capture, setup
took 7.40 s and seed 1 took 23.85 s across the three capture intervals through
512 samples, including readbacks. The five photon and reservoir buffers used
64 MiB plus 312 KiB of logical storage. Peak reported logical graph storage was
72,143,260 bytes across resources.

The native Metal Editor also captured component 4 using a copy of the saved
World with the glossy camera pose. The installed SDK used the Editor's cooked
scene export. Both completed 32 samples per pixel with zero failures.
Their raw captures differed by at most 2.43 × 10⁻⁸ in any pixel channel.
The Editor's separate depth-four RT1 indirect crop was 0.02059681 on both CPU
and Metal at 4,096 completed samples per pixel. That crop includes other
indirect paths alongside the glossy caustics.

The world-space sweep evaluates the same CPU disk at eight column centers across
the strip's X span and at 40 main-receiver and eight disconnected-strip row
centers. It measures the photon kernel before the glossy camera lobe. Distances
are relative to the main receiver's physical edge. The disconnected strip is
0.02 m beyond that edge and 0.015 m off its plane. Cross-surface excess is the
strip mean contributed by photons recorded on another receiver, measured from
the same photon draws. The independent radius-free reference bins emitted
caustic flux on its hit surfaces over 9,437,184 paths from seeds 701, 1701 and
2701. Patch width is the distance between the 10% and 90% quantiles of main
receiver area-integrated red radiance in the sampled band.

| Samples per pixel | Main area-integrated red | Patch width (m) | Strip mean red | Strip cross-surface excess |
| ---: | ---: | ---: | ---: | ---: |
| 32 | 0.00137163 | 0.67575 | 0.00165761 | 0.00100747 |
| 128 | 0.00128614 | 0.71312 | 0.00198567 | 0.00105340 |
| 512 | 0.00133412 | 0.71377 | 0.00190655 | 0.00098551 |
| Radius-free reference | 0.00130441 | 0.67583 | 0.00321163 | 0 |

At 512 samples, the three-seed standard errors for patch width and strip excess
were 0.01155 m and 0.00006251. The disk broadened the measured patch by about
0.038 m relative to the radius-free profile. It also admitted foreign photons
on the strip while smoothing the strip's own caustic. The strip's net red mean
was 0.00131 below the radius-free result even with the foreign contribution.

Run the renderer test named
`Guided FG matches the CPU disk estimate for caustics seen through a glossy reflector`
for the 128-sample regression. Run `ludus_render_graph_ray_tests '[.guided-fg-edge-profile]' -s`
to print the physical rows for the three budgets and the radius-free reference.

## Use the built-in ReSTIR GI template

The **ReSTIR GI — path resampling for indirect lighting** template (`restir-gi`)
implements Yaobin Ouyang, Shiqiu Liu, Markus Kettunen, Matt Pharr and Jacopo
Pantaleoni, [*ReSTIR GI: Path Resampling for Real-Time Path Tracing*, Computer
Graphics Forum 40(8), High-Performance Graphics 2021, pp. 17–29](https://doi.org/10.1111/cgf.14378).
Every pixel traces one indirect sample point per frame and path traces the light
that point scatters back. Reservoirs then share good sample points across frames and
nearby pixels. Create it from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Indirect --template restir-gi --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. Every pass issues native ray queries, so the template
requires native ray tracing; a `wgsl`-only package is rejected with a `Capability`
diagnostic. **Apply Configuration Template...** and Quick Add also offer the
`RestirGi` configuration, with `scene`, `view` and `color` inputs and a required
`color` output. Imported programs have `RestirGi`-prefixed IDs and sources under
`restir_gi/main_shaders/`. Import raises the shared ray technique's budgets to five
surface and sixteen visibility queries per invocation. The root graph accumulates
and tone maps the shaded color; remove its **Accumulate** node to see each frame's
real-time estimate instead.

The **Default** configuration's four scene compute passes map onto the paper's workflow (its Figure 4). Each pass
traces its pixel's camera ray to the same visible point. Three **Buffer** nodes,
sized from the color target through a texture-derived **RenderSize**, hold the
paper's three image-sized buffers:

| Pipeline node | Function | Buffer ports | Work |
| --- | --- | --- | --- |
| `initial` | `GenerateInitialSample` in `initial.slang` | `samples` | Algorithm 2: sample a direction, trace the sample point, estimate its outgoing radiance |
| `temporal` | `ResampleTemporal` in `temporal.slang` | `samples`, `temporalReservoirs` | Algorithm 3: merge the initial sample into the pixel's temporal reservoir |
| `spatial` | `ResampleSpatial` in `spatial.slang` | `temporalReservoirs`, `spatialReservoirs` | Algorithm 4: merge similar neighbours' temporal reservoirs into the pixel's spatial reservoir |
| `shade` | `ShadeRestirGi` in `shade.slang` | `spatialReservoirs` | Emission, direct lighting and the RIS estimate of indirect lighting |

`samples` stores 32 bytes per pixel (the sample point's triangle and barycentrics,
its radiance, the source PDF and the frame). Each reservoir stores 64 bytes per
pixel: the sample, `W`, `M`, the visible point's triangle and barycentrics, the
scene generation and the extent. At 1920 × 1080 the three buffers take 332 MB.
Positions and normals are rebuilt from the stored triangles with `GetSurfaceHit`,
so neither buffer quantizes them. Every pass reads only records that earlier passes
finished, and writes only its own pixel's record, so no pass races another and no
reservoir is double-buffered. A pass that fails stores its failure reason in its
record; later passes report that reason instead of hiding it.

The sample point's radiance `L_o` is reflected light only: next-event estimation at
the sample point, plus `RESTIR_GI_PATH_BOUNCES` further BSDF-sampled vertices, each
with next-event estimation combined by the power heuristic (section 4.1, Figure 5).
Emission at the sample point and sample rays that reach the environment are left
out, because the shade pass estimates direct lighting at the visible point with
light and BSDF sampling, as the [MIS template](#compare-light-and-bsdf-sampling-with-mis)
does. Resampling follows the paper:

- **Target function.** The luminance of `L_o` (Equation 10), or of
  `L_o · f · cos` (Equation 9) with the scattered-target setting. The target is zero
  where the sample point lies below the visible point's hemisphere.
- **Reconnection Jacobian.** A sample reused at another visible point is weighted by
  `|J| = (|cos φ_r| / |cos φ_q|) · (‖x_q − x_s‖² / ‖x_r − x_s‖²)` (Equation 11).
- **Spatial reuse.** Neighbours are chosen uniformly in a disk of 10% of the image's
  larger dimension, halved after each neighbour that provides no sample, down to
  3 pixels. They must pass the similarity test: normals within 25° and depths within
  5%. Spatial reservoirs with fewer than half their sample limit use the sparse
  neighbour count (section 5).
- **Unbiased reuse.** A neighbour's sample is merged only if it is visible from this
  visible point (Algorithm 4, lines 12–13). The count `Z` then keeps only the `M`
  of candidates whose own visible points could have proposed the selected sample:
  above their hemisphere and visible (lines 16–19). The biased variant traces none
  of these rays and normalizes by every merged `M`.

| Setting | Default | Range |
| --- | --- | --- |
| Initial sample directions (0 uniform hemisphere, 1 cosine-weighted) | 0 | 0–1 |
| Target includes BSDF and cosine (Equation 9) | Disabled | Enabled/disabled |
| Path bounces after the sample point | 1 | 0–2 |
| Temporal reuse | Enabled | Enabled/disabled |
| Temporal reservoir sample limit (M) | 30 | 1–1000 |
| Spatial reuse | Enabled | Enabled/disabled |
| Spatial reservoir sample limit (M) | 500 | 1–10000 |
| Spatial neighbours | 3 | 0–7 |
| Spatial neighbours below half the sample limit | 7 | 0–7 |
| Unbiased reuse (visibility rays) | Enabled | Enabled/disabled |

The defaults are the paper's: uniform hemisphere sampling and Equation 10, which
section 6 found more stable, and `M` limits of 30 and 500. One path bounce gives
two-bounce global illumination. The settings are compile-time constants like the
[ReSTIR DI settings](#use-the-built-in-restir-di-template), so a change rebuilds the
shaders and starts with empty reservoirs.

Departures from the paper, also listed in `reservoir.slang`:

- Algorithm 4 writes `p̂′ = p̂ / |J|`, while section 4.2 divides the source PDF by
  `|J|`. The template multiplies the resampling weight by `|J|`, which is what
  dividing the PDF means, and which makes reuse agree with the estimator without
  reuse (below).
- There are no motion vectors. Temporal history is the same pixel's reservoir. It is
  kept when its visible point passes the similarity test, and shifted to this frame's
  visible point with the Jacobian, a visibility ray and the count `Z`. With a still
  camera the visible points are identical and none of these change the weight.
- The paper uses 9 neighbours while a spatial reservoir is sparse. The template
  allows 7: with two visibility rays per neighbour and two for the previous spatial
  reservoir, that fills the interface's limit of 16 visibility queries.
- Spatial reuse also merges the pixel's own temporal reservoir, so fresh samples
  reach the spatial reservoir when no neighbour is similar. Spatial reservoirs never
  reuse other spatial reservoirs (the paper's Figure 10): that would read records
  that the same pass writes.
- Sample points are assumed Lambertian when reused elsewhere, as in the paper's
  implementation (section 5). Directions are sampled around the interpolated vertex
  normal; normal maps change the BSDF evaluation only.
- The scene is static within a scene generation. A World edit starts a new
  generation, which empties every reservoir, so the periodic sample validation of
  section 4.3 is not implemented. Multi-bounce paths run in every pixel rather than
  in a quarter of the tiles.

The root and library also offer **Production**, adapting Wyman and Panteleev's
[2021 production ReSTIR paper](https://doi.org/10.2312/hpg.20211281), sections 6.2
and 7.1, to this GI estimator. **Default** and the imported `RestirGi` snippet
retain the four-pass implementation above. A complete new package includes both
configurations; existing project-owned copies are not replaced.

Production runs one scene compute pass: it traces the visible point, generates the
fresh path sample locally, merges this pixel's previous reservoir and one
previous-frame disk neighbour, shades their contributions, and writes one new
reservoir. The initial source distribution and path estimator are shared with the
Default configuration; fresh samples remain local rather than passing through an
intermediate buffer or depending on another pass's sample counter. No current-frame
neighbour result is read and no second camera ray is needed. One 128-byte-per-pixel
history buffer holds two 64-byte banks, selected by frame parity. Reads require
the immediately preceding sample index and matching scene generation, extent and
layout. Every invocation writes its own record in the other bank. Each borrowed
history's `M` is bounded by the temporal limit; the result uses the spatial limit.
The separate spatial-neighbour-count settings apply to Default; Production uses
one tap, as recommended by section 6.4 of the production paper. Temporal/spatial
enable switches, source distribution, target, bounce count and sample limits apply
to both. Path sampling, reservoir coins, neighbour selection and direct lighting
use disjoint addressed random dimensions within the fused pass.

GI retains its reconnection Jacobian and support tests. In unbiased mode it computes
a separate visibility-dependent `Z_i` for **each shaded candidate**, including
zero-weight source reservoirs where their receivers could generate that candidate.
The candidate contribution is `f_i × w_i / (Z_i × target_i)`, where
`w_i = target_i × |J_i| × W_i × M_i`. This is the conditional expectation of the
same reservoir-selection estimator; the selected candidate's `Z_i` also finalizes
the reservoir forwarded to the next frame. Replacing every `Z_i` by `sum(M)` would
incorrectly transfer the biased DI shortcut. The existing **Unbiased reuse** setting
still controls the explicit biased GI alternative.

Global light pools do not replace GI's receiver-dependent path samples. Approximate
DI visibility reuse is not applied to GI's reconnection or normalization queries;
those queries preserve the existing unbiased-mode contract. The shade kernel fits
within five surface/sixteen visibility query budgets: at the maximum two path
bounces it traces the primary ray, the sample-point ray, two continuations and the
visible point's direct-light BSDF ray. The maximum-bounce cosine-source/scattered-
target profile is also covered by a GPU regression. Direct lighting,
scene-generation invalidation and the Lambertian sample-point approximation are
unchanged. No GI speedup or production-paper DI equivalence is claimed.

Evidence, on an Apple M5 GPU with Metal, in a diffuse Cornell box at 96 × 64 lit only
by its ceiling light (`[restir-gi]` in `ludus_render_graph_ray_tests`):

- **Unbiased.** After 256 frames, the image mean with temporal and spatial reuse
  (0.285, 0.286, 0.241) agrees within 0.3% with the template's own estimator without
  reuse (0.285, 0.287, 0.241), which keeps each pixel's initial sample with weight
  `1 / p_q`. The Veach and Guibas template's direct lighting alone reads 0.204, so
  indirect lighting adds about 40% that both estimators share.
- **Less error.** After 32 frames of resampling, one frame with reuse has 2.5 times
  less mean squared error than one frame without it (0.0064 against 0.0161), against
  an independently seeded 2048-frame image. Both frames carry the same direct
  lighting noise, so the indirect gain alone is larger.
- **Biased reuse** renders failure-free; in the closed box, where every wall sees
  most others, its mean stays within 0.1% of the unbiased one.

Vulkan has not been run for this template. See the canonical
[package](../../modules/graphics/renderer/render_graphs/restir_gi/main.lurender.json).

Thanks also to Benedikt Bitterli, Chris Wyman, Matt Pharr, Peter Shirley, Aaron
Lefohn and Wojciech Jarosz for the reservoir algorithms the paper builds on, to
Eric Veach and Leonidas J. Guibas for the power heuristic, and to Tom Duff, James
Burgess, Per Christensen, Christophe Hery, Andrew Kensler, Max Liani and Ryusuke
Villemin, [*Building an Orthonormal Basis, Revisited*, JCGT 6(1), 2017](https://jcgt.org/published/0006/01/01/),
for the tangent frame of the hemisphere samples.

## Use the conditional ReSTIR template

Choose **Conditional ReSTIR — suffix path tracing** in New Render Graph, canvas
Quick Add, or Apply Configuration Template. The CLI and installed SDK expose the
same editable package:

```bash
ludus render-graph new graphs/Conditional --template conditional-restir --output offscreen \
  --renderer-static --profiles metal
```

Use `spirv` for Vulkan. The `ConditionalRestir` configuration takes `scene`, `view`
and `color`, and outputs `color`. Four scene compute passes generate fresh suffix
proposals, merge temporal history, merge spatial neighbours, and shade. Each of
the three render-sized buffers holds one 96-byte record per pixel; accumulation
and tone mapping happen after shading. Native ray queries are required. At
1920 × 1080 the three suffix buffers use about 597 MB, excluding scene and image storage.

This implements variable-length Suffix ReSTIR PT using Markus Kettunen, Daqi Lin,
Ravi Ramamoorthi, Thomas Bashford-Rogers and Chris Wyman's [*Conditional Resampled
Importance Sampling and ReSTIR*, SIGGRAPH Asia 2023, sections 4–7, Equations 12–17
and 22](https://doi.org/10.1145/3610548.3618245). Thanks to the authors for conditional
unbiased contribution weights and independent final-gather prefixes. This version
uses a common marked surface-area domain, rather than their prototype's
view-conditioned BSDF proposal and hybrid shift. A suffix stores either an
emissive mesh endpoint or a scattering point, its first outgoing direction, and
a cached multi-bounce transport coefficient. The first suffix BSDF is deliberately
excluded from that coefficient: both BSDFs on the gather connection must be
evaluated for the new incoming direction. Glossy and coated receivers therefore
do not reuse radiance evaluated for a different view.

The declared integral is primary emission plus mesh-emitter reflection paths with
one through `1 + CRIS_PREFIX_BOUNCES + CRIS_SUFFIX_BOUNCES` scattering vertices.
This is a finite-depth path-tracing integral, not an infinite-series estimator.
The default admits five scattering vertices. Set `CRIS_SUFFIX_BOUNCES` to zero
for the former endpoint specialization; additionally set `CRIS_PREFIX_BOUNCES`
to zero for direct mesh lighting alone. With a delayed prefix, primary direct
lighting and secondary-prefix gathering own disjoint scattering orders.

The initial pass draws a supporting camera prefix, optionally ending at a
BSDF-sampled secondary surface, independently of suffix generation. It then draws
a suffix scattering count uniformly from zero through `CRIS_SUFFIX_BOUNCES`:

- Zero selects an emissive endpoint using uniform emitter, triangle and area
  proposals, with `CRIS_INITIAL_CANDIDATES` internal RIS candidates.
- Positive counts select the first suffix point uniformly among all scene triangles
  and in its area. A one-vertex scattering tail uses terminal next-event estimation
  (NEE). Longer tails draw the first outgoing direction uniformly on the sphere,
  trace later edges with the material's BSDF, and terminate with mesh-light NEE.
  Each tail represents exactly its sampled length. Intermediate emitter hits do
  not add emission, because the length's terminal NEE already owns that contribution.

The cached coefficient contains the outgoing cosine, proposal reciprocals, later
BSDF transport weights and terminal visibility. Coatings retain the walk's returned
weight instead of reconstructing it from a new BSDF evaluation. Independent material
random events are used at successive vertices and at both gather BSDFs. No tail
is retraced in temporal reuse, spatial reuse or final gathering.

The initial area weight is multiplied by the reciprocal length probability.
Internal endpoint RIS produces **one** canonical mixture sample: its published
confidence is one regardless of the sampled length. Giving shorter paths a larger
confidence because they used more internal endpoint candidates would bias later
confidence-weighted reuse.

All prefixes share the complete marked suffix domain. The target combines a prefix-independent
intrinsic coefficient luminance with unshadowed connection luminance:
`intrinsic × (1 + connection / (intrinsic + connection))`, where `intrinsic` has
a positive floor. Retargeting any fixed suffix between prefixes therefore changes
its target by at most a factor of two, including missed supporting prefixes.
This regularizes sample selection; final radiance and contribution weights are
never clamped. Zero-radiance tails retain positive proposal support. Coatings use
a base-lobe selection surrogate; final shading uses the layered BSDF. No source-side visibility or hemisphere
rejection removes area support. The identity shift in this common domain has
Jacobian one. A source reservoir contributes `target_here × W_source × M_source`;
the final weight is `sum / (M_total × selected_target_here)`, finalized before
confidence is capped. Constant confidence shares partition unity, so this proposal
does not need the support-dependent canonical MIS correction required by the
paper's BSDF-conditioned reconnection domains. Fresh canonical suffixes are still
injected every frame. Tail occlusion and ordinary BSDF rejection are zero-valued
marked outcomes, not discarded proposal domains.

The shade pass draws a new integration prefix from a separate addressed random
scope, tests the connection visibility, and multiplies the stored conditional area
weight by the integration prefix's transport weight (Equation 22). Neither the
integration prefix nor its throughput participates in suffix selection.

Graph settings are available from the canvas's node Details as well as Properties:

| Setting | Default | Meaning |
| --- | --- | --- |
| `CRIS_PREFIX_BOUNCES` | 1 | Delay the gather by one BSDF-sampled edge; zero gathers at the primary surface. |
| `CRIS_SUFFIX_BOUNCES` | 3 | Maximum scattering vertices in a cached suffix, 0–7; zero stores emissive endpoints only. |
| `CRIS_INITIAL_CANDIDATES` | 8 | Internal endpoint RIS candidates when the sampled suffix count is zero, 1–32. |
| `IS_CRIS_TEMPORAL_ENABLED` | true | Merge the preceding frame's conditional reservoir. |
| `IS_CRIS_SPATIAL_ENABLED` | true | Merge completed neighbours' temporal reservoirs. |
| `CRIS_HISTORY_LIMIT` | 30 | Cap represented confidence after finalization, 1–1000. |
| `CRIS_SPATIAL_NEIGHBORS` | 3 | Screen-space neighbour attempts, 0–7, within an eight-pixel radius. |

History validates its layout, both configured depths, scene generation, extent and
preceding frame. Spatial reads use the completed temporal buffer with separate
output storage. Failed records carry their original diagnostic to later passes.
The initial pass budgets eight surface queries: camera, optional prefix edge and
up to six cached-tail continuation queries. Shading needs at most two surface and
two visibility queries. Arbitrary sampled lengths are supported within this native
query bound; longer configured paths require a continuation-dispatch implementation.

Hybrid shifts, prefix resampling, motion reprojection and world-space nearest-neighbour
gathers are not implemented. Analytic lights and environment illumination remain
outside this mesh-light integral; the environment is displayed only when the primary
camera ray misses. The primary surface lies past any smooth glass the camera sees
through (`FollowSpecularChain`), and suffix continuations refract through glass,
but a smooth-glass reconnection or terminal vertex contributes nothing, because
reconnection and terminal next-event estimation cannot reach a delta lobe; glass
caustics are therefore absent. Uniform area and sphere proposals preserve support but can have high variance,
especially for narrow glossy lobes, nearby coplanar geometry and long paths. This
implementation makes no performance or variance-improvement claim.

The `[conditional-restir]` GPU regressions compare raw linear RGB against the
independent CPU path tracer using matched center rays and scattering counts of
one, two, four, five and nine. The CPU uses emitter-power proposals and BSDF/light
MIS; it shares neither reservoirs nor tail weights with the GPU. Both reuse-disabled
and reused GPU configurations are exercised, with no denoising. Coated-material
and scene-replacement cases are included. Validation uses Apple M5 Metal on
macOS 26.6 with Clang 23.1.3. The CPU oracle uses 128 samples per pixel; GPU
comparisons use 2,048 frames for the default/direct modes and 4,096 for depth and
material cases. Per-channel image means must agree within 5%; subtracting the
independent direct result isolates indirect energy with a 10% tolerance. An
emission-only case agrees within 0.001% over two GPU frames. These statistical
checks qualify this mesh-light profile on Metal; Vulkan execution and full batch
qualification remain separate. Template tests cover installed SDK relocation,
capability rejection, preserved destinations, editor creation, canvas configuration
import, shader closure, settings and the maximum query-budget contract.

## Use the simple triangle-loop template

Choose **New Render Graph → Template → Simple compute ray tracing — triangle loop**,
or create its editable sources with:

```bash
ludus render-graph new graphs/SimpleRays --template simple-compute-ray-tracing --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. **Apply Configuration Template** and canvas Quick Add
also offer the `SimpleComputeRayTracing` snippet, with `scene`, `view` and `color`
inputs and a `color` output. Its only node is a **ComputePipeline**. The standalone
graph connects **Scene + Camera + Target → SimpleComputeRayTracing → ToneMap → Export**;
RenderSize controls the Target resolution. No hit buffer or accumulation is needed.

Open `main_shaders/trace.lusl` to edit the algorithm (after snippet insertion it
lives under `simple_compute_ray_tracing/main_shaders/`, with program ID
`SimpleComputeRayTrace`). One invocation handles one pixel:

```text
make a camera ray through the pixel center
for every World triangle:
    test the ray against the triangle
    keep the closest intersection within the ray interval
if a surface was found:
    reconstruct its material and return base color + emission
otherwise:
    return the authored environment
```

The renderer already flattens primitive instances into world-space triangles for
`GetTriangle`, so this visits every instance without a second primitive loop.
`TryIntersectTriangle` implements the two-sided barycentric test from Tomas Möller
and Ben Trumbore, *Fast, Minimum Storage Ray-Triangle Intersection*, Journal of
Graphics Tools 2(1), 1997, pp. 21–28, section 2
([paper](https://doi.org/10.1080/10867651.1997.10487468)). It rejects degenerate and
nearly parallel triangles using a relative determinant tolerance. This simple test
does not promise watertight shared edges. Each accepted hit shortens the ray's
maximum distance, so triangle order cannot cause a farther hit to overwrite it;
equal-distance ties keep the first triangle.

This is an educational unlit material preview. It does not evaluate scene lights,
shadow rays, reflections, indirect bounces or antialiasing. Add light sampling and
a second triangle loop at the shading comment to extend it with shadows. Work is
linear in the triangle count for every pixel; start with a small scene/resolution.
The kernel makes no `TraceClosest` or visibility query, although the scene ABI
still reserves its minimum one-surface-query budget. The existing runtime still
prepares native ray resources and requires a supported Metal/Vulkan ray device;
the template does not enable browser execution or ray-incapable GPUs. The generated
wrapper retains the fixed native-scene binding in its ABI liveness branch
(`Dimensions.z == 0`); graph jobs always set that field to one, so valid pixel
launches execute only the authored triangle loop.

## Use the compute ray-tracing template

The **Compute ray tracing — primary hits + direct lighting** template
(`compute-ray-tracing`) splits a first-hit direct-lighting renderer into two
[scene compute passes](#author-scene-compute-passes): one finds each pixel's primary
hit and records it in a buffer, the next reads that record and shades it. Create a
whole package from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/ComputeLighting --template compute-ray-tracing --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. To add it to an open graph, choose **Apply
Configuration Template... → Compute ray tracing — primary hits + direct lighting**
(also in Quick Add). It inserts the `ComputeRayTracing` configuration with the same
`scene: Scene`, `view: View` and `color: ColorTexture` inputs and `color` output as
the [ReSTIR DI configuration](#use-the-built-in-restir-di-template), and the same
rules for libraries, the root canvas, undo and Save. The package requires a native
Metal or Vulkan profile.

Both pipeline nodes expose a `Traversal` [public option](render-graph-authoring.md#expose-finite-choices-on-reusable-nodes)
on `invocation.traversal`, with `NativeQuery`, `ComputeBvh` and `TriangleLoop`
allowed and `NativeQuery` the default. The library configuration forwards them as
`PrimaryTraversal` and `ShadeTraversal`. The main graph's `Default` configuration
uses native ray queries; its `ComputeBvh` configuration sets both overrides to
`ComputeBvh` and needs only ordinary compute, so it also runs on GPUs and Vulkan
adapters without ray hardware:

```json
{"id": "transport", "kind": "Subgraph", "asset": "library.lurender.json",
 "configuration": "ComputeRayTracing",
 "overrides": {"PrimaryTraversal": "ComputeBvh", "ShadeTraversal": "ComputeBvh"}}
```

Build it with `--configuration ComputeBvh` (`CONFIGURATION ComputeBvh` in
`ludus_compile_render_graph`), or ship it as the
[optional ray package](#support-developers-and-players-without-rt-hardware) that
Automatic selection stages without native ray capabilities.

The library holds one `hits` **Buffer** (`bytes_per_pixel: 32`, `extent: "RenderSize"`,
sized from the color input) and two ComputePipeline nodes. The buffer chains
`hits.buffer → primary.hits → shade.hits` and provides `resources.Hits` in both passes.
The main graph ends in **Accumulate → ToneMap → Export**; both fuse into the shade
pass.

| Pipeline node | Kernel source | Work | Queries |
| --- | --- | --- | --- |
| `primary` | `main_shaders/primary.slang` (`TracePrimaryHit`) | Call `TraceAndStorePrimaryHit`: draw a subpixel jitter, trace the camera ray and write the hit record. Returns `float3(0)`. | One surface query |
| `shade` | `main_shaders/shade.slang` (`ShadeRecordedHit`) | Rebuild the recorded surface with `LoadPrimaryHitSurface`, then return the surface emission plus one light sample: `SampleLight` chooses and samples it, `TestVisibility` traces the shadow ray from the surface, and `EvaluateStandardBsdf` weights it. A miss returns `EvaluateEnvironment`. | One visibility query |

The passes share the engine's [primary hit records](render-graph-authoring.md#share-primary-hit-records-between-passes):
`primary` calls `TraceAndStorePrimaryHit` and `shade` calls `LoadPrimaryHitSurface`,
which restores the incoming ray, distance and front-face flag on the reconstructed hit.
The shade pass shows the magenta error color for a record from another sample, a
failed primary query, an out-of-range triangle, distance or jitter, an invalid
material, or nonfinite or negative radiance.

Each pass draws from its own explicit [random dimension range](#author-scene-compute-passes)
with the `RayLaunch` address overloads: `primary` uses `[0, 2)` for the jitter, and
`shade` uses `[2, 6)` for the light selection and the three light-shape coordinates.
Neither uses the automatic stream. The constants are in `main_shaders/hit_record.slang`;
keep the ranges disjoint when you add draws.

This is a demonstration of the compute split, not a new integrator: one uniformly
selected light sample per pixel and frame, no BSDF sampling or MIS, and no indirect
bounces. The [Veach and Guibas MIS template](#compare-light-and-bsdf-sampling-with-mis)
adds a BSDF sample and multiple importance sampling to the same split. Use
[ReSTIR DI](#use-the-built-in-restir-di-template) or
[tiled vbuffer NEE](#select-emitters-per-screen-tile-tiled-vbuffer-nee) for many-light scenes. Because
ray queues and compaction are not available, both passes run over every pixel.

New shader programs have `ComputeRay`-prefixed IDs (`ComputeRayPrimary`,
`ComputeRayShade`) and sources under `compute_ray_tracing/main_shaders/`, including
the included `hit_record.luslh`. The shared `RendererTriangles.RayTracing` technique
gains `scene_interface` version 1 when it has none, and its surface and visibility
query budgets rise to at least one each. Existing callbacks, payload and larger
budgets are kept. Sources or programs that already hold different content move the
import to a [numbered copy](#when-template-names-are-already-in-use); an unsupported
scene interface version or a capacity limit reports the repair and preserves the draft.

`ludus_render_graph_ray_tests` renders the template on a lit Cornell-box-style room
([importable as a test scene](../architecture/scene-source-format.md#engine-test-scenes)) and compares it with a single-pass RayTracingPipeline
[reference](../../tests/sdk_consumer/rg2/direct_lighting_reference/main.lurender.json)
that applies the same direct-lighting policy. The reference draws the same random
values from its automatic stream, so on Metal the two accumulated images are
byte-identical; the test allows a 2% difference in mean radiance for other backends.
It also resizes the graph and checks that the replacement hit buffer produces no
error pixels. A second test renders the `ComputeBvh` configuration on a device
created without requesting ray features, then compares it over 64 samples with the
native `Default` configuration: mean radiance within 2%, and at most one pixel in a
thousand differing by more than two bytes.

Thanks to Samuli Laine, Tero Karras and Timo Aila,
[*Megakernels Considered Harmful: Wavefront Path Tracing on GPUs*, HPG 2013](https://doi.org/10.1145/2492045.2492060),
whose stage split motivates separating hit generation from shading, and to
Christopher A. Burns and Warren A. Hunt,
[*The Visibility Buffer: A Cache-Friendly Approach to Deferred Shading*, JCGT 2(2), 2013](https://jcgt.org/published/0002/02/04/),
for storing hit identity rather than shaded attributes. See the canonical
[package](../../modules/graphics/renderer/render_graphs/compute_ray_tracing/main.lurender.json).

## Compare light and BSDF sampling with MIS

The **Veach & Guibas MIS — light vs BSDF sampling** template (`veach-guibas-mis`)
estimates first-hit direct lighting with the two strategies of Eric Veach and
Leonidas J. Guibas,
[*Optimally Combining Sampling Techniques for Monte Carlo Rendering*, SIGGRAPH 1995, pp. 419–428](https://doi.org/10.1145/218380.218498),
and exports their combination next to each strategy alone, so you can watch MIS
remove the noise that each strategy leaves where it is weak. Create it from
**New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Mis --template veach-guibas-mis --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. **Apply Configuration Template...** and Quick Add also
offer the `VeachGuibasMis` configuration. It has the `scene`, `view` and `color`
inputs of the [compute ray-tracing template](#use-the-compute-ray-tracing-template),
a required `color` output (MIS) and optional `lightSampling` and `bsdfSampling`
outputs. The package requires a native Metal or Vulkan ray profile.

It reuses that template's `primary` pass and 32-byte hit record, then runs three
shade passes over every pixel. They read the same record and reserve the same random
dimensions, `[2, 9)`: one for light selection, three for the incident proposal,
and three for the continuation proposal. Each MIS sample combines the same light
and continuation draws shown in the two comparison images.

| Pipeline node | Function in `main_shaders/shade.lusl` | Estimate | Output |
| --- | --- | --- | --- |
| `shade` | `ShadeMultipleImportance` | Emission plus one light sample and one BSDF sample, MIS-weighted | `color` → `output` export |
| `shadeLight` | `ShadeLightSampling` | Emission plus the light sample alone | `lightSampling` → `lightSamplingOutput` |
| `shadeBsdf` | `ShadeBsdfSampling` | Emission plus the BSDF sample alone | `bsdfSampling` → `bsdfSamplingOutput` |

Each output has its own **Accumulate → ToneMap → Export** chain in the main graph.
The viewport shows the first export, MIS, by default. Choose
`lightSamplingOutput` or `bsdfSamplingOutput` in its output selector to compare.
Every pass makes at most one surface query and one visibility query.

The **light strategy** selects a light from the scene catalog, proposes a point
or direction with `SampleIncidentLight` and traces the shadow ray with
`TestVisibility`. It multiplies the source PMF by the incident sample's
conditional probability. The **continuation strategy** samples the bound proposal and
follows the direction with `TraceClosest`. It collects emission from the surface
it hits, or the environment on a miss. For MIS it resolves the hit or environment
light index and multiplies that source's PMF by the conditional solid-angle
density at the receiver. `ComputeMisWeight` in
`main_shaders/multiple_importance.luslh` binds the Graph settings to FoundationMath's
[`ComputeMultipleImportanceWeight`](../modules/foundation/math.md#multiple-importance-sampling-weights)
and weights each sample against the other strategy's density, and the MIS pass sums the two weighted estimates. A directional,
point or spot light is a delta light that BSDF sampling never reaches: its light
sample keeps weight one under MIS, and it is absent from the BSDF-sampling image. An
emitter or environment outside the light set has light density zero, so a BSDF
sample that reaches it keeps weight one.

To override the continuation proposal, add a Slang provider under
`main_shaders/` and change the include and `ContinuationProposal` alias in
`main_shaders/continuation_proposal.slang`. Keep the standard provider include
for the interface. Rebuild the graph after editing either file. The Editor's
shader diagnostic identifies the authored source and line for a bad binding.
The previous drawable graph remains available while you repair the candidate.

The draw returns a direction and the PDF describes how often that same
proposal produces directions around it, per steradian. The integrator uses
that PDF both to weight the continuation draw and to compete with the light
proposal. Use this slot for continuous directions. The output keeps the
`bsdfSampling` ID when you change its proposal. See the
[cosine hemisphere example](../architecture/renderer-sampling.md#substitute-cosine-weighted-continuation).

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `MIS_HEURISTIC` | `1` (power) | `0`–`3` | `0` balance, `1` power, `2` cutoff, `3` maximum |
| `MIS_POWER_EXPONENT` | `2` | `1`–`16` | Exponent β of the power heuristic |
| `MIS_CUTOFF_THRESHOLD` | `0.1` | `0`–`1` | A strategy whose density is below this fraction of the larger one gets no weight |
| `IS_MESH_POWER_SELECTION_ENABLED` | `false` | Boolean | Redistribute mesh-light selection probability by emitted power. |

Enable **Power-weighted mesh light selection** in the graph settings to favor
mesh lights with greater emissive area times emitted luminance. The scene
packs a cumulative table from the existing triangle power weights, with at
least one integer ticket for every mesh light. The total mesh probability
remains the same as under uniform selection, and each analytic light and the
sky retain their uniform probability. When the scene has fewer than two mesh
lights or no usable power table, selection is uniform.

Both strategies use the active selector's probability when computing MIS
weights. The light strategy uses the same random dimension for source selection
in both modes. The incident sampler and the incident and BSDF random addresses
stay fixed.

Change them in Properties or with the canvas's **Edit Graph Settings...** action, as
for the [ReSTIR DI template](#use-the-built-in-restir-di-template). The
balance heuristic is the paper's provably near-optimal choice; the power heuristic
with β = 2, the paper's recommendation, sharpens it where one strategy is already
much better. The weights of the two strategies sum to one for every direction under
each heuristic, so the MIS image converges to the same result as each strategy
alone; the heuristics differ only in noise. The template has no indirect bounce.

New shader programs have `VeachMis`-prefixed IDs (`VeachMisPrimary`,
`VeachMisShadeMultipleImportance`, `VeachMisShadeLightSampling`,
`VeachMisShadeBsdfSampling`) and sources under `veach_guibas_mis/main_shaders/`.
The MIS settings join the manifest's Graph settings; existing values are kept. The
shared ray technique is extended as for the compute ray-tracing template.

`ludus_render_graph_ray_tests` renders the template in a Cornell-box-style room
with glossy metal surfaces under a grey sky, where light sampling is noisy in the
highlights and BSDF sampling is noisy on the diffuse walls:

- Each output matches a single-pass RayTracingPipeline
  [reference](../../tests/sdk_consumer/rg2/veach_guibas_reference/main.lurender.json)
  for the same estimator, which draws the same random values; on Metal the
  accumulated images are byte-identical.
- The power, balance, cutoff and maximum variants, and BSDF sampling alone, converge
  to the light-sampling mean within 2% at 256 samples per pixel.
- After 16 samples, the MIS image has a lower mean squared error than either
  strategy alone, measured against an independently seeded 1024-sample image.
- **Partially occluded light, against an exact reference.** A Lambertian wall is
  lit by one rectangular ceiling emitter through a louvre of black slats, either
  just below the emitter or touching the wall. Seen from the receiver, each slat
  projects onto the emitter's plane as a convex polygon, and slats in one plane
  project to disjoint polygons. So the visible irradiance is exact: Lambert's
  formula for the emitter minus that of each projected slat clipped to it
  (`tests/shadow_occlusion_oracle.cpp`). Each pixel's expected value averages
  this over its jitter footprint. `ludus_renderer_tests`
  (`[shadow-occlusion-oracle]`) checks the oracle against FoundationMath's
  projected solid angle and a 256² area quadrature of the visible emitter.
  Both rooms are also [engine test scenes](../architecture/scene-source-format.md#engine-test-scenes)
  that World **Import scene…** loads into a project.
  The GPU test (`[shadow-occlusion]`) renders 16 independently seeded 64-sample
  images of each louvre, with the native template and its triangle-loop variant,
  and checks all three outputs:
  - **Umbra.** Pixels where one slat hides the whole emitter from the whole
    footprint stay black in every image. Only the louvre against the wall has
    such pixels, six of them.
  - **Tiles.** The summed error of every 4 × 4 pixel tile is within five
    standard errors beyond the footprint quadrature's error bound. For light
    sampling and MIS, byte rounding counts as uniform noise. One pixel's mean over
    16 images is too skewed to test alone where few BSDF samples reach the
    emitter.
  - **Regions.** The summed error over the fully lit pixels and over the
    penumbra pixels is within four standard errors. The three channels of a
    pixel scale the same sample, so their errors are perfectly correlated, and a
    region sums their standard errors before squaring.

  BSDF sampling is compared with the exact distribution of its *decoded bytes*,
  not with the exact radiance. Each frame reaches the visible emitter with
  probability p, the footprint's visible projected solid angle over π, and then
  returns the wall's reflectance times the emitted radiance; otherwise it
  returns zero. So after 64 frames a pixel holds hits / 64 of that radiance, with
  binomially distributed hits. At low hit counts these values are further apart
  than one tone-mapped byte, so rounding them does not average out as it does for
  the continuous light-sampling estimate. At p = 0.01 the decoded mean exceeds p
  times the radiance by 0.5% to 0.8%, depending on the channel. The test sums the
  binomial distribution over the 65 possible values for the exact mean and
  variance of each decoded byte.

  On Apple M5 each case takes about 32 seconds. Over three sets of seeds, light
  sampling's penumbra error stayed within ±0.27% (standard error 0.08%), and its
  tiles within 3.5 standard errors.

  **Resolved finding: BSDF sampling's penumbra excess.** Compared with the exact
  radiance, BSDF sampling exceeded the penumbra behind the louvre near the
  emitter by +0.46% to +0.84% over three sets of seeds, with either traversal.
  Two causes were found, both in the test; the renderer is unbiased:
  - **Byte rounding.** Over the penumbra, rounding the decoded bytes adds
    +0.29% behind the louvre near the emitter and +0.55% behind the louvre
    against the wall.
  - **Understated standard error.** The region check treated the three channels'
    errors as independent, which understated the standard error by about 1.6×.
    What remained after rounding was +0.54% (seeds 1 to 16), which reads as 2.4
    standard errors but is really 1.5.

  Every BSDF byte triple decodes to exactly one hit count. The hit counts give a
  rounding-free check. Over 128 images (8192 samples per pixel), the penumbra
  hits differ from the binomial expectation by −0.03% near the emitter and
  +0.007% against the wall: −0.24 and +0.03 standard errors. They show no trend
  with p, and native and triangle-loop traversal agree. Seeds 1 to 16 give +1.5
  and +0.9 standard errors.
  Vulkan has not run this test; it first runs in batch CI.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/veach_guibas_mis/main.lurender.json).

## Resample many area lights with projected solid angle sampling

The **RIS + projected solid angle — many area lights** template
(`ris-projected-solid-angle`) estimates first-hit direct lighting from many
emissive triangles. It implements Ishaan Shah, Aakash KT and P. J. Narayanan,
[*Combining Resampled Importance and Projected Solid Angle Samplings for Many Area Light Rendering*, SIGGRAPH Asia 2023 Technical Communications](https://doi.org/10.1145/3610543.3626165),
with both sampling techniques of Christoph Peters,
[*BRDF Importance Sampling for Polygonal Lights*, ACM TOG 40(4), article 140, 2021](https://doi.org/10.1145/3450626.3459672).
It adds BSDF-hit MIS through a surrogate light density. The estimator, its
decisions and its random layout are owned by the
[many-area-light sampling review](../architecture/many-area-light-sampling-reference-review.md#template-ris-projected-solid-angle).
Create it from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Ris --template ris-projected-solid-angle --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. A `wgsl`-only package is rejected with a `Capability`
diagnostic that names Metal or Vulkan compute. **Apply Configuration Template...**
and Quick Add also offer the `RisProjectedSolidAngle` configuration. Its inputs and
outputs match the [MIS template](#compare-light-and-bsdf-sampling-with-mis): `scene`,
`view` and `color` in, a required `color` output and optional `lightSampling` and
`bsdfSampling` outputs.

Every pass selects the `ComputeBvh` traversal, so the package needs Metal or Vulkan
compute but no hardware ray tracing. Its registry requirement is
`compute-ray-tracing`. Browser execution is outside the graph ray profile.

The package has the MIS template's shape: one `primary` pass, a 32-byte hit record,
and three shade passes with their own **Accumulate → ToneMap → Export** chains.

| Pipeline node | Function in `main_shaders/shade.slang` | Estimate | Output |
| --- | --- | --- | --- |
| `shade` | `ShadeMultipleImportance` | Emission plus the resampled light strategy and one BSDF sample, MIS-weighted | `color` → `output` export |
| `shadeLight` | `ShadeLightSampling` | Emission plus the light strategy alone: Shah et al.'s estimator | `lightSampling` → `lightSamplingOutput` |
| `shadeBsdf` | `ShadeBsdfSampling` | Emission plus the BSDF sample alone | `bsdfSampling` → `bsdfSamplingOutput` |

The **light strategy** keeps `SelectLight`'s uniform category draw. Analytic lights
and the environment use `SampleIncidentLight`, as in the MIS template. When the draw
lands on a mesh emitter, the strategy works on the whole emissive set, chosen with
probability `P_E` (emitters over lights):

1. `MakeReceiverLightingFrame` looks up the receiver's specular LTC once, and sets
   the diffuse technique's albedo, clamped to 0.01 per channel.
2. `RIS_CANDIDATE_COUNT` candidates are drawn with `SelectEmissiveTriangle`. Each is
   weighted by its target `p̂ / p_src` and streamed through the weighted reservoir.
   The target `p̂` is the triangle's unshadowed LTC shading (constant emission
   luminance times the albedo-weighted diffuse and LTC integrals), and zero for a
   one-sided emitter seen from behind. By default (`RIS_TARGET` 1) the integrals
   are Stephen Hill and Eric Heitz's approximate horizon-clipped form factors,
   [*Real-Time Area Lighting: a Journey from Research to Production*, SIGGRAPH 2016 course](https://advances.realtimerendering.com/s2016/),
   with a defensive term that keeps the target positive wherever the triangle is
   above the horizon. That costs about a quarter as much per sample as the exact
   clipped integrals, with the same image error at equal samples
   ([measurements](../architecture/many-area-light-sampling-reference-review.md#approximate-target-measurements)).
   Only the selected triangle and a BSDF hit's triangle prepare exact polygons.
3. The selected triangle receives one diffuse projected-solid-angle sample and,
   unless its LTC-space clip is empty, one LTC sample. Peters' clamped optimal MIS
   weights them, with visibility estimate `PROJECTED_SOLID_ANGLE_MIS_VISIBILITY`.
4. Each direction is mapped to a point on the triangle. Emission maps and sidedness
   are evaluated there, and `TestVisibility` traces the shadow ray. Emissive NEE
   therefore costs up to two shadow rays.

The **BSDF strategy** is the MIS template's. RIS has no tractable density, so a BSDF
ray that reaches an emissive triangle uses a surrogate density. It is built from
`RIS_NORMALIZATION_CANDIDATE_COUNT` further, independent power-CDF draws
(`TryEnsureTargetTotalEstimate`) and capped by the triangle's chance of being a
candidate at all. The light group and the BSDF sample are weighted against each
other with the power heuristic, so the combined image converges to the same
integral as each strategy alone. The scene interface declares `surface_queries: 1`,
`visibility_queries: 2` and `polygonal_light_sampling: true`.

Before either strategy, `TryLoadShadingPoint` clips a front face's shading normal
to the hemisphere of the view direction with FoundationMath's
`ClipShadingNormalToOutgoingHemisphere`, as Peters' renderer does "to avoid black
pixels due to normal mapping" (§6.1). The receiver frame, both light techniques,
BSDF sampling and the BSDF use the clipped normal in all three passes, so they
still estimate one integral. The
[polygonal-light template](#compare-brdf-importance-sampling-for-polygonal-lights)
shares the function and its margin. The MIS template and RT1's reference path do
not clip: where a shading normal faces away from the view, their BSDF is zero.
Their images therefore differ from this template's only at normal-mapped pixels
and within 0.01 of the shading horizon.

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `RIS_CANDIDATE_COUNT` | `8` | `1`–`32` | Candidates `M` per receiver |
| `RIS_NORMALIZATION_CANDIDATE_COUNT` | `4` | `1`–`16` | Normalization candidates `K` for the BSDF-hit density |
| `RIS_TARGET` | `1` | `0`–`1` | How the target evaluates its integrals: `1` Hill and Heitz's approximate form factors, `0` the exact clipped polygon integrals |
| `PROJECTED_SOLID_ANGLE_MIS_VISIBILITY` | `0.5` | `0`–`1` | Peters' `v`: `1` is the weighted balance heuristic, `0` the balance heuristic |

Settings never change the random layout. Dimensions 2–8 keep the MIS template's
meanings, so analytic, environment and BSDF draws are paired across the two
templates. The table is in `main_shaders/hit_record.slang` and in the review.

New shader programs have `RisProjectedSolidAngle`-prefixed IDs and sources under
`ris_projected_solid_angle/main_shaders/`. The settings join the manifest's Graph
settings, and existing values are kept. The shared ray technique is extended as for
the compute ray-tracing template, and it gains `polygonal_light_sampling`.

Scope and limits:

- Light samples do not apply the emitter's own alpha cutoff, because the scene
  interface has no alpha-acceptance query. This is the same as the MIS template.
- Emission maps are integrated but not importance sampled.
- The diffuse technique's albedo uses Schlick's reflectance at normal incidence.
- The fixed two-iteration inversion of Peters' sampler has a small backward error;
  a direction that misses its triangle in float32 contributes zero.
- §6.1 gives no margin for the clipped shading normal. Ludus keeps its cosine with
  the view direction at least 0.01 (`SHADING_NORMAL_MINIMUM_OUTGOING_COSINE`; after
  renormalizing, at least 0.01/√1.0001), because the BSDF is zero on the shading
  horizon.
- §6.1 does not discuss back faces. Only front faces are clipped, so a one-sided
  surface seen from behind stays black, as in the other templates. A normal clipped
  towards the viewer would light such a surface through itself.
- There is no indirect bounce and no reservoir reuse.

`ludus_render_graph_ray_tests` renders the template on Metal, with its compute BVH.
These cases run as their own CTest entry,
`ludus_render_graph_ris_projected_solid_angle_pixels`. The fixtures are:

- the glossy Cornell-box-style room under a sky;
- a room with sixteen small emitters whose power spans a factor of 64
  ([importable as a test scene](../architecture/scene-source-format.md#engine-test-scenes));
- a ceiling light with a 4 × 4 emission map, which is black on a quarter of its
  area, over rough dielectric surfaces;
- a two-sided emitter over minimum-roughness metal.

They check two properties:

- At 256 samples per pixel, all three outputs converge to the MIS template's
  light-sampling output within 2%. The exception is the two-sided case, where they
  are compared with its MIS output instead. There the light lies 2 cm below the
  ceiling, so area-uniform light sampling has unbounded variance and its 256-sample
  mean reads about 4% low.
- After 16 samples in the many-emitter room, the combined image has a lower mean
  squared error than the MIS template's, measured against a 1024-sample image of the
  MIS template with an independent seed. The error is measured on the tone-mapped
  image, about 0.0011 against 0.0025 on Apple M5. The decoded linear error is
  reported beside it but is dominated by pixels that see an emitter directly.

The opt-in `[.ris-projected-solid-angle-benchmark]` case of the same executable
compares this template with the MIS template at equal samples and at equal kernel
time. CTest does not run it. Its room has 3200 emissive triangles, and it has a
diffuse and a specular variant (both [importable as test scenes](../architecture/scene-source-format.md#engine-test-scenes)):

```bash
out/build/macos-clang-debug/modules/graphics/renderer/ludus_render_graph_ray_tests "[.ris-projected-solid-angle-benchmark]"
```

It reports kernel times, shadow rays per pixel, MAPE, linear RMSE and tone-mapped
error for each template. By default it measures two cooks of this template: the
exact target with `M = 32`, `K = 8`, and the defaults. To measure other settings in
the same run, list `RIS_TARGET:RIS_CANDIDATE_COUNT:RIS_NORMALIZATION_CANDIDATE_COUNT`
triples in the CMake cache variable `LUDUS_RIS_PROJECTED_SOLID_ANGLE_BENCHMARK_VARIANTS`
and rebuild; each triple cooks one more package:

```bash
cmake -S . -B out/build/macos-clang-debug \
  "-DLUDUS_RIS_PROJECTED_SOLID_ANGLE_BENCHMARK_VARIANTS=0:32:8;1:32:8;1:16:4;1:8:4"
```

The method and the recorded results are in the
[review's evidence](../architecture/many-area-light-sampling-reference-review.md#equal-time-benchmark)
and its [approximate target measurements](../architecture/many-area-light-sampling-reference-review.md#approximate-target-measurements).

`ludus_renderer_render_tests` runs the weights on the GPU. It checks that Peters'
weights and the light/BSDF split sum to one wherever a technique can sample, that
`Ẑ = 0` applies the inclusion cap, that an empty LTC clip leaves the diffuse
technique all the weight, and that the approximate target is positive wherever the
exact diffuse integral is.

A second test kernel draws 4096 receivers whose view lies below
the horizon of their shading normal, a quarter of them at the minimum roughness.
It clips each normal as `TryLoadShadingPoint` does (§6.1), and the test compares
the result with RT1's C++ twin of `projected_solid_angle_light.slang`:

- the clipped normal agrees with FoundationMath's C++ clip within 10⁻⁵ per
  component;
- the albedo luminances, the LTC's existence and both integrals agree, with
  integrals compared within 10⁻³ relative unless the larger of the CPU and GPU
  integrals is a sliver below 10⁻⁵;
- the diffuse density at the sampled direction agrees within 10⁻³, and the
  sampled direction's weights sum to one.

Without the clip every one of these receivers would be black. On Apple M5, 3121
see the triangle and 3055 take a sample. A minimum-roughness LTC density reaches
10⁶ per steradian and changes by its own magnitude within a degree, so the LTC
densities are compared by percentile: over 1549 directions the 99th percentile
relative difference is 5.4·10⁻⁴ (largest 2.3·10⁻³), and the test allows 10⁻³.
With both receivers in one kernel, Metal results varied between runs; as separate
kernels, each repeats bit for bit. Vulkan has not been run for this
template.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/ris_projected_solid_angle/main.lurender.json).

## Compare BRDF importance sampling for polygonal lights

The **Peters — BRDF importance sampling for polygonal lights** template
(`polygonal-light-sampling`) reproduces the comparison in Christoph Peters,
[*BRDF Importance Sampling for Polygonal Lights*, ACM TOG 40(4), article 140, 2021](https://doi.org/10.1145/3450626.3459672).
Every emissive triangle of the scene is shaded with his two techniques, and each
estimator that combines them is exported as its own image. Unlike the
[RIS template](#resample-many-area-lights-with-projected-solid-angle-sampling), it
enumerates the scene light list and shades every source. Mesh lights use Peters'
techniques on their emissive triangles. Directional, point, spot and environment
lights each use the scene's default incident-light proposal, shared across all
four outputs. The graph traces one shadow ray per contributing sample and computes
direct lighting only. Create it from
**New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Polygonal --template polygonal-light-sampling --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. A `wgsl`-only package is rejected with a `Capability`
diagnostic that names Metal or Vulkan compute. **Apply Configuration Template...**
and Quick Add also offer the `PolygonalLightSampling` configuration, with `scene`,
`view` and `color` inputs, a required `color` output and optional
`balanceHeuristic`, `projectedSolidAngle` and `ltc` outputs.

Every pass selects the `ComputeBvh` traversal, so the package needs Metal or Vulkan
compute but no hardware ray tracing. Its registry requirement is
`compute-ray-tracing`. Browser execution is outside the graph ray profile.

Four compute passes share a 32-byte hit record, each with its own
**Accumulate → ToneMap → Export** chain. The first pass traces the camera ray and
records the hit for the other three, so all four shade the same point with the
same random numbers.

| Pipeline node | Function in `main_shaders/shade.slang` | Estimate (paper section) | Output |
| --- | --- | --- | --- |
| `shade` | `ShadeClampedOptimalMis` | One projected-solid-angle and one LTC sample per triangle, combined by clamped optimal MIS (§4.3) | `color` → `output` export |
| `shadeBalanceHeuristic` | `ShadeBalanceHeuristic` | The same two samples with Veach's balance heuristic (Fig. 10b) | `balanceHeuristic` → `balanceHeuristicOutput` |
| `shadeProjectedSolidAngle` | `ShadeProjectedSolidAngle` | The projected-solid-angle sample alone (§3, Fig. 12l) | `projectedSolidAngle` → `projectedSolidAngleOutput` |
| `shadeLtc` | `ShadeLtc` | The LTC sample alone (§4.1) | `ltc` → `ltcOutput` |

For each receiver and each emissive triangle, `main_shaders/polygonal_light.slang`
follows the paper section by section:

1. FoundationMath's `ClipShadingNormalToOutgoingHemisphere`
   ([shading normal clipping](../modules/foundation/math.md#shading-normal-clipping),
   shared with the RIS template) clips the shading normal to the
   hemisphere of the view direction, as Peters' renderer does "to avoid black pixels
   due to normal mapping" (§6.1). The shading frame, both techniques and the BSDF use
   the clipped normal. `shade.slang` clips front faces only.
2. `MakePolygonalLightReceiver` builds the shading frame and looks up the specular
   LTC `M₁` with the receiver's `F0` from the renderer's
   [LTC table](ltc-table.md), which the technique's
   `scene_interface.polygonal_light_sampling` binds. The diffuse technique uses
   `M₀ = I` (§4.2).
3. `TryPreparePolygonalLight` clips the triangle to the horizon for projected
   solid angle sampling (§3, supplement A.1) and transforms it by `M₁⁻¹` before
   clipping it there for LTC sampling (§4.1). An empty LTC clip disables that
   technique. It computes Peters' coefficients `c_j = L_e a_j E_j` **per color
   channel**, with the diffuse albedo `a₀` clamped to 0.01 per channel (§4.2).
4. `TrySamplePolygonalLight` draws a direction with FoundationMath's
   [projected solid angle](../modules/foundation/math.md) or LTC sampler, evaluates
   both densities at the normalized direction and maps it to a point on the
   triangle.
5. `ComputePolygonalLightWeight` returns the estimator's weight per channel:
   `v·c_j p_j / Σ c_k p_k + (1 − v)·p_j / Σ p_k` for clamped optimal MIS,
   `p_j / Σ p_k` for the balance heuristic, and one for a single technique.
6. `shade.slang` evaluates the emission at the sampled point, including emission
   maps and sidedness, and traces the shadow ray with `TestVisibility`.

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `PROJECTED_SOLID_ANGLE_MIS_VISIBILITY` | `0.5` | `0`–`1` | Peters' visibility estimate `v` (§4.3). `1` gives the weighted balance heuristic of §4.2 (Fig. 10c); `0` makes the color output equal to the balance-heuristic output |

The setting is the RIS template's, with the same meaning, so a project that
imports both shares one value. The random layout is in
`main_shaders/hit_record.slang`: dimensions 0–1 jitter the camera ray, and emissive
triangle `k` draws its projected-solid-angle sample at `2 + 4k` and `3 + 4k` and its
LTC sample at `4 + 4k` and `5 + 4k`. The single-technique outputs therefore reuse
the MIS outputs' samples. Non-mesh lights get slots after all triangles and
reuse the same sample across the four outputs. The environment reads offsets 1
and 2 in its slot. Directional, point and spot lights use no random draws.

All outputs reserve two shadow rays per emissive triangle and one per other light,
so they admit the same scenes. The technique declares `surface_queries: 1`,
`visibility_queries: 16` and `capture_visibility_queries: 256`. The random layout
holds up to 128 slots, one per emissive triangle or other source. For an
emissive-only scene this allows eight triangles in the viewport or 128 in a
capture. A scene beyond either bound shows the failure color. Reduce the number
of active light sources or emissive triangles to fit the linked budget.

Cost is linear in the number of lights. Each emissive triangle adds about 15 ns
per pixel per MIS sample on an Apple M5, so a capture near the 128-triangle limit
is slow at high resolution. For many lights, use the RIS template. The capture's
tiled submission, which keeps a long capture under the GPU timeout, is not
implemented yet; see the
[frame capture design](../architecture/render-graph-frame-capture.md#phase-4a-implementation-notes).

New shader programs have `PolygonalLight`-prefixed IDs and sources under
`polygonal_light_sampling/main_shaders/`. The setting joins the manifest's Graph
settings, and existing values are kept. The shared ray technique is extended as for
the compute ray-tracing template, and it gains `polygonal_light_sampling`.

Departures from the paper, also listed in `polygonal_light.slang`:

- Polygons are the scene's emissive triangles. A quad light is two triangles, each
  with its own pair of samples, where Peters samples the whole convex polygon.
- The diffuse albedo `a₀` is `baseColor · (1 − metallic) · (1 − F0)`, Schlick's
  reflectance at normal incidence for Ludus's Fresnel-weighted Lambert lobe. Peters
  uses the Frostbite BRDF's diffuse albedo.
- §6.1 gives no margin for the clipped shading normal. Ludus keeps its cosine with
  the view direction at least 0.01 (`SHADING_NORMAL_MINIMUM_OUTGOING_COSINE`; after renormalizing,
  at least 0.01/√1.0001), because the BSDF is zero on the shading horizon.
- §6.1 does not discuss back faces. Only front faces are clipped, so a one-sided
  surface seen from behind stays black, as in the other templates. A normal clipped
  towards the viewer would light such a surface through itself.
- A sampled direction that misses its triangle in float32 contributes zero.
- The non-mesh contribution uses the ordinary incident-light sampler. A camera
  ray that misses the scene shows the environment directly.
- Light samples do not apply the emitter's own alpha cutoff, as in the other
  templates.

The LTC output estimates mesh lighting only within the LTC's support: the LTC
can be zero where the BRDF is not (§4.1). The MIS outputs need the diffuse
technique for exactly this reason (§4.2). All four outputs estimate the same
non-mesh contribution.

Evidence:

- **CPU oracle.** `tests/polygonal_light_sampling_oracle.cpp` implements the same
  four estimators with FoundationMath's C++ primitives, the CPU LTC lookup and the
  RT1 reference BSDF, for one unoccluded triangle with constant emission.
- **Unbiasedness.** `ludus_renderer_tests` (`[polygonal-light-sampling]`)
  compares each estimator's mean over 65,536 oracle samples with a midpoint
  quadrature of the same integral over 512² subtriangles. Every channel agrees
  within four standard errors plus 0.2% for a rough dielectric, glossy metal with
  the triangle in its highlight, a two-sided triangle straddling the horizon
  with `v = 1`, and a normal-mapped receiver whose shading normal faces away from
  the view (cosine −0.28), which only §6.1's clip lights. A separate case checks
  the clip itself: a facing normal is unchanged, a normal facing directly away
  becomes the view direction, and a grazing one ends 0.01 inside the hemisphere. The LTC estimator is compared with the integral over the LTC's
  support. On the glossy case the variance is 0.087 for clamped optimal MIS, 0.34
  for the balance heuristic and 3.6 for projected solid angle sampling alone, the
  ordering of Peters' Fig. 10.
- **CPU and GPU parity.** `ludus_renderer_render_tests` runs
  `polygonal_light.slang` in a test kernel on 4,096 drawn receivers, materials and
  triangles, a quarter of them at the minimum roughness, and compares the raw
  linear radiance of all four estimators with the oracle. A quarter of the
  receivers have their view mirrored below the shading horizon, so the kernel and
  the oracle each clip the normal (§6.1); 980 receivers are clipped and 268 of them
  are lit. On Apple M5 the integrals and coefficients agree to a p99 relative
  difference of 5·10⁻⁵, the per-case radiance to p90 3.2·10⁻⁵ and p99 1.7·10⁻³,
  and the summed radiance to 6.4·10⁻⁴; the test allows 5·10⁻⁴, 10⁻⁴, 5·10⁻³ and
  2·10⁻³. LTC clips with an integral below 10⁻⁴ are slivers whose samples are not
  reproducible across precisions (Peters §3.7), so the estimators that use the LTC
  sample skip them, as FoundationMath's LTC parity test does. A sliver on either
  side counts: at the minimum roughness and a grazing view, the GPU finds LTC
  integrals of 10⁻¹³ to 10⁻¹⁰ where the oracle's clip is empty.
- **Template.** `ludus_render_graph_ray_tests` runs as its own CTest entry,
  `ludus_render_graph_polygonal_light_sampling_pixels`. At 256 samples per pixel,
  the clamped optimal MIS, balance-heuristic and projected-solid-angle outputs agree
  with the [MIS template](#compare-light-and-bsdf-sampling-with-mis)'s MIS output
  within 2% in a diffuse and a glossy-metal Cornell room (within 0.05% on Apple
  M5; both [importable as test scenes](../architecture/scene-source-format.md#engine-test-scenes)). The LTC output is not above it. At 16 samples in the glossy room, against a
  1024-sample image with an independent seed, the tone-mapped mean squared error is
  1.24·10⁻⁴ for clamped optimal MIS, 1.25·10⁻⁴ for the balance heuristic and
  1.46·10⁻⁴ for projected solid angle sampling alone; the test requires the first
  to be below the last. A room with 32 emissive triangles shows the failure color.
- **Occluded penumbra.** Like Peters' Fig. 10, a blue diffuse plane and a white
  glossy plane are lit by a rectangular emitter, and a wall casts a large penumbra
  over their lower halves ([importable as a test scene](../architecture/scene-source-format.md#engine-test-scenes)).
  The test renders the template and a test-only copy with
  `PROJECTED_SOLID_ANGLE_MIS_VISIBILITY = 1`, whose color output is the weighted
  balance heuristic (§4.2), at 16 samples with the same random numbers, and
  compares both with a 1024-sample clamped optimal MIS image of another seed. The
  three outputs that do not depend on `v` must match byte for byte. On Apple M5,
  over six seeds against a 4096-sample reference, the tone-mapped error of clamped
  optimal MIS was 0.63–0.67 times the weighted balance heuristic's in the diffuse
  plane's penumbra, 0.82–0.86 times in the glossy plane's, equal in the fully lit
  strip and 0.93–0.96 times over the image. Peters reports the same ordering with
  clamped pixels (RMSE 0.188 against 0.202). The test requires ratios below 0.8,
  0.95 and 1, each at least four seed-to-seed standard deviations away.
- **Not covered.** Vulkan has not been run; it first runs in batch CI. There is no
  textured-emitter or equal-time fixture. No GPU test shows clamped optimal MIS
  beating Veach's balance heuristic (`v = 0`): in the glossy room and in the
  occluded penumbra their errors agree within 1%, where Peters' Fig. 10 measures
  0.188 against 0.198.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/polygonal_light_sampling/main.lurender.json).

## Sample a directional luminaire with slice sampling

The **Steinberg — slice sampling a directional luminaire** template
(`slice-sampling-luminaire`) implements the direct-lighting application of Shlomi
Steinberg, *Slice Sampling: Importance sampling with an auxiliary map* (draft,
University of Waterloo), section 6. Some luminaires send different directions from
different parts of their exit surface, for example a steered LED panel or an
automotive lamp. Uniform area sampling then rarely finds the small panel regions
whose beams reach a given receiver.

Slice sampling turns the panel's own emission sampler, which is conditioned on a
panel point, into a direct-light proposal at an arbitrary receiver. No second,
receiver-conditioned sampler is trained. Create the template from
**New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Luminaire --template slice-sampling-luminaire --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. A `wgsl`-only package is rejected with a `Capability`
diagnostic that names Metal or Vulkan compute. **Apply Configuration Template...**
and Quick Add also offer the `SliceSamplingLuminaire` configuration, with `scene`,
`view` and `color` inputs, a required `color` output and optional `sliceSampling`
and `uniformArea` outputs. Every pass selects the `ComputeBvh` traversal, so the
package needs Metal or Vulkan compute but no hardware ray tracing. Its registry
requirement is `compute-ray-tracing`.

**The luminaire.** The template lights the World with its **luminaires**: the
analytic panel of the draft's section 6.2, authored as World data and read by the
shaders from the scene. `main_shaders/luminaire.slang` defines its emission:

- **Shape.** A square exit surface split into 3 × 3 tiles.
- **Emission.** On tile *j* the radiance that leaves panel point *a* with
  emitted-direction slope *z* is a Gaussian per unit slope area,
  `L_o = scale · c_j · tint_j · N(z; M a + b_j, L_j L_jᵀ)`, as in the controlled
  experiment of section 6.4.
- **Per-tile tables.** Each tile has its own steering direction, width factors
  (0.8 to 1.2 times the beam width), strength `c_j` and RGB tint. The tints make
  each tile's footprint, and so each inverse branch of the seed map, visible on the
  receivers. The tables are part of the project-owned `luminaire.slang`.
- **Not geometry.** Camera rays do not see the panel and it does not occlude, but
  scene geometry between a receiver and the panel does.

**Add a luminaire to the World.** In a default World, choose
**Add World Preset → Luminaire**. It creates an entity with a `transform` and a
`luminaire` component, a 0.7 m panel facing down 2 m above the origin. Select it
in the entity list to outline the panel and its emission direction in the
viewport, and move or rotate it with the transform tools. The panel emits along
its Transform's −Z axis, like a light, and its tile columns run along +X. Its
scale must be 1. The inspector edits the component's properties:

| Property | Default | Range | Meaning |
| --- | --- | --- | --- |
| `enabled` | on | — | A disabled luminaire keeps its values and lights nothing |
| `halfExtent` | `0.35` m | `0.001`–`1000` | Half the side of the square panel |
| `radianceScale` | `6` | `0`–`1000000` | Multiplies every tile's radiance. It does not change the sampling densities |
| `beamWidth` | `0.02` | `0.001`–`1` | Gaussian width scale in slope units; the tiles' widths span 0.016–0.024 by default, as in section 6.4 |
| `beamSteering` | `0.12` | `0`–`2` | Slope offset of each tile's beams along its steering direction, a pinwheel around the panel center |
| `beamSpread` | `0.08` | `0`–`2` | Diagonal of `M`: the slope change per panel half extent |
| `beamTwist` | `0.04` | `0`–`2` | Off-diagonal of `M`: a rotational slope change per panel half extent |

A project-owned schema can declare its own luminaire component: bind it with a
`luminaire` role in `authoring/render.preview.json`, as
[the editor workspace guide](editor-workspace.md) describes for the other roles.
A World holds at most 8 enabled luminaires. With several, each sample chooses one
uniformly and divides by that probability.

The renderer carries luminaires as `graphics::renderer::PanelLuminaire` records in
`SceneShaderInputs::Luminaires`, beside the analytic lights. Scene shaders read
them with `GetLuminaireCount` and `GetLuminaireInfo`. Only shaders that read them
are lit by them: the raster, clustered and reference renderers, and the other
templates, ignore luminaires, and this template ignores the World's lights,
emitters and environment.

**Luminaire check.** While the template is on the viewport's output route, the
editor compares the World's luminaires with the World it renders. It warns when
the World has no enabled luminaire, or when no luminaire can light it: no World
geometry lies in front of the panel, the panel's center lies outside the World's
bounds, or the panel's side is under 5% of the bounds diagonal. A 0.7 m panel in
a 20 m corridor is about 3%, so it lights only a small patch. The warning appears
in the viewport status and as a **Renderer preview** row in the Error List. It
names the placement, the World's size, and how many emissive objects and lights
the template ignores.

In a default World, open the warning from the Error List to repair it. A
confirmation box offers **Add luminaire** for a World without one, or
**Fit luminaire** to move and resize the first one; **Cancel** is the default.
The fitted panel faces down, so its footprint lands in view. The editor traces the
viewport camera's view ray to the surface it looks at and anchors the panel 70% of
the way there. The panel hangs just under the first surface above that anchor, or
under the top of the World's bounds when nothing is above it. Its side is 30% of the World's smaller horizontal extent (at least 10%
of the bounds diagonal). The repair is one undoable World edit; save the World to
keep it.

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `SLICE_DEFENSIVE_FRACTION` | `0.1` | `0`–`1` | Probability ε of the uniform-area component in the color output's defensive mixture (Eq. 15). `0` gives slice sampling alone; `1` gives uniform area |

Nonnegative spread and twist keep `det(I + hM) ≥ 1` at every receiver height
`h`, so no tile's beams focus into a caustic; the renderer admits only
nonnegative values. An edit to a luminaire's beam profile is the draft's "edit" of
section 6.4: slice sampling adapts at once, without a shader rebuild, because it
reads the emission profile itself rather than a table fitted to it.

Three compute passes share a 32-byte hit record, each with its own
**Accumulate → ToneMap → Export** chain. The first pass traces the camera ray and
records the hit for the other two.

| Pipeline node | Function in `main_shaders/shade.slang` | Estimate | Output |
| --- | --- | --- | --- |
| `shade` | `ShadeDefensiveSliceSampling` | Slice sampling with probability 1 − ε, uniform panel area otherwise, divided by the mixture density (Eq. 15) | `color` → `output` export |
| `shadeSliceSampling` | `ShadeSliceSampling` | Uniform-seed slice sampling alone (Algorithm 1) | `sliceSampling` → `sliceSamplingOutput` |
| `shadeUniformArea` | `ShadeUniformArea` | Uniform panel-area sampling, the baseline of section 6.4 | `uniformArea` → `uniformAreaOutput` |

`main_shaders/slice_sampling.slang` follows the draft. At a receiver of height
`h` and tangential position `s`, measured in panel half extents:

1. A uniform seed `u` is moved into the open interval (0, 1) and mapped to
   `η = Φ⁻¹(u)` with FoundationMath's
   [standard normal quantile](../modules/foundation/math.md#standard-normal-quantile).
   This is the slice transport of section 2.1.
2. On every tile `TrySolveSeedEquation` solves the 2 × 2 seed equation of
   Eq. (20), `(I + hM) z = M s + b_j + L_j η`. The solution is a regular root only
   if its panel point `a = s − hz` lies on tile *j*. Enumerating the nine tiles
   therefore finds every root, with no iterative solve and no missed branch
   (section 6.2).
3. Each root has the branch weight `ω_j = c_j / |det(I + hM)|` (Eq. 9).
   `ComputeSeedWeight` sums the weights into `W(u)`. A seed with no root is a null
   outcome that contributes zero; it is kept, not retried (section 4.1).
4. One root is chosen with probability `ω_j / W`. Its density per unit slope area
   is `q = f / W` (Eq. 13), and solid angle at the receiver is
   `(1 + |z|²)^(−3/2)` per unit slope area. The guide `f` equals the radiance up to
   the tile's tint, so every root of a seed has the same weight and the estimate
   is `scale · tint_j · (1 + |z|²)^(−3/2) · W`.
5. `shade.slang` multiplies by the BSDF and the receiver cosine and traces one
   shadow ray to the exact panel point with `TestVisibility`.

Uniform-area sampling is evaluated in the area measure (`L_o cos A / d²`), not
through the slope Jacobian, so its agreement with slice sampling checks that
Jacobian. The defensive mixture evaluates the slice density of an area sample by
replaying its seed: `η = L_j⁻¹(z − M a − b_j)`, then `W` over the tiles
(section 5). Uniform seeds cannot reach receivers that only far Gaussian tails
light, the support failure of section 6.4. Those receivers stay unlit in the
`sliceSampling` output, and the mixture restores them.

The random layout is in `main_shaders/hit_record.slang`:

- dimensions 0 and 1 jitter the camera ray;
- 2 chooses the mixture component;
- 3 and 4 are the slice seed, and 5 chooses its root;
- 6 and 7 are the panel-area sample;
- 8 chooses one of several World luminaires.

The single-strategy outputs read only their own dimensions, so they share samples
with the mixture. The technique declares `surface_queries: 1` and
`visibility_queries: 1`.

New shader programs have `SliceSampling`-prefixed IDs and sources under
`slice_sampling_luminaire/main_shaders/`. The setting joins the manifest's Graph
settings, and existing values are kept.

Departures from the draft, also listed in `slice_sampling.slang`:

- The luminaire is the analytic panel of section 6.2, not a measured or learned
  fixture. It has no internal optics, and each tile's radiance is the guide
  itself, tinted.
- The tile tables are this template's own. The draft does not publish section
  6.4's parameters.
- Scene lights, mesh emitters and the environment do not light surfaces. A camera
  ray that misses the scene shows the environment.

Evidence:

- **Estimators.** `ludus_renderer_render_tests` (`[slice-sampling-luminaire]`)
  runs `slice_sampling.slang` in a test kernel at eight unoccluded receivers under
  two emission profiles of the Cornell room's luminaire. One is a new World
  luminaire's default; the other has no spread or twist,
  which gives a piecewise-constant auxiliary map with jumps, as in the draft's
  running example. Each case draws 262,144 samples of every proposal.
  The checks:
  - **Unbiasedness.** Slice sampling and the defensive mixture estimate the same
    unoccluded irradiance as uniform panel area within five combined standard
    errors (Proposition 1, Eq. 15). Uniform panel area is evaluated in the area
    measure, without the slope Jacobian.
  - **Normalizer.** The seed weight `W` and `f / b` under uniform area estimate
    the same normalizer `Z` (Eq. 14).
  - **Replay.** Replaying a slice sample's seed from its slope reproduces its
    `W` (section 5).
  - **Variance.** Uniform panel area's relative variance must be at least 10
    times the mixture's. It must be at least 50 times slice sampling's for
    receivers inside a footprint, and 10 times near an edge, where null seeds
    add variance.

  On Apple M5, all 16 cases agree and no replay differs. Lit receivers inside a
  footprint have a relative variance of 0.005–0.28 for slice sampling and
  0.11–0.41 for the mixture, against 23–96 for uniform area. Near a footprint's
  edge in the second profile, 57% and 82% of seeds have no root, and slice
  sampling's relative variance rises to 1.3 and 4.8, against 58 and 131. The
  test takes under a second.
- **Template.** `ludus_render_graph_ray_tests` runs as its own CTest entry,
  `ludus_render_graph_slice_sampling_luminaire_pixels`, in the Cornell room,
  whose scene authors a 0.7 m luminaire facing down at `y = 0.97`, just below the
  ceiling light. It checks that the template's three passes are compute-BVH ray
  passes with their own accumulation, and that no pixel shows the failure color.
  - **Means.** At 256 samples per pixel, the slice-sampling output must agree
    with the defensive mixture within 2%. Uniform area must agree within 15%,
    because tone mapping its still-noisy running means is biased. On Apple M5
    they agree within 0.05% and 0.4%.
  - **Error.** At 16 samples, against a 1024-sample image with an independent
    seed, the tone-mapped mean squared error is 3.8·10⁻⁴ for the mixture,
    3.4·10⁻⁴ for slice sampling and 6.2·10⁻³ for uniform area. The test
    requires both slice-sampling outputs to be at least four times lower.
  - **Scene data.** Without a luminaire only the ceiling light's own emission is
    seen. A luminaire moved onto the red left wall, facing the green wall, lights
    that wall instead of the floor, and two luminaires light the room more than
    either alone.
- **Editor.** `ludus_editor_tests` checks that the **Luminaire** preset reaches
  the scene with its Transform's frame and the schema's beam profile, survives
  imported-scene composition, outlines its panel, and moves with the viewport
  gizmo as one undoable edit. The luminaire check's tests cover a missing,
  misplaced and undersized panel and the fitted repairs.
- **Not covered.** Vulkan has not been run; it first runs in batch CI. There is no
  equal-time comparison and no comparison with tabulated or learned
  receiver-conditioned samplers, the draft's section 6.5. The exact mixture of
  tile-truncated Gaussians that section 6.4 prefers for this panel is not
  implemented. The path-space fixture from section 7 is a
  [separate template](#preview-two-rough-reflections-with-slice-sampling).

See the canonical
[package](../../modules/graphics/renderer/render_graphs/slice_sampling_luminaire/main.lurender.json).

## Preview two rough reflections with slice sampling

In **Renderer → New Render Graph → Template**, choose **Rough pair slice
sampling — analytic fixture**. The graph opens on **Default**, which reuses
cached paths across horizontal receiver pairs. Use the configuration picker
to select **FreshSlice** and compare with one fresh draw per receiver.
The CLI equivalent is:

```bash
ludus render-graph new graphs/RoughPair --template rough-pair-slice --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. The template requires Metal or Vulkan compute.
It runs on a built-in analytic fixture with a fixed light endpoint and two
rough patches. The image is a grid of receiver integrals. World geometry,
materials, lights and camera pose are outside this fixture. Each configuration
accumulates up to 4096 samples before tone mapping, at one quarter of the
drawable width and height by default.

To reuse the cached configuration in another graph, find the same entry
in **Quick Add** or **Apply Configuration Template**. Wire a **Scene**,
**View**, and **ColorTexture** into the imported subgraph. Send its `color`
output through **Accumulate → ToneMap** to an **Export**. The Scene and View
ports are required by the scene compute profile. The first pass fills a
target-sized path buffer, and the second uses its own path and one shifted
neighbor path with balance MIS. The last column of an odd-width target
uses fresh slicing. Edit the analytic fixture in
`main_shaders/rough_pair_transport.luslh` in the generated package.

Use **Capture** in the **Reference** window to read the linear estimate for either graph
configuration. The [CPU/GPU benchmark](benchmark-scenes.md#coupled-two-rough-reflection-sampler)
shares the transport code. Its equal-time measurements use a workgroup
cache. The authored graph uses two ordered passes and a graph Buffer, so
those timings do not measure this template's dispatch or buffer costs.

## Sample lights along lines

The **Line sampling — visible chords of area lights** template (`line-sampling`)
estimates first-hit direct lighting from emissive triangles with one line sample
instead of one point sample. It is the surface-area line estimator of Niels Billen
and Philip Dutré,
[*Line Sampling for Direct Illumination*, Computer Graphics Forum 35(4), EGSR 2016](https://doi.org/10/f84z2h),
in the joint-density form of Katherine Salesin and Wojciech Jarosz,
[*Combining Point and Line Samples for Direct Illumination*, Computer Graphics Forum 38(4), EGSR 2019, pp. 159–169](https://doi.org/10.1111/cgf.13779),
section 4. Create it from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Lines --template line-sampling --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. A `wgsl`-only package is rejected with a `Capability`
diagnostic that names Metal or Vulkan compute. **Apply Configuration Template...**
and Quick Add also offer the `LineSampling` configuration. It has the `scene`,
`view` and `color` inputs of the
[compute ray-tracing template](#use-the-compute-ray-tracing-template), a required
`color` output and an optional `visibleFraction` output.

Every pass selects the `TriangleLoop` traversal, so this is a compute ray-tracing
package: it needs Metal or Vulkan compute but no hardware ray tracing. Its registry
requirement is `compute-ray-tracing`, shown as "Metal or Vulkan compute".

It reuses the compute ray-tracing template's `primary` pass and 32-byte hit
record, then runs two shade passes over every pixel. Both read the random
dimensions `[2, 7)`: light selection, three light-shape coordinates, then the
position along the chord. `shadeVisibleFraction` reads the first four only, so it
builds the same chord as `shade` for every sample.

| Pipeline node | Function in `main_shaders/shade.slang` | Estimate | Output |
| --- | --- | --- | --- |
| `shade` | `ShadeLineSampling` | Emission plus one line sample in direction `U` | `color` → `output` export |
| `shadeVisibleFraction` | `ShadeVisibleFraction` | The same chord's visible fraction `L_visible / c`, as gray | `visibleFraction` → `visibleFractionOutput` |

Each output has its own **Accumulate → ToneMap → Export** chain in the main graph.
The viewport shows `color` by default; choose `visibleFractionOutput` in its output
selector to see where the query finds penumbra and umbra. Accumulated,
`visibleFraction` is the mean visible fraction of the chords, between 0 and 1. It is
**not radiance**: it is 1 where the selected emitters are unoccluded and 0 in umbra,
and it is 0 for non-mesh lights. ToneMap still applies to it, so decode the export
before reading values.

The **line strategy** in `main_shaders/line_sampling.slang`:

1. selects a light with `SelectLight` and draws an area-uniform point on it with
   `SampleIncidentLight`;
2. for a mesh light, forms the chord of that point's triangle along the triangle's
   first edge (`U`), with length `c`;
3. finds the chord's visible intervals with `FindVisibleLineIntervals`;
4. draws a point uniformly by length over them, or contributes zero when none
   remain;
5. weights it by the joint area density `P(light) * c / (A_light * L_visible)`,
   converted to solid angle, where `A_light` is the emitter's area and `L_visible`
   the visible length.

The area point already has chord-offset density `c / A_T`, so no extra inversion is
needed. With no occluder the density equals `EvaluateLightPdfSolidAngle` for the
same point. If the result reports masked occluders, the drawn point is confirmed
with `TestVisibility`. A directional, point, spot or environment light keeps the
ordinary point proposal and its shadow ray. A receiver in an emitter's own plane
receives nothing from it. A chord shorter than `SCENE_UNIT_TOLERANCE`, which the
line query rejects, is not queried and contributes nothing either. An example is
the zero-length chord through a vertex where the line leaves the triangle at once.
Emission is evaluated at the drawn point, so textured
emission is integrated but not importance sampled. There is no indirect bounce.

Steps 2 and 4 use the scene interface's emitter chords (`emitter_chord.slang`),
which the [point-and-line template](#combine-point-and-line-samples) shares.
`TryMakeSceneEmitterChord(triangle, barycentric, alongWorld, chord)` builds the
`SceneEmitterChord` through a point along a direction in the triangle's plane, as a
`LineSegment` for `FindVisibleLineIntervals` with its end barycentrics and length.
It fails for an invalid or degenerate triangle. `IsSceneEmitterChordQueryable`
rejects a chord shorter than `SCENE_UNIT_TOLERANCE`, and
`GetSceneEmitterChordBarycentric(chord, t)` maps a chord parameter back to the
triangle. `EmitterLineProposal` records one line strategy's draws.

The scene interface declares `surface_queries: 1` (the primary hit),
`visibility_queries: 1` (a masked confirmation or a non-mesh shadow ray) and
`line_queries: 1`. The template has no Graph settings.

New shader programs have `LineSampling`-prefixed IDs (`LineSamplingPrimary`,
`LineSamplingShadeLineSampling`, `LineSamplingShadeVisibleFraction`) and sources
under `line_sampling/main_shaders/`. The shared ray technique is extended as for
the compute ray-tracing template, and its `line_queries` rises to at least 1.

Scope and limits. Lines are chords of one emitter triangle in one direction;
chords across coplanar triangles and the paper's solid-angle strategy are not part
of this template. The paper's second line direction and MIS with BSDF samples are in
the [point-and-line template](#combine-point-and-line-samples). Line queries walk
the packed BVH ([Find the visible parts of a segment](render-graph-authoring.md#find-the-visible-parts-of-a-segment)),
but the template's rays use `TriangleLoop`, which scans every triangle, so for large
scenes set each pass's `invocation.traversal` to `ComputeBvh`.

`ludus_render_graph_ray_tests` renders the template in the Cornell-box-style room on
Metal with the triangle loop:

- `color` converges to the light-sampling output of the
  [Veach and Guibas template](#compare-light-and-bsdf-sampling-with-mis), cooked with
  every pass on the triangle loop, within 2% at 256 samples per pixel;
- `visibleFraction` is 1 on a fully lit floor region and 0 in the umbra of the
  block;
- both outputs are byte-identical, after one sample and after 64, to the template
  cooked with `line_traversal` `"TriangleLoop"`.

The query itself is tested against analytic intervals by the
[line visibility fixture](../../tests/sdk_consumer/rg2/line_visibility/main.lurender.json),
under both ray strategies and both line traversals, whose readouts must agree byte
for byte. Vulkan has not been run for this template.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/line_sampling/main.lurender.json).

## Combine point and line samples

The **Salesin & Jarosz — point and line samples with MIS** template
(`salesin-jarosz-lines`) combines BSDF samples with line samples in two directions
by multiple importance sampling. It follows Katherine Salesin and Wojciech Jarosz,
[*Combining Point and Line Samples for Direct Illumination*, Computer Graphics Forum 38(4), EGSR 2019, pp. 159–169](https://doi.org/10.1111/cgf.13779),
section 4.2: a line sample is a point sample with the joint density
`p(u, v) = p(v) p(u | v)`, so it can be weighted against any other point
strategy. The weights are the balance and power heuristics of
[Veach and Guibas](#compare-light-and-bsdf-sampling-with-mis), and each line is the
surface-area line estimator of [the line-sampling template](#sample-lights-along-lines).
Create it from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/PointLine --template salesin-jarosz-lines --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. A `wgsl`-only package is rejected with a `Capability`
diagnostic that names Metal or Vulkan compute. **Apply Configuration Template...**
and Quick Add also offer the `PointLineMis` configuration. It has the `scene`, `view`
and `color` inputs of the
[compute ray-tracing template](#use-the-compute-ray-tracing-template), a required
`color` output and optional `lineSampling` and `pointSampling` outputs. Every pass
selects the `TriangleLoop` traversal, so the package needs Metal or Vulkan compute
but no hardware ray tracing (registry requirement `compute-ray-tracing`).

It reuses the `primary` pass and 32-byte hit record, then runs three shade passes
over every pixel. All three read one random layout:

| Dimensions | Draws |
| --- | --- |
| 2–5 | line `U`: light selection and three `SampleIncidentLight` shape coordinates |
| 6 | line `U`: position along the visible intervals |
| 7–10 | line `V`: light selection and three shape coordinates |
| 11 | line `V`: position along the visible intervals |
| 12–14 | `SampleStandardBsdf`: lobe, radius and angle |

`shadePoints` draws its area-light point from dimensions 2–5, so its point is the
one that seeds the `U` chord in the other passes, and every image shares the same
BSDF samples.

| Pipeline node | Function in `main_shaders/shade.slang` | Estimate | Output |
| --- | --- | --- | --- |
| `shade` | `ShadeMultipleImportance` | Emission plus a BSDF sample, a line `U` sample and a line `V` sample, each weighted against the other two | `color` → `output` export |
| `shadeLines` | `ShadeLineSampling` | Emission plus the two line samples, each weighted against the other | `lineSampling` → `lineSamplingOutput` |
| `shadePoints` | `ShadePointSampling` | Emission plus a BSDF sample and an area-light point sample, each weighted against the other | `pointSampling` → `pointSamplingOutput` |

Each output has its own **Accumulate → ToneMap → Export** chain. The viewport shows
the combined image first; choose `lineSamplingOutput` or `pointSamplingOutput` in
its output selector to compare. `pointSampling` is the
[Veach and Guibas](#compare-light-and-bsdf-sampling-with-mis) estimator with the
light strategy drawing area points, so it is the baseline the line samples improve
on.

**Line strategies.** `main_shaders/line_sampling.slang` extends the line-sampling
strategy to two directions on the selected emitter triangle `T`: `U` along its first
edge and `V = cross(n, U)` across it, in its plane. Each draws a chord through an
area-uniform point, finds the chord's visible intervals with
`FindVisibleLineIntervals`, draws a point uniformly by length over them and weights
it by the joint density `P(light) * c / (A_light * L_visible)`, converted to solid
angle. `EvaluateLineDensity` gives a strategy's density at a point drawn by another
strategy: it builds the chord through that point in its own direction, runs a line
query, and returns the joint density if the point lies in a visible interval and
zero otherwise. A sample therefore costs a line query for each other line strategy
that weights it. With no occluder both densities equal `EvaluateLightPdfSolidAngle`
for the same point. A chord shorter than `SCENE_UNIT_TOLERANCE` is never queried.
Its strategy proposes nothing there, and its density there is zero. An example
is the zero-length `V` chord through a vertex with an acute angle, which an area
point reaches when its radial draw is exactly zero. BSDF sampling still covers
those points in `color`.

**Weights.** `ComputeMisWeight(sampledDensity, otherDensity0, otherDensity1)` in
`main_shaders/multiple_importance.slang` calls FoundationMath's
[`ComputeMultipleImportanceWeight`](../modules/foundation/math.md#multiple-importance-sampling-weights). It is `p_s^β / (p_s^β + p_0^β + p_1^β)`, with
β = 1 for the balance heuristic and `POINT_LINE_MIS_POWER_EXPONENT` for the power heuristic. A
zero other density drops that strategy: `shadeLines` and `shadePoints` pass zero for
the strategy they omit, and a line strategy has zero density at a point that its
chord query finds occluded. For finite positive densities the three weights sum to
one, so the combined image converges to the same result as each other output.

**Other lights.** A directional, point, spot or environment light keeps the ordinary
point proposal in both line strategies, with its own density. The two line
strategies then propose such a sample with the same density, so each takes half of
it; BSDF sampling never reaches a delta light, and reaches the environment with
`EvaluateEnvironmentPdfSolidAngle`. A sample that crosses alpha-tested triangles is
confirmed with `TestVisibility`, as in the line-sampling template.

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `POINT_LINE_MIS_HEURISTIC` | `0` (balance) | `0`–`1` | `0` balance, `1` power |
| `POINT_LINE_MIS_POWER_EXPONENT` | `2` | `1`–`16` | Exponent β of the power heuristic |

Graph settings are shared by every configuration in a package, so these names carry the
template's prefix. The Veach & Guibas template's `MIS_HEURISTIC` has a different range
(`0`–`3`), and Apply Configuration Template rejects two definitions of one setting, so
both templates can be applied to the same package. Packages that imported this template
before the rename keep their copied sources and settings and build unchanged.

Balance is the paper's choice. Change the settings in Properties or with the
canvas's **Edit Graph Settings...** action. A value outside its range is rejected
when the package is built.

**Budgets.** Passes in one sequence share a scene interface, which declares the
maximum over the passes:

| Pass | Surface | Visibility | Line |
| --- | --- | --- | --- |
| `shade` | 1 | 2 | 6 |
| `shadeLines` | 0 | 2 | 4 |
| `shadePoints` | 1 | 1 | 0 |
| declared | 1 | 2 | 6 |

The two visibility queries are a masked confirmation or a non-mesh shadow ray, one
per line strategy. The six line queries in `shade` are each line sample's own chord,
the other direction's density at its point, and both densities at an emitter a BSDF
sample reaches.

New shader programs have `PointLine`-prefixed IDs (`PointLinePrimary`,
`PointLineShadeMultipleImportance`, `PointLineShadeLineSampling`,
`PointLineShadePointSampling`) and sources under `salesin_jarosz_lines/main_shaders/`.
The MIS settings join the manifest's Graph settings, and the shared ray technique's
`visibility_queries` and `line_queries` rise to at least the template's.

`ProposeLine` and `EvaluateLineDensity` run their line queries in `[noinline]`
functions that take the query context by value and return it through an `out`
parameter. Inlined at every call path, the ten line queries of the three shade
passes made the merged Metal stage exceed the 2 MiB generated-artifact limit. Slang
inlines a `[noinline]` function that has an `inout` parameter, so keep that shape if
you add another query site.

Scope and limits. Lines are chords of one emitter triangle; chords across coplanar
triangles, the paper's solid-angle line strategy (which needs parallelogram
emitters) and its discontinuity-smoothing heuristic (which needs stratified
samples) are not part of this template. Line samples cost line queries. Those walk
the packed BVH, but the template's rays use `TriangleLoop`, so for large scenes set
each pass's `invocation.traversal` to `ComputeBvh`. There is no indirect bounce.

`ludus_render_graph_ray_tests` renders the template on Metal with the triangle loop:

- A [weights and densities fixture](../../tests/sdk_consumer/rg2/point_line_densities/main.lurender.json),
  which includes the template's own `line_sampling.slang` and
  `multiple_importance.slang`, checks that the three weights sum to one over
  densities from zero to 1e12, under both heuristics, including a delta light
  shared by the two line strategies. With no occluder, each line strategy's density
  at an area point equals `EvaluateLightPdfSolidAngle` within the test's 1e-5
  relative tolerance (largest measured difference 9.6e-7). Chords through the
  light triangle's vertices raise no failure, and a rejected chord has zero
  density.
- In the Cornell-box-style room, where the block casts a penumbra from the
  two-triangle quad light, `color`, `lineSampling` and `pointSampling` converge to
  one mean within 2% at 256 samples per pixel under both heuristics, and match the
  light-sampling output of the Veach and Guibas template.
- With an analytic point light and a constant sky instead of the ceiling light, the
  three outputs converge to one mean in the same way.
- After 16 samples per pixel, `color` has less than half the mean squared error of
  `pointSampling` in the penumbra on the floor, against an independently seeded
  1024-sample image. The test reports the GPU time of each pass beside it. Line
  samples cost line queries, so this is an equal-sample comparison and supports no
  speed claim.
- All three outputs are byte-identical, after one sample and after 64, to the
  template cooked with `line_traversal` `"TriangleLoop"`.
- At equal GPU time the result reverses on this 14-triangle room. A `color` sample
  (primary plus `shade` pass) cost 6.4-6.6 times a `pointSampling` sample (primary
  plus `shadePoints`). With 102-106 samples in the time of 16, `pointSampling`
  reached a penumbra mean squared error of 9.9e-5, against 3.05e-4 for `color`.
  The hidden test `[.point-line-performance]` repeats this measurement.
- On the 500,000-triangle Sponza export under a 6 m square light, with every pass
  on `ComputeBvh`, a `color` sample cost 23-30 times a `pointSampling` sample in
  three runs. Line queries took most of that time. At equal GPU time
  `pointSampling` reached 7-9% of `color`'s penumbra mean squared error, against
  a 32,768-sample reference. The hidden test
  `[.point-line-large-scene-performance]` repeats this measurement. The
  [point-and-line design](../../.kiro/specs/point-line-direct-lighting/design.md#5-large-scene-equal-time-measurement)
  records the setup, the device and the clock variation. These two scenes on one
  Metal device support no general claim.

A masked occluder cannot be tested yet, because render-graph scenes cannot hold
alpha-tested triangles. Vulkan has not been run for this template.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/salesin_jarosz_lines/main.lurender.json).
