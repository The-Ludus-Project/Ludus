# Author scene-aware ray shaders

The optional scene interface extends the [portable triangle profile](render-graph-ray-passes.md) with
material bindings, geometric emitters, analytic lights, explicit queries and
shader-local callbacks. The renderer performs no NEE, MIS or bounce integration
for this interface: those algorithms belong to the author's raygen and
closest-hit source. The existing Ray/Color function interfaces remain compatible.

## Connect or expand a Scene bundle

A full **Scene → RayTracing** connection selects Geometry, Materials and Lights
from one immutable scene generation. New ray shaders use the scene-aware callback
interface automatically. Connecting a complete legacy ray pipeline upgrades its
callbacks through adapters in the same undo step, preserving the authored shader
behavior and the existing manifest program budget. Source and manifest
changes remain drafts until **Save**.

Right-click the **Scene** or **RayTracing** node and choose **Expand Scene Bundle**
(the same control is available in Properties). For a direct Scene-to-pipeline
connection, expansion replaces the full wire with all three member wires in one
undoable edit. Disconnect the members the pass does not need:

| Member | Data supplied |
| --- | --- |
| **Geometry** | Vertices, indices, instances/transforms, normals, tangents, UVs and vertex colors |
| **Materials** | Base color, roughness, metallic, emission and retained material texture/sampler views |
| **Lights** | Analytic lights, geometric emitters and environment; emission records/maps remain dependencies of mesh lights |

Ray tracing requires Geometry. Materials and Lights are optional. For example,
leave only Geometry connected for a normal or primitive-ID visualization. Members
must originate from the same Scene generation. A pipeline accepts either its
full Scene input or members, never both. Collapsing hides disconnected derived
ports; connected members remain visible. Expansion preference is local to the
canvas, while the member connections survive Save/reload and undo/redo.

In source JSON, the Scene node exposes `scene`, `geometry`, `materials`, `lights`.
A pipeline input declared `{ "id": "scene", "type": "Scene", "required": true }`
also accepts implicit `scene_geometry`, `scene_materials`, `scene_lights` inputs;
these IDs are reserved and need no additional input declarations. Component
values have types `SceneGeometry`, `SceneMaterials`, `SceneLights` and can be
forwarded through explicitly typed subgraph interfaces. Whole-Scene subgraph
interfaces retain their full bundle contract. Geometry is currently the smallest
renderable selection; raw vertex-only compute execution is outside this profile.

The selected mask reaches each compiled `Pass.SceneData`. Runtime ray preparation
omits unrequested light/environment resources and material texture maps. Selecting
Lights without Materials retains emission dependencies, with neutral surface
parameters. Shaders can test selection with
`HasSceneData(scene, SCENE_DATA_MATERIALS)` or
`HasSceneData(scene, SCENE_DATA_LIGHTS)`. Material lookup returns invalid when
neither Materials nor its Lights dependency is present; light enumeration is
empty without Lights. This selects data, without generating shader permutations
or adding an integrator. Raster shader bindings keep their existing authored
uniform contract; the scene-aware query API belongs to the ray profile.

## Select the interface in the manifest

New ray-tracing pipeline nodes supply the scene API and a default `ScenePayload`
containing `float3 Radiance` automatically. No project `scene_payload.slang` or
`scene_legacy_callbacks.slang` is needed. **Enable Scene Materials** on an older
pipeline preserves its shader sources, signatures and program IDs; the builder
adapts legacy callbacks in generated build output. Replace individual stages with
scene-aware callbacks as needed. Existing projects with explicit custom payloads
continue to use them.

For manual authoring, keep the graph node's existing Scene/View/ColorTexture ports and its bounded
triangle recipe state. Add this record to the manifest's
`RendererTriangles.RayTracing` technique:

```json
"scene_interface": {
  "version": 1,
  "surface_queries": 2,
  "visibility_queries": 2
}
```

`surface_queries` admits 1 through 16,384 queries per invocation. Set it to
the bound required by the technique's shaders, including iterations and
backtracking. Every submitted closest-hit query counts, including misses.
Exceeding the configured budget fails the invocation with the surface-budget
diagnostic.

Add `"line_queries": 1` (up to 8) only when a callback calls
`FindVisibleLineIntervals`. An absent field means 0, and the generated wrapper is
then byte-identical to one without the field.

