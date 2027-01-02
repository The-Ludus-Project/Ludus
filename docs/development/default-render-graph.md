# Default clustered deferred lighting

The engine default and the **Raster** starter use the `ClusteredDeferred` scene
profile. They shade the current World's authored materials, textures, analytic
lights and environment. Lit materials are dark without incident light or emission.
For a World without a lighting model, such as the World demo's flat-coloured rooms,
the editor extracts each object's tint (times its colour texture) as display-only
emission over a black base colour. That emission contributes no mesh area lighting.
They require static triangles with normals and opaque or alpha-masked materials.
Blended materials and invalid inputs reject preparation and retain the last drawable generation.
The default shadows up to two directional lights with cached orthographic maps
([Directional shadows](#directional-shadows)), and environment and Atmosphere sky light
reach a surface only through the directions in which it sees past the scene
([Sky visibility](#sky-visibility)).
Emissive meshes also provide direct area lighting, shadowed by cached cube shadow maps
([Mesh-light shadows](#mesh-light-shadows)). Live diffuse bounce is off by default.
[Lighting views](#lighting-views) draw one term of the lighting at a time.
The graph's ToneMap node (PBR Neutral at unit exposure) is fused into the lighting
resolve: exposure, the curve and sRGB encoding run before the RGBA8 write, so radiance
above one compresses toward white instead of clipping, and the exported image holds
display-encoded values. Remove or [disable](render-graph-scene-shaders.md#disable-a-node) the ToneMap to export
clamped linear radiance instead, or change its exposure and curve in Properties.

On the `ClusteredDeferred` color pass, set the color load to `Clear` and both
color and depth stores to `Store`. The overlay pass loads both results, even
when the graph exports only color. The runtime cook rejects incompatible
actions and identifies the pipeline to repair. With **ZPrepass**, keep the
color pass's depth load at `Load` to reuse the prepass depth.

The logical color/depth node runs an opaque material pass followed by a fullscreen
clustered lighting resolve. Its three single-sample RGBA16F targets store world
normal/roughness, linear base color/metallic, and emission/coverage. The resolve
reconstructs world position from sampled depth and the inverse camera transform,
then shares the forward renderer's GGX and environment evaluation. The host inverts
the camera transform about the camera position rather than the world origin
(FoundationMath's `TryInverseAboutPoint`, which editor picking also uses): with a
1 cm near plane, a camera about 100 m or more from the origin makes the world-to-clip
matrix itself too ill-conditioned for the checked inverse, which used to reject
preparation (the Sample project's Bistro camera), while the camera-relative matrix
inverts accurately. It writes both
the linear RGBA8 color output and the logical scene depth. Grid/overlay rendering
loads that output afterward. Background coverage remains clear. Half-float material
storage and reconstructed positions introduce numerical differences; native tests
compare against the same material callback in clustered forward within two linear
RGBA8 codes per channel. This is a correctness tolerance, not a performance claim.
Clustered forward applies no sky visibility, so where another object hides part of a
surface's sky, the deferred result is darker than the forward one.


Emissive triangles are integrated over their actual transformed geometry. The
Lambert term multiplies the polygon's projected solid angle by the
[lit profile's hemispherical diffuse weight](../architecture/renderer-systems.md#material-and-direct-light-model),
`(1 - F0) A(n·v)`; specular uses the renderer's [LTC table](ltc-table.md), an approximation to
GGX. The receiver horizon is clipped before transforming the polygon. Emission
sidedness uses the inverse-transpose geometric normal, including reflected and
nonuniform instances. Exactly collapsed triangles contribute nothing. A plane
tolerance of 10 micrometres plus two parts per million of coordinate magnitude
suppresses coplanar self-lighting from depth reconstruction; distinct surfaces
closer than that tolerance are also treated as coplanar. An emission map splits
each source triangle into four equal-area patches and samples fixed-mip emission
at each centroid, including UV transforms, address/filter policy and sRGB
decoding. This piecewise constant texture approximation can miss small features;
it is not the reference path tracer's textured-emitter estimator.

The hemispherical weight replaces the lobe's mean over the emitter, so the diffuse term
is an approximation. Against `EvaluateLitBrdf` integrated over square emitters up to 2 m
wide, 1 m away and up to 60 degrees from the normal, at n·v from 1 to 0.1, its relative
error is at most 2.1%, or 16.3% (too bright) for an emitter on the side opposite the
viewer. `lit_diffuse_transmission_tests.cpp` bounds both. The earlier view-angle Fresnel
lost up to 59% on the same set. The error grows when the emitter and the view both graze
from opposite sides: for a 0.2 m emitter 80 degrees from the normal it is 48% at
n·v = 0.2 and 78% at 0.1, where the view-angle Fresnel was 1% and 25% off. Such an
emitter adds little irradiance.

Constant emission is integrated per convex polygon. Both integrals are additive
over a partition of the emitter, and clipping to the receiver horizon distributes
over it, so the host merges a mesh's coplanar, edge-adjacent triangles before
upload. Triangles join across an edge whose welded endpoint positions they
traverse in opposite directions, when exactly one partner's normal agrees within
about 0.26 degrees; coincident copies and non-manifold fins never join. A joined
region is replaced only when it is a topological disk, its vertices lie within
10 parts per million of its extent (plus about eight float32 ulps of coordinate
magnitude) of one plane, and its outline, after dropping vertices whose turn has
a sine of at most 1e-5, is strictly convex and encloses the region's area within
a relative 1e-5. That outline becomes one record of up to 64 corners; a longer
outline is fanned into records of at most 64 corners. Every other triangle, every
emission-mapped patch and every region that fails a test stays a three-corner
record, so the merge changes the lit result only within those geometric
tolerances. A Staircase2 small square light, a 17 x 17 vertex grid of 512
triangles, becomes one quad; a 64-segment pbrt disk becomes one 64-corner record
instead of 64 triangles.
Non-convex coplanar regions are not yet split into convex pieces.

The raster resolve computes these integrals from spherical polygon edges in one
pass over each record's corners, holding no corner array: a Sutherland-Hodgman clip
to the receiver horizon feeds the Lambert edge sum and, after the LTC transform, a
second horizon clip feeds the specular edge sum. Each corner costs one edge term,
and no ellipse/sector state for importance sampling is built. The independent CPU
check fans each record into clip-safe pieces of at most six corners and retains that
sampling preparation; both integrals are additive over the fan.
Raster edge integration uses a degree-nine polynomial for
`acos(x) / sqrt(1 - x*x)` on `[0,1]`, with the finite limit one at the endpoint.
Its coefficients are generated from ten Chebyshev interpolation nodes in
FoundationMath's shader owner. Obtuse edges use `pi - angle` and the measured
cross-product length, preserving the antipodal behavior without subtracting
nearly equal squared lengths. This removes an `atan2` and, for acute edges, a
square root and division per edge. The GPU regression checks signed edge terms
against the independent exact CPU angle within 2e-6 radians across the full angle
range, both windings, grazing endpoints and coordinate scales from 1e-30 to 1e30.
This is a raster numerical approximation; reference transport and the CPU oracle
retain exact trigonometric integration. In the measured 1600 x 1080 Staircase2
saved view, 224 of 1,728,000 output pixels changed by at most one 8-bit step.

Polygons entirely below the receiver horizon contribute zero; crossing polygons
are clipped before the LTC transform. This preserves emitter geometry and the
lighting integral without sampling lights.

## Try dynamic diffuse global illumination (DDGI)

Open a World in the native editor, choose **Default** and **Final output**, and
turn on **DDGI (trial)** in the viewport toolbar. On a narrow viewport, open the
**»** overflow menu. Choose **Lighting: DDGI** to isolate indirect light at the
same exposure. Return to **Final output** to see it added to direct light.
Switch the trial off to restore the ordinary lighting path. The toggle affects
this preview only and leaves the saved World and its lighting bake untouched.

The trial uses hardware inline ray queries and HDR render targets on Metal
and Vulkan. The default clustered deferred pass needs opaque geometry with
Atmosphere and skin diffusion off. Selecting DDGI disables trial glass and screen-space GI
and bypasses baked lighting. The World needs no authored probe volume.
Point, spot and directional lights illuminate diffuse hits. Try moving a
blocker between a bright floor and a wall, or changing a light's intensity.
A lit surface outside the camera frame can still contribute.

The field spans the submitted geometry's world bounds. Each scene revision
traces 128 directions at each of 24 × 6 × 16 probe centers, plus shadow rays.
A probe stores cosine-filtered radiance and two distance moments in 8 × 8
octahedral bins. Eight neighboring probes contribute to each receiver with
visibility and normal weighting. The resolve filters directional radiance and
compares each distance sample before filtering visibility across adjacent bins.
Where all neighboring probes have weak visibility, the contribution fades
toward zero. Camera-only changes reuse the same field.
A scene edit rebuilds the acceleration structures and refreshes the whole
field before its first draw. This can stall interactive edits on large Worlds.
There is no rotating refresh or temporal accumulation in this trial.

The trial approximates sender materials with geometric normals, a repeating
64 × 64 point-sampled base-color map and constant metallic weight. It omits
mesh emitters, sky illumination and secondary specular transport. Thin
partitions can leak and large exterior geometry can make probe spacing too
coarse; [#3735](https://github.com/The-Ludus-Project/Ludus/issues/3735) tracks
camera-centred probe cascades for large Worlds. The trial admits up to 262,144 opaque triangles and 64 MiB of packed
lighting, triangle and texture data.

SDK callers set `ViewDescription::DiffuseBounce` to
`ScreenSpaceDiffuse::DynamicProbes` on a new scene submission. Use
`DeferredLightingView::IndirectDiffuse` to inspect the result and
`RenderGraph::HasDrawableDynamicDiffuse()` to check availability. Missing
ray support leaves the regular resolve active with zero isolated bounce.
To capture a disposable copy of a lit room, set `LUDUS_DDGI_PROJECT` to
the project root, `LUDUS_DDGI_WORLD` to the relative World file and
`LUDUS_DDGI_OUTPUT` to an existing output directory. The first listed light
must be enabled and contribute visible bounce in the saved view. Set
`LUDUS_DDGI_LIGHT` to use a different light by name. Run
`ludus_editor_tests "DDGI presents*"` with the offscreen Qt platform.
The test captures the baseline, combined and indirect views, switches the
selected light off and back on, restores the baseline and orbits the camera.
It writes eight PNG files to that directory.

## Try screen-space diffuse GI

In the native World viewport, select the **Default** render graph and turn on
**Screen-space GI (trial)** in the display controls. Open the **Final output**
menu and choose **Lighting: Screen-space diffuse GI** to see the bounced light
by itself. Aim a spotlight at a nearby wall or floor with another surface in
view next to it. Change the light's intensity and watch the bounced light
change on the neighboring surface. Black means zero contribution when the
viewport says the trial is active. If the trial is off or unavailable, the
viewport explains that state. Choose **Final output** to see the bounce combined
with the rest of the lighting.

SDK callers request the same pass with
`ViewDescription::DiffuseBounce = ScreenSpaceDiffuse::Half` and can isolate
its contribution with `DeferredLightingView::IndirectDiffuse`. The trial uses
Metal or Vulkan with HDR attachments. Final output uses ordinary lighting when
the trial is off or the view has admitted baked charts or probes, Atmosphere,
skin diffusion, or clear glass.

The resolve writes scene-linear color and a separate direct diffuse sender
buffer. Work-light radiance and display-only emission stay out of the sender
buffer. Raster area lights own direct emission when the area-light list is
active, so the trace gathers reflected diffuse radiance in those views.
Each trace pixel tests four cosine-weighted directions against the current
frame's opaque depth, up to ten steps and 1.5 metres. A stable per-pixel random
rotation varies the ray directions between pixels. The composite blends nearby
half-resolution samples using the receiver's normal and reconstructed surface
plane, then adds diffuse bounce before exposure and tone mapping. A receiver
without a compatible tap adds zero. Offscreen and obscured reflectors can lose
their bounce as the view changes. The pass keeps no temporal history.

The full-resolution control uses `ScreenSpaceDiffuse::Full`. The half-resolution
variant takes samples at even pixel coordinates, using the same rays as the
full-resolution control at those pixels. Each enabled view needs two full-size
RGBA16F attachments and a trace attachment. The allocation report includes
their private depth backing. See [the Lighting Room benchmark](editor-workspace.md#benchmarking-screen-space-diffuse-in-lighting-room).

## Mesh-light culling

Each shaded pixel evaluates only the emitter records of its cell in a world-space
culling grid, independently of the analytic light clusters. The grid covers the
scene's transformed geometry bounds (padded by 1 cm plus 0.01% of the coordinate
magnitude) with cubic cells, 32 along the longest axis. When the scene is prepared, each
record is listed in every cell its influence sphere reaches, unless the cell lies
wholly behind a one-sided emitter. The sphere encloses the polygon plus a reach
`sqrt(L * A / (pi * epsilon))`, where `L` is the record's largest emission channel,
`A` its area and `epsilon = 2^-12`. A polygon's projected solid angle never exceeds
`A / d^2` at nearest distance `d`, so every record a cell omits contributes a
Lambert term below 2^-12 there: less than one 8-bit sRGB step at unit exposure, even
next to black. The resolve applies the same bound per pixel with the larger of the
distances to the emitter's plane and to the record's bounding sphere, neither of which
exceeds the distance to the polygon, and skips a listed record whose bound is already
below 2^-12 there. The specular LTC term has no such bound; a mirror-like reflection of
an emitter beyond its reach is omitted. Every shaded surface lies inside the grid, so a
position reconstructed just outside it, such as a floor pixel below the padded bounds,
reads the nearest boundary cell. Such pixels previously evaluated every record without
the per-pixel bound; in Bistro and Sponza a handful of them walked all 17,571 or 4,225
records and held the whole resolve pass for several milliseconds.

A record whose bounding-sphere centre lies more than eight sphere radii from the
receiver is integrated as a point at that centre instead of by its clipped edges: the
differential form factor `A cos(theta_e) / d^2` times the receiver's Lambert cosine,
plus the specular LTC density in that direction times the same solid angle. Its error
falls as `(r / d)^2`; the CPU check (`TryEvaluateRasterMeshLightFar`) bounds it by 0.5%
of the largest value the record can reach. The specular term uses the point only while
the sphere's angular radius `r / d` stays below a quarter of the receiver's GGX alpha
(roughness squared), so a glossy reflection of a nearby emitter keeps the exact
integral. Both thresholds are `LUDUS_MESH_LIGHT_FAR_*` in
[`deferred_binding_slots.inc`](../../modules/graphics/renderer/include/ludus/graphics/renderer/detail/deferred_binding_slots.inc).

The grid replaced the earlier evaluation of every record at every pixel. On an Apple M5 at
1600 x 1080, the Intel Sponza light bulbs (8,098 radiance-1 triangles in about 5,000
records) took about 214 ms of resolve time per frame that way, and about 8 ms for the
whole frame with the grid alone. The Sample project's Bistro has 17,571 emitter records
(from about 21,000 emissive triangles in its pbrt source) and 67,269 grid entries,
prepares in about 0.5 to 1.6 s on the loaded test machine, and uploads 2.1 MB of
records and grid. Dim, small emitters reach a few decimetres, and a bright large
emitter still reaches the whole scene, so the cost grows with the records near each
pixel rather than with all of them. Staircase2's large disk lights still reach every pixel.

The boundary-cell lookup and the far-field point evaluation together, measured with the
`[.raster-mesh-light-benchmark]` editor test (the fastest of two interleaved runs on the
loaded M5, whole GPU frame; develop's resolve cooked against the same record layout):

| View | Before | After | Without mesh lights |
| --- | --- | --- | --- |
| Bistro, camera inside the square | 27.0 ms | 13.3 ms | 6.2 ms |
| Bistro, default orbit | 14.9 ms | 6.3 ms | 4.2 ms |
| Bistro, street | 6.8 ms | 4.4 ms | 4.5 ms |
| Staircase2, default orbit | 54.9 ms | 25.9 ms | 1.5 ms |
| Sponza, default orbit | 3.2 ms | 2.7 ms | 2.6 ms |

At most 1.2% of the pixels changed, all but eight of them by one 8-bit step. Inside
Bistro a lit pixel's cell lists about 160 records on average (790 at the 99th
percentile), of which about 40 pass the per-pixel bound. Staircase2's remaining cost is
the exact integral of its nearby 64-corner disks. The benchmark takes
`LUDUS_RASTER_BENCHMARK_WORLD` (a World under the project's assets folder),
`LUDUS_RASTER_BENCHMARK_NAVIGATION` (a JSON editor navigation state such as
`{"yaw": 35, "pitch": 8, "zoom": 0.12}`, an orbit about the scene centre) and
`LUDUS_RASTER_BENCHMARK_IMAGE` (a PNG of the last frame, for comparing two runtimes).
A scene whose lists would exceed 1,048,576 entries uploads no grid and evaluates
every record as before.

Records are shadowed by cached cube shadow maps of their caster; see
[Mesh-light shadows](#mesh-light-shadows). The renderer admits up to 65,536 nonzero-emission
polygons and 2,195,456 Float4 words of polygon data per scene. Each record costs
three header words plus one word per corner. The PureLight filament fits because
triangles need only six words each. The separate storage limit keeps the records
and full grid under 40 MB and all word offsets exact in float32. Exceeding either
limit rejects preparation and retains the last drawable generation. The immutable scene upload stores each record
as three Float4 header words (normal and sidedness, emission and corner count, and
the corners' centroid with the largest corner distance from it) followed by its corners, plus a zero header for an empty light set, then the
culling grid: three header words, a cell table of (first entry, count) pairs and the
cell lists of record word offsets. The first corner's `w` holds the record's area ([`deferred_layout.h`](../../modules/graphics/renderer/include/ludus/graphics/renderer/deferred_layout.h)).
Camera-only updates reuse it. Fragment read-only storage is required for this upload and the shared
LTC table; the resolve repurposes unused bake/shadow slots three and four, keeping
sixteen total slots. Forward-only profiles retain their existing behavior. Runtime
package version 26 changed these two deferred binding kinds, and version 27 changes
the mesh-light record layout its resolve reads; older deferred packages must be
cooked again. Version 29 appends each pass's ToneMap curve and admits ToneMap on
this raster output; earlier packages read as Reinhard and keep clamped linear output.
Version 30 adds the bounding-sphere header word to each mesh-light record, so earlier
deferred packages are rejected and must be cooked again. Version 31 appends the
`DeferredOpaqueGBufferFragment` role described below; version 30 packages remain
accepted and draw every material through the coverage-testing G-buffer fragment.

## Check masked coverage with ZPrepass

In the preview configuration selector, switch from **Default** to **ZPrepass**
with the same camera and an alpha-masked surface in front of an opaque one.
Check that the rear surface stays visible through a hole and the front surface
still wins at a solid texel. A sample at the cutoff counts as solid.
The [G3 cutout fixture](../architecture/graphics-debugging.md#delivered-g3-renderdoc-contract-and-replay)
gives exact sample positions and expected depths.

**ZPrepass** adds a depth-only pass that clears and stores depth.
A GPU-only fullscreen transfer copies it into the G-buffer depth owner. The
material pass tests against it with `LessEqual` for conventional depth or
`GreaterEqual` for reverse-Z. RHI currently associates private depth with
the first color attachment, so the transfer avoids sampling a bound allocation.
The resolve exports the resulting depth back to the logical output. Both geometry passes use the same
geometry transforms, camera and viewport-relative extent. The prepass uses the same authored vertex stage and writes
no color. Opaque packets use `DepthMain` in `main_shaders/depth.lusl` without material evaluation.
Masked packets run afterward through the existing `ForwardShadow` coverage fragment, with color writes disabled;
its encoded shadow color is ignored and fixed-function raster depth is stored. Both retain the color pass's vertex
stage, instances, material uniforms, base texture and sampler. The shared `SampleBaseTexel` helper applies UV0/UV1
selection, UV transform, implicit or explicit LOD, material tint, optional vertex alpha and the inclusive cutoff.
It does not evaluate the BRDF or invent an opaque replacement for a masked material.

The existing cooked `ForwardDepth` role remains a void fragment with no resource bindings. The required shadow
coverage stage already carries the matching uniform schema and base-texture/sampler slots; no new package role or
version is needed. Legacy opaque packages retain their depth path. A missing or incompatible coverage interface
rejects program preparation before scene publication; the previous drawable generation stays active. Custom
material/shadow callbacks must keep their coverage behavior consistent. The depth-only callback customizes opaque
coverage; it is not substituted for the masked shadow coverage callback.

The prepass is disabled in `Default`; choose it after
measuring geometry and fragment costs for the target workload. The canvas shows
both passes in `rasterize.lurender.json` → `ColorAndDepthWithPrepass`.

The public-API-only installed SDK regression at `tests/sdk_consumer/masked_prepass` cooks the installed default
graph in both configurations, renders identical overlapping opaque/cutout inputs, waits for the submitted export,
and compares raw RGBA8 readbacks. It checks the transparent and solid samples independently before comparing
whole images. Configure it with the same build type as the installed SDK and the pinned shader tools:

```sh
cmake -S tests/sdk_consumer/masked_prepass -B out/sdk-masked-prepass -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_PREFIX_PATH="$LUDUS_SDK_PREFIX" \
  -DLUDUS_SLANG_COMPILER="$LUDUS_SLANG_COMPILER" \
  -DLUDUS_SPIRV_VALIDATOR="$LUDUS_SPIRV_VALIDATOR"
cmake --build out/sdk-masked-prepass --target ludus_sdk_masked_prepass
ctest --test-dir out/sdk-masked-prepass --output-on-failure
```

The native renderer SDK configuration also builds this consumer and registers its CTest. The source-tree G3 fixture adds native depth samples,
vertex-alpha threshold checks, rejected-update preservation, LUSL/Slang parity and
[real RenderDoc replay inspection](../architecture/graphics-debugging.md#g3-measured-headless-replay-evidence).

## Clustered light assignment

Light assignment reuses the [portable L5 clustered profile](../architecture/renderer-systems.md#l5-opt-in-portable-scaling).
The CPU builds conservative 8×8×8 world-space cells over the scene's transformed
geometry bounds, padded by half a metre and clamped to the profile's coordinate
limits. Shading runs on the GPU. Only directional, point and spot records are admitted in the analytic list; legacy
area quadrature proxies reject preparation to avoid double-counting mesh emitters.
All admitted analytic lights (up to 128) are retained;
each cell stores up to 32 indices. Overflowing cells and samples outside the grid
evaluate the complete list. `RenderGraphReport::Resources` exposes dropped lights,
overflow cells and stored assignments. Camera-only edits reuse the scene's lists;
changed scene/light inputs prepare immutable replacement materials and lists.
This first integration uses the existing per-material list texture/upload path,
not GPU light assignment, projection-shaped clusters or depth occupancy pruning.

Edit `MaterialMain` in `main_shaders/color.lusl` to return the sampled `SurfaceSample`.
Edit `LightingMain` in `main_shaders/lighting.lusl` to change the fullscreen surface
lighting. Keep the call to `ResolveDeferredLighting(value)` to start from the
renderer’s result. The graph builds the same callback twice. **Final** uses the
ordinary variant or, when Atmosphere lights the scene, the variant with the
sky, transmittance and multiple-scattering tables. Background sky and clouds
have their own passes. Rebuild older runtime packages to add the Atmosphere
variant. Until then, an Atmosphere-lit view uses the built-in resolve.

| Feature | Where lighting edits appear |
| --- | --- |
| Clear glass | **Final** uses the project callback for the opaque background. The glass pass samples that image and applies refraction and reflection separately. |
| Skin diffusion | The diffusion pass needs separate diffuse and remaining radiance targets for the whole view. The single-colour callback cannot supply both. Disable diffusion to preview the edit. |
| Live diffuse bounce (screen space or dynamic probes) | When active, the renderer writes direct radiance for the bounce calculation and composites indirect light in a separate pass. Turn off diffuse bounce to preview the edit. |
| [Lighting views](#lighting-views) | Each diagnostic isolates a renderer term before the final callback. Select **Final** to see lighting edits. |

When a pass bypasses the project callback, the viewport names the feature
responsible for the displayed frame. A successful build alone does not mean
that frame ran the edited callback.

Geometry and optional coverage remain separately editable. The fixed
G-buffer is renderer-owned; its physical targets are not generic canvas MRT nodes.
The profile requires three RGBA16F attachments, attachment views, sampled private
depth and sixteen binding slots. Unsupported devices fail explicitly. The initial
profile admits one clear/store opaque color node and its optional immediately
preceding prepass with the same camera/depth.
The profile retains the graph adapter's conventional-depth requirement. Transparent
deferred materials, MSAA, GPU cluster assignment, image
upscale integration and arbitrary MRT graph authoring remain outside this initial
offline profile.

## Baked lighting: probe GI and surface charts

The engine default and the **Raster** starter connect **Baked Lighting** from
**Scene** to the color subgraph in both configurations. This is the graph that
the World viewport's **Force raster** draws. With the wire connected, the native
editor supplies the World's ready
[probe volume](editor-workspace.md#baking-probe-gi-for-moving-objects) and the
placed GI Probe Receivers. The package then carries a third G-buffer fragment,
`DeferredProbeGBufferFragment` (runtime package version 36), compiled with
`LUDUS_GRAPH_PROBE_GI`. Scene preparation draws receivers through it. It samples
the probe volume as the built-in Lit viewport does and stores the receiver's
diffuse bounce in the emission target, which the lighting resolve adds once.
Live direct light, specular and environment still come from the resolve.
Other draws keep the realtime G-buffer fragments, so a missing, stale or
mismatched bake leaves every draw in realtime. The preview status reports
"Probe GI in use on N receiver draws."

The same wire also brings in the World's ready
[always-on surface charts](editor-workspace.md#baking-always-on-lights) for
static surfaces. Package version 37 adds a fourth G-buffer fragment,
`DeferredSurfaceChartGBufferFragment`, compiled with `LUDUS_GRAPH_SURFACE_CHART`.
Scene preparation checks each placement against its chart, as the Forward lit
template does, and draws matching surfaces through it. The fragment samples the
chart's incoming diffuse irradiance, stores its diffuse term in the emission
target and writes emission alpha 2 (`DEFERRED_SURFACE_CHART_COVERED`) in place
of the ordinary coverage of 1. At those pixels the resolve omits the live
diffuse of the baked always-on lights, which the chart already holds, and keeps
their live specular. Other lights, mesh emitters and the environment stay live.
These are the forward chart fragment's terms, so Force raster shows a bake as
the native Lit viewport does. The flag rides in the existing coverage channel,
so the resolve still uses its sixteen bindings. The resolve reads its light list
from a chart material, because only chart materials mark which lights are baked.
A draw without a matching chart keeps the realtime G-buffer and full live
lighting. The preview status reports "Surface charts in use on N draws."

Disconnect the wire and rebuild to draw every surface in realtime. Packages
built before version 36 decode unchanged and render in realtime. Version 36
packages draw probe receivers but not charts. The SDK accepts the same inputs
through `SceneShaderInputs::ProbeVolume`, `ProbeReceiverIds`, `SurfaceCharts`
and `BakedLightIds`. A receiver list with an atlas that does not match its grid,
or a chart table that does not match the draw list, rejects the candidate and
keeps the last drawable scene. The probe and chart fragments apply the
alpha-masked coverage test for opaque draws too, so those draws do not get the
opaque G-buffer's hidden-surface removal on Apple GPUs.

The package compiles the G-buffer stage twice from the same `MaterialMain`. The
`DeferredGBufferFragment` applies an alpha-masked material's cutoff with a `discard`;
`DeferredOpaqueGBufferFragment` is compiled with `LUDUS_OPAQUE_COVERAGE` and has no
discard. The renderer draws every opaque material first through the second, then the
masked materials through the first. On Apple GPUs a fragment function that merely
contains a discard produces "feedback" fragments that weaken hidden-surface removal
for the whole draw, even for materials that never take the branch (Apple, "Optimize
Metal Performance for Apple silicon Macs", WWDC20 session 10632). Measured with the
`[.raster-mesh-light-benchmark]` editor test on an Apple M5 at 1600 x 1080 (fastest of
three interleaved runs; the version 30 package against the version 31 package on the
same build). The images were bit-identical.

| View | G-buffer pass before | After | Whole frame before | After |
| --- | --- | --- | --- | --- |
| Bistro, camera inside the square | 5.77 ms | 2.74 ms | 13.6 ms | 9.9 ms |
| Bistro, default orbit | 3.60 ms | 2.36 ms | 7.5 ms | 6.2 ms |
| Bistro, street | 3.24 ms | 2.02 ms | 5.0 ms | 3.3 ms |
| Sponza, default orbit | 2.35 ms | 1.70 ms | 3.5 ms | 3.2 ms |
| Bathroom, default orbit | 1.53 ms | 1.19 ms | 2.2 ms | 1.8 ms |

Prepared scenes own immutable resolve bindings and private targets. Camera edits
replace only the view bindings; resize/scene changes prepare a separate target set
before publication. Pending or failed changes retain the last drawable scene.
`GetAllocationReport()` separates live deferred allocations and their logical color
plus private depth bytes from plan allocations, including pending scenes (36 bytes
per pixel per set under the current RHI). Native padding and per-view bindings are
excluded. GPU scopes identify material, lighting, optional depth transfer and overlays.

The manifest selects `"scene_interface": {"version": 1, "profile": "ClusteredDeferred"}`
on `DefaultStaticOpaque.ColorAndDepth`, with a `LessEqual` recipe. The optional
`DefaultStaticOpaque.DepthOnly` technique shares the renderer setup geometry stage.
Other raster technique families are rejected by this profile. Existing `ForwardLit`
and `ClusteredForward` packages keep their existing lighting ABI and behavior.
Runtime package version 24 appends four deferred support roles without changing
record widths or older role IDs; older packages remain readable.

## Material texture minification

The scene resources upload every RGBA8 material texture (base colour, packed
surface parameters and emission) with its complete 2x2 box-filtered mip chain,
built at scene preparation from the single retained import level. sRGB colour
levels average in linear light; linear data levels average their stored codes.
The material passes select levels from screen-space derivatives with linear
level blending, so a texture seen from far away shades with its mean instead of
aliasing level zero. The ray scene interface keeps its fixed-mip policy. The
`[texture-mips]` regressions check the chain on the CPU and a heavily minified
checker against a uniform texture of its mean on the GPU.

## Directional shadows

The default gives a shadow map to each of up to two directional lights that
request raster shadows and have positive intensity and a nonblack color,
brightest first, with ties going to the lower source identity. Two maps cover an
Atmosphere's Sun and Moon, so neither lights the scene through walls and roofs
while the other is above the horizon. Further eligible directional lights
illuminate without analytic shadows. In the built-in World inspector, clear
**Light → Raster Shadows** to exclude a light while keeping its illumination.
SDK callers set `DirectLight::ShouldCastRasterShadows`. In the resource report,
`DirectionalShadowLights` counts the lights given a map,
`DirectionalShadowLightSourceId` identifies the brightest of them (zero when no
light qualifies), and `UnshadowedDirectionalLights` counts eligible lights past
the two maps. The renderer fits a 1022 × 1022 orthographic projection per light
to the scene's caster and receiver bounds, with a one-texel atlas gutter. It snaps the projection to the texel grid and
widens collapsed axes in light space so that a small scene keeps most of the map for its geometry. Each
of the four depth comparisons uses the sampled caster's depth and slope to
evaluate its plane at the receiver's location, with a receiver bias of 0.001 in
normalized light depth. The resolve blends the four visibility results by
their distance from the receiver in the map. This reduces false self-shadowing
on surfaces that the light reaches at a grazing angle. Opaque and alpha-masked
scene geometry cast shadows.

A caster's plane holds only on its own facet. Extended past a convex edge, it
passes in front of the next facet and darkens it, which drew specks near the
terminator of a sphere. The resolve looks for a
texel whose plane the receiver lies on, within the same tolerance. It extends
that plane to the other texels and counts a texel as lit when its stored caster
is not in front of the plane. Only receivers whose four comparisons disagree
change. The resolve selects these results without branching, because the
[Windows Server software adapter limits how deeply branches nest](../architecture/windows-direct3d12.md). The bias stays at 0.001, so shadows
still start where objects touch. Slight unevenness can remain in the last dim
band beside the terminator, where no sampled texel stores the receiver's facet.

The resolve rebuilds each receiver from the depth buffer, so the receiver's
position is uncertain along the view ray by the depth buffer's precision. The
resolve derives that distance at each pixel from four units in the last place of
the stored depth, and each comparison adds the depth it spans in the map and
along the sampled caster's slope to the receiver bias. The World viewport draws
the default graph in reverse-Z depth, whose allowance stays at micrometres. A
camera in conventional float32 depth with a centimetre near plane loses
centimetres tens of metres away; there distant receivers shadow slightly later
instead of showing dithered false shadows that change with the camera pose.
The material pass clips shading normals to the camera-facing hemisphere on
geometrically front-facing surfaces. This keeps smooth terrain ridges lit
where an interpolated normal turns past the camera.
The resolve applies each map's visibility to its light's direct diffuse and
specular contribution. Directional lights past the two maps are evaluated without
analytic shadows. The forward clustered profile shades with the same directional
comparison, without the reconstruction allowance because it interpolates exact
receiver positions.

The default clustered deferred graph also fits a camera-centred near map for
each admitted directional light when its whole-scene texels exceed the near
density. Each near tile has a 510 × 510 interior at 0.09375 metres per texel.
Rotation leaves its square fixed in the light basis. Translation moves its
centre in multiples of 32 texels (3 metres). The padded footprint contains all
four perspective corners at 12 metres of forward depth, including the maximum
snap displacement. The light-space depth interval intersects the extruded
receiver column with the complete scene bounds so an offscreen ridge or roof
can cast into the view. The near map allows two packed depth codes for
quantization and up to four more for the difference between rasterized caster
depth and reconstructed receiver depth. This difference can persist at a
texel centre, where the slope rounding allowance vanishes. The extra bias
along the light ray is capped at one eighth of a near texel (about 12 mm)
to keep long depth intervals from pulling shadows away from their casters.
The usual receiver uncertainty and slope adjustment still apply.

From 10 to 12 metres of forward depth the resolve smoothly blends the two
visibility values. Beyond 12 metres it samples the whole-scene map.

The two near slots use free tiles in the 2048 × 2048 atlas. Mesh-light faces
retain their assigned space. When two directional maps and both sky levels
occupy all four squares, the near tiles use one extra 512-texel row. This
raises the unpadded colour and depth total from 32 to 40 MiB per drawable
generation. If the device dimensions, storage or draw budget cannot admit
the near maps, the resolve uses whole-scene directional coverage. Local sky
keeps its own allocation and fallback policy. Directional lights also use
whole-scene coverage for orthographic, multi-camera and perspective views
outside the padded footprint. Recook a
clustered deferred package with format version 40 or later to enable the near
maps. Earlier packages retain their original directional shadow behavior.

A camera update within a snapped footprint reuses the atlas. Crossing a snap
boundary stages a replacement atlas and caster packets from the retained scene
snapshot. The old camera and its bindings remain drawable until the candidate
is ready. As with scene updates, the renderer fills the new atlas under its
per-frame draw and triangle budgets. The resource report exposes source IDs,
whole and near transforms, interior rectangles, texel sizes, comparison bias,
packet and triangle counts, prepared near-region count, mesh-face occupancy
and unpadded attachment bytes. A zero-sized near rectangle identifies a
whole-scene fallback for that light.

The [large-world visibility design](../architecture/renderer-systems.md#large-world-raster-visibility)
describes the doorway and terrain qualification route.

## Point and spot shadows

The default clustered deferred Raster graph allocates cubemap faces for point and
spot lights with **Raster Shadows** enabled, positive intensity and a nonblack
color. Spot maps omit cube faces that cannot intersect the light cone. The maps
share the mesh-light atlas and its depth encoding. The resolve blends four
depth comparisons around each receiver to filter the shadow edge. Each
comparison projects the sampled caster depth along its stored slope, so smooth
shading and normal maps do not create false shadows on the same surface. At a
cube-face boundary the filter reads the face's rendered gutter. Visibility
applies to that light's own diffuse and specular terms. Opaque and alpha-masked
geometry cast shadows.

The allocator first fits uniform power-of-two slots by relative flux, halving
them together as needed. It then uses spare area to double the side of **one
downward (−Y) point-light face**. It chooses the brightest point whose next
tier fits, breaking ties by source ID. This gives floors under overhead lights
more detail without tracking the camera. The other five faces, spot cones and
mesh emitters keep their base sizes. The four-texel gutter stays the same
width. Realtime flicker preserves the choice. Moving the camera does too.

The extra tier never displaces a light, reduces another face or uses a
directional near tile. If space runs out, the point keeps its uniform slots.
Older cooked graphs retain uniform face sizes. Recook the graph to use the
updated lighting resolve (clustered deferred runtime package version 54).

Local lights are admitted in source-ID order after the mesh-light faces. The
resource report counts admitted and capacity-limited lights in
`PunctualShadowLights` and `UnshadowedPunctualLights`. A light that cannot fit
still illuminates and shows cyan in the shadow coverage view. Directional shadow
maps and coarse sky visibility keep their atlas reservations.

### Point-light floor replay on Metal

Renderer revision `65e082f50` ran on an Apple M5 with macOS 26.6 (25G72).
The [#2885](https://github.com/The-Ludus-Project/Ludus/issues/2885)
comparison used ANIMA’s saved opening World at `0fab4ab`, a 2048 × 2048
atlas and the same four comparison taps for all three policies. Only the
slot allocation changed. The ceiling light was 2.6 m above the floor.
After subtracting the gutters, a 90° face projects 5.2 m across 248 or
504 texels directly below the light.

The side light kept six 256 × 256 faces. The saved flashlight direction
intersected +X and +Z, each 512 × 512. All three lights remained shadowed.
Occupancy includes one reserved 1024 × 1024 square. The ceiling column
lists slot sides in texels in +X, −X, +Y, −Y, +Z, −Z order.

| Allocation | Ceiling | Occupancy | Floor texel | Floor MAE | Thin blocker MAE |
| --- | --- | ---: | ---: | ---: | ---: |
| Uniform | 256, 256, 256, 256, 256, 256 | 56.25% | 2.10 cm | 0.06732 | 0.08333 |
| Whole-light control | 512, 512, 512, 512, 512, 512 | 84.38% | 1.03 cm | 0.03396 | 0.02516 |
| One face | 256, 256, 256, 512, 256, 256 | 60.94% | 1.03 cm | 0.03392 | 0.02516 |

The three strips show the same shadow edge in table order. Each is a
272 × 56 crop at (440, 346) from the first dolly frame, without resampling.

![Floor shadow edge with uniform slots, the whole-light control and one upgraded face](../assets/renderer/point-shadow-floor.png)

At 1280 × 720, the opening view looked from (0, 1.6, 1.908) towards
(1.2, 1.25, −1.6) with a vertical field of view of 1.13446 radians.
For the dolly, the camera looked from (x, 0.18, −0.82) towards
(x, 0, −1.25) with a vertical field of view of 0.7 radians. The 12 frames
started at x = 0.25 m and advanced 2 mm per frame.

The floor measurement used **Shadow coverage** for the ceiling light.
Projecting the pickup and lens triangles from the light onto y = 0 gave a
binary visibility reference. Projecting them from the camera excluded the
pickup itself. At 700,380 visible floor pixel centres in a 640 × 120
rectangle starting at (320, 320), the mean absolute error (MAE) of linear
visibility fell by 49.6%. The independent `[deferred-shadow-parity]` test
checks 96 rays against a 3.8 mm wide offscreen strip at two flashlight
angles, then moves the light across a mixed-resolution seam. LUSL and
Slang produced identical frames.

The Editor presented both **Final** and **Shadow coverage**. A clean SDK
install cooked its own default graph with tone mapping disabled. Given
the same exported World and direct lights, its linear RGBA8 output
matched the Editor’s linear graph byte for byte in both views at the
opening pose and the first dolly pose (14,745,600 bytes). Native Raster
Play captured frame 2 at `opening-spawn` with the standard player graph.

| Allocation | Cold GPU p95 | Warm GPU p95 | Peak live logical resource bytes |
| --- | ---: | ---: | ---: |
| Uniform | 8.742 ms | 3.779 ms | 191,939,192 |
| Whole-light control | 8.541 ms | 3.781 ms | 191,939,192 |
| One face | 8.206 ms | 3.778 ms | 191,939,192 |

The SDK harness timed **Final** at the opening pose. Cold means the first
draw of each of 21 fresh graphs on one device. Warm uses the next three
draws after one additional warmup per graph (63 samples). Times are
nearest-rank GPU frame percentiles, excluding preparation and readback.
All three runs also reported 194,237,832 API bytes at frame completion.
These measurements establish comparable warm cost on this device.
They do not establish a cold-start speedup.

### Doorway replay on Metal

At renderer revision `6203b7168`, the arm64 Development build on an Apple M5
running macOS 26.6 rendered the same 96 × 64 scene-linear shadow coverage
through the Raster World viewport and a relocated SDK consumer. Both graph
cooks produced package SHA-256
`d0737aaf8e01f971ecdb9eaf459ae367fa01068bd67ac59507b3ebabb1ddf6b6`.
All 589,824 RGBA8 bytes across the first 24 frames matched, including camera
turns and cuts. The capture SHA-256 was
`88a9d2aa8dd4f913b2ed93362873b6daae3d0e6083143cc19df5a28b598a26b2`.

The fixture keeps an 18 km square ground mesh in every draw and caster set.
Two wall segments leave a one-metre opening under a roof. Independent ray
intersections with the wall and roof determine the expected floor visibility.
With both lights at 45°, the near region submitted two draws and 24 triangles
per source. Both the blocked and clear probes matched their exact endpoints
(0 and 255). The replay also exercises a Sun with a 0.05 rise/run, a thin
roof across the opening, transparent and opaque masked geometry, moving the
wall, editing the terrain, replacing the light direction, resize and camera
updates with the scene inputs released. A CPU projection check keeps a
1.5 km offscreen blocker inside the fitted light volume. The GPU replay also
moves the wall to X = +1,500 m and −1,500 m, outside the 400 m camera far
plane. With its base at 74 m and each light at a 0.05 rise/run, the ray toward
the wall crosses it at 75 m. For each placement, the near map returned 0
behind the wall and 255 through the opening. The opposite light returned 255
at both probes. The whole-scene control returned 255 at all eight probes.
On a second terrain
with a 0.5 rise/run, a Sun at 0.55 rise/run grazed the slope through the
open doorway. Both the Sun and Moon returned 255/255 at the clear probe in
both modes, for zero measured false shadow there.

| Incident light | Near footprint on horizontal ground (m) | Whole-scene footprint on horizontal ground (m) |
| --- | ---: | ---: |
| 45° Sun | 0.13258 × 0.09375 | 17.66430 × 17.64706 |
| Grazing Sun (0.05 rise/run) | 1.87734 × 0.09375 | 18.36278 × 17.64706 |

These values project adjacent texel rays onto the ground. They explain why a
0.09375 m light-plane texel still covers almost two metres along the ground at
the grazing angle. Across three camera poses the sampled 50% doorway edge
landed at 0.4875 m, versus the geometric 0.5 m. Measured drift was zero at
0.025 m probe spacing. With the whole-scene control the blocked receiver read
255. During a split crossing the cascade returned 0, 3, 144 and 255 at camera
horizontal distances of 9, 10, 11 and 12 m (eye height 2 m). It returned 255
at 16 m. The fully visible probe stayed at 255. The blend therefore restores
the coarse map's full visibility error at and beyond the far edge of the overlap.

![Projected shadow texel size in both receiver directions and measured doorway visibility through the split](../assets/renderer/directional-near-split.png)

The upper panel projects the two measured ground-plane texel dimensions into
receiver pixels using the local perspective derivative at the sampled pixel.
The camera looks obliquely across the floor. At 9 m horizontal distance, one
near texel spans 4.62 pixels across the view and 0.71 along it. In the
overlap, at 10 m horizontal distance, the two maps contributing to the blend
span 4.18 × 0.58 and 556.76 × 109.94 pixels respectively. At 12 m the
whole-scene footprint alone spans 467.45 × 77.49 pixels and the blocked wall
probe is fully lit. At 16 m it still spans 353.77 × 44.39 pixels. These are
local sampling rates at the probe. A large whole-scene texel extends beyond
the region where the derivative is approximately constant.

Over the ten outward and return poses, one blocked Sun probe and one clear
Moon probe per pose give 20 absolute visibility errors. Median, p95 and
maximum were 0, 1 and 1 for the near policy and 0.5, 1 and 1 for the
whole-scene control. The dotted curve moves the same smooth blend to
14–16 m offline, holding both projections, caster packets and measured
near-only and whole-only visibility fixed. The narrow replay frustum fits
the existing near tile at that distance. This delays the error on this route
and still approaches full error at 16 m. Wider views need a separate
coverage check before changing the default split. Reproduce the figure
with `python tests/sdk_consumer/directional_near/plot_split.py replay.log split.png`
using Matplotlib and the measured SDK replay log.

| Relocated SDK, two lights, 64 warm frames | Whole-scene control median / p95 (ms) | Near cascades median / p95 (ms) |
| --- | ---: | ---: |
| Camera update through ready, including polling | 1.768 / 2.285 | 1.882 / 2.374 |
| GPU frame | 0.454 / 3.801 | 0.490 / 3.423 |
| GPU deferred lighting resolve | 0.373 / 1.483 | 0.466 / 1.645 |
| Headless submit through GPU completion | 1.781 / 4.675 | 1.808 / 4.626 |

The warm camera reused all shadow maps and submitted zero shadow draws.
GPU p95 was 0.378 ms lower in this 64-frame sample. On the first scene update,
staging took 1.215 ms with cascades and 1.527 ms for the control. First-frame
GPU time including the atlas fill was 11.707 and 7.060 ms respectively.
Submit-through-completion was 16.391 and 14.120 ms. The headless measurement
excludes display refresh and scanout.

A separate visible Metal run drove the same 96 × 64 graph in the production
Qt Quick World viewport, with two warmup frames and 64 measured intervals.
Each interval ended at the first `QQuickWindow::frameSwapped` for the next
graph image serial. Median / p95 intervals were 16.681 / 18.838 ms with
cascades and 16.954 / 19.727 ms with the whole-scene control. These measure
the application's presentation cadence. Panel scanout occurs later.

Both modes retained all 64 whole-World and all 64 local sky maps, with zero
mesh-light face texels. The unpadded attachments occupied 41,943,040 bytes per
drawable generation with near cascades and 33,554,432 with the control.
A third run capped renderer resources at 38 MiB. Both lights then used their
whole-scene maps and both sky levels remained available. The final steady API
allocation for all measured renderer resources was 46,178,688 bytes with
cascades and 37,658,816 bytes for the control. Sampling at staging and after
submission observed peaks of 88,379,632 and 37,659,008 bytes respectively. Recentering
holds the replacement and old atlas at once. These counts include Metal's
reported allocation sizes and differ from physical residency.

Run `[directional-near-replay]` in the renderer pixel suite, or configure
`tests/sdk_consumer/directional_near` with the relocated SDK and Catch2 in
`CMAKE_PREFIX_PATH` to build `ludus_directional_near_replay`. The consumer
stages the SDK's default graph with tone mapping disabled. Set
`LUDUS_MEASURE_DIRECTIONAL_REPLAY=1` for per-frame measurements and
`LUDUS_DIRECTIONAL_CAPTURE` to a file for the 24 raw frames. In
`ludus_editor_tests`, run `[.directional-near-world]` with
`LUDUS_DIRECTIONAL_GRAPH` pointing to the linear package and
`LUDUS_DIRECTIONAL_CAPTURE` pointing to a second file. Compare the files
byte for byte. On a native desktop, run `[.directional-near-pacing]` with
the same graph to record the visible frame swaps. For the matched control,
use a copy of the linear package with its little-endian version word at
byte offset 4 set to 39. Versions 39 and 40 have identical record layouts.
The older version disables the near regions while preserving the compiled
shaders, export size and World.

### Directional allocation beyond the near split

**Keep the 10–12 m default.** Moving the overlap helped the narrow doorway
crossing, but disabled the fine map on every wide view. The three-map control
reduced error on this route at the cost of a coarser fallback and more caster
draws. Neither warrants changing the default graph, World viewport controls or
installed game packages. These are offline comparisons for
[issue 1992](https://github.com/The-Ludus-Project/Ludus/issues/1992).

Rebuild the relocated consumer above. Run from the repository root with
Python 3.12 and NumPy 2 (measured with 2.5.5).

```bash
mkdir -p out
LUDUS_MEASURE_DIRECTIONAL_REPLAY=1 LUDUS_DIRECTIONAL_CAPTURE=out/sdk.raw \
  out/replay/ludus_directional_near_replay > out/replay.log
python tests/sdk_consumer/directional_near/compare_sampling.py out/replay.log out/sdk.raw out/sampling.json
python tests/sdk_consumer/directional_near/test_sampling.py
```

The arm64 Metal SDK at `792fc671a` recooked linear package SHA-256
`ff8092fd0f6427b3f26a72c525d223503ebbe7484b661b3ed7356b630d9b1e7a`.
Its first 24 images matched the **published** World hash above. The script
checks that hash and consumes the SDK's actual camera and light sequence
through revision 44. The maximum difference from the 44 measured centre
values was 0.00162, rounded up. Only this baseline ran on Metal.

The model intersects camera rays with the visible floor, excludes the wall
and roof, and tests independent rays toward each light against the quads.
At map texel centres it rasterizes their projected bounds, packs depth and
slope, and compares four taps at exact receiver positions. This isolates
allocation from depth reconstruction uncertainty. The extended views add
0.7 and 1.35 radian lenses, a 12 cm opening, the ±1,500 m offscreen wall at
0.05 rise/run, an elevated 12 cm receiver strip, a 40-to-9 m cut and turns
across the doorway. There are 172 light frames and 889,581 receiver pixels,
including 1,536 on the strip. The JSON includes each frame, both worst
projected texel dimensions, and median, p95 and maximum absolute visibility
error per depth band. Each nonzero blend contributor counts toward the
worst footprint, following the maximum-error question in
[Lloyd et al., §5](https://gamma-web.iacs.umd.edu/WNP/files/WNP-REVISED.pdf).

| Forward depth (m) | Shipped worst X × Y (pixels) | Shipped MAE / p95 | Shifted MAE | Middle MAE | Current depth MAE | Pages MAE |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Below 10 | 216 × 7 | 0.01092 / 0 | 0.01986 | 0.01092 | 0.02872 | 0.00221 |
| 10–12 | 632 × 275 | 0.22741 / 0.972 | 0.01018 | 0.01415 | 0.02441 | 0.00173 |
| 12–14 | 526 × 223 | 0.34927 / 1 | 0.00854 | 0.01367 | 0.01926 | 0.00227 |
| 14–16 | 450 × 187 | 0.11405 / 1 | 0.04980 | 0.00892 | 0.01548 | 0.00177 |
| 16–30 | 395 × 165 | 0.06307 / 1 | 0.06307 | 0.00217 | 0.02873 | 0.00172 |
| 30–32 | 210 × 30 | 0.14119 / 1 | 0.14119 | 0.10470 | 0.14119 | 0.01644 |
| 32 and beyond | 197 × 28 | 0.02222 / 0 | 0.02222 | 0.02222 | 0.02222 | 0.00322 |

The common per-light reservation is 1,310,720 texels or 10 MiB at four
bytes each for colour and depth, including a one-texel border per side.
This counts occupied regions within the atlas. It excludes physical packing,
sky and overlapping generations. The shipped 512² + 1024² and shifted
14–16 m layouts use identical fits. The third range, suggested by
[redorav's capture, Shadow Maps](https://www.elopezr.com/the-rendering-of-middle-earth-shadow-of-mordor/),
uses 512² near, 512² at twice the step through 30–32 m, and 768 × 1024
whole-scene. Apply the same snapped-sphere guard to each local range.
A failed fit uses the next available map. At 9, 10, 11, 12 and 16 m the
blocked Sun probe read 0, 0.010, 0.563, 1 and 1 in the baseline model,
0, 0, 0, 0 and 0.996 shifted, and zero throughout with the middle map.

| Policy | All-pixel MAE | Worst consecutive edge drift (m) | Missing edges | Cold draws |
| --- | ---: | ---: | ---: | ---: |
| Shipped | 0.06233 | 0.0875 | 36 | 688 |
| Shifted | 0.02601 | 0.0459 | 32 | 624 |
| Middle | 0.01136 | 0.0783 | 17 | 968 |
| Current depth | 0.02725 | <0.0001 | 42 | 568 |
| Previous frame | 0.02876 | <0.0001 | 41 | 572 |
| Sparse depth | 0.03431 | 0.0004 | 43 | 580 |

Track the 50% contour in 5 mm steps across a fixed world line even when
off camera. Count missing geometric edges separately and never measure
drift across a disappearance. Each enabled map costs two draws and 24
triangles on a cold fill. These totals assume no reuse. For a replacement,
require lower route error, no more than 0.005 extra mean error and at most
10% growth in either worst footprint below 10 m and beyond 32 m.
Shifting lost the near fit in 32 frames. Middle also lost its intermediate
fit in 32 frames and increased the far X maximum from 196.7 to 265.5 pixels.
Both fail before a GPU or atlas lifetime trial.

- **Depth analysis.** Inspired by [Lauritzen, Salvi and Lefohn](https://www.intel.com/content/www/us/en/developer/articles/technical/sample-distribution-shadow-maps.html),
  round the visible 90th percentile up to a metre and clamp the end to
  12–20 m. Keep the two-metre blend. Previous-frame and every-128th
  sampling changed 60 and 52 choices respectively. The current CPU selection
  took 0.096 / 1.533 ms median / p95 on already available depths. A runtime
  version would need depth production, reduction and a dependency before
  caster submission, or delayed results. No GPU synchronization time is
  included. Reuse the existing caster sets.
- **Pitch.** At (0, 0, 2) sweep 0–89° from the Sun direction with a fixed
  1.35 radian lens. Apply [Wimmer, Scherzer and Purgathofer, §§4.3–4.4](https://www.cg.tuwien.ac.at/research/vr/lispsm/wimmer-egsr04-lispsm.pdf)
  to the same square with a 1 m design near distance and 12 m end. Preserve
  the entire near width, leaving unused texels toward the far side. Both
  dimensions were within 5% of uniform through 0.5°, outside by 1°.
  At 45° the footprint grew from 2.65 × 1.87 to 7.08 × 8.97 pixels.
  Maximum adjacent edge drift rose from zero to 0.105 m. The JSON flags
  off-frustum projections, including the two extremes. These fixed probes
  measure the mapping even when the camera cannot see the edge.
- **Receiver pages.** Following [Giegl and Wimmer](https://www.cg.tuwien.ac.at/research/publications/2007/GIEGL-2007-QV1/),
  rank world pages by pixel count. Replace only the near reservation with
  64 pages of 64², each with 62² useful samples at quarter step. Demand
  reached 379 pages. New requests were 25.5 / 289 / 341 median / p95 / max
  per light frame. Fills were 11 / 56 / 64, totaling 2,858 or 5,716 caster
  draws before culling. Whole-scene fallback covered 57,764 pixels and
  combined MAE was 0.00223. This assumes immediate fills and excludes the
  page table. The work spikes need a scheduling and residency budget.

#### Separate contact from lost coverage

For a receiver rising 0.5 m/m, sweep light rises 0.55, 0.6 and 0.8,
vertical gaps 0, 2 and 10 mm and 64 phases of a wall over one near texel.
Hold a 128 m local depth range. Compare the shipped caster plane against a
receiver tangent at each tap with two depth codes of epsilon, adapting
[Dou et al., §§2–3](https://jcgt.org/published/0003/04/08/paper-lowres.pdf).
Both had zero false shadow on the bare slope. At 0.55 with true contact
the worst horizontal detachment grew from 1.037 to 1.070 m. Even with
perfect comparisons 12.94% of blocked samples had less than half caster
coverage. Blending against the all-lit coarse endpoint raised mean blocked
visibility from 0.178 at 10 m to 0.589 at 11 m and 1 at 12 m for the
caster plane. Computing receiver gradients and projecting them per tap
has no demonstrated benefit here.

For a 0.2-texel projected strip moving over 256 phases, test one conservative
interval per cell, inspired by [Lecocq et al.](https://jmarvie.com/publication/2014_03_i3d/sub-pixel-shadow-mapping/).
Round two 8-bit endpoints outward. With bias removed, centre sampling
missed 204 phases. Intervals missed none. Budget a second eight-byte
record per texel and halve the one-dimensional resolution to match bytes.
Mean absolute frame change on the moving stencil was 0.00713 at baseline,
zero with full intervals and 0.01024 at equal bytes. Conservative GPU
coverage and attachment support remain unproven. Keep this one-edge model
offline.

#### Static far receiver control

A 512² patch at 0.0234375 m per light texel covers the thin opening at the
fixed Sun pose. Merge four neighbours only when their floor depth intervals
intersect, adapting [Scandolo, Bauszat and Eisemann](https://doi.org/10.1111/cgf.12835).
The flat 16-bit map and 32-bit quadtree agreed with independent visibility
at all grid centres and on the 128-sample split crossing. Moving 0.49 texel
off centre gave 0.00781 MAE. Flat storage was 524,288 bytes, tree storage
8,660 bytes and interval scratch 1,398,100 bytes, excluding Python objects.
One offline run took 7.10 ms for the flat cook plus 13.26 ms to compress.
The 128 lookups took 19 versus 182 µs. The model selects live shadows on
wall, mask or light changes. This floor-only approximation does not justify
a runtime format. The 18 km receiver is flat and the remote blocker is a
mesh. There is no missed heightfield horizon here to trigger the conditional
terrain compression, live rebuild or streaming studies.

## Sky visibility

Without occlusion, environment and Atmosphere sky light reach every surface,
including interiors under roofs and floors: in the Sample project's Sponza at sunset
the vaults and corridors glowed orange and blue while the Sun itself was correctly
shadowed. The default therefore renders 64 orthographic depth maps of the scene
from fixed directions over the upper (+Y) hemisphere, once per prepared scene, into
one 1024 × 1024 quarter of the shadow atlas: 126 × 126 texels each inside a
one-texel gutter, fitted to the scene bounds like the
[directional maps](#directional-shadows). The directions follow a spherical
Fibonacci spiral, so each covers an equal solid angle and no azimuth is favoured.
`RenderGraphSceneResourceReport::SkyVisibilityMaps` reports the count, zero for a
scene without geometry.

The resolve moves each receiver 1.5 map texels along its normal and tests it
against the maps whose directions face the surface or its reflection, with the same
bilinear caster-plane comparison as the directional maps. The cosine-weighted
fraction of those directions that see past the scene scales the environment
irradiance, from above and below the horizon alike; a surface facing straight down
sees no sky direction and receives none. A cosine-power lobe about the reflection
vector, narrowing with smoothness up to an exponent of 8, weights the visibility
that scales the specular environment. With an Atmosphere, each direction's weight
also carries the sky's luminance there. This attenuates glossy reflections when
the brightest part of the sky is hidden. For a fully rough surface the resolve
uses the visible irradiance divided by π as the specular environment radiance,
then applies the material's split-sum response. This keeps an opening overhead
from bringing the colour of a hidden sunset horizon onto a rough wall. At
intermediate roughness the resolve blends toward this broad response by squared
GGX alpha (roughness to the fourth power). The directional part still uses an
approximate scalar visibility.

For diffuse Atmosphere lighting the visible directions replace the quadrature
about the normal. Each one adds
its sky radiance times its cosine and solid angle, and the sky table's ground half
adds one radiance over the projected solid angle below the horizon, scaled by the
same visibility. The quadrature about the normal took 12 samples that crossed the
horizon one at a time as normals varied, which drew stepped bands on vaults and a
horizontal line across walls near eye height; the fixed directions' weights vary
continuously with the normal.

With an Atmosphere, `Deferred/SkyVisibility` records two draws. Before the
G-buffer pass, the first computes sky radiance for the 64 fixed directions in a
64 × 3 table. After the G-buffer pass, the second reads that table while evaluating
receiver visibility on a grid `SKY_VISIBILITY_RESOLUTION_DIVISOR` (4) times
smaller along each axis. A new draw each frame keeps the table current as the
observer, sun and clouds move.
Each texel evaluates the first pixel of its 4 × 4 block exactly as that pixel's
resolve would, and stores the visible sky irradiance and the reflection lobe's
visibility. The resolve interpolates the four nearest texels with bilinear weights
times a joint bilateral term, after Kopf, Cohen, Lischinski and Uyttendaele,
[*Joint Bilateral Upsampling*](https://doi.org/10.1145/1276377.1276497), SIGGRAPH
2007. A texel counts only while its pixel lies within 30 degrees of the
receiver's tangent plane and the two normals agree. A pixel with no such texel, at a
silhouette or on geometry thinner than a block, evaluates the directions itself. So
does a pixel whose texels disagree by more than 10% in irradiance or 0.1 in lobe
visibility: the floor at a roof's edge is one continuous surface in the G-buffer,
but its sky visibility steps there, and interpolating across the step lit the
covered side. The
**Sky visibility** lighting view also evaluates every pixel, because the target keeps
the irradiance rather than the visibility. The grid pass copies the direction table
into three rows below the grid for the resolve. The target is at least
as wide as the direction count. Each RGB component uses three exactly representable
integers (11, 11 and 10 bits) to preserve its original float bits. Full-resolution
evaluations reuse these values and still test visibility at each receiver.
Both targets use RGBA16F with private depth,
12 bytes per texel including 2,304 bytes per view for the standalone table, reported by
`RenderGraphAllocationReport::DeferredSkyVisibilityAttachmentBytes`. Without an
Atmosphere, the resolve evaluates sky visibility at full resolution when the World
has environment light or the **Sky visibility** lighting view is selected.

In Worlds wider than 32 m on any axis, one additional 1024 × 1024 square can
refine the same 64 directions. Each local map covers 16 m across its projection
(0.127 m per interior texel). The centre snaps to an 8 m world grid. Room-scale
items up to 8 m across have priority in source-ID order. When the cook combines
terrain and buildings into a larger mesh, a room-scale triangle can supply the
anchor. The depth range still includes the full World, so the local map can see
a ridge beyond the doorway. The receiver uses each direction's fine map inside
its filter footprint and blends to the whole-World map at the edge. Only one
neighbourhood receives this refinement per generation.

`RenderGraph::GetSkyVisibilityReport()` returns the drawable generation's finest
submitted level, counts at each level, anchor, world metres per texel, geometry
revision and budget fallback. Direct and mesh-light shadows keep their reserved
space. If the local square exhausts the texture budget, a sky-only atlas can
fall back to 1024 × 1024. Camera changes and changes to Atmosphere radiance can
use the same maps. A replacement that supplies separate scene-domain revisions
can also retain a completed atlas across an environment-only change. Caster
transforms, admission and masks require new visibility. During preparation or a
rejected edit the previous drawable generation keeps its atlas.

Openings narrower than the spacing between directions, about 25 degrees, can fall
between them. Geometry smaller than a projected texel can leak at either level. Interiors receive no light that bounces off
other surfaces, so rooms lit only through openings are darker than with the
unoccluded sky; probe GI and baked charts provide that light where configured.
Clustered forward profiles and the built-in Lit viewport do not apply sky
visibility. Until the maps are drawn after publication, the atlas reads as open
sky. In the measured Sponza view at 1200 × 900 on an Apple M5 under a heavily loaded
machine, the lighting resolve took about 14 to 16 ms with sky visibility and 7 to
10 ms without; per-pass GPU time in the viewport's statistics overlay shows the cost
on a given machine. Evaluating every pixel cost the most in large Atmosphere-lit
Worlds: in a terrain World at 1892 × 1532 on the same GPU, the frame's median fell
from 43 to 57 ms to about 25 ms when the evaluation moved to the 4 × 4 blocks above,
against about 18 to 23 ms with no sky visibility maps; the sky visibility pass itself
took about 2 ms.

### Large-World qualification

The shutter fixture keeps an 18 km landscape, an opaque roof 2.5 m above the
floor and a ridge at world Z = 60 m beyond the doorway. It tests six fixed floor probes,
including a grazing doorway, exterior and local-map boundary. With direct Sun
and Moon disabled, the renderer samples either a constant environment or the
anisotropic Atmosphere. All receivers face +Y, so the projected solid angle of
the below-horizon ground is zero. A camera walk of one metre in either direction
has a predeclared tolerance of one linear RGBA8 code at the original floor point.

Removing the offscreen ridge raises exterior visibility by 0.0235 in the local
maps. The exact geometric rays predict 0.0273 at that point.

The first oracle intersects the rectangles at the renderer's 64 directions.
The second integrates 256 elevation-sine bands by 1,024 azimuths. Halving both
dimensions changes visibility by less than 0.01 and diffuse by less than 1% of
the roof-removed control. The coarse maps reported 1.000 visibility under a
closed roof where both ray oracles returned zero. The local maps keep the same
64 directions. Across all shutter states, probes and skies, the largest errors
were as follows. Diffuse errors are fractions of the exposed-control luminance
at the same receiver and solar phase.

| Comparison | Absolute visibility error | Diffuse luminance error |
| --- | ---: | ---: |
| 64 exact directions against dense rays | 0.0303 | 5.44% |
| Local maps against the 64 exact directions | 0.0315 | 5.84% |
| Local maps against dense rays | 0.0380 | 5.61% |

With the shutter open, the dense clear-sky oracle puts the covered probe at
8.3% of its exposed diffuse and the doorway at 61.3%. The following values are
scene-linear readbacks from the 96 × 64 renderer fixture, with solar azimuth
aligned to the opening. Each cell gives the map result followed by the dense
oracle.

| Floor probe | Sky visibility | Uniform sky diffuse | Clear sky diffuse |
| --- | ---: | ---: | ---: |
| Under roof | 0.0078 / 0.0075 | 0.0039 / 0.0046 | 0.0081 / 0.0075 |
| Doorway | 0.3804 / 0.4048 | 0.2314 / 0.2474 | 0.0805 / 0.0807 |
| Outside | 0.8745 / 0.8445 | 0.5333 / 0.5161 | 0.1420 / 0.1357 |

For the 0.35 m shutter opening, the solar azimuth sweep at −60°, −30°, 0°,
30° and 60° gave a maximum angular diffuse error of 5.06% at 60° and a maximum
production error of 4.90% at −30°. The uniform control's maximum production
error was 3.01%. The angular error stayed within the 10% target, so the
production direction set and number of per-pixel directions remain at 64.

**Metal qualification.** On an Apple M5 with macOS 26.6, native Development,
Clang 23.1.3, the editor saved and reloaded the World before rendering its
default Raster graph. A separate CMake app linked the relocated SDK, cooked its
installed default graph and bundled the graph, cooked Worlds and saved viewport
camera. Both graphs disabled ToneMap to export linear RGBA8. All eight 128 × 128
exports matched byte for byte across the two lighting views, two skies and open
or removed roof. With the open shutter, both consumers measured clear-sky diffuse
of 0.0081 under cover, 0.0617 in the doorway and 0.0929 outside in the saved
perspective view. The SDK manifest records renderer revision
`35df7a356cdb6dac7bc1519552cd2dfb5b05eb59`. The source and installed graph cooks both produced SHA-256
`1dfdaaa2f15b88dab286a05c3790b00c2fad1dd33d85e09115c8b0756524e8a0`.
Their graph generation is
`d47cbf3a915ac25fedbcbc95381063d4e4621513b786e0400030f12f5726e104`.

The timing app rendered the open World with the default final-colour resolve and
Atmosphere at 512 × 512. Three launches per route alternated order. Each launch
recorded the first frame, warmed eight frames and timed 41 further complete
frames. Times below pool the 123 warmed samples per route. The coarse SDK was
built from `bba94d877`, whose default sky shader and scene-resource code match
the implementation base. Metal timestamps measure elapsed GPU time in ms.

| GPU operation | Coarse median / p95 | Local median / p95 |
| --- | ---: | ---: |
| G-buffer | 0.120 / 0.382 | 0.122 / 0.480 |
| Lighting resolve | 5.156 / 7.829 | 5.597 / 7.234 |
| Complete frame | 5.229 / 8.050 | 5.663 / 7.374 |

The warmed p95 difference was −0.676 ms, within the +3 ms cap. Across the three
process starts, median graph initialization plus first extraction took 1,672 ms
coarse and 168 ms local. Median first-frame CPU recording took 9.50 and
7.12 ms, and first-frame GPU time took 14.74 and 21.00 ms, respectively.
Pipeline cache state and host scheduling affect startup. The cold pass query
batch omitted 6 and 70 operations, respectively. The independently timed
complete frame includes all cold operations.

| Allocation, MiB | Coarse | Local |
| --- | ---: | ---: |
| Shadow colour per generation | 4 | 16 |
| Private depth backing per generation | 4 | 16 |
| Whole-device tracked steady API allocations | 22.90 | 47.02 |
| Whole-device steady logical resources | 22.78 | 46.79 |
| Logical high-water through a caster replacement | 39.82 | 87.85 |

The incremental shadow colour is 12 MiB per generation against the 16 MiB cap.
The private depth backing also grows by 12 MiB and lives with the attachment.
The logical high-water includes old and replacement generations. Metal exposes
allocation sizes for these measurements. Physical residency is unavailable.

To reproduce, run the renderer tests tagged `[large-world-sky]`. Run the
editor test `[.large-world-sky-viewport]` with `LUDUS_SKY_GRAPH` pointing to
the source-built linear default runtime and `LUDUS_SKY_CASES` pointing to an
empty output directory. Configure `tests/sdk_consumer/large_world_sky` with
`Ludus_DIR` from the relocated native Metal SDK and `LUDUS_SKY_CASES` set to
that output directory. Run the bundled executable with `capture open` and
`capture exposed` in separate output directories to compare the four exports
per World, or `timing open` to record complete frames and physical pass times.
`timing open <package>` times another cooked package against the same World,
such as one an Editor recording submitted; see
[Find the authored operation for a GPU timing sample](editor-workspace.md#find-the-authored-operation-for-a-gpu-timing-sample).

## Lighting views

When a lighting edit builds but the World looks unchanged, read the caption
beside the viewport in the Rendering Workspace. It identifies which feature
replaced the graph's lighting shader in the displayed frame. The caption stays
with that image while a replacement builds or if the build fails.

Choose **Final** to preview a [project lighting edit](#default-clustered-deferred-lighting).
If Atmosphere still replaces the shader, rebuild the graph to add its Atmosphere variant.

`ViewDescription::LightingView` makes the clustered deferred resolve draw one term
of its lighting instead of the final colour, to see where the light at a pixel
comes from. In the editor, choose them from the World viewport's output menu
([Inspect lighting terms](editor-workspace.md#inspect-lighting-terms)).

| View | Shows |
| --- | --- |
| `DirectLights` | Shadowed light from every directional, point and spot light |
| `Light` | Shadowed light from the light `LightingViewSourceId` names |
| `ShadowCoverage` | That light's shadow-map test, independent of its angle to the surface: white lit, black shadowed, magenta where the light has maps but none covers the surface (it lights unshadowed there), cyan where it has no map |
| `SkyDiffuse`, `SkySpecular` | Environment or Atmosphere sky light, after sky visibility |
| `AreaLights` | Shadowed light from emissive meshes |
| `AerialPerspective` | Light the Atmosphere scatters between the camera and the surface |
| `DominantLight` | Each pixel in the hue of its largest contributor, brighter where the final colour is (from 35% so dim pixels stay readable); black where nothing lights it |
| `IndirectDiffuse` | Only the diffuse bounce contribution, black when unavailable |
| `SkyVisibility` | The cosine-weighted sky visibility as grey; magenta without sky visibility maps |

Radiance views keep the pass's ToneMap exposure and curve, so they compare
directly with the final output. `GetDeferredLightingViewHue` returns the
dominant-light hue of each contributor: the sky, the area lights together, then
each analytic light in ascending source ID order. A light the scene does not hold
draws black in `Light` and cyan in `ShadowCoverage`. A value outside the
enumeration rejects the update and keeps the last image. Clustered forward profiles
ignore the field.

The renderer creates the lighting-view shader and its pipeline when a view first
asks for one, so the first selection can take several updates to appear. The
resolve that draws the final colour contains no view code. On an Intel UHD Graphics
620 with Vulkan at 1280 × 720, that lowered its GPU p95 from about 32–35 ms to about
10–11 ms with identical pixels. A renderer built without offline shader tools has no
lighting-view shader and reports `Unsupported` for these views. The diagnostic stages
isolate the listed terms independently of project lighting edits.
`IndirectDiffuse` displays the bounce pass directly or clears the image when
bounce is unavailable.

## Mesh-light shadows

Scene preparation groups the emitter records into at most 256 shadow casters, brightest
first. A record joins a caster while their enclosing sphere stays within a radius
limit; at the finer levels their sidedness must also match and, for one-sided
emitters, their normals must lie within a cone about the caster's first member.
Preparation tries ever coarser levels and keeps the first that needs at most 256
casters:

| Level | Radius limit | Normals |
| --- | --- | --- |
| 1 | 0.5 m | within 30 degrees, same sidedness |
| 2 | 0.5 m | within 90 degrees, same sidedness |
| 3 | 0.5 m | any |
| 4 | 1 m | any |
| 5 | 2 m | any |

When even the last level needs more, records beyond the 256th caster stay unshadowed
and are counted in `RenderGraphSceneResourceReport::UnshadowedMeshLights`. Light
fixtures are often closed shells of one-sided triangles, such as a bulb or a
lantern, whose normals span every direction. Relaxing the normal cone before the
radius lets such a fixture form one caster instead of one per facet direction.

A caster whose one-sided members all lie within 30 degrees of their flux-weighted
mean normal sits a little in front of them, so its own emitters never occlude what
it lights, and it renders no cube face that lies wholly behind them. Any other caster
encloses its members: two-sided emitters, or facets facing many ways. It sits at the
centre of their enclosing sphere, renders all six faces and ignores occluders within
its radius. Each caster's range is its members' culling reach, so every receiver the
grid lists for a member is inside it, clamped to the farthest corner of the scene
bounds widened by an eighth for the resolve's normal offset. A bright emitter's reach
can be hundreds of metres, and the range sets the depth precision below.

After the scene is published, each caster's cube faces are rendered once, with the
renderer's shadow pipelines, into one 2048 x 2048 RGBA8 atlas holding 16-bit linear
depth, (forward distance - near) / (range - near). Each code spans
(range - near) / 65,535 metres everywhere in the face: under 0.1 mm for a 4 m room and
1.5 cm for a 1 km range. Conventional depth would resolve only
distance² / (near × 65,535) metres, which forced a near plane of a hundredth of the
range and ignored every occluder closer than that. A one-sided caster's near plane is
therefore only half its offset in front of its emitters, at least 5 mm, and an
enclosing caster's is its radius. Face instances tag their colour red, and the face
projection is divided by the range so that its clip z is that linear depth while the
rasterized depth stays conventional. The flat shadow fragment rebuilds linear depth
from its float32 rasterized depth with the near distance and range the instance
colour carries. That depth is uncertain by about distance² / near × 2.4e-7 metres, so
the resolve widens each comparison by as much: 0.02 mm at 1 m from a 1.4 cm near
plane, 2 cm at 20 m from a 5 mm one. Masked materials evaluate linear depth exactly
from the world position and the projection's depth row. Face slots are powers of two from 32 to 512 texels, sized by the
square root of the caster's flux share and halved together until they fit, and each
slot has a four-texel gutter rendered with a slightly wider field of view. The first
frame clears the atlas to the far depth. Faces are then drawn whole, brightest caster
first, within the frame's draw budget, at most 64 faces and about four million
submitted triangles per frame; a single larger face is drawn alone. Undrawn faces read
as unoccluded, and `RenderGraphReport::PendingMeshLightShadowFaces` counts the faces
still to draw. A face draws every triangle of each mesh its frustum and its caster's
range reach, so a scene of large meshes completes its faces over many frames.

A host that shows or captures a still scene must keep calling `Render` while
`RenderGraph::HasPendingShadowMaps()` is true. Otherwise some lights stay unshadowed.
The query covers the directional and sky visibility maps as well as the cube faces. It
turns false when every map is drawn, and also after a frame that draws no missing map:
a map with more draws than one frame allows never fits, so more frames would not help.
`PendingMeshLightShadowFaces` then stays above zero. The World viewport, its raster
captures and the browser viewport follow this rule and stop drawing afterwards, so a
still viewport can show shadows filling in over its first frames. A graph paused for
debugging draws one frame per step. The player renders continuously and needs no check.

![A cube under 48 lights in a still viewport and a one-frame capture. Without the rule both miss part of the shadow; with it both show the same complete shadow.](../assets/renderer/shadow-completion.png)

Camera-only updates reuse the atlas, and masked materials cast through their
alpha-tested shadow pipeline. The atlas takes the resolve's material base-colour
slot, which the resolve never samples; the caster table follows the culling grid,
whose cull word records its position. A package whose resolve predates shadows
ignores both, so no package version changes. After every caster's words, the table
holds one light-disk word per caster, which a flag in its header announces: a
one-sided caster's flux-weighted mean emitter normal (zero for an enclosing caster)
and the radius of the uniform disk with its members' flux-weighted second moment of
area, at most its enclosing radius. A single polygon gets about its equal-area disk:
0.45 m for a 0.8 m square, whose enclosing sphere has 0.57 m. A resolve cooked before
the disk words reads the casters' words unchanged.

The resolve multiplies each record's unshadowed integral by its caster's visibility at
the receiver: the fraction of the caster's light disk that no occluder hides, each
light point weighted by its diffuse form factor at the receiver. A one-sided caster's
disk lies across its emitter normal and an enclosing caster's faces the receiver. The
segment from the receiver to a light point at offset `r u` on the disk (`u` in the
unit disk) reaches height `z` above the disk's plane in the direction
`receiver + r u (h / z - 1)` from the caster, where `h` is the receiver's height.
Every tap is such a direction, looked up on whichever cube face holds it, so the
search and the filter cross face seams and widen with the light rather than stopping
at the face gutter. The resolve offsets the receiver by 1.5 shadow texels along its
normal and starts the blocker search in the receiver's own direction. Four wide rings
of three taps search lateral widths up to an octave apart, starting at the near
plane's width capped at twice the receiver's distance. Two compact rings sample at
half and a quarter of the disk radius when those widths span at least one texel
and lie within the search range. They can find disjoint blockers on either side of
a clear centre texel that the wide rings miss. A found occluder counts only if it
lies between the disk's plane and the receiver and, seen from the receiver,
backprojects onto the disk; the emitters behind the plane hide nothing. When it finds
any, the resolve filters twelve light points at the blockers' mean inverse height.
Where the found blockers form two height layers, their widths differing by half
again and by a texel, each light point is tested at both, and an occluder counts only
in its own layer, so a blocker beside the light keeps its wide penumbra next to a
sharp one near the receiver. A light whose widest penumbra spans at most two texels
searches only the receiver's direction, and every filter spans at least a texel. The
taps form a golden-angle disk rotated per pixel by interleaved gradient noise, which
turns the steps of a fixed pattern into a fine, static dither without temporal
accumulation. Each tap compares the stored depth with the depth the
receiver's tangent plane has along that texel's ray, so a flat receiver never shadows
itself at grazing angles. The receiver is rebuilt from the depth buffer, so, as for
[directional shadows](#directional-shadows), its position is uncertain along the view
ray by four units in the last place of the stored depth: micrometres in the World
viewport's reverse-Z depth, but centimetres tens of metres from a conventional-depth
camera with a centimetre near plane. The cube faces store the receiver's own
surface, so a rebuilt position behind it would shadow the receiver in a pattern that
changes with every pixel and camera pose. Each tap therefore moves the tangent plane
toward the caster by the normal component of that uncertainty, which widens the
comparison by the depth the displacement spans along the texel's ray. Distant
receivers shadow slightly later, and occluders that close to them cast no shadow.
The `[mesh-light-shadows]` regression sweeps sub-pixel poses of an oblique camera 50
and 120 m from an area-lit floor and bounds every pixel by the CPU integral of the
unshadowed emitter. The grid lists a caster's records together, so one lookup serves
a run of them. Occluders nearer than a caster's near distance are ignored: half its
offset in front of one-sided emitters, and its radius when it encloses its members.
The penumbra remains an estimate from one point per caster: the disk is round, the
blockers' heights come from at most nineteen taps of the nearest stored depths,
and occluders nearer the light's plane than about half its radius filter too narrowly. Under a 0.8 m square of 4.4 nits with
blockers 0.22 m and 0.47 m in front of its caster, the
[RT2 area-light fixture](../architecture/renderer-systems.md#partial-area-light-shadows)
measures visibility RMS error 0.063–0.088 against an exact backprojection oracle,
where the earlier filter, clamped to the four-texel gutter, left nearly hard shadows
with RMS error 0.32–0.41. Geometry such as window
glass that the scene draws as opaque also blocks mesh light in the shadow faces.

### Measuring a penumbra across two cube faces

The macOS native CI job runs `tests/sdk_consumer/mesh_shadow/qualify.py`. It imports each
rectangular-emitter scene into a World, saves and reopens it, and renders its authored camera
in the Lit World graph view using its offscreen readback presentation. A standalone executable linked against the installed SDK
renders the same assembled `.luscn`, camera matrix and cooked `rg2_clustered_Default.lurgrt`.
Both use Metal and the default clustered deferred graph staged with tone mapping disabled.
The measurement uses the raw linear export before display conversion. All distances below
are metres. A shadowed pixel divided by the same pixel of the corresponding clear capture
gives normalized direct visibility.

The planar receiver lies at z = 0 and the emitter at z = 2. The square source is
0.48 × 0.48. Rotating the equal-area 0.96 × 0.24 source exchanges its long and short
axes. In every case the radiance is 65, the source faces −Z and the receiver is diffuse.
The 160 × 160 image spans 1.56 m at the planar receiver. Each reported profile averages
five parallel sweeps. The horizontal sweep crosses the +X/−Z cube boundary. The camera
translation advances four pixels on that plane. Moving the camera changes the filter's
pixel rotation while preserving the relative light, blocker and receiver positions.

The physical control projects each rectangular blocker from the receiver onto the emitter
and clips it to the emitter bounds. For two blockers it subtracts their common area once.
A separate 48 × 48 midpoint integration intersects rays with the plates or the rotating
box and weights visible emitter samples by both cosines and inverse squared distance.
The disk control intersects rays at cube texel centres, compares each depth with the
receiver plane, then averages the weighted outcomes. A synthetic two-tap check has one
passing and one failing depth test while comparing their means would pass both.
The single-mean PCSS control uses the same admitted blockers and disk samples, with
one arithmetic mean blocker height. The physical integral uses the authored rectangle.

On an Apple M5, the SDK reported one caster, five drawn faces and zero pending
faces for each World. Its sole caster takes 512-texel faces in the 2048² atlas with a
four-texel gutter. Each emitter fits one planar polygon record with a 0.271 m disk
radius. The square's enclosing radius is 0.339 m and the elongated rectangle's is
0.495 m. The original qualification measurements below predate the compact
search rings. They use five-row mean visibility unless a single probe is identified.
Full light and full shadow controls require normalized visibility
above 0.95 and below 0.05. The gates allow two linear RGBA8 codes between routes,
0.03 RMS visibility error against the per-tap disk model, and 0.06 absolute error
in the mean adjacent-pixel step across the face boundary. The sampled geometric
coverage must also agree with the clipped plate area to within 0.05. The latter includes
RGBA8 rounding and the finite atlas depths.

| Emitter and blocker height | Horizontal raster 10–90% interval | Horizontal geometric 10–90% width | Vertical raster / geometric 10–90% width |
| --- | --- | ---: | ---: |
| Square, z = 0.65 | 1.875–1.973 | 0.185 | 0.087 / 0.185 |
| Square, z = 1 | 1.784–1.983 | 0.384 | 0.181 / 0.384 |
| Long in X, z = 1 | 1.784–1.992 | 0.768 | 0.183 / 0.202 |
| Long in Y, z = 1 | 1.785–1.992 | 0.192 | 0.183 / 0.768 |

The square's exact full-shadow to full-light interval spans 1.864–2.096 at z = 0.65
and 1.740–2.220 at z = 1. The raster transition finishes early at both depths.
The equal-area disk changes little when the elongated source turns 90°. At the
vertical probe for the long-X case, the blocker's other edge clips the emitter too.
The table uses its two-dimensional clipped area.

Across the cube boundary the lower band's mean visibility step is +0.009 for the
square at z = 1, and −0.048 after translating the camera. Registering identical
receiver positions across the images gives a mean absolute change of 0.009 and a
maximum of 0.289. At z = 0.65 the step is +0.507, of which the independent disk
model predicts +0.509. Moving the point-shadow edge by ±0.10 m with the cube seam
fixed moves the steepest rise to x = 1.883 and 2.078. The sparse search can miss
a blocker beyond its point shadow and return fully lit inside the physical
penumbra. That produces a visible step even within one cube face.

At the central overlap probe (x = 1.984875), disjoint half-emitter footprints
cover the entire source. The original raster and disk model both returned fully lit there.
The matched clear radiance was 60/255 on each route. The three blocker pairs gave the following results.

| Projected overlap | Raw shadow code / 255 | Raster visibility | Geometric visibility | Weighted visibility |
| --- | ---: | ---: | ---: | ---: |
| Disjoint | 60/255 | 1.000 | 0.000 | 0.000 |
| Partial | 26/255 | 0.433 | 0.250 | 0.296 |
| Coincident | 42/255 | 0.700 | 0.500 | 0.559 |

Alone, the first blocker gives 1.000 at that probe against a weighted 0.559.
The three second-blocker controls gave 1.000, 0.433 and 0.700 against 0.441,
0.504 and 0.559. The largest overlap error here was a missed occluder.

The current qualification requires visibility below 0.05 at pixel (80, 80)
in `overlap-0` on both Metal routes. At the same pixel, the partially overlapping
and coincident pairs and the single-blocker controls must agree with their weighted
references within 0.15 absolute visibility. This tolerance accounts for estimating
a rectangular source with a finite set of disk samples and for the atlas storing
only the nearest depth in each texel.

For the depth sweep one plate stays at z = 0.80. The outer receiver bands
measure each penumbra. The mixed band near y = −0.28 supplies the partial
probes (weighted physical visibility between 0.02 and 0.98) for the error columns.
Each pair uses the same blocker geometry as its two single-blocker controls.

| Second z | Near-receiver width, raster / geometric | Near-emitter width, raster / geometric | Predicted split probes / partial probes in mixed band | RMS against weighted emitter, raster / single-mean PCSS |
| ---: | ---: | ---: | ---: | ---: |
| 0.88 | 0.124 / 0.256 | 0.151 / 0.302 | 0 / 156 | 0.201 / 0.201 |
| 1.00 | 0.124 / 0.256 | 0.204 / 0.384 | 0 / 163 | 0.201 / 0.201 |
| 1.20 | 0.124 / 0.256 | 0.337 / 0.576 | 16 / 236 | 0.175 / 0.177 |
| 1.45 | 0.314 / 0.274 | 0.944 / 1.012 | 60 / 370 | 0.128 / 0.138 |

Alone, the plate at z = 0.80 gives a raster width of 0.124 and a geometric width
of 0.256. At z = 1.45 the second plate also affects that side of the receiver.
The single-blocker widths on the near-emitter side equal the paired widths shown.
The largest centre-band seam step in this series is +0.525 at z = 0.88, where
both depths still pool into one layer. The independent disk model predicts +0.525.

The rotating closed box has half-extents (0.24, 0.90, 0.14) and centre (0.93, 0, 1).
As it turns about Y, the emitter centre crosses the plane of the box's positive
local-Z face between 41° and 43°. The upper receiver slopes away as z = −0.24y.
The table measures the outward shadow edge separately on each receiver face.
The error change is the largest absolute change in raster visibility between poses
after subtracting the weighted reference change at the same transition probe.

| Box angle | Flat width, raster / weighted | Sloping width, raster / weighted | Largest error change from previous pose |
| ---: | ---: | ---: | ---: |
| 41° | 0.398 / 0.489 | 0.381 / 0.523 | — |
| 43° | 0.352 / 0.548 | 0.396 / 0.580 | 0.616 |
| 45° | 0.337 / 0.606 | 0.442 / 0.638 | 0.682 |
| 47° | 0.317 / 0.655 | 0.421 / 0.702 | 0.606 |
| 49° | 0.362 / 0.675 | 0.501 / 0.712 | 0.615 |

Repeating 45° gives identical raw frames. Across the two rows adjoining the bend,
the raster step exceeds the predicted physical change by up to 0.556 in absolute
visibility, with RMS 0.111–0.135 across the five poses. The static control and
moving samples show a repeatable but pose-sensitive penumbra. Across all 34 Worlds
the routes matched byte for byte. The largest band RMS error against the per-tap
disk model was 0.00595, and the largest mean step difference at the cube boundary
was 0.0102. This bounds the measured step left unexplained by the per-face texel
selection and disk filter at the sampled boundary.

To repeat a capture, supply a fresh output directory and the executables from the macOS
editor build and installed renderer consumer build. Use the Python environment with
NumPy from the CI step.

```sh
build=out/build/macos-clang-development
graph="$build/modules/graphics/renderer/ludus-graphs/ludus_renderer_render_tests/rg2_clustered_Default/rg2_clustered_Default.lurgrt"
out/shadow-analysis/bin/python tests/sdk_consumer/mesh_shadow/qualify.py out/shadow-worlds "$graph" \
  --editor "$build/apps/editor/ludus_editor_tests" --sdk out/renderer-sdk/mesh-shadow/ludus_sdk_mesh_shadow
```

The `mesh-shadow-metal` artifact contains `probes.csv.gz` with the raw scene-linear
values, pixel and world coordinates, visibility, two independent references and the PCSS
control for each route. The artifact also preserves the input Worlds, assembled scenes,
cameras, raw frames and cooked graph. `measurements.json` records the input hashes, GPU, profiles,
edge bounds, errors and static and moving-view comparisons. Omitting both executable
arguments repeats the analysis on the saved captures. The fixture and its physical
comparators follow the cases and primary references collected in
[renderer issue #1435](https://github.com/The-Ludus-Project/Ludus/issues/1435).

### Mesh-light shadow performance

Measured with the `[.raster-mesh-light-benchmark]` editor test on an Apple M5 at
1600 x 1080, with the editor viewport's device budgets. Each build ran five times,
interleaved, on a loaded machine. The test draws every pending face before it times
the frames, and reports the face-drawing frames apart. The table compares the earlier
single 0.5 m, 30-degree clustering with at most 64 casters against the levels above:

| Scene | Unshadowed records, 64 casters | Unshadowed records, levels | Casters | Faces | Face-drawing frames | Frame after faces, 64 casters | Frame after faces, levels |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Staircase2, outside the stair hall | 0 of 13 | 0 | 13 | 65 | 2 | 6.3 ms | 6.8 ms |
| Staircase2, by the stairs | 0 of 13 | 0 | 13 | 65 | 2 | 7.2 ms | 7.0 ms |
| Staircase2, in the corridor | 0 of 13 | 0 | 13 | 65 | 2 | 25.1 ms | 24.8 ms |
| Bathroom, default orbit | 0 of 3,837 | 0 | 32 | 191 | 3, now 8 | 1.2 ms | 1.3 ms |
| Bistro, camera inside the square | 17,474 of 17,571 | 0 | 237 | 1,399 | 6, now 203 | 11.4 ms | 12.3 ms |
| Sponza, inside the atrium | 3,620 of 4,225 | 0 | 83 | 485 | 6, now 130 | 1.9 ms | 2.8 ms |

Staircase2 and Bathroom keep the first level's casters and render identical images, so
their differences are measurement noise. Bistro's string lights and Sponza's
chandeliers are bulbs of outward-facing triangles. The first level needs 2,148 and 538
casters for them and the second 473 and 83, where Sponza stops; Bistro stops at the
third, with 237. Shadowing every Bistro record costs its resolve about 1.9 ms, because each
pixel now evaluates visibility for every caster that reaches it. Bistro's faces submit
748 million triangles in all, about half a million each. Drawing 64 of them in one
frame took up to 0.8 s, whereas the triangle budget spreads them over 203 frames that
averaged 27 ms on the loaded machine. With the gain of the mesh-light resolve raised
64 times so that the lights dominate, 2.2% of Bistro's pixels darken by more than
eight steps against an unshadowed resolve (0.5% with 64 casters). Sponza's bulbs emit
too little to change its eight-bit image.

Storing linear depth leaves the casters, faces and face-drawing frames unchanged.
Measured with the same benchmark at the default framing of each World, the develop
baseline and the linear-depth build ran interleaved (old, new, new, old) on the loaded
machine:

| Scene | Runs per build | Frame after faces, conventional depth (median of runs, fastest) | Frame after faces, linear depth (median of runs, fastest) |
| --- | ---: | --- | --- |
| Staircase2 | 16 | 4.7 ms, 4.1 ms | 5.0 ms, 4.3 ms |
| Sponza | 16 | 9.1 ms, 5.1 ms | 9.5 ms, 5.9 ms |
| Bistro | 6 | 7.9 ms, 6.3 ms | 7.2 ms, 5.2 ms |

The differences lie within the run-to-run spread, which reached 16.7 ms for Sponza.
Receivers whose occluders were hidden inside the old near plane now find blockers and
run the nine-tap filter, which can add a little resolve time where nearby occluders
are common.

The light-disk filter reads up to thirteen search taps per caster and, where it finds
blockers, twelve filter taps, or 24 across two layers, instead of five and nine. It
was timed against the gutter-clamped filter in one process: both packages prepared
the same World on one device, and twelve blocks of 20 frames alternated between them,
so GPU clock changes affect both alike. The table gives the median of the block
medians and of the per-block differences, on the loaded M5 with the
`macos-clang-debug` editor tests at 1600 x 1080. The inside views use the navigation
state `{"yaw": 35, "pitch": 8, "zoom": 0.12}`.

| Scene and view | Gutter-clamped filter | Light-disk filter | Difference |
| --- | ---: | ---: | ---: |
| Staircase2, default framing | 2.87 ms | 5.39 ms | +2.44 ms |
| Sponza, default framing | 4.84 ms | 5.77 ms | +0.55 ms |
| Bistro, default framing | 4.44 ms | 5.13 ms | +0.46 ms |
| Staircase2, inside | 80.8 ms | 121.2 ms | +40.9 ms |
| Sponza, inside | 25.8 ms | 29.1 ms | +3.7 ms |
| Bistro, inside | 29.7 ms | 36.9 ms | +7.6 ms |

Staircase2's large emitters light every receiver near them through thirteen casters,
and most of its receivers find blockers. Per-pixel tap rotation costs no more than a
fixed pattern there: the extra time is the taps themselves, about a third in the search
and two thirds in the filter.
