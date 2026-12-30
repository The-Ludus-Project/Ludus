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
Name the declaration `KnifeEdges`. The [World Data window](../development/render-graph-authoring.md#map-world-fields-in-the-editor)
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

The shader matches each row to a unique scene half-plane by its exact
origin and its two unit directions (Euclidean tolerance 0.00001 for
independent binary32 normalizations). The scene owns endpoint exclusions.
Duplicate, stale or ambiguous rows fail the measurement. Keep distinct
rigid frames. The three vectors cannot disambiguate coincident frames.
The four-edge limit includes unselected screens. The estimator evaluates
the straight path once, tests both legs of each selected term against the
whole scene, adds complex fields, then squares. A screen blocking another
edge requires multiple diffraction and leaves the sample unresolved.
See the [detector operations](../development/render-graph-authoring.md#measure-a-field-on-a-virtual-detector).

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
[MIS template](../development/render-graph-authoring.md#compare-light-and-bsdf-sampling-with-mis).
Inspect the [slice proposal](../development/render-graph-authoring.md#sample-a-directional-luminaire-with-slice-sampling)
for a directional panel. In the [Detector tab](../development/editor-workspace.md#measure-a-field-on-a-virtual-detector),
replay the fixed knife-edge crossing map, including the null and failed-solver
controls. The [qualification fixture](../development/render-graph-authoring.md#qualify-an-incoherent-source-at-a-knife-edge)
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

The [boundary provider](../development/render-graph-authoring.md#enumerate-the-boundaries-of-a-screen)
supplies the records of this section. The field estimator at its end is
**proposed**, and [#4218](https://github.com/The-Ludus-Project/Ludus/issues/4218) qualifies the whole example.
Use two outputs of the same evaluated screen. The scene provider tests
the opaque region. The named buffer supplies diffraction candidates.
Never add the four lines as independent half-plane blockers.

```text
Plane − Array(Strip) → Screen ──→ scene visibility ───────────────┐
                         └─→ four lines → DiffractionEdges ──────┤
                             Source + Sensor ─────────────────────┴→ Measure
```

1. In **Project → Components → New Tag Component** create
   `DiffractionGeometry`. Attach it to the **Screen** root. Leave the
   cutter and its copies untagged. For the three-primitive alternative,
   tag both exterior half-planes and the opaque strip instead.
2. In the graph package reuse `main_shaders/knife_edge.luslh`. If starting
   here, choose [New Shared Shader File](../development/render-graph-authoring.md#create-a-shared-shader-file)
   and declare `KnifeEdgeData` with the three `float32x3` fields below
   in order. Keep the same declaration for all constructions.
3. From the canvas menu choose **World Data → New World Data…**. Name the array
   `DiffractionEdges`. In **Selection** match the **Analytic Surface** component
   with the tag `DiffractionGeometry`. Under **Extraction** choose **Evaluated
   Geometry → Enumerate Boundaries**, transform to **World** space and add the
   condition **Domain** equal to 1, an infinite line. Require full coverage for
   the control. An unsupported shape produces a diagnostic instead of vanishing
   from the result.
4. In **Output Layout** choose `KnifeEdgeData` under **Array of**.
   In **Mapping** drag from the extracted **Boundary** element. The
   Transform on the root cannot supply four different edge positions.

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

Pick rows 1 and 2. Their arrows point **into the same opaque strip**.
With three tagged primitives expect 1 + 2 + 1 lines. Compare by physical
position and orientation since source order and ownership can differ.

#### Check the shader binding before measuring

Apply and save. Connect the array to the read-only `diffractionEdges` port
of a scene compute pass named `Measure`. Bind the light and passive plane
as single inputs and connect the scene with its analytic visibility provider.
Use [Shader API → Add Buffer Access](../development/render-graph-authoring.md#access-an-ordered-buffer-by-port-name)
if the callback lacks `MeasureResources resources` and the generated
`graph_resources.luslh` include. `GetActiveCount()` reports
populated rows. `GetCount()` reports allocated capacity.

For a temporary pixel dispatch at least five columns wide, compile this
LUSL callback body. Read raw floating-point output before display conversion.

```c
uint32 row = launch.PositionPixel.x;
if (row >= resources.DiffractionEdges.GetActiveCount())
{
    return float32x3(0.0);
}
KnifeEdgeData edge = resources.DiffractionEdges.Load(row);
return float32x3(edge.OriginWorld.x, edge.DirectionWorld.y, edge.CoveredDirectionWorld.x);
```

Expect the first four columns to contain the signed X coordinates, a
middle channel of 1 and signs −1, +1, −1, +1. Column five is zero even
with spare capacity. A clamped display cannot verify negative values.

#### Accumulate one field per physical sample

Switch to one work item per sensor sample. The proposed LUSL fragment
below uses FoundationMath complex arithmetic. `directField` is the
already checked relative direct field for this sample. The example
project helper `TryEvaluateEdge` and failure path `UnresolvedSample`
describe the measurement contract, not existing Shader API calls.

```c
Complex32 field = directField;
uint32 count = resources.DiffractionEdges.GetActiveCount();
for (uint32 i = 0; i < count; ++i)
{
    KnifeEdgeData edge = resources.DiffractionEdges.Load(i);
    Complex32 contribution;
    if (TryEvaluateEdge(scene           = scene,
                        sample          = sample,
                        resources       = resources,
                        row             = i,
                        edge            = edge,
                        queries         <=> queries,
                        outContribution => contribution) == false)
    {
        return UnresolvedSample();
    }
    field = AddComplex32(field, contribution);
}
float32 relativePower = ComputeComplexSquaredMagnitude32(field);
```

Here `sample` holds the source and detector point and `queries` tracks
the scene query budget. Resolve each row's checked owner in the same
scene generation. Evaluate
the stationary point and test both legs through the complete scene,
excluding only the owned endpoint contact. A proved blocked path has zero
contribution. A stale owner or failed query makes the sample unresolved.
Keep the direct term once even with zero candidates. Store the complex
field and relative power, then average **power** over a cell's footprint.
At the centre of the double slit the direct term is zero. The measured
power can still be positive.

### Animate, inspect and recover

The following measurement and animation comparisons are qualification
targets. The viewport edits and inspects the geometry independently of
the graph's measurement limits.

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

## Send a rectangular aperture from CSG to LUSL

The Editor and installed analytic provider support the opening and
[direct visibility](scene-source-format.md#rectangular-aperture-controls).
The [installed host](../development/render-graph-authoring.md#publish-finite-segments-and-corners)
can publish both World Data projections. Canvas authoring for them is proposed in [#4224](https://github.com/The-Ludus-Project/Ludus/issues/4224).
Use a plane minus a rectangle for a zero-thickness screen with one closed
opening. The screen answers visibility queries. Two World Data nodes
project its [evaluated topology](rendering-algorithms.md#boundary-topology-for-rectangular-openings)
into independent read-only inputs. This walkthrough checks the geometry
and binding before choosing a finite diffraction model.

### Cut the opening in the viewport

1. [Set up the bench](#set-up-the-bench-once) with the isotropic source,
   passive plane and inspection camera. Start with a fresh screen at the
   origin facing +Z. Remove any old slit blockers from this World.
2. [Cut a rectangle](../development/editor-workspace.md#cut-a-rectangle-in-a-screen)
   with **Cut rectangle in plane**. Keep the centred 100 × 60 mm opening
   and both angles at zero. The rectangle stays in screen coordinates.
3. Choose **Inspect boundaries**. Expect one loop with four sides and
   four selectable corners. Pick A to identify its incident sides.
   Only the evaluated screen blocks light. For the proposed projections,
   apply the `DiffractionGeometry` tag only to **Screen**.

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

Create a graph with a scene compute pass named **Measure**. In **Code →
Source → New Shared Shader File** create `main_shaders/diffraction_geometry.luslh`
and include it in the pass. The layouts are project choices. The graph
reflects the fields and stride from these declarations.

```c
#pragma once

struct FiniteEdgeData
{
    float32x3 BeginWorld;
    float32x3 EndWorld;
    float32x3 CoveredDirectionWorld;
};

struct CornerData
{
    float32x3 PositionWorld;
    float32x3 FirstDirectionWorld;
    float32x3 SecondDirectionWorld;
    float32x3 NormalWorld;
};
```

1. From the canvas menu choose **World Data → New World Data…**. Name it `DiffractionEdges`.
   Select enabled geometry tagged `DiffractionGeometry`. Set **Extraction**
   to **Evaluated Geometry → Enumerate Boundaries**, space to **World**
   and filter to **Finite Segment**. In **Output Layout → From shader
   struct**, choose `FiniteEdgeData`. Map the three fields below.
2. Duplicate the node as a new World Data definition named
   `DiffractionCorners`. Keep the selection and space. Change extraction
   to **Enumerate Corners**, clear the segment filter, select `CornerData`
   and replace the mapping. Keep **World → Inputs Changed** on both.
3. Choose **Preview Records** on each. Expect one matched entity, four
   extracted elements and four active rows per node. Use **Locate** to
   compare a row with the viewport. Both nodes
   [share one topology revision](render-graph-authoring.md#publish-related-projections-together).

| Output | Destination | Extracted property |
| --- | --- | --- |
| Edges | `BeginWorld` | `Boundary.BeginWorld` |
| Edges | `EndWorld` | `Boundary.EndWorld` |
| Edges | `CoveredDirectionWorld` | `Boundary.CoveredDirectionWorld` |
| Corners | `PositionWorld` | `Corner.PositionWorld` |
| Corners | `FirstDirectionWorld` | `Corner.FirstDirectionWorld` |
| Corners | `SecondDirectionWorld` | `Corner.SecondDirectionWorld` |
| Corners | `NormalWorld` | `Corner.SurfaceNormalWorld` |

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

Connect the arrays to the read-only `diffractionEdges` and
`diffractionCorners` ports of **Measure**. Connect the scene, source
and sensor separately. Use **Shader API → Add Buffer Access** for each
port to obtain `MeasureResources resources` and the generated
`graph_resources.luslh` binding. Apply, save and reopen.

For a temporary 5 × 2 floating-point dispatch, use the following proposed
callback body. Each scanline has its own active range. Spare capacity
from `GetCount()` cannot authorize a read.

```c
uint32 index = launch.PositionPixel.x;
if (launch.PositionPixel.y == 0)
{
    if (index >= resources.DiffractionEdges.GetActiveCount())
    {
        return float32x3(0.0);
    }
    FiniteEdgeData edge = resources.DiffractionEdges.Load(index);
    return edge.CoveredDirectionWorld;
}
if (index >= resources.DiffractionCorners.GetActiveCount())
{
    return float32x3(0.0);
}
CornerData corner = resources.DiffractionCorners.Load(index);
return corner.PositionWorld;
```

Inspect raw signed vectors before display conversion. The first scanline
shows the four covered directions, the second the four corner positions.
Both fifth columns are zero. Repeat with `edge.BeginWorld` and
`edge.EndWorld`, then with the two corner directions and normal.
Resolve each buffer's rows separately through **Locate**. Never infer a
shared index from the equal counts.

### Edit and check the result

- Restore the detector dispatch. Compare direct visibility with the
  [rectangular aperture controls](scene-source-format.md#rectangular-aperture-controls).
  Use explicit point probes for exact limits that fall between cells.
  Rotate the cutter 90° and undo. Move the entire screen, then move only
  the sensor. Freeze a capture and check that it retains its old records.
- In partial coverage mode keep E0 and E2. Expect two edges and four
  corners. Clear the corner selection to get zero active corners. Repeat
  the diagnostic and check every unused column. The direct shadow stays
  fixed. Restore all features before requesting full coverage.
- Try the finite plate and overlapping cuts in the controls. Widen the
  diagnostic to include a spare column beyond the largest active count.
  Use **Rebind** on a split selection or undo the cut. Save and reopen.
- For a field measurement, check the model's
  [finite and corner capabilities](rendering-algorithms.md#separate-finite-geometry-from-diffraction-support).
  An infinite-line pass must reject these records. For a compatible
  additive model, start with the direct field once per sample. Traverse
  each active range independently, resolve ownership and test both legs.
  Add only distinct terms the model defines, then compute power and
  average over the footprint. A blocked leg contributes zero. A failed
  query or missing required term leaves the sample unresolved.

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

## Follow a Stage 2 binding from the World to LUSL

**Proposed** · [Algorithm Library extension #4714](https://github.com/The-Ludus-Project/Ludus/issues/4714)
· [Installed comparison #4715](https://github.com/The-Ludus-Project/Ludus/issues/4715)

Start with a saved mixed World, a full scan and a separate optical detector.
Use the [Stage 2 operation contracts](rendering-algorithms.md#stage-2-operation-contracts)
for the expected decisions. Keep Properties hidden for this exercise.
The existing [Algorithm Library](#algorithm-library) supports traversal slots.
The following exercise requires the additional operations and inspection
paths in the proposal.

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
