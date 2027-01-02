# Check scene support and diagnose pixels

Find what a graph does not render, which objects take part, and why a pixel failed.
See [Save, validate and build render graphs](render-graph-authoring.md) for other render graph tasks.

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
[no edge model of a field exists](render-graph-scene-shaders.md#keep-shadows-when-edges-are-missing). A Scene node can state which classes it supplies to each role:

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
| Traversal | The traversal could not finish, such as a full BVH stack or a [distance field](render-graph-scene-shaders.md#trace-bounded-distance-fields) march that used up its steps. |
| Random stream exhausted, invalid argument, light sample | A scene function rejected its input or ran out of random dimensions. |
| Invalid radiance | A sample returned non-finite or negative radiance. |
| Interface version | The graph's ray shader package was compiled for another scene interface or scene kernel version than the renderer packs, so its copy of the material evaluator is stale. Rebuild the graph. |
| Storage capacity | A graph storage buffer, such as hit records or reservoirs, has fewer entries than the pixels that use it. |
| Stored record | A pass read a hit record, reservoir or visibility-buffer texel that an earlier pass did not write for this pixel, frame or scene. |
| Hit record | A scene query v2 record or an [`EdgeHit`](wave-optics-rendering.md#test-visibility-at-a-diffraction-point) is stale, edited or malformed. |
| Scene data | A scene lookup returned an invalid triangle, surface or material, or a [distance field](render-graph-scene-shaders.md#trace-bounded-distance-fields) has no normal at the hit. |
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
