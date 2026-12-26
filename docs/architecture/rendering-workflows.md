# Rendering research and authoring in the Ludus Editor

**Proposed Editor workflows** · [Design and implementation issues](https://github.com/The-Ludus-Project/Ludus/issues/3693)

A geometry author adds a sphere. A transport researcher wants to rerun an
unchanged tracer on it. A technical artist wants to know why its reflection
vanished. All three should be able to select the same object, follow the
same graph connection and inspect the implementation that produced the
displayed frame.

This page defines that collaboration. **Today** links to delivered controls.
**Proposed** describes the additions to qualify, including the Algorithm
Library and Experiment Editor. The [composition design](rendering-algorithms.md)
owns resolution and [scene queries](shared-scene-shader-contract.md#mixed-geometry-queries-proposed-v2)
own mixed intersections. A persona describes a task. People can move between
tasks without changing projects, permissions or editing modes.

## Start with a control

**Today.** Save a World and choose a graph configuration and output. Use
[Open Source and Shader API](../development/render-graph-authoring.md#edit-shader-sources-inside-ludus)
to inspect the selected program. [Validate or build the draft](../development/render-graph-authoring.md#validate-build-and-cook-a-draft)
without replacing the saved sources. Save and preview the intended version
before [comparing graph outputs](../development/editor-workspace.md#compare-several-render-graphs).
Keep the baseline, camera and original result.

**Proposed.** Open a second configuration for a single change. From a graph
node, inspect what it consumes, what implementation is bound and which other
configurations share it. From an object, inspect its participation in each
role. From a saved result, return to the exact configuration and source
revision or read the frozen evidence if the source is unavailable.

Use two small projects for acceptance. In the mixed room a mesh mirror faces
an analytic sphere and a moving bounded signed distance field (SDF). A
separate optical bench has a source, a screen, a detector and an ordinary
mesh blocker. Keep these fixtures separate so that a change in the transport
model cannot be mistaken for an acceleration speedup.

## Compare UTD experiments

**Proposed workflow for [the optical bench](rendering-algorithms.md#reusable-utd-test-bench).**
Use the [analytic controls](scene-source-format.md#analytic-diffraction-controls)
as the first saved experiments. Keep a single measurement graph open.

1. Open the knife-edge World. Inspect the point source, mask and detector
   entities. Build the graph and record one detector row in metres before
   tone mapping. Save and reopen. Orbit the inspection camera and resize
   the viewport. Neither action should move a sample or change its value.
2. Change the mask to the single slit, keeping the detector and source.
   Verify two oriented boundaries and the direct visibility strip. Move
   just one boundary and undo. In the double slit, select the middle strip
   and inspect both of its edges. The centre must reject the direct path.
3. Hold the screen fixed. Change the detector resolution, footprint and
   response one at a time. Compare the same physical region, using area
   weights when grids differ. Changing the detector frame moves the
   experiment. Changing the camera only changes the view.
4. Hold the World fixed. Switch from the sensor reference to a supported
   edge sampler. Compare raw sensor values with the same boundary law
   and units. Check that disabling one required provider names the affected
   object, role and compatible repair in the graph. Restore it and verify
   that the new measurement starts without old accumulation.

The first review needs reproducible saved inputs and numerical results.
[Detector sweeps](https://github.com/The-Ludus-Project/Ludus/issues/3700)
and [specialized optical sampling](https://github.com/The-Ludus-Project/Ludus/issues/3690)
can build on those controls separately.

## Send tagged knife edges to LUSL

**Proposed Editor journey for [#4201](https://github.com/The-Ludus-Project/Ludus/issues/4201).**
The goal is to turn a knife into a slit by duplicating and moving a World
entity, keeping the shader and its bindings unchanged. The Editor already
[creates shared headers](../development/render-graph-authoring.md#create-a-shared-shader-file)
and [reflects buffer records](../development/render-graph-authoring.md#size-an-ordered-buffer-from-a-shader-struct).
The tag creation, World Data controls, passive plane binding and active-count
access below are design targets. Track [half-plane support](https://github.com/The-Ludus-Project/Ludus/issues/3689)
and the [World Data delivery plan](render-graph-authoring.md#world-data-delivery)
separately. This example uses one record per half-plane.

### Place the experiment in the viewport

1. Choose **Project → New Project**, create a native project, then **World →
   New World**. Save as `KnifeEdge`. Place a main camera where you can see
   the experiment. It controls inspection only.
2. Place one isotropic point light at (0, 0, 0.5) m. Use a single coherent
   source with 5 mm wavelength and zero initial phase. Start with relative
   power. The [bench convention](rendering-algorithms.md#what-the-world-owns)
   resolves the wavelength once.
3. Place an analytic plane named `Sensor`. Drag and rotate it using the
   viewport handles. Refine its centre to (0, 0, −1) m with local X and Y
   along the World axes and the front facing the source. Use it only as a
   measurement frame. Bind a 0.8 m square window with 121 × 121 centre
   samples in the measurement settings. A grid and resize handles show the
   finite window on the infinite plane. No special sensor component is required.
4. Place an analytic half-plane named `Knife` through the origin, facing +Z.
   Drag the edge and rotate the plane. Show the line, front normal and a
   shaded occupied side even when the surface is selected edge-on. **Flip
   Covered Side** switches the occupied region independently of the front.
   The screen blocks rays. Its editor outline never bounds the physical line.
   Return to local +Y along the edge and local +X covered for the packing test.
5. In **Project → Components → New Tag Component**, create `Optics.KnifeEdge`
   with no fields. Select `Knife`, choose **Add Component → Optics → KnifeEdge**
   and save. Only the project assigns meaning to the tag.

### Declare and pack just three fields

Create a render graph named `UTD` and add a scene compute pass named
`Measure`. In Code choose **Source → New Shared Shader File** and save
`main_shaders/knife_edge.luslh` in the graph package.

```c
#pragma once

struct KnifeEdgeData
{
    float32x3 OriginWorld;
    float32x3 DirectionWorld;
    float32x3 CoveredDirectionWorld;
};
```

Choose **Rendering → World Data → New** and name the resource `KnifeEdges`.
From the canvas, **Add Node → World Data → New** opens the same document.

| Tab | Action | Check before applying |
| --- | --- | --- |
| Selection | Match enabled analytic half-planes carrying `Optics.KnifeEdge`. | One match. **Locate** and **Highlight** identify `Knife`. Remove only the tag predicate to select all eligible half-planes. |
| Extraction | Keep **Read Component**, world space and all elements. | One half-plane yields one element. The [extraction pipeline](render-graph-authoring.md#world-data-extraction-pipeline) can also enumerate multiple elements before mapping. |
| Output Layout | Choose **Array → From shader struct**, the shared header and `KnifeEdgeData`. Choose automatic storage and a maximum of 16 records for this experiment. | Inspect reflected field offsets, stride, active bytes and capacity. The tag occupies no record bytes. |
| Mapping | Choose **Field Mapping**. Drag the three sources below or review **Auto Map**. | Every destination has one compatible source. Locate and fix missing or ambiguous rows here. |
| Scheduling | Keep **World**, **Inputs Changed**, automatic dependencies. | Check membership and resolved transforms, including parents. The inspection camera should be absent. |

| Destination | Source on the analytic half-plane | Expected first record |
| --- | --- | --- |
| `OriginWorld` | World position of the local edge origin, metres | (0, 0, 0) |
| `DirectionWorld` | Unit tangent along local +Y | (0, 1, 0) |
| `CoveredDirectionWorld` | Unit in-plane direction into the occupied side | (1, 0, 0) |

Open **Preview Records**. Rotate the knife +90° about World Z. Expect
(−1, 0, 0) for the tangent and (0, 1, 0) for the covered direction.
Undo, **Apply** and **Save**. Compare the draft preview with the version
actually bound to the render. The inspector identifies the source entity,
changed fields, last update reason, bytes transferred and pending work.

### Read the array and test motion

Drag `KnifeEdges` to the canvas. Connect its array output to a read-only
`knifeEdges` port on `Measure`. The connection carries its populated count.
Bind `Source` and `Sensor` as exactly-one inputs by picking the light and
plane in this World's graph configuration. Keep the visibility scene separate.
Use **Shader API → Add Buffer Access** if the callback lacks the generated
`MeasureResources resources` parameter and `graph_resources.luslh` include.
For a first check, route the pass
colour to the display and use this proposed LUSL callback body.

```c
uint32 count = resources.KnifeEdges.GetActiveCount();
if (count == 0)
{
    return float32x3(0.0);
}
KnifeEdgeData edge = resources.KnifeEdges.Load(0);
return edge.CoveredDirectionWorld * 0.5 + 0.5;
```

**Compile Shaders**. Check the raw colour (1, 0.5, 0.5) before display
conversion. Repeat the rotation and expect (0.5, 1, 0.5). Removing the tag
turns the diagnostic black. Undo both edits, save and reopen. If the count is
zero, inspect **Selection**. If the direction is wrong, inspect **Mapping**
and the World axes before debugging diffraction.

Replace the diagnostic with the [bench estimator](rendering-algorithms.md#reusable-utd-test-bench).
Launch one work item per physical sample. Iterate `Load(i)` for all
`i < GetActiveCount()`. [GetCount](../development/render-graph-authoring.md#access-an-ordered-buffer-by-port-name)
still reports capacity. Resolve each record's owner for endpoint visibility.
Sum the direct field once and the admitted complex edge fields before
squaring. A zero count removes edge contributions only. An untagged screen
still blocks rays. Mark this deliberate omission in the measurement.

- **Match the control.** Cover negative X for the
  [knife control](scene-source-format.md#analytic-diffraction-controls).
  Move and spin the knife, move its parent, pause, then translate and rotate
  the sensor. Inspect a row's positions, complex fields, relative power and
  status. Orbit the camera and resize the viewport without moving any samples.
- **Make a slit.** Restore the original source and sensor poses and remove
  any animation. Put the left edge at x = −0.025 m covering negative X.
  Duplicate it at x = +0.025 m and cover positive X. Verify two records,
  an open centre and direct light for −0.075 m < x < +0.075 m on the original
  detector. Undo and redo. Removing one tag must leave the direct opening
  unchanged. Keep the [double-slit mask](rendering-algorithms.md#one-screen-answers-two-questions)
  separate because its opaque centre has two boundaries.
- **Check synchronization.** Move both knife and sensor while delaying one
  upload. Follow the [snapshot rules](render-graph-authoring.md#publish-a-consistent-render)
  in two views and a frozen capture. Compare the saved and reopened graph
  with a clean installed project using identical inputs.

## Workflows by contributor

### Visibility and scene optimization

**Today.** Select a compute pass and use
[Invocation → Ray traversal](../development/render-graph-authoring.md#reuse-ray-callbacks-in-compute-pipelines)
to compare TriangleLoop and ComputeBvh. Record [CPU and GPU profiling](../development/editor-workspace.md#recording-cpu-and-gpu-profiling).

**Proposed.** Replace only the camera candidate selection in the preparation
subgraph. Color the viewport by retained candidates or traversal visits.
Pick a discrepant pixel to see the rejected instance, bounds, view and
decision. Move the blocker behind the camera. Its primary work can disappear
while its shadow remains. Hand the integrator owner the full-scan comparison,
false negatives, peak memory and total frame cost including build and refit.

### Geometry

**Today.** [Add an aperture slit](../development/editor-workspace.md#apertures)
and change its opening. This produces finite mesh geometry. For exact spheres
and unbounded planes, [place analytic surfaces](../development/editor-workspace.md#place-analytic-surfaces)
and click one to read its normal, distance and source identity. A
[Custom traversal](../development/render-graph-authoring.md#bind-triangle-query-providers)
still returns only World triangles.

**Proposed.** Register a bounded field of your own, declare
bounds and implement intersection, occlusion and reconstruction. Add the
object to the World and inspect its hits in the same way.
Check two transformed instances and force a failed
march. A failure must remain visible. Publish the provider with a supported
role list. A field without sharp features can still block light.

### Light transport

**Today.** Open a [compute ray graph](../development/render-graph-authoring.md#use-the-compute-ray-tracing-template),
edit its shading program and [capture ray paths](../development/render-graph-authoring.md#capture-ray-paths-for-inspection)
for a pixel. Select a sample and bounce to inspect the graph's recorded
estimator terms, probabilities, weights and termination. The details identify
the manifest program, expanded pass and frozen revision.

**Proposed.** Bind the same path estimator to ray-only and hybrid primary
visibility and jump directly to the responsible call. Vary one sampling strategy and explain any changed
weight. Keep direct and indirect contributions in the same estimator.
Deliver the estimator with a reproducible path and raw linear comparison.

### Wave optics

**Today.** Use the [RGB and Wave modes](../development/render-graph-authoring.md#switch-between-rgb-and-wave-rendering)
on the finite slit. [Wave power](../development/editor-workspace.md#measure-wave-power-around-a-pec-screen)
is a separate CPU conducting-screen diagnostic with its own assumptions.

**Proposed.** On the bench, swap only the optical connection. Inspect the
straight path, admitted boundaries and both legs of a diffracted path.
Plot real and imaginary field, phase and relative power along the same
detector row. Move the mesh blocker into one leg and inspect the rejected
term. Give the sensor researcher the complex field, wavelength, boundary
condition, phase convention and coherence groups before display conversion.

### Materials

**Today.** [Check scattering on two boards](../development/editor-workspace.md#check-scattering-on-two-boards)
from World Lists → Materials. Inspect the applied CPU response, sampling
density and assignment scope and copy the numerical controls with the
material revision. The guide lists the supported reflective models and
distinguishes the raster approximation.

**Proposed.** Navigate from the slot to an implementation, inspect computed
parameter programs and label missing optical responses per consumer.

### Sampling and estimation

**Today.** Compare light, BSDF and combined outputs in the
[MIS template](../development/render-graph-authoring.md#compare-light-and-bsdf-sampling-with-mis).
Inspect the [slice proposal](../development/render-graph-authoring.md#sample-a-directional-luminaire-with-slice-sampling)
for a directional panel.

**Proposed.** Select the proposal role, outcome and probability measure.
Bind a compatible mapping and inspect a seed, roots, branch probabilities,
Jacobian and replayed density. Distinguish a null draw from solver failure.
A missing wedge mapping should identify that operation alone. Return the
proposal and its evaluator together with support, bias, variance and cost
against a full-support baseline. Preserve interference within each sampled
connection on the optical bench.

### Sensors and measurement

**Today.** [Capture a graph output](../development/editor-workspace.md#capture-the-render-graph)
or [export solver fields](../development/editor-workspace.md#export-fields-from-a-wave-solver)
where supported.

**Proposed.** Place a virtual planar detector, choose axes, window in metres,
resolution, footprint and response. Move the inspection camera without
moving the detector. Compare a point measurement with area integration
under a uniform field, then halve the pixel spacing at fixed extent. Report
the measured quantity, units, normalization, coordinate frame and sample
positions. Refuse to combine relative power with camera radiance without
a defined response and conversion.

### Reconstruction

**Today.** Compare a raw accumulated output with a supported
[Denoise route](../development/render-graph-authoring.md#denoise-ray-output-with-oidn),
[replay one frozen raw input through two reconstruction routes](../development/editor-workspace.md#replay-one-raw-input-through-two-reconstruction-routes)
in Capture images → **Reconstruction comparison** (with synchronized pixel
inspection across input, output and residual, SHA-256 source-byte verification,
separate timing and memory readouts, declared history-input validation with cut
and resize resets, and offline save/reopen of `.lurecon.json` processing chains),
or exercise a [spatial upscale](../development/render-graph-authoring.md#upscaling-presets).

**Proposed.** Extend frozen-input reconstruction with auxiliary albedo/normal
guide ports and native GPU temporal reprojection providers once those engine
inputs are delivered. Keep the raw baseline immutable and separate from
reference transport parity. The cubic upscale benchmark in
[#1436](https://github.com/The-Ludus-Project/Ludus/issues/1436) remains
separate.

### Rendering engineer and technical director

**Today.** [Compose subgraphs](../development/render-graph-authoring.md#create-a-subgraph-without-leaving-the-editor)
and inspect the [Execution Plan and Resources](../development/render-graph-authoring.md#inspect-the-execution-plan-on-the-canvas).

**Proposed.** Bind providers for each supported target configuration.
Follow a logical role through nested calls to a prepared provider. Inspect
coverage, duplicate ownership, budget, resource lifetime and why a pass
ran or was skipped. Remove an occlusion provider and verify that the
diagnostic names the affected object. Repair the binding and cook the
selected configuration. Hand the applied plan and limits to the SDK consumer.

### Technical artist

**Today.** Use [World Lists → Materials](../development/editor-workspace.md#browse-a-worlds-material-resources)
to find shared assignments and [World features](../development/render-graph-authoring.md#world-features)
to understand a preview limitation. Right-click an object and choose
[Show Render Participation](../development/render-graph-authoring.md#see-how-one-object-takes-part)
to follow its primary, shadow and reflection participation into the graph and
back. The panel separates an intentionally excluded object, an approximation, a
culled primary and an unsupported role, and repairs the Scene's declaration
without shader edits.

**Proposed.** Preview the scope of a shared material change. Choose a
compatible published route. Send the engineer the object identity and failing
role from the panel.

### Rendering scientist and benchmark owner

**Today.** In Capture images add graph outputs, choose a baseline, freeze
the World and camera, [save and replay bounded rendering experiments](../development/editor-workspace.md#save-and-replay-bounded-rendering-experiments)
with reusable `.luexperiment.json` recipes, multi-pose sweeps, cancellation and
single-row replay, and [reopen the comparison](../development/editor-workspace.md#reopen-a-saved-graph-comparison)
from its saved manifest without rebuilding.

**Proposed.** Extend experiment recipes with planar optical detectors and
parameter sweeps from [#3700](https://github.com/The-Ludus-Project/Ludus/issues/3700).

## Algorithm Library

**Available for scene ray query slots**
([#3695](https://github.com/The-Ludus-Project/Ludus/issues/3695)): inspect, bind,
copy, repair and share providers of a `SceneTraversal` slot from the canvas,
Details, Code or a tool window. See
[Use the Algorithm Library](../development/render-graph-authoring.md#use-the-algorithm-library).
**Proposed:** other operations, adapters and browsing without a pass.

The Library is a searchable view of the project package and
installed SDK. Start at a selected graph slot or browse by operation.
Offer compatible choices first. Keep rejected choices discoverable with
the missing interface, role, resource or target requirement and the shortest
dependency path to it.

1. **Inspect.** Show package, stable implementation ID, source revision,
   consumers, declared capabilities, result measure, stage, target limits,
   fixture and evidence. Distinguish declared support, successful compilation
   and measured qualification for the selected backend.
2. **Create or bind.** Reference an existing implementation or create a
   project-owned draft from an example. Keep installed sources read-only.
   Show affected callers before editing a shared definition. A new adapter
   fills the missing operation. Incomplete implementations remain drafts.
3. **Validate.** Use the same compiler and finite provider inventory as the
   CLI. Follow a diagnostic to the slot, program and source line. Reject
   ambiguous bindings, unsupported effects and wrong measures. Preserve the
   draft and the last drawable generation.
4. **Share.** Save, cook and consciously select the new revision in another
   configuration. Verify the same binding after reopening and from an
   installed SDK. Publication here means a reusable project asset. It
   requires no remote registry and never rewrites other projects.

Graph operations share one document history across canvas, Properties and
Code. Every graph action has a canvas path with Properties hidden. Keep
rejection and repair in the initiating surface, including modal Details.
Cancel a destructive repair without altering the draft. A confirmed repair
is one undoable edit. Use the existing [Editor ownership and publication
rules](editor-architecture.md#asynchronous-work-and-publication).

## Inspection and recovery

Extend the existing inspectors. Preserve the selected World instance,
nested graph caller, role, implementation and sample when navigating
between tools. Show which of the following a value describes.

| Evidence | Owner and identity | Example recovery |
| --- | --- | --- |
| Draft validation | Document revision, root configuration and target | Jump to the missing binding. Mark a result stale after further editing. |
| Drawing plan | Accepted generation, view, role and source identity | Show the provider that drew the current frame while a replacement is pending. |
| Attempted replacement | Candidate generation and failure path | Explain why activation failed. Repair and retry without clearing the previous view. |
| Captured sample | Frozen generation, pass, pixel or detector cell, sample and event | Replay the recorded selection. Label unavailable or truncated data. Never navigate silently to unrelated current code. |

Detailed recording is opt-in and bounded. Report capacity and captured count.
Selecting a debug output can keep an otherwise unused pass alive. Identify
that change and exclude instrumentation from baseline timings. A passive
inspector must not alter accumulation or sampling order.

## Experiment Editor

The [bounded rendering experiment workflow](../development/editor-workspace.md#save-and-replay-bounded-rendering-experiments)
extends the [capture workflow](render-graph-frame-capture.md) with a reusable
`.luexperiment.json` recipe separate from each immutable result set. A saved
comparison remains readable without a build or the original GPU. Planar
detector sweeps remain proposed for [#3700](https://github.com/The-Ludus-Project/Ludus/issues/3700).

| Recipe | Frozen result |
| --- | --- |
| World, camera or detector, frame or motion sequence | Resolved asset revisions, transforms, sensor frame, extent and units |
| Baseline and candidates by graph, configuration and output | Cooked identities, active providers, profile, device, driver and tool versions |
| Explicit finite values to vary and fixed controls | Actual values, seeds, sample counts, warm-up, time and memory by row |
| Comparison space, metric, tolerance and repetition policy | Raw artifacts, summary, differences and complete, failed, skipped or cancelled status |

Example first run. Freeze the mixed room. Compare a full scan and the
candidate selector at three saved camera poses using identical per-pose
sample addresses. Show six rows before launching. Inspect the first
incorrect primitive and compare end-to-end time only for equivalent results.
For stochastic estimator trials use independent repeats and report uncertainty.
For the optical bench, vary slit width at fixed wavelength and inspect the
same physical detector coordinate across resolutions.

Validate work and storage bounds before dispatch. Reject incompatible
units or sample footprints unless an explicit conversion exists. Never
silently replace a baseline. Run through isolated capture producers.
Cancelling stops new rows and retains completed artifacts and outstanding
statuses. An edited World cannot change a running trial. Rerunning a row
creates a new result linked to its inputs. Mark changed inputs and
unavailable devices explicitly. Preserve older comparison manifests.

## First end-to-end review

| Exercise | Evidence to keep |
| --- | --- |
| Bind two triangle traversals from the Library, break one binding and repair it on the canvas. | Full IDs, dependency path, undo and redo, saved source, retained frame on failure and matching installed selection. |
| Move the field behind the camera, delete it, then insert it again. | Primary work drops while the shadow remains. Empty work clears defined outputs. Reinsertion restores coverage without compiling a new shader. |
| Replace a material on one board, inspect a path and compare reconstructed and raw views. | Caller scope, probability and lobe at the selected event, unchanged raw buffer and explicit approximation labels. |
| Swap optical connections and orbit the inspection camera. | Stable detector samples, visible blocker attribution, documented coherence and a rejected incompatible unit conversion. |
| Cancel a sweep, reopen its evidence, change one input and rerun a row. | Complete and incomplete rows remain distinct. The previous result stays readable and the changed revision is visible. |

Run each delivered route with the shared controls, keyboard navigation
and Properties hidden for graph edits. Test controller and host input-method
behavior where applicable. Qualify the actual interactive World viewport for
navigation and live replacement. Use saved captures for numerical comparisons.
Follow the [delivery and evidence contract](rendering-algorithms.md#delivery-and-evidence)
for paired reference implementations and hardware coverage.