`"line_traversal"` chooses how that query finds occluders: `"ComputeBvh"`, the
default, walks the packed BVH; `"TriangleLoop"` scans every packed triangle. Both
give the same intervals (see [Find the visible parts of a segment](#find-the-visible-parts-of-a-segment)),
so the scan is for comparison. The choice applies to every pass that shares the
technique, whatever each pass's `invocation.traversal`, and any other value is
rejected when the package is built. An absent field and `"ComputeBvh"` generate the
same wrapper.

Add `"polygonal_light_sampling": true` to use the polygonal-light primitives in
callbacks. The wrapper then stages and includes, before your sources:

- FoundationMath's `projected_solid_angle.slang` (Peters' projected-solid-angle
  clipping, integral and sampler);
- `linearly_transformed_cosine.slang` (the LTC polygon transform);
- `weighted_reservoir.slang` (the sequential weighted reservoir);
- `shading_normal.slang` (Peters' §6.1 clip of the shading normal to the view's
  hemisphere);
- the renderer's `ltc_table.slang` (`LookupSpecularLtc`, `ComputeSpecularLtcAlbedo`)
  with its layout.

Their contracts are on the
[FoundationMath page](../modules/foundation/math.md#linearly-transformed-cosines-over-polygons),
in [randomness](../architecture/randomness.md#sequential-weighted-reservoir) and in
the [LTC table guide](ltc-table.md). The table itself is 3.4 MB, so it is not
part of the source snapshot. The renderer uploads it once and binds it read-only
at slot 13 when the linked kernel actually reads it. Version 25 runtime
packages record that binding in one scene resource word.

In a package that uses native ray stages, Compile Shaders links the callbacks
reachable from each configuration separately when these helpers are enabled.
The native Metal shader includes only callbacks selected for hardware RT.
A configuration that never reads the table runs without allocating it, even
when other configurations need it. A compute-invoked pass can read the table
in a configuration that also has hardware RT passes. Compile Shaders rejects a
hardware RT shader only if its compiled code reads the table. The shared flag
is a Boolean that exposes the helpers. The
[RIS and projected-solid-angle template](render-graph-templates.md#resample-many-area-lights-with-projected-solid-angle-sampling)
declares it.

Scene-aware programs use these manifest input/output names and signatures.
The pipeline can also retain legacy `RayLaunch / Ray`, `Ray / Color` and
`RayHit / Color` stages independently; their adapters preserve authored results:

| Stage | Input / output | Authored signature |
| --- | --- | --- |
| ray_generation | RayLaunch / Radiance | `float3 GenerateRay(SceneContext scene, RayLaunch launch, inout RayQueryContext queries)` |
| closest_hit | SurfaceHit / ScenePayload | `void ShadeClosest(SceneContext scene, SurfaceHit hit, inout RayQueryContext queries, inout ScenePayload payload)` |
| miss | Ray / ScenePayload | `void ShadeMiss(SceneContext scene, Ray ray, inout RayQueryContext queries, inout ScenePayload payload)` |

Bindings remain empty: the linked wrapper supplies the scene resources (and opt-in visibility/depth reads), validates
the compute interface and records their RHI uses. To customize the shared payload,
add `"payload": "main_shaders/payload.slang"` to `scene_interface`. The payload file defines one
flat `struct ScenePayload` and no other declarations except `#pragma once` and
comments. Fields can be float scalars/vectors/matrices, uint/int scalars/vectors,
bool, Ray, RayLaunch, SurfaceHit or MaterialSample, optionally in fixed literal
length arrays. Resources, pointers, methods and unbounded arrays are unsupported.
Slang determines the struct's actual shader-local layout automatically. The
builder separately admits it using conservative sixteen-byte field accounting
plus bounded built-in record sizes, up to 4096 bytes. This admission accounting
is not an ABI size or allocation request. Editing the struct requires no matching
byte setting. Advanced authors can optionally set `local_payload_bytes` (16..4096)
in `scene_interface` to impose a lower admission cap; exceeding the cap fails the
build before package publication. This is ordinary shader-local storage,
independent of the node's native `payload_bytes: 0`. Surface queries are bounded to 1..16, visibility queries
to 0..16. Budget exhaustion latches failure and does not commit a partial sample.

For example, the author can start with this payload:

```slang
#pragma once
struct ScenePayload
{
    float3 Radiance;
    float3 Throughput;
    Ray NextRay;
    bool HasContinuation;
};
```

Raygen initializes it, calls
`TraceAndShade(scene, queries, launch.CameraRay, payload)`, then decides whether
to dispatch another ray based on fields written by closest-hit. TraceAndShade
issues exactly one closest query and invokes the selected hit or miss function.
Closest-hit can call TestVisibility and raw TraceClosest, but must not recursively
call TraceAndShade. Shader compilation rejects recursive callback call graphs.
The mutable query context must be forwarded unchanged; resetting/copying its
counters is outside this interface contract. It is not a shader sandbox.

## Bind materials and lights to the scene

`RenderGraph::Update` and `RenderGraphActivation::Update` accept an optional
`const SceneShaderInputs*` after the existing report parameter. It contains a
SceneShaderMaterial table, directional/point/spot DirectLight records and a
constant or equirectangular HDR environment. Update consumes all borrowed input
and map bytes synchronously, retaining owned scene data and uploaded resources
through asynchronous preparation and GPU completion. HDR pixels are north-to-south
linear RGB; Environment multiplies the pixels when dimensions are nonzero.

Each RenderGraphMesh declares an optional per-triangle MaterialSlots view and a
MaterialBindings table mapping slot to global material index. Each instance's
MaterialOverrides can replace selected slot assignments;
INHERIT_SCENE_MATERIAL keeps the mesh assignment. SurfaceTint multiplies the
resolved base reflectance. Empty triangle-slot views mean slot zero; nonempty
ones must contain exactly IndexCount/3 entries. Malformed slot extents reject.

DEFAULT_SCENE_MATERIAL or an unassigned slot produces a neutral 0.5 linear RGB,
fully rough, dielectric, non-emissive material. An invalid material index,
SceneShaderMaterial.HasError, unsupported map format or malformed material uses
non-emissive magenta only under DiagnosticColor admission. RejectIncomplete
rejects those errors and preserves the last drawable generation. Diagnostics
report default/error binding counts, the first bad source/material and skipped
zero-area triangles. Intentional format-defined defaults that an importer has
already resolved remain ordinary assigned materials; this does not reinterpret
glTF's default material or historical black PBRT surfaces.

The editor supplies the selected World's full material parameters, retained
texture pixels, UVs, normals, tangents, per-object assignments and authored lights
through this same interface. Invalid optional texture references are errors;
absent optional textures use neutral factors. Imported emission power is resolved per placed mesh using its transformed area.
Imported emissive material slots remain actual geometry and do not become point-light proxies. Analytic sources
need no mesh. Raster area quadrature records are not accepted as exact sources:
provide their emitting geometry instead, avoiding duplicate illumination.

The current graph limits still apply, including 256 meshes and 1024 draw items.
The material/slot table is bounded by MAX_ITEMS. Scene CPU/GPU setup also follows
the independent [scene byte budgets](../architecture/renderer-systems.md#l51-budgeted-scene-capacity).
Ray profiles use authored alpha masks; unsupported transmissive/deformed
geometry rejects or uses the graph's explicit diagnostic coverage policy; it
does not acquire transparent transport by connecting Scene. Material evaluation
uses the supplied fixed mip and UV0; derivative mip selection is not inferred.

Typed source materials also expose `MaterialSample.Model`, `Eta`, `K`, `AlphaU`
and `AlphaV`. `EvaluateStandardBsdf`/`SampleStandardBsdf` select pure diffuse or
isotropic conductor reflection when those models are bound. A custom shader using
its own metallic/roughness formulas must handle the type explicitly to preserve
source semantics. `MaterialSample.CoatingEta` and `CoatingThickness` expose the
layer parameters. For layered coatings use the `EvaluateStandardBsdf` overload
with an explicit `CoatingRandomContext` and `SampleStandardBsdfTransport`; the
sample contains a complete throughput weight and a separate external MIS density.
The original direction-only helpers retain their coating approximation.

Effects that trace the specular and diffuse lobes separately, such as
[Hybrid reflections](#trace-rough-reflections), use the GGX specular lobe alone.
`HasStandardSpecularLobe` is true for `MetallicRoughness`, `Conductor` and a
`DiffuseConductorMix` with a positive conductor weight. `SampleStandardSpecularLobe`
proposes a reflection from the lobe's visible normals with two uniform samples, and
`EvaluateStandardSpecularLobe` returns the lobe's value, including the mix's conductor
weight, and that proposal's solid-angle density. A zero direction is the ordinary
rejection: no such lobe, or a reflection below the shading hemisphere. The diffuse
remainder of `EvaluateStandardBsdf` is not part of the lobe. Glass, coatings,
`ProjectBrdf` and `Program` materials report no lobe.

A [closure program](../architecture/scene-source-format.md#closure-program)
material reports `MaterialModel::Program`. `MaterialSample.ProgramOffset`
locates its packed program. `BaseColor`, `Metallic` and `Roughness` are its
surface inputs. `EvaluateStandardBsdf`, `SampleStandardBsdf` and
`SampleStandardBsdfTransport` run the shared interpreter, so a graph that uses
the standard calls renders a new composition unchanged. A shader with its own
formulas cannot interpret the program; it must pass program materials to the
standard calls. Its fixed-dimension guarantee comes from the program's lobes,
so `RequireSceneBsdf` admits a version-1 program under both requirements.

Glass materials report `MaterialModel::Dielectric` (a solid) or
`MaterialModel::ThinDielectric` (a thin slab) with their index of
refraction in `Eta.x`. `IsDielectricMaterial` tests for either. Keep the material's
own normal. The helpers orient it toward the viewer and treat a viewer behind
it as inside a solid. `IsSpecularMaterial` selects smooth interfaces only.
For [rough solid glass](../architecture/renderer-systems.md#rough-solid-glass)
supply three independent draws to `SampleDielectricTransport` for the Fresnel
branch and GGX normal. For either interface, `ComputeStandardBsdfCosine` returns
zero, so light sampling contributes nothing, and `SampleStandardBsdfTransport`
returns an `IsSpecular` sample whose `Weight` is the complete throughput and
whose `Pdf` is one. Give emission reached after a specular sample the full MIS
weight, and never combine that `Pdf` with a light density. `IsTransmission`
marks a sample that left through the other side. `EvaluateStandardBsdf` and the
direction-only `SampleStandardBsdf` keep shading glass through the record's
legacy opaque fields, for graphs without transmission.

`FollowSpecularChain` walks a camera path through smooth glass to the first
surface an estimator can shade. It chooses reflection or refraction by Fresnel
probability, collects the glass's emission and the environment of a miss in
`Radiance`, and returns the final `Hit`, its `ViewDirectionWorld` and the chain
`Throughput`. Multiply the shaded estimate by `Throughput` and add `Radiance`.
Reserve `SCENE_SPECULAR_CHAIN_EVENTS` surface queries and
`SCENE_SPECULAR_CHAIN_DIMENSIONS` explicit random dimensions; shaders that draw
from the automatic stream use `SCENE_SPECULAR_CHAIN_DEFAULT_DIMENSION_FIRST`.
Passes that must agree on a pixel's surface pass the same base, so they follow
the same chain. See [the glass reference contract](../architecture/renderer-systems.md#smooth-dielectric-reference),
[the layered reference contract](../architecture/renderer-systems.md#non-scattering-coated-diffuse-reference),
[typed reference materials](../architecture/renderer-systems.md#typed-diffuse-and-conductor-reference-materials)
and the [source-preserving importer](../examples/reference-scene.md#material-preserving-project-imports).

### How the built-in templates treat glass

| Templates | Glass handling |
| --- | --- |
| Compute ray tracing, Veach & Guibas MIS, line sampling, RIS + projected solid angle, Salesin & Jarosz, Peters polygonal lights, slice sampling, Steinberg PLT, tiled vbuffer NEE | Follow glass to the first other surface, then run the estimator there, weighted by the chain |
| ReSTIR DI, ReSTIR GI, conditional ReSTIR | Every pass finds the visible point past smooth glass with the same chain; ReSTIR GI paths refract through glass with full MIS weight after delta events |
| Wave tracing | Paths reflect and refract through glass; glass vertices take no next-event estimate |
| Visibility + secondary rays | Glass traces one Fresnel-chosen reflected or refracted ray instead of the tinted mirror |
| Steinberg physical optics | Glass keeps its IOR over a black base; its reflection is rendered, its transmission is not |
| Guided ReSTIR FG+, one-more-vertex NEE, Rao-Blackwellized MH | Shade glass through its legacy opaque fields; these estimators have no transmission |
| Light Transformer | Glass fails the pixel with the material-profile reason, as any non-diffuse surface does |
| Raster, forward lit, visibility buffer, simple triangle loop | Draw glass with its record's legacy opaque approximation by default. The clustered deferred profile also offers the [opt-in clear-glass trial](../architecture/renderer-systems.md#clear-glass-raster-trial). |

Each chain event costs one surface query, so these templates declare
`SCENE_SPECULAR_CHAIN_EVENTS` more `surface_queries` than before.

## Read surfaces, sample sources and trace visibility

The public logical Slang helper is installed as `scene_shader.slang`; generated
wrappers include it automatically. Authors do not read private packed buffers.

| Operation | Meaning |
| --- | --- |
| GetSceneInfo | Snapshot revision (uint2), interface version and triangle/material/light/emitter counts |
| GetMaterial / EvaluateMaterial | Bound constant factors / sampled base color, metallic, roughness, emission and mapped world normal |
| EvaluateEmission | Emission at a hit or sampled surface, respecting geometric sidedness |
| GetLightInfo | Checked typed record for directional, point, spot, mesh or aggregate environment source |
| IsSceneAnalyticLight | True for a directional, point or spot light. The catalog lists them first, so an analytic-light loop may stop at the first light this rejects |
| GetDistantCoherenceWidth | Declared spatial coherence width in metres of a directional light (`DirectLight::CoherenceWidthMeters`) or, for `GetEnvironmentLightIndex`, of the environment (`SceneShaderInputs::EnvironmentCoherenceWidthMeters`); zero for other sources, for a source without a declared width, and without the lights scene data. See [distant and environment emission](wave-optics-rendering.md#distant-and-environment-emission) |
| GetLuminaireCount / GetLuminaireInfo | The World's [panel luminaires](render-graph-templates.md#sample-a-directional-luminaire-with-slice-sampling) in source-identity order: center, half extent, orthonormal tangent/bitangent/normal frame and beam profile. The current catalog excludes panels while their directional beam proposal is specialized; zero without the lights scene data |
| GetEmitter / GetEmitterTriangle / GetTriangle | Emitter range/area and checked world geometry for custom proposals |
| GetGeometryHierarchyNodeCount / GetGeometryHierarchyNode / GetGeometryHierarchyTriangle | Immutable preorder BVH topology, world bounds and checked leaf-order triangle indices; see [geometry sampling](render-graph-templates.md#sample-one-more-vertex-with-a-geometry-hierarchy) |
| GetEmitterBounds | Precomputed emitter bounding sphere, geometric-normal cone and emission sidedness, for one weight per emitter without a triangle loop |
| IsSurfaceCovered | Fixed-mip sampled-endpoint alpha coverage, using the same inclusive cutoff as closest-hit traversal, with no ray query; keep uncovered area samples as zero events |
| GetSurfaceHit | Surface endpoint from triangle/barycentrics, without tracing; IncomingRay and DistanceWorld are zero |
| SampleLight | Select a catalog source and sample its incident light at a world-space position or a `SurfaceHit`. Uses the invocation random stream or caller-provided addresses. Returns the selection PMF and conditional probability separately. |
| EvaluateLightAlongRay | Return the radiance and matching continuous light proposal for a traced mesh hit or environment miss, using the same selection policy as SampleLight. |
| SelectLight / EvaluateLightSelectionPmf | Default uniform source selection and its discrete probability. SelectLight(scene, queries) uses the invocation stream. |
| SelectLightByMeshPower / EvaluateMeshPowerLightSelectionPmf | Addressed catalog selection and its matching PMF. Mesh lights split their uniform category share by power, with uniform fallback. |
| SampleIncidentLight(scene, lightIndex, receiver, launch, firstDimension, queries) | Addressed conditional proposal for one source. Returns an IncidentLightSample with its probability and measure. |
| SampleIncidentLight(scene, lightIndex, receiver, seed, firstAddress, queries) | The same conditional proposal with an explicit Philox key and address. Preserves scope and event while advancing dimensions within the incident reservation. |
| GetSurfaceLightIndex / GetEnvironmentLightIndex | Resolve the catalog index of an emissive hit or the environment. Return SCENE_INVALID_INDEX when absent. |
| EvaluateIncidentLightPdfSolidAngle / EvaluateIncidentEnvironmentPdfSolidAngle(scene, directionWorld) | Conditional solid-angle densities for a mesh endpoint or an environment direction, excluding source selection. An HDR environment's density is proportional to texel luminance; see [Sample the environment](#sample-the-environment). |
| SampleIncidentLight(scene, selected, receiver, shapeSample) | Explicit-coordinate compatibility overload returning a LightSample with the uniform source PMF. |
| EvaluateLightPdfSolidAngle / EvaluateEnvironmentPdfSolidAngle | Compatibility helpers returning joint solid-angle densities under uniform source selection. |
| SelectEmissiveTriangle / EvaluateEmissiveTriangleSelectionPmf | [Power-weighted emissive triangle](#select-emissive-triangles-by-power) at an explicit dimension / that selection's probability for a triangle |
| EvaluateEnvironment | Background radiance along a world direction: the Atmosphere's sky when the World has one that lights the scene, otherwise the World environment. See [World features](#world-features) |
| ApplyAerialPerspective | Haze between a ray origin and a visible surface point: the surface radiance attenuated by the air plus the sky light it scatters. See [World features](#world-features) |
| TraceClosest / TestVisibility | Closest or occlusion query with explicit miss/surface/failure status. `TestVisibility` accepts a `SurfaceHit` or `EdgeHit` receiver or a world-space ray origin; see [Choose a visibility receiver](#choose-a-visibility-receiver). |
| FindVisibleLineIntervals / ClearLineVisibility | Visible parts of a world-space segment from a receiver, as sorted parameter intervals; see [Find the visible parts of a segment](#find-the-visible-parts-of-a-segment) |
| SpawnSurfaceRay | Error-bound origin offset for a unit world direction and explicit maximum distance |
| SampleUniformFloat01 | Uniform float in `[0, 1)` at an explicit pixel sample dimension or from the invocation stream |
| SampleUniformUInt | Uniform unsigned integer in a half-open range from the invocation stream |
| ComputeSceneLinearLuminance | Relative luminance of linear RGB with Rec. 709 primaries, preserving negative and HDR values |
| SampleSceneWeightedIndex | Categorical index from caller-provided weights using the invocation stream |
| MakeCameraRay | Camera ray through a chosen subpixel position |
| RequireSceneBsdf | Check the assigned scene materials against a pass’s transport or fixed-dimension reflection requirements and report a repairable failure. The renderer decides from each material's declared capabilities, not its model name |
| EvaluateStandardBsdf / SampleStandardBsdf | Optional existing scattering-model primitives; no integrator or MIS |
| SampleStandardBsdfTransport / ComputeStandardBsdfCosine | Continuation with complete weight and specular/transmission flags / matching light cosine, zero for glass |
| IsDielectricMaterial / IsSpecularMaterial / FollowSpecularChain | Glass tests and the bounded glass camera-path walk to the first shadeable surface |
| IsSmoothConductorMaterial / SampleSmoothConductorTransport | An optical graph's [smooth conductor](polarimetric-wave-tracing.md#smooth-conductors) test (a `Conductor` below `LUDUS_SMOOTH_INTERFACE_ALPHA`) and its mirror continuation: an `IsSpecular` sample with the unpolarized Fresnel weight and `Pdf` one |
| TraceAndStorePrimaryHit / LoadPrimaryHitSurface | Trace and record a jittered camera ray in one pass, and rebuild its surface in a later pass; see [Share primary hit records between passes](#share-primary-hit-records-between-passes) |
| MakeOrthonormalBasis | FoundationMath's right-handed tangent and bitangent for a unit normal (Duff et al. 2017), exact at both poles; see [Orthonormal basis](../modules/foundation/math.md#orthonormal-basis) |
| WaveConnectionField / TryMakeUtdEdge / EvaluateUtdEdgeField | Coherent single-wavelength light connections: the direct field plus UTD edge-diffracted fields, squared once; see [Write wave shading in a custom graph](wave-optics-rendering.md#write-wave-shading-in-a-custom-graph) |
| ComputeMultipleImportanceWeight / ComputeMultipleImportancePowerWeight | FoundationMath's balance, power, cutoff and maximum MIS heuristics for two or three strategies; see [Multiple importance sampling weights](../modules/foundation/math.md#multiple-importance-sampling-weights) |

### Choose a visibility receiver

`TestVisibility` starts its shadow ray from one of three kinds of origin:

| Origin | Argument | Ray start |
| --- | --- | --- |
| A point on a scene surface, such as a hit from `TraceClosest`, `GetSurfaceHit` or `LoadVisibilitySurface` | `receiver = hit` | `SpawnSurfaceRay`'s offset from the hit's triangle, so the surface cannot shadow itself |
| A diffraction point on a mesh edge, checked by `MakeEdgeHit` | `receiver = edgeHit` | The edge point itself; the edge's own faces cannot shadow it (see [Test visibility at a diffraction point](wave-optics-rendering.md#test-visibility-at-a-diffraction-point)) |
| A free point, a volume sample or a point you offset yourself | `originWorld = pointWorld` | Exactly that world-space point in metres |

Passing `hit.PositionWorld` as `originWorld` starts the ray on the hit's own
triangle, which can then occlude it. LUSL warns about this
([`surface-visibility-origin`](../modules/tooling/shader-language.md#diagnostic-codes)).
Put the caret on the warning, press Ctrl+. and choose **Use surface hit as
visibility receiver** to pass the hit instead. The Editor shows the change first;
**Cancel** keeps the explicit origin, and one undo restores the original call.
When the menu offers no fix, for example in a header or a macro, change the
argument to `receiver = hit` yourself. Every form takes an `IncidentLightSample`
(`SampleLight(...).Incident`) or a legacy `LightSample`. In the Editor's code
editor, signature help for a LUSL program shows these choices while you type the
call (Ctrl+Shift+Space, or after `(` and `,`): every overload that still fits the
arguments written so far, the active parameter's meaning, and the overload the
call resolves to. The explanation is the scene header's own documentation; see
the [scene shader contract](../architecture/shared-scene-shader-contract.md)
for the full rules.

### Migrate calls to direction operators

A LUSL call with an `out` or `inout` parameter names every argument and states its
direction: `name = input`, `name => output` and `name <=> state`
([argument rules](../modules/tooling/shader-language.md#argument-rules)).
Parameter names no longer carry an `out` or `inout` prefix. A call with inputs
only may stay positional, and Slang sources keep their syntax.

Graphs created with this SDK already use this form. A graph copied from an older
SDK stops building with `unnamed-argument`, `legacy-argument-mark` or
`legacy-argument-name` errors. Upgrade it once, with the tools of the new SDK:

1. Commit or back up the project, then save and close the package's sources in the
   Editor.
2. For a ReSTIR DI graph, first run
   [`update-template`](render-graph-restir-templates.md#use-the-built-in-restir-di-template) if you want the
   current initial-sampling helpers. It recognizes only shipped files that you have
   not edited, and a migrated file counts as edited.
3. Preview the changes. Nothing is written:

    ```bash
    ludus render-graph migrate-arguments graphs/Main/main.lushader.json --project .
    ```

    The command prints a diff for every LUSL program of the manifest and the
    headers they share. It then lists each place it left unchanged with the reason
    and what to do, such as text a macro writes, a name that is already taken or a
    file a generator owns.

4. Run it again with `--write` to replace the sources. If a file changed since it
   was read, or `luslc` could not read the whole package, nothing is written and
   the command says why.
5. Repair the listed places by hand, then run the command once more. It prints no
   changes when the package is done.
6. Align the new operators with **Format Document** or `luslc format --write`,
   then build the graph.

For example, a copied sensor-footprint helper and its caller change together:

```c
// Before
void ComputeFootprint(in float32 extent, out float32 outAreaWorld)
// ...
ComputeFootprint(extent, outAreaWorld = out sensorAreaWorld);

// After
void ComputeFootprint(in float32 extent, out float32 areaWorld)
// ...
ComputeFootprint(extent = extent, areaWorld => sensorAreaWorld);
```

The caller's `sensorAreaWorld` keeps its name, and the generated shader computes
the same result. SDK functions that Slang implements keep their labels, for
example `TraceClosest(scene = scene, queries <=> queries, ray = ray, outHit => hit)`;
[signature help](code-editor.md#lusl-parameters-and-arguments) lists them.
`--keep-parameter-names` rewrites only the calls; the strict style then reports
the prefixes that remain. For one call or one file, use
[code actions in the editor](code-editor.md#lusl-parameters-and-arguments).

### Name results and kinds with the scene enumerations

Closed sets of choices in the scene interface are scoped Slang enums, not
numbers. A query result is a `SceneQuery`, so a light kind, a material model or
a plain integer cannot be compared or stored where a result belongs:

| Enum | Where it appears | Enumerators |
| --- | --- | --- |
| `SceneQuery` | `TraceClosest`, `TestVisibility`, `FindVisibleLineIntervals`, `TraceAndShade`, `LoadVisibilitySurface` | `Miss`, `Surface`, `Failure` |
| `SceneLightKind` | `LightInfo.Kind` | `Directional`, `Point`, `Spot`, `Mesh`, `Environment` |
| `SceneMaterialKind` | `SurfaceHit.MaterialKind` | `Assigned`, `Default`, `Error` |
| `MaterialModel` | `MaterialSample.Model` | `MetallicRoughness`, `Diffuse`, `Conductor`, `CoatedDiffuse`, `Dielectric`, `ThinDielectric`, `DiffuseConductorMix`, `ProjectBrdf`, `Program` |
| `SceneBsdfRequirement` | `RequireSceneBsdf` | `Transport`, `FixedDimensionReflection` |

```slang
SurfaceHit hit;
SceneQuery status = TraceClosest(scene, queries, ray, hit);
if (status == SceneQuery::Miss)
    return EvaluateEnvironment(scene, ray.DirectionWorld);
if (status != SceneQuery::Surface)
    return float3(0); // Failure: queries.HasFailed is latched
MaterialSample material = EvaluateMaterial(scene, hit);
if (material.Model == MaterialModel::CoatedDiffuse)
    ...
```

Write the enumerator with its type (`SceneQuery::Surface`); there are no
unscoped names. Slang rejects an integer where an enum is expected; convert a
stored word explicitly with `SceneQuery(word)`. The values are 32-bit and
unchanged, so an enum packs into a `uint` with `uint(status)`. Slang still
converts an enum to `uint` implicitly, so declare variables, fields and return
types with the enum to keep the check.

The interface v1 constants `SCENE_QUERY_MISS`, `SCENE_QUERY_SURFACE`,
`SCENE_QUERY_FAILURE` and `SCENE_LIGHT_*` remain as enum-typed aliases, so
existing graphs keep compiling; new code names the enumerators. The material
wire tags `LUDUS_MATERIAL_MODEL_*` remain `uint` constants shared with C++:
compare with them if needed, but assign `MaterialModel::` values.

## Share primary hit records between passes

A graph that traces camera rays in one scene compute pass and shades the hits in
later passes stores one record per pixel in a render-graph `Buffer` of
`PRIMARY_HIT_RECORD_BYTES` (32) bytes per pixel. The scene interface supplies the
codec in `primary_hit_record.slang`; pass the bound buffer, for example
`resources.Hits.Words`:

```slang
// Pass 1: trace and record. Jitter uses dimensions [first, first + PRIMARY_HIT_RANDOM_DIMENSION_COUNT).
float3 TracePrimaryHit(SceneContext scene, RayLaunch launch, inout RayQueryContext queries,
                       TracePrimaryHitResources resources)
{
    TraceAndStorePrimaryHit(resources.Hits.Words, scene, launch, queries, 0);
    return float3(0);
}

// Later passes: rebuild the same surface without a ray.
SurfaceHit hit;
SceneQuery status = LoadPrimaryHitSurface(resources.Hits.Words, scene, launch, queries, hit);
if (status == SceneQuery::Miss)
    return EvaluateEnvironment(scene, hit.IncomingRay.DirectionWorld);
if (status != SceneQuery::Surface)
    return float3(0); // Failure: queries.HasFailed is latched
```

| Word | x | y | z | w |
| --- | --- | --- | --- | --- |
| 0 | packed triangle + 1 (0 = miss) | `asuint(DistanceWorld)` | `asuint(Barycentric.x)` | `asuint(Barycentric.y)` |
| 1 | `asuint(jitter.x)` | `asuint(jitter.y)` | the primary pass's `SampleIndex` | flags: bit 0 front face, bit 1 failed query |

The triangle is the renderer's packed scene index, which names the same triangle in
every pass of one sequence. It is stored plus one, so a new or resized buffer, which
starts zeroed, reads as "no hit" rather than as triangle 0. `LoadPrimaryHitSurface`
rebuilds the camera ray from the stored jitter and restores the incoming ray,
distance and front-face flag on the reconstructed hit, as `LoadVisibilitySurface`
does; on a miss `hit.IncomingRay` is still the camera ray. It fails with
`StorageCapacity` for a buffer smaller than the launch, `StoredRecord` for a record
from another sample, a failed primary query or an out-of-range triangle, distance or
jitter, and `SceneData` for an invalid surface. `TraceAndStorePrimaryHit` checks the
capacity before writing. `PrimaryHitRecord`, `StorePrimaryHitRecord` and
`TryLoadPrimaryHitRecord` expose the record itself for graphs that need its fields.

A shading pass that estimates direct lighting at the recorded surface can load it
in one call. `TryLoadPrimaryShadingPoint` rebuilds the hit, follows smooth glass
with `FollowSpecularChain` from the dimension you pass, so every pass that passes
the same dimension draws the same chain, and evaluates the material:

```slang
PrimaryShadingPoint shadingPoint;
float3 radiance;
if (TryLoadPrimaryShadingPoint(resources.Hits.Words, scene, launch, SPECULAR_CHAIN_RANDOM_DIMENSION_FIRST,
                               queries, shadingPoint, radiance) == false)
    return radiance; // the environment on a miss, 0 on a failure
// radiance holds the emission seen at shadingPoint.Hit, weighted by shadingPoint.Throughput.
radiance += shadingPoint.Throughput * EstimateDirectLight(scene, launch, shadingPoint, queries);
```

`PrimaryShadingPoint` holds the hit, its `MaterialSample`, the normalized shading
normal, the view direction and the glass chain's throughput. The call returns false
for a primary miss or a chain that leaves the scene, with `radiance` set to the
environment, and for a failure, with `radiance` 0. An invalid material fails with
`SceneData`. The Veach-Guibas MIS, Salesin-Jarosz lines, Steinberg PLT and slice
sampling templates use it.

## Query scenes through interface v2

Scene query interface v2 (`scene_query.slang`) names every hit by a primitive
reference that stays valid only within one scene generation, and stores hits in a
versioned record that later passes validate before they read it. It is opt-in per
shader: the scene interface includes it, a v1 package keeps compiling and running
unchanged, and one shader can mix v1 and v2 calls. The
[contract](../architecture/shared-scene-shader-contract.md#mixed-geometry-queries-proposed-v2)
explains the design. This release ships a triangle provider and an
[analytic provider for spheres and unbounded planes](#trace-analytic-spheres-and-planes).

```slang
SceneInteraction interaction;
SceneQuery status = TraceClosestInteraction(scene, queries, ray, interaction);
if (status == SceneQuery::Miss)
    return EvaluateEnvironment(scene, ray.DirectionWorld);
if (status != SceneQuery::Surface)
    return float3(0); // Failure: queries.HasFailed is latched

MaterialSample material = EvaluateInteractionMaterial(scene, queries, interaction);
float3 emission = EvaluateInteractionEmission(scene, queries, interaction, -ray.DirectionWorld);

// Leave the surface without hitting it again; exclude it from the shadow ray.
Ray next = SpawnInteractionRay(scene, queries, interaction, directionWorld, maximumWorld);
SceneQuery shadow = TestInteractionVisibility(scene, queries, interaction, light,
                                              MakeScenePrimitiveExclusions(interaction.Primitive));
```

| Operation | Result |
| --- | --- |
| `TraceClosestInteraction(scene, queries, ray[, exclusions], out interaction)` | The closest accepted primitive over the closed interval `[MinDistanceWorld, MaxDistanceWorld]`. Masked holes let the ray continue. Exact distance ties go to the lower stable source identity, then instance, then mesh-local primitive, however the scene was packed. Charges one surface query. |
| `TestRayVisibility(scene, queries, segment, exclusions)` | `Miss` when the closed segment is clear and `Surface` at the first certified blocker. Charges one visibility query. |
| `TestInteractionVisibility(scene, queries, receiver, light, exclusions)` | The v1 shadow segment (`TestVisibility`) from a receiver interaction to an `IncidentLightSample`. |
| `SpawnInteractionRay(scene, queries, interaction, direction, maximum)` | A ray from the interaction's conservatively offset position. |
| `TryGetSurfaceHit`, `TryGetInteractionTriangle`, `GetSurfaceHitPrimitive` | The adapter to v1 `SurfaceHit` values and explicit triangle access (packed index and barycentrics). |
| `EvaluateInteractionMaterial`, `EvaluateInteractionEmission` | v1 material and emission at a v2 interaction. |
| `EncodeSceneHitRecord`, `DecodeSceneHitRecord` | The 48-byte `SceneHitRecord` codec. Decoding charges no query. |

`EvaluateInteractionLightAlongRay` is the v2 form of `EvaluateLightAlongRay`: the
light a continuation ray found, with the probability that light sampling would
have chosen it. An analytic hit returns no light, because analytic surfaces do
not emit.

`MakeScenePrimitiveExclusions` takes zero, one or two `ScenePrimitive` values, for
example the receiver and the emitter of a shadow ray. An exclusion skips that one
primitive of that instance; a coincident instance of the same mesh still blocks.

A hit record has three `uint4` words (`scene_query_layout.h`): a header with the
codec revision, result, codec tag, payload word count, front-face bit, the
producing view and the scene generation and sample index; the slot, instance,
primitive and distance; and the codec payload (barycentrics for a triangle, the
unit local position on a sphere, the local x and y on a plane, or the local
position on a distance field). Store
records in a render-graph `Buffer`, one per slot, and decode them in a later pass
with the slot and sample they were written for.

The codec implies the primitive kind. Before packing the header,
`EncodeSceneHitRecord` checks the full view and codec tags, the primitive kind,
generation and owner, the distance and all four payload words. An unsupported
view or an invalid surface produces a failure record with no primitive or
payload. A reader in a matching, supported view reports `StoredRecord` for a
stored failure. It also validates incoming bytes independently, including
whether the view admits that kind.

| Record or input | Failure reason |
| --- | --- |
| Never written, another sample or slot, or a stored failure | `StoredRecord` |
| Another scene generation or view, an unknown revision, codec or reserved bit, an unused payload word, a barycentric outside the triangle, a sphere position off the unit sphere, or a primitive the scene does not own | `HitRecord` |
| An exclusion or interaction from another generation, or with an unknown representation tag | `HitRecord` |
| A v1 query or `TryGetSurfaceHit` on a non-triangle primitive or a view with another representation | `InterfaceVersion` |
| A v2 query in a kernel compiled without the scene ray interface (no packed BVH) | `InterfaceVersion` |
| A v2 query on a view with a representation no provider serves | `InvalidArgument` |

A scene view that admits no representation answers every query with `Miss`; the
query is still charged. `scene_interface.surface_queries` and
`visibility_queries` bound v2 queries exactly as they bound v1 queries.

Limits of this release:

- The providers are triangles, [analytic surfaces](#trace-analytic-spheres-and-planes),
  [voxel grids](#trace-voxel-grids) and [bounded distance fields](#trace-bounded-distance-fields).
  Boundary enumeration and time-bound records remain proposed.
- v2 queries take their triangle traversal from `scene_query_providers`, whatever
  traversal the pass selects (`TriangleLoop`, `ComputeBvh` or `NativeQuery`), so
  every strategy returns the same records. The default is the scene's compute
  BVH. Native hardware traversal for v2 is not implemented
  ([#3707](https://github.com/The-Ludus-Project/Ludus/issues/3707)).
- [Ray path capture](#capture-ray-paths-for-inspection) does not record v2 queries
  ([#3707](https://github.com/The-Ludus-Project/Ludus/issues/3707)).
- The [GPU coverage ledger](gpu-coverage-ledger.md) records Metal results for
  the original 43 cases and Vulkan Bvh and Loop results for all 50 cases.
  Vulkan Native, D3D12 and WebGPU remain open
  ([#3706](https://github.com/The-Ludus-Project/Ludus/issues/3706)).
- The v1 primary hit record (`primary_hit_record.slang`) keeps its 32-byte layout;
  v2 records do not replace it.

The `scene_query_v2` fixture (`tests/sdk_consumer/rg2/scene_query_v2`) compares
raw records with an independent float64 CPU full scan over masked holes,
coincident instances, ties, intervals, misses, self-intersections, budgets and
record rejections. The installed SDK test `ludus_sdk_scene_shader_contract`
cooks this fixture and decodes the unchanged v1 `scene_ray` package. It compares
the v1 interface identity and compute shader with the generated header without
requiring hardware ray queries.

## Reduce mixed scene queries

For Metal or SPIR-V scene compute with software traversal, set the shader
manifest's top-level `version` to `2` and add these `operations`. In the ray
technique's existing `scene_interface`, replace `scene_query_providers` with
`"query_collections": {"surface":"Closest","blocker":"Visibility"}`.
Keep the scene interface declaration at version 1. The operation version
selects the [v2 query contract](#query-scenes-through-interface-v2).

```json
[
  {"id":"Closest","version":2,"cardinality":"Collection","role":"surface",
   "reducer":"NearestSurface","providers":["TriangleBvh","Analytic","Field"]},
  {"id":"Visibility","version":2,"cardinality":"Collection","role":"blocker",
   "reducer":"AnyBlocker","providers":["Field","Analytic","TriangleBvh"]}
]
```

Use `TraceClosestInteraction` and `TestRayVisibility` or
`TestInteractionVisibility` in the same estimator as before. Each call
charges one logical query. Both reducers use closed world-distance intervals,
generation-checked exclusions and the existing alpha-mask policy.

| Role | Reduction | Empty | Unresolved traversal |
| --- | --- | --- | --- |
| Surface, including camera rays | Nearest accepted hit, breaking exact ties by source identity, instance and local feature | Miss | Fail if an unresolved interval could change the answer |
| Blocker | Any certified blocker, even outside the camera view | Clear (Miss) | Fail unless a certified blocker decides the segment |

Choose one triangle owner across both operations. Replace `TriangleBvh`
with `TriangleScan` in both lists for a full scan. `Analytic`, `Voxel` and
`Field` add independent representations. The compiler rejects repeated names,
overlapping triangle owners and missing or incompatible reducers. It links
the union once in canonical order and limits traversal separately for each
role. The union counts once against `budgets.operation_specializations`
alongside the scoped proposals. A supplied device inventory must include
`compute-storage`. A surface hit can still be excluded on a shadow ray.

To make the field cast shadows without returning field hits, remove it from
`Closest` only and set `domains` on the graph's Scene node to
`{"receiver":["Opaque","Analytic"],"surface":["Opaque","Analytic"]}`.
Without an explicit [role exclusion](#declare-scene-domains-per-role), a
missing blocker or surface provider for a linked class fails the build.
Omitting triangles also requires explicit domains for the affected roles.
For two empty provider lists use
`{"receiver":[],"surface":[],"blocker":[]}`. A missing World resource or a
failed query never establishes emptiness.

Inspect `query_collections` in the build report and runtime resource names
for reducers, member implementations, resources, distinct provider count,
programs and per-target kernel keys. Object counts and list permutations
do not specialize kernels. This profile covers engine providers on the
shared scene compute technique. Project-defined reducers, native ray
pipelines and custom traversal slots are outside this profile.

The `[collections]` cases of `ludus_render_graph_ray_tests` run the
`rg2/mixed_query` estimator against an independent float64 triangle scan,
analytic intersections and closed-form rounded boxes. They compare identities,
visibility and 3,072 raw linear paths per parity case. The mean tolerance is
0.5% per channel. For paths with matching vertices and samples the tolerance
is 0.4% relative plus 0.002 absolute. The test bounds silhouette
divergence and coincident surfaces separately. The installed compiler check
`test_render_graph_collections` also compares stage counts and cache misses
against the original provider list.

At `38fa59ee3` on an Apple M5, the three members shared the same eight
stage keys as the original list. Both runtime files measured 2,016,748
bytes. Separate cold Metal cooks took 37.5 seconds for the original list
and 51.2 seconds for the collection on a busy host. These single samples
include contention. Both permutations had zero stage misses when reusing
the original build cache.

## Share primary interactions between hybrid visibility and ray-only paths

A visibility-buffer graph (`scene_interface.visibility_buffer: true`) can
resolve a mesh raster first hit alongside procedural representations (`Analytic`,
`Voxel`, `Field`) over one closed camera ray interval and pass the resulting
`SceneInteraction` to the same authored path estimator as a ray-only control:

- `PrimaryVisibilityRoute` (`RayOnly`, `Hybrid`) and `PrimarySensorContract`
  (`JitterPixel`, `HasThinLens`, `ShutterOffset`) name the first-hit route and
  the sensor sample contract. `MakeCenterPinholeSensorContract()` constructs the
  default center-sampled `(0.5, 0.5)`, pinhole, zero-shutter-offset contract.
- `CanUseVisibilityPrimary(contract)` checks whether a raster visibility buffer
  matches the sample. `SelectPrimaryVisibilityRoute(requested, contract)`
  explicitly chooses `RayOnly` when jitter, thin-lens or shutter contracts do
  not match, rather than silently reusing mismatched visibility data.
- `GetSceneInteractionTieKey(interaction)` and
  `IsSceneInteractionCloser(candidate, chosen)` compare world-metre distances
  and break exact ties across representations by stable source identity,
  instance and local feature key.
- `TraceClosestProceduralInteraction(scene, queries, ray, exclusions, outInteraction)`
  queries only non-triangle procedural providers (`Analytic`, `Voxel`, `Field`),
  avoiding a redundant triangle BVH walk after rasterization. It charges zero surface
  queries when the view admits no procedural representations.
- `LoadVisibilityInteraction(scene, launch, queries, ray, outInteraction)`
  reconstructs the rasterized triangle hit from `GraphVisibility` and
  `GraphVisibilityDepth` into a v2 `SceneInteraction`, rejecting hits outside
  the closed interval `[ray.MinDistanceWorld, ray.MaxDistanceWorld]` with
  `StoredRecord`.
- `ResolveHybridPrimaryInteraction(scene, launch, queries, route, contract, ray, outInteraction)`
  selects `TraceClosestInteraction` for `RayOnly`, rejects mismatched contracts
  on `Hybrid` with `InvalidArgument`, and otherwise resolves raster and
  procedural hits into the single nearest `SceneInteraction`.

The `shared_primary` fixture (`tests/sdk_consumer/rg2/shared_primary`) runs one
shared estimator (`main_shaders/shared_path_tracer.slang`) with NEE,
balance-heuristic MIS and continuation through both `ray_only` and `hybrid`
graphs (opaque + masked raster producers), across `TriangleBvh`, `TriangleScan`
and `Analytic`-first provider lists. On Apple M5 Metal (macOS 26.6), all 6,144
pixels matched (`0` first-hit, continuation, direct-light and radiance
mismatches; max distance error `1.43e-6 m`; mean linear radiance
`(0.28724, 0.28604, 0.27552)` on both routes). Steady-state 10-frame render
cost at 96 × 64 was `2.05 ms` (`RayOnly`) vs `2.58 ms` (`Hybrid`) on run 1
and `2.61 ms` vs `3.82 ms` on run 2, so ray-only remains the default until
larger workloads demonstrate a repeatable end-to-end gain.

Limits of this release:

- Only center-sampled `(0.5, 0.5)`, pinhole/orthographic, static-shutter
  (`ShutterOffset == 0`) samples admit hybrid visibility reuse. Mismatched
  jitter, lens or shutter contracts must select `RayOnly` or reject with
  `InvalidArgument`.
- Full transport visibility (off-camera mirror targets, off-camera shadow
  casters and all continuation vertices) always uses `TraceClosestInteraction`
  and `TestInteractionVisibility`; no second direct-light estimate is added
  because the first hit came from rasterization.
- Physical Vulkan, D3D12 and WebGPU runs remain gaps in the
  [GPU coverage ledger](gpu-coverage-ledger.md), owned by
  [#3706](https://github.com/The-Ludus-Project/Ludus/issues/3706).

## Trace voxel grids

Use the **Mixed geometry** template to
[inspect a cooked grid](editor-workspace.md#place-a-voxel-grid) alongside
meshes, spheres and planes. In a custom ray package, set
`scene_interface.scene_query_providers` to `["TriangleBvh", "Analytic", "Voxel"]`.
You can omit `Analytic` or use `TriangleScan` as a control. Put `Voxel` after
both, before an optional `Field`.

In C++, load [cooked LUVOX bytes](../modules/content/voxel.md) with
`VoxelAsset::Load` from `ludus/graphics/renderer/voxel_query.hpp`. Give each
`VoxelInstance` a nonzero source ID, an invertible object-to-world transform
and a pointer to the loaded asset. Supply up to 256 instances in
`SceneShaderInputs::Voxels`. Keep the assets alive through scene submission.
A ray graph missing the provider rejects this input, unless its Scene
[excludes the Voxel class](#declare-scene-domains-per-role). Raster passes omit it.

`TraceClosestInteraction` and `TestRayVisibility` use the same closed world
interval as the CPU's `TryTraceVoxels` and `IsVoxelOccluded`. Both paths
transform the ray into cell units without renormalizing its direction. This
preserves distance in metres under rotation and unequal scale. Empty chunks
skip 16-cell regions and empty blocks skip 4-cell regions. A uniform node
answers immediately. At a shared edge or corner all crossed axes advance
together, with X, then Y, then Z taking precedence for the face.

The voxel codec stores unsigned X, Y, Z and the entered face (1 through 6
for −X, +X, −Y, +Y, −Z, +Z). A start inside has face 0 and a zero normal.
Reconstruction evaluates the ray at the recorded distance and transforms
the local face normal with the inverse transpose. The primitive number is
the X-fastest cell index. Excluding one cell leaves its neighbors visible.
`SourceMaterialIndex` is the one-based palette entry. Material evaluation
decodes the sRGB color and uses the palette's metallic and roughness values.

An emissive cell contributes its linear color times emission on camera and
BSDF hits. It offers no light proposal. Its light PDF is zero. A tracer
that needs a proposal must set `scene_interface.requires_voxel_light_proposal`
to `true`, which fails package admission with a capability error.

The `[voxel-query]` cases require exact cell, face and palette matches against
the independent V1 cell walk. Absolute distance tolerances are 1e-10 m for
the CPU fixtures and 2e-6 m for the GPU fixtures. The mixed path test
compares raw linear results with the same samples and integrator as the
other mixed providers. Per-channel tolerances are 0.002 plus 0.4% of the
larger magnitude per path and 0.5% of the CPU mean across paths.

## Trace bounded distance fields

A bounded field is a box with rounded edges, given by its signed distance
instead of a mesh. With all half sizes at zero it is a ball. Scene query
interface v2 finds it through the same calls as every other representation, so
a tracer written for v2 needs no change
([issue 3686](https://github.com/The-Ludus-Project/Ludus/issues/3686)).

**In the editor.** Choose **Add World Preset → Distance Field**, then follow
[Place a distance field](editor-workspace.md#place-a-distance-field). The
**Mixed geometry** template draws it.

**In the package.** Add `Field` as the last entry of
`scene_interface.scene_query_providers`, for example
`["TriangleBvh", "Analytic", "Voxel", "Field"]`. `Analytic` and `Voxel` are
optional.

**In C++.** Submit up to 64 `BoundedField` values from
`ludus/graphics/renderer/bounded_field.hpp` in `SceneShaderInputs::Fields`.
`TraceBoundedFields` and `TestBoundedFieldVisibility` run the same march on the
CPU in binary64.

### Bounds and transform

The field value at a local position `p` is
`length(max(q, 0)) + min(max(q.x, q.y, q.z), 0) - Radius`, where
`q = abs(p) - HalfExtent`. This is the exact distance to the solid in field
units, negative inside.

| Input | Accepted values |
| --- | --- |
| `HalfExtent`, `Radius` | Finite and nonnegative. The bounds are their sum on each axis, and one axis must be positive. |
| `FieldToWorld` | Any finite, invertible transform. Uneven scale, shear and mirroring are valid. |
| `MaximumSteps` | 1 to 256; 64 by default. |
| Material | One opaque material with constant base colour, metallic and roughness. |
| Fields per scene | 64. Every query tests the bounds of each one. |

### How a march converges

Each query clips the ray to the field's bounds and evaluates the field along
what is left. The ray parameter is the distance in world metres, so the result
needs no correction for an uneven scale.

- **Step.** A rounded box is convex, so the field along a ray is convex too. Its
  tangent reaches zero no later than the field does. Each step follows that
  tangent and never crosses the surface.
- **Hit.** The march stops where the field falls below its tolerance: 0.01 mm in
  the world, or the rounding of the coordinates when that is larger. A last
  tangent step then moves the hit onto the surface.
- **Miss.** The ray leaves the bounds or the interval, or the field stops
  falling while it is still positive.
- **Inside.** A ray that starts inside hits the far side as a back face.
- **Normal.** The normal is the field's gradient at the hit, transformed by the
  inverse transpose. It points outward, also on a back face.

### When a march fails

A failed march is never reported as a miss.

| Case | Closest query | Visibility query |
| --- | --- | --- |
| The steps run out before the march can decide | Fails with **Traversal**, unless a certified hit of any representation is nearer than the undecided part | Reports a blocker when anything else certainly blocks the ray; otherwise fails with **Traversal** |
| The field does not change sign across the hit, such as a sheet thinner than the tolerance | Fails with **Scene data**, because there is no normal | Reports a blocker |

Raise **Maximum steps** for the first case and **Rounding** or a half size for
the second. A click in the viewport names the field, the case and the steps
spent. In C++, read `BoundedFieldStatus` and `BoundedFieldHit::Steps`.

### Keep shadows when edges are missing

No edge feature model of a distance field exists, so no graph can diffract light
at one. This does not affect its other roles.

- A Scene whose Boundary role lists `Field` does not build. The message names
  the missing model and suggests removing `Field` from that role.
- `BoundedField::IsBoundaryExcluded`, the **Exclude from diffraction** property,
  states that an object supplies no edges. Its Boundary role is then
  **Intentionally excluded**.
- Without that statement, and without a declared Boundary role, the object is
  **Unsupported** in Boundary.
- In every case the object keeps blocking light where a pass traces visibility
  queries. Its Blocker role reads **Covered** when the Scene declares that role,
  and **Unknown** otherwise. Choose [Declare Used Roles](#edit-the-domains) and
  build to settle it.

### When the provider is missing

A graph that traces rays without `Field` refuses the World and names the
distance field, the closest-hit and visibility queries, and the repairs. The
viewport keeps its last image. A Scene that
[excludes the Field class](#declare-scene-domains-per-role) from every role the
graph traces is accepted.

### Evidence

- The `[bounded-field]` renderer cases compare the CPU march with the closed-form
  intersection of the same solid as three boxes, twelve cylinders and eight
  spheres. They cover inside, tangent, grazing and unevenly scaled rays.
- The mixed-query GPU cases force an exhausted march and a sheet without a
  normal. They check the nearest surface and an off-camera blocker where a field
  crosses a mesh and a plane.
- The mixed path test compares raw linear GPU radiance with a CPU path tracer that
  uses the closed form. The integrator is the one used for the other
  representations.

### Limits of this release

- The shape is one rounded box per field. Custom evaluators, combined fields and
  baked distance volumes are not supported. The tangent step needs a convex
  field.
- Fields are opaque, do not emit and take no texture. They are not lights.
- Only v2 queries see fields. A v1 query in a package that declares `Field`
  fails with `InterfaceVersion`.
- Raster passes, the CPU reference capture, wave power, World power budgets and
  Play omit fields. The captures refuse such a World and name the field.
- v2's own limits on native traversal and
  [ray path capture](#capture-ray-paths-for-inspection) apply.

The step rule adapts sphere tracing from John C. Hart, "Sphere Tracing: A
Geometric Method for the Antialiased Ray Tracing of Implicit Surfaces", *The
Visual Computer* 12 (1996), pp. 527–545,
[doi:10.1007/s003710050084](https://doi.org/10.1007/s003710050084). The distance
to a rounded box follows Inigo Quilez,
[Distance functions](https://iquilezles.org/articles/distfunctions/). Thank you
to both authors.

## Trace analytic spheres and planes

An analytic surface is an exact sphere, an unbounded plane, a half-plane or a
[planar mask](render-graph-diffraction-templates.md#read-a-planar-mask-in-a-graph): a plane with one or two openings. It
has no mesh, so a silhouette has no facets, a plane has no edge, a half-plane has
exactly one, without ends, and a mask has one at each end of an opening. Scene query
interface v2
finds analytic surfaces and triangles through the same calls
([issue 3684](https://github.com/The-Ludus-Project/Ludus/issues/3684)). A tracer
written for v2 needs no change to see them.

**In the editor.** Choose **Add World Preset → Analytic Sphere**, **Analytic
Plane**, **Analytic Half-Plane** or **Analytic Planar Mask**, then follow
[Place analytic surfaces](editor-workspace.md#place-analytic-surfaces).

**In the package.** List the providers that the kernel's v2 queries use:

```json
"scene_interface": {
  "version": 1,
  "payload": "main_shaders/payload.slang",
  "surface_queries": 8,
  "visibility_queries": 8,
  "scene_query_providers": ["TriangleBvh", "Analytic"]
}
```

| Provider | What it does |
| --- | --- |
| `TriangleBvh` | Walks the packed triangle BVH. This is the default when the field is absent. |
| `TriangleScan` | Tests every packed triangle with the same intersection, coverage and tie rules. Use it as the control for the BVH. |
| `Analytic` | Tests every analytic surface of the scene. |
| `Voxel` | Traverses [cooked grids](#trace-voxel-grids) after the triangle and analytic providers. |
| `Field` | Marches [bounded distance fields](#trace-bounded-distance-fields) after every other provider. |

Name exactly one triangle provider. Add `Analytic`, `Voxel` and `Field` at most
once each, with `Voxel` and then `Field` at the end. A closest query
keeps the nearest answer over one shared interval. Exact ties resolve by source
identity, then instance, then local feature, across representations. A
visibility query stops at the first blocker. The list's order changes which
provider runs first, never a result. A package without the field keeps its
wrapper bytes and cooked output.

The tie rule needs equal distances. When a mesh lies exactly on an analytic
plane, the two intersection formulas can round a slanted ray differently, so
either surface may win from pixel to pixel. Move one of them slightly.

| Convention | Value |
| --- | --- |
| Sphere | The local unit sphere. The transform's scale is the radius, and an uneven scale gives an ellipsoid. The outside is the front. |
| Plane | Local z = 0, unbounded. The local +Z side is the front. |
| Half-plane | The part of the plane with local x ≥ 0, including its edge. The edge is the local Y axis and is unbounded. |
| Planar mask | The plane outside its openings, which are open intervals of local x. Both ends of an opening are opaque. |
| Mirrored transform | Keeps the same front side. |
| Ray parallel to a plane | Misses, also when the ray lies in the plane. |
| Ray inside a sphere | Hits the far side, as a back face. |
| Texture coordinates | Longitude and colatitude in [0, 1] on a sphere; local x and y on a plane, half-plane or mask. |
| Bounds | A plane, half-plane or mask is outside the BVH and the scene's finite bounds. A shadow ray toward a directional light or the environment therefore searches 10<sup>12</sup> m when the scene has one. |
| Self-intersection | `SpawnInteractionRay` offsets the origin by the hit's position error. Excluding a sphere also removes its far side, so leave it in the query for a ray that travels inside it. |

Read a surface directly with `GetAnalyticSurfaceCount` and `GetAnalyticSurface`.
`EvaluateInteractionMaterial` resolves its material without a triangle.

**Supported materials.** Each surface has one opaque material with constant base
colour, metallic and roughness. Textures, alpha masks and emission are refused
when the scene is prepared, and the error names the surface. A scene holds at
most 256 analytic surfaces. Every query tests all of them, so use few.

**When the provider is missing.** A graph that traces rays without `Analytic`
would let its rays pass through the surface, so it refuses the World. The
message names the closest-hit and visibility queries, the instance and both
repairs: add `"Analytic"` to `scene_query_providers` and build again, or turn off
**Enabled** on that instance. The viewport keeps its last image. A graph without
ray passes draws the rest of the World and lists the surfaces under
[features it does not render](#find-what-a-graph-does-not-render).

A graph built before half-planes or planar masks would trace one as another shape. It
refuses a World with that shape, and the message asks you to build the graph again.

Limits of this release:

- Only v2 queries see analytic surfaces. A v1 query, such as `TraceClosest` or a
  visibility test at an `EdgeHit`, fails with `InterfaceVersion` in a package that
  declares `Analytic`. The built-in templates use v1.
- Raster passes, the CPU reference capture, wave power and World power budgets do
  not draw or measure analytic surfaces. The captures refuse such a World and
  name the surface.
- Analytic surfaces are not lights and do not collide in Play. The built-in Raster
  player does not draw them; Play setup and packaging list each one as left out.
- v2's own limits on native traversal and
  [ray path capture](#capture-ray-paths-for-inspection) apply.
- A packaged World needs at least one mesh besides its analytic surfaces.

The `mixed_query` fixture (`tests/sdk_consumer/rg2/mixed_query`) builds one path
tracer with next-event estimation and BSDF continuation against the BVH, the scan
and both provider orders. An independent binary64 CPU oracle replays every query
and every path vertex, and compares raw linear radiance.

## Reuse engine shader functions

Use LUSL by default. For a new helper, find the
[owner and SDK compatibility check](../architecture/shading-language.md#changing-a-shared-helper)
before changing an implementation. LUSL projects include `foundation_math.luslh`.
The generated `math.slang` remains available for Slang projects.

Templates are starting points that users copy and edit, so a function that more
than one graph needs belongs to the engine, not to a template. The scene interface
already includes `scene_shader.slang`, FoundationMath's
[complex arithmetic](../modules/foundation/math.md#complex-numbers),
[double-float extended precision](../modules/foundation/math.md#double-float-binary32-pair),
[MIS weights](../modules/foundation/math.md#multiple-importance-sampling-weights),
[prepared categorical sampling](../modules/foundation/math.md#prepared-categorical-choices),
[stochastic pairwise MIS](../modules/foundation/math.md#stochastic-pairwise-mis),
the [reusable cell sampler](render-graph-restir-templates.md#use-stochastic-pairwise-mis-for-large-spatial-kernels),
[primary hit records and shading points](#share-primary-hit-records-between-passes),
[scene query interface v2](#query-scenes-through-interface-v2),
FoundationMath's [ray-triangle intersection](../modules/foundation/math.md#ray-triangle-intersection),
the [emitter chords](render-graph-templates.md#sample-lights-along-lines) of line sampling and the default
`ScenePayload` (`scene_payload.slang`, see
[Select the interface in the manifest](#select-the-interface-in-the-manifest)).
Search them, and the [Shader API panel](render-graph-ray-passes.md#author-scene-compute-passes), before
writing a helper. A ray pipeline whose callbacks need only `float3 Radiance` omits
the manifest's `payload` and uses the default.

Use `ComputeSceneLinearLuminance(linearRgb)` in scene shaders to reduce a linear
RGB contribution to a scalar sampling target. It returns the dot product with
`(0.2126, 0.7152, 0.0722)`. Decode encoded colors before calling it and keep any
clamp or support floor in your estimator. For example, ReSTIR DI applies
`max(ComputeSceneLinearLuminance(contribution), MINIMUM_TARGET_RADIANCE_PER_AREA)`
so a sample can retain support at a different receiver.

To sample a camera aperture in a Slang shader, add `#include "aperture.slang"` and call
[`SampleUnitAperture`](../modules/foundation/math.md#aperture-sampling). The scene
interface does not include it, and the Shader API panel lists its declaration.

A LUSL shader can include `spatial_antialiasing.luslh` for the FXAA 3.11 edge
search that the [Antialias node](#antialias-raster-output) and the viewport share.
Implement `AntialiasingSource::LoadLuma` for your image, clamping the pixel with
`ClampPixel`. `FindAntialiasingBlend` returns the neighbour across the edge and its
weight, and your shader mixes its own colors:

```lusl
#include "spatial_antialiasing.luslh"

AntialiasingBlend blend = FindAntialiasingBlend(pixels, pixel, pixels.LoadLuma(pixel), ANTIALIASING_BALANCED);
float32x3 across = LoadDisplayColor(ClampPixel(pixel + blend.OffsetPixel, size));
color = lerp(color, across, blend.Weight);
```

When you write a template or engine shader:

- Keep only the technique in the package: its estimator, its Graph-setting bindings,
  its random-dimension table and its entry functions.
- Move a general function (math, sampling, MIS, a record codec, a scene query) to
  its owner: scalar and sampling math to FoundationMath's `shaders/` with a C++
  mirror and a CPU/GPU parity case, scene and record helpers to the Renderer's
  `shaders/`. Document it in the operations table above.
- Give an engine function a name that no released template defines. Existing
  projects keep their copied package sources, and a global function with the same
  signature would fail to compile beside them.
- Add the file to the helper staging list in `cmake/LudusRenderGraph.cmake`, the
  Renderer or FoundationMath install list and the editor's Shader API resources.

`scripts/python/render_graph_duplicates.py` runs through `source_policy.py` in the
Source formatting job. It rejects a function, struct or enum whose definition two
template packages repeat, ignoring comments and spacing. Entry functions that a
package manifest names are exempt. An edited or renamed copy is not detected, so
review still asks whether a helper should be shared. Its baseline,
`config/render_graph_duplicates.json`, lists the remaining copies; it may only
shrink, so remove an entry in the change that moves its function to the engine.

## Find the visible parts of a segment

`FindVisibleLineIntervals` answers a visibility question for a whole segment at
once: which parts of it does a receiver see past opaque scene triangles? It is the
line query of Niels Billen and Philip Dutré,
[*Line Sampling for Direct Illumination*, Computer Graphics Forum 35(4), EGSR 2016](https://doi.org/10/f84z2h),
section 4, which intersects the shadow triangle spanned by the receiver and the
segment with each occluder. The [line-sampling template](render-graph-templates.md#sample-lights-along-lines)
uses it on chords of emissive triangles.

```slang
LineSegment segment;
segment.StartWorld = chordStartWorld;
segment.EndWorld = chordEndWorld;
segment.TriangleIndex = emitterTriangle; // or SCENE_INVALID_INDEX
LineVisibility visibility;
SceneQuery status = FindVisibleLineIntervals(scene, queries, receiver, segment, visibility);
// visibility.Intervals[0, IntervalCount): sorted, disjoint [start, end) parameters in [0, 1]
```

| Result | Meaning |
| --- | --- |
| `SceneQuery::Miss` | No opaque triangle removes any part of the segment: one interval, `[0, 1]` |
| `SceneQuery::Surface` | At least one opaque triangle removes length; a fully occluded segment has zero intervals |
| `SceneQuery::Failure` | `queries.HasFailed` is latched and `visibility` is zero; the sample shows the error color |

To reset a `LineVisibility` you keep across calls, use `ClearLineVisibility`
rather than assigning `(LineVisibility)0`. On an Apple M5 under macOS 26.6 the
whole-struct zero followed by indexed interval stores lost those stores in large
merged kernels. For the same reason, read the intervals in the function that
called the query and pass on only what you need from them, such as the visible
length or a drawn parameter, rather than copying a `LineVisibility` into other
functions or structs.

`VisibleLengthWorld` is the visible length in metres; parameters run from
`StartWorld` (0) to `EndWorld` (1). Geometry matches `TestVisibility`: the receiver
is offset as `SpawnSurfaceRay` offsets it toward the segment's midpoint, and the
endpoints are offset toward the receiver on `segment.TriangleIndex`. The receiver's
and the carrying triangle are excluded. Triangles coplanar with the shadow
triangle, behind the receiver or beyond the segment do not occlude. The query draws
no random dimensions: its result depends only on the receiver, the segment and the
packed scene.

Bounds. A result holds at most `SCENE_LINE_INTERVAL_CAPACITY` (32) visible
intervals; while scanning, the query keeps at most 31 occluded ones. Occluded
intervals whose gap is at most `SCENE_LINE_INTERVAL_MERGE_TOLERANCE` (1e-6 of the
segment) merge, and shorter visible intervals are dropped. That rule only removes
visible length, so abutting occluders never leak light through a numerical crack.
Each occluder edge is intersected from its lexicographically smaller vertex, so
triangles that share an edge compute the same point. Both constants are defined in
`scene_shader_layout.h` and mirrored in C++ by `scene_shader.hpp`; their values come
from the [point-line feasibility evidence](../../.kiro/specs/point-line-direct-lighting/design.md#4-pl0-evidence).

The query fails, rather than approximating, when the line budget is exhausted, an
earlier query failed, the receiver or the segment's triangle index is invalid, a
position is not finite, the segment is shorter than `SCENE_UNIT_TOLERANCE`, the
receiver lies in the segment's line, or a segment needs more than 31 occluded
intervals.

Alpha policy. Alpha-tested triangles are never clipped. When one crosses the path,
`HasMaskedOccluders` is set, and a point drawn from the intervals must be confirmed
with `TestVisibility`, whose result is that point's visibility. Densities still use
the opaque-only intervals, so sampling and evaluation agree. In an opaque scene the
flag is always false. Render-graph scenes are currently always opaque: their
materials have no alpha mode, so the flag is never set there.

Budget. Each call counts against the scene interface's `line_queries`, which is 0
when absent; see the [manual manifest record](#author-scene-aware-ray-shaders)
above.

Traversal. In every pass, whatever its `TriangleLoop`, `ComputeBvh` or `NativeQuery`
choice, the query walks the renderer's packed BVH in ordinary compute, because
native ray queries cannot be walked with a triangle. Calling it therefore never
makes a package require ray hardware. The walk shares the `ComputeBvh` ray
strategy's node reader, leaf order and 64-entry stack (`ray_bvh_nodes.slang`). It
visits a node when its box overlaps the shadow triangle, by the separating-axis test
of Tomas Akenine-Möller,
[*Fast 3D Triangle-Box Overlap Testing*, Journal of Graphics Tools 6(1), 2001](https://doi.org/10.1080/10867651.2001.10487535).
Each box is widened by a rounding margin, so the walk visits every triangle that a
scan would clip and computes each interval with the same arithmetic. The intervals
are therefore bitwise equal to a scan's except where insertion order matters: a
segment that overflows the occluded capacity, or a nonfinite interval met before the
segment is fully occluded. Once the segment is fully occluded, the walk stops, and
`HasMaskedOccluders` is false whenever no length is visible. An exhausted stack fails
the query; the BVH builder's 48-level depth limit keeps admitted scenes within it.
Set the scene interface's `line_traversal` to `"TriangleLoop"` to scan every packed
triangle instead, for example to compare on a scene of your own.

Measured on an Apple M5 (macOS 26.6) at 96×64 pixels, with one line query per pixel
in the [line-sampling template](render-graph-templates.md#sample-lights-along-lines)'s shading pass and
`ComputeBvh` rays in both runs, the first 500,000 triangles of Intel's Sponza took
2.2 ms per frame with the BVH and 427-452 ms with the scan, with byte-identical
images. On the 14-triangle Cornell-style room the BVH pass was 13-28% slower than
the scan. These are measurements, not performance claims; see the
[point-line PL3 evidence](../../.kiro/specs/point-line-direct-lighting/tasks.md#pl3-bvh-line-traversal).

## Raster first hits and secondary rays

The visibility profile rasterizes the first visible surface, then reconstructs it in
an authored scene-aware ray callback. It stores identity rather than evaluated
normals or material channels. One RGBA8Unorm color attachment and its private
Depth32Float aspect are sufficient. This follows the indirection in Christopher A.
Burns and Warren A. Hunt, [*The Visibility Buffer: A Cache-Friendly Approach to
Deferred Shading*, JCGT 2(2), 2013](https://jcgt.org/published/0002/02/04/).

In an open graph, right-click the canvas or a configuration in **Outline**
and choose **Apply Configuration Template...**, then **Visibility buffer + depth**, **Opaque material resolve**,
**Visibility + secondary rays — barebones**, **Visibility + secondary rays** or [**Tiled vbuffer NEE**](render-graph-templates.md#select-emitters-per-screen-tile-tiled-vbuffer-nee).
Enter a new configuration name or select an
existing empty one. In a library asset, this fills that configuration. On the root
canvas, it creates a library asset and inserts a Subgraph node into the selected
parent configuration. Existing nonempty configurations are preserved.

| Configuration template | Parent inputs | Outputs |
| --- | --- | --- |
| Visibility buffer + depth | `scene: Scene`, `view: View`, `visibility: ColorTexture`, `depth: DepthTexture` | `visibility: ColorTexture`, optional `depth: DepthTexture` |
| Opaque material resolve | `scene: Scene`, `view: View`, `color: ColorTexture` | Shaded `color: ColorTexture`, optional `visibility: ColorTexture` and `depth: DepthTexture` |
| Visibility + secondary rays — barebones or Visibility + secondary rays | `scene: Scene`, `view: View`, `color: ColorTexture` | `color: ColorTexture`, optional `visibility: ColorTexture` and `depth: DepthTexture` |
| Tiled vbuffer NEE — many-light direct lighting | `scene: Scene`, `view: View`, `color: ColorTexture` | `color: ColorTexture`, optional `visibility: ColorTexture` and `depth: DepthTexture` |
| [Compute ray tracing — primary hits + direct lighting](render-graph-templates.md#use-the-compute-ray-tracing-template) | `scene: Scene`, `view: View`, `color: ColorTexture` | `color: ColorTexture` |

Connect the first template's two attachment inputs to matching single-sample
RGBA8/Depth32Float targets. For **Opaque material resolve** and the ray templates, connect a separate shaded color target.
Their internal visibility and depth targets take their size from that input.
**Opaque material resolve** uses Metal or Vulkan compute and rasterized visibility.
To keep the default clustered renderer available, wire the resolve in a separate root
configuration. Each configuration selects its own lighting pipeline when cooked.
All templates use the parent's camera view. Route the primary output to the next pass or
Export; inspection outputs need connections only when consumed.

Applying a template adds its graph, shader sources, compatible identity attributes
and manifest records in one undo step. **Save** publishes the complete edit.
Ordinary raster shader bytes are retained; the shared `RendererStatic` schema gains
its two visibility attributes, and a separate flat varying/graphics technique
keeps visibility shaders distinct. The exact built-in visibility vertex layout
is compatible with the editor's static preview interface. After updating the
cooking tools, use **Build & Preview** again to recook an older runtime whose
fingerprint included the extra fields; restarting alone does not recook it.
This compatibility does not admit custom vertex fields or changed uniform/binding
layouts. The previous drawable view remains visible if a replacement is rejected.
Unchanged engine-default authoring budgets
expand to the template's budgets; custom limits remain authoritative. If a custom
program limit is too small, the picker offers **Increase and apply**, showing the
current and required counts. Approval raises `budgets.programs` to the required
count together with the template; **Cancel** preserves the draft. Undo/Redo restores
both changes, and **Save** publishes them together. Programs times target profiles
beyond the supported 1536 target artifacts cannot be approved; that error names the
counts and the canvas actions **Remove Unused Shaders** and **Delete Subgraph and Library**,
or suggests reducing target profiles in the shader manifest. Other capacity failures
still report the required repair.
Secondary rays require a native profile. Existing ordinary ray configurations can
share the package: their callbacks, payload source and query limits are retained.
The shared `ScenePayload` needs a `float3 Radiance` field; comments, whitespace and
additional fields are accepted, with full payload validation at build time. An
unsupported ray interface version or incompatible payload reports the specific
repair and preserves the draft. Changed copies of the template's sources, programs or
varying schema move the import, including its shared raster producer, to a
[numbered copy](render-graph-templates.md#when-template-names-are-already-in-use). The same canonical libraries back the New Render Graph starters and are
included in installed SDK packages.

Choose a starter in **New Render Graph → Template**. The editor copies the
complete editable graph, manifest and shaders into `graphs/<name>/` and opens it.
Each uses explicit GraphicsPipeline nodes and a shared view-relative **RenderSize**
node connected to every attachment. Edit RenderSize from Properties or the canvas
node editor to resize them together.

| Template | Result |
| --- | --- |
| **Visibility buffer + depth** (`visibility-buffer`) | One raster pass exports the exact RGBA8 identity image and its Depth32Float attachment. The identity image is the camera output; its alpha channel encodes identity rather than transparency. No ray-tracing capability is needed. |
| **Opaque material resolve** (`opaque-material-resolve`) | The visibility subgraph feeds a native compute pass for unshadowed material shading. Exports shaded color, identity and depth. Requires Metal or Vulkan compute. |
| **Visibility + secondary rays — barebones** (`secondary-ray-starter`) | Preview geometric normals and write your own rays from the visible surface. Uses Compute BVH on Metal or Vulkan. |
| **Visibility + secondary rays** (`visibility-secondary-rays`) | The reflection example traces a reflected or refracted ray and shows emission and environment lighting. It also exports visibility and depth for inspection. Requires native Metal or Vulkan ray tracing. |
| **Hybrid shadows — ray-traced analytic light shadows** (`hybrid-shadows`) | The same raster producer feeds one ray pass that lights the first surface with the World's directional, point and spot lights, each shadowed by a ray, then ToneMap. Exports visibility and depth for inspection. Requires native Metal or Vulkan ray tracing. See [Shadow analytic lights with rays](#shadow-analytic-lights-with-rays). |
| **Hybrid reflections — roughness-aware ray-traced reflections** (`hybrid-reflections`) | The same raster producer feeds one ray pass that lights the first surface like Hybrid shadows and traces one reflection ray per pixel from its GGX specular lobe, then Accumulate and ToneMap. Exports visibility and depth for inspection. Requires native Metal or Vulkan ray tracing. See [Trace rough reflections](#trace-rough-reflections). |
| **Hybrid indirect diffuse — one diffuse bounce** (`hybrid-indirect-diffuse`) | Raster first hits feed one native ray pass for direct light and one diffuse bounce. Accumulate reconstructs the scene-linear signal before tone mapping. Exports visibility and depth. See [Trace one diffuse bounce](#trace-one-diffuse-bounce). |
| **Tiled vbuffer NEE — many-light direct lighting** (`tiled-vbuffer-nee`) | The same raster producer feeds three ray passes that build one emitter-selection table per 16 × 16 tile and shade direct mesh-emitter lighting with MIS, then Accumulate. Exports visibility and depth for inspection. Requires native Metal or Vulkan ray tracing. See [Select emitters per screen tile](render-graph-templates.md#select-emitters-per-screen-tile-tiled-vbuffer-nee). |

To start tracing from each visible point, choose **Visibility + secondary rays — barebones**.
Select **Final output** to see world-space geometric normals mapped to RGB, with black
for background. The raw **visibility** output can look black even on a covered pixel.
Triangle zero has zero in all three RGB bytes and its instance is in alpha.

Open `main_shaders/generate.lusl` (under `secondary_ray_starter/` for a canvas import).
`LoadVisibilitySurface` reconstructs the first hit from the raster pass without
spending a ray query. The starter stops there. To send one ray along the geometric
normal, replace the preview return with this code in `GenerateRay`.

```cpp
Ray ray = SpawnSurfaceRay(hit, hit.GeometricNormalWorld, launch.CameraRay.MaxDistanceWorld);
ScenePayload payload = 0;
TraceAndShade(scene = scene, queries <=> queries, ray = ray, payload <=> payload);
return payload.Radiance;
```

The supplied callbacks return white for a secondary hit and black for a miss.
The standalone graph allows one surface query and one visibility test per pixel.
Select the `trace` node in `SecondaryRayStarter` to [change traversal or invocation](render-graph-ray-passes.md#reuse-ray-callbacks-in-compute-pipelines).
The graph exports color directly. Add Accumulate and ToneMap if your algorithm needs them.

To build on **Opaque material resolve**, open its `OpaqueMaterialResolve`
library configuration in `resolve_library.lurender.json`. Its inputs are Scene,
View and a color target. The nested `VisibilityBuffer` uses that target's size.
The compute node loads the raster hit and evaluates its material, emission and
unshadowed directional, point and spot lights. Clear pixels show the World
environment. Edit `main_shaders/resolve.lusl` to change the shading, or wire
another pass to the library's color, visibility or depth output. Color is linear
RGBA8Unorm and clamps at one. The template's producer draws single-sample opaque
static triangles; to add masked coverage, see
[Masked visibility producers](render-graph-authoring.md#masked-visibility-producers). The resolve uses the
native scene-compute profile and issues zero ray queries. Select this template
explicitly for a new graph.

Create the same packages through the CLI:

```bash
ludus render-graph new graphs/Visibility --template visibility-buffer --output offscreen \
  --renderer-static --profiles metal wgsl
ludus render-graph new graphs/Opaque --template opaque-material-resolve --output offscreen \
  --renderer-static --profiles metal
ludus render-graph new graphs/Starter --template secondary-ray-starter --output offscreen \
  --renderer-static --profiles metal
ludus render-graph new graphs/Reflections --template visibility-secondary-rays --output offscreen \
  --renderer-static --profiles metal wgsl
ludus render-graph new graphs/Shadows --template hybrid-shadows --output offscreen \
  --renderer-static --profiles metal wgsl
ludus render-graph new graphs/RoughReflections --template hybrid-reflections --output offscreen \
  --renderer-static --profiles metal wgsl
ludus render-graph new graphs/DirectLighting --template tiled-vbuffer-nee --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. The raster-only template also accepts `wgsl` alone.
The canonical packages are shipped with the SDK:
[visibility and depth](../../modules/graphics/renderer/render_graphs/visibility_buffer/main.lurender.json),
[secondary rays](../../modules/graphics/renderer/render_graphs/visibility_secondary_rays/main.lurender.json),
[hybrid shadows](../../modules/graphics/renderer/render_graphs/hybrid_shadows/main.lurender.json),
[hybrid reflections](../../modules/graphics/renderer/render_graphs/hybrid_reflections/main.lurender.json)
and [tiled vbuffer NEE](../../modules/graphics/renderer/render_graphs/tiled_vbuffer_nee/main.lurender.json).
Existing graph folders are never overwritten; cancelling creation writes nothing.

The secondary-ray starter calls `LoadVisibilitySurface` in
[`main_shaders/generate.lusl`](../../modules/graphics/renderer/render_graphs/visibility_secondary_rays/main_shaders/generate.lusl), evaluates the resolved material, and traces one
base-color-tinted ideal reflection with `SpawnSurfaceRay` and `TraceAndShade`.
Its closest-hit callback returns authored surface emission; its miss callback
returns the authored environment. Primary surface emission is added separately.
It uses one surface-query slot and no visibility queries: reconstruction consumes
neither. The starter has no recursive bounce, roughness/metallic BRDF, direct-light
sampling, accumulation or denoising. A scene without emission or environment
lighting produces black. These are editable transport choices, not engine lights.

### Shadow analytic lights with rays

The **Hybrid shadows** starter is the first RT2 effect: raster primary visibility
with ray-traced visibility for the World's directional, point and spot lights.
[`main_shaders/shade.lusl`](../../modules/graphics/renderer/render_graphs/hybrid_shadows/main_shaders/shade.lusl) calls `LoadVisibilitySurface`, evaluates the resolved
material and emission, and visits the analytic lights in scene catalog order.
Each light that can reach the receiver adds the standard BSDF times its
incident coefficient and receiver cosine, and `TestVisibility` traces one shadow
ray towards it. A ray starts at the reconstructed first hit, so a blocker outside
the camera frustum, or behind the near plane, still casts its shadow; the
whole-scene shadow map of the [default graph](render-graph-authoring.md#directional-shadows) also keeps it.
Shadow rays are `TestVisibility` queries from the scene's offset surface point, and
alpha-masked materials occlude as the scene's visibility traversal tests them. No
shadow map, receiver bias or filter is involved.

The ray technique grants 16 visibility queries, the interactive maximum, and the
shader's `MAXIMUM_SHADOW_RAYS` matches it. The first 16 contributing lights at a
pixel are ray shadowed. Any further contributing light is added unshadowed,
like the default graph's point and spot lights. Each light is counted once.
Lights do not use the raster **Raster Shadows** flag; every analytic light is a
ray-shadow candidate. Mesh emitters and the environment light no surface here,
so the template does not double light what [tiled vbuffer NEE](render-graph-templates.md#select-emitters-per-screen-tile-tiled-vbuffer-nee)
or ReSTIR DI estimate. Misses show the environment. Glass shows only its emission
because no analytic light reaches its delta lobes.

Punctual lights cast hard shadows, and one deterministic ray per light gives a
noise-free signal, so the graph keeps no history and applies no reconstruction
filter: its raw and displayed images differ only by ToneMap. Area-light soft shadows
come from the tiled vbuffer NEE template and roughness-aware reflections from
[Hybrid reflections](#trace-rough-reflections), each with its own reconstruction and
history contract. Indirect diffuse remains the later RT2 effect. Devices without native
ray tracing reject preparation; the default raster graph is their shadow route.

The `[hybrid-shadows]` GPU regression renders one closed box blocker over a planar
receiver under a directional light, from a camera window that contains the blocker
and from one that excludes it. A float64 slab test projects the blocker along the
light ray of each pixel centre. The template, the default graph's shadow map and the
RT1 reference (CPU oracle and GPU compute, centre rays, first-surface direct output)
must classify every pixel away from the boundary as lit or shadowed like that
oracle, with no false occlusion, and place the measured left shadow edge within half
a pixel of the projected edge. Lit pixels must match the RT1 CPU BSDF value, and the
template must match the GPU RT1 image within one RGBA8 code plus 1%. The template's
and default graph's copies for this test disable ToneMap and read clamped linear
colour. On an Apple M5 with Metal, all four routes classify every interior pixel
correctly in both windows. The template's and the shadow map's lit radiance lie within
0.0019 and 0.0020 of the RT1 CPU BSDF value of 0.445. The template lies within 0.0019
of the GPU RT1 image, and both graphs measure the edge 0.2 and 0.4 pixels from the
projection, the pixel-centre quantization. This fixture does not separate the two
graphs: the default graph's whole-scene shadow fit also keeps the offscreen shadow.
The same tag covers a curved-receiver regression with the default directional
shadow atlas and the raster route selected by RT2 activation. It compares
visibility against rays on the tessellated receiver at steep and grazing angles
and checks both interior occlusion and the contact edge. See the
[fixture and bias contract](../architecture/renderer-systems.md#hybrid-and-real-time-transport).

Run `ludus_renderer_render_tests "[.benchmark][hybrid-shadows]"` for punctual
shadow timings on a native device. After warmup, the benchmark reports the
median and 95th percentile over 21 geometry edits and 21 steady-state frames.
The edit interval starts at the new extraction and ends at drawable publication.
It includes scene preparation, acceleration structure work and the polling
interval. The device's pass timestamps measure the shadow-ray compute pass.
This template has no filter pass.

Extend the manifest's `RendererStatic` vertex schema with these two fields:

| ID (example) | Type | Semantic | Location | Meaning |
| --- | --- | --- | --- | --- |
| `Primitive` | Float2 | TEXCOORD4 | 6 | Low/high 16-bit halves of the original mesh-local triangle index |
| `DrawInstance` | Float2 | TEXCOORD5 | 7 | Mesh-table draw reference and original extraction item/instance index |

The existing first six attributes stay unchanged. The renderer recognizes this
eight-attribute interface and expands indexed triangle corners **only for this
profile**. This costs additional mesh memory; ordinary six-attribute raster meshes
keep their indexed representation. IDs do not depend on culling, batching order,
physical draw-call numbers, material-slot packing, or native acceleration-structure
primitive order. Draw/instance references are generation-local, not persistent IDs.

Add matching Float2 fields to the varying schema at distinct locations, with
`"interpolation": "Flat"`, and copy them through the vertex shader. These fields
can use different names; location and type establish the vertex ABI. The compiler
supplies the packing functions when `RendererStatic` has this visibility interface:

```slang
float4 ShaderMain(RasterVarying input)
{
    uint instanceIndex = uint(round(input.DrawInstance.y));
    uint primitiveIndex = GetRasterPrimitiveIndex(input.Primitive);
    return EncodeVisibility(instanceIndex, primitiveIndex);
}
```

The standard encoding stores the primitive's low/middle/high bytes in RGB and
`instanceIndex + 1` in A. All-zero clear denotes background and A=255 is reserved
for invalid input. The RGBA8 codec admits **254 renderables** (extraction
indices 0–253) and primitive indices through `0xffffff`. Culling and pass selection
preserve extraction indices. A configuration using the visibility vertex interface,
including a raster-only label export, rejects a larger extraction before upload.
The preview keeps its last drawable view. Reduce the renderables in the view or
select a non-visibility configuration. SDK callers get `CapacityExceeded` with
`RenderGraphSceneRejection::VisibilityCapacity` and the requested count in
`RenderGraphReport::VisibilityItemCount`.

Packing an out-of-range ID in shader code still writes an invalid sentinel.
Unresolved scene references report reconstruction failure. Instance identity
resolves the geometry and material bindings without a separate draw channel. Use opaque writes with no sRGB encoding, blending, filtering, mipmaps or
MSAA resolve. Every channel is a normalized byte, not a floating-point bitcast of
the whole integer.

Add `"visibility_buffer": true` to the ray technique's existing `scene_interface`.
On the ray node, add one read-only ColorTexture and one DepthTexture input and wire
them from the raster's color/depth outputs. Their port names are authored. The ray
node's color output still names its **separate** writable color input as `target`.
The first visibility ray invocation requires its producer to be the immediately
preceding opaque ColorAndDepth operation, using the same View and matching fixed
or view-relative extents. Both producer aspects must Clear/Store. Up to three
further ray invocations of the same ordered sequence (for example ReSTIR DI's
initial, temporal and shade passes sharing persistent Buffer nodes) may wire the
same raster color/depth outputs; each must follow the previous one directly and
read the same View. The producer rasterizes once per frame and every invocation
samples that image, so a ray invocation cannot target the visibility image. The
[sequence fixture](../../tests/sdk_consumer/rg2/visibility_sequence/main.lurender.json)
reconstructs one raster image in three passes. Its visibility
shader pair has no authored uniform bindings. Masked/transmissive/deformed geometry,
world-grid/overlay packets, multisampling and reverse/infinite depth remain outside
this initial profile. The technique flag enables visibility support for the
package. Each configuration selects its ordinary or visibility shader bindings
from its authored ray inputs; ordinary configurations keep their original
resources. A configuration cannot mix ordinary and visibility ray invocations.
The compiler keeps their callback dispatch tables and reflected resource layouts
separate, and both runtime-package and generated-header paths select the matching
profile. A visibility invocation requires the paired inputs; ordinary invocations
do not acquire texture inputs implicitly.

In raygen, reconstruct the surface before authoring secondary transport:

```slang
float3 GenerateRay(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries)
{
    SurfaceHit hit;
    SceneQuery status = LoadVisibilitySurface(scene, launch, inoutQueries, hit);
    if (status == SceneQuery::Miss)
        return EvaluateEnvironment(scene, launch.CameraRay.DirectionWorld);
    if (status != SceneQuery::Surface)
        return float3(-1);

    MaterialSample material = EvaluateMaterial(scene, hit);
    // Author your BSDF/light sampling here; this example traces a reflection.
    float3 directionWorld = reflect(launch.CameraRay.DirectionWorld, material.ShadingNormalWorld);
    Ray secondary = SpawnSurfaceRay(hit, directionWorld, launch.CameraRay.MaxDistanceWorld);
    SurfaceHit secondaryHit;
    SceneQuery secondaryStatus = TraceClosest(scene, inoutQueries, secondary, secondaryHit);
    return secondaryStatus == SceneQuery::Miss ? EvaluateEnvironment(scene, directionWorld) : float3(0);
}
```

`LoadVisibilitySurface` loads exact texels, resolves instance/primitive through a
sorted immutable indirection, and places the hit where the pixel-centre camera
ray meets the stored triangle. It does not unproject stored depth: conventional
float32 depth with a centimetre near plane places a point centimetres along its
ray at tens of metres, which at grazing incidence moves it off the triangle at
its edges. Where rasterizer vertex snapping lets the ray pass just outside the
triangle, the hit is the boundary point nearest the ray, accepted within 1/16 of
a pixel at that distance. The camera ray is built about the eye (`CameraClipToEye`),
so a camera far from the world origin stays within that tolerance of the raster
projection. The depth texel is still validated. It fills the incoming
camera ray, distance and front-face state in addition to the attributes supplied
by `GetSurfaceHit`. Background returns MISS; invalid IDs or depth, or a triangle
farther from the ray, latch the Stored record failure and return FAILURE.
Reconstruction uses no ray query budget. `EvaluateMaterial` applies the triangle's slot and
instance overrides; material identity is not duplicated in the image. Material
sampling retains the scene interface's fixed-mip policy.

`LoadVisibilityAndShade(scene, queries, launch, payload)` is the visibility
counterpart of `TraceAndShade`: it reconstructs the first hit, then runs the
current pass's closest-hit callback for a surface or its miss callback with
`launch.CameraRay` for background, and returns the same status. A raygen shared
by an ordered sequence, such as ReSTIR DI's, can replace
`TraceAndShade(scene, queries, launch.CameraRay, payload)` with it and keep each
pass's callbacks unchanged.

SDK hosts should set
`DeviceDescription.Storage.ResourcesPerGraph` to at least
`renderer::VISIBILITY_GRAPH_RESOURCE_CAPACITY` before creating their device. The
editor requests this budget. It covers fixed transport/image inputs plus each
mesh's vertex/index buffers and both optional structured buffers; the default RHI quota can be sufficient for small
fixtures but is not the full graph mesh limit. Quotas are admission ceilings,
not eager allocations.

Runtime preparation puts the raster producer and compute reader in one ordered
RHI graph. Color and depth views, immutable scene resources and bindings are
retained through submission completion. A new scene/camera generation prepares a
replacement; rejection preserves the last drawable generation. No CPU readback or
primary acceleration-structure query is used. The
[source/SDK fixture](../../tests/sdk_consumer/rg2/visibility/main.lurender.json)
and its [manifest](../../tests/sdk_consumer/rg2/visibility/main.lushader.json.in)
exercise the complete path, including a secondary ray. Runtime package version 10
adds the two optional read indices; older version-7/8/9 packages retain their existing
behavior when decoded.

SurfaceHit includes InstanceIndex, original mesh-local Primitive, source identity,
MaterialIndex, SourceMaterialIndex, MaterialKind, MaterialSlot, EmitterIndex, barycentrics,
UV, geometric/shading normals, tangent and position error. MaterialIndex addresses
the resolved instance/slot table used by GetMaterial; SourceMaterialIndex is the
original global assignment, or the default sentinel. MaterialKind is a
`SceneMaterialKind`: `Assigned`, `Default` or `Error`. Checked data getters return IsValid=false for invalid indices;
authors must not use invalid results. Query/ray failures latch HasFailed and
produce diagnostic pixels. Miss/clear is SceneQuery::Miss, hit/occluded is
SceneQuery::Surface, and failure is SceneQuery::Failure.

Random sampling is available directly in ray generation, closest-hit and miss.
The renderer initializes a deterministic stream from the seed, pixel and
progressive sample index before invoking raygen. Each call advances the stream:

```slang
const float u = SampleUniformFloat01(queries);
const float v = SampleUniformFloat01(queries);
const float root = sqrt(u);
const float2 barycentric = float2(root * (1 - v), root * v);
```

Both draws are uniform pseudorandom values in `[0, 1)`; the barycentrics sample
a triangle uniformly in area. These helpers require no launch field, seed or
dimension counter in `ScenePayload`. Forward the same `queries` through callbacks and continuations;
do not reset or copy its sampling state. `SelectLight(scene, queries)` shares this
stream and consumes one dimension when the source set is nonempty. A bounded
selection failure latches `HasFailed`; an empty source set is an ordinary no-sample
result and consumes no dimension.

For a uniform unsigned integer, pass an inclusive lower bound and an exclusive
upper bound:

```slang
const uint index = SampleUniformUInt(queries, 0, count);
```

For positive `count`, this returns an index in `[0, count)`. Any `uint` bounds
with `minimumInclusive < maximumExclusive` are supported, including values near
the largest unsigned integer. A one-value range still consumes one dimension
and always returns its lower bound. The helper reuses FoundationMath's unbiased
bounded integer mapper; it does not scale a float or apply a modulo reduction.
Empty/reversed ranges latch `HasFailed`, return zero and consume no dimension.
Stream exhaustion or bounded-mapping failure also latches `HasFailed` and returns
zero, which must not be used as a sample after failure. Float draws, integer draws
and automatic light selection share the same invocation stream.

Pass a fixed-size float array or a `float2`, `float3`, or `float4` to
`SampleSceneWeightedIndex` to choose an index by weight.

```slang
const uint index = SampleSceneWeightedIndex(queries, float3(2, 0, 6));
```

Each index has probability proportional to its weight, so the example selects
index 0 one quarter of the time and index 2 three quarters of the time. Weights
may be normalized or unnormalized. Float precision limits how small a weight
can be relative to the total and still occupy an interval. The helper uses a
linear scan and draws one dimension from the invocation stream before validating
the weights. Negative or nonfinite weights and a zero total latch
`LUDUS_SCENE_FAILURE_INVALID_ARGUMENT`. An exhausted stream latches
`LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED`. A prior failure preserves its first
reason and leaves the stream in place. Each failure returns
`SCENE_INVALID_INDEX`. LUSL exposes fixed-size float arrays and
`float32x2`, `float32x3`, and `float32x4` through `scene_shader.luslh`.

The stream admits dimensions zero through FoundationMath's
`RANDOM_MAX_DIMENSION`, inclusive. Exhaustion latches `HasFailed` and returns
zero/no sample; the renderer rejects that invocation's result. Scheduling other
pixels does not change the stream. Changing the callback's draw order does.
`SampleUniformFloat01(launch, dimension)` returns a uniform pseudorandom float in
`[0, 1)` keyed by the launch seed, linear pixel index, progressive sample index
and explicit dimension. Both it and `SelectLight(scene, launch, dimension)` leave
the automatic stream at its current dimension. For image launches, explicit and
automatic draws can use the same addresses, so reserve disjoint dimensions when
combining them.

### Migrate existing shader draws

Update copied project shaders before rebuilding them against the new SDK.
Replace each call by its argument list.

| Previous call | Current call |
| --- | --- |
| `SampleSceneRandom(launch, dimension)` | `SampleUniformFloat01(launch, dimension)` |
| `SampleSceneRandom(queries)` | `SampleUniformFloat01(queries)` |
| `SampleSceneRandom(queries, minimumInclusive, maximumExclusive)` | `SampleUniformUInt(queries, minimumInclusive, maximumExclusive)` |

For these renames, keep the arguments and their evaluation order. In LUSL, keep
the explicit `inout` on the stream argument. The replacements preserve the draws, dimension
consumption, and failure behavior. The SDK exports the current names, so the
source rename is required when recompiling older graph projects. Existing built
packages need no format migration.

`EvaluateIncidentEnvironmentPdfSolidAngle(scene)` now needs the direction it
evaluates: `EvaluateIncidentEnvironmentPdfSolidAngle(scene, directionWorld)`. Pass
the unit world direction of the ray that reached the environment. HDR environments
no longer have one density for every direction, so a copied shader that keeps the
old call fails to compile instead of weighting its samples wrongly. Shaders that
use `SampleLight`, `EvaluateLightAlongRay` or `EvaluateEnvironmentPdfSolidAngle`
need no change. Rebuild a graph to give it the new proposal; an existing built
package keeps the uniform one, and both estimate the same image.

### Name sampling APIs and proposal hooks

Name new draws `Sample<Distribution><Domain>`, as in `SampleUniformFloat01`.
Express the sampling source in the parameters. Use `SelectLight`-style names
for choices from scene data and keep their matching PMF functions.
The existing `SampleSceneWeightedIndex` spelling identifies the categorical
draw from caller-provided weights.

Name sample patterns for how they arrange unit coordinates, such as stratified
pixel or scrambled Sobol, and declare their dimension groups and sample count
constraints. For a typed proposal hook, name its role in the graph, such as
`ContinuationProposal`. Name its methods for the outcome and probability
measure, such as `TrySampleDirection` and `EvaluatePdfSolidAngle`. Use the same
bound proposal type for the draw and its probability evaluation. See the
[renderer sampling architecture](../architecture/renderer-sampling.md#project-authored-proposals)
for the typed hook contract.

### Sample scene lights from the invocation stream

The default distribution is uniform over analytic sources, emitting instance/slot
groups and the optional environment. Mesh triangles are selected by world area,
then sampled uniformly on the triangle. Splitting a triangle does not multiply
its source selection probability. Emission maps are sampled at the actual UV;
black texels and back-side one-sided samples remain zero-contribution events.
The environment has its own proposal, described [below](#sample-the-environment).

`SampleLight(scene, pointWorld, policy, queries)` draws from the same invocation
stream as the uniform and weighted draws. Pass a position in world metres, such as a point
on a diffraction edge, or pass a `SurfaceHit`. With eligible lights, the call
reserves one slot for choosing the light and three for its incident sample.
Empty eligible light sets leave the stream in place. If the remaining stream
cannot fit the reservation, the call returns no sample and latches `HasFailed`.

```slang
SceneLightSample light = SampleLight(scene, pointWorld, LightSelectionPolicy::Uniform, queries);
if (light.Incident.HasSample == false)
    return float3(0);

SceneQuery visibility = TestVisibility(scene, queries, pointWorld, light.Incident);
float probability = light.Selection.SelectionPmf * light.Incident.ConditionalProbability;
```

The visibility ray starts at `pointWorld`. It connects to the sampled endpoint
for a finite light, including the usual mesh endpoint offset, and uses the
sampled direction for an infinite light. `SceneQuery::Miss` means the connection
is clear. Both forms use the visibility query budget and are available in Slang
and LUSL.

Use `SampleLight(scene, pointWorld, launch, selectionDimension, incidentDimension,
policy, queries)` when a shader needs fixed addresses across branches or passes.
Keep the selection slot outside the `SCENE_INCIDENT_LIGHT_DIMENSION_COUNT` slots
starting at `incidentDimension`. Mesh lights read all three slots and the
environment reads the last two. Directional, point and spot lights read none.
The addressed overload leaves the invocation stream in place. If a needed
address is exhausted, it latches the invocation failure. A source index outside
the catalog returns no sample.

The Compute ray tracing template passes a `SurfaceHit` from `GetSurfaceHit` to
both operations. A hit from `TraceClosest` works too. `SampleLight` uses the
hit's position and `TestVisibility` applies the triangle's origin offset.

The incident probability is a density per steradian for
`IncidentLightMeasure::SolidAngle` and a mass for `IncidentLightMeasure::Discrete`.
Analytic delta samples have
conditional mass one and zero competing solid-angle density. For MIS after a
BSDF sample, pass the trace result, original receiver position and same
selection policy to `EvaluateLightAlongRay`. Multiply its source PMF by its
conditional solid-angle density.
See the [light sampling architecture](../architecture/renderer-systems.md#unified-light-discovery-and-incident-sampling).

### Sample the environment

`SampleLight` and `SampleIncidentLight` propose directions from an HDR environment
map in proportion to each texel's luminance times its solid angle, as RT1 does. A
small sun in a map then receives most of the environment's samples. The proposal
picks a row of the map, then a texel in that row, then a direction uniform in solid
angle inside the texel. The sample carries that texel's radiance and density, and
`EvaluateIncidentEnvironmentPdfSolidAngle(scene, directionWorld)` returns the same
density for a direction that another strategy sampled.

| Environment | Conditional density per steradian |
| --- | --- |
| HDR map with radiance | `P(row) * P(texel given row) / texel solid angle`; zero in a black texel |
| Constant colour, or a map without radiance | `1 / (4 * pi)` |
| Atmosphere sky that lights the scene | `1 / (4 * pi)` |
| None | `0`, with no light sample |

Source selection is separate and unchanged: `LightSelectionPolicy` still gives the
environment one share of the lights, however bright it is.

The renderer stores each probability as a whole number of `2^-24` steps, the grid of
`SampleUniformFloat01`, and rounds each row's and each texel's cumulative
probability to a step. A row or texel with radiance always keeps at least one step,
so a dim sky beside a sun stays reachable and the estimator stays unbiased. Each of
`P(row)` and `P(texel given row)` therefore differs from the exact luminance
proportion by at most one step where every lit entry is worth more than a step, plus
binary32 rounding of their quotient (relative `2e-6` in the tests). Where a map's
contrast leaves entries below one step, those entries are drawn more often than
their share, and the density says so exactly.

The proposal follows Matt Pharr, Wenzel Jakob and Greg Humphreys,
[*Physically Based Rendering*, 4th edition](https://pbr-book.org/4ed/Light_Sources/Infinite_Area_Lights),
section 12.5.2 ("Image Infinite Lights"). Thank you to the authors. The integer
steps are a departure from the book's floating-point tables. MIS compensation, from
the same section, is not applied.

Code: `BuildEnvironmentSamplingTable` (`environment.cpp`) builds the table,
`renderer_gpu_preview_layout.h` declares its layout, and `SampleEnvironmentMap` and
`EvaluateEnvironmentMapPdf` (`scene_shader.lusl`) read it.

Measured with the **Compute ray tracing** starter's `ComputeBvh` configuration, which
estimates direct light with one `SampleLight` proposal per sample. The scene is a room
open to a 256x128 map, 384x256 pixels. "Before" is the same template built from the
SDK's previous shaders, with a uniform direction for every environment.

| Map | Before, 64 samples | After, 64 samples | After, equal time |
| --- | --- | --- | --- |
| Sky with a 0.0017 sr sun | 2.241 | 0.0493 | 0.0495 (51 to 72 samples) |
| The same sky without a sun | 0.0436 | 0.0329 | 0.0352 (48 to 59 samples) |

The numbers are linear RGB root-mean-square errors against 4,096 samples with an
independent seed, averaged over four seeds. They come from lavapipe (llvmpipe, LLVM
20.1.2, Mesa 25.2.8, Ubuntu 24.04.5), where the shaders run on the CPU and time is
whole-frame time: lavapipe's pass timestamps leave out compute work. Physical GPU
runs are tracked in the [coverage ledger](gpu-coverage-ledger.md). A constant environment gives bit-identical accumulated radiance before
and after.

![Six renders of a room under a sun-and-sky map, top, and the sky alone, bottom. Left, uniform directions: scattered bright pixels and no sun shadow. Middle, importance sampling: a clear sun shadow with fine noise. Right, the 4,096-sample reference.](../assets/renderer/environment-importance-sampling.png)

*Before at 64 samples, after at 64 samples, and the reference at 4,096 samples. In the
top row look for the sun's shadow on the left wall and floor; in the bottom row compare
the noise on the back wall.*

To repeat it, build that template's package from the earlier revision and run the
opt-in case with its directory:

```bash
LUDUS_ENVIRONMENT_SAMPLING_BASELINE=<directory> ludus_render_graph_ray_tests "[.environment-sampling-benchmark]"
```

Tests: `[environment-sampling]` draws 4,096 directions through `SampleLight` on the GPU
and compares every density and the direction histogram with the CPU distribution,
including the poles, the longitude seam and a black row. The CPU build of the same
kernel runs in `ludus_renderer_cpu_ray_tests`. The Wave tracing template's mean radiance
under an environment map agrees with the RT1 CPU reference within four standard errors.

### Trace rough reflections

The **Hybrid reflections** starter is the second RT2 effect: raster primary
visibility, ray-shadowed analytic light and one reflection ray per pixel whose
spread follows the surface roughness. [`main_shaders/shade.lusl`](../../modules/graphics/renderer/render_graphs/hybrid_reflections/main_shaders/shade.lusl) calls
`LoadVisibilitySurface` and lights the first surface with the World's directional,
point and spot lights as [Hybrid shadows](#shadow-analytic-lights-with-rays) does,
with the standard BSDF and one `TestVisibility` shadow ray per light. It then draws
two values from the invocation stream and calls `SampleStandardSpecularLobe`, which
proposes a direction from the GGX specular lobe's visible normals, and weights the
radiance arriving along it by `EvaluateStandardSpecularLobe`'s value times the
cosine over its density. `TraceClosest` follows the ray. Its hit adds its emission
and its own ray-shadowed analytic light; a miss adds `EvaluateEnvironment`.
A reflected surface outside the camera frustum, or behind the camera, still appears.

Each contribution is assigned once. Analytic lights reach the first surface only
through its shadow rays, and emission, the environment and the light at the hit
reach it only through the specular lobe. The diffuse lobe traces no ray, so mesh
emitters and the environment light neither it nor the reflected surface: those are
[tiled vbuffer NEE](render-graph-templates.md#select-emitters-per-screen-tile-tiled-vbuffer-nee) and the later indirect-diffuse
effect. Materials without a specular lobe (see `HasStandardSpecularLobe`) get no
reflection; glass shows only its emission, as in Hybrid shadows.

The ray technique grants one surface query, the reflection ray, and 16 visibility
queries. The first surface and the reflection hit share them equally, so
`MAXIMUM_SHADOW_RAYS_PER_SURFACE` is 8: the first 8 contributing lights at each
surface are ray shadowed and any further light adds unshadowed. A pixel's raw
signal is one reflection sample. The graph's [Accumulate](#accumulate-ray-samples-explicitly)
node is its reconstruction: a running mean of up to 4096 frames that any accepted
camera, scene, extent or shader change restarts. The template has no spatial filter
and no reprojection, so camera motion restarts the noisy first frames; history is
never carried across a revision. Devices without native ray tracing reject
preparation. The default raster graph is their route, and it reflects only the
environment and sky, never scene geometry.

The `[hybrid-reflections]` regressions compare the template, RT1 (CPU oracle and GPU
compute) and the RT2 raster fallback with a float64 quadrature of a rough metal
receiver's reflection of an offscreen lit panel, across a roughness sweep and a
moving blocker. They check the raw frame, the accumulated mean, the error over the
pixels each motion step changes, and a fresh graph's bit-exact replay. See the
[fixture and measurements](../architecture/renderer-systems.md#roughness-aware-reflections).
Run `ludus_renderer_render_tests "[.benchmark][hybrid-reflections]"` for the
blocker-move preparation latency and the shade pass's GPU time.

### Trace one diffuse bounce

Create the **Hybrid indirect diffuse** starter from the renderer workspace or run
`ludus render-graph new graphs/Main --template hybrid-indirect-diffuse --output offscreen --renderer-static`
with the Metal or SPIR-V profile. Cook the package with the project's ordinary
render-graph build, then select it as the World renderer. The viewport renders
from the current World camera, and an SDK app can stage the same package through
`RenderGraphActivation`.

The visibility and depth raster passes provide the first surface. Each pixel
samples one authored light at that surface, proposes one cosine-weighted ray,
and samples one light at the ray's hit. Mesh emitters, analytic lights and the
environment share the existing light catalog. The ray queries use the scene's
geometry, including offscreen triangles. A continuation contributes only the
diffuse lobe at both vertices. Diffuse, metallic-roughness and diffuse-conductor
mix materials provide those lobes. Primary emission and directly visible sky
are included. The direct light sample handles paths to emitters and the
environment without a bounce.

The budget is one closest-hit query and two visibility queries per pixel per
frame. **Accumulate** reconstructs a scene-linear RGB mean of up to 4096 samples
before ToneMap. It uses two float4 words (32 bytes) per pixel for RGB sums,
compensation, count and bookkeeping, per active scene generation. Geometry,
instances, materials (including mesh emission), analytic lights, environment,
camera, extent and shader changes restart the mean. The new revision starts with
fresh shading, and any previously presented image remains available during GPU
preparation. Reconstruction uses a fixed-view running mean.

Automatic uses the authored raster fallback when the device cannot run native
rays. The default raster graph combines its direct lights, sky, and any authored
baked or probe lighting. This graph's live diffuse bounce comes from native
rays. Use **Force raster** to inspect the fallback on a ray-capable device.

See the [one-bounce fixture](../architecture/renderer-systems.md#bounded-one-bounce-indirect-diffuse)
for the paired RT1 and history checks.

## Select emissive triangles by power

For estimators that choose among emissive triangles themselves, such as
resampled importance sampling, the interface exposes the renderer's
power-weighted triangle distribution. It is the same packed CDF that the RT1
reference uses for its emitter ticket, so graph and reference estimators draw
from one distribution:

```slang
EmissiveTriangleSelection candidate = SelectEmissiveTriangle(scene, launch, dimension);
if (candidate.HasSample == true)
{
    // candidate.TriangleIndex ~ p_src, with p_src(t) = candidate.SelectionPmf.
    SurfaceHit point = GetSurfaceHit(scene, candidate.TriangleIndex, barycentric);
}
float pmf = EvaluateEmissiveTriangleSelectionPmf(scene, hit.TriangleIndex);
```

- A triangle's weight is the BT.709 luminance of its surface's constant emission
  factor, with negative channels clamped to zero, times its world area. The
  renderer quantizes the weights against 2²⁴ and keeps at least one unit for
  every positive weight, so every emitting triangle stays selectable.
- `SelectEmissiveTriangle` makes one bounded integer draw over the CDF total at
  the explicit `launch`/`dimension` address, in the same way as
  `SelectLight(scene, launch, dimension)`. It does not advance the automatic
  stream. `SelectionPmf` is the triangle's discrete probability among emissive
  triangles. It excludes any category choice such as `SelectLight`.
- `EvaluateEmissiveTriangleSelectionPmf` returns that probability for any
  triangle index, for example `SurfaceHit.TriangleIndex` from `TraceClosest`. It
  returns zero for triangles without emitted power and for out-of-range indices.
- A Scene connection without the lights group, a scene without emitted power
  and an invalid or exhausted random address return `HasSample == false` and a
  zero PMF. These are ordinary no-sample results; they do not latch `HasFailed`.
- Weights use the constant emission factor only. Emission maps, alpha cutoff,
  sidedness and visibility can only make the true contribution smaller, so
  evaluate them at the sampled point with `GetSurfaceHit`, `EvaluateEmission` and
  `TestVisibility`.

The C++ reference counterparts (`SelectReferenceEmissiveTriangle` and
`EvaluateReferenceEmissiveTriangleSelectionPmf`) are private to the renderer. The
`[power-cdf]` GPU test compares the two implementations: triangle selections must
match exactly, and PMFs must agree within float32 division error.

LightSample exposes SelectionPmf and ConditionalPdf separately. Continuous
sources use inverse-steradian density; delta sources set IsDiscrete and sampled
conditional mass one. IncidentCoefficient excludes receiver BRDF/cosine,
visibility, probability division and MIS. Point/spot coefficients already include
the Renderer range/cone and inverse-square falloff. Continuous mesh emission does
not include another inverse-square factor: its PDF includes the area-to-solid-angle
conversion. TestVisibility offsets both finite mesh endpoints and permits other
triangles of that emitter to occlude; it invokes no user shading callbacks.

Your shader decides how to combine light samples with BSDF samples. In particular,
the terminal surface's NEE contribution has weight one if you never sample a
competing BSDF continuation there. The engine does not apply that weight for you.

Scene callbacks return unclamped linear RGB. Without an **Accumulate** node, each
ray frame displays its individual sample. Exposure, Reinhard compression and sRGB
encoding require an explicit [ToneMap node](#tone-map-ray-output-explicitly). Without it,
the RGBA8 output clamps linear RGB to [0, 1]. Holding the camera still does not implicitly average
these colors. ReSTIR reservoir reuse remains an independent, shader-authored
operation that can also reduce noise.

## World features

A World can contain optional features, such as an **Atmosphere**, that a render
graph may draw. The builder records ray support from the engine-owned scene
functions called by the compiled kernel. The clustered deferred renderer also
draws native raster features. The **Cloud layer** is a raster-only World
feature with no ray scene function. An enabled cloud layer in an enabled
Atmosphere is reported when the drawing graph lacks clustered deferred support,
even when its ray kernels draw the Atmosphere sky and aerial perspective.

<!-- BEGIN GENERATED WORLD FEATURES -->

| Feature | Scene function | Where to call it | Without it | Ray approximation |
| --- | --- | --- | --- | --- |
| Atmosphere sky | `EvaluateEnvironment(scene, directionWorld)` | Return it where a ray leaves the scene: in the miss callback, or where ray generation finds no surface. EvaluateLightAlongRay, SampleLight and FollowSpecularChain call it for you. | The background is the World environment, and the Atmosphere's Sun is not dimmed by the air. | A distant sky resolved at the camera's altitude when the scene is prepared, without the night sky, replaces the World environment; the linked Sun keeps the illuminance that reaches the camera. |
| Aerial perspective | `ApplyAerialPerspective(scene, originWorld, hitWorld, radiance)` | Call it on the radiance a camera ray brings back from a surface, in the closest-hit callback or in ray generation after shading, with the ray origin and the hit position. | Distant surfaces are neither hazed nor dimmed by the air. | Every segment uses the haze seen from the camera's altitude, read from a table resolved when the scene is prepared, up to 32 km. |
| Northern lights | — | Use the native clustered deferred raster graph with a perspective camera inside the clear-air shell. | The sky has no auroral curtains. | — |
| Cloud layer | — | Use the native clustered deferred raster graph with a perspective camera inside the clear-air shell. | The cloud layer and its shadows are absent. | — |
| Analytic surfaces | `TraceClosestInteraction(scene, queries, ray, exclusions, outInteraction)` | Add "Analytic" to scene_interface.scene_query_providers in the shader manifest and trace with interface v2 in a ray graph. TestRayVisibility and TestInteractionVisibility see them too. | The World's analytic spheres, planes, half-planes and planar masks are not drawn. | Interface v2 queries intersect them exactly, with constant opaque materials. Raster passes of the same graph omit them. |
| Voxel grids | `TraceClosestInteraction(scene, queries, ray, exclusions, outInteraction)` | Add Voxel to scene_interface.scene_query_providers and use interface v2 closest and visibility queries. | The World's voxel assets are not drawn. | Cells are opaque. Emission is visible to continuation rays without a light proposal. Raster passes omit the grid. |
| Distance fields | `TraceClosestInteraction(scene, queries, ray, exclusions, outInteraction)` | Add "Field" to scene_interface.scene_query_providers in the shader manifest and trace with interface v2 in a ray graph. TestRayVisibility and TestInteractionVisibility see them too. | The World's distance fields are not drawn. | Interface v2 queries march them within each field's step budget, with constant opaque materials; a march that runs out is a failed query, not a miss. They supply no diffracting edges, and raster passes of the same graph omit them. |
| Foliage | — | Use the default raster graph with static species meshes and opaque or masked materials. | This graph cannot draw cooked foliage. Select the default raster graph to display the stand. | — |
| Rain, snow and surfaces | — | Use the clustered deferred raster graph and a World climate with precipitation. | Drops, flakes, wetness and snow cover are hidden. Gameplay still resolves precipitation and shelter. | — |
| Height and local fog | — | Use Engine Raster with a perspective camera and an Atmosphere that lights the scene. | Height fog, the local fog box and its light shaft are absent. | — |

<!-- END GENERATED WORLD FEATURES -->

The editor and this table take their text from
`graphics::renderer::DescribeWorldFeature`. After changing a description,
regenerate the table with `cmake --build <build> --target ludus_generate_world_feature_docs`
from a native build.

Each graph has one support level per feature:

| Support | Meaning |
| --- | --- |
| Supported | The graph has the clustered deferred programs, which compose the whole Atmosphere, as the engine's default raster graph does. |
| Approximated | A ray kernel calls the feature's scene function. The function evaluates the ray approximation in the table above. |
| Not rendered | The graph draws the World without the feature. |

Most templates already draw the Atmosphere sky without changes. Their miss
callbacks return `EvaluateEnvironment`, and `SampleLight` samples the same sky
as the environment light. When the World's Atmosphere lights the scene, the sky
replaces the World environment, and the linked Sun carries the transmitted
illuminance. This matches the raster graph and the
[RT1 reference capture](../architecture/renderer-systems.md#clear-sky-atmosphere-design).
No template applies aerial perspective yet. To add haze, apply it to the
radiance of the camera ray's first surface:

```slang
float3 ShadeCameraHit(SceneContext scene, inout RayQueryContext queries, Ray ray, SurfaceHit hit)
{
    float3 radiance = ShadeSurface(scene, queries, hit); // your shading
    return ApplyAerialPerspective(scene, ray.OriginWorld, hit.PositionWorld, radiance);
}
```

Apply haze only once per camera path, between the camera and the first surface
it sees. Its table holds the haze seen from the camera's altitude, so later
segments of a path would add the camera's haze again.

### How support is detected

A renderer-owned read-only table backs each function: the Atmosphere sky at
slot 15 and the aerial perspective table at slot 11. Slang drops a table from a
kernel's reflection when no code path reads it. The builder sets the version 38
scene resource bits `SCENE_RESOURCE_ATMOSPHERE_SKY` and
`SCENE_RESOURCE_AERIAL_PERSPECTIVE` from the reflected slots. The renderer then
binds only the tables a kernel reads, as it does for the
[LTC table](ltc-table.md). Every target of the kernel must agree. `RenderGraphPrograms::HasAtmosphereSky`,
`HasAerialPerspective` and `GetWorldFeatureSupport` expose the result to hosts.

Native ray stages (hardware ray pipelines) reserve slot 11 for their function
table, so they bind neither table. In those stages the functions keep their
plain behaviour: `EvaluateEnvironment` returns the World environment and
`ApplyAerialPerspective` returns its radiance unchanged. Such a graph reports
both features as Not rendered. Older packages carry no bits, so their features
are Not rendered until you rebuild them.

The renderer resolves both tables on the CPU, with the same Earth clear-sky
model as the raster tables. Resolution runs each time the ray scene is prepared:
when the World, its lights or its Atmosphere change. Camera motion alone keeps
the tables. A camera below the ground or outside the atmosphere shell keeps the
World environment and the undimmed Sun, as the raster does. An Atmosphere with
invalid fields rejects the extraction, again as the raster does. The tables
follow the camera of the graph's first ray pass.

### Find what a graph does not render

When the World uses a feature that the drawing graph does not render, the
Error List shows a **World features not rendered** warning with code
`RenderGraphFeatureNotRendered`. It names each missing feature, what you see
instead and the function to call for features with ray support. The World viewport shows one short line, such
as "Aerial perspective not rendered by this graph · Details"; click it to open
the Error List at that warning. The graph still draws the rest of the World.
Activate the warning row to open **Render Preview** at its **World features**
list. The list shows every feature with the drawing graph's support, marking
the features this World uses. Select a feature to read its scene function and
where to call it below the list. Hover over a support cell to see what the
graph shows instead, or the limits of its approximation. To see clouds, turn
on **Force raster** in the viewport toolbar to use the default clustered
deferred graph and use a perspective camera inside the clear-air shell. See
[the cloud layer limits](../architecture/world-environment.md#controlled-cloud-layer).

These render graph templates are not reference path tracers. The RT1 reference
capture consumes the same CPU sky in its CPU oracle and its GPU compute path
(see [the clear-sky design](../architecture/renderer-systems.md#clear-sky-atmosphere-design)).
A graph classed as a reference path tracer must add each feature to its CPU
oracle and its GPU kernel together, with parity evidence, under the
[CPU and GPU reference rule](../architecture/renderer-systems.md#cpu-and-gpu-reference-implementation-requirement).

## Declare scene domains per role

A Scene feeds several kinds of work. A **role** names what a pass uses an object
for:

| Role | Field | What the pass uses the object for |
| --- | --- | --- |
| Receiver | `receiver` | A surface the camera sees directly |
| Blocker | `blocker` | An occluder of shadow and visibility tests |
| Surface | `surface` | A surface that reflected and continued paths hit |
| Boundary | `boundary` | An edge that diffracts |

Each role takes objects of six classes: `Opaque`, `Masked`, `Transparent`,
`Analytic` (the World's spheres, planes and half-planes), `Voxel` (its voxel grids) and
`Field` (its distance fields). The Boundary role cannot take `Field`, because
[no edge model of a field exists](#keep-shadows-when-edges-are-missing). A Scene node can state which classes it supplies to each role:

```json
{"id": "scene", "kind": "Scene",
 "domains": {"receiver": ["Opaque", "Masked"], "blocker": ["Opaque"], "surface": []}}
```

- A role with classes is required: some pass must serve each of them.
- A role with an empty list is intentionally excluded.
- A role that is absent is undeclared. The build does not check it, and the
  Editor reports what it can establish.

The declaration belongs to the Scene node and follows its wire through Subgraph
inputs to every pass that reads it, so one Scene has one declaration however
many nested graphs use it. Classes are listed once each, in the order above.
A graph without `domains` builds the same package as before.

### Edit the domains

1. Right-click the Scene node on the canvas and choose **Scene Domains → Edit
   Scene Domains...**. The same check boxes are in Properties and in the node's
   modal Details.
2. Check a role to declare it, then check its classes. A checked role without
   classes is excluded.
3. Save and build. Undo and redo treat each change as one step.

After a build is drawing, **Declare Used Roles** fills in the roles
that its passes serve. **Clear Scene Domains** removes the declaration.

### What each pass serves

The build derives a pass's service from its technique. It then compares the
service with the declaration before it compiles shaders:

| Pass | Receiver | Blocker | Surface | Boundary |
| --- | --- | --- | --- | --- |
| Raster | The class of its Coverage | Opaque, approximated by shadow maps, in the ForwardLit and ClusteredDeferred profiles | — | — |
| Ray pass with a scene interface | Opaque when it traces camera rays | Opaque with visibility queries | Opaque with a surface query beyond the camera ray's | Not established |
| Ray pass with authored traversal, or without a scene interface | Not established for authored traversal; otherwise Opaque | Not established | Not established | Not established for authored traversal |

A ray technique with the `Analytic`, `Voxel` or `Field` scene query provider also serves
that class wherever the table says Opaque. A ray graph without the provider
accepts a World with such objects only when the Scene excludes the class from
every role the graph traces.

A build fails with code `SceneDomain` in two cases. Each message names the role,
the class, the pass when there is one, and both repairs:

- **Missing coverage.** The Scene includes a class that no pass serves.
- **Conflicting coverage.** The Scene excludes a class that a pass still draws or
  traces.

### See how one object takes part

1. Right-click an object in the World and choose **Show Render Participation**.
   Render Preview opens at **Scene participation**, with one row per role.
2. Select a row to read why the object is or is not used.
3. Choose **Open Pass** to see the node that serves the role, inside its nested
   graph. **Back** in the canvas returns to where you were.
4. Choose **Show in World** to return to the object.

To start from a camera decision, choose **Inspect camera culling** in
**Scene participation**. The panel switches to the drawing World. It picks
the first incorrect rejection if a selector failed, otherwise an off-camera
receiver, then a retained receiver. Read its source ID, World bounds in
metres and pass totals in the **Receiver** row. Choose **Show in World** to
locate it. The source number belongs to this extraction. Use the World
object identity across edits.

![Scene participation for a culled receiver with a separate shadow pass](images/camera-candidates.png)

In this panel fixture, source 17 lies outside the camera. Two of nine
receivers remain in the color pass. The house can still cast a shadow.
An overflow or unsafe rejection reports the full scan that replaced the
candidate list. See [camera preparation](../architecture/rendering-algorithms.md#raster-camera-preparation)
for the host interface and measurement limits.

| Status | Meaning |
| --- | --- |
| Covered | A pass serves the object. *Approximate* marks shadow maps. *Culled, off camera* means only the direct view skips it; blockers and reflected surfaces still take part |
| Intentionally excluded | The Scene leaves the class out of the role, or the World excludes the object |
| Unsupported | The role needs the object and no pass can serve it |
| Conflicting | The Scene excludes the class and a pass still includes it, or two objects have the same identity |
| Unknown | No declaration establishes whether a pass uses the object |
| Loading | The object's content has not arrived, which differs from an empty World |

**Include ...** changes the declaration as one undoable edit. **Exclude ...**
asks first, because it applies to every object of that class. **Edit Domains...**
opens the Scene's Details.

The first line names the graph, build and World revision that draw now. While a
new build or World prepares, or after it fails, a second line says so. The rows
keep describing the image on screen; **Latest World** shows the extraction that
is not drawing yet.

### Empty work

Direct, ordered and merged execution can omit an empty flat color-and-depth
raster pass. The renderer decides once per extraction, before camera culling.
It checks the cooked receiver service (or the legacy raster technique), the
members of that class and the draw list. A loaded attachment that the pass
would store unchanged keeps its previous contents. This is the empty result
for a compositing pass. A clear still runs, including when the last object
disappears. An off-camera member still participates.

Read `RenderGraph::GetSceneParticipationReport(SceneExtraction::Drawing)`.
`Passes[i].Decision` explains the latest activity. `SkippedPasses` counts
omitted logical operations. In merged execution this can save a logical
operation without saving a physical render pass. Use `GetExecutionReport()`
to check the physical count and planned traffic. A skipped operation has
no ordered or physical pass index. The first and last use of each backing
refer to the surviving cooked operations.

| Decision | What the renderer does |
| --- | --- |
| `Empty`, `Excluded` | Skip an identity pass with no members of its class or only explicitly excluded members. |
| `Loading`, `Missing`, `Unproved` | Keep the pass. Pending content, missing support and unknown effects cannot establish emptiness. A rejected update keeps the previous drawing extraction. |
| `Participating` | Keep members even when a camera cannot see them. |
| `ObservableEffect` | Keep clears, discards, storage and image work, history, visibility producers, lighting and transport. |
| `Disabled`, `NotEvaluated` | The host requested the control, or this extraction has no recorded decision. |

Call `RenderGraph::SetEmptyPassPruning(false)` between frames to run the
unpruned control and pass `true` to restore the default. The switch drops
a prepared, unsubmitted ordered graph. It leaves the generation, prepared
pipelines, export handles and retirement rules intact. An identity pass
preserves the same color for every later read, including preview and
readback. No extra attachment aliasing is enabled. Query work still uses
the existing empty results (miss for closest and clear for visibility)
and keeps off-camera blockers.

The installed `ludus_sdk_render_graph_runtime_consumer` runs nine World
edits for each of three camera traversals. Each edit runs with pruning off
and on in all three execution modes, for 162 captures in total.
It checks every exported byte against the direct control, the generation
and pipeline counts, and the last writer after pane removal and reinsertion.
Its timings include recording, submission, completion, export readback and
the checks, with one World update shared by the six captures per step.
The [final-reader control](https://github.com/The-Ludus-Project/Ludus/issues/3859)
also removes and restores a nested reader's export in the logical plan.

At `f44358b5c`, an Apple M5 ran nine repetitions of the seven edits.
All 378 frames matched the direct control byte for byte at 96 × 64.
Each pruned run omitted four pane operations. The separate merge checks
compared exports, a sampled read between writers, delayed consumers and
resized generations with outstanding frames. An incompatible replacement
left the active generation drawable in all three modes.

| Recording mode | Control, ms | Pruned, ms |
| --- | ---: | ---: |
| Direct | 34.326 | 61.334 |
| Ordered | 59.693 | 66.015 |
| Merged ordered | 35.078 | 16.711 |

These are median wall-clock totals for seven captures per mode. Each
control preceded its pruned capture, and the host was running other
builds. The measurements establish the work omitted and show substantial
timing variability. They do not establish a speedup.

### Limits

- A declaration covers a class in a role. One object cannot be excluded from one
  role only.
- Service comes from declared budgets and profiles. It does not prove that a
  shader calls a query.
- Boundary is Unknown for ray passes: no budget declares edge queries. Distance
  fields are the exception. They are Unsupported or Intentionally excluded there.
- Empty-pass pruning requires a flat receiver pass that loads and stores both
  attachments. All other operations stay in the plan.
- No World source streams content yet. Hosts report such objects through
  `SceneShaderInputs::PendingMembers`.
- Built-in templates declare no domains.

## Explain failed pixels

A pixel shows the failure colour (magenta) once one of its samples fails: a query
over its budget, an invalid ray, non-finite radiance, or a shader that set
`queries.HasFailed`. The World viewport names the check that failed, for example:

> 303,548 pixels of ray pass 0 failed (the failure colour). A shader traced more
> shadow rays than scene_interface.visibility_queries allows. …

Each graph ray kernel counts the pixels that latch each reason in a small
renderer-owned summary (binding 14), reset whenever the camera or scene changes.
The viewport reads it about twice a second; `RenderGraph::PollRayFailures` gives
the same counts to other hosts, and `DescribeRenderGraphFailureReason` the
sentence.

| Reason | Recorded when |
| --- | --- |
| Visibility budget | A shadow ray exceeds `visibility_queries`, including the polygonal-light template's reservation of two per emissive triangle and one per other light. |
| Surface or line budget | A ray or line query exceeds `surface_queries` or `line_queries`. |
| Invalid ray | A ray has a non-unit direction or an invalid distance range, or a visibility query at a mesh edge [grazes a face or starts where another surface touches](wave-optics-rendering.md#test-visibility-at-a-diffraction-point). |
| Traversal | The traversal could not finish, such as a full BVH stack or a [distance field](#trace-bounded-distance-fields) march that used up its steps. |
| Random stream exhausted, invalid argument, light sample | A scene function rejected its input or ran out of random dimensions. |
| Invalid radiance | A sample returned non-finite or negative radiance. |
| Interface version | The graph's ray shader package was compiled for another scene interface or scene kernel version than the renderer packs, so its copy of the material evaluator is stale. Rebuild the graph. |
| Storage capacity | A graph storage buffer, such as hit records or reservoirs, has fewer entries than the pixels that use it. |
| Stored record | A pass read a hit record, reservoir or visibility-buffer texel that an earlier pass did not write for this pixel, frame or scene. |
| Hit record | A scene query v2 record or an [`EdgeHit`](wave-optics-rendering.md#test-visibility-at-a-diffraction-point) is stale, edited or malformed. |
| Scene data | A scene lookup returned an invalid triangle, surface or material, or a [distance field](#trace-bounded-distance-fields) has no normal at the hit. |
| Invalid weight | A sampling weight, probability or PDF was non-finite or negative, or zero where it must be positive. |
| Unspecified | A shader set `queries.HasFailed` directly. |

Name your own checks with `FailSceneQuery(queries, reason)` instead of setting
`HasFailed`. Use a scene interface reason from `scene_shader_layout.h`
(`LUDUS_SCENE_FAILURE_*`), or your own from `LUDUS_SCENE_FAILURE_AUTHORED_FIRST`
(32) to 63. The first reason of an invocation is kept. The built-in templates
name every check this way.

A build warns at each authored `HasFailed = true` with a
`RenderGraphBuildReasonlessFailure` row in the Error List, located at its line,
and marks the line in Code. The build still succeeds. Replace each
one with `FailSceneQuery` so its pixels name their check. The check is lexical,
so a write hidden behind a macro or a differently named context is not found.

```slang
if (lightCount * 2 > queries.MaximumVisibilityQueries)
{
    FailSceneQuery(queries, LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET);
    return float3(0);
}
```

Packages cooked before failure reasons carry no summary and name nothing; rebuild
the graph to add it.

## Denoise ray output with OIDN

Add **Denoise** from the canvas's **Add Node** menu or Properties. Connect its
`color: ColorTexture` input to a Ray Tracing Pipeline output, or to an Accumulate
output. Connect its color output to ToneMap, Export or Present:

```text
RayTracingPipeline → Accumulate (optional) → Denoise → ToneMap → Export / Present
```

```json
{"id": "denoise", "kind": "Denoise", "quality": "Balanced"}
```

Denoise uses Intel Open Image Denoise (OIDN)'s `RT` filter with HDR enabled.
The graph retains linear float32 radiance until filtering finishes. A connected
ToneMap applies exposure, Reinhard compression and sRGB encoding after filtering,
followed by RGBA8 presentation. Without ToneMap, RGBA8 output clamps raw radiance.
The compensated accumulation buffer remains unfiltered. An unused draft has no
runtime effect; [disable the node](#disable-a-node) to turn filtering off
without rewiring, which also keeps the graph buildable without OIDN. A ray output admits one
Denoise operation. Raster RGBA8 inputs, filtering after ToneMap, repeated filtering
and accumulation after filtering are rejected during graph validation.

| Quality | Intended preference |
| --- | --- |
| **Fast** | Lower cost and memory use for previews; lower reconstruction quality. |
| **Balanced** (new-node default) | Quality/cost tradeoff for interactive rendering. |
| **High** | Favor final-image quality over filter cost. |

These are explicit processing-quality values, not shader permutations or promises
of a frame rate. OIDN can share model weights between quality modes depending on
the supplied features; distinct settings do not guarantee distinct cost or output.
The shared `ProcessingQuality` format enum and authoring quality vocabulary provide the same policy pattern for future image-processing nodes.
Changing quality changes the cooked graph generation. There is no automatic
hardware-dependent selection. Edit quality through Properties or the canvas's
**Edit Node** action; both use the same validation, undo, redo and Save path.

### Build and platform requirements

`./init.sh` includes the denoiser by default on macOS Apple silicon: the
**Include OIDN denoiser** setup checkbox, or `--with-denoiser` on the command
line. It downloads the official **OIDN 2.5.1** release from the
[RenderKit releases](https://github.com/RenderKit/oidn/releases/tag/v2.5.1),
verifies the SHA-256 pinned in `config/tool_versions.json`, unpacks it to
`out/denoiser/oidn` and saves the choice for the prepared presets. To build
without the denoiser, uncheck the box or run:

```bash
./init.sh --no-denoiser
```

Configuration and graph loading never download OIDN. A configure without a
saved init choice turns the denoiser on only when it finds the official 2.5.1
release layout (runtime libraries, device modules and notices) in
`out/denoiser/oidn` or on `CMAKE_PREFIX_PATH`; otherwise it builds without it.
Custom CMake builds may still set `LUDUS_ENABLE_OIDN` (`OFF`, or `ON`, which fails
with setup instructions when that release is missing or incomplete). On Linux, browser and
Windows setups the option is unavailable: init notes that the build goes
without it, and `--with-denoiser` there is rejected.

An installed SDK built with the denoiser carries OIDN's runtime libraries,
device modules and CMake package under `lib/`, and its license and third-party
notices under `share/Ludus/licenses/OpenImageDenoise/`. The SDK's
`find_package(Ludus)` resolves that bundled copy. Executables that link
`Ludus::GraphicsRenderer` load the runtime; a project's generated macOS
release component calls `ludus_install_denoiser_runtime`, which copies it into
the app's `Contents/Frameworks` only when the game links it. Projects created
before this helper existed should add the same call to `cmake/GameRelease.cmake`
before packaging a renderer-linked game:

```cmake
if(COMMAND ludus_install_denoiser_runtime)
    ludus_install_denoiser_runtime(TARGET MyGame DESTINATION MyGame.app/Contents/Frameworks COMPONENT GameRelease)
endif()
```

The standard release helper already copies the SDK's license directory. The
engine's static library does not embed the neural models or device modules.
OIDN headers stay private to Renderer.
The integration uses OIDN's C API and explicit status results; it does not enable
C++ exceptions in engine translation units.

This initial execution profile requires an OIDN-supported **Apple silicon Metal
GPU**. It shares the renderer's native buffers on the same Metal device, caches one
filter per immutable ray job, and submits filtering on a dedicated queue. Native
events order the ray producer, filtering and presentation without CPU waits.
This keeps model initialization off the renderer/framework queue. Filtering runs
between ray transport and presentation. There is no CPU pixel readback, CPU filter fallback,
or alternate-device selection. Builds without OIDN reject a graph with an enabled
Denoise node with `Unsupported` when the graph is set up, before any World is
supplied. A host may call `RenderGraphPackage::BypassDenoising` first to run it as
if its Denoise nodes were disabled; the editor does this, so its preview shows
unfiltered color and says the denoiser was skipped. Vulkan and
browser execution are not yet supported; explicitly enabling the build option on
those platforms is a configuration error. Libraries advertise
broader hardware support, but that does not establish engine interoperability.

The initial filter uses **color only**. Albedo/normal guide ports and temporal
reprojection are not implemented. Measure moving-image stability and fine-detail
preservation on the intended content; a clean still image does not establish
stable motion. OIDN's internal model/scratch allocations are outside Renderer/RHI
resource byte accounting. The adapter requests a 256 MiB scratch target through
`maxMemoryMB`; upstream treats this as a target, not a hard memory ceiling.
Filter allocation, model uploads and initialization run on a dedicated worker;
preparation remains Pending until that task completes. Shutdown drains outstanding
initialization before releasing native resources. Frame GPU wall timing is reported as disjoint when the native queue is split; ordinary
measured RHI passes retain their own timings, which exclude OIDN's internal work.

Thanks to Intel and the RenderKit contributors for the
[*Open Image Denoise API*](https://www.openimagedenoise.org/documentation.html),
particularly the RT filter's quality modes, Metal buffer sharing and asynchronous
execution contracts. OIDN filters each image; this integration adds no temporal
history reconstruction.

## Tone map ray output explicitly

Add **ToneMap** from the canvas's **Add Node** menu or Properties. Connect its
required `color: ColorTexture` input to a ray pipeline's color output, to an
Accumulate output, or to the color output of a clustered deferred raster pass
(the [engine default](render-graph-authoring.md#default-clustered-deferred-lighting) does this), then
connect its `color: ColorTexture` output to Export, Present or the containing
subgraph's output:

```text
RayTracingPipeline → Accumulate → ToneMap → Export / Present
RasterizeGraph (ClusteredDeferred) → ToneMap → Export / Present
```

```json
{"id": "tonemap", "kind": "ToneMap", "exposure": 1, "curve": "PbrNeutral"}
```

**Curve** selects the display curve in Properties or the canvas's **Edit Node**
action. Nodes that omit `curve` display **Reinhard** in both controls. `Reinhard`
applies `x / (1 + x)` to each channel independently, which can shift hue as bright
channels compress by different amounts. `PbrNeutral` subtracts a common
offset from the channels, then compresses bright peaks and blends them toward
white. The engine's default clustered deferred graph selects `PbrNeutral`
explicitly.
Both curves apply to ray and raster output, including after OIDN denoising.
[Khronos PBR Neutral](https://github.com/KhronosGroup/ToneMapping/tree/main/PBR_Neutral)

**Exposure multiplier** is a finite linear multiplier from 0.01 to 64; one leaves
exposure unchanged, two doubles it, and 0.5 halves it. Edit it in Properties or
through the canvas's **Edit Node** action. Both use the same validation, undo,
redo and Save operations. The canvas displays the exposure and curve.
The conversion applies exposure to linear RGB, then the curve, then encodes sRGB. Connect Accumulate before ToneMap so averaging
uses linear radiance. Accumulating already mapped colors is rejected.

Choose the curve early using a representative view of the saved World. Make
two saved graph configurations that differ only in the curve. Give both the
same authored exposure, output and extent. In
[Compare with…](editor-workspace.md#compare-several-render-graphs), add both
saved configurations and choose **Display frame** for raster output. The run
freezes the World and camera. Inspect both PNGs for shadow detail, midtone
contrast and the colour and detail of bright surfaces. If brightness dominates
the comparison, match a neutral mid-grey patch with the exposure multipliers
and repeat. Save the chosen curve and exposure in the graph so consumers of
its cooked package can reproduce those settings. Check the app's presented
image separately when it uses a different rendering path or exposure override.
[Promit, *Games Look Bad, Part 1: HDR and Tone Mapping*](https://ventspace.wordpress.com/2017/10/20/games-look-bad-part-1-hdr-and-tone-mapping/)

Bypass ToneMap without rewiring by [disabling it](#disable-a-node), or by
connecting its input's source directly to its consumer. An unused draft does not
enable conversion. With no connected ToneMap, the graph
writes clamped linear RGB to RGBA8; this is useful for inspecting raw samples,
but does not preserve HDR values in the exported texture. The ReSTIR DI and
Visibility + Secondary Rays templates include explicit ToneMap nodes at unit
exposure. Existing source graphs need this node added when recooked to retain
historical scene-ray display conversion. Cooked packages before version 14 keep
their historical display behavior until recooked.

The operation accepts ray output (including subgraphs and persistent
sequences), optionally through one Accumulate, or the color output of a
ColorAndDepth raster pass. Already tone-mapped inputs are rejected. A raster
producer must use the `ClusteredDeferred` scene profile; the package build reports
a Capability error otherwise. Its conversion runs inside the deferred lighting
resolve, before the RGBA8 write, so it also adds no pass or texture. Overlays that
the renderer draws after the resolve (the World grid and diagnostic markers) keep
their colours and blend onto the display-encoded image. The offline plan retains the node, exposure, ordering and
resource version; the GPU backend fuses conversion into the producing ray
dispatch, after optional accumulation and before quantizing RGBA8. It does not
allocate another texture or GPU pass. Route other consumers through its output;
simultaneous raw and mapped images require separate ray targets. Editing exposure
recooks the graph and restarts its sample history through normal graph activation.

## Antialias raster output

Add **Antialias** from the canvas's **Add Node** menu or Properties, after the
ToneMap of a clustered deferred raster pass. It smooths the visible edges of the
finished display image with FXAA 3.11. The
[engine default](render-graph-authoring.md#default-clustered-deferred-lighting) includes the node in
**Fast**, so the Editor's **Final output**, **Play This World** and a packaged
game that cooks the default graph show the same filtered image:

```text
RasterizeGraph (ClusteredDeferred) → ToneMap → Antialias → Export / Present
```

```json
{"id": "antialias", "kind": "Antialias", "mode": "Fast"}
```

| Mode | Effect |
| --- | --- |
| `Off` | Shows the raster image unfiltered. Adds no pass and no image. |
| `Fast` | Searches up to 4 pixels along each visible edge. The default. |
| `Balanced` | Searches up to 16 pixels, accepts weaker edges and blends more. Nearly horizontal and vertical edges look smoother; fine detail and acute corners soften more. |

Change **Mode** in Properties or through the canvas's **Edit Node** action. Both
use the same validation, undo, redo and Save. The edit rebuilds the graph, and the
viewport keeps its last image until the new one is ready. To compare modes, switch
between them, or [disable the node](#disable-a-node), which has the same result as
`Off`.

The filter works on the display-encoded image, so connect it after ToneMap. With
ToneMap disabled it filters the clamped linear image instead. It includes what the
renderer draws after the lighting resolve: transparent and glass surfaces, the
World grid and diagnostic markers. The Editor's selection outline is drawn later
and stays sharp. A feature thinner than a pixel can still vanish between samples
as the camera moves; the filter only sees edges that the raster image contains.
See the [measured coverage](../architecture/renderer-systems.md#measured-coverage-of-spatial-antialiasing).

The input must be the color output of a `ClusteredDeferred` ColorAndDepth raster
pass, optionally through one ToneMap. Images from ray pipelines and scene compute
passes go through unchanged, and the node adds no pass for them, so you can replace
the raster node with a ray subgraph without editing Antialias. Accumulate jittered
samples to antialias those images. Other raster profiles, a second Antialias and a
ToneMap after Antialias are rejected. Like ToneMap, the node is fused into its producing raster pass: the
pass draws into a private RGBA8 image with depth, then one fullscreen draw writes
the graph's output and copies the depth. The private image costs 8 bytes per pixel,
16.6 MB at 1920 × 1080, reported as
`RenderGraphAllocationReport::AntialiasingAttachmentBytes`.

These views stay unfiltered whatever the node selects:

- the World viewport's lighting views and built-in debug views;
- the raster image of a [reference comparison](editor-workspace.md#compare-several-render-graphs),
  which measures shading against converged samples;
- any view whose `ViewDescription::ShouldSkipAntialiasing` is set. SDK code that
  exports or compares raw output uses this flag.

A package whose graph filters its image uses runtime package version 55. Update
the SDK and recook such a graph together.

Thanks to Timothy Lottes, NVIDIA, for FXAA 3.11, and to Johan Andersson,
[*DirectX 11 Rendering in Battlefield 3*](https://www.ea.com/frostbite/news/directx-11-rendering-in-battlefield-3),
GDC 2011, slides 39–49, for presenting post-process antialiasing as a selectable
stage of a deferred frame.

## Accumulate ray samples explicitly

Add **Accumulate** from the canvas's Add Node menu or Properties. Connect the ray
pipeline's color output to `accumulate.color`, then connect `accumulate.color` to
ToneMap, Export or the containing configuration's color output. The node has one required
ColorTexture input and one ColorTexture output, both named `color`:

```json
{"id": "accumulate", "kind": "Accumulate", "samples": 4096}
```

**Sample limit** is a positive integer from 1 to 4096, editable through either
Properties or the canvas's **Edit Node** action, with shared undo and Save. The
canvas displays the limit and explains reset behavior on hover. [Disable the
node](#disable-a-node) to display individual samples. An unused Accumulate draft does not enable averaging.
The Visibility + Secondary Rays template includes this node explicitly; ReSTIR DI
keeps its reservoir reuse without color averaging unless you add it.

The operation computes a compensated running mean of linear radiance before
exposure and display conversion. The offline plan retains the Accumulate operation
and its resource version; the GPU backend fuses it into its producing ray dispatch.
It does not average quantized RGBA8 pixels or allocate an extra display pass.
It accepts ray output, including the final ray output of a subgraph or a persistent
sequence. Raster inputs and already accumulated images are rejected; a second
running mean would overweight early frames. When a subgraph output already passes
through its own Accumulate, the diagnostic names that node: clear **Enabled** on
the outer Accumulate, or remove the inner one so its ray output reaches the outer
node. The input
version belongs to this operation: route its other consumers through its output.
For simultaneous raw and averaged images, author separate ray targets.

Accepted camera, scene, extent or shader replacement starts a new mean and sample
budget. Pending or failed replacements preserve the drawable history. Camera and
scene revisions also reseed sampling; replaying identical revisions and inputs
remains deterministic. `RenderGraph::HasPendingSamples()` schedules another frame
when a final ray writer has unfinished averaging or outputs individual samples.
An averaged final output stops at its limit, even when earlier reservoir passes
share its target. Finish the previous producer and export consumers before
rendering again. Raster-only graphs remain on demand. History and presentation
stay on the GPU; an optional ToneMap node owns exposure and display conversion.

Recook source graphs to use this explicit policy. Runtime packages before version
13 retain their historical implicit averaging or persistent-sequence behavior.
Selective history preservation when changing only the stop limit remains unsupported.

See the [installed-consumer scene ray fixture](../../tests/sdk_consumer/rg2/scene_ray/main.lushader.json.in)
and its [raygen source](../../tests/sdk_consumer/rg2/scene_ray/main_shaders/generate.slang).
That acceptance shader exercises scene data and queries without implementing NEE
or bounce transport, so it is also a minimal place to start authoring.

## Switch between color inputs

Use **Switch** to compare two or more renderers with the same downstream
processing. Wire the branches once, then change the selection on the canvas.

1. Add **Switch** from Quick Add. Leave both transport Subgraphs enabled.
2. Connect the first transport's `color` output to `switch.input1` and the
   second to `switch.input2`. Connect `switch.color` to `accumulate.color`,
   replacing the previous wire once.
3. Right-click **Switch** and choose **Select Input**. The menu shows the
   source of each input. **Selected input** in Properties and node Details
   makes the same undoable edit. Save to keep the choice when reopening.
4. For more branches, increase **Input count** in Properties or Details.
   A Switch accepts two to eight inputs. To remove a trailing port, disconnect
   it and select a different port first.

```json
{"id": "switch", "kind": "Switch", "input_count": 3, "selected": 2}
```

This selects `input2`. Each input and the `color` output carry a ColorTexture.
The graph compiler follows the selection when it rebuilds the plan. It adds
no shader pass or copy. A branch used only by another choice contributes no
passes. Independent exports, presentation and active camera requirements
still apply, so check for other consumers if both branches remain active.
All wires must be well typed and acyclic. Unselected inputs may be empty.
If the selected input is disconnected or uninitialized, choose another input
or connect a rendered color. Switch never falls back to a different branch.

## Disable a node

Right-click any node, including a **Subgraph**, and choose **Disable Node**.
Choose it again to re-enable the node. You can also change **Enabled** in
Properties or **Show Details / Edit Node...**. Each toggle is one undoable edit.
Save and reopen the graph to keep the choice, settings, overrides and wires.
The canvas dims disabled nodes. The optional Boolean `enabled` defaults to
`true` and the editor removes the field when you re-enable the node.

```json
{"id": "tonemap", "kind": "ToneMap", "exposure": 1, "enabled": false}
```

To compare two transports sharing an empty color target, use a
[Switch](#switch-between-color-inputs). Disabling one keeps its original
wire and cannot turn empty storage into rendered color. For independent
outputs, you can also [switch between exported routes](#switch-between-exported-routes).

**What runs.** Disabled nodes contribute no passes. Disabling a Subgraph
skips that instance's entire contents, including nested exports, presentation
and camera obligations. Other instances of the same library keep their own
settings. Imports, declarations, settings and wire types still undergo validation.
Unused outputs need no bypass. For each output the active route needs, the
compiler follows the connected input according to these rules.

| Disabled node | Source used by its consumers |
| --- | --- |
| Switch | No automatic bypass. Keep Switch enabled and use **Select Input** to change branches. |
| Subgraph | An input with the same ID and type as the output, otherwise the only declared input of that type. Multiple candidates without an exact match are ambiguous even if only one is connected. |
| GraphicsPipeline, ComputePipeline, RayTracingPipeline | The input paired by the output's `target` field. |
| Raster | The corresponding `color` or `depth` input. |
| Accumulate, Denoise, ToneMap, Antialias, Upscale | The original `color` input. Upscale keeps the input size and ignores the destination. Disabled Denoise needs no OIDN support. |
| RenderSize derived from OutputSize | The unscaled `output` input. |
| Scene, Camera, Target, Buffer, StructuredBuffer, OutputSize, other RenderSize modes | No replacement value. Reconnect any active consumers or re-enable the node. |
| Export, Present | No root. A disabled Camera also loses its active route requirement. |

Chains follow the first enabled producer. For example, disabling both filters
in `RayTracingPipeline → Accumulate → ToneMap → Export` exports individual
samples clamped to RGBA8. The compiler checks the forwarded resource version.
If validation reports `RenderGraphUnboundInput`, connect the paired input.
For `RenderGraphUnboundOutput` or `RenderGraphInitialization`, re-enable the
producer or connect the named consumer to a compatible output with initialized
data. The original graph remains editable while you repair the route.

### Switch between exported routes

A disabled Export is not a pass-through: it has no output, so the compiler
builds no root for it. Its input may stay unconnected, and nodes that only it
used become inactive and are skipped. A connected wire is kept and still
type-checked. The canvas labels the node **Disabled · not exported**.

Use this to keep several finished routes in one configuration and choose
between them without rewiring. Exports that write the same target conflict;
for example, one Export reading a ray pipeline's raw `color` and another
reading a ToneMap of that output fail with `RenderGraphStaleVersion` while both
are enabled. Disable one of them to build the other route:

```json
{"id": "raw", "kind": "Export", "type": "ColorTexture", "enabled": false},
{"id": "mapped", "kind": "Export", "type": "ColorTexture"}
```

Likewise, disable an unconnected depth Export instead of deleting it when the
selected route produces no depth. The editor preview shows an exported color
texture, so leaving one color Export enabled selects the route it displays.
An enabled active camera needs a rendered route to its target
(`RenderGraphCameraRouteMissing`). A graph without an enabled Export, Present
or exported configuration output fails with `RenderGraphUnboundOutput`.

## Create structured reservoir buffers

Native triangle-ray pipelines can bind up to two graph-owned structured buffers.
Add **StructuredBuffer** nodes from the canvas Add Node menu (or Properties).
Each node exposes `buffer: Buffer`. Edit **stride** in bytes and **count** through
**Edit Node** on the canvas; the same fields appear in Properties. `ColorTarget`
allocates one element per resolved output pixel, including view-relative resize;
a positive integer allocates a fixed element count. A new node starts with a
16-byte stride and `ColorTarget` count.

For each buffer, add a `Buffer` input to the RayTracingPipeline and connect the
node's `buffer` output. The input ID is the shader binding name, for example
`ReservoirA` or `ReservoirB`. A read-only input uses `StructuredBuffer<T>`.
To write, add a paired writable `Buffer` output with format `Bytes`, **Load** and
**Store**; it uses `RWStructuredBuffer<T>`. These outputs name updated versions of
the same allocation. Subgraph interfaces can forward them. One allocation cannot
occupy two input ports of the same invocation.

Declare the element schema and matching bindings in the package's build manifest
(`main.lushader.json`, editable in the graph's source editor). For example:

```json
{
  "id": "Reservoir",
  "role": "Storage",
  "fields": [
    {"id": "Sample", "type": "Float4"},
    {"id": "Weights", "type": "Float4"}
  ]
}
```

Add bindings to the ray program(s) that use them:

```json
"bindings": [
  {"id": "ReservoirA", "schema": "Reservoir", "slot": 6, "access": "ReadWrite"},
  {"id": "ReservoirB", "schema": "Reservoir", "slot": 7, "access": "ReadWrite"}
]
```

Slots 6 and 7 are the user storage slots; slots 0–5 belong to the renderer. The
builder merges identical declarations shared by ray callbacks and rejects
conflicting names, slots, schemas or access. Storage fields support `Float32`, `UInt32`, `Int32` and their two-, three-
and four-component vector forms (`Float2`…`Float4`, `UInt2`…`UInt4`, `Int2`…`Int4`).
Nested structs, arrays, matrices and resource-valued fields are rejected. Generated declarations are visible to all linked callbacks. Set both
nodes' stride to **32** for this example. Reflection on every carried native
target must agree with each node's stride, binding name and access. Prefer
`Float4` fields for layouts shared across targets. Every declared buffer must be
connected and used; missing or additional reflected bindings fail the build.

Your scene ray-generation callback can now read and write typed records:

```slang
uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
Reservoir previous = ReservoirA[pixel];
Reservoir current = previous;
current.Weights.x += 1;
ReservoirB[pixel] = current;
```

Both buffers start completely zeroed. Contents persist across progressive
samples of the same accepted extraction. Alternate A/B in the shader using
`launch.SampleIndex` when implementing temporal ping-pong; the graph does not
swap bindings. A scene, camera, extent or shader-generation replacement allocates
fresh storage with new history. Pending or failed replacements retain the old
job's buffers and drawable output. Buffers retire through the RHI with their
last GPU uses. Their total allocation and zero-upload scratch count against the
existing preparation/GPU budgets, and each range must fit the device storage limit.

The shader owns index bounds and race freedom. Keep writes to disjoint elements;
reading another pixel's current-dispatch writes has no global synchronization.
The first dispatch must handle zero history. Fixed counts are not automatically
large enough for pixel indexing. Strides are multiples of four up to 4096 bytes;
counts are at most 16,777,216 elements. This profile binds storage only to native
triangle-ray compute, with one ray invocation per configuration. Arbitrary
compute/raster storage, host uploads, buffer exports and history across extraction
replacement remain unsupported. The [two-reservoir GPU fixture](../../tests/sdk_consumer/rg2/storage_ray/reservoir.slang)
checks alternating writes, persistence and replacement reset.

## Capture ray paths for inspection

Ray path capture records the rays that `RayTracingPipeline` nodes (triangle and
scene callback profiles, with or without a visibility buffer) and scene
`ComputePipeline` nodes trace for one pixel. It works with every traversal
strategy: `NativeQuery`, `TriangleLoop`, `ComputeBvh` and `Custom`. The
[design](../architecture/render-graph-authoring.md#ray-path-inspection-proposed)
explains what the kernel can observe. The editor freezes the World viewport's
graph, traces the pixel and draws the frozen paths over the scene, which you then
explore with the free camera. It is not a GPU frame debugger.

**Inspect a pixel in the editor.**

1. Show the World with the project's ray graph in the World viewport. Capture needs
   a ray renderer, either hardware raytracing or software (compute) traversal. A
   software-traversal graph captures on any GPU, including one without native ray
   queries. **Force raster**, or a native-query graph falling back to raster on a GPU
   or API without native ray queries, reports capture as unavailable in the **Ray
   Paths** panel. The viewport keeps rendering and navigating normally.
2. On the Renderer canvas, right-click a `RayTracingPipeline` or scene
   `ComputePipeline` node and choose **Capture Ray Paths**. To capture every ray
   pass of the configuration, right-click the canvas background and choose
   **Capture Ray Paths (All Ray Passes)** instead. The **Ray Paths** panel opens.
   You can also start an all-pass capture with **Capture ray paths** in that
   panel when the viewport is ready.
3. Click a pixel of the graph output in the World viewport. Esc cancels. The
   editor then freezes the graph camera, the World revision (which also seeds
   sampling), the drawing generation and the viewport size.
4. The editor compiles the capture variant from the drawing generation's saved
   source snapshot (see below), then traces 16 samples of that pixel from the
   frozen camera in a separate diagnostic graph. The panel shows each step. The
   first capture waits for the variant's shaders and pipelines.
5. The viewport now shows the built-in raster preview of the same World, so you
   can fly freely: hold the right mouse button and use WASD, Alt to orbit, F to
   frame. The frozen camera's frustum and the pixel's footprint are drawn in gray
   and yellow. Each traced ray is a segment, colored by kind or by bounce depth:
   orange for hits, blue for misses (drawn to the scene bounds with a faded tail),
   green and red for unoccluded and occluded visibility rays, yellow for raster
   first hits, and magenta for failures. Hits get small markers. Segments are
   depth-tested against the scene. Enable **X-ray** to see them
   through geometry. Enable **Prefilter strokes** to smooth ray edges during
   camera movement. The overlay passes through the viewport's display
   conversion, so its colors look slightly muted.
6. The panel groups events by sample, then invocation (pass), then sequence.
   The first sample starts expanded, as do failed or truncated samples so their
   warnings remain visible. Use **Expand all** or **Collapse all** to explore
   larger captures. Event names and hit distances share a full-width list, with
   complete labels available on hover. Select an invocation to see its event
   count, linear RGB radiance and truncation/failure status. Select an event to
   highlight its segment and read its world-space origin, direction, interval,
   hit distance and full object ID in the selectable **Details** area. Drag the
   divider to resize the list and details; long details scroll independently.
   Selecting a hit also selects its World entity. **Sample** filters both the
   list and viewport, clearing a selection hidden by the filter. **Color by**
   and **X-ray** control the viewport overlay. These are event counts and ray
   distances; capture does not report GPU invocation timings.
7. Choose **Sample**, then **Bounce** to jump to a recorded estimator decision.
   Use Tab and the arrow keys to move between the controls. Each choice includes
   its pass and sequence number. The selected term appears first in **Selection
   details**, followed by the other terms for that sample, pass and vertex.
   Copy the expanded pass, manifest program ID, generation hash and World revision
   with the values. A decision has no segment of its own. Select a ray row to
   highlight the corresponding query.
8. Choose **Leave Inspection** to return to the live graph from the current editor
   camera. **Capture Again** picks another pixel for the same target.

While frozen, navigation never moves the graph camera, and the live graph renders
no frames. A World edit, a viewport resize or a newly built generation marks the
capture **Stale**. The paths stay visible but are never mixed with the newer
inputs, and the edit reaches the live graph when you leave. A path whose records
ran out of capacity is labeled truncated and drawn thin and faded, never as a
complete path. One overlay draws at most 512 segments; the frustum always fits,
and later segments are dropped. A capture of the engine's prebuilt default
renderer is unavailable because it has no build package in the project: Build &
Preview the project's graph first.

**Inspect a contribution.** Create a [Veach & Guibas MIS graph](render-graph-templates.md#compare-light-and-bsdf-sampling-with-mis)
in a fresh project, assign it to a World with a lit mesh and an emissive mesh,
and choose **Build & Preview**. Capture all ray passes over a receiver pixel.
In the same sample compare `shade`, `shadeLight` and `shadeBsdf`.
The first surface after any glass chain reports its incoming throughput and
weighted emission. The combined pass adds one weighted light connection and
one weighted continuation result. A continuation draw alone adds no radiance.
The emitter hit or environment entry reports its contribution. Do not add
the two single-strategy comparison images to that estimate.

Check the proposal probability, competing probability and MIS multiplier for
each sampled direction. A discrete light has no continuous competitor. Its
mass cannot be compared with a density per steradian. An occluded connection
contributes zero. **Unavailable** means the graph supplied no value, including
when a continuation provider returns only a direction and exposes no lobe.
After changing a proposal, build and capture again. Compare the same pixel,
sample, bounce and random dimension with the same World revision. A new build
leaves the previous inspection marked stale until you leave it. **Leave
Inspection** also discards a pending capture.

**Record a choice in a scene shader.** In LUSL include `scene_shader.luslh`.
Call `RecordPathDecision` where the graph has already computed the values.
For example, after evaluating a visible connection, pass its existing draw
and weighted linear RGB estimate.

```cpp
RecordPathDecision(bounce, RayPathTerm::NextEvent, RayPathDecision::Accepted,
                   throughput, estimate, RayPathLobe::Diffuse, RayPathMeasure::SolidAngle,
                   lightDensity, continuationDensity, weight, dimension, draw);
```

Use a zero-based vertex depth. Pass `-1` for an absent scalar, a vector of
`-1` for an absent RGB value, `SCENE_INVALID_INDEX` for an absent dimension
and `Unavailable` for an unknown measure, lobe or disposition. Preserve actual
zeros. Record termination explicitly. Do not take another sample or issue a
query to fill a field. The ordinary variant has an empty recording function.
The diagnostic variant shares the bounded event stream with ray queries.
A graph without decision calls still shows its rays and sample radiance.

**How the editor gets the capture variant.** Runtime packages never carry the
variant. The editor runs

```bash
python -m ludus_tools --json render-graph ray-path-capture <build>/generations/<generation> <capture-build> <graph>.lurgrd --configuration <name> --project <project>
```

It compiles the variant from the generation's own `sources/` snapshot, never from
newer edits, so it traces exactly what the drawing runtime package was cooked from.
The output is a diagnostic package with the runtime package layout and its own
magic (`RAY_PATH_CAPTURE_PACKAGE_MAGIC`, "LURP"). `RenderGraphPackage::Decode`, and
therefore every runtime host and `RenderGraphActivation`, refuses it. Only
`RenderGraphPackage::DecodeRayPathCapture` admits it, and its programs set
`HasRayPathCapture`. The same tool options as `build` select the shader tools,
including `--worker-socket`. In CMake, `RAY_PATH_CAPTURE_PACKAGE` (with
`RAY_PATH_CAPTURE`) also cooks `<NAME>.lurgrd`.

**Build the capture variant.** Capture uses a separate diagnostic kernel, compiled
from the same source snapshot with `LUDUS_RAY_PATH_CAPTURE` defined. It adds one
read-write `uint` buffer at slot 10. Ordinary kernels, numeric plans and runtime
packages are unchanged and pay nothing. In CMake, compile a second header from the
same manifest:

```cmake
ludus_compile_render_graph(TARGET my_tool NAME my_graph_capture
    MANIFEST "${staged}/main.lushader.json" RAY_PATH_CAPTURE)
```

`RAY_PATH_CAPTURE` cannot be combined with `RUNTIME_PACKAGE`. Python callers pass
`ray_path_capture=True` to `render_graph_build.build_package`. The flag is part of
the ray kernel's stage cache identity, including for native shader worker builds,
so the plain kernel stays cached. `emit_runtime` writes a header whose
`MakePrograms()` sets `RenderGraphPrograms::HasRayPathCapture`. `cook_runtime`
refuses capture builds, so a shipping package never contains the variant.

**Run a capture.** Use a second `RenderGraph` for the capture, not the live graph.
Its output is diagnostic, and the live graph's drawable scene and image never
change:

```cpp
renderer::RenderGraph capture;
// Initialize with the plan and the capture header's programs, then Poll until Ready.
renderer::RayPathCaptureDescription selection;
selection.PixelX = pixelX; // A launch pixel of the ray passes' color extent.
selection.PixelY = pixelY;
selection.SampleCount = renderer::DEFAULT_RAY_PATH_SAMPLES; // 16
status = capture.RequestRayPathCapture(selection);          // Before the first Update.
// Update with the frozen camera and the current extraction, then Render until
// SampleCount samples have completed.
renderer::RayPathCaptureReport report;
status = capture.PollRayPathCapture(report); // Pending: readback started.
// ... next frame or event-loop turn ...
status = capture.PollRayPathCapture(report); // Ready: decoded.
const foundation::BorrowedView<const renderer::RayPathEvent> events = capture.GetRayPathEvents();
for (foundation::usize index = 0; index < events.GetSize(); ++index) { /* events[index] */ }
```

`RequestRayPathCapture` must come after `Initialize` reaches Ready and before the
first `Update`. `Update` returns `InvalidState` until a capture is requested, and
again after the graph has accepted its one extraction: a replacement would record
the same samples twice. Start another capture with a new graph. A
graph whose `RayCompute` is not the capture variant returns `Unsupported`.
`PollRayPathCapture` never waits. It returns Pending until the last producer
completes and the bounded readback arrives. Calling it again starts a new
readback, so you can poll while more samples render.

Check `RayPathEvent::Kind` before reading the payload. An `Estimator` event
carries `RayPathEstimator` fields instead of ray geometry. A query records one
`Trace()` call, a camera ray, bounce, `TraceClosest`,
or `TestVisibility` shadow ray. A visibility-buffer launch also records one
`RasterFirstHit` event, which has no traversal. Events contain the submitted
origin, direction and interval, the outcome (`Miss`, `Hit` or `Failure`), the
hit distance and identity (triangle, instance, primitive and
`RenderGraphItem::SourceId`), and the number of candidates the alpha test
rejected. Events are sorted by pixel, sample, plan pass and sequence. `Pass`
indexes the plan's `Passes`, so it maps to node names through the runtime
package's pass names. Each `RayPathSummary` reports one invocation's event count,
failure state and the sample radiance passed to accumulation.

Capture records progressive samples `[0, SampleCount)` of the capture graph's
history. A pass with a lower authored **Accumulate** limit traces only that many
samples. When `RecordCapacity` (default 1,024, at most 2,048) runs out, earlier
records are kept and `DroppedRecords` counts the rest. Summaries have their own
region, so they are never dropped. A summary whose recorded sequences are not
exactly `0..EventCount-1` has `IsTruncated` set; never present a truncated path as
complete. The whole buffer must fit the device's transfer budget
(`rhi::LifetimeCapabilities::TransferBytes`), otherwise the request returns
`CapacityExceeded`.

Current limits:

- One pixel per capture. The buffer layout already stores a rectangle.
- Two ray passes that share one cooked callback set cannot be told apart, so the
  request returns `Unsupported`.
- Box tests, node visits and traversal order are not recorded for any strategy;
  each traversal event is one submitted ray and its committed result. With native queries
  the driver owns that traversal. The built-in GPU preview integrator is not
  instrumented.
- Rejected-candidate counts come from the engine's alpha test. `TriangleLoop`
  counts only rejected candidates that were nearer than the hit so far, and
  `ComputeBvh` counts those in the leaves it visits. A `Custom` traversal reports
  zero, because its authored code owns candidate acceptance.
- RenderGraph scene inputs have no masked materials yet, so no graph produces
  alpha-rejected candidates today. The counter is decoded and tested, but no
  scene can exercise it end to end yet.
- A `NativeQuery` graph needs native ray queries. Without them, `Initialize` of
  the capture variant fails like any native ray kernel; raster navigation is
  unaffected. `TriangleLoop`, `ComputeBvh` and `Custom` graphs capture on any
  device that runs their compute kernel.
- The editor captures one pixel at 16 samples and draws at most 512 segments.
  Larger rectangles need a world-space line pass, which is a separate change.

The capture keeps the plain kernel's output. The
[capture GPU tests](../../modules/graphics/renderer/tests/render_graph_ray_path_tests.cpp)
compare the exported image of the plain and capture graphs byte for byte on every
frame. They also check known hits, misses, occluded and unoccluded visibility
rays, raster first hits, pass mapping and overflow truncation. The `[estimator]`
case uses a mesh receiver, blocker, second receiver and two-sided emitter.
Its first connection is blocked. At the second vertex a discrete connection
has probability `p` and the continuation always reaches the emitter. With
throughput 0.5 and unit red emission, each successful strategy contributes
`0.5 / (1 + p)` in red. The CPU check reconstructs the draw at dimension 7,
tests `p` of 1, 0.5 and 0, and checks the raw sample and uninstrumented replay.
