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
2. [Change the mask to the single slit](#build-single-and-double-slits-in-the-viewport),
   keeping the detector and source.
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

## Build single and double slits in the viewport

**Proposed in [#4213](https://github.com/The-Ludus-Project/Ludus/issues/4213).**
Use the [analytic control scenes](scene-source-format.md#analytic-diffraction-controls)
to compare equivalent constructions. The existing [Aperture Slit preset](../development/editor-workspace.md#apertures)
builds a finite mesh. The unbounded strips, Boolean and array controls here
are proposed additions. Use [planar CSG](rendering-algorithms.md#planar-csg-for-slit-screens)
when the dimensions of the openings should drive the experiment.

### Set up the bench once

In a new project create a World, place the inspection camera and add one
coherent point source at (0, 0, 0.5) m with a 5 mm wavelength. Place a
passive measurement plane at (0, 0, −1) m facing +Z. Set a 0.8 m square
window with 121 × 121 centre samples. Use the same measurement graph and
thin absorbing screen law for all comparisons. Keep the screen at z = 0
with horizontal X across the slits and vertical Y along them. Orbit the
camera to work on the screen without changing the measurement.

### Start with one opening

1. **Two independent edges.** Place an analytic half-plane at the origin.
   Move its edge to x = −25 mm and cover the negative X side. Duplicate it,
   move the copy to x = +25 mm and flip its covered side to positive X.
   Look for clear space between the two arrows into opaque material.
   Save as **Single slit — two edges**. This is the simplest control and
   lets you animate either edge independently.
2. **One editable width.** In a separate copy, replace both half-planes
   with one analytic plane named **Screen**. Choose **Add Modifier →
   Boolean → Difference → Create Operand → Infinite Strip**. Draw across
   the screen to set the width, centre the strip and enter **50 mm**.
   The strip is a cutter. Only the evaluated screen blocks light.
3. Choose **Edit Operands**. Drag the centre to translate the opening
   across the screen. Drag either width handle in **Symmetric** mode to
   keep the centre fixed, or use **Independent** to keep the other edge
   fixed. Watch the dimension label and refine it numerically. Rotate the
   common strip frame in the plane or move the whole screen in the World.
   Guide ends are only drawing aids. Keep the line pickable edge-on.
4. Restore the control dimensions. Switch to **Evaluated Geometry →
   Inspect Boundaries**. Check two unbounded lines and the same direct
   opening and detector row as the two-edge version. Disable the difference
   to see an uncut opaque plane with zero boundaries. Undo and save.

### Repeat the opening for a double slit

Select the **strip operand** in the single-cut version. Set its width to
**40 mm**, add **Linear Array**, choose **Across slit** (local X), enable
**Centred**, set **Count** to **2** and **Centre spacing** to **200 mm**.
The array repeats the cutter before subtraction. Repeating the whole
screen would produce different blockers.

```text
Screen  ·  Difference
├── Plane
└── Linear Array  ·  union of 2 copies, 200 mm pitch
    └── Infinite Strip  ·  width 40 mm

screen x (mm)     −120    −80               +80    +120
opaque ━━━━━━━━━━━━━┥ open ┝━━━━ opaque ━━━━━┥ open ┝━━━━━━━━━━━━ opaque
occupied side       ←      →                 ←      →
```

The centres are at ±100 mm. **Gap** should read **160 mm**. Select the
central strip in the evaluated view and highlight both of its boundaries.
Click a boundary to locate the generating copy and handle. Save, reopen
and compare the four positions and signs with the
[construction controls](scene-source-format.md#equivalent-slit-constructions).

For independent widths, subtract the union of two separate strips at those
centres. As a third check, build the opaque regions directly with two
exterior half-planes and a centred 160 mm opaque strip. Keep only the chosen
construction active. Four independent opaque half-planes close the openings.

### Animate, inspect and recover

- Change **Count** to 1, 2 and then 3 with the pitch fixed. Expect 2, 4
  and 6 lines for disjoint openings. Count 1 retains the current 40 mm
  width. Set it back to 50 mm to reproduce the single-slit control.
- Animate width or spacing, then spin the screen as a unit. In **World
  Data** select the evaluated screen by a project tag such as
  `DiffractionGeometry`. Choose **Evaluated Geometry → Enumerate Boundaries
  → Infinite Lines** and map origin, tangent and occupied direction to the
  existing line record. Compare matching entities (one) with active records
  (two per opening). Pick a row to highlight its line. Filtering a row out
  of diffraction must leave the direct shadow unchanged.
- Try a 40 mm pitch with 40 mm cuts in **Strict slits**. Show which two
  copies touch and offer **Increase centre spacing** or **Reduce width**
  with numeric entry. Preserve the last accepted view and label its revision.
  In general Boolean mode inspect the merged opening instead. Undo and
  check that the repair clears the message.
- Compare the same physical detector row before and after save/reopen.
  Check motion with a delayed upload and a second view. A camera resize
  must leave samples fixed. Changing the opening must reset the affected
  accumulation. Use the [bench comparison](#compare-utd-experiments) to
  separate direct visibility from coherent power.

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
