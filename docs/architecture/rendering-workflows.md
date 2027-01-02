# Rendering research and authoring in the Ludus Editor

[Initial workflows #3693](https://github.com/The-Ludus-Project/Ludus/issues/3693) · [Proposed Stage 2 exercise](#follow-a-stage-2-binding-from-the-world-to-lusl)

A geometry author adds a sphere. A transport researcher wants to rerun an
unchanged tracer on it. A technical artist wants to know why its reflection
vanished. All three should be able to select the same object, follow the
same graph connection and inspect the implementation that produced the
displayed frame.

This page defines that collaboration. **Today** links to delivered controls.
**Proposed** describes additions beyond the delivered controls.
The [composition design](rendering-algorithms.md)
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
as the first saved experiments: the
[knife-edge, single-slit and double-slit Worlds](../development/editor-workspace.md#measure-the-shipped-knife-edge-and-slit)
ship with the engine. Keep a single measurement graph open.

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

## Send tagged knife edges to LUSL

The native Editor and the [installed SDK example](#reproduce-the-knife-in-an-installed-project)
use the same LUSL graph and the same three-vector record. Start with one
tagged half-plane. Duplicate it to make a slit without changing the graph.
The [Virtual detector controls](../development/editor-workspace.md#measure-the-shipped-knife-edge-and-slit)
remain available independently. They include every edge.

For a runnable graph, run the following from a checkout with Python 3.10 or
later, replacing `metal` with `spirv` on Vulkan.

```sh
python3 tests/sdk_consumer/external_inputs/prepare.py out/optics metal
```

Copy the generated `out/optics-knife` directory to `graphs/UTD` in the
project and open its `main.lurender.json`. The sibling `out/optics` directory
contains the direction diagnostic. Each graph uses a named `Main/edges`
input. Mappings belong to a graph, so apply them in each graph you use.

### Place the experiment in the viewport

1. Choose **Project → New Project**, create a native project, then **World →
   New World**. Save as `KnifeEdge`. Place a main camera where you can see
   the experiment. It controls inspection only.
2. Place one isotropic point light at (0, 0, 0.5) m. Use a single coherent
   source with 5 mm wavelength and zero initial phase. Start with relative
   power. The [bench convention](rendering-algorithms.md#what-the-world-owns)
   resolves the wavelength once.
3. Place a **Virtual Detector** named `Sensor`. Drag and rotate it using the
   viewport handles. Refine its centre to (0, 0, −1) m with local X and Y
   along the World axes and the front facing the source. Use it only as a
   measurement frame. Bind a 0.8 m square window with 121 × 121 centre
   samples in the measurement settings. The outline shows the finite window
   on the infinite plane. Set **Footprint samples** to 1 in **Properties**.
4. Place an analytic half-plane named `Knife` through the origin, facing +Z.
   Drag the edge and rotate the plane. Show the line, front normal and a
   hatched occupied side even when the surface is selected edge-on. **Flip
   Covered Side** switches the occupied region independently of the front.
   The screen blocks rays. Its editor outline never bounds the physical line.
   Return to local +Y along the edge and local +X covered for the packing test.
5. In **Project → Components → New Tag Component**, create `Optics.KnifeEdge`
   with no fields. Select `Knife`, choose **Add Component → Optics → KnifeEdge**
   and save. Only the project assigns meaning to the tag.

### Declare and pack just three fields

The example includes this record in `main_shaders/records.luslh`. For a
new package, use **Source → New Shared Shader File** in Code to create it.

```c
#pragma once

struct KnifeEdgeData
{
    float32x3 OriginWorld;
    float32x3 DirectionWorld;
    float32x3 CoveredDirectionWorld;
};
```

Right-click the **edges** Buffer on the graph canvas and choose **Map World Data**.
Name the declaration `KnifeEdges`. The [World Data window](../development/render-graph-world-data.md#map-world-fields-in-the-editor)
also creates inputs for new graphs.

| Tab | Action | Check before applying |
| --- | --- | --- |
| Selection | Match enabled analytic half-planes carrying `Optics.KnifeEdge`. | One match. **Locate** and **Highlight All** identify `Knife`. Remove only the tag predicate to select all eligible half-planes. |
| Extraction | Keep **Read Component**, world space and all elements. | One half-plane yields one element. The [extraction pipeline](render-graph-authoring.md#world-data-extraction-pipeline) can also enumerate multiple elements before mapping. |
| Output Layout | Choose `KnifeEdgeData` from the shared header under **Array of** and set **Capacity** to 4 for this experiment. | Inspect reflected field offsets, stride, active bytes and capacity. The tag occupies no record bytes. |
| Mapping | Drag the three sources below or review **Auto Map…**. | Every destination has one compatible source. Locate and fix missing or ambiguous rows here. |
| Scheduling | Keep **World**, **Inputs Changed**, automatic dependencies. | Check membership and resolved transforms, including parents. The inspection camera should be absent. |

| Destination | Source on the analytic half-plane | Expected first record |
| --- | --- | --- |
| `OriginWorld` | World position of the local edge origin, metres | (0, 0, 0) |
| `DirectionWorld` | Unit tangent along local +Y | (0, 1, 0) |
| `CoveredDirectionWorld` | **World covered direction**, including **Flip Covered Side** | (1, 0, 0) |

Read the packed records below the tabs. Rotate the knife +90° about World Z. Expect
(−1, 0, 0) for the tangent and (0, 1, 0) for the covered direction.
Undo, **Apply** and **Save**. Compare the draft preview with the version
actually bound to the render. The inspector identifies the source entity,
changed fields, last update reason, bytes transferred and pending work.

### Read the array and test motion

On a new graph connect the external **edges** Buffer to a read-only
`edges` port on the scene compute pass. Use the **Analytic** and **TriangleBvh**
providers and allow nine visibility queries. The scene supplies the one
coherent light and the passive detector together with visibility. Set
**Footprint** to 1 for this example. Use the built-in Virtual detector
graph for finite-footprint measurements.

Before measuring, **Build & Preview** the **Directions** configuration in
the diagnostic package. Each occupied quarter of the image represents one
active row. For the first row the tangent maps to raw (0.5, 1, 0.5), then
(0, 0.5, 0.5) after a +90° turn. Empty quarters are black. Check the covered
direction in the packed preview too. Undo the rotation.

In **Knife**, **Build & Preview** runs `MeasureKnife` once per cell and
`DisplayKnife` shows the window independently of the camera. Use the
Detector tab's graph readback for the raw field. The display scales relative
power by 1/1.5 and clips it. Magenta means unresolved. Amber marks omitted
diffraction terms. An empty **published** selection measures the direct
path alone. A missing mapping produces `QueryFailure`. Check the tag,
shape, mapping and admitted count before interpreting the result.

The shader matches each row to a unique scene half-plane by its
origin (within 1 µm) and its two unit directions (Euclidean tolerance
0.00001 for independent binary32 normalizations). The scene owns endpoint exclusions.
Duplicate, stale or ambiguous rows fail the measurement. Keep distinct
rigid frames. The three vectors cannot disambiguate coincident frames.
The four-edge limit includes unselected screens. The estimator evaluates
the straight path once, tests both legs of each selected term against the
whole scene, adds complex fields, then squares. A screen blocking another
edge requires multiple diffraction and leaves the sample unresolved.
See the [detector operations](../development/render-graph-diffraction-templates.md#measure-a-field-on-a-virtual-detector).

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

### Inspect the measured slit

In this Editor run, the two selected half-planes share a hinge. Read the
last two rows of the Mapping tab. Both edges point along +Y. The covered
directions point away from the opening and the admitted render uses both
records, 96 bytes in total.

![The World Data Mapping tab shows two admitted edges at −25 and +25 mm with opposite covered directions](../assets/editor/moving-knife.png)

The [saved graph measurement](../assets/editor/moving-knife-slit.ludetector)
and the power image below come from the same reopened World at `bc96e401a`
on Apple M5 Metal. Open the measurement with **Reference… → Detector → Open…**.
For this capture use 65 columns and 33 rows with the 0.8 m square window.
At zero-based column 32, row 16, the normalized field was
1.060819 + 0.445365i and the relative power was 1.323688. Selecting just
the left edge reduced centre power to 1.111332. With no tagged edges it was
1.0. The direct path stayed open in all three measurements.

![Slit relative power across the same detector window, with a bright central band and dimmer side bands](../assets/editor/moving-knife-slit-power.png)

### Reproduce the knife in an installed project

Copy `tests/sdk_consumer/external_inputs`, `tests/sdk_consumer/world_records`
and `tests/sdk_consumer/rg2/native_edge_table` with their relative paths
intact outside the checkout. From the copy of `sdk_consumer`, use the
installed native SDK, matching dependencies and shader tools. Supply
`LUDUS_SPIRV_CROSS` on Metal or the SPIR-V validator on Vulkan.

```sh
cmake -S external_inputs -B build -G Ninja -DCMAKE_PREFIX_PATH="$SDK;$DEPS" \
  -DLUDUS_SLANG_COMPILER="$SLANGC" -DLUDUS_SPIRV_CROSS="$SPIRV_CROSS"
cmake --build build
ctest --test-dir build -V -R ludus_sdk_ray_storage_external_inputs
```

`knife.cpp` supplies the Editor mapping in C++ and holds the matching
light, visibility and detector with each snapshot. It uses a 65 × 1
centre row to keep readback small. The middle cell coincides with the
middle of the 121 × 121 window and the 65 × 33 Editor regression grid. Compare equal physical positions only.
The run prints normalized real and imaginary fields, power, status and
omissions. It compares raw GPU records with the binary64
`MeasureSelectedDetectorEdges` oracle before display conversion.
The absolute complex error limit is 0.0015, allowing the transition
approximation and admitted binary32 phase error. The absolute power limit
is 0.004 for these fields, allowing the change on squaring. Positions must
agree within one micrometre. Status and omission flags must agree exactly.
The independent shadow and coherent-sum checks run with
`ludus_renderer_tests "[moving-knife]"`.

## Workflows by contributor

### Visibility and scene optimization

**Today.** Select a compute pass and use
[Invocation → Ray traversal](../development/render-graph-ray-passes.md#reuse-ray-callbacks-in-compute-pipelines)
to compare TriangleLoop and ComputeBvh. Record [CPU and GPU profiling](../development/editor-workspace.md#recording-cpu-and-gpu-profiling).

For a raster pass, [inspect camera culling](../development/render-graph-scene-shaders.md#see-how-one-object-takes-part)
and use **Show in World** to locate the receiver. The
[host preparation program](rendering-algorithms.md#raster-camera-preparation)
can replace receiver selection without changing the shadow or ray domain.

**Proposed.** Color the viewport by retained candidates or traversal visits.
Pick a discrepant pixel to see the rejected instance, bounds, view and
decision. Move the blocker behind the camera. Its primary work can disappear
while its shadow remains. Hand the integrator owner the full-scan comparison,
false negatives, peak memory and total frame cost including build and refit.

### Geometry

**Today.** [Add an aperture slit](../development/editor-workspace.md#apertures)
and change its opening. This produces finite mesh geometry. For exact spheres
and unbounded planes, [place analytic surfaces](../development/editor-workspace.md#place-analytic-surfaces)
and click one to read its normal, distance and source identity. A
[Custom traversal](../development/render-graph-ray-passes.md#bind-triangle-query-providers)
still returns only World triangles.

**Proposed.** Register a bounded field of your own, declare
bounds and implement intersection, occlusion and reconstruction. Add the
object to the World and inspect its hits in the same way.
Check two transformed instances and force a failed
march. A failure must remain visible. Publish the provider with a supported
role list. A field without sharp features can still block light.

### Light transport

**Today.** Open a [compute ray graph](../development/render-graph-templates.md#use-the-compute-ray-tracing-template),
edit its shading program and [capture ray paths](../development/render-graph-scene-shaders.md#capture-ray-paths-for-inspection)
for a pixel. Select a sample and bounce to inspect the graph's recorded
estimator terms, probabilities, weights and termination. The details identify
the manifest program, expanded pass and frozen revision.

**Proposed.** Bind the same path estimator to ray-only and hybrid primary
visibility and jump directly to the responsible call. Vary one sampling strategy and explain any changed
weight. Keep direct and indirect contributions in the same estimator.
Deliver the estimator with a reproducible path and raw linear comparison.

### Wave optics

**Today.** Use the [RGB and Wave modes](../development/wave-optics-rendering.md#switch-between-rgb-and-wave-rendering)
on the finite slit. [Wave power](../development/editor-workspace.md#measure-wave-power-around-a-pec-screen)
is a separate CPU conducting-screen diagnostic with its own assumptions.
The [virtual detector](../development/editor-workspace.md#measure-a-field-on-a-virtual-detector)
measures the complex field and relative power behind analytic half-planes and
[planar masks](../development/editor-workspace.md#place-a-planar-mask).

[Inspect a detector row](../development/editor-workspace.md#inspect-a-detector-row-and-sweep-the-opening)
to plot the complex field, phase and relative power. Select the direct path
and each diffraction leg, then move a mesh into one leg and measure again.
Save the field with wavelength, boundary, phase and coherence metadata.

**Proposed.** Swap just the optical connection on the bench.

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
[MIS template](../development/render-graph-templates.md#compare-light-and-bsdf-sampling-with-mis).
Inspect the [slice proposal](../development/render-graph-templates.md#sample-a-directional-luminaire-with-slice-sampling)
for a directional panel. In the [Detector tab](../development/editor-workspace.md#measure-a-field-on-a-virtual-detector),
replay the fixed knife-edge crossing map, including the null and failed-solver
controls. The [qualification fixture](../development/render-graph-diffraction-templates.md#qualify-an-incoherent-source-at-a-knife-edge)
compares its raw power with uniform area sampling and quadrature.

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
[Place a virtual detector](../development/editor-workspace.md#measure-a-field-on-a-virtual-detector)
with its axes, window in metres, resolution and footprint. Moving the inspection
camera does not move it. It reports the quantity, units, normalization, frame and
sample positions, and measures one coherent light behind absorbing half-planes and
planar masks.

[Sweep a slit](../development/editor-workspace.md#inspect-a-detector-row-and-sweep-the-opening)
at two resolutions and compare point and area means under a uniform field.
Relative power and camera radiance cannot be compared directly.

**Proposed.** Choose a calibrated sensor response for unit conversion and
compare overlapping physical regions on grids without shared cell centres.

### Reconstruction

**Today.** Compare a raw accumulated output with a supported
[Denoise route](../development/render-graph-scene-shaders.md#denoise-ray-output-with-oidn),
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
to find shared assignments and [World features](../development/render-graph-scene-shaders.md#world-features)
to understand a preview limitation. Right-click an object and choose
[Show Render Participation](../development/render-graph-scene-shaders.md#see-how-one-object-takes-part)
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

Use the [analytic control scenes](scene-source-format.md#analytic-diffraction-controls)
to compare equivalent constructions. The existing [Aperture Slit preset](../development/editor-workspace.md#apertures)
builds a finite mesh. The [strip tools](../development/editor-workspace.md#edit-strips-in-the-viewport)
edit a saved analytic construction in the World viewport. Use [planar CSG](rendering-algorithms.md#planar-csg-for-slit-screens)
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
   with one analytic plane named **Screen**. Set rotation X to 0° and apply.
   Choose **Subtract infinite strip** and **Draw strip width**. Draw across
   the screen to set the width, centre the strip and enter **50 mm**.
   The strip is a cutter. Only the evaluated screen blocks light.
3. Choose **Edit operands**. Drag the centre to translate the opening
   across the screen. Drag either width handle in **Symmetric** mode to
   keep the centre fixed, or use **Independent** to keep the other edge
   fixed. Watch the dimension label and refine it numerically. Rotate the
   common strip frame in the plane or move the whole screen in the World.
   Guide ends are only drawing aids. Keep the line pickable edge-on.
4. Restore the control dimensions. Switch to **Inspect boundaries**. Check two unbounded lines and the same direct
   opening and detector row as the two-edge version. Disable the difference
   to see an uncut opaque plane with zero boundaries. Undo and save.

### Repeat the opening for a double slit

Select the **strip operand** in the single-cut version. Set its width to
**40 mm**, apply, choose **Linear array**, enable
**Centred**, set **Count** to **2** and **Spacing (mm)** to **200** and apply.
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

### Send the double slit from CSG to LUSL

The [boundary provider](../development/render-graph-world-data.md#enumerate-the-boundaries-of-a-screen)
supplies one record per surviving line to the Virtual detector graph.
Use two outputs of the same evaluated screen. The scene provider tests
the opaque region. The named buffer supplies diffraction candidates.
Never add the four lines as independent half-plane blockers.

```text
Plane − Array(Strip) → Screen ──→ scene visibility ───────────────┐
                         └─→ four lines → DiffractionEdges ──────┤
                             Source + Sensor ─────────────────────┴→ Measure
```

Stage the editable graph from the checkout in a fresh directory. Use
`metal` in place of `spirv` on macOS. Copy the **contents** of
`out/slits` into a new graph package in the project and open
`main.lurender.json`. Keep the original Virtual detector template for
comparisons without World Data.

```sh
python3 tests/sdk_consumer/external_inputs/prepare_slits.py out/slits \
  modules/graphics/renderer/render_graphs/virtual_detector spirv
```

1. In **Project → Components → New Tag Component** create
   `DiffractionGeometry`. Attach it to the **Screen** root. Leave the
   cutter and its copies untagged. For the three-primitive alternative,
   tag both exterior half-planes and the opaque strip instead.
2. In **Default** follow the wire from `diffractionEdges.buffer` to
   `measure.diffractionEdges`. The package exposes **Measure** on the
   canvas and supplies eight slots of type `KnifeEdgeData` from
   `main_shaders/records.luslh`. Open the World Data mapping from the
   buffer's context menu. The saved input is `VirtualDetector/diffractionEdges`.
3. In **Selection** choose **Analytic Surface** with the tag
   `DiffractionGeometry`. Under **Extraction** choose **Evaluated
   Geometry → Enumerate Boundaries**, transform to **World** space and add
   **Domain** equal to 1 for infinite lines. Require full coverage for
   the control.
4. In **Mapping** drag the three fields from **Boundary**. The root's
   Transform alone cannot supply four different positions.

| Record field | Source | Meaning |
| --- | --- | --- |
| `OriginWorld` | `Origin` | Point at local slit coordinate v = 0, in metres |
| `DirectionWorld` | `Direction` | Unit vector along the common slit axis |
| `CoveredDirectionWorld` | `CoveredDirection` | Unit vector from the edge into the opaque region |

Keep **World → Inputs Changed** in **Scheduling**. In the packed records below the
tabs expect one match, four extracted lines and four active records. For the
unrotated centred array inspect the following rows in local X order.

| Row | Opening side | OriginWorld (m) | DirectionWorld | CoveredDirectionWorld |
| --- | --- | --- | --- | --- |
| 0 | Left, lower X | (−0.12, 0, 0) | (0, 1, 0) | (−1, 0, 0) |
| 1 | Left, upper X | (−0.08, 0, 0) | (0, 1, 0) | (+1, 0, 0) |
| 2 | Right, lower X | (+0.08, 0, 0) | (0, 1, 0) | (−1, 0, 0) |
| 3 | Right, upper X | (+0.12, 0, 0) | (0, 1, 0) | (+1, 0, 0) |

![Mapping preview before Apply, with the three World-space fields and four signed rows from one Screen.](../assets/editor/slit-boundaries.png)

Pick rows 1 and 2. Their arrows point **into the same opaque strip**.
With three tagged primitives expect 1 + 2 + 1 lines. Compare by physical
position and orientation since source order and ownership can differ.

#### Check the shader binding before measuring

Apply and save the mapping, graph and World. Reopen them and inspect the
same four lines. With no Virtual Detector present, `main_shaders/measure.lusl`
writes a diagnostic to the raw **Samples** buffer. Read its first three
words as floats before display conversion. The columns hold the X origin,
Y tangent and X occupied side from the table. Column five and the remaining
spares are zero. The first two header words report
`DiffractionEdges.GetActiveCount()` (4) and `GetCount()` (8). Restore the
sensor for measurement.

#### Accumulate one field per physical sample

`TrySelectDetectorKnife` resolves each active row to a unique oriented
line in the frozen visibility scene. Mapping applies the screen and
entity transforms in sequence, while visibility composes them first.
Allow up to 1 µm of origin rounding and 0.00001 per unit axis in
Euclidean distance. Two candidates within these tolerances are ambiguous,
even if one matches exactly. A compacted row number cannot
identify its owner. The SDK checks entity and boundary keys against the
same generation before publishing. A missing provider, ambiguous match,
duplicate line or failed visibility query makes a measurement unresolved.

`MeasureSelectedDetectorPoint` tests the direct path against the entire
screen, even for an empty selection. It adds this field once and tests
both legs of every selected stationary path, excluding only its owned
endpoint. A blocked leg contributes zero. At the centre of the double
slit the direct path is blocked but diffraction still reaches the sensor.
The graph applies the detector response and resolves the **power** of
each complex sum over the footprint. Averaging the complex fields first
would change the result.

### Animate, inspect and recover

The eight-slot mapping can describe six lines. The detector accepts at
most four and reports `EdgeCapacity` for six. Reduce the count to two
to resume measurement.

- Change **Count** to 1, 2 and then 3 with the pitch fixed. Expect 2, 4
  and 6 lines for disjoint openings. Count 1 retains the current 40 mm
  width. Set it back to 50 mm to reproduce the single-slit control.
- Animate width and pitch, then spin the whole screen. Keep the same
  shader and port. For a partial-coverage comparison exclude one surviving
  boundary by identity. Expect three active rows, a labelled omission and
  the same direct shadow. Restore full coverage before comparing power.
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

#### Reproduce the mapped slit comparison

For a standalone SDK build, copy the following fixtures to an empty
directory outside the checkout. Preserve their paths. This includes
the same independent point-source integrals as the plain diffraction
Worlds. Neither the plain Worlds nor the knife example needs the mapped
slit graph.

```sh
mkdir -p "$EXAMPLE"
cp -R --parents tests/sdk_consumer/{external_inputs,world_records,rg2/native_edge_table} \
  tests/sdk_consumer/{planar_screen_fixture.h,slit_world.hpp} \
  modules/graphics/renderer/tests/{wave_screens_reference,wave_half_plane_point_reference,wave_fresnel_reference}.h \
  "$EXAMPLE"
cd "$EXAMPLE"
cmake -S tests/sdk_consumer/external_inputs -B build -G Ninja \
  -DCMAKE_PREFIX_PATH="$SDK;$DEPS" -DLUDUS_SLANG_COMPILER="$SLANGC" \
  -DLUDUS_SPIRV_VALIDATOR="$SPIRV_VAL"
cmake --build build --target ludus_sdk_slits
ctest --test-dir build -V -R ludus_sdk_ray_storage_slits
build/ludus_sdk_slits "$PWD/build/ludus-graphs/ludus_sdk_slits/slits/slits.lurgrt" --profile >slits.log
python3 tests/sdk_consumer/external_inputs/plot_slits.py slits.log mapped-slits.png
```

The copy command uses Bash and GNU `cp`. On macOS preserve the same tree
and supply `-DLUDUS_SPIRV_CROSS="$SPIRV_CROSS"` in place of the validator.
The plot needs Matplotlib. The Editor regression is `[slit-detector]`
in `ludus_editor_tests`. Set `LUDUS_WORLD_DATA_SCREENSHOTS` to an existing
directory to capture the mapping and the graph viewport.

The SDK reads 161 cell centres across 0.8 m at y = 0, z = −1 m.
The clear bands end at ±75 mm for the single slit and span 240 to
360 mm on either side for the double slit. These are projected edges,
not power thresholds. The camera has no role in the cell coordinates.
Compare the centre with the 65 × 33 Editor window at the same position.
The Editor graph viewport below looks along −Z from between the screen
and sensor. White represents a relative power of 1.5 before tone mapping.
Use the raw records for comparisons.

![Double-slit detector in the Editor graph viewport, showing two bright bands and weaker fringes in the geometrical shadow.](../assets/editor/slit-viewport.png)

![Measured power for one and two openings. Shading marks clear direct paths. The coherent calculation follows the detector, while the incoherent control misses the fringes.](../assets/editor/mapped-slits.png)

For each position require the same status, direct visibility, blocked
path and omission flags as the CPU. Allow 1 µm in position, 0.0015
absolute complex distance for the total and diffracted fields and
0.004 absolute relative-power difference. These bounds allow float32
path and transition rounding against binary64. Above amplitude 0.05,
check the wrapped phase difference within 0.031 radians, consistent
with that complex error. Near a null use complex distance alone.

The independent check integrates each half-plane solution and combines
the fields under the same single-diffraction model. It runs every eighth
column or every column with `--profile`. The negative control drops
interference and must miss by more than 0.1 somewhere on each row.
On Intel UHD 620 Vulkan the largest absolute power differences from the
independent calculation were 0.000227 and 0.000096 respectively. At the
double-slit centre the measured relative power was 0.060956, compared
with 0.018813 without interference.

The off-axis case moves the source to (0.03, 0.05, 0.5) m and takes
2 × 2 midpoint powers per footprint. A separate 5 mm radius sphere
halfway to the leftmost edge removes that contribution at the centre.
A spare invocation with an exhausted visibility budget checks
`QueryFailure` outside the resolved samples. During animation the log
reports publication latency in nanoseconds and resident World Data
buffer bytes. These figures include the deliberately delayed visibility
input and exclude the graph’s own sample and cell buffers. One Intel UHD 620
run retained at most 1,200 bytes. The held publication took 14.26 ms
and the other publications took 0.09 to 4.95 ms. These timings depend
on the host load.

## Send a rectangular aperture from CSG to LUSL

Use the [saved aperture example](https://github.com/The-Ludus-Project/Ludus/tree/develop/tests/sdk_consumer/world_boundaries)
to check geometry, shader bindings and [direct visibility](scene-source-format.md#rectangular-aperture-controls)
before choosing a finite diffraction model. **Measure** writes raw vectors and
ray results. Its output has no wavelength-dependent field or power.

Create a fresh project with the native Editor. Close the project. From the
engine source root run the following command, replacing the path with the
project directory. Use `spirv` for Vulkan and `metal` for Metal.

```bash
python3 tests/sdk_consumer/world_boundaries/prepare_aperture.py /path/to/project metal
```

Reopen the project, open `aperture.world.json`, then open
`graphs/room/main.lurender.json` in Renderer. Choose **Build & Preview**.
The two Buffer nodes use the mappings in `ludus.world-data.json`.
Open each node's **Edit World Data** action to inspect its active rows.
Both modes install the `DiffractionGeometry` tag in `authoring/world.tags.json`.
The script refuses to replace existing tags, a saved aperture, World Data or
a `graphs/room` package.

To build the example yourself, use another fresh project and add `--blank`
to the command. This supplies the pass, its unconnected read-only ports,
the shared shader declarations and the display pass. Follow the steps below.

### Cut the opening in the viewport

1. [Set up the bench](#set-up-the-bench-once) with the isotropic source,
   passive plane and inspection camera. Start with a fresh screen at the
   origin facing +Z. Remove any old slit blockers from this World.
2. [Cut a rectangle](../development/editor-workspace.md#cut-a-rectangle-in-a-screen)
   with **Cut rectangle in plane**. Keep the centred 100 × 60 mm opening
   and both angles at zero. The rectangle stays in screen coordinates.
3. Choose **Inspect boundaries**. Expect one loop with four sides and
   four selectable corners. Pick A to identify its incident sides.
   Name the root **Screen** and attach the project tag `DiffractionGeometry`
   only to it. Save as `aperture.world.json`. Check that the point light is
   at (0, 0, 0.5) m, the screen lies at z = 0 and the 0.8 m square Virtual
   Detector is centred at (0, 0, −1) m. Only the evaluated screen blocks light.

```text
              +Y
               ↑
      D ◄───── E2 ───── C
      │                 ▲
      E3     open       E1
      ▼                 │
      A ───── E0 ─────► B   → +X
```

### Map two arrays on the canvas

Open the graph and hide Properties. The Editor reflects both project
structs from `main_shaders/contour_probe.luslh`. Each node uses the same
[evaluated topology](rendering-algorithms.md#boundary-topology-for-rectangular-openings).

1. Right-click empty canvas space and choose **World Data → New World Data**.
   Name the declaration `edges`. Set **Selection** to **Analytic Surface**,
   **Required tag** to `DiffractionGeometry` and **State** to **Enabled**.
2. In **Extraction** choose **Planar Contours · Enumerate Boundaries → Finite Segment**.
   Keep **World** and **Complete**. This operation already selects the
   finite domain. In **Output Layout**, select `FiniteEdgeData` and capacity 12.
3. In **Mapping**, drag each Element field to its destination below. Check
   **Matched sources 1 → Extracted elements 4 → Active records 4**. Apply.
   Connect `edges.buffer` to `Measure.edges`.
4. Create `corners` the same way. Choose **Planar Contours · Enumerate Corners → Corner**,
   `CornerData` and capacity 8. Apply and connect `corners.buffer` to
   `Measure.corners`. Save World Data and the graph, close and reopen.
   Build the graph and inspect the two admitted counts. Use **Locate Source**
   on a row to find the owning screen and element key.

| Input | Shader field | Element field | Units |
| --- | --- | --- | --- |
| edges | `BeginWorld` | `Begin` | m |
| edges | `EndWorld` | `End` | m |
| edges | `CoveredDirectionWorld` | `CoveredDirection` | unit vector |
| corners | `PositionWorld` | `Position` | m |
| corners | `FirstDirectionWorld` | `FirstDirection` | unit vector |
| corners | `SecondDirectionWorld` | `SecondDirection` | unit vector |
| corners | `NormalWorld` | `SurfaceNormal` | unit vector |

![Two World Data buffers connect to the edges and corners ports of Measure with Properties hidden](../assets/editor/aperture-canvas.png)

Follow the two wires into **Measure**. Inspect the [edge mapping and four rows](../assets/editor/aperture-edges.png)
and the [corner mapping and four rows](../assets/editor/aperture-corners.png).
The 48-byte edge records occupy 192 bytes. The 64-byte corner records occupy
256 bytes. A change in one active count does not change the other.

Read this table by **feature identity**. Each side ends at the next
vertex, wrapping D back to A. Positions are in metres. Every corner
normal is +Z. Both corner directions point away from the vertex.

| Vertex | PositionWorld | Side | Covered | First | Second |
| --- | --- | --- | --- | --- | --- |
| A | (−0.05, −0.03, 0) | E0 A→B | −Y | +X | +Y |
| B | (+0.05, −0.03, 0) | E1 B→C | +X | +Y | −X |
| C | (+0.05, +0.03, 0) | E2 C→D | +Y | −X | −Y |
| D | (−0.05, +0.03, 0) | E3 D→A | −X | −Y | +X |

### Inspect the LUSL loads

Compare `Main/probe` before display conversion with the
[raw Metal output](../development/evidence/rectangular-aperture-metal.txt). Each of 64 records holds
nine `uint32x4` vectors. `Counts` is (active edges, edge capacity, active
corners, corner capacity), initially **(4, 12, 4, 8)**. Interpret the first
three words of `Begin`, `End`, `Covered`, `Position`, `First`, `Second` and
`Normal` as signed float32 values. The last words of `Begin` and `End`
are visibility results 1 and 0 at 1 mm into the covered and open sides
of the midpoint. Each array uses its own active count. Every unused
geometry vector, including both fifth columns, is zero.

The 9 × 2 preview maps covered directions to `0.5 + 0.5 × direction`
and corner positions to `0.5 + 4 × position` for display. The ninth
column stays black even on a plate. The two row orders are independent.

![Four active columns in each row and five black columns on the right](../assets/editor/aperture-rows.png)

The reopened graph shows the four covered directions above the four corner
positions. This enlarged preview is a geometry diagnostic. Use the raw words
to check the signs and units.

`Detector.xyz` encodes the detector probe position in metres.
`Detector.w` is 0 for clear and 1 for blocked. The first eight positions
in millimetres are (0, 0), (149, 89), (150, 0), (0, 90), (150, 90),
(151, 0), (0, 91) and (330, 0). Expect **0 0 1 1 1 1 1 1**. The graph
reflects the probes into four quadrants and repeats with exchanged axes.
At the three projected ties on the centred bench, it crosses the screen
perpendicularly at the exact float32 rim coordinates. This isolates the
opaque rim rule from rounding when normalizing a sloping ray. The other
probes follow the actual light-to-detector segment.

### Edit and check the result

- Rotate the cutter by 90°. The projected limits exchange axes. Undo,
  then reduce width to 80 mm. The projected half-width becomes 120 mm.
  Move only the detector by 12 mm in X. Geometry stays fixed as probes move.
- With the original hole, add `CoveredDirection.x = 0` to the edge
  extraction. **Complete** rejects the edit. Choose **Partial** to retain
  E0 and E2. On corners, choose **Partial** with `SurfaceNormal.z = 0`.
  Expect (2, 12, 0, 8) and unchanged visibility. Remove the conditions
  before restoring complete coverage.
- Replace the plane with the 200 × 140 mm plate. Check eight sides and
  eight distinct corners, opposite outer winding and a clear (330, 0)
  probe. Compare the [annotated contours](../development/editor-workspace.md#cut-a-rectangle-in-a-screen).
- Repeat with the [installed consumer](../development/render-graph-world-data.md#publish-finite-segments-and-corners).
  It replays the frozen hole after rotating the live cutter and checks
  both views. A failed replacement must retain the last complete pair.

The built-in line estimator reports `UnmodelledGeometry` for a finite
screen. A [compatible field model](rendering-algorithms.md#separate-finite-geometry-from-diffraction-support)
would need its own finite-side and corner laws. Never clamp an
infinite-line result to the endpoints or add implicit corner terms.

## Algorithm Library

**Available for scene ray query slots**
([#3695](https://github.com/The-Ludus-Project/Ludus/issues/3695)): inspect, bind,
copy, repair and share providers of a `SceneTraversal` slot from the canvas,
Details, Code or a tool window. See
[Use the Algorithm Library](../development/render-graph-ray-passes.md#use-the-algorithm-library).
The same chooser supports [direction proposals and their dependencies](../development/render-graph-ray-passes.md#inspect-and-repair-a-direction-proposal).
Adapters and browsing without a pass remain proposed.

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

## Follow a Stage 2 binding from the World to LUSL

**Partly implemented** · [Algorithm Library extension #4714](https://github.com/The-Ludus-Project/Ludus/issues/4714)
· [Installed comparison #4715](https://github.com/The-Ludus-Project/Ludus/issues/4715)

Start with a saved mixed World, a full scan and a separate optical detector.
Use the [Stage 2 operation contracts](rendering-algorithms.md#stage-2-operation-contracts)
for the expected decisions. Keep Properties hidden for this exercise.
The [Algorithm Library](#algorithm-library) binds traversal slots and
exclusive proposals. It can inspect published query collection membership
when the compiler reports it. The complete exercise below also needs
optical adapter support and experiment replay.

1. **Transport and sampling.** Open the camera caller on the canvas. Follow
   its continuation proposal to the Library. Copy a proposal into the project,
   change its sampling and probability evaluation together and select it for
   this caller. Inspect the other callers before applying. Check one recorded
   vertex for the selected method, density, measure and MIS weight. A second
   caller sharing the original proposal keeps its previous binding.
2. **Geometry and waves.** Select the rounded field in the World. Follow
   **Show Render Participation** to each blocker query and inspect its
   reducer. Require field edges in the optical caller as a negative control.
   The local diagnostic should identify the missing method, representation,
   full program ID and nested caller. The previously accepted frame remains
   visible and identifies its own revision.
3. **Repair and inspect.** From modal Details, preview the effect of
   excluding fields from the boundary role. Show every affected object and
   caller that shares the declaration. Cancel first, then confirm the edit.
   Verify both optical legs still see the blocker. Undo and redo the change,
   save, reopen and compare the bindings with the CLI. An unsupported
   method must remain discoverable with its rejection reason.
4. **Visibility.** Move the field behind the camera while it still casts a
   shadow. Inspect primary and blocker counts separately. Remove the field
   and inspect the branch that disappeared and the clear that remained.
   Reinsertion restores the original provider without shader compilation.
5. **Materials and measurement.** Change only a material value. Check the
   same specialization and the new response. Compare relative detector
   power beside camera RGB. Inspect the reason a combined output is rejected,
   then select the calibrated control and trace one event to its owner.
6. **Review.** Save the experiment with both first-hit routes, fixed sample
   addresses and independent stochastic repeats. Export the raw results,
   binding table, World and graph revisions, candidate counts, ownership
   decisions and costs. Reopen with the installed SDK and verify provider
   identities and results against the recorded tolerances. Inspection stays
   off during timing.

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
comparison remains readable without a build or the original GPU. The
[Detector inspector](../development/editor-workspace.md#inspect-a-detector-row-and-sweep-the-opening)
has its own relative-power recipe and raw result set for the single slit.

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
