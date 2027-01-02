# Shared scene, material and lighting shader contract

Status: initial portable scene-ray interface implemented, October 20, 2026.
Read [author scene-aware ray shaders](../development/render-graph-authoring.md#author-scene-aware-ray-shaders)
for exact delivered manifest fields, signatures, material defaults/errors and
limits. The remaining design below records the broader shared-interface target;
its generic capability declarations, arbitrary payload grammar, raster-stage
bindings and selective accumulation reuse are not delivered by this initial
profile. The existing triangle-ray profile remains available. No NEE or bounce
integrator is supplied by the engine.

This document owns the shared scene shader API proposal. The
[render graph architecture](render-graph-authoring.md#shared-schemas-and-cpugpu-layout)
owns composition, schemas and packages; [Renderer](renderer-systems.md) owns
extraction, materials and sampling; [RHI](rhi-gdi.md) owns device resources and
submission. See the [current ray profile](../development/render-graph-authoring.md#execute-a-triangle-ray-pipeline)
for delivered behavior.

## Decision and author control

Expose a versioned, read-only SceneContext to explicitly opted-in shader stages.
It provides surface/material lookup, typed light enumeration, light proposals,
their matching probabilities, geometric visibility and raw intersection queries.
The engine does not run an integrator when this interface is selected.

Raygen becomes the user-authored sample driver. It can trace, dispatch the user's
closest-hit/miss functions, keep its own payload and drive a bounded loop.
Closest-hit can inspect materials, sample lights, issue visibility queries and
write a continuation into the user's payload. The user chooses the estimator,
BSDF, MIS weights, throughput, termination and bounce count. Standard BSDF and
light-sampling routines are optional primitives, not mandatory shading policy.
Templates can expose a project-owned draw and matching probability evaluator
through the proposed [renderer sampling contract](renderer-sampling.md#project-authored-proposals).

The initial target is `camera -> x0 -> light` plus
`camera -> x0 -> x1 -> light`: direct illumination and one intermediate surface
for indirect illumination. Shadow segments do not count as surface bounces.
This needs at most two closest-surface queries and two shadow queries per sample
when choosing one light at each surface. It does not require recursive callbacks.

## Snapshot and graph contract

A full Scene port binds one immutable extraction generation and selects Geometry,
Materials and Lights. The delivered editor can expand a direct Scene-to-pipeline
wire into typed members and preserve a selected subset in the compiled pass.
See [connect or expand a Scene bundle](../development/render-graph-authoring.md#connect-or-expand-a-scene-bundle)
for the current groups, dependency rules and canvas workflow. The finer capability
model below remains a broader target:

| Proposed capability | Shader access | Required data |
| --- | --- | --- |
| `SceneSurfacesV1` | Raygen, closest-hit, admitted raster stages | Instances, triangles, UVs, normals, material and emission references |
| `SceneMaterialsV1` | Same stages | Material records and retained texture views/sampler policy |
| `SceneLightsV1` | Same stages | All admitted analytic sources, geometric emitters and environment |
| `SceneLightSamplingV1` | Same stages | Named proposal distribution and probability lookup |
| `SceneVisibilityV1` | Only stages on a qualified traversal profile | Occlusion queries and robust ray construction |
| `SceneTraceV1` | Only stages on a qualified traversal profile | Closest-surface queries |
| `AuthoredRayCallbacksV1` | Raygen | Statically linked user closest-hit/miss functions |

Enumeration and material lookup do not imply ray-query support in raster stages.
A raster shader may read the same logical lights and materials on an admitted
profile; requesting visibility there requires separate backend qualification.
Unsupported requirements reject activation, rather than disappearing from Scene.

Evolve the Renderer submission boundary to a typed SceneSnapshotDescription with
borrowed mesh, instance, material, analytic-light, emitter and environment tables.
Use Ludus-owned bounded views. Update validates and consumes/copies the inputs
before returning; GPU preparation retains all referenced resource incarnations.
An explicit adapter preserves the current flat-item Update overload. Renderer
must not depend on GameplayWorld or the editor's Qt types.

Instance/material references are explicit: do not recover them from flat tint.
The editor adapter must carry authored lights, emission, normals, UVs and texture
references, which its current graph extraction omits. Share this extraction with
shipping callers; do not build an editor-only lighting path.

Every shader-visible table index is a uint32 within that generation. Diagnostic
source identities use a uint2 representation of the existing 64-bit identity;
identities are not array indices. Geometry, materials, emitter maps, proposal
tables and their counts publish atomically. Old generations and GPU leases remain
alive until all producer/consumer work completes. Indices cannot cross generations.

Do not reuse raster's eight-light selection or area-proxy selection as the source
of truth. All supported sources must be present. Enforce explicit table and byte
budgets before publication; an overflow rejects the candidate without truncation.
Declare limits once in the owning schema and expose device-admitted limits in the
build/runtime report. Initial numeric limits require the implementation's packing
and platform evidence; this proposal does not invent unverified new capacities.

## Mixed geometry queries (proposed v2)

See [the delivered v2 profile](../development/render-graph-authoring.md#query-scenes-through-interface-v2)
for supported calls. The [Stage 2 proposal](rendering-algorithms.md#resolve-one-choice-or-many)
uses these hit and exclusion rules when reducing project-defined collections.
The broader contract below includes proposed extensions.
Version 1 retains its triangle identity, callbacks,
primary records, budgets and exclusion rules. A v1 implementation can serve a
declared triangle subset through an adapter. Reject a v1 pass that claims an
entire mixed domain and would lose an instance. Never invent a triangle for a
procedural hit. A program must request triangle access explicitly to read corners
or barycentrics.

### Identity and reconstruction

The following are logical values. Version the query API, hit codec and package
reader independently. Do not reinterpret an existing 32-byte primary hit record.

| Value | Contract |
| --- | --- |
| Query view | Immutable scene generation, role, domain revision, prepared provider bindings and supported operations. Camera candidates also identify the view and supported ray family. |
| Primitive reference | Representation tag, instance index and representation-local primitive index, unique within the generation. Carry a stable source identity and local feature key for diagnostics and tie resolution across repacking. |
| Hit record | Result kind, primitive reference, distance along a unit world ray in metres, provider codec and bounded reconstruction data. Bind the buffer to the scene, view, sample, time, extent and codec revision. |
| Interaction | Reconstruct the incoming ray, position and conservative error, geometric and shading frames, sidedness, material slot, optional emitter and available texture coordinates. Missing required attributes fail admission. |
| Boundary reference | Owning primitive references, stable feature identity, oriented tangent, face directions, boundary response and valid parameter interval. Represent a line or ray with an explicit interval kind. |

A triangle codec can store barycentrics. A sphere can recover its local normal
from the ray, transform and distance. A signed distance field (SDF) must supply
a reproducible surface location, error bound and normal rule. Declare how many
payload words each codec needs and reject layouts beyond the selected profile.
A consumer validates the record against its bound generation and sample before
dereferencing it. A stale or failed record cannot become environment emission.
Use the same reconstruction for material, emission, offsets, picking and path
identity checks. Exclusions name actual primitives or incident faces, never all
instances using a material.

### Query behavior

Validate the ray interval and charge the shared invocation budget once per
logical query. Bound provider work separately, including traversal stacks,
candidate lists, marching steps and root counts. A provider returns a certified
result, an empty result or a failure. Preserve the first failure and invalidate
the sample. A renderer may skip work only when the answer is already proved.

- **Closest surface.** Use a common closed distance interval and coverage policy.
  Consider the nearest accepted hit from each eligible provider. A masked-out
  front hit must allow a farther hit in the same provider. Reduce by world
  distance, then stable source, instance and local feature identity for exact
  ties. Keep the far bound inclusive when tightening it. Compare raster depth
  only after reconstructing the same ray parameter. Refine ambiguous numerical
  intervals or reject the unsupported case.
- **Opaque visibility.** A certified blocker suffices. A clear answer requires
  every eligible provider to clear the segment. Ordered transmission through
  partially transparent boundaries needs a separate traversal contract.
- **Boundary enumeration.** Visit every distinct admitted feature once per
  connection in deterministic order. Coalesce shared mesh edges by declared
  topology and instance. Two coincident instances may be distinct. A proxy
  and its source need one declared owner. Visibility on both legs excludes
  only the incident faces under the endpoint rule. An empty set is valid.
  Unavailable boundary data and storage exhaustion are failures.

Keep finite representations in bounded structures. An unbounded plane or
half-plane can use a separate list with exact plane and local-domain tests.
Specify front/back behavior, parallel and coplanar cases and the rule on the
edge. Do not encode infinity with large proxy coordinates or nonfinite bounds.
For a bounded SDF require a conservative stepping bound under the actual
transform, including nonuniform scale, a declared tolerance in world metres,
and inside, tangent and degenerate-gradient tests. An exhausted march without
a certified answer fails. A distance evaluator alone cannot enumerate sharp
edges. An infinite surface also needs an explicit sampling domain or a
normalizable conditional distribution before it can be an area proposal.

The first v2 profile covers opaque surfaces and the existing masked triangle
policy. Compare mixed closest, occlusion and reconstruction queries with an
independent full scan. Include reversed provider order, identical distances,
two instances, clips, masked holes, mirrors, stale records, invalid intervals,
a forced failure and an empty representation. Reuse the
[scene and acceleration structure lifetime rules](renderer-systems.md#scene-and-acceleration-structure-ownership).

### Triangle provider status

The triangle provider and its v1 adapter ship as `scene_query.slang`
([issue 3682](https://github.com/The-Ludus-Project/Ludus/issues/3682)); usage is in
[Query scenes through interface v2](../development/render-graph-authoring.md#query-scenes-through-interface-v2).

| Contract value | Shipped triangle form |
| --- | --- |
| Query view | `SceneContext.Generation` and the `Representations` bit set (`LUDUS_SCENE_REPRESENTATION_TRIANGLES`). No role, domain revision or time binding yet. |
| Primitive reference | `ScenePrimitive`: kind, instance, packed triangle and generation. The interaction carries the stable source identity and the mesh-local primitive as feature key. |
| Hit record | `SceneHitRecord`, three `uint4` words in `scene_query_layout.h`, codec revision 1, triangle codec with two payload words. |
| Exact ties | World distance, then source identity, instance, mesh-local primitive and packed index (`SceneStableTieOrder`). v1 keeps its packed-order rule. |
| Mixed input | A v1 query on a view with another representation fails with `InterfaceVersion`; a v2 query on a view no provider serves fails with `InvalidArgument`. |

The analytic provider for spheres, unbounded planes, half-planes and planar masks ships as
`scene_analytic.slang` ([issue 3684](https://github.com/The-Ludus-Project/Ludus/issues/3684));
[Trace analytic spheres and planes](../development/render-graph-authoring.md#trace-analytic-spheres-and-planes)
owns its conventions, materials and limits. A package names its providers in
`scene_query_providers`. `TriangleScan` is the full-scan control of the BVH. The
sphere codec stores three payload words and the plane, half-plane and mask codecs two, so
codec revision 1 and the triangle form are unchanged.

A [planar mask](../development/render-graph-diffraction-templates.md#read-a-planar-mask-in-a-graph)
(kind and codec 7) keeps its boundaries in unused lanes of the analytic record, so the
record's size is unchanged. Closest and visibility queries, the edge list and both leg
tests read that one list. A cooked graph that serves masks declares
`SCENE_RESOURCE_PLANAR_MASK_QUERIES`; one without the bit refuses a scene with a mask
before drawing.

The [voxel provider](../development/render-graph-authoring.md#trace-voxel-grids)
uses all four payload words for the cell and entered face. The V1 CPU cell
oracle checks its hierarchical traversal independently. A voxel can emit on
a hit and has zero probability under the scene light proposal.

The [bounded field provider](../development/render-graph-authoring.md#trace-bounded-distance-fields)
([issue 3686](https://github.com/The-Ludus-Project/Ludus/issues/3686)) marches
rounded boxes within an authored step budget. Its codec stores the local position
in three payload words. An exhausted march or a hit without a normal is a query
failure, never a miss. No boundary feature model of a field exists.

v2 triangle queries take their traversal from that list, whatever the pass's
strategy, so the GPU records match the independent float64 full scan in
`scene_query_oracle.cpp` on each strategy. Native hardware traversal and ray path
capture of v2 queries ([#3707](https://github.com/The-Ludus-Project/Ludus/issues/3707)),
Vulkan Native, D3D12 and WebGPU qualification
([#3706](https://github.com/The-Ludus-Project/Ludus/issues/3706)) and boundary
references remain open.

Shared primary interaction resolution between hybrid raster visibility and
ray-only path tracing ships in `scene_query.slang` and `visibility_buffer.slang`
([issue 3687](https://github.com/The-Ludus-Project/Ludus/issues/3687)); usage,
contract validation and measured Apple M5 Metal parity/cost results are in
[Share primary interactions between hybrid visibility and ray-only paths](../development/render-graph-authoring.md#share-primary-interactions-between-hybrid-visibility-and-ray-only-paths).

## Surface and material values

The following are logical records. Generate physical C++/Slang layouts from one
schema and verify each target's offsets, strides and resource reflection. No host
pointer or native bool crosses the wire. SceneContext is a compiler-bound resource
bundle, not a device pointer or an independently mutable global.

| Logical record | Required fields and meaning |
| --- | --- |
| `SurfaceHit` | Incoming Ray; instance, mesh-local primitive, material and optional emitter indices; barycentric weights; PositionWorld; conservative PositionErrorWorld; DistanceWorld; unflipped GeometricNormalWorld; ShadingNormalWorld; tangent frame and UV; explicit front-face flag |
| `MaterialData` | Base-color factor, tint, metallic, perceptual roughness, emission factor, emission sidedness, texture references, UV transforms, normal scale and alpha domain |
| `MaterialSample` | Texture-resolved BaseColor, Metallic, Roughness, Emission, ShadingNormalWorld and alpha; raw data does not include lighting. A closure-program material also carries `ProgramOffset`, which the standard BSDF calls interpret |
| `LightReceiver` | PositionWorld, PositionErrorWorld, GeometricNormalWorld and ShadingNormalWorld; records the actual unoffset shading point |
| `TextureEvaluation` | Explicit mip policy; the same policy applies to camera hits, secondary hits and sampled emitter emission |
| `TriangleData` | Three world positions, geometric normal, world area, per-corner UVs, material index and source primitive mapping; no BVH-private offsets |

All positions/distances use world metres. Directions are finite unit vectors.
At a surface, both view and light directions point away from that surface.
Barycentrics weight vertices one and two; vertex zero has weight `1-u-v`.
Transform normals with the normal matrix. Establish outward orientation using
mesh winding and the existing transform/orientation policy, including reflected
instances. Preserve geometric versus shading normals; ray offsets and emission
sidedness use geometric normals, not a normal map. Never silently face-forward
one-sided emission. The first reflection profile rejects back-face reflection;
two-sided emission does not imply two-sided reflection.

Material evaluation decodes color/emission maps to the renderer's linear RGB
space, retains data maps as linear data and performs normal mapping consistently.
The traversal profile supports static opaque and alpha-masked triangles, reflection-only
metallic/roughness materials and explicit fixed texture mip evaluation. Missing
optional maps use their documented neutral factors; missing required attributes
or unsupported blended alpha/rough transmission/deformation rejects the scene profile.
Smooth `Dielectric` and `ThinDielectric` materials enter the profile; the reference
tracers render their transmission, and so do the render graph templates that
[treat glass](../development/render-graph-authoring.md#how-the-built-in-templates-treat-glass)
through `FollowSpecularChain` and `SampleStandardBsdfTransport`. Shaders without
transmission shade the record's legacy metallic/roughness fields.
`SceneShaderMaterial::IsAlphaMasked` and `AlphaCutoff` select the existing mask
domain in both the CPU oracle and GPU reference scene. Coverage multiplies base
texture alpha by interpolated vertex alpha before the inclusive cutoff test;
closest-hit and shadow queries use the same test. Raster color, G-buffer and shadow
passes receive the same mask state. In the clustered graph's optional
[depth prepass](../development/render-graph-authoring.md#check-masked-coverage-with-zprepass),
the opaque depth fragment needs no resource bindings. Masked draws retain the material's
base texture, sampler and uniforms for the shadow coverage fragment. An
incompatible coverage interface fails preparation before publication and
leaves the previous drawable view intact.
The editor reconstructs its retained mip bilinearly. The material API also
permits an explicit nearest sampler.

Deferred raster mesh lighting evaluates masked emission with the existing bounded
four-patch centroid rule for textured emitters, including base-texture and vertex
coverage at each sample. Subpatch cut-outs can be missed by that approximation;
the CPU oracle and GPU reference continue to test coverage at each actual query.

Raw material values remain inspectable even when the shader uses its own BRDF.
Optional EvaluateStandardBsdf/SampleStandardBsdf use the existing Renderer
reflection model and return f without cosine, the full mixture directional PDF
in inverse steradians, and an accepted/null-sample result. Never hide a selected
lobe probability or retry a null sample. Roughness floors and normal conventions
belong to the named BSDF profile; custom BRDFs provide their own matching sampler.

## Light sources and mesh emitters

The shader sees LightInfo records with kind, source identity and typed-record
index. Checked typed getters expose each source's parameters; do not infer kinds
from struct padding or renderer-private packed words.

| Kind | Data and evaluation semantics |
| --- | --- |
| Directional | Outgoing light direction and RGB illuminance; discrete direction |
| Point | PositionWorld, RGB intensity and range window; inverse-square attenuation |
| Spot | Point data plus outgoing direction and inner/outer cone cosines |
| MeshEmitter | Instance/material association and a set of actual nondegenerate world-space triangles; texture-aware emission and sidedness |
| Environment | At most one aggregate constant or HDR environment, orientation and evaluation/sampling profile; no geometry |

Reuse the engine's documented light units: directional lux, point/spot candela,
emission RGB nits, and the existing RGB lighting convention. This is not a new
spectral-to-photometric conversion. Point/spot range and cone windows remain
explicit features of the selected Renderer lighting profile; an experimental
shader can instead inspect the typed data and author another evaluation.

Represent rectangle/disk/other authored finite area sources by their explicitly
tessellated emitter geometry in V1. Preserve any associated visible geometry and
source identity. Report tessellation as an approximation; do not claim analytic
shape sampling. Raster AreaOneSided/AreaTwoSided DirectLight samples remain named
quadrature approximations. If a source has both those raster proxies and geometry,
register its geometry once for ray sampling and omit the proxies from that ray
distribution. Do not treat three quadrature points as three exact area lights.

Build an emitter per instance/material-slot group with a potentially nonzero
emission factor/map, not per triangle and not per unique mesh asset. Instancing
changes world area, position and normal. Keep every potentially emitting triangle
in that group's sampling support, including textured black regions as legitimate
zero samples. Sampling must use emission at the sampled UV. Skip exactly
zero-area imported triangles consistently in BVH and emitter construction, retain
source-to-packed mappings and report the skipped count. Nonfinite data rejects.
An emitter containing no positive-area triangles contributes no sampleable source.

Every emissive hit has an emitter index for reverse PDF lookup, or a documented
invalid index for a zero-emission surface. User-authored extra emission that is
not registered as a scene source has no competing NEE proposal: its light PDF is
zero. Scene source emission evaluation and hit emission evaluation must agree.

## Public shader operations

These are proposed logical signatures, not compilable declarations of today's
SDK. All indexed reads validate bounds; invalid indices latch invocation failure.
Empty light sets and zero-contribution proposals are ordinary results, not errors.

```text
GetSceneInfo(scene) -> counts, generation, admitted profiles
GetMaterial(scene, materialIndex) -> MaterialData
EvaluateMaterial(scene, hit, textureEvaluation) -> MaterialSample
EvaluateEmission(scene, hit, directionAwayWorld, textureEvaluation) -> float3
GetLightInfo(scene, lightIndex) -> LightInfo
GetDirectionalLight/GetPointLight/GetSpotLight/GetMeshEmitter/GetEnvironment(...)
GetEmitterTriangle(scene, emitterIndex, primitiveInEmitter) -> TriangleData
GetEmitterBounds(scene, emitterIndex) -> EmitterBounds

SelectLight(scene, distribution, receiver, selectionAddress) -> SelectedLight
EvaluateLightSelectionPmf(scene, distribution, receiver, lightIndex) -> float
SampleIncidentLight(scene, selectedLight, receiver, shapeSample) -> LightSample
EvaluateLightPdfSolidAngle(scene, distribution, receiver, emissionEndpoint) -> float
EvaluateEnvironment(scene, directionWorld, textureEvaluation) -> float3

TraceClosest(scene, inout queries, ray) -> {Surface, Miss, Failure} and SurfaceHit
TraceClosestExcludingTriangles(scene, inout queries, ray, excludedTriangles) -> same result
TestVisibility(scene, inout queries, receiver, lightSample) -> {Clear, Occluded, Failure}
SpawnSurfaceRay(hit, directionWorld, maximumDistanceWorld) -> Ray or Failure
TraceAndShade(scene, inout queries, ray, inout UserPayload) -> {Surface, Miss, Failure}
```

`TraceClosestExcludingTriangles` skips up to two packed indices returned by
`GetTriangle` for the same scene generation. Use `SCENE_INVALID_INDEX` for
either unused slot. A valid call consumes one surface query, including on a
miss. An out-of-range index fails the invocation. Exclusions are tested
before accepting a triangle, so another triangle at the same distance
remains eligible. `TestVisibilityExcludingTriangles` applies the same rule
to light connections from an explicit origin and uses the visibility budget.
Native query traversal checks excluded indices before committing a candidate.
Metal's hardware RT pipeline passes the two indices to its intersection callback
in a ray payload. ComputeBvh and TriangleLoop filter candidates in their own
traversal. A Custom traversal uses the built-in triangle loop for filtered rays.
With both slots unused, the selected traversal behaves as it does for
`TraceClosest`.

`RayLaunch.IsFullImageDispatch` is true only when the dispatched tile covers the
entire image. Algorithms with cross-pixel dependencies can explicitly reject
row-band capture instead of treating a partial map as a complete frame.

`LightInfo.EmitterIndex` is the `GetEmitter` / `GetEmitterTriangle` index of a mesh
source, and `SCENE_INVALID_INDEX` for every other kind and invalid source. Emission
samplers can use this checked mapping without interpreting packed scene offsets.


Expose resolved typed source data and a checked emitter-triangle iterator so
authors can implement their own selection/sampling. `GetEmitterBounds` adds
per-emitter world bounds computed once with the scene from the same
positive-area triangles: a sphere around their vertex bounding box, the cone of
their geometric normals (unit axis and the cosine of its half-angle, -1 when the
normals cancel or span every direction) and the material's emission sidedness.
A proposal can then weight each emitter in O(emitters) instead of iterating
every emitter triangle per receiver. The bounds only shape a proposal: sampling
and the reverse PMF must evaluate the same weight, which stays unbiased as long
as it is positive wherever the emitter can contribute. The default proposal is
optional. Its matched PDF routine applies only to that exact distribution;
custom proposals supply their own probabilities. SelectedLight records its
generation, distribution, source index and SelectionPmf. LightSample contains:

| Field | Contract |
| --- | --- |
| `HasSample` | False only for an ordinary empty/null proposal; output is initialized |
| `LightIndex`, endpoint identity | Source index and, for mesh samples, triangle/barycentric endpoint needed to evaluate emission/PDF |
| `DirectionWorld` | Unit receiver-to-source direction before numerical endpoint offsets |
| `IncidentCoefficient` | Unoccluded linear RGB Li for continuous sources; for delta sources, the coefficient after distance/range/cone evaluation |
| `SelectionPmf` | Probability of choosing the source, excluding its shape/direction sample |
| `ConditionalPdf` | Inverse-steradian density for continuous sources; sampled mass one for a delta source |
| `Measure` | `SolidAngle` or `Discrete`; no unitless ambiguity in MIS |
| `Endpoint` | Finite point/error/normal for mesh, point position for punctual, or explicit infinite endpoint for directional/environment |

IncidentCoefficient excludes receiver BRDF, receiver cosine, visibility, exposure
and division by sampling probabilities. It contains no hidden MIS weight.
For continuous sources Li contains no extra inverse-square factor; the solid-angle
PDF conversion accounts for geometry. For delta point/spot samples the coefficient
does include inverse-square attenuation. Do not multiply either case twice.

`TestVisibility` traces an occlusion segment without invoking authored shading.
With a `SurfaceHit`, it offsets the ray origin using that triangle's error bound.
With a world-space ray origin, it starts at that point. For a mesh
light it offsets the endpoint against the sample's direction, toward the position
the sample was taken from, and excludes the numerical endpoint from the segment.
Any endpoint with a valid `TriangleIndex` lies on a surface, and its segment ends
at the [surface endpoint bound](renderer-systems.md#exclude-a-shadow-rays-own-endpoint).
Another surface within that bound of the endpoint is ignored with it. Point and
spot lights, and any other endpoint without a triangle, end one representable
step early.
Offsetting toward the already offset ray origin would put both points on the same
side when the endpoint lies on the origin's own surface, leaving no unit direction. Other triangles of the same emitter can occlude.
An infinite endpoint traces to a conservative scene exit distance; this shadow
range is not the camera far plane. Surface secondary rays have their own explicit
maximum range. Finite transport cutoffs are reported as such, not exact infinity.
No hard-coded world epsilon is part of the public API.

### Edge visibility for diffraction

Choose the receiver from the geometry that owns the ray origin.

| Origin | Argument to `TestVisibility` | Treatment |
| --- | --- | --- |
| Reconstructed sensor or other triangle surface | `receiver = hit` | Existing `SurfaceHit` overload uses `SpawnSurfaceRay` |
| Free point, volume sample, deliberately offset point or caller-managed edge | `originWorld = pointWorld` | Existing explicit start in world metres, no inferred offset or exclusions |
| Interior diffraction point on a known mesh edge | `receiver = edgeHit` | Checked incident-face handling below |

Passing `hit.PositionWorld` alone discards the surface information needed
to avoid self-intersection. The [LUSL warning](shading-language.md#visibility-origin-warning) reports that mistake,
and its proposed quick fix will repair it. A diffraction point has no unique surface normal.
Keep its optical position and the identities of its incident faces together.

#### Construct a checked edge

Logical operations for the triangle scene interface, owned by Renderer.
`queries` is the invocation's existing `inout RayQueryContext`.
`MakeEdgeHit` and `IsEdgeHitCurrent` are implemented in
`scene_edge_hit.slang` with a binary64 CPU twin (issue 3941); see
[Check a diffraction point on a mesh edge](../development/wave-optics-rendering.md#check-a-diffraction-point-on-a-mesh-edge)
for use, limits and evidence. The two `EdgeHit` overloads of
`TestVisibility` and `TestVisibilityToEdge` are implemented in
`scene_edge_visibility.slang`, also with a CPU twin (issue 3942); see
[Test visibility at a diffraction point](../development/wave-optics-rendering.md#test-visibility-at-a-diffraction-point).

```text
MakeEdgeHit(scene, triangleIndex, beginCorner, endCorner, pointWorld, out EdgeHit outEdgeHit) -> WaveQuery
TestVisibility(scene, inout queries, EdgeHit receiver, IncidentLightSample light) -> SceneQuery
TestVisibility(scene, inout queries, EdgeHit receiver, LightSample light) -> SceneQuery
TestVisibilityToEdge(scene, inout queries, SurfaceHit receiver, EdgeHit edge) -> SceneQuery
```

1. Start with a packed `GetTriangle` index and two distinct local corner
   indices in [0, 2]. Use the endpoints and opposite corners with
   `TryMakeUtdEdge` and take the unshifted `PointWorld` from a diffracting
   `EvaluateUtdEdgeField` result. Retain the seed triangle and corner pair.
   `UtdEdge` and `UtdEdgeField` alone carry no primitive identity.
   Silhouette and exterior-sector admission stay with the UTD solver.
2. Resolve the complete adjacency in the same scene generation. Share the
   UTD corner matching and bounded geometry hierarchy walk, including
   faces outside the current interaction region. Match both world corners
   bitwise in either order within one instance. Check instance identity
   from packed scene data inside Renderer. Never weld nearby positions,
   merge coincident instances or accept a caller's arbitrary skip list.
   Classify one opaque incident face as a knife edge and two as a wedge.
   Reject duplicate or flat faces, ambiguous topology, masked incident
   faces and three or more owners. Other instances remain occluders.
   Analytic boundaries, mixed providers and edge-to-edge chains are
   outside this first overload. The
   [virtual detector](../development/render-graph-diffraction-templates.md#measure-a-field-on-a-virtual-detector)
   tests the legs of a half-plane's or planar mask's unbounded edges itself.
3. Check finite coordinates, nondegenerate geometry and the projected
   along-edge interval and perpendicular residual using bounds from the
   triangle positions and reconstruction arithmetic. Require agreement
   with the line and a strictly interior interval clear of **both** ends.
   Reject off-edge input. An interval touching a vertex requires corner
   diffraction, outside this profile. Never clamp to an endpoint.
4. On `WaveQuery::Ready`, publish an invocation-local `EdgeHit` with
   `PositionWorld` (the original point), componentwise position error
   in metres, generation, instance, seed corners and one or two packed
   triangle indices in deterministic order. Fill the unused slot with
   `SCENE_INVALID_INDEX`. Clear the output on `Invalid` (bad data),
   `Unsupported` (outside this profile) or `Capacity` (incomplete search).
   Construction spends no ray query. Bound and measure hierarchy visits
   and stack use separately. At use, validate generation and membership
   against the scene, including completeness if fields can be edited.

#### Test the three connections

Let S be the sampled source, Q the edge point and R the sensor hit. For
finite sources keep the **same S** throughout a connection. A sample's
direction, sidedness and distance must be evaluated for its actual start.

| Path | Query and numerical endpoints |
| --- | --- |
| Direct S–R | Use `TestVisibility` from R with the surface overload and a sample at R. Apply no edge exclusions. |
| Incident S–Q | Trace from Q toward S with the new overload. For a point source aim at its position. For a mesh sample offset the sampled triangle toward Q. For an infinite sample use its direction and scene exit range. Adapt legacy samples through the same endpoint code. |
| Diffracted Q–R | Use `TestVisibilityToEdge` from R toward Q. Spawn at R with `SpawnSurfaceRay` toward the geometric Q, then aim at Q. Q is the terminal edge. No artificial emitter or light PDF is required. |

For finite segments recompute direction and length from the numerical
endpoints, excluding the terminal point as in `MakeSceneShadowRay`: S on a mesh
ends at the surface bound, while a point source and Q end one step early.
Keep Q on the edge. Handle residual self-hits at either end by identity.
For each incident face bound the signed distance of Q from its plane
and the directional dot product with its geometric normal, including
roundoff. For a transverse ray, dividing the distance bound by the lower
bound on the absolute dot product bounds the possible contact distance
from Q. Require that bound to be smaller than the distance to either
edge vertex and the contact interval to be disjoint from the opposite
endpoint's error interval. A straight ray can then meet that
planar face only there. Only in that case may the existing two-slot
triangle filter skip the face throughout traversal. Reuse the filtered
trace behind `TestVisibilityExcludingTriangles` without changing its
explicit whole-ray semantics.

Fail explicitly for unresolved grazing, coplanar travel, collapsed or
overlapping endpoints and unsupported geometry. Never increase a global
minimum distance, move Q along an averaged normal or drop a whole mesh.
Every unrelated candidate remains eligible, even at a tie or inside
the contact interval. Apply ordinary mask coverage. If precision cannot
separate a real blocker from a numerical endpoint, refine or fail.

The implementation fixes these choices:

- **Order of checks.** An earlier failure, the light sample, the budget and the
  interface version come first, as for every visibility query. Then an
  `EdgeHit` that was never published is `InvalidArgument`, and one of another
  generation is `HitRecord`.
- **Membership.** Each query resolves the edge again through the hierarchy
  walk and compares every stored identity, so it also finds a face that the
  record omits. A mismatch is `HitRecord`, a full stack is `Traversal`.
- **Contact radius.** The distance bound of the traced line from the edge is
  the length of the recomputed position error. The sensor leg adds
  `gamma(16) T` for a rounded direction over its length `T`.
- **Contact bound.** A face is one half of its plane, so a line leaves it by
  its angle with the plane or by receding from the edge within the plane. The
  radius divided by the larger of `|n . D|` and `-m . D`, less its rounding
  bound, limits the contact, where `D` leaves the edge, `n` is the unit normal
  and `m` the unit in-plane direction into the face. Legs that travel within
  the plane away from the face are therefore admitted. Travel into it or along
  the edge is not.
- **Other surfaces at the edge.** Any other triangle within the error bounds of
  Q fails with `InvalidRay`: a coincident instance, a crossing surface or a
  T-junction may lie on either side of Q. Beyond those bounds every triangle is
  an ordinary occluder.

Each traced leg consumes one visibility query, including a miss, and no
surface query. Preserve existing validation, budget checks and first
latched failure. `Miss` means clear, `Surface` means blocked and
`Failure` invalidates the sample. Report unsupported cases at construction
or latch a specific query failure with a repair at use. A leg rejected
before its trace consumes no query. A blocked direct
path removes only the ballistic term. Add a diffracted field only for an
admitted edge with **both** legs clear. A blocked leg removes only that
edge. An ordinary non-diffracting candidate contributes zero. Never use
failure as a shadow or a substitute for visibility.

Use geometric S, Q and R for the [UTD field](../development/wave-optics-rendering.md#utd-edge-diffraction-connections),
including spreading and the stable equivalent of
`|S-Q| + |Q-R| - |S-R|` for relative phase. Keep the plane-wave limit
for distant illumination. Numerical ray lengths and the shadow range
never enter phase, sampling probabilities or attenuation.

#### Acceptance boundary

- Exercise knife edges and wedges in both orientations, reversed corners,
  both vertex limits, resolvable grazing and indeterminate cases. Cover
  stale and forged identities, nonmanifold input, capacity and budget
  failures. Place an independent blocker on each leg in turn, including
  a nearby parallel sheet, equal-distance candidate, mask and second
  instance. Repeat across scales, translations and filtered traversals.
- Use `tests/scenes/diffraction/single-slit.luscene.json` with the point
  source, 5 cm opening and 5 mm wavelength. Load the wall through
  `LoadVisibilitySurface`. Compare the raw call, its applied fix and a
  handwritten surface call at fixed points inside and outside the direct
  strip. Require the corrected visibility mask to match the geometric
  oracle away from boundaries, even on devices where the raw call happens
  to work. Check that a blocked direct path can retain diffracted power.
  Compare GPU leg classifications, complex fields and raw linear power
  against a matched CPU oracle with declared tolerances.
  Vary numerical offsets with geometry fixed to detect phase drift.
- Preserve existing overloads, explicit exclusions and copied graph
  sources. Edit `scene_shader.lusl` and its public imports in
  `scene_shader.luslh`. [Regenerate the Slang module](shading-language.md#changing-a-shared-helper)
  and verify reflection, Shader API, signature help, source
  staging and a clean installed SDK consumer. Record evidence and gaps
  [per backend and capability](../development/gpu-coverage-ledger.md).

## Proposal probabilities and estimator rules

V1 ships a deterministic UniformSources distribution: choose among admitted
analytic sources, mesh-emitter groups and the optional aggregate environment
with PMF `1 / sourceCount`. Selection uses the existing addressed bounded-integer
sampler. Within a mesh emitter choose a triangle proportional to its positive
world-space area, then sample uniformly on that triangle. If the group's total
area is A, conditional area density is `1/A`; splitting a triangle does not change
the group's selection probability or spatial density. A constant environment has
uniform-sphere directional sampling, density `1/(4*pi)`. An HDR environment is
sampled in proportion to texel luminance times solid angle
([Sample the environment](../development/render-graph-authoring.md#sample-the-environment)),
so its density depends on the direction. Other distributions can be added by
versioned policy, without changing the meaning of the PDF API.

For a sampled emitter endpoint y seen from receiver x, let d be its distance and
c be the absolute emitter geometric-normal cosine. The continuous joint density
is `pLight = SelectionPmf * (1/A) * d*d / c`. Zero c or coincident endpoints
produce an ordinary zero sample. Back-side one-sided emission is zero without
resampling or renormalizing; two-sided emission changes emitted radiance, not A.
EvaluateLightPdfSolidAngle returns that same joint density for the exact hit
endpoint and same distribution/receiver. It is an endpoint-specific PDF, not a
sum over occluded emitter intersections sharing one direction.

An authored NEE estimator may compute
`f * IncidentCoefficient * receiverCosine * visibility / (SelectionPmf * ConditionalPdf)`.
For delta lights the denominator is a probability mass; a continuous BSDF cannot
compete and the MIS weight is one. Evaluating a delta source's solid-angle PDF
returns zero. For non-delta light/BSDF samples use probabilities in the same
measure and include sample counts when using more than one proposal.

When a BSDF continuation hits an emitter, the user can obtain its light PDF from
the previous unoffset receiver and apply the complementary MIS weight. Primary
visible emission has weight one. Environment misses follow the same rule for the
aggregate environment. Neither engine callbacks nor emission helpers apply MIS.

**Terminal-vertex rule:** if x1 performs NEE but the algorithm never samples a
BSDF continuation from x1, its light estimate has weight one. Comparing against
a hypothetical BSDF sample would lose energy. At x0 the actual x0-to-x1 ray can
compete for emitter/environment hits, so MIS there is valid. Alternatively, the
author can implement NEE-only direct illumination and omit competing non-delta
emitter-hit terms. The contract permits both algorithms and supplies their data.

Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, *Physically Based Rendering:
From Theory to Implementation*, fourth edition (2023), sections
[12.1, Light Interface](https://pbr-book.org/4ed/Light_Sources/Light_Interface),
[12.6, Light Sampling](https://pbr-book.org/4ed/Light_Sources/Light_Sampling), and
[13.4, A Better Path Tracer](https://pbr-book.org/4ed/Light_Transport_I_Surface_Reflection/A_Better_Path_Tracer),
for separating source selection, incident-light proposals and same-measure MIS.
This proposal adapts those boundaries to the existing finite-range RGB Renderer
and portable authored shader callbacks; it does not adopt PBRT's class hierarchy
or prescribe its integrator.

## Raygen and closest-hit linking

Introduce a distinct `AuthoredSceneRayV1` profile. Do not change the meaning of
the legacy `Ray GenerateRay(RayLaunch)` signature: it cannot express the requested
sample driver. The new recipe assigns three user functions and one user-defined
shader-local payload type:

```text
float3 UserRaygen(SceneContext scene, RayLaunch launch, inout RayQueryContext queries)
void UserClosestHit(SceneContext scene, SurfaceHit hit,
                    inout RayQueryContext queries, inout UserPayload payload)
void UserMiss(SceneContext scene, Ray ray,
              inout RayQueryContext queries, inout UserPayload payload)
```

RayLaunch contains pixel/extent, camera data, SampleIndex, Seed and an addressed
random-sampling interface. Expose subpixel samples and camera-ray construction;
the shader chooses jitter versus center rays. The sample index advances only
when that invocation's complete sample is accepted. UserPayload is defined in a
package-local shared Slang source, carries only bounded plain shader-local values
and is initialized by the author. Its compiled size is admitted against an
explicit local-payload budget; it is not a serialized CPU or native RT payload.

Its camera data holds `CameraClipToWorld` and the eye-relative `CameraClipToEye`,
which maps clip space to world axes with the origin at `CameraPositionWorld`.
Build camera rays from `CameraClipToEye` and add the eye last, as `MakeCameraRay`
and the wrapper's `CameraRay` do. A float32 world-space inverse of a camera far
from the world origin with a centimetre near plane carries eye-times-w terms that
move its ray directions a sizeable fraction of a pixel off the raster projection
(issue #1761), which a visibility-buffer reconstruction reports as a missed
triangle. The renderer packs one eye-relative matrix for the graph kernels, the
GPU preview and RT1 alike; RT1's CPU oracle builds the same ray.

Use `TryMakeCameraRayFromWorldPosition(launch, positionWorld, ray)` to reconstruct
a camera ray through a known position in world metres. It uses the same near and
far clip distances as `MakeCameraRay`, with an eye origin for perspective cameras
and a near-plane origin for orthographic cameras. Positions outside the image
are valid. The helper returns false and clears the output if the projection is
undefined or the position is at or behind a perspective camera.

The overload `TryMakeCameraRayFromWorldPosition(launch, positionWorld, ray, positionClip)`
also returns the projected `x/w` and `y/w`. It clears both outputs on failure.
To find the destination pixel in an image dispatch, map the projected position to
top-left-origin UVs, reject UVs outside `[0, 1)` on either axis, then scale by the
full image extent. Check the hit's distance against the returned ray's clip
distances when the contribution must lie inside the camera frustum.

```slang
Ray cameraRay;
float2 positionClip;
if (TryMakeCameraRayFromWorldPosition(launch, hit.PositionWorld, cameraRay, positionClip) == false)
    return float3(0);

float2 positionUv = float2(positionClip.x + 1, 1 - positionClip.y) * 0.5;
if (any(positionUv < 0) == true || any(positionUv >= 1) == true)
    return float3(0);

uint2 positionPixel = min(uint2(positionUv * float2(launch.ExtentPixel)), launch.ExtentPixel - 1);
```

RayQueryContext is a separate invocation-local mutable context initialized once
by the generated wrapper. It carries query counters and the failure latch;
every query and callback forwards that same context by inout reference. Scene
buffers remain read-only. The public contract does not permit constructing,
resetting or copying this context into independent budgets. The linker validates
its forwarding in the supported callback profile; this is an API correctness
check, not a security boundary against arbitrary device code.

TraceAndShade is generated after the three function declarations are known. It
performs one TraceClosest, calls the selected user closest-hit or miss function
once, and returns status. Only raygen may call TraceAndShade; reject callbacks
that dispatch it directly or indirectly and reject recursive call graphs.
Closest-hit may call TraceClosest for raw queries or TestVisibility, but those
queries do not recursively dispatch user shading. This is ordinary linked
compute code on the current portable BVH profile, not an implied DXR/Vulkan
shader table or hardware traversal guarantee.

Ray callbacks may also be assigned as a complete set to a scene ComputePipeline.
The query boundary owns strategy dispatch: callback sources and ScenePayload do not
change between triangle-loop intersections and native queries. Strategy is part of
the cooked callback variant, so shared program IDs do not imply shared traversal.
See the [authoring contract](../development/render-graph-authoring.md#reuse-ray-callbacks-in-compute-pipelines)
for defaults, selection and the separate native-query versus ordinary-compute requirements.

The following is author-owned pseudocode. UserEstimateDirect, UserHandleEmission
and UserChooseContinuation are deliberately not engine helper implementations:

```text
UserRaygen(scene, launch, queries):
    payload = initialize radiance=0, throughput=1, sample address, depth=0
    ray = construct chosen camera ray from launch
    for depth in [0, 1]:
        payload.depth = depth
        payload.continue = false
        require TraceAndShade(scene, queries, ray, payload) != Failure
        if payload.continue == false: break
        ray = payload.nextRay
    return payload.radiance

UserClosestHit(scene, hit, queries, payload):
    material = EvaluateMaterial(scene, hit, chosenMipPolicy)
    UserHandleEmission(hit, material, payload)  // primary or previous-vertex MIS
    canContinue = payload.depth == 0
    direct = UserEstimateDirect(scene, queries, hit, material, payload, canContinue)
    payload.radiance += payload.throughput * direct
    if canContinue:
        UserChooseContinuation(scene, hit, material, payload)
        // update throughput by f*cos/pdf; retain previous receiver and pdf
        // use SpawnSurfaceRay; set continue only for an accepted BSDF sample

UserMiss(scene, ray, queries, payload):
    // evaluate the environment and apply the author's previous-vertex MIS
    payload.continue = false
```

canContinue alone does not prove a competing estimator exists: UserEstimateDirect
must use the actual BSDF sampling strategy chosen by UserChooseContinuation.
An ordinary null BSDF sample is retained as zero contribution, not retried.
At the second hit, direct lighting uses the terminal-vertex rule above.

The engine owns only launch, resource binding, query-budget enforcement and
output publication. The recipe declares maximum surface and shadow queries per
sample; the initial one-bounce example requests two of each and callback depth
one. Query counters are per launch invocation and shared across linked helpers.
Exceeding a bound, invalid rays, out-of-range indexing, nonfinite/negative output
or traversal failure latches failure and does not commit a partial sample. A
miss, occluded segment or zero sample is distinct from failure. Runtime checks
do not claim to sandbox arbitrary infinite user shader loops.

## Build, history and rollout

Declare interface/profile version, Scene and View port mapping, required scene
capabilities, distribution/profile IDs, payload source/type, callback functions,
query bounds, texture policy and output/history policy in the manifest recipe.
The exact JSON spelling is a schema implementation task; these are required
semantics, not new fields silently accepted by today's parser.

Generate declarations and bindings from authoritative SDK schemas, with separate
logical and physical layout identities. Link user functions through the existing
offline package build and validate the emitted compute interface. Reflection
must cover all reachable declared scene resources; conservative declared read
sets become actual RHI graph uses and lifetime dependencies. Pipeline nodes do
not wire internal table buffers individually. Shader files cannot reach the
private GPU-preview buffers through an undocumented include.

Record geometry, material/texture, light/emitter/distribution, camera, shader,
sampling and texture-policy identities in the accumulation key. A change resets
linear floating-point history; increasing only the target sample count does not.
Exposure/display changes need not reset raw radiance. History is a renderer-owned
persistent resource with declared graph read/write uses and tracked completion,
not an attachment-pool transient. A separate explicit display conversion produces
RGBA8 previews; do not clamp HDR samples before accumulation. This requires a
new internal storage/output profile, not pretending the legacy RGBA8 hit-return
path already preserves HDR. No denoising or temporal reprojection is assumed.

Implement in these reviewable stages:

1. Versioned scene/material/light schema, host submission and editor extraction;
   typed inspection shaders prove the actual selected World's data survives.
2. Shared material/emission evaluation, emitter maps, default proposals and
   probability queries; raster/data consumers can inspect without tracing.
3. Qualified closest/visibility queries, robust segments and user callback linking;
   query failures remain distinguishable from misses and occlusion.
4. Linear sample history and an SDK-authored one-bounce example implementing NEE
   in its own raygen/closest-hit sources; the engine still has no implicit NEE.

Each stage extends compiler schema, runtime admission, installed SDK declarations,
editor source/interface help and documentation together. Old graphs retain the
legacy profile. Opting in requires selecting the new recipe and converting
function signatures; incompatible layouts require a host rebuild rather than
reinterpretation. The existing immutable build/atomic activation workflow keeps
the last drawable generation on any rejected or pending candidate.

## Required acceptance evidence

| Area | Acceptance |
| --- | --- |
| Mixed sources | Two points, a spot, a directional and multiple instanced emitters remain individually inspectable; no raster selection drops or proxy duplication |
| Mesh support | Nonuniform/reflected transforms, multi-material meshes, split triangles and collapsed imported faces retain correct area, emission and source mapping |
| Sampling | Source PMFs normalize; sampled versus evaluated continuous PDFs agree; triangle subdivision preserves density; delta mass and solid-angle zero remain distinct |
| Material fidelity | Texture/UV/tint/normal/emission evaluation agrees between hit and sampled endpoints at the declared mip; one-sided emission does not leak |
| Visibility | Near-contact geometry, far/coplanar receivers and emitter self-occlusion; endpoint exclusion does not erase other triangles of the emitter |
| Author control | A user changes only raygen/closest-hit to implement NEE-only, MIS or one-bounce continuation; engine code and Scene wiring do not change |
| Integrator correctness | Empty/black scenes, visible emission, mixed delta/area light reference, terminal-vertex NEE energy and depth-one color bleeding match independent estimates within sampling error |
| Failure/lifetime | Exhausted budgets, malformed indices/rays, missing capabilities, rejected builds and pending updates preserve the prior drawable generation; no partial sample commits |
| History | Deterministic seed/sample addressing; light/material/camera/shader changes reset; sample-target increase and display-only exposure preserve raw means |
| SDK/platform | Clean installed consumer builds against public includes only; independently reflected layouts; qualify Metal first plus each claimed backend, without inferring hardware RT or arbitrary raster-stage query support |

The licensed staircase2 scene is optional end-to-end acceptance: verify its mesh
emitters survive World extraction, then run the user's authored direct and
one-bounce shaders with no synthetic replacement lights. Deterministic synthetic
fixtures establish CI correctness without requiring that scene. Frame time and
noise must be measured separately; this API design makes no real-time claim.

## Authored forward material execution

The `ForwardLit`, `ClusteredForward` and `ClusteredDeferred` raster profiles consume the existing `RenderGraphMesh`,
`RenderGraphItem` and `SceneShaderInputs` vocabulary. Its shader ABI is the
renderer-authored material profile; this does not make arbitrary SceneContext
queries or arbitrary raster storage bindings executable. The same World extraction
feeds native rays and raster materials, while their physical preparation remains
profile-specific. The engine default uses the portable clustered deferred profile, with an
explicit optional depth prepass; see [default clustered deferred lighting](../development/render-graph-authoring.md#default-clustered-deferred-lighting).
The original eight-light profile remains available; see the [forward-lit workflow and limits](../development/render-graph-authoring.md#use-the-forward-lit-template).

A private forward scene generation owns material incarnations and pins shared
immutable mesh/texture resources. Graph coverage and publication remain in RenderGraph;
material evaluation, light selection and environment preprocessing retain their
Renderer owners. Resources Manager still owns content leases/dependency replacement,
not GPU caches. A scene's source leases may be released after its borrowed inputs
have been consumed. GPU versions retire through existing Renderer/RHI retention.
