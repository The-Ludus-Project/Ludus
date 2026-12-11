# Save, validate and build render graphs

RG0 implements the offline graph contract in the installable `ludus` host tools.
It saves reusable graph assets, validates explicit configurations and camera
output routes, and prints a deterministic serial plan. The same Python backend
is available to future editor jobs; no Qt or engine checkout is required after
installation. See [host tools](host-tools.md) for installation and the
[architecture](../architecture/render-graph-authoring.md) for ownership and later
stages. RG1 adds explicit offline shader/schema builds and immutable packages,
using the same CLI/backend. RG2 adds bounded static opaque Renderer admission and
execution through cooked headers. RG3a adds the editor's Render Graph document, mapped
diagnostics, runtime generations and atomic activation; the node canvas and live
in-editor preview are RG3b. RG4a adds measured exact-descriptor pooling of
transient attachments with a serial control. To begin in the editor, see
[Start customizing the renderer](#start-customizing-the-renderer).

**RG0 plans are contract diagnostics, not executable renderer packages.** They
do not compile shaders, evaluate scene draw-item coverage, negotiate device
capabilities or render pixels. Those checks are reported as pending. RG1 builds shader packages; RG2 owns
Renderer/RHI integration. `DefaultOpaque`, `DefaultMasked` and `RendererStatic`
identify the qualified static profile described below; arbitrary mesh/material
compatibility is never inferred from those labels.

## Author pipeline nodes

The node type picker offers **GraphicsPipeline**, **ComputePipeline** and
**RayTracingPipeline** for GPU work. Scene, Camera, Target, RenderSize, Subgraph, Export and
Present remain supporting nodes; OutputSize is the final-resolution provider. A new pipeline has no inputs, outputs or shader
assignments. It is an editable draft, not a ready rendering pass.

Select the node in Properties. **Read Inputs** declares resources and values the
pass consumes. **Writable Resources** declares paired input/output ports: each
row owns the input receiving the texture or buffer and the output exposing its
updated contents. Add one row instead of declaring those ports separately. New
pairs start with the same name; renaming the output also renames its input while
the names match. Existing graphs with different port names retain both names, shown in the
resource name tooltip. A missing or incompatible old target association is rebuilt
as a same-name pair on the next completed edit; opening the inspector does not rewrite sources.
The editor writes the serialized `target` association automatically; there is no
editable target field. Connect a compatible resource to the pair's input, then
connect its output to the next pass or configuration output. A writable input
needs a connection even when its Load operation is Clear or Discard. Paired ports
line up horizontally on the canvas. Changing the resource type changes both
port types and selects its corresponding format.

**Shaders**, **Pipeline State** and **Invocation** edit the rest of the node.
Completed edits enter the undoable draft directly in Properties or the canvas node editor.
There is no **Apply Pipeline** button. **Save** publishes the draft and updates Live Preview;
unsaved edits do not build shaders. Removing a
writable row removes both ports. Disconnect affected links before removing,
renaming or changing the type of a connected port. A rejected edit preserves
the draft and identifies the affected endpoint and repair. Duplicate or invalid
port names are explained beside the controls; graph validation names missing
connections and incompatible output/input pairs with concrete repair actions.
Undo restores the complete record and document version. Double-click any ordinary
node to open **Details**. A pipeline's clickable parts are **Read Inputs**,
**Writable Resources**, **Shaders**, **Pipeline State**, **Invocation** and
**Public Options**. Each part opens the same controls used by Properties;
Properties may remain hidden. Click an individual shader card to select its assignment;
double-click it to close **Details** and open that shader in the **Source** editor.
The source comes from the current build-manifest program reference, including any
per-use program override. An unmapped shader keeps **Details** open and reports the
missing source. Double-clicking a Subgraph enters its graph.
Right-click a pipeline and choose **View Shaders** to open a mapped source through
its explicit build-manifest program reference. **Show Details / Edit Node** opens
a Subgraph instance's choices without entering its shared source.

Pipeline records use document `version: 2`; adding one upgrades the draft in the
same undo step. Version-1 graphs remain readable and are never rewritten on load.
Select a legacy Raster node and choose **Convert to Graphics Pipeline** to retain
its ID, ports, load/store operations, shaders and selected recipe. Conversion
requires exactly one explicit recipe for that technique; an ambiguous or missing
mapping preserves the draft. Convert each legacy node explicitly, including
nodes in referenced subgraphs. The CLI can print a converted document for review:

```bash
ludus render-graph migrate-pipelines graphs/Main/rasterize.lurender.json \
  --manifest graphs/Main/main.lushader.json
```

The command writes only stdout (`--json` returns a `document` object). It does
not replace files or convert imported assets automatically.

In **Properties → Shaders** or **Edit Node** on the canvas, choose the new shader
language and click **Add**, then set the row's stage and shader ID. LUSL
(`.lusl`) is the default. Choose Slang (`.slang`) to create a Slang source in
the same package. The Editor registers each new program in the root
`.lushader.json`. Renaming a program keeps its source language. Template
instances copy the source languages used by the template. For a scene ray
pipeline with a custom payload, declare its layout in LUSL as described in the
[shader language guide](../modules/tooling/shader-language.md#render-graph-programs).
The initial `Program` value
receives a unique name from the node and shader IDs. Program IDs belong to the root
shader manifest and are shared across all imported graphs and configurations;
graph-local node names do not create separate program namespaces. Generated names
choose an available suffix on creation and shader-row rename, including when a
source file already occupies the suggested name. Select a shader row to inspect
and copy its full program ID above the table; shader cards also show it in their
tooltip. Rejected edits show their cause and repair instruction above the fields
in **Details**, preserving the accepted draft. To share a shader, enter an existing
program name with a matching stage. New sources appear immediately in **Source**;
**Save** writes them beside the manifest. Creation, manifest registration and node
assignments form one undo step. Completing an executable graphics or triangle ray
pipeline also registers its technique and pipeline recipe in the root manifest
in that same undo step, including pipelines in imported subgraphs. Recipe edits
retain existing recipes. Graphics passes in the same package can select different
vertex/fragment programs, including separate functions in one `.slang` source.
The editor registers an independent technique within the material/mode family
when a pair differs; legacy Raster assignments remain unchanged. In Shaders,
select the desired program IDs. To share one source with different entry points,
register separate programs in the manifest with the same `source` and different
`function` values, then select those programs on the nodes. The compiler preserves
these choices in both compiled headers and runtime packages. Adding a new shader
program automatically grows `budgets.programs` to the required count. You do not
need to edit the manifest first. A larger authored budget is retained. Budget changes, source
creation and node assignments share the same undo step and **Save** operation;
undo restores the previous budgets too. Reusing an existing compatible program
creates no additional program or budget change. Direct manifest edits and CLI
builds continue to enforce their declared budgets.
The build service's supported artifact ceiling and package file/byte limits still
apply. Exceeding the artifact ceiling names the manifest, program/profile counts
and supported limit, and preserves the complete draft. Reuse compatible programs,
remove unused shaders or reduce target profiles before retrying.
A new triangle ray pipeline needs three programs (`ray_generation`, `miss` and
`closest_hit`); each addition grows `budgets.programs` as needed. Ray callbacks
still share the single bounded ray technique.
To clean up the open package, choose **Edit → Remove Unused Shaders**, or
**Remove Unused Shaders** in the canvas context menu. The command checks every
loaded graph file and configuration (including disconnected nodes and unselected
subgraphs), and every technique in every loaded shader manifest. Techniques remain
authored build roots even when no node currently selects them; their programs survive.
Remove an unwanted technique explicitly in **Source** before running cleanup.

Unused program registrations are removed in one undoable draft edit, with the
`.lusl` and `.slang` sources that no remaining program uses, along with helpers
that only those sources include (for example a template's `hit_record.slang`). A file survives when
a remaining program registers it, a remaining graph or manifest field names it (a
traversal source or ray payload, for example), or a surviving source could include
it, directly or through other survivors. Builds resolve literal includes relative to
the including file and never through `..`, so besides its literal includes a source
can only reach files in its own directory tree; there, any file-name or module-name
mention, even in a comment, conservatively keeps the file. Sources removed in the
same edit cannot keep each other. Loose files that no removed source includes are
never removed. A computed include or an include outside the tracked snapshot in a
surviving source retains all source files while still removing unused registrations.
Programs with the same ID in different manifests are conservatively retained
if that ID is referenced anywhere in the loaded package. References outside the open
package are outside this scan; keep cross-package shared code outside package-owned
shader files. Malformed graphs/manifests or missing subgraphs stop cleanup without
changing the draft. The status line reports removed program/file counts.
**Undo** restores the edit; **Save** publishes removals after checking for external
file changes. Nothing is deleted from disk until Save.

Incomplete shader tables remain authoring drafts. Name/file conflicts or incompatible references
preserve the draft. Templates are starting points: vertex/fragment interfaces use
the manifest schemas; ray-generation, miss and closest-hit functions use the
renderer’s triangle ray interfaces. A new ray technique uses scene-aware callbacks:
closest-hit receives `SurfaceHit` and `SceneContext`, and its template demonstrates
`MaterialSample material = EvaluateMaterial(scene, hit)` and `material.BaseColor`.
The editor creates the shared `ScenePayload` source and manifest interface alongside
the callbacks. Raygen traces the camera ray once; the template displays material
color and adds no lighting estimator.

For a scene-aware ray pipeline, **Properties → Scene query budgets** sets the
maximum **Surface queries** (1–16) and **Visibility queries** (0–16) per camera
sample. The same controls are available from the canvas node's **Edit Node**
dialog with Properties hidden. Surface queries include the camera intersection;
camera plus one BSDF ray for direct-light MIS needs at least two. Visibility
queries count shadow tests; zero permits none. Exceeding either budget rejects
the sample rather than committing partial lighting.

The optional [line visibility](#find-the-visible-parts-of-a-segment) budget,
`line_queries` (0–8), has no Properties control yet: set it in the manifest's
`scene_interface`. Editing the other two budgets keeps it.

The optional `capture_visibility_queries` (from `visibility_queries` up to 256)
is the shadow-query budget of a frame capture. It also has no Properties control
yet. Interactive kernels keep `visibility_queries`. Only a capture profile build
links the larger budget:
- CMake builds it with `ludus_compile_render_graph(... CAPTURE_PROFILE_PACKAGE)`;
- the CLI rebuilds it from a published generation's saved sources, never newer
  edits, as the editor does before a graph capture:

  ```bash
  python -m ludus_tools --json render-graph capture-profile <build>/generations/<generation> <profile-build> <graph>.lurgcp --configuration <name> --project <project>
  ```

  A graph whose `capture_visibility_queries` equals `visibility_queries` (or is
  absent) compiles nothing and reports `"capture_profile": null`; its runtime
  package is then the capture package. The same tool options as `build` select the
  shader tools, including `--worker-socket`;
- the result is a `.lurgcp` package that only `RenderGraphPackage::DecodeCaptureProfile`
  admits, so viewports and runtime hosts refuse it;
- `RenderGraphCapture` runs it.

Raising **Visibility queries** above a declared capture budget raises the capture
budget with it. The measurements behind the 256 limit are in the
[frame capture design](../architecture/render-graph-frame-capture.md#phase-3-capture-budget-decision).

These budgets belong to the package's shared ray technique, so changing them
affects every scene-aware ray pipeline using it, including imported subgraphs.
Completed edits update the existing manifest interface as one undoable change;
**Save** publishes it and updates Live Preview. Legacy pipelines first need
**Enable Scene Materials**, described below.

Existing ray techniques keep their interface and authored sources. For a legacy
`ShaderMain(RayHit input)`, material tint is `input.Color.xyz`; full material
parameters are unavailable through `RayHit`. Select the ray pipeline and choose
**Enable Scene Materials** in its canvas context menu or Properties. This upgrades
the package's shared ray technique and all references in one undoable draft edit.
The builder adapts the original shaders without rewriting their sources or adding
project helper files. New stages use scene-aware callbacks; replace a legacy stage
when its shading needs `EvaluateMaterial(scene, hit)` and the full material properties.
The conversion reuses the existing program records, IDs and profile artifact slots.
It works with a full program budget and preserves the authored limits;
you do not need to edit the manifest before converting. **Save** publishes the manifest change.
Projects converted by older editors may retain a generated `scene_legacy_callbacks.slang`
helper that includes the original callbacks. The builder recognizes that generated
helper, supplies the renderer-owned `RayHit` declaration, and includes each callback
once from the pipeline wrapper. Replacing a callback can therefore retain its helper
include without recursively including itself. This compatibility step leaves project
files unchanged; customized helper declarations or directives are preserved without
automatic migration. The compiled program's `compatibility-sources.json` records the
staged helper text; the package's `sources/` retains the original source snapshot.
The Source interface panel describes the active interface and available material
fields. See [scene-aware ray shaders](#author-scene-aware-ray-shaders) for callback
and material contracts.

Other stages remain authoring drafts subject
to the execution limits below. Changing stage creates a new matching program and
retains the previous source for reuse. Removing a shader row retains its program and source for reuse.

In **Source**, **Shader API** shows the selected ray callback signature, its input
struct and nested field types. Scene callbacks also list material, light and
query function signatures, constants, and the current draft `ScenePayload`.
Declarations come from the renderer shader sources used by the graph compiler;
lookup requires no build. Type a field, type or function name in the search box;
**Enter** or **Next** advances through matches and wraps at the end. Refreshing
the same source preserves the reference pane's scroll position.

The version-2 node fields are:

| Field | Contract |
| --- | --- |
| `inputs` | Up to eight `{id, type, required}` records; stable port IDs and explicit connection requirements |
| `outputs` | Up to eight `{id, type, target, format, load, store}` records; `target` names a same-type input carrying the previous resource version |
| `shaders` | Up to sixteen `{id, stage, program}` records; `program` references an explicitly declared build-manifest program, not a guessed source filename |
| `state` | Graphics topology/cull/front/depth comparison/depth writes/blending/samples; compute `group_size` (scene compute passes use `{}`); ray tracing recursion/payload/attribute bounds |
| `invocation` | Graphics mode, vertex layout, material family and Scene/View input names; compute dispatch `dimensions`; scene compute and ray launch `dimensions` as `"ColorTarget"` or explicit `[width, height, 1]`, plus optional [`traversal`](#reuse-ray-callbacks-in-compute-pipelines) (`NativeQuery`, `TriangleLoop` or `ComputeBvh`) |

Input types include Scene, View, ColorTexture, DepthTexture, Buffer,
AccelerationStructure, Float32, Float2, Float3, Float4 and UInt32. Outputs are
resource versions (ColorTexture, DepthTexture or Buffer). Texture output formats
are RGBA8Unorm/Depth32Float; Buffer uses Bytes. These declarations do not establish
execution support or create a buffer/acceleration-structure provider. Outputs
still need compatible resources connected through their target inputs.

**Execution remains qualified by the current graph profile.** A complete graphics
node supports custom Scene/View and attachment port names while lowering to the
existing RendererStatic ColorAndDepth/DepthOnly implementation. The build checks
its exact vertex/fragment assignments and complete state against the authored
technique/recipe; settings are never silently ignored. Each admitted output's
format/sample count must match its connected target. Additional resources,
optional geometry/tessellation stages and unsupported state produce an explicit
capability error. Triangle ray pipelines execute through the
[authored ray profile](#execute-a-triangle-ray-pipeline) below. A Compute Pipeline
with a Scene input executes as a [scene compute pass](#author-scene-compute-passes)
in the same profile. Other compute settings can be authored and saved, but those
nodes remain outside this graph profile and report a capability error. Device capabilities
and the complete authored interface are checked before activation. Missing required shader assignments
produce IncompletePipeline; an invalid/pending candidate leaves the current
viewport generation intact. Blending/rasterization remain fields inside the
node; separate state blocks and stream output are deferred.

### Remove a template or library

Every graph file counts as a user of the programs it names, even a library that no
Subgraph node imports any more, so deleting only a template's Subgraph node frees
none of its files. To remove a template or any other library in one step,
right-click its Subgraph node on the canvas (or in the source tree) and choose
**Delete Subgraph and Library**; Properties need not be open. The one undoable edit:

- removes the node with its connections, layout position and configuration-output
  sources, like **Remove Node**;
- deletes the node's library graph, unless another graph file still names it, and
  any library that only deleted libraries imported. The root graph and graphs that
  nothing imports are never deleted;
- removes the programs that only the deleted libraries named, and frees their
  sources and helpers as **Remove Unused Shaders** does (above). Programs that
  other graphs or techniques name, settings, and other unused programs are left
  alone.

When another Subgraph node still uses the library, only the node is removed and the
status line names the graph that keeps the library. Failures, such as a malformed
graph elsewhere in the package, leave the draft unchanged and are reported in the
status line. **Undo** restores every file; **Save** deletes them on disk after the
usual external-change check.

## Upscaling presets

**Bilinear and MetalFX Spatial are executable** in the single-sample RGBA8
renderer profile. MetalFX Spatial requires a supported Metal device and the
system MetalFX framework. Other vendor presets remain authoring-only and report
a mapped `Capability` diagnostic when selected. No algorithm is substituted automatically. An unused preset can remain in a graph
without blocking its existing render path. Validation/build failure retains the
previously drawable generation.

Use **Create Node → Upscale — Bilinear** or **Upscale — MetalFX Spatial**
on the canvas, or **Upscale — … (draft)** for an unavailable vendor preset. The same choices are available in
Properties' Add Node picker. Both create the same version-2 supporting operation:

```json
{"id": "upscale", "kind": "Upscale", "algorithm": "dlss-sr"}
```

These are **node presets**, not complete renderer configuration templates. Each
preset inserts an unused, sized target group around the fixed interface for one algorithm; vendor work is owned by a
Renderer/RHI adapter rather than a user-authored ComputePipeline shader.
Select **Edit Node…** on the canvas or use Properties to change `algorithm`.
Changing temporal to spatial requires disconnecting any ports that would disappear;
the editor rejects the edit and preserves wires until that is done. Creation,
changes, wiring, removal, copy/paste, undo/redo and Save use the ordinary document
operations. Properties may stay hidden throughout canvas authoring.

| Algorithm identity | Preset | Interface |
| --- | --- | --- |
| `bilinear` | Bilinear (implemented) | Spatial |
| `dlss-sr` | DLSS Super Resolution | Temporal |
| `fsr-1` | FSR 1 spatial | Spatial |
| `fsr-2` | FSR 2 temporal | Temporal |
| `fsr-3` | FSR 3 upscaling | Temporal |
| `metalfx-spatial` | MetalFX Spatial (implemented on supported Metal devices) | Spatial |
| `metalfx-temporal` | MetalFX Temporal | Temporal |
| `xess-sr` | XeSS Super Resolution | Temporal |

All presets consume `color: ColorTexture` and
`destination: ColorTexture`, and expose `color: ColorTexture` as the written
version of the destination. The source texture determines input resolution; the
separate destination determines output resolution. Targets can use the existing
fixed or shared RenderSize policies. The canvas infers the output descriptor
from destination storage. No quality preset silently changes either resolution.

Temporal presets additionally declare the following required per-frame inputs:

| Input | Graph type | Intended adapter contract |
| --- | --- | --- |
| `depth` | DepthTexture | Current frame depth |
| `motion` | ColorTexture | Current-to-previous motion in RG; multiply by `motion_scale` to obtain render pixels, excluding projection jitter |
| `jitter_pixel` | Float2 | Current projection jitter in render pixels |
| `motion_scale` | Float2 | Per-axis conversion from encoded motion to render pixels |
| `exposure` | Float32 | Positive linear exposure multiplier |
| `reset` | UInt32 | Zero retains history; nonzero resets it, including camera cuts |

These names record a draft interface, **not an implemented native texture ABI**.
The current RGBA8 graph texture vocabulary cannot establish HDR or motion-vector
precision. Typed wiring checks remain active, including on unused branches. Vendor presets
do not allocate history or perform SDK resource/content validation. A future
adapter must qualify texture formats, color/exposure and depth conventions,
initialization, resource aliasing, dynamic extents, jitter/motion producers and
history lifetime before execution is admitted. The current raster profile does
not manufacture these temporal inputs. There is no automatic algorithm fallback.
Frame generation, ray reconstruction, driver overrides and SDK version selection
are separate work and are not represented by these super-resolution presets.

Thanks to NVIDIA, [DLSS Programming Guide](https://github.com/NVIDIA/DLSS/tree/main/doc),
AMD, [FidelityFX Super Resolution 2.3.3, Inputs](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-temporal/),
Apple, [MTLFXTemporalScaler](https://developer.apple.com/documentation/metalfx/mtlfxtemporalscaler),
and Intel, [XeSS Super Resolution Developer Guide](https://github.com/intel/xess/blob/main/doc/xess_sr_developer_guide_english.md),
for the spatial/temporal input distinction. Ludus adapts that distinction into a
shared draft interface; it does not copy their SDK implementations or imply
that their native contracts are interchangeable.

### Run MetalFX Spatial

Create **Upscale — MetalFX Spatial**, then wire the source renderer's stored color
output to `color` and the distinct output-sized target to `destination`. Route the
camera target and final presentation/export through that destination, as in the
bilinear workflow below. Its OutputSize and RenderSize providers use the same
**Project → Project Settings → Rendering resolution** output resolution and render scale controls.
Output width and height must each be at least the render dimensions; equal sizes
are allowed. Odd viewport dimensions follow the existing size-provider rounding.

Edit `color_processing` through **Edit Node…** on the canvas or Properties:

- **Linear** (default, including older nodes without this field): stored RGBA8
  channels represent linear light in [0,1]. Use with the ordinary linear raster path.
- **Perceptual**: stored channels already represent tone-mapped perceptual/sRGB
  values in [0,1]. Choose it when the source producer performs that encoding.

```json
{"id": "upscale", "kind": "Upscale", "algorithm": "metalfx-spatial", "color_processing": "Linear"}
```

Neither mode inserts tone mapping, display conversion or anti-aliasing. Apple
recommends perceptual input after tone mapping and an anti-aliased, noise-free
source; Spatial does not reconstruct temporal history or provide temporal AA.
The current graph adapter supports RGBA8 only, with one mip, layer and sample;
HDR formats and temporal inputs are outside this profile. Temporal MetalFX stays
an unavailable authoring preset.

Scaler setup can compile vendor pipelines, so Ludus prepares and reuses it between
frames. Scene and camera edits reuse the scaler; dimension changes prepare a new
attachment/effect generation before publication. Pending or failed replacements
retain the previous drawable view. Offscreen output is written directly; surface
output uses a private RGBA8 intermediate and the existing fullscreen composition
pass. There is no CPU image transfer or per-frame scaler creation. Framework-private
GPU allocation sizes are opaque; RHI resource-instance limits still apply.
Unsupported devices/backends report `Unsupported` at runtime without fallback.

Thanks to Kelvin Chiu / Apple, [“Boost performance with MetalFX Upscaling”,
WWDC22 session 10103](https://developer.apple.com/videos/play/wwdc2022/10103/),
spatial setup and frame encoding (3:39 and 9:16), for the integration, color
interpretation and effect-reuse guidance. MetalFX owns the reconstruction algorithm.

### Run a bilinear upscale

Create the Bilinear preset to add OutputSize, RenderSize, render-sized source
storage and an output-sized destination as one undoable group. The initial render
scale is 1/2. Wire the existing renderer as follows:

1. Connect `OutputSize.size` to `RenderSize.output` and the destination Target's
   `size`. Connect `RenderSize.size` to the scene color and depth Targets' `size`.
2. Render the scene into those smaller color/depth Targets. Replace the preset's
   raw `color.texture → upscale.color` connection with the renderer's **written
   color output**, which must retain initialized contents.
3. Connect the output-sized destination Target to `upscale.destination` and the
   upscaler's color output to Export or Present. The camera's target must name
   that final destination; its rendered camera route survives the upscale.
   Present additionally requires an imported presentation Target; the preset's
   destination starts as an ordinary offscreen Target for Export.
4. Use Project Settings → Rendering resolution to edit the exposed provider pair,
   or edit either provider through its canvas menu. Build and Preview the graph.

The pass samples the source with bilinear filtering, edge clamping and normalized
pixel-center coordinates, covering the complete destination. Both textures must
be distinct, single-sample RGBA8 images; the source must be initialized offscreen
color with one camera route. Fixed dimensions and viewport-relative fractions
both work. Odd render dimensions round up using the existing size-provider policy.
Equal source/output dimensions are permitted. The pass interpolates stored RGBA
channels; it does not apply tone mapping, color-space conversion, sharpening,
alpha conversion or anti-aliasing. It needs no depth, motion, jitter or history.
This initial profile does not expose HDR texture formats or temporal reconstruction.

The installed renderer composition recipe supplies the shader stages. Its sampler
is explicitly linear/clamp; ordinary viewport composition retains its own sampling
policy. Shaders, buffers and pipelines are prepared outside drawing and reused
across camera/scene edits and resize. Replacement source bindings become visible
with their Ready scene/resource generation; pending or failed preparation retains
the last drawable view. RHI tracks attachment-to-sampling dependencies and leases
through submission completion. No CPU image copy or GPU readback runs in the pass.

## Output and render resolution

Configure rendering resolution in the **project's saved render graph**. Select an
**OutputSize** or **RenderSize** node in Properties, or choose **Edit Node…** from
its canvas menu. These are renderer settings, saved and reviewed with the graph;
they are not machine preferences or shader compiler options. Separate graph
configurations can own different output sizes and render scales.

For everyday changes, open **Project → Project Settings → Rendering resolution**.
Choose the renderer configuration/provider pair, **Viewport pixels** or **Fixed
resolution**, and a **Render scale** preset or exact custom numerator/denominator.
The 100% preset uses 1/1. These controls edit the same nodes as the canvas;
Undo/Redo while focused in this section uses render-graph history. When several
RenderSize nodes share an OutputSize, editing that output changes all its consumers.

The built-in default renderer already exposes one pair (`outputSize` at Viewport
pixels, `renderSize` at 1/1), so its controls need no setup. An ordinary root
renderer with one color Target can use **Enable resolution controls** to add the
pair in one undo step. Fixed target dimensions are retained,
as are existing fixed/view-relative RenderSize dimensions and scale. Matching
fixed Targets (including depth) are wired to the new render provider. Custom or
ambiguous layouts are left intact with a setup message; expose the desired pair
on the canvas instead. Simply opening settings never creates or changes nodes.

**Save settings** saves the project descriptor and the active renderer's pending
graph edits. Editing the built-in default creates its project copy under
`graphs/Main/` on Save. The resolution values remain in the graph, so there is no
second resolution override in `ludus.project.json` or machine preferences.
Selecting another graph changes which providers these controls expose. Source-root
changes retain the existing save/discard confirmation for the previous renderer.
Lower render scale changes target sizing. Connect an explicit Bilinear Upscale
operation to reconstruct the full output; resolution controls do not insert passes
or make a vendor backend available.

- **OutputSize → Viewport pixels** follows the current viewport drawable in
  physical pixels, including display scaling and subsequent resizes. For an
  offscreen image or fixed resolution, choose **Fixed dimensions** and edit the
  pixel width and height.
- **RenderSize → From OutputSize** receives the output provider on its `output`
  input. Edit the adjacent multiply/divide controls for the render scale.
  **1/1** gives native resolution; **1/2** gives half the width and height.
  Each dimension uses `ceil(output × numerator / denominator)`, so 1921 × 1081
  at 1/2 becomes 961 × 541. Bounds are checked against the actual drawable at
  runtime, rather than the offline Plan's nominal reporting dimensions.

```json
[
  {"id": "outputSize", "kind": "OutputSize", "extent": "Viewport"},
  {"id": "renderSize", "kind": "RenderSize", "extent": "OutputSize", "scale": [1, 1]}
]
```

Connect `outputSize.size` to `renderSize.output`. Connect `renderSize.size` to
scene color/depth/motion Targets' `size` inputs, and `outputSize.size` to the final
output Target's `size` input. Those Targets use `"extent": "RenderSize"`, the
existing size-input representation. Both providers expose the existing
`RenderSize` graph value type, which can cross subgraph interfaces. Neither
provider allocates GPU storage or emits a GPU pass. Other targets, including
shadow maps, keep their independently authored dimensions.

New RenderSize nodes default to **From OutputSize**, with a 1/1 scale. Existing
fixed, texture-derived and view-relative RenderSize records retain their saved
behavior and controls. A derived RenderSize accepts fixed output dimensions or
the full viewport reference. A second already-scaled view reference is rejected;
this keeps output ownership explicit and avoids ambiguous repeated rounding.
A connected `output` input must be disconnected before changing the RenderSize
source policy. Rejected edits preserve the graph, wires and history.

Every **Upscale — … (draft)** preset now inserts one unused group: an OutputSize
provider, a RenderSize provider at 1/2, render-sized source targets, an output-sized
destination target and the Upscale node. Color, depth and motion sources use
RenderSize; destination uses OutputSize. Edit the two named size providers to
configure that preset. The entire insertion is one undoable operation, and IDs
are made unique when multiple presets coexist. The preset does not replace the
active renderer path or invent scene/motion producers. Its source targets need
authored render passes and its temporal values need per-frame providers.
Vendor execution remains explicitly unavailable as described above.

## Share render sizes

Use a **RenderSize** node when targets should share a resolution. Its
**Fixed dimensions** policy owns one width/height pair in pixels. Select each
Target's **extent > From size input**, then connect the size output to its new
`size` input. For example, this size node can drive both `color.size` and
`depth.size`:

```json
{"id": "scene_size", "kind": "RenderSize", "extent": [1280, 720]}
```

```json
[
  {"from": "scene_size.size", "to": "color.size"},
  {"from": "scene_size.size", "to": "depth.size"}
]
```

Targets using that input store `"extent": "RenderSize"`. Existing targets with
`"extent": [width, height]` keep their fixed dimensions and source representation.
Adding a RenderSize node or selecting **From size input** upgrades that graph's
draft to version 2. These edits, including size-mode changes, support undo/save.
Disconnect an existing size/texture input before switching its owner back to fixed
dimensions; a rejected edit preserves the connected policy. All controls and node
creation are also available from the canvas context menu with Properties hidden.

To derive a size from another texture, select the RenderSize node's
**extent > Match texture** policy (`"extent": "Texture"`). Connect a color or
depth texture output to its `texture` input. This reads dimensions rather than
pixel contents, so a Target's uninitialized `texture` output is sufficient. A
target consulted only for size metadata does not enter the GPU resource table.
Using a rendered texture output retains its producer dependency; connect the
underlying Target's output when only its declared dimensions are needed. Size
dependencies are explicit graph edges and cannot form within-frame cycles.

`RenderSize` is a graph value type available on version-2 subgraph inputs and
outputs. It is distinct from GPU textures/buffers and shader parameters, and it
cannot be an Export/Present or root configuration output. Subgraphs resolve sizes
through each caller's bindings. No size node allocates a GPU resource or creates
a shader program; the compiled Plan and generated SDK resources contain concrete
numeric nominal extents and, for view-relative targets, their scale policy.

Texture compatibility belongs to the operation using the texture. The current
color/depth raster operation requires equal attachment extents and sample counts;
GraphicsPipeline writable resources must match their declared format and pipeline
samples. The triangle ray profile requires a single-sample offscreen RGBA8Unorm
color target. Ray launch dimensions can follow the target or use fixed counts.
The canvas and Properties connection controls reject newly provable mismatches,
including ones resolved through nested subgraphs. The message names the operation,
dimensions or format/samples, and the repair. A size alone does not imply that two
textures have compatible formats, sample counts or usages.

Unbound subgraph inputs and incomplete drafts may not yet have a known size.
Bounded editor inference defers unknown contracts to build validation, which checks
the selected concrete graph instance. Existing unrelated draft problems do not
block an otherwise compatible new connection. This is not a universal same-size
rule for sampled textures; future resize/composite operations need their own
declared relationships. Adaptive resolution and arbitrary texture resampling remain
separate work.

Choose **Full view**, **Half view**, **Quarter view**, or **Custom view scale** in
the RenderSize node's extent control. The same controls are available from the
canvas node menu with Properties hidden. Half view scales both dimensions, so it
uses one quarter of the full-view pixel count. Custom scale is a positive integer
numerator/denominator; each component is at most 16384. The source representation is:

```json
{"id": "scene_size", "kind": "RenderSize",
 "extent": {"reference": "View", "scale": [1, 2]}}
```

The reference belongs to each viewport or export request, in **drawable pixels**
(after display scaling, before render scaling), rather than to the project or a
particular output texture. Each dimension resolves with integer ceiling; a
193 × 129 view at half size produces 97 × 65 attachments. A positive reference
always produces at least one pixel. Resolved dimensions above 16384 or the device's
attachment limit reject. Zero/minimized view sizes suspend new work and retain the
last view. Fixed targets ignore the reference, so a 1920 × 1080 export stays fixed
while the window changes. Independent graph instances supply independent references.

The compiler normalizes scale fractions, propagates them through texture metadata
and subgraph bindings, and retains them in generated plans/runtime packages.
Attachment compatibility compares policies as well as nominal dimensions: a fixed
320 × 240 image and a half-view image are not guaranteed to match. A ray pass
that returns an image to a view-relative target uses **Match color target**.
A [storage texture dispatch](#write-a-storage-texture-at-an-independent-launch-size)
can use a fixed launch with a view-relative texture.

For direct SDK use, pass the drawable width/height after the optional pool argument
to `RenderGraph::Initialize`. For `RenderGraphActivation`, call `Resize(width, height)`
before `Stage`. Supply an explicit reference for an offscreen export that uses a
relative policy; no global window is inferred. On a later view change, finish
outstanding export/readback consumers, call `Resize`, then `Update` with the current
World/camera extraction (even if the scene revision did not change), and `Poll`
between frames. `HasPendingResize` reports resource preparation. Repeated identical
requests reuse the pending candidate; a newer request supersedes it. Read the actual
published extent through `GetResourceDescription`.

Resize allocates a candidate attachment set and prepares its scene beside the
current one. It reuses existing shader/pipeline contexts, with no offline compiler,
source rewrite or shader variant. The replacement attachments and scene publish
together only when Ready. Pending or failed replacement keeps the old drawable
scene and the editor's last completed image; retired GPU resources follow the
existing RHI completion/pool ledger. The editor reads physical viewport dimensions
before its ordinary edit-preview cap, and updates target inspection dimensions
only after publication. Resolution changes create fresh ray jobs and reset their
accumulation. Fixed-capacity graph buffers retain their contents across resize. Pixel buffers
follow their connected RenderSize and stage zeroed replacement allocations when
capacity changes. Shaders must validate capacity and invalidate incompatible history; foreign
texture/history imports remain unsupported. See [ordered ray passes](#order-ray-passes-and-share-persistent-buffers).

## Expose finite choices on reusable nodes

Open a pipeline's **Details → Public Options**. **Add Option** declares an ID,
label, type (**Enum**, **Bool**, **UInt32** or **Float32**), target, allowed values
and default. Separate allowed values with commas; Boolean values are `true` and
`false`. **Apply Options** commits the declaration as one undoable draft edit.
Targets are existing scalar **Pipeline State** or **Invocation** fields, or a
shader row's program reference (`shaders.<shader ID>.program`). Resource ports,
node IDs, arbitrary JSON paths and shader text are outside this interface.

An option selects from its declared finite set. The current use's choice appears
above the declarations. **Default (value)** removes the override, so later author
default changes are inherited. A concrete choice remains an override even when it
equals today's default. Changing a choice changes only this use's saved record;
it never changes a shared subgraph's source or another instance. Save and rebuild
to apply it to rendering.

To publish a pipeline choice through a graph, right-click the graph canvas and
choose **Edit Exposed Options**. Declare the public option with a target such as
`shade.Quality`, where `shade` is the child node ID and `Quality` is its option ID.
The public type must match; its allowed values must be a subset of the child's.
This can forward through another Subgraph's public option, so nested libraries
retain an explicit public interface. In the parent graph, right-click the Subgraph
and choose **Show Details / Edit Node** to set its per-use choices. The same choices
are available in Properties. Enter the Subgraph to edit its authoring source.
Existing callers prevent removal or narrowing of an option when their overrides
would become invalid; reset those callers before changing the declaration.
Renaming a node updates exposed option targets in the same undo step.

Each declaration list and value list admits at most sixteen entries; an interface
admits at most 64 combinations across its independent choices. Prefer one named
mode over many independent Boolean switches. Numeric
values are bounded to one million in magnitude (UInt32 values are nonnegative).
These are build-time choices. They select existing shader programs and pipeline
fields; they do not inject raw preprocessor macros or synthesize shader programs.
Register alternate programs and their compatible techniques/recipes in the build
manifest before selecting them. Unused alternatives remain protected from
**Remove Unused Shaders**. Rename a program exposed as an allowed choice only
after removing that choice from its public interfaces. State and shader choices
remain subject to the selected execution profile: for example, the static raster
profile still rejects unsupported culling/blending state. An allowed-value list
does not expand backend capabilities. Only instantiated choices are lowered;
ordinary build budgets still limit compiled programs, recipes and artifacts.

The authored representation keeps defaults beside declarations and overrides on
uses. For example, on a pipeline whose fragment shader row is `pixel`:

```json
"options": [{
  "id": "Quality", "label": "Quality", "type": "Enum",
  "target": "shaders.pixel.program",
  "values": ["FastPixel", "QualityPixel"], "default": "QualityPixel"
}],
"overrides": {"Quality": "FastPixel"}
```

Its configuration can expose the same choice as `shade.Quality` by declaring
`"target": "shade.Quality"`. A Subgraph use then stores
`"overrides": {"Quality": "FastPixel"}` beside its `asset` and `configuration`.
Absent overrides inherit the selected configuration's defaults. Validation rejects
unknown IDs, incompatible forwarding, duplicate targets and values outside the
allowlist. Resolution copies the selected instance before graph lowering; library
records and source bytes remain unchanged.

## Execute a triangle ray pipeline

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

### Reuse ray callbacks in compute pipelines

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
query algorithm. Custom sources can access the selected World's packed geometry
and the existing `GraphBuffer0`/`GraphBuffer1` persistent storage slots, so preceding
compute passes can build an acceleration structure in authored Buffer resources.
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
with the [line query](#find-the-visible-parts-of-a-segment)). Its ray interval is closed: a hit exactly at the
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

### Qualify dedicated ray stages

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

### Support developers and players without RT hardware

The World viewport selects its renderer automatically. An authored project graph
with native-query raytracing passes runs only when the current logical device has enabled native
triangle acceleration structures, inline ray queries and the required compute
profile. Otherwise the viewport uses the engine's authored raster graph and keeps
rendering the current World and camera. A raster project graph continues to run as
a raster graph. The preview status identifies the selected renderer and explains
when hardware raytracing is unavailable on the current GPU/API.

Turn on **Force raster** in the viewport toolbar to draw the engine's default
raster graph instead of the selected project graph, whatever that graph contains:
a raytracing graph, a graph that traces rays in authored compute pipelines, or an
authored raster graph. Use it to exercise the raster path on RT hardware, or to
see a World whose inputs the project graph cannot draw, such as an Atmosphere,
which needs the default graph's clustered deferred programs. This is a local saved
viewport preference, restored with navigation settings; it does not edit the
project's graph or shader manifest. Turn it off to return to Automatic and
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

#### See which nodes cannot run here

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
| Desktop editor only | Ray tracing, compute and denoising never run in the browser editor | Open the project in the desktop editor |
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
[shared and view-relative render sizes](#share-render-sizes). Runtime launch coverage
follows the instantiated color extent; adaptive resolution remains separate work.

The profile admits up to four consecutive ray invocations per configuration, up to
eight distinct callback sets across a package's configurations, and the existing graph
mesh/item limits. Callback selection and invocation count are separate limits; switching
configurations does not spend another invocation in the active plan. Multiple invocations or persistent buffers require the scene callback interface. It rejects native ray payloads, recursive tracing, additional hit groups,
any-hit/intersection/callable stages, resources beyond the two persistent buffer slots and optional visibility/depth pair, masked/transparent or
deformed geometry and infinite-far cameras. A finite reverse-Z camera is drawn with
its exactly equivalent conventional camera, as described for the
[World viewport preview](#preview-a-cooked-generation). Color is the only produced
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


### Order ray passes and share persistent buffers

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

The first Buffer input in a node's input list binds `GraphBuffer0`; the second
binds `GraphBuffer1`. Both are `RWStructuredBuffer<uint4>`, with sixteen-byte words.
The compiler generates and checks their resource slots; author shaders do not
write descriptor annotations. Pack a reservoir into as many words as its schema
needs, using `asuint`/`asfloat` for floating values. Query `GetDimensions` and bound
all indices against the allocation's word count. A simple storage access is:

```slang
uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
uint4 previous = GraphBuffer0[pixel];
GraphBuffer1[pixel] = previous;
```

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

Without an [Accumulate node](#accumulate-ray-samples-explicitly), this profile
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

### Link one kernel per ray program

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
- **Format.** A package with per-program kernels is runtime package version 50
  (see [Edit and reload graphs](#edit-and-reload-graphs-rg3)). Older renderers
  reject it, so recook. Packages with one program, or with `"Merged"`, keep their
  earlier version and bytes.

The [wave-tracing template](#trace-scene-optical-connections) uses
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
[distant coherence widths](#distant-and-environment-emission)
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

To measure a kernel's SPIR-V size on a Mac, copy the staged graph inputs
(`<build>/modules/graphics/renderer/rg2-inputs/<graph>`) and set
`"profiles": ["spirv"]` in the copied manifest. Cook the copy with
`cmake/render_graph/build.py`, using the arguments from `build.ninja`, and read the
`.spv` sizes under the output package's `programs/` directory. The pinned
`spirv-val` is Linux-only, so for a scratch measurement only, cook with a copied
helper whose SDK-pin checks are removed.

#### Intel Mesa shader uploads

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

### Size an ordered Buffer from a shader struct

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

This layout allocates 8,208 bytes. The ordered buffer slots expose
`RWStructuredBuffer<uint4>` on native Metal and Vulkan. Keep pack and unpack
helpers beside the declaration so both passes share the same field order.
For this layout, `GraphBufferN[0]` is the header. Check the populated count in
the header before reading an edge, and bound all writes by `MAX_EDGE_COUNT`.
Wire the Buffer into the
producer and the producer's updated output into the consumer, with the same
paired **Load**/**Store** resource as for a fixed-byte Buffer.

### Access an ordered Buffer by port name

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
Existing positional writable bindings still work, so adopt the named interface
when you need it and change the shader body to use `Load` or `Store` as needed.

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
named Buffer access in both shaders. One legacy positional Buffer can keep
the first binding in the same configuration.

Use **Compute** invocation for the ray-generation reader on Metal, Vulkan,
and WebGPU. Include the shader profiles your project targets (`metal`, `spirv`,
and `wgsl`, respectively). For WebGPU, set traversal on every scene pass in the
configuration to **Compute BVH**. The WebGPU package binds the same structured
allocation as read/write storage in the writer and read-only storage in the
reader. Metal also supports a hardware ray reader.

Direct3D 12 currently lacks this ordered scene shader profile. WebGL 2 has no
compute or writable shader storage, so it needs an authored raster configuration.

In the LUSL reader, include `graph_resources.luslh` and
`scene_shader.luslh`. For an `EdgesData` table with capacity one, read the
record at index zero and pass its fixed-size weights array to the scene sampler.

```c
EdgesData edges = resources.Edges[0];
Edge first = edges.Edges[0];
uint32 sampledIndex = SampleSceneWeightedIndex(inout inoutQueries, edges.Weights);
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

### Author scene compute passes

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
Thanks to Mark Harris and Kyrylo Perelygin for the helper-call example in the
“Modularity” section of [*Cooperative Groups: Flexible CUDA Thread Programming*](https://developer.nvidia.com/blog/cooperative-groups/).

Runtime package version 21 stores reflected X/Y/Z dimensions after the six fixed
fields of every ray compute stage. All target artifacts for a role must agree.
Earlier packages retain their implicit 64×1×1 grouping. Cooked headers and runtime
packages dispatch the same reflected dimensions; device limits still apply.

Runtime package version 28 links ray kernels against a 240-byte ray uniform. Its
last 16 bytes name the dispatched tile region. A frame capture can then submit
each sample as row bands, below the GPU timeout; see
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
[scene shader API](#read-surfaces-sample-sources-and-trace-visibility):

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
declares `GraphBuffer0/1` and `GetGraphPassIndex()`. The cooked plan and runtime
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
   [Expand Scene Bundle](#connect-or-expand-a-scene-bundle) to connect only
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

### Read a color texture from an earlier pass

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

<a id="write-a-storage-texture-at-an-independent-launch-size"></a>

### Write a texture by port name from a ray shader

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

<a id="select-emitters-per-screen-tile"></a>

### Trace rays in a buffer-only scene dispatch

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

### Select emitters per screen tile (tiled vbuffer NEE)

The **Tiled vbuffer NEE — many-light direct lighting** template (`tiled-vbuffer-nee`)
amortizes emitter importance over screen tiles. Scoring every emitter triangle for
every pixel costs O(emissive triangles) per sample; this template scores each emitter
once per 16 × 16 tile and leaves the pixel an O(log emitters) CDF lookup. Create it from
**New Render Graph → Template**, the CLI command above, or **Apply Configuration
Template...** (also in Quick Add), which inserts the `TiledVbufferNee` configuration with
the [visibility template ports](#raster-first-hits-and-secondary-rays).

The library holds the visibility raster producer, one `table` **Buffer**
(`bytes_per_pixel: 32`, `extent: "RenderSize"`) and three visibility-driven ray
passes. The table chains `table.buffer → tiles.table → prefix.table → shade.table`
and binds `GraphBuffer0` in each pass:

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

#### Profile tile preparation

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

<a id="run-the-three-pass-restir-di-example"></a>

### Use the built-in ReSTIR DI template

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
| `initial` | `main_shaders/initial.slang` | Generate eight mesh-light candidates and write initial RIS into scratch |
| `temporal` | `main_shaders/temporal.slang` | Read old history, merge with this pixel's initial RIS, update scratch in place |
| `shade` | `main_shaders/spatial.slang` | Read scratch neighbours, write history, test final visibility and output radiance |

All three use `generate.slang` and `miss.slang`. The ray-generation callback
copies `RayLaunch` into the shared payload and traces the camera ray once, so the
closest-hit callbacks have the pixel/extent and current receiver. Misses clear
the current pass's destination record. Emissive primary hits retain their authored
emission; misses return black, matching the supplied direct-light estimator's
registered-mesh-emitter scope. Analytic lights, environment lighting, indirect
bounces and the old separate BSDF-light sampler are not included.

Use **Buffer** nodes for this ordered profile. Its fixed shader resources are
`RWStructuredBuffer<uint4> GraphBuffer0` and `GraphBuffer1`; this is distinct from
the single-job **StructuredBuffer** schema profile. `reservoir.slang` defines a
named logical `Reservoir` and explicitly encodes it into four sixteen-byte words
per pixel, preserving full binary32 barycentrics and weights:

| Word | Contents |
| --- | --- |
| 0 | Light triangle index, two barycentrics, finalized normalization weight |
| 1 | Effective candidate count, receiver triangle index, two receiver barycentrics |
| 2 | View direction in world space, layout/version tag |
| 3 | Scene generation and image extent |

The graph always connects **history first** and **scratch second**, binding them
to `GraphBuffer0` and `GraphBuffer1` respectively. Its exact buffer-version wires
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
remain in `emitter_sampling.slang`. All RIS densities use area measure:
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
limits are named constants in `reservoir.slang`; tune distance in your scene's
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

Created template shaders are project-owned copies. Upgrading the SDK updates the
built-in template for future imports, but does not overwrite those copies. To
upgrade an existing package, save and close its graph in the editor, then use the
updated SDK's CLI (preview first):

```bash
ludus --json render-graph update-template graphs/Main/main.lushader.json
ludus --json render-graph update-template graphs/Main/main.lushader.json --apply
```

This operation recognizes shipped initial-RIS callbacks and the shipped alias
helper by exact content hash. It updates standalone and imported/prefixed programs
and publishes the emitter selector and initial-reservoir helper before replacing
an older callback. The JSON report lists customized callbacks for manual adaptation.
A conflicting helper aborts the update. Backups preserve relative paths under
`out/template-updates/restir-initial-sampling-v4/`. Earlier backups are retained.
Repeated application is harmless; a missing helper beside an already-current
callback is repaired. Failed publication rolls back this operation's writes if
those bytes have not changed externally. Keep the graph closed during the update,
then reopen it and rebuild so the editor captures the updated include closure.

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

### When template names are already in use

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

### Use stochastic pairwise MIS for large spatial kernels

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

#### Use the method in custom shaders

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

### Run the production ReSTIR DI configuration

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

### Use the built-in Guided ReSTIR FG+ template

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

#### Glossy camera parity and physical receiver edge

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

### Use the built-in ReSTIR GI template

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

| Pipeline node | Function | Buffers (`GraphBuffer0`, `GraphBuffer1`) | Work |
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

### Use the conditional ReSTIR template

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

<a id="use-the-compute-ray-tracing-template"></a>

### Use the simple triangle-loop template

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

### Use the compute ray-tracing template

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
the [ReSTIR DI configuration](#run-the-three-pass-restir-di-example), and the same
rules for libraries, the root canvas, undo and Save. The package requires a native
Metal or Vulkan profile.

Both pipeline nodes expose a `Traversal` [public option](#expose-finite-choices-on-reusable-nodes)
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
`hits.buffer → primary.hits → shade.hits` and binds `GraphBuffer0` in both passes.
The main graph ends in **Accumulate → ToneMap → Export**; both fuse into the shade
pass.

| Pipeline node | Kernel source | Work | Queries |
| --- | --- | --- | --- |
| `primary` | `main_shaders/primary.slang` (`TracePrimaryHit`) | Call `TraceAndStorePrimaryHit`: draw a subpixel jitter, trace the camera ray and write the hit record. Returns `float3(0)`. | One surface query |
| `shade` | `main_shaders/shade.slang` (`ShadeRecordedHit`) | Rebuild the recorded surface with `LoadPrimaryHitSurface`, then return the surface emission plus one light sample: `SampleLight` chooses and samples it, `TestVisibility` traces the shadow ray from the surface, and `EvaluateStandardBsdf` weights it. A miss returns `EvaluateEnvironment`. | One visibility query |

The passes share the engine's [primary hit records](#share-primary-hit-records-between-passes):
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
[ReSTIR DI](#run-the-three-pass-restir-di-example) or
[tiled vbuffer NEE](#select-emitters-per-screen-tile) for many-light scenes. Because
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

### Compare light and BSDF sampling with MIS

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

### Resample many area lights with projected solid angle sampling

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

### Compare BRDF importance sampling for polygonal lights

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

### Sample a directional luminaire with slice sampling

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

### Preview two rough reflections with slice sampling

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
`main_shaders/rough_pair_transport.slang` in the generated package.

Use **Capture** in the **Reference** window to read the linear estimate for either graph
configuration. The [CPU/GPU benchmark](benchmark-scenes.md#coupled-two-rough-reflection-sampler)
shares the transport code. Its equal-time measurements use a workgroup
cache. The authored graph uses two ordered passes and a graph Buffer, so
those timings do not measure this template's dispatch or buffer costs.

### Render partially coherent diffraction

The **Steinberg — partially coherent diffraction** template
(`steinberg-plt`) renders surface diffraction of natural light with the
framework of Shlomi Steinberg and Ling-Qi Yan,
[*A Generic Framework for Physical Light Transport*, ACM TOG 40(4), article 139, SIGGRAPH 2021](https://doi.org/10.1145/3450626.3459791).
In that framework light carries two-point spatial coherence, and a light source's
size sets how coherent its light is. A diffracting surface's colors depend on that
coherence: a small source gives a sharp spectrum and a large one blurs it. The
template follows the paper's own renderings (§8.1, §8.4). Smooth metals become
sinusoidal gratings shaded with the paper's Eq. (42), and every other surface is
shaded classically. Create it from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Plt --template steinberg-plt --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. The package requires a native Metal or Vulkan ray
profile; a `wgsl`-only package is rejected with a `Capability` diagnostic.
**Apply Configuration Template...** and Quick Add also offer the `SteinbergPlt`
configuration. It has `scene`, `view` and `color` inputs, a required `color` output
and optional `geometric` and `coherence` outputs.

A primary-hits pass records each pixel's surface in a 32-byte hit record, as in the
[MIS template](#compare-light-and-bsdf-sampling-with-mis). Three passes then shade it
with the same random numbers:

| Pipeline node | Function in `main_shaders/shade.slang` | Image | Output |
| --- | --- | --- | --- |
| `shadeWave` | `ShadeWave` | Gratings in wave optics: Eq. (42), spectrally | `color` → `output` (Accumulate, ToneMap) |
| `shadeGeometric` | `ShadeGeometricOptics` | The same gratings in the geometric-optics limit (Appendix B) | `geometric` → `geometricOutput` (Accumulate, ToneMap) |
| `measureCoherence` | `MeasureCoherence` | Spatial coherence radius of the incident light (Definition 5.1) | `coherence` → `coherenceOutput` (Accumulate only) |

The viewport shows the wave-optics image first. Compare it with `geometricOutput`
to see what diffraction adds, as the paper's Fig. 8 compares its "wave" and
"geometric" copper bars.

#### Make a grating and a natural light source

- **Gratings.** A surface is a grating when its material is a metal: the conductor
  model, or metallic-roughness with `Metallic` of at least 0.5. Its roughness must
  also be at most `PLT_GRATING_ROUGHNESS_MAXIMUM`; Ludus's smallest roughness,
  0.045, qualifies. Its height is `a sin(2πx / period)` across the grooves. The
  grooves follow the mesh tangent, or world +X projected onto the surface when the
  mesh has no tangents, or world +Z where +X is normal to the surface.
- **Natural sources.** Directional, point and spot lights are the paper's spherical
  natural sources (§5). A point or spot light has radius
  `PLT_POINT_SOURCE_RADIUS_MILLIMETERS`; a directional light has angular radius
  `PLT_DIRECTIONAL_SOURCE_ANGULAR_RADIUS`, the sun's by default. Mesh emitters and
  the environment light a grating with their actual shape.
- **Brightness.** A small source's peak radiance is very large: a 1 mm source has
  about a million times the radiance of a 1 m one of the same intensity. Its
  spectrum therefore outshines the diffusely lit walls, as a sun glint does. Lower
  the light's intensity, or the ToneMap exposure, to see the spectrum's colors.

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `PLT_GRATING_PERIOD_NANOMETERS` | `740` | `400`–`8000` | Grating period, comparable to a DVD's 0.74 µm track pitch |
| `PLT_GRATING_AMPLITUDE_NANOMETERS` | `80` | `0`–`500` | Height amplitude `a`; `0` is a flat mirror |
| `PLT_GRATING_ROUGHNESS_MAXIMUM` | `0.05` | `0`–`1` | Roughest metal shaded as a grating |
| `PLT_POINT_SOURCE_RADIUS_MILLIMETERS` | `5` | `0.01`–`1000` | Natural source radius of point and spot lights; the largest of the paper's Fig. 8 sources is 1 cm across |
| `PLT_DIRECTIONAL_SOURCE_ANGULAR_RADIUS` | `0.004653` | `0.00001`–`0.5` | Angular radius of directional lights, in radians (the sun) |
| `PLT_COHERENCE_WAVELENGTH_NANOMETERS` | `550` | `380`–`780` | Wavelength of the coherence output |
| `PLT_COHERENCE_DISPLAY_MICROMETERS` | `100` | `0.1`–`1000000` | Coherence radius that the coherence output shows as white |

World units are metres. Change the settings in Properties or with the canvas's
**Edit Graph Settings...** action, as for the
[ReSTIR DI template](#use-the-built-in-restir-di-template).

#### What the passes compute

The sources in `main_shaders/` cite the paper's equations at each step.

- **Coherence of natural light** (`natural_light.slang`). Definition 5.1 makes the
  degree of coherence of a sphere of radius ρ seen from distance `r` vanish first
  at `r_c = 4.4934 r / (k ρ)`. The coherence output writes this radius at each
  surface for the selected light, divided by `PLT_COHERENCE_DISPLAY_MICROMETERS`
  and averaged over light selection. It is zero where that light is occluded, and
  zero for the environment, which counts as incoherent. A mesh emitter's sphere is
  the bounding sphere of its triangles. For sunlight at 0.5 µm this gives the
  paper's 77 µm (§5.1).
- **Diffraction by the grating** (`grating.slang`). Eq. (42) convolves the
  surface's frequency response `T²` (Eq. (43)) with the Fourier transform of the
  incident light's coherence. For a sinusoid, `T²` has one peak per diffraction
  order `m`, where the grating equation `w_i,par + w_o,par = m (λ / period) g` holds.
  Its weight is `J_m(A_m)²`, with `A_m = k a (cos θ_i + cos θ_o)`; the Jacobi–Anger
  expansion gives these peaks. By the van Cittert–Zernike theorem, the coherence's
  transform is the source's angular brightness. For the uniformly radiating sphere
  it is `sqrt(1 − (q / q₀)²)` across its disk of angular radius `q₀`. So each order
  shows an image of the source at the wavelength that the grating equation sends
  toward the viewer. These closed forms are derived from the paper's equations; the
  paper does not print them.
- **Spectral camera** (the renderer's `spectral_sensor.slang`, which the
  [wave-tracing template](#spectral-optical-connections) and spectral reference
  captures share; the CPU oracle reads the same constants). The full-range sampler
  draws wavelengths uniformly over 380–780 nm. Both Steinberg templates evaluate the CIE 1931 2° observer using the multi-lobe fit in
  [Wyman, Sloan and Shirley, §2.2, Eq. (4)](https://jcgt.org/published/0002/02/01/paper.pdf#page=4).
  To form the camera response, they convert XYZ to linear sRGB at each wavelength,
  clip negative channel sensitivities to zero for accumulation, and scale each channel
  so a unit equal-energy spectrum reads as white.
  Scene emissions and reflectances use a three-band spectrum. White gives a flat
  spectrum. Other linear RGB inputs round-trip within numerical precision when all
  three computed band values are nonnegative. A saturated input such as pure red
  needs a negative green-band value. The shader clips that value to zero, so the
  camera reads back some green.
- **Estimators** (`shade.slang`). For a directional, point or spot light, every
  order is integrated over the band of wavelengths in which it sees the source's
  disk, with four stratified wavelengths per band. For a 1 mm source that band is
  about a nanometre wide; drawing wavelengths across the whole range would rarely
  find it. Mesh emitters and the environment are reached by one ray along an order
  sampled near its expected efficiency. The geometric pass replaces the orders with
  mirror facets of the same sinusoid: slopes `s = (2πa / period) sin θ`, θ uniform.
  For a delta light it integrates over the slopes whose reflection can reach the
  source; for extended sources it traces one sampled facet.

Each invocation makes at most one surface query and one visibility query, so the
technique declares `surface_queries: 1` and `visibility_queries: 1`. New shader
programs have `SteinbergPlt`-prefixed IDs and sources under
`steinberg_plt/main_shaders/`. The settings join the manifest's Graph settings,
and existing values are kept.

Departures from the paper, also listed in the sources:

- Polarization is ignored. Eq. (42) applies the Church polarization factors; the
  template is scalar and multiplies each order by the material's unpolarized Fresnel
  reflectance. Orders are not renormalized, so, as in Kirchhoff scattering, their
  efficiencies sum to one only approximately.
- Only light that reaches a grating directly from a source is diffracted. The paper
  traces from the light sources with a bidirectional path tracer, so its light also
  diffracts after other bounces (§8.4); this template gathers from the camera.
  Participating media (§8.3) are not supported.
- Delta lights remain points for shadow rays and for classical surfaces; only the
  grating sees their natural-source disk.
- The geometric-optics comparison ignores shadowing and masking between facets, as
  Kirchhoff scattering does.

A small source's features can be smaller than a pixel. At the default 5 mm and
about a metre away, the mirror glint of a point light is a few milliradians
across, and pixel jitter hits it in only a few samples: such glints converge
slowly at low resolution. A larger radius gives larger, less colorful features.
The traced estimate for extended sources draws one wavelength per sample, so its
diffraction colors converge more slowly than a delta light's.

Evidence, from `ludus_render_graph_ray_tests` (`[steinberg-plt]`) on Metal, in the
Cornell room with its back wall replaced by a white-metal grating at the default
740 nm period and 80 nm amplitude:

- **Dispersion.** Under a 20 mm point source, the first diffraction order is a
  spectrum down the back wall, violet above red, with a mean saturation of 0.89
  over its bright pixels after 256 samples. Geometric optics shows a white streak
  there instead, at most 0.04 saturated.
- **Coherence.** A 200 mm source, whose light is coherent over a radius ten times
  smaller, blurs the same spectrum to a mean saturation of 0.61, as the paper's
  Fig. 8 shows for its largest source.
- **Short-wavelength consistency.** With zero amplitude, the wave and geometric
  images are byte-identical under both the ceiling area light and the point
  source. The mirrored white ceiling light reads (246, 246, 246), so the spectral
  camera and the uplift preserve white.
- **Sunlight.** Under a directional light with the sun's angular radius, the
  coherence output reads 84.5 µm at 550 nm on the back wall: the paper's 77 µm
  scaled from 500 nm. A floor parallel to the light reads zero.

Vulkan has not been run for this template.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/steinberg_plt/main.lurender.json).

### Render practical physical optics

The **Steinberg — practical physical optics** template
(`steinberg-physical-optics`) path traces with the beams of Shlomi Steinberg,
Pradeep Sen and Ling-Qi Yan,
[*Towards Practical Physical-Optics Rendering*, ACM TOG 41(4), article 132, SIGGRAPH 2022](https://doi.org/10.1145/3528223.3530119).
Each beam carries a Stokes vector (its radiance and polarization) and the
anisotropic Gaussian spatial coherence of each transverse component
(Definition 3.1). Surfaces scatter beams with the paper's wave BSDF, which
diffracts light by the surface's power spectral density, blurred by the light's
coherence. Unlike the [`steinberg-plt` template](#render-partially-coherent-diffraction),
every surface is a coherence-aware material and light is followed over several
bounces. Create it from **New Render Graph → Template**, or with the CLI:

```bash
ludus render-graph new graphs/Optics --template steinberg-physical-optics \
  --output offscreen --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. Every pass issues native ray queries, so the template
requires native ray tracing; a `wgsl`-only package is rejected with a `Capability`
diagnostic. **Apply Configuration Template...** and
Quick Add also offer the `SteinbergPhysicalOptics` configuration. It has `scene`,
`view` and `color` inputs, a required `color` output and optional `radiometric` and
`coherence` outputs.

A primary-hits pass records each pixel's surface in a 32-byte hit record, as in the
[MIS template](#compare-light-and-bsdf-sampling-with-mis). Three passes then trace
the same camera paths with the same random numbers:

| Pipeline node | Function in `main_shaders/shade.slang` | Image | Output |
| --- | --- | --- | --- |
| `shadeWave` | `ShadeWave` | Paths evaluated with beams: coherence, polarization and the wave BSDF | `color` → `output` (Accumulate, ToneMap) |
| `shadeRadiometric` | `ShadeRadiometric` | The same paths evaluated classically: unpolarized, with D in its coherent limit | `radiometric` → `radiometricOutput` (Accumulate, ToneMap) |
| `measureCoherence` | `MeasureCoherence` | Characteristic coherence length of the light at the first surface | `coherence` → `coherenceOutput` (Accumulate only) |

The viewport shows the wave-optics image first. Compare it with
`radiometricOutput`, as the paper's Fig. 13 compares its renderer with a
radiometric one.

#### Materials, lights and coherence

The template maps the scene's materials onto the paper's (§4.1):

- **Rough surfaces** are the Gaussian surfaces of §4.1.1, with a direct
  (specular) lobe and a scattered lobe whose D is Eq. (28). Conductors use the
  material's complex index. A metallic-roughness metal's index comes from its base
  color through Ole Gulbrandsen's
  [artist-friendly metallic Fresnel](https://jcgt.org/published/0003/04/03/), with
  the edge tint equal to the base color. Dielectrics use `PO_DIELECTRIC_ETA`, or
  the coating index of a coated-diffuse material.
- **Diffuse bases.** A dielectric's base is the perfectly diffuse surface of
  §4.1.2, weighted by the interface's transmittance. The diffuse material model has
  no interface.
- **Gratings.** Metals at or below `PO_GRATING_ROUGHNESS_MAXIMUM` are the
  sinusoidal gratings of §4.1.3, with orders `|n| ≤ PO_GRATING_ORDER_MAXIMUM`. The
  grooves follow the mesh tangent, as in the `steinberg-plt` template.
- **Roughness.** The paper parametrizes a Gaussian surface by its rms height `q`
  and correlation length `σ_s`; the scene gives a GGX alpha `α`. The template
  chooses `σ_s` so that the coherent lobe's half-vector spread is `2α` at 550 nm,
  and `q = √α · PO_RMS_HEIGHT_AT_FULL_ROUGHNESS_NANOMETERS`. Smooth surfaces keep
  most of their direct lobe; rough ones scatter it (Eq. (22)).

Light sources emit natural, unpolarized light (§4):

- **Radiators.** Mesh emitters, point and spot lights are small radiators of area
  `A` emitting into a solid angle `Ω`. By Eq. (25) their light's coherence length
  is `(r / k) √(2πΩ / A)` after a distance `r`. With the paper's `A = 1 mm²` and
  `Ω = 1 µsr`, that is about 0.2 µm per metre at 500 nm: artificial light is weakly
  coherent, and a grating's orders blur (the paper's Fig. 10).
- **Directional lights** are sunlight, coherent over `PO_SUN_COHERENCE_MICROMETERS`
  at 550 nm, about 50 µm (§4).
- **The environment** arrives with the coherence of the least coherent light the
  template renders: a radiator after `PO_ENVELOPE_DISTANCE_CENTIMETERS` at 380 nm.

| Graph setting | Default | Range | Meaning |
| --- | --- | --- | --- |
| `PO_RADIATOR_AREA_SQUARE_MILLIMETERS` | `1` | `0.001`–`1000` | Radiator area `A` of mesh emitters, point and spot lights |
| `PO_BEAM_SOLID_ANGLE_MICROSTERADIANS` | `1` | `0.001`–`1000000` | Beam solid angle `Ω` |
| `PO_SUN_COHERENCE_MICROMETERS` | `50` | `0.1`–`10000` | Coherence length of directional light at 550 nm |
| `PO_LONGITUDINAL_COHERENCE_MILLIMETERS` | `1` | `0.001`–`1000` | `σ_zz`, the coherence length along the beam |
| `PO_ENVELOPE_DISTANCE_CENTIMETERS` | `10` | `0.1`–`100000` | Distance that defines `σ_min`, the least coherent light (sampling envelope and environment) |
| `PO_RMS_HEIGHT_AT_FULL_ROUGHNESS_NANOMETERS` | `250` | `0`–`10000` | Rms height `q` of a surface with roughness 1 |
| `PO_DIELECTRIC_ETA` | `1.5` | `1`–`4` | Refractive index of dielectrics |
| `PO_GRATING_ROUGHNESS_MAXIMUM` | `0.05` | `0`–`1` | Roughest metal shaded as a grating |
| `PO_GRATING_PERIOD_NANOMETERS` | `740` | `400`–`8000` | Grating pitch `Λ` |
| `PO_GRATING_HEIGHT_NANOMETERS` | `160` | `0`–`1000` | Grating height `b` (Eq. (33)) |
| `PO_GRATING_ORDER_MAXIMUM` | `3` | `0`–`8` | Highest rendered order `N`; the paper renders orders up to ±3 |
| `PO_PATH_VERTICES` | `3` | `1`–`3` | Scattering events per camera path |
| `PO_CAMERA_POLARIZER` | `false` | | Put a linear polarizer in front of the camera |
| `PO_CAMERA_POLARIZER_ANGLE_DEGREES` | `0` | `0`–`180` | Polarizer axis, from the image's right towards its up |
| `PO_COHERENCE_WAVELENGTH_NANOMETERS` | `550` | `380`–`780` | Wavelength of the coherence output |
| `PO_COHERENCE_DISPLAY_MICROMETERS` | `100` | `0.001`–`1000000` | Coherence length that the coherence output shows as white |

World units are metres. Radiators give coherence lengths below a micrometre, so
lower `PO_COHERENCE_DISPLAY_MICROMETERS` to about `1` to see them in the coherence
output; at the default, only sunlight shows.

#### What the passes compute

The sources in `main_shaders/` cite the paper's equations at each step;
`wave_optics.slang` holds the scene-free formalism.

- **Paths** (§4). Each pixel traces one camera path of up to `PO_PATH_VERTICES`
  scattering events. Every vertex draws one lobe of its material, connects to one
  light and continues along a direction from that lobe. Light found by the
  continuation is weighted against the connection by the power heuristic.
  Directions come from the maximally incoherent envelope of Eqs. (23), (24) and
  (31): two Gaussians in the half-vector analogue `h`, independent of the light's
  coherence. Only when a light-to-camera path is complete is it evaluated with
  beams, from the light towards the camera, as the paper does.
- **Beams** (Definition 3.1, Eq. (25)). A beam's shape matrices are
  `(r / k)² θ` across it and `σ_zz²` along it; `θ` stays constant on
  propagation, so only the distance `r` grows.
- **Scattering** (Eqs. (16), (20), (22), (29)). Each transverse component is
  diffracted by D with its own shape matrix, rotated to the surface and restricted
  to its plane. The Fresnel Mueller matrix then acts in the s/p frame. The scattered
  shapes are rotated and deformed by `U`, whose Hessians come from five extra
  Fresnel evaluations, as in the paper. A grating's D sums its orders' Gaussians,
  each weighted by `J_n(υ)²` (Eq. (34)).
- **Spectrum.** Four hero wavelengths per path, with the `steinberg-plt` camera and
  RGB uplift. A grating lit directly by a point, spot or directional light is
  integrated over each order's wavelength window instead, because a coherent order
  lights a pixel over only about a nanometre of wavelengths.

Each invocation makes at most three surface queries and three visibility queries.
New shader programs have `SteinbergPhysicalOptics`-prefixed IDs and sources under
`steinberg_physical_optics/main_shaders/`.

Departures from the paper, also listed in the sources:

- Camera paths with next-event estimation replace the paper's bidirectional
  tracer. Birefringent slabs (§4.1.4) and transmission are not rendered; glass
  (dielectric) surfaces keep their own IOR over a black base, so only their
  reflective interface appears. Four hero
  wavelengths replace the paper's 16 spectral samples.
- The paper's D scales with `q²` and its pBSDF with `1/λ²`, which do not combine
  into a dimensionless BRDF. D is normalized to a unit-integral Gaussian in `h / k`,
  so the scattered lobe carries `1 − α_direct` of the light (Fig. 5 requires energy
  to be conserved). The same normalization makes Eq. (32) the Lambertian BRDF.
- Eqs. (29), (30) and (57) give the frame's `x` component `|f_pp|²`, so `x` is the
  p axis; §4.1.1's text names the axes the other way round.
- Eq. (18) normalizes `U` by `|Ũ⁻¹|`; the template normalizes it to unit
  determinant, as the text says. Where binary32 cannot resolve the Fresnel
  intensity's curvature, the Hessian's eigenvalues are raised to the resolvable
  bound, and their ratio is capped at 100.
- Eq. (16) scales `S₂` and `S₃` by D of the ½ component, which can leave a degree
  of polarization above one. The template enforces Eq. (9) after every interaction.
- The roughness mapping, the dielectric's diffuse base, the metallic-roughness
  index and the sunlight coherence at 550 nm are the template's choices; the paper
  does not define them for these inputs.
- Point and spot lights are radiators for coherence and points for visibility.

`D` and the sampling envelope are evaluated in a basis aligned with the beam's
projected direction, where the `10⁸` longitudinal variance adds to one matrix
element only. In the surface's own axes, binary32 loses the lobe's narrow
direction to cancellation.

Expect noise. With the paper's settings, `σ_min` makes the envelope almost
uniform over the hemisphere, so glossy lobes and gratings reached by continuations
converge slowly, as the paper notes for its gratings (§5). Raise
`PO_ENVELOPE_DISTANCE_CENTIMETERS` for a narrower envelope; any value is unbiased.

Evidence, on an Apple M5 GPU with Metal:

- **Scattering core.** The CPU oracle (`steinberg_physical_optics_oracle.cpp`)
  checks Eq. (29) at Brewster's angle, the coherence of sunlight and of radiators,
  the energy of D at two coherences (within 0.1%), the conserved coherence area
  under Eq. (20), Eq. (34)'s Bessel weights and the envelope's unbiasedness. The
  template's `wave_optics.slang` matches the oracle on 64 random cases on the GPU
  (`[steinberg-physical-optics][parity]`), with radiances within 0.2%.
- **Diffuse room.** In the Cornell room with every material perfectly diffuse,
  the wave and radiometric images are byte-identical after 64 samples, as Eq. (32)
  predicts.
- **Sunlight.** The coherence output reads 127 of the expected 127.5 for 50 µm
  shown per 100 µm; a floor parallel to the light reads zero.
- **Coherence blurs a grating.** With the back wall a white-metal grating and a
  point light 1.9 m away, a radiator of 0.001 mm² (coherent over about 13 µm)
  shows the first order as a spectrum on the centre columns, violet above red,
  with only 4 bright pixels elsewhere on the wall. The paper's 1 mm² radiator
  (about 0.4 µm) spreads the orders over 88. The radiometric image shows no
  spectrum.
- **Polarization.** In a glossy room, the mean radiances behind polarizers at 0°
  and 90°, 0.129 and 0.126, add up to the unpolarized 0.252 within 1.3%. The
  radiometric images are unpolarized.

Vulkan has not been run for this template. The native ray-query traversal was not
used: on Metal, paths with several surface and visibility queries per invocation
returned non-finite radiance in many pixels, varying between identical runs, while
the compute BVH returns the same paths deterministically.

See the canonical
[package](../../modules/graphics/renderer/render_graphs/steinberg_physical_optics/main.lurender.json).

### Sample lights along lines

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
the packed BVH ([Find the visible parts of a segment](#find-the-visible-parts-of-a-segment)),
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

### Combine point and line samples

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

## Sample one more vertex with a geometry hierarchy

Create **One-more-vertex NEE — hierarchical geometry sampling** in the editor's
New Render Graph dialog, or insert the same configuration through the canvas's
Add Configuration Template menu. Both routes copy the editable shaders into the
project. The CLI uses the same sources:

```bash
ludus render-graph new graphs/Indirect --template one-more-vertex-nee \
  --output offscreen --renderer-static --profiles metal
```

Use `--profiles spirv` for Vulkan. Every pass selects `ComputeBvh`; native ray
tracing is unnecessary. The graph renders the selected World's current geometry,
materials, emitters and camera. It exports **output** (balance MIS),
**geometrySamplingOutput** (geometry sampling alone) and **bsdfSamplingOutput**
(BSDF continuation followed by NEE). All three estimate the same bounded integral:
visible surface emission, direct mesh-emitter lighting and indirect mesh-emitter
lighting through exactly one additional scattering surface. Primary misses are
black. Reflection is one-sided: incoming and outgoing directions must lie above
the authored geometric normal. Emission retains its authored sidedness. Longer paths, environment/analytic illumination, particle-tracer sensor
connections, transmission, participating media and coated-diffuse internal walks
are outside this profile. Unsupported lighting and encountered coatings report a
failed pixel with a repair instruction; they never select a different integrator.

Thanks to Jorge Garcia-Pueyo, Nestor Monzon, Adrian Jarabo and Adolfo Muñoz,
[*One-more-vertex Next-Event Estimation with Hierarchical Geometry Sampling*,
Computer Graphics Forum, EGSR 2026](https://doi.org/10.1111/cgf.70539),
sections 4–5, equations (2), (8–9), (14), (17), (19–21) and Table 1.
This is an independent implementation of the paper's surface-path construction.
The authors' implementation is linked from their
[project page](https://graphics.unizar.es/projects/OneMoreVertex26/).

The **prepare** pass reuses the renderer's spatial SAH BVH and aggregates each
node's triangle area, centroid, full second moment, geometric-normal first moment,
base color, metallic fraction, roughness and specularity. Moments use coordinates
relative to the scene-bounds centre. Statistics are cached by scene generation;
a camera or seed change reuses them, while a material or geometry generation
change rebuilds them. A new/resized buffer is zero-initialized. Preparation writes
its valid header last, and the ordered Buffer edge publishes it to shading.
There is no CPU transport or per-bounce readback. The first GPU invocation performs
the bottom-up preparation serially, once per scene generation; this is a setup
cost, and large dynamic scenes require further performance work.

At each shading vertex, the sampler first chooses a mesh emitter uniformly and
then a point by area within that emitter. A stochastic root-to-leaf walk chooses
children from endpoint-dependent importance weights. It samples triangles in a
leaf proportional to area, then points uniformly on the selected triangle. The
area density is the product of every branch probability divided by the leaf's
area. The cached triangle-to-leaf map evaluates that same density for a BSDF hit.
The competing BSDF proposal is converted to area measure with
`pdfSolidAngle * abs(dot(normalGeometric, directionToReceiver)) / distanceSquared`.
The emitter density is shared by both strategies and cancels in the MIS weights.
Direct paths are added once, separately from these two-scattering paths.

The importance proxy follows equation (21) with spatial Gaussian points, diffuse
normal statistics and a harmonically convolved vMF specular lobe. Deliberate
implementation differences affect variance, not the evaluated transport integral:

- Seven spatial points use a Cholesky covariance square root instead of principal
  eigenvectors. Singular planar/linear distributions are supported. If raw-moment
  cancellation prevents correlated factorization, the proxy uses the diagonal
  covariance. Exact transport uses real triangles; density evaluation reuses the same branch weights as sampling.
- The diffuse normal integral uses twelve deterministic vMF quadrature samples
  instead of the authors' fitted polynomial. Normal concentration uses a bounded
  rational inverse of the mean-resultant mapping. Near-aligned normals cap at
  concentration 10,000. Typed conductor importance uses metallic/color statistics;
  actual transport evaluates the conductor's complex-IOR BSDF.
- Material statistics sample each triangle at its centroid; actual shading,
  normal maps, emission maps and visibility use the sampled endpoint. Sampled
  intermediate/emitter endpoints test alpha coverage themselves; uncovered samples
  remain zero events without retries. The proxy
  omits visibility, as the paper does. Both connection segments receive actual
  shadow tests; a BSDF-traced first segment is already visible.
- Leaves use a bounded area scan instead of an alias table. The renderer's leaves
  contain at most four triangles. A small additive weight and bounded nonzero
  branch probabilities preserve support when a proxy is dark or poorly fitted.

Graph settings are available in Properties and the canvas's **Graph Settings**
menu, with the same undo/save behavior:

| Setting | Meaning |
| --- | --- |
| `OMV_DEFENSIVE_WEIGHT` | Positive minimum importance per square world unit; default `1e-6` |
| `OMV_FAR_SOLID_ANGLE` | Use one mean point when the bounding sphere is below this solid angle at both endpoints; default `0.1` sr, zero disables the shortcut |
| `OMV_OUTPUT_COMPONENT` | `0` total, `1` visible emission, `2` direct, `3` two-scattering indirect; applies to all three exports before accumulation and tone mapping |

The MIS pass traces both proposals once and publishes geometry-only and BSDF-only
comparison values to a second, automatically sized Buffer (64 bytes per pixel).
The comparison passes validate scene generation, sample, extent and producer
failure before returning those records. They issue no further rays.

The library's **hierarchy** Buffer defaults to 64 MiB. Required bytes are
`16 + 128 * nodeCount + 16 * triangleCount`, covering its generation header,
eight 16-byte statistic words per BVH node and triangle-to-leaf map. Insufficient
capacity rejects preparation and shading explicitly. Increase that Buffer's
**Bytes** through node Details or Properties, within device storage limits, or
reduce scene geometry. Rebuild to prepare new statistics. No triangles are
silently dropped. The shader interface budgets two surface and four visibility
queries per invocation: camera, BSDF continuation, direct shadow, two geometry
connection segments and the BSDF continuation's NEE shadow.

The renderer's `[one-more-vertex-nee]` regression compares raw linear GPU outputs
for all three estimators against an independently executable CPU HGS oracle on
matched Cornell-box inputs (diffuse, legacy metallic/roughness and rough conductor),
with two seeds, including fixed-mip color/surface/emission maps and alpha masks
on the second seed, 24×16 pixels and 128 samples per
pixel. Emission/direct/indirect/total means use absolute `0.025` plus relative
`8%` channel tolerance. PDF integration checks normalization. These are statistical
fixture tolerances; they do not establish the paper's convergence speedups or
qualification on every backend. No denoising or temporal reuse enters comparison.
Local validation passed on 2026-11-02 with Apple M5, macOS 26.6, Metal and pinned
Clang 23.1.3. The GPU-free `ludus_one_more_vertex_oracle_tests` additionally checks
sparse-reflector variance (geometry sampling below one quarter of BSDF variance)
and that uncovered sampled reflectors remain null events with fixed-mip maps;
its sampling/Gaussian sources pass ASan/UBSan. Vulkan execution remains a batch
qualification task; this local evidence does not qualify that backend.

## Use the Rao-Blackwellized MH template

Choose **Rao-Blackwellized MH and Jump Restore light transport** in the new-graph picker or the
canvas **Apply Configuration Template** menu. The CLI equivalent is:

```bash
ludus render-graph new graphs/Metropolis --template rao-blackwell-mh --output offscreen \
  --renderer-static --profiles metal
```

Use `spirv` for Vulkan. The `RaoBlackwellMh` library accepts `scene`, `view` and
`color`. Its main `color` output is the paper's practical RB estimator; optional
`standard` and `wasteRecycling` outputs expose the corresponding MH baselines.
The optional `jumpRestore` output adds Jump Restore RB beside these three MH
outputs in the default configuration. New-graph and CLI packages also include a
**JumpRestore** root configuration; select it on the canvas configuration control
to compare JR RB, standard and waste recycling through its `color`,
`standard` and `wasteRecycling` library outputs. Every route uses Accumulate and
ToneMap. The default admits four ray passes; the JR comparison admits three, within
the engine's four-pass limit. Both configurations share four callback sets: MH
advance, JR advance, standard resolve and waste-recycling resolve. Canvas import applies the four-pass
configuration to the chosen library. Its root
RenderSize defaults to half the drawable width and height to bound chain/film
memory; edit that node to change resolution. Buffer and device budgets still apply. It uses
compute BVH traversal, without hardware ray tracing. Shader sources and Graph
settings are editable project files; canvas and Properties use the existing
transactional template importer, undo and Save.

This is a bounded **per-pixel primary-sample-space MH** implementation, not the
paper's multiplexed bidirectional MLT implementation. One independent chain per
pixel mutates two camera-jitter dimensions and three BSDF dimensions per scattering
vertex. A state-independent mixture chooses a uniform large step or a symmetric
uniform small step wrapped around the unit cube. Symmetry gives acceptance
`min(1, p(proposed) / p(current))`. Defaults are a 0.3 large-step probability,
0.05 small-step radius, 128 discarded burn-in proposals and three scattering events.
Frame captures run the requested collection count after burn-in: requesting 64
samples with the default 128-step burn-in schedules 192 invocations. The capture
shows warm-up progress separately. Each of the four compute programs binds
`capture_warmup_setting` to the existing `MH_BURN_IN` graph setting, so editing it
changes both the shader and its capture budget. Other programs in the same package
keep their own budgets. See the [capture contract](../architecture/render-graph-frame-capture.md#estimator-warm-up)
for raw counts, old imported templates and package compatibility.

Depth is editable from one to three; initialization plus the first proposal use at
most eight surface queries. Every subsequent invocation evaluates one proposal,
keeping unfinished chains and RB state holding weights across frames.

The path integrand is jittered-camera RGB radiance with a finite scattering depth,
BSDF continuation sampling, emissive triangles and the environment. It includes
legacy metallic/roughness, typed diffuse and isotropic conductor reflection,
retained material maps and masked geometry through the existing scene interface.
It has no next-event estimation, roulette, denoising or cross-pixel film splats.
Analytic lights cannot be reached by this sampler and produce an explicit failure
with a repair: choose a light-sampling graph, or author mesh emission/environment.
Coated diffuse also fails explicitly because its stochastic internal walk needs
additional primary dimensions; choose a renderer supporting coatings or explicitly
change the material. These failures never silently remove authored lighting or
select another renderer. Tiny emitters can mix slowly; this baseline does not
promise a variance improvement for every scene.

The target is `p(u) = MH_TARGET_FLOOR + luminance(L(u))`, using Rec. 709 luminance.
The finite positive floor gives black paths support. Accumulation estimates the
unit-cube integral using `sum(w * L/p) / sum(w/p)`, so it needs no separate bootstrap
brightness estimate. Standard MH adds the current state with `w = 1` each iteration.
Waste recycling adds current and proposed states with `w = 1-alpha` and `w = alpha`.
The RB branch uses Holl, Singh and Seidel's section 5.4 / Algorithm 5.2 recurrence:
`P *= 1-alpha; holding += P`, starting both at one. It includes the accepting
proposal, adds the previous state's holding weight only at acceptance and then
resets the tour. An unfinished tour remains pending at a capture stop; it is not
flushed with an invented weight. No extra proposals are evaluated for RB.

Jump Restore follows section 6 / Algorithms 6.1–6.2 with a uniform global
kernel and unit-rate small-step MH local dynamics. Its killing rate is
`k(u) = JR_RESTORATION_SCALE / p(u)`; the positive scale defaults to 1 and is
editable from 0.0001 to 10000. It absorbs the unknown target normalization as in
Appendix C. Unlike the MH mixture probability, the event choice depends on the
current target. A restoration occurs with probability `k/(1+k)`, draws a new
uniform primary state and accepts it without an MH test. Otherwise a wrapped small
step uses ordinary MH acceptance. One event is processed per invocation, with at
most one new path evaluation after initialization. Independent addressed tickets
select the event and holding time, an equivalent simulation of the two competing
exponential clocks. Scopes 3/4 separate JR initialization/events from MH scopes 1/2;
the acceptance, event-choice and holding-time dimensions are independent of the
primary cube.

Standard JR weights the pre-event state by `dt ~ Exp(1+k)`. On a local event,
waste recycling splits that time between current/proposed states using `1-alpha`
and `alpha`; on a restoration it assigns the time only to the pre-event state.
The RB branch accumulates the same rejection-product holding weight as MH on
local proposals. At an accepted local move **or a restoration**, it adds
`holding/(1+k)` for the pre-event state and resets the pending weight. A restoration
does not add a fictitious local rejection or drop the last state. This uses the
conditional mean of the competing-clock minimum; it is not an IID equal-weight
average. The restore branch in Algorithm 6.2 line 34 prints the local-clock time;
we use the actual minimum clock time as specified by Algorithm 6.1 and section 6.2.
All six estimator variants use the existing ratio `sum(w L/p)/sum(w/p)`. The optional
completed-tour normalization estimator from Appendix C is not used. Burn-in
counts events rather than elapsed clock time, and captures stop at their event
budget, retaining unfinished RB weights for continuation. These finite ratios and
the practical RB truncation retain their documented bias; equal event budgets do
not imply equal elapsed process time or equal GPU cost.

**Bias and interpretation:** a finite self-normalized ratio is biased even for
standard MH. The paper's practical RB truncation introduces additional bias; the
authors describe it as an inexact method. Finite depth truncates the transport
integral as well. Do not call these captures unbiased reference images. Keep the
independent CPU/GPU reference tracer as a correctness comparison. MALA, H²MC and multiplexed bidirectional transport are not implemented here.

Each process has two render-size Buffers holding 208 bytes per pixel: a 112-byte chain record with
primary samples, cached contribution/target, unfinished tour and validity metadata,
and 96 bytes for three compensated RGB numerator/scalar denominator accumulators.
The MH and Jump Restore chains are independent. The default uses four Buffers
(416 bytes per pixel) and four passes; the JR comparison uses two Buffers and three
passes. Within each process the owner pass updates all three estimators. The standard
and waste-recycling passes only resolve their own films, reusing the same resolver
callbacks for MH and JR. Preserve the buffer version edges from owner to consumers;
a missing owner invocation fails stored-record validation. Ordered buffer versions establish visibility without atomics. Keep the
three routes in each process's Accumulate limits equal when rendering them together. Generation,
extent, seed, layout version and the next expected invocation index validate
history. Invocation zero resets history after camera/scene replacement, including
cases where the graph's persistent buffer survives. Resize stages replacement
storage through the existing graph publication boundary. A failed proposal does
not publish its record or weighted sums.

`ResolveGraphRadiance` tells the renderer that a callback returns an already
resolved persistent estimate. Accumulate uses its sample limit to count completed
**MH iterations / Jump Restore events**, including burn-in and pending state weights, and publishes the latest
ratio. It never averages ratios from successive iterations. The existing raw HDR
capture sum/count encoding is preserved: the stored numerator is the resolved
image times the completed invocation count, not the estimator's weight sum. Divide
by that count to recover the image. Effective sample counts are lower and correlated;
these iteration counts must not be interpreted as IID samples. Captures that stop
within burn-in are black. Display exposure and tone mapping apply after resolution.

The CPU chain and BSDF path oracle are independently executable in the renderer;
FoundationMath owns the checked MH recurrence and compensated weighted accumulator
and their shader counterparts. `ludus_metropolis_tests` checks domains, failures,
burn-in, reflection/emission and multi-seed analytic integrals. The native compute
`[metropolis]` parity test runs the template's actual chain/path shaders over a
matched emissive scenes with diffuse, conductor and legacy metallic/roughness surfaces
for both processes,
comparing emission/direct/indirect path AOVs and
raw linear RGB for all estimators with
an absolute 0.001 tolerance after 512 iterations and 32 burn-in steps. These checks
are evidence for this profile, not qualification of every backend or material.

The [November 2, 2026 Vulkan check](https://github.com/The-Ludus-Project/Ludus/actions/runs/41469615159)
on Ubuntu 24.04 / Mesa 25.2.8 llvmpipe (LLVM 20.1.2, Vulkan 1.4.318) did **not**
meet that per-pixel tolerance. In the ordinary MH legacy metallic/roughness case,
pixel 44 had red-channel errors of 0.00207 for waste recycling and 0.00121 for RB.
The Jump Restore cases passed. The CPU suite and both cooked configurations'
165 HDR-capture assertions passed; no Vulkan validation-layer errors were reported.
This software-device result does not establish Vulkan reference parity or
hardware-GPU qualification. The
[focused validation mode](continuous-integration.md#run-focused-mcmc-vulkan-parity)
preserves the exact source revision, adapter and shader artifacts for reproduction.

The diagnostic kernel also records bit-exact primary-mutation probes and names
the material/process on failure. Its completed mutation probes passed; primary
mutation contraction has not been established as the cause of the image errors.
CPU mutation arithmetic disables contraction.
Source-level `precise` alone is not evidence that the pinned Slang 2026.1.2 emitted
SPIR-V contraction controls; an inspected module contained no `NoContraction`
decorations. Slang tracks the
[per-variable qualifier limitation](https://github.com/shader-slang/slang/issues/12198).
Precision control must be verified in emitted artifacts and both backend suites
before claiming a correction. The transport tolerance remains unchanged.

Thanks to Sascha Holl, Gurprit Singh and Hans-Peter Seidel,
[Rao-Blackwellized Markov chain Monte Carlo Light Transport](https://arxiv.org/abs/2605.09117),
SIGGRAPH 2026, section 5.4, Algorithm 5.2 and supplemental bias discussion.

## Author scene-aware ray shaders

The optional scene interface extends the portable triangle profile above with
material bindings, geometric emitters, analytic lights, explicit queries and
shader-local callbacks. The renderer performs no NEE, MIS or bounce integration
for this interface: those algorithms belong to the author's raygen and
closest-hit source. The existing Ray/Color function interfaces remain compatible.

### Connect or expand a Scene bundle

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

### Select the interface in the manifest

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
[RIS and projected-solid-angle template](#resample-many-area-lights-with-projected-solid-angle-sampling)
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

### Bind materials and lights to the scene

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
refraction in `Eta.x`; `IsDielectricMaterial` tests for either. Both are smooth
interfaces that scatter on either side of the surface: the helpers orient the
shading normal toward the viewer and treat a viewer behind it as inside a solid,
so keep the material's own normal rather than flipping it. Glass scatters only
in delta directions (`IsSpecularMaterial`): `ComputeStandardBsdfCosine` returns
zero, so light sampling contributes nothing, and `SampleStandardBsdfTransport`
returns an `IsSpecular` sample whose `Weight` is the complete throughput and
whose `Pdf` is one. Give emission reached after a specular sample the full MIS
weight, and never combine that `Pdf` with a light density. `IsTransmission`
marks a sample that left through the other side. `EvaluateStandardBsdf` and the
direction-only `SampleStandardBsdf` keep shading glass through the record's
legacy opaque fields, for graphs without transmission.

`FollowSpecularChain` walks a camera path through glass to the first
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

#### How the built-in templates treat glass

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

### Read surfaces, sample sources and trace visibility

The public logical Slang helper is installed as `scene_shader.slang`; generated
wrappers include it automatically. Authors do not read private packed buffers.

| Operation | Meaning |
| --- | --- |
| GetSceneInfo | Snapshot revision (uint2), interface version and triangle/material/light/emitter counts |
| GetMaterial / EvaluateMaterial | Bound constant factors / sampled base color, metallic, roughness, emission and mapped world normal |
| EvaluateEmission | Emission at a hit or sampled surface, respecting geometric sidedness |
| GetLightInfo | Checked typed record for directional, point, spot, mesh or aggregate environment source |
| IsSceneAnalyticLight | True for a directional, point or spot light. The catalog lists them first, so an analytic-light loop may stop at the first light this rejects |
| GetDistantCoherenceWidth | Declared spatial coherence width in metres of a directional light (`DirectLight::CoherenceWidthMeters`) or, for `GetEnvironmentLightIndex`, of the environment (`SceneShaderInputs::EnvironmentCoherenceWidthMeters`); zero for other sources, for a source without a declared width, and without the lights scene data. See [distant and environment emission](#distant-and-environment-emission) |
| GetLuminaireCount / GetLuminaireInfo | The World's [panel luminaires](#sample-a-directional-luminaire-with-slice-sampling) in source-identity order: center, half extent, orthonormal tangent/bitangent/normal frame and beam profile. The current catalog excludes panels while their directional beam proposal is specialized; zero without the lights scene data |
| GetEmitter / GetEmitterTriangle / GetTriangle | Emitter range/area and checked world geometry for custom proposals |
| GetGeometryHierarchyNodeCount / GetGeometryHierarchyNode / GetGeometryHierarchyTriangle | Immutable preorder BVH topology, world bounds and checked leaf-order triangle indices; see [geometry sampling](#sample-one-more-vertex-with-a-geometry-hierarchy) |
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
| EvaluateIncidentLightPdfSolidAngle / EvaluateIncidentEnvironmentPdfSolidAngle | Conditional solid-angle densities for a mesh endpoint or an environment direction, excluding source selection. |
| SampleIncidentLight(scene, selected, receiver, shapeSample) | Explicit-coordinate compatibility overload returning a LightSample with the uniform source PMF. |
| EvaluateLightPdfSolidAngle / EvaluateEnvironmentPdfSolidAngle | Compatibility helpers returning joint solid-angle densities under uniform source selection. |
| SelectEmissiveTriangle / EvaluateEmissiveTriangleSelectionPmf | [Power-weighted emissive triangle](#select-emissive-triangles-by-power) at an explicit dimension / that selection's probability for a triangle |
| EvaluateEnvironment | Background radiance along a world direction: the Atmosphere's sky when the World has one that lights the scene, otherwise the World environment. See [World features](#world-features) |
| ApplyAerialPerspective | Haze between a ray origin and a visible surface point: the surface radiance attenuated by the air plus the sky light it scatters. See [World features](#world-features) |
| TraceClosest / TestVisibility | Closest or occlusion query with explicit miss/surface/failure status. `TestVisibility` accepts a `SurfaceHit` or a world-space ray origin. |
| FindVisibleLineIntervals / ClearLineVisibility | Visible parts of a world-space segment from a receiver, as sorted parameter intervals; see [Find the visible parts of a segment](#find-the-visible-parts-of-a-segment) |
| SpawnSurfaceRay | Error-bound origin offset for a unit world direction and explicit maximum distance |
| SampleUniformFloat01 | Uniform float in `[0, 1)` at an explicit pixel sample dimension or from the invocation stream |
| SampleUniformUInt | Uniform unsigned integer in a half-open range from the invocation stream |
| SampleSceneWeightedIndex | Categorical index from caller-provided weights using the invocation stream |
| MakeCameraRay | Camera ray through a chosen subpixel position |
| RequireSceneBsdf | Check the assigned scene materials against a pass’s transport or fixed-dimension reflection requirements and report a repairable failure. The renderer decides from each material's declared capabilities, not its model name |
| EvaluateStandardBsdf / SampleStandardBsdf | Optional existing scattering-model primitives; no integrator or MIS |
| SampleStandardBsdfTransport / ComputeStandardBsdfCosine | Continuation with complete weight and specular/transmission flags / matching light cosine, zero for glass |
| IsDielectricMaterial / IsSpecularMaterial / FollowSpecularChain | Glass tests and the bounded glass camera-path walk to the first shadeable surface |
| TraceAndStorePrimaryHit / LoadPrimaryHitSurface | Trace and record a jittered camera ray in one pass, and rebuild its surface in a later pass; see [Share primary hit records between passes](#share-primary-hit-records-between-passes) |
| MakeOrthonormalBasis | FoundationMath's right-handed tangent and bitangent for a unit normal (Duff et al. 2017), exact at both poles; see [Orthonormal basis](../modules/foundation/math.md#orthonormal-basis) |
| WaveConnectionField / TryMakeUtdEdge / EvaluateUtdEdgeField | Coherent single-wavelength light connections: the direct field plus UTD edge-diffracted fields, squared once; see [Write wave shading in a custom graph](#write-wave-shading-in-a-custom-graph) |
| ComputeMultipleImportanceWeight / ComputeMultipleImportancePowerWeight | FoundationMath's balance, power, cutoff and maximum MIS heuristics for two or three strategies; see [Multiple importance sampling weights](../modules/foundation/math.md#multiple-importance-sampling-weights) |

#### Name results and kinds with the scene enumerations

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

### Share primary hit records between passes

A graph that traces camera rays in one scene compute pass and shades the hits in
later passes stores one record per pixel in a render-graph `Buffer` of
`PRIMARY_HIT_RECORD_BYTES` (32) bytes per pixel. The scene interface supplies the
codec in `primary_hit_record.slang`; pass the bound buffer, for example
`GraphBuffer0`:

```slang
// Pass 1: trace and record. Jitter uses dimensions [first, first + PRIMARY_HIT_RANDOM_DIMENSION_COUNT).
float3 TracePrimaryHit(SceneContext scene, RayLaunch launch, inout RayQueryContext queries)
{
    TraceAndStorePrimaryHit(GraphBuffer0, scene, launch, queries, 0);
    return float3(0);
}

// Later passes: rebuild the same surface without a ray.
SurfaceHit hit;
SceneQuery status = LoadPrimaryHitSurface(GraphBuffer0, scene, launch, queries, hit);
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
if (TryLoadPrimaryShadingPoint(GraphBuffer0, scene, launch, SPECULAR_CHAIN_RANDOM_DIMENSION_FIRST,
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

### Reuse engine shader functions

Templates are starting points that users copy and edit, so a function that more
than one graph needs belongs to the engine, not to a template. The scene interface
already includes `scene_shader.slang`, FoundationMath's
[MIS weights](../modules/foundation/math.md#multiple-importance-sampling-weights),
[prepared categorical sampling](../modules/foundation/math.md#prepared-categorical-choices),
[stochastic pairwise MIS](../modules/foundation/math.md#stochastic-pairwise-mis),
the [reusable cell sampler](#use-stochastic-pairwise-mis-for-large-spatial-kernels),
[primary hit records and shading points](#share-primary-hit-records-between-passes),
FoundationMath's [ray-triangle intersection](../modules/foundation/math.md#ray-triangle-intersection),
the [emitter chords](#sample-lights-along-lines) of line sampling and the default
`ScenePayload` (`scene_payload.slang`, see
[Select the interface in the manifest](#select-the-interface-in-the-manifest)).
Search them, and the [Shader API panel](#author-scene-compute-passes), before
writing a helper. A ray pipeline whose callbacks need only `float3 Radiance` omits
the manifest's `payload` and uses the default.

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

### Find the visible parts of a segment

`FindVisibleLineIntervals` answers a visibility question for a whole segment at
once: which parts of it does a receiver see past opaque scene triangles? It is the
line query of Niels Billen and Philip Dutré,
[*Line Sampling for Direct Illumination*, Computer Graphics Forum 35(4), EGSR 2016](https://doi.org/10/f84z2h),
section 4, which intersects the shadow triangle spanned by the receiver and the
segment with each occluder. The [line-sampling template](#sample-lights-along-lines)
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
in the [line-sampling template](#sample-lights-along-lines)'s shading pass and
`ComputeBvh` rays in both runs, the first 500,000 triangles of Intel's Sponza took
2.2 ms per frame with the BVH and 427-452 ms with the scan, with byte-identical
images. On the 14-triangle Cornell-style room the BVH pass was 13-28% slower than
the scan. These are measurements, not performance claims; see the
[point-line PL3 evidence](../../.kiro/specs/point-line-direct-lighting/tasks.md#pl3-bvh-line-traversal).

### Raster first hits and secondary rays

The visibility profile rasterizes the first visible surface, then reconstructs it in
an authored scene-aware ray callback. It stores identity rather than evaluated
normals or material channels. One RGBA8Unorm color attachment and its private
Depth32Float aspect are sufficient. This follows the indirection in Christopher A.
Burns and Warren A. Hunt, [*The Visibility Buffer: A Cache-Friendly Approach to
Deferred Shading*, JCGT 2(2), 2013](https://jcgt.org/published/0002/02/04/).

In an open graph, right-click the canvas or a configuration in **Outline**
and choose **Apply Configuration Template...**, then **Visibility buffer + depth**, **Opaque material resolve**,
**Visibility + secondary rays** or [**Tiled vbuffer NEE**](#select-emitters-per-screen-tile).
Enter a new configuration name or select an
existing empty one. In a library asset, this fills that configuration. On the root
canvas, it creates a library asset and inserts a Subgraph node into the selected
parent configuration. Existing nonempty configurations are preserved.

| Configuration template | Parent inputs | Outputs |
| --- | --- | --- |
| Visibility buffer + depth | `scene: Scene`, `view: View`, `visibility: ColorTexture`, `depth: DepthTexture` | `visibility: ColorTexture`, optional `depth: DepthTexture` |
| Opaque material resolve | `scene: Scene`, `view: View`, `color: ColorTexture` | Shaded `color: ColorTexture`, optional `visibility: ColorTexture` and `depth: DepthTexture` |
| Visibility + secondary rays | `scene: Scene`, `view: View`, `color: ColorTexture` | `color: ColorTexture`, optional `visibility: ColorTexture` and `depth: DepthTexture` |
| Tiled vbuffer NEE — many-light direct lighting | `scene: Scene`, `view: View`, `color: ColorTexture` | `color: ColorTexture`, optional `visibility: ColorTexture` and `depth: DepthTexture` |
| [Compute ray tracing — primary hits + direct lighting](#use-the-compute-ray-tracing-template) | `scene: Scene`, `view: View`, `color: ColorTexture` | `color: ColorTexture` |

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
beyond the supported 1024 target artifacts cannot be approved; that error names the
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
[numbered copy](#when-template-names-are-already-in-use). The same canonical libraries back the New Render Graph starters and are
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
| **Visibility + secondary rays** (`visibility-secondary-rays`) | The same raster producer feeds a ray pass and a separate shaded color target. It also exports visibility and depth for inspection. Requires native Metal or Vulkan ray tracing. |
| **Hybrid shadows — ray-traced analytic light shadows** (`hybrid-shadows`) | The same raster producer feeds one ray pass that lights the first surface with the World's directional, point and spot lights, each shadowed by a ray, then ToneMap. Exports visibility and depth for inspection. Requires native Metal or Vulkan ray tracing. See [Shadow analytic lights with rays](#shadow-analytic-lights-with-rays). |
| **Hybrid reflections — roughness-aware ray-traced reflections** (`hybrid-reflections`) | The same raster producer feeds one ray pass that lights the first surface like Hybrid shadows and traces one reflection ray per pixel from its GGX specular lobe, then Accumulate and ToneMap. Exports visibility and depth for inspection. Requires native Metal or Vulkan ray tracing. See [Trace rough reflections](#trace-rough-reflections). |
| **Hybrid indirect diffuse — one diffuse bounce** (`hybrid-indirect-diffuse`) | Raster first hits feed one native ray pass for direct light and one diffuse bounce. Accumulate reconstructs the scene-linear signal before tone mapping. Exports visibility and depth. See [Trace one diffuse bounce](#trace-one-diffuse-bounce). |
| **Tiled vbuffer NEE — many-light direct lighting** (`tiled-vbuffer-nee`) | The same raster producer feeds three ray passes that build one emitter-selection table per 16 × 16 tile and shade direct mesh-emitter lighting with MIS, then Accumulate. Exports visibility and depth for inspection. Requires native Metal or Vulkan ray tracing. See [Select emitters per screen tile](#select-emitters-per-screen-tile). |

To build on **Opaque material resolve**, open its `OpaqueMaterialResolve`
library configuration in `resolve_library.lurender.json`. Its inputs are Scene,
View and a color target. The nested `VisibilityBuffer` uses that target's size.
The compute node loads the raster hit and evaluates its material, emission and
unshadowed directional, point and spot lights. Clear pixels show the World
environment. Edit `main_shaders/resolve.lusl` to change the shading, or wire
another pass to the library's color, visibility or depth output. Color is linear
RGBA8Unorm and clamps at one. The template's producer draws single-sample opaque
static triangles; to add masked coverage, see
[Masked visibility producers](#masked-visibility-producers). The resolve uses the
native scene-compute profile and issues zero ray queries. Select this template
explicitly for a new graph.

Create the same packages through the CLI:

```bash
ludus render-graph new graphs/Visibility --template visibility-buffer --output offscreen \
  --renderer-static --profiles metal wgsl
ludus render-graph new graphs/Opaque --template opaque-material-resolve --output offscreen \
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
`main_shaders/generate.slang`, evaluates the resolved material, and traces one
base-color-tinted ideal reflection with `SpawnSurfaceRay` and `TraceAndShade`.
Its closest-hit callback returns authored surface emission; its miss callback
returns the authored environment. Primary surface emission is added separately.
It uses one surface-query slot and no visibility queries: reconstruction consumes
neither. The starter has no recursive bounce, roughness/metallic BRDF, direct-light
sampling, accumulation or denoising. A scene without emission or environment
lighting produces black. These are editable transport choices, not engine lights.

#### Shadow analytic lights with rays

The **Hybrid shadows** starter is the first RT2 effect: raster primary visibility
with ray-traced visibility for the World's directional, point and spot lights.
`main_shaders/shade.slang` calls `LoadVisibilitySurface`, evaluates the resolved
material and emission, and visits the analytic lights in scene catalog order.
Each light that can reach the receiver adds the standard BSDF times its
incident coefficient and receiver cosine, and `TestVisibility` traces one shadow
ray towards it. A ray starts at the reconstructed first hit, so a blocker outside
the camera frustum, or behind the near plane, still casts its shadow; the
whole-scene shadow map of the [default graph](#directional-shadows) also keeps it.
Shadow rays are `TestVisibility` queries from the scene's offset surface point, and
alpha-masked materials occlude as the scene's visibility traversal tests them. No
shadow map, receiver bias or filter is involved.

The ray technique grants 16 visibility queries, the interactive maximum, and the
shader's `MAXIMUM_SHADOW_RAYS` matches it. The first 16 contributing lights at a
pixel are ray shadowed. Any further contributing light is added unshadowed,
like the default graph's point and spot lights. Each light is counted once.
Lights do not use the raster **Raster Shadows** flag; every analytic light is a
ray-shadow candidate. Mesh emitters and the environment light no surface here,
so the template does not double light what [tiled vbuffer NEE](#select-emitters-per-screen-tile)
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
for invalid input. The graph admits 128 extraction instances and primitive indices
through `0xffffff`. Packing outside the representation capacity writes an invalid
sentinel; unresolved scene references also report reconstruction failure. The draw reference need
not occupy another channel: instance identity resolves its geometry and material
bindings. Use opaque writes with no sRGB encoding, blending, filtering, mipmaps or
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

#### Migrate existing shader draws

Update copied project shaders before rebuilding them against the new SDK.
Replace each call by its argument list.

| Previous call | Current call |
| --- | --- |
| `SampleSceneRandom(launch, dimension)` | `SampleUniformFloat01(launch, dimension)` |
| `SampleSceneRandom(queries)` | `SampleUniformFloat01(queries)` |
| `SampleSceneRandom(queries, minimumInclusive, maximumExclusive)` | `SampleUniformUInt(queries, minimumInclusive, maximumExclusive)` |

Keep the arguments and their evaluation order. In LUSL, keep the explicit
`inout` on the stream argument. The replacements preserve the draws, dimension
consumption, and failure behavior. The SDK exports the current names, so the
source rename is required when recompiling older graph projects. Existing built
packages need no format migration.

#### Name sampling APIs and proposal hooks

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

#### Sample scene lights from the invocation stream

The default distribution is uniform over analytic sources, emitting instance/slot
groups and the optional environment. Mesh triangles are selected by world area,
then sampled uniformly on the triangle. Splitting a triangle does not multiply
its source selection probability. Emission maps are sampled at the actual UV;
black texels and back-side one-sided samples remain zero-contribution events.
The initial environment proposal is uniform sphere, including HDR maps.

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

#### Trace rough reflections

The **Hybrid reflections** starter is the second RT2 effect: raster primary
visibility, ray-shadowed analytic light and one reflection ray per pixel whose
spread follows the surface roughness. `main_shaders/shade.slang` calls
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
[tiled vbuffer NEE](#select-emitters-per-screen-tile) and the later indirect-diffuse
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

#### Trace one diffuse bounce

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

### Select emissive triangles by power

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

### World features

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

#### How support is detected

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

#### Find what a graph does not render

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

### Explain failed pixels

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
| Invalid ray | A ray has a non-unit direction or an invalid distance range. |
| Traversal | The traversal could not finish, such as a full BVH stack. |
| Random stream exhausted, invalid argument, light sample | A scene function rejected its input or ran out of random dimensions. |
| Invalid radiance | A sample returned non-finite or negative radiance. |
| Interface version | The graph's ray shader package was compiled for another scene interface or scene kernel version than the renderer packs, so its copy of the material evaluator is stale. Rebuild the graph. |
| Storage capacity | A graph storage buffer, such as hit records or reservoirs, has fewer entries than the pixels that use it. |
| Stored record | A pass read a hit record, reservoir or visibility-buffer texel that an earlier pass did not write for this pixel, frame or scene. |
| Scene data | A scene lookup returned an invalid triangle, surface or material. |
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

### Denoise ray output with OIDN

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

#### Build and platform requirements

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

### Tone map ray output explicitly

Add **ToneMap** from the canvas's **Add Node** menu or Properties. Connect its
required `color: ColorTexture` input to a ray pipeline's color output, to an
Accumulate output, or to the color output of a clustered deferred raster pass
(the [engine default](#default-clustered-deferred-lighting) does this), then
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

### Accumulate ray samples explicitly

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

### Disable a node

Accumulate, Denoise, ToneMap and Export can be disabled without deleting them or
their wires. Right-click the node and choose **Disable Node**, or clear **Enabled** in
Properties or **Edit Node...**. Choose the same action again to re-enable it.
Each toggle is one undoable edit, saved with the graph:

```json
{"id": "tonemap", "kind": "ToneMap", "exposure": 1, "enabled": false}
```

The compiler treats a disabled Accumulate, Denoise or ToneMap node as a wire: every consumer of its `color`
output reads the source connected to its `color` input instead, and the plan
contains no operation for it. Disabling both nodes in
`RayTracingPipeline → Accumulate → ToneMap → Export` therefore cooks the same
passes as connecting the ray output straight to Export: individual samples,
clamped to RGBA8. Chains of disabled nodes collapse to the first enabled source.
A disabled Denoise needs no OIDN support, so a graph that keeps one can still be
built and previewed where OIDN is unavailable.

`enabled` is optional and defaults to `true`; the editor writes it only when the
node is disabled. Settings such as the sample limit and exposure are kept and
still validated, including Denoise quality. A disabled node whose output is used must have its input
connected, otherwise validation reports `RenderGraphUnboundInput`. Export is
the one sink that admits the field ([below](#switch-between-exported-routes)). Other node
kinds reject the field: a pipeline, Upscale or Subgraph has no single input of
the same type and size that it could pass through. The canvas dims disabled
nodes and labels them **Disabled · bypassed**.

#### Switch between exported routes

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
Two limits still apply: an active camera needs an enabled route
to its target (`RenderGraphCameraRouteMissing`), and a graph whose Exports are
all disabled and that has no Present fails with `RenderGraphUnboundOutput`.

### Create structured reservoir buffers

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

### Capture ray paths for inspection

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
   depth-tested against the scene; **X-ray** draws them through geometry. The
   overlay passes through the viewport's display conversion, so its colors look
   slightly muted.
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
7. Choose **Leave Inspection** to return to the live graph from the current editor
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

Each `RayPathEvent` is one `Trace()` call: a camera ray, bounce, `TraceClosest`,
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
  each event is one submitted ray and its committed result. With native queries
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
rays, raster first hits, pass mapping and overflow truncation for each node form.

## Start customizing the renderer

You don't need to create a render graph first. The engine ships a default one, and
the editor uses it for any project that has no graph of its own.

1. **Look at the default.** Open a project and open the **Render Graph** document
   from the **Window** menu (or a render graph in Project Explorer). If the project has
   no `graphs/Main/main.lurender.json`, the document shows the **Engine default
   renderer**. This is the static opaque `RendererStatic` graph: Scene and Camera feed
   `RasterizeGraph` into color and depth targets, and its color output passes through a
   PBR Neutral **ToneMap** (see [Default clustered deferred lighting](#default-clustered-deferred-lighting))
   before it is exported.
   Both targets follow an **OutputSize → Viewport pixels** provider through a
   **RenderSize** at 1/1, so the default renders at the drawable's physical pixel
   size and resizes with it. Change the output or render scale in
   **Project Settings → Rendering resolution** (see
   [Output and render resolution](#output-and-render-resolution)); the first edit
   turns the default into a project draft like any other edit. Its sources live in
   [`modules/graphics/renderer/render_graphs/default`](../../modules/graphics/renderer/render_graphs/default/main.lurender.json).
   The SDK installs a read-only copy to `share/Ludus/render-graphs/default`, and
   the editor embeds the same copy. Showing the default writes nothing to the
   project.
2. **Open a World.** Its viewport renders through the project's graph automatically. When
   the project graph has not produced a usable generation yet, it uses the engine default
   generation cooked with the editor. The viewport labels this fallback; it needs no project
   shader compilation. Opening the project writes nothing. The **Render Preview** panel mirrors the same graph
   output and is optional. Camera navigation and scene edits feed that graph directly.
3. **Edit it.** Change anything: move a node on the canvas, edit a selected node's
   field in **Properties**, or edit shader text in **Code**. The first edit turns the
   default into a project draft:
   - The path label changes to `graphs/Main/main.lurender.json (new, unsaved)`, and the
     status line names the folder that Save will create.
   - Undo works as usual. Undoing every edit returns to the unedited default.
   - **Save** (Ctrl+S or Command-S) creates the whole package under `graphs/Main/`,
     beside graphs made with **New Render Graph...**, and reports where it went. After that,
     the project always opens its own graph.

   To copy the default without editing it, right-click the source tree and choose
   **Customize in Project**. Neither path ever replaces a file. If `graphs/Main/`
   already holds any of the package's files, nothing is written; open that graph with
   **File → Open Render Graph...** instead. A linked `graphs` folder is refused, as for
   New Render Graph.
4. **Iterate.** Pipeline inspector edits go directly into the undoable draft; there is no
   **Apply Pipeline** step. Finish a field with Enter, Tab or focus loss; dropdowns,
   checkboxes and row additions/removals update the draft immediately. **Save** (Ctrl+S or
   Command-S) finishes the active inspector field, writes the draft, then schedules a
   background preview update when **Live Preview** is enabled. Unsaved graph edits do not
   compile shaders. Unsaved shader text, including its Undo and Redo, builds the draft once
   typing pauses for 500 ms; see
   [Live Preview of shader drafts](code-editor.md#live-preview-of-shader-drafts). Layout-only
   saves do not rebuild. Several saves during a build
   coalesce into the newest saved version; later unsaved edits stay out of that snapshot.
   Saved external shader edits are watched too, including editors that replace files on save.
   Validation or compilation failure keeps the last working World preview and reports the
   failing source in the Error List; invalid drafts can still be saved and corrected.
   On a first build failure or shader-worker timeout, the engine default continues rendering
   the current scene and camera. The diagnostic remains visible, but does not cancel scene
   loading. A successful project generation replaces the fallback only when ready.
   Generated ray wrappers own their compute entry point; the included renderer kernel is
   an ordinary helper, avoiding nested entry-point lowering in the native shader compiler.
   No worker socket or shader paths need to be entered when the project's SDK is configured.
   **Build & Preview** explicitly builds the current draft without saving; **Live Preview**
   pauses/resumes automatic builds of saved sources and paused shader drafts. Changing the preview configuration
   selects that configuration of the saved sources.

**File → New Render Graph... → Raster** copies the engine default graph and its
editable shaders into `graphs/<name>/`, then makes it active in the World viewport.
Its shared OutputSize/RenderSize controls follow the viewport size, just like the
engine default. The package is a project-owned snapshot; subsequent engine updates
do not overwrite your edits. **Customize in Project**
copies the engine default into `graphs/Main/`. At project opening, `graphs/Main/main.lurender.json`
has priority; otherwise the first `graphs/<name>/main.lurender.json` in name order is used.
With no such graph, the engine default is used. A malformed project graph reports its
error; the viewport explicitly labels its engine-default fallback until a usable project
generation is ready. Fallback rendering leaves the authored sources unchanged. Opening a library in an existing package keeps
its `main.lurender.json` as the execution root while editing the library.

### World viewport output selector

The viewport's output selector lists **Final output** and every attachment of the active
runtime generation, including intermediate colour and depth targets. It does not require
an Export node for each diagnostic target. Selection follows expanded resource names across
rebuilds; a removed target returns to Final output. Discarded/undefined attachments report
that their contents cannot be shown. Depth is displayed with an automatic value range.
The separate texture inspector has an independent selection.

Open **Exposure** next to the output selector to choose the viewport's base exposure
and adjust it in stops:

- **Automatic** (the default) meters the World like an incident-light meter on level
  ground at the Atmosphere's surface anchor: the transmitted Sun and the clear sky, the
  Moon and any other directional lights, plus the 0.002 lx of a natural moonless night.
  The menu shows the metered exposure value, about EV100 15 under a clear midday Sun,
  −3 under a full Moon and −10 on a moonless night. Worlds without an Atmosphere keep the
  graph's exposure, because their lights were chosen for its scale. The meter reads the
  light outdoors, as a photographer's incident meter does, so a shaded interior such as
  Sponza's arcades appears several stops dark: raise the stops, or choose Physical camera
  with a lower EV100. Metering the rendered frame instead is tracked separately.
- **Physical camera** exposes like a camera at ISO 100 with the **EV100** value you type;
  typing a value selects it. The base multiplier is 1 / (1.2 × 2^EV100), so EV100 −0.26
  equals the graph's default multiplier of one.
- **Graph exposure** uses the ToneMap node's multiplier, where one scene-linear nit is near
  display white.

Use Automatic or Physical camera with physical light units such as the Earth Sun preset's
133,800 lx: the graph multiplier's range cannot reach daylight. With physical exposure,
daylight hides the procedural stars and night shows them, without changing either.

To reproduce the exposure settings of a photograph, select **Physical camera** and
set compensation to zero. From the photo's f-number `N`, shutter time `t` in seconds
and ISO speed `S`, enter `EV100 = log2(N² × 100 / (t × S))`. For example, f/8 at
1/125 s and ISO 100 gives **12.97**. At ISO 200 the same aperture and shutter give
**11.97**, doubling the exposure multiplier before the tone curve. This sets image
brightness only. Stingray used this mapping to compare a controlled scene with
white-balanced, linear photographs. [Physical Cameras in Stingray, “Properties Mapper” and “Validating Results”](https://bitsquid.blogspot.com/2017/09/physical-cameras-in-stingray.html)

The stops field is compensation on top of the base exposure: +1 doubles it and −1 halves it.
Use **Reset compensation** to return to zero. These choices stay with this viewport session
as you navigate. They update the lighting resolve before the tone curve and 8-bit output,
without a graph rebuild or a saved World or graph edit.

Exposure is available for **Final output** and the **Lighting** views when a clustered
deferred raster pass with an enabled ToneMap directly writes the export. For other graphs or targets,
return to a supported final output to use the control. For a supported ToneMap output,
the **Reference capture** window and its PNG use the viewport exposure and tone curve
at capture start. Use the saved linear `LUHDR01` for scene-radiance measurements.
See [Reference capture of the viewport](editor-workspace.md#reference-capture-of-the-viewport).

After the graph's own outputs, the selector offers the editor's built-in debug views:
**Debug: Albedo**, **Normal**, **Depth**, **Roughness**, **Metallic**, **UV**, **Light count**
and **Wireframe**. These work with every graph, including ones that write no G-buffer, because
they do not read graph attachments. Choosing one makes the viewport present its built-in raster
renderer's frames of the same World extraction and live camera in that quantity, as ray path
inspection does; selection and navigation keep working. They show the authored inputs as the
built-in renderer interprets them, not values computed by your graph's own shaders; inspect
those through the graph's attachments above. The graph is not rebuilt. Choosing **Final output**
or an attachment presents the graph again. If the built-in renderer cannot prepare the chosen
view, for example Light count in a World with more emissive patches than its light budget, the
selector returns to **Final output** and the status line says why; the graph's device and last
image are kept, so the viewport never goes blank. The views and their colours are described under
[the built-in viewport profile](editor-workspace.md#earlier-built-in-viewport-profile) in the editor
workspace guide.

When a raster colour pass writes the final output, the selector then offers the clustered
deferred resolve's [lighting views](#lighting-views): **Lighting: Direct lights**, **Sky diffuse**,
**Sky specular**, **Area lights**, **Aerial perspective**, **Dominant light** and **Sky
visibility**, then **Light:** and **Shadow coverage:** for each analytic light, named as in the
World. Unlike the debug views, the graph draws these itself, with the same camera, shadows and
exposure as its final output. Clustered forward graphs show their final output for them.

A World without objects, such as one just made with **New World**, gives the graph nothing to
extract. The viewport then presents the built-in renderer's frames of that empty World (the
editor grid and axes from the live camera) instead of the previous World's graph image, and no
render problem is reported. Adding the first object hands frame production back to the graph.

The **Stats** toggle beside the viewport controls shows a live performance overlay.
The preference is saved with World navigation. It refreshes four times a second;
time measurements average the last 30 completed samples:

- **Updates** counts completed graph output images delivered to the viewport,
  using the average interval between images. Raster graphs render on demand;
  ray graphs also produce progressive samples until their budget is exhausted.
  This is an image update rate, not monitor refresh or a continuous benchmark.
  It reads `idle, renders on change` before two images arrive and after one second
  without a new image; a new interaction after that idle gap starts a fresh rate window.
- **Editor CPU per frame** sums active owner-thread World/camera extraction, graph preparation,
  submission, polling, texture inspection setup/readback, output conversion and image
  publication work per delivered image. It excludes worker conversion, wall-clock
  gaps between asynchronous service calls and other editor work.
- **GPU** uses the existing asynchronous device timestamp probe for graph frame
  execution. It excludes CPU conversion and is not input-to-display latency.
  `…` means no sample has completed; `n/a` means timestamps are unavailable.
  The overlay and profiling recorder share the device's timing owner.
- **Output readback** measures elapsed time from requesting the output copy until its
  CPU display image is ready, including asynchronous copy waits, polling cadence
  and image conversion. It excludes the earlier graph render and final Qt paint.
  Shared-device GPU output snapshots report zero because output presentation performs no CPU readback.
- **Inspection CPU** sums active GUI-thread GPU snapshot setup, band readback and
  polling per completed inspection attempt. It is also included in Editor CPU per
  frame; these series have different sample counts and should not be added together.
  Worker conversion is excluded from both GUI CPU series.
- **Inspection readback** measures elapsed time from starting the diagnostic
  snapshot through raw CPU bytes being ready, including asynchronous waits.
  Inspection series update independently of output delivery, so GPU output cannot
  overwrite diagnostic readback measurements with zero. The inspection and conversion
  rows are hidden while the viewer is hidden. The last 30 completed attempts
  are retained for resuming; cancelled inspections do not add samples.
- **Conversion worker** measures the active worker call for each current, completed
  conversion. It includes range scanning and display image creation, under the
  `EditorTextureInspectionDisplayConversion` profiling scope on the worker thread.
- **Conversion elapsed** measures conversion request through GUI completion delivery,
  including time waiting for an older cancelled conversion to retire. These two
  series update independently of raw readback and output frames. Superseded or
  cancelled conversions add no samples; their profiling scopes still expose work
  that ran. Only short GUI publication work contributes to the frame CPU series.

A row appears only once its measurement has a sample above zero, so readback and
inspection rows stay out of the overlay until something was actually read back.

Pending or failed output copies do not publish successful frame samples or erase
last-completed time averages. Device replacement clears the graph series. These
measurements do not add a GPU wait or change the graph's scheduling.

The adjacent configuration selector lists configurations authored in the root graph. Use
those for custom debug permutations or open another project graph. The editor does not
invent graph passes or infer a normal/UV buffer from a target's name. A normal/UV debug
program must receive those attributes through an admitted runtime interface; the current
`RendererStatic` interface carries position, transform and tint only. Authored normal/UV,
textured material and lighting interfaces remain outside that profile and are diagnosed,
not replaced by the old editor shading modes. The engine default is a static opaque tint
renderer, not the former Lit material preview.

Limits:

- This World integration is native-only. Browser authoring retains its existing viewport;
  it has no local shader compiler or native runtime-graph preview.
- The current runtime profile and CPU interface identity restrictions below still apply.
  Target extents come from the graph. The default's targets follow the viewport's
  OutputSize, so resizing the World widget resizes their resource instances with the
  drawable view and the image fills the viewport. A graph with fixed extents (for example
  after choosing **Fixed resolution**) keeps its size; resizing the widget scales that
  output and preserves its aspect ratio. Neither path rewrites project data.
- On macOS Metal and shared-device Linux Vulkan, exported color output is copied on the GPU into
  three bounded display slots and sampled directly by Qt Quick. Native read leases retain
  each slot through Qt submission and consumer completion; graph activation and resize do
  not overwrite the last displayed image. Pending or failed replacements preserve it.
  Ordinary color navigation performs no CPU pixel readback or image conversion. Depth
  visualization, transient debug attachments and the explicit offscreen fallback retain asynchronous readback; the
  texture inspector reads only its selected attachment.
- Submitted producer, display-copy and readback work is polled at 1 ms while pending.
  Navigation changes, completed frames and returned display slots coalesce immediate
  owner-thread wakes; the 16 ms fallback clock is not a delay between pipeline stages.
  A GPU display snapshot adds a device-side copy, so this is not a zero-copy claim.
- Opening or saving an unedited default writes nothing. Project loading never bootstraps
  tools or repairs an SDK. Missing tools are build diagnostics; use project setup to repair them.

<a id="default-clustered-forward-lighting"></a>

## Default clustered deferred lighting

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
display-encoded values. Remove or [disable](#disable-a-node) the ToneMap to export
clamped linear radiance instead, or change its exposure and curve in Properties.

The logical color/depth node runs an opaque material pass followed by a fullscreen
clustered lighting resolve. Its three single-sample RGBA16F targets store world
normal/roughness, linear base color/metallic, and emission/coverage. The resolve
reconstructs world position from sampled depth and the inverse camera transform,
then shares the forward renderer's GGX and environment evaluation. The host inverts
the camera transform about the camera position rather than the world origin: with a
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
Lambert term uses the polygon's projected solid angle with view-dependent Schlick
Fresnel; specular uses the renderer's [LTC table](ltc-table.md), an approximation to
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

### Try dynamic diffuse global illumination (DDGI)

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
coarse. The trial admits up to 262,144 opaque triangles and 64 MiB of packed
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

### Try screen-space diffuse GI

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

### Mesh-light culling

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
[Mesh-light shadows](#mesh-light-shadows). At most 32,768 nonzero-emission
polygon records are admitted per scene; excess geometry rejects preparation and
retains the last drawable generation. Because the culling grid bounds the per-pixel
cost by the records near each pixel, this limit bounds the upload instead: at most 67
words per record keeps the records and a full grid under 40 MB, and every word offset
exact in float32. The former limit of 8,192 rejected Bistro. The immutable scene upload stores each record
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

Select **ZPrepass** in the preview configuration
selector to enable a separate depth-only pass. That pass clears and stores depth;
a GPU-only fullscreen transfer copies it into the G-buffer depth owner, and the
material pass loads it with `LessEqual`. RHI currently associates private depth with
the first color attachment, so the transfer avoids sampling a bound allocation.
The resolve exports the resulting depth back to the logical output. Both geometry passes use the same
geometry transforms, camera and viewport-relative extent. The prepass uses the same authored vertex stage and writes
no color. Opaque packets use the editable `main_shaders/depth.slang` void function without material evaluation.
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

Edit `main_shaders/color.slang::MaterialMain` to return the sampled `SurfaceSample`,
and `main_shaders/lighting.slang::LightingMain` to customize the fullscreen lighting
callback. Geometry and optional coverage remain separately editable. The fixed
G-buffer is renderer-owned; its physical targets are not generic canvas MRT nodes.
The profile requires three RGBA16F attachments, attachment views, sampled private
depth and sixteen binding slots. Unsupported devices fail explicitly. The initial
profile admits one clear/store opaque color node and its optional immediately
preceding prepass with the same camera/depth.
The profile retains the graph adapter's conventional-depth requirement. Transparent
deferred materials, MSAA, GPU cluster assignment, image
upscale integration and arbitrary MRT graph authoring remain outside this initial
offline profile.

<a id="deferred-baked-probe-gi"></a>

### Baked lighting: probe GI and surface charts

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

### Material texture minification

The scene resources upload every RGBA8 material texture (base colour, packed
surface parameters and emission) with its complete 2x2 box-filtered mip chain,
built at scene preparation from the single retained import level. sRGB colour
levels average in linear light; linear data levels average their stored codes.
The material passes select levels from screen-space derivatives with linear
level blending, so a texture seen from far away shades with its mean instead of
aliasing level zero. The ray scene interface keeps its fixed-mip policy. The
`[texture-mips]` regressions check the chain on the CPU and a heavily minified
checker against a uniform texture of its mean on the GPU.

### Directional shadows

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
can cast into the view. The near map uses two packed depth codes of bias plus
the usual receiver uncertainty and slope adjustment. From 10 to 12 metres of
forward depth the resolve smoothly blends the two visibility values. Beyond
12 metres it samples the whole-scene map.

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

### Point and spot shadows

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

When the atlas is crowded, face resolution decreases to its existing minimum.
Local lights are admitted in source-ID order after the mesh-light faces. The
resource report counts admitted and capacity-limited lights in
`PunctualShadowLights` and `UnshadowedPunctualLights`. A light that cannot fit
still illuminates and shows cyan in the shadow coverage view. Directional shadow
maps and coarse sky visibility keep their atlas reservations. Recook existing
Raster packages with the updated renderer shaders to enable these shadows.

#### Doorway replay on Metal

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

### Sky visibility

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
also carries the sky's luminance there, so hiding a bright part of the sky removes
its share of the reflection: under an arcade, walls no longer reflect the glowing
sunset horizon that the opposite building hides just because the dim sky overhead
is open. With an Atmosphere, the visible directions
also replace the quadrature about the normal for diffuse sky light: each one adds
its sky radiance times its cosine and solid angle, and the sky table's ground half
adds one radiance over the projected solid angle below the horizon, scaled by the
same visibility. The quadrature about the normal took 12 samples that crossed the
horizon one at a time as normals varied, which drew stepped bands on vaults and a
horizontal line across walls near eye height; the fixed directions' weights vary
continuously with the normal.

With an Atmosphere, the view evaluates the directions at reduced resolution. A
separate pass, `Deferred/SkyVisibility`, runs between the G-buffer and the resolve
into a target `SKY_VISIBILITY_RESOLUTION_DIVISOR` (4) times smaller along each axis.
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
the irradiance rather than the visibility. The target is RGBA16F with private depth,
12 bytes per texel, reported by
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

#### Large-World qualification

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

### Lighting views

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
| `SkyVisibility` | The cosine-weighted sky visibility as grey; magenta without sky visibility maps |

Radiance views keep the pass's ToneMap exposure and curve, so they compare
directly with the final output. `GetDeferredLightingViewHue` returns the
dominant-light hue of each contributor: the sky, the area lights together, then
each analytic light in ascending source ID order. A light the scene does not hold
draws black in `Light` and cyan in `ShadowCoverage`. A value outside the
enumeration rejects the update and keeps the last image. Clustered forward profiles
ignore the field.

### Mesh-light shadows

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

#### Measuring a penumbra across two cube faces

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

#### Mesh-light shadow performance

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

## Create a saved graph and import it

In the native editor, open your game project and choose **File → New Render Graph...**.
(Without any graph, the Render Graph document already shows the
[engine default](#start-customizing-the-renderer).) Enter a graph name and
choose **Create**. The editor creates `graphs/<name>/` inside the selected game
project, including `main.lurender.json`, the reusable `rasterize.lurender.json`,
`main.lushader.json` and editable `main_shaders/*.slang` functions, then opens the
graph on the canvas. The Raster starter copies the same canonical package used by
the engine default, with viewport-relative color/depth targets and editable clustered
deferred material and lighting shaders. It exports a color image and uses the RendererStatic interface
required by the editor preview. Target profiles are
Metal/WGSL on macOS and SPIR-V/WGSL on Linux. Creation needs no shader compiler or
running viewport and never overwrites an existing graph folder. A failed creation
keeps the previously open draft. Graphs and shader sources belong to the game
project; engine/SDK files are read-only inputs.

Next, open a World viewport and choose **Build & Preview**. The result appears in the
**Render Preview** tool window. The editor detects the
selected project's SDK shader helper and prepared shader compiler automatically;
SPIR-V/GLSL dependencies are detected only when the graph declares those targets. See
[editing and building](#edit-and-reload-graphs-rg3) and the
[preview's supported rendering profile](#preview-a-cooked-generation).
Creation and building do not change the game's selected runtime renderer.

From a checkout, use `./scripts/ludus`; after installation use `ludus`:

```bash
./scripts/ludus render-graph new out/my-render-graphs
./scripts/ludus render-graph validate out/my-render-graphs/main.lurender.json
./scripts/ludus render-graph dump out/my-render-graphs/main.lurender.json
./scripts/ludus --json render-graph dump out/my-render-graphs/main.lurender.json
```

`new` creates a new directory containing `rasterize.lurender.json` and
`main.lurender.json`. Existing directories/files/symlinks are never replaced.
Sources are staged and validated before publication; failure cleans the owned
staging directory. This creates graph sources, not a game project, SDK, build
tree or shader package. No command downloads tools or starts the renderer.

The root has Scene, Camera, color/depth Target, imported Subgraph and Present
nodes. The camera's target input names its designated presentation texture;
its view and the scene feed the imported graph. The raster result, rather than
the unwritten target, feeds Present. Its import is an ordinary editable source
record:

```json
{
  "id": "raster",
  "kind": "Subgraph",
  "asset": "rasterize.lurender.json",
  "configuration": "ColorAndDepth"
}
```

The asset path is relative to the graph package root, not to the importing file
or current working directory. By default the package root is the root graph's
directory; `--root path/to/package` supports root documents in a subdirectory.
Imports cannot use absolute paths, `..`, URLs or symlinks escaping that root.
Each file owns a distinct asset ID. Repeated imports of the same file are
separate instances with shared asset/configuration identity and scoped node IDs.

`validate` and `dump` only read files. They validate the entire declared import
closure's interfaces and reject bad unselected configurations too. Initialization
and active camera routing are evaluated for the selected root configuration.
Source bytes are rechecked before a result is returned; a changed source rejects
the candidate. A caller can retain its previously validated plan unchanged.

## Offscreen and depth-only roots

```bash
./scripts/ludus render-graph new out/offscreen-graphs --output offscreen
./scripts/ludus render-graph dump out/offscreen-graphs/main.lurender.json
./scripts/ludus render-graph new out/depth-graphs --output depth
./scripts/ludus render-graph dump out/depth-graphs/main.lurender.json
```

All three creation modes save the identical `RasterizeGraph` source asset. The
presentation and offscreen-color roots import its `ColorAndDepth` configuration;
only their targets and terminal operations differ. The depth root explicitly
imports `DepthOnly` and exports a depth texture, with no color port/attachment.

Consuming only Depth from a `ColorAndDepth` import is legal: Color's consumer is
optional, but the authored color work/attachment remain in the plan. It never
selects or creates `DepthOnly`. Authors must expose another configuration and
users must select it explicitly. Changing a selected configuration does not
repair incompatible connections automatically. Unknown configurations or
connections to unavailable ports fail validation.

Inspect a reusable library without pretending its unbound inputs are a closed
execution graph:

```bash
./scripts/ludus render-graph validate out/my-render-graphs/rasterize.lurender.json --library
```

This returns `InterfacesOnly`, listing all declared configurations and ports.
It does not prove concrete resource initialization or camera routes. For a closed
root with additional authored configurations, use `--configuration Name` on
`validate` or `dump`; omission chooses the asset's declared default. Imports
always contain an explicit configuration name. There is no connection-driven
automatic selection in RG0.

## Version 1 source format

Sources are bounded UTF-8 JSON. Duplicate fields, nonfinite constants, unknown
fields/versions, duplicate identities and unsupported node kinds are errors.
Text editors modify the saved source directly; future editor UI will use this
same document representation. Generated plans are not a second authored source.

| Record | Required fields and contract |
| --- | --- |
| Asset | `version: 1`, `id`, `default`, `configurations`; default names a declared entry |
| Configuration | `id`, `inputs`, `outputs`, `nodes`, `edges`; optional `layout` |
| Interface input | `id`, `type`; each required input is bound by the containing Subgraph node |
| Interface output | `id`, `type`, `source`, `required`; source is `node.port`; required means the imported output must have a consumer |
| Connection | `from`, `to`, each `node.port`; `input.port` denotes a configuration input and cannot be a destination |
| Layout | `positions`, containing unique `{node, x, y}` records for existing configuration nodes; coordinates are bounded integers |

IDs are 1..63 ASCII characters: first a letter, then letters, digits, `_` or `-`.
`input` is reserved as a node ID. Node/input/output IDs are unique within their
respective configuration tables; configuration IDs are unique within an asset.
Texture outputs of a root configuration are explicit Export roots. Other library
outputs become roots only when a containing graph consumes or exports them.
Root execution configurations cannot contain unbound interface inputs.

| Node kind | Additional fields | Inputs / outputs |
| --- | --- | --- |
| Scene | None | Outputs `scene: Scene`; declares a future scene-snapshot binding |
| Camera | `active`, `role` (`Presentation` or `Offscreen`), `target_type` | Input `target` of the specified texture type; output `view: View`. An inactive camera may leave target unbound and needs no route, but cannot drive a raster pass |
| Target | `type`, `format`, `extent: [width, height]` or `"RenderSize"`, `samples`, `imported`, `initialized`, `presentation` | Optional `size: RenderSize` input; outputs `texture` of the specified texture type; names physical resource version 0 |
| Buffer | Fixed `bytes`, `bytes_per_pixel` and `extent: "RenderSize"`, or [`shader_struct`](#size-an-ordered-buffer-from-a-shader-struct) | Optional `size: RenderSize` input for per-pixel sizing, plus a shared persistent `buffer: Buffer` output for [ordered ray passes](#order-ray-passes-and-share-persistent-buffers) |
| StructuredBuffer (version 2) | `stride` in bytes, `count` as a positive integer or `"ColorTarget"` | Outputs zero-initialized `buffer: Buffer`; native ray storage follows the [reservoir workflow](#create-structured-reservoir-buffers) |
| OutputSize (version 2) | `extent: "Viewport"` or fixed `[width,height]` | Outputs graph-only `size: RenderSize`; the viewport mode uses physical drawable pixels |
| RenderSize (version 2) | `extent: "OutputSize"` with `scale: [numerator,denominator]`, fixed `extent`, `"Texture"`, or `{"reference":"View","scale":[numerator,denominator]}` | `output: RenderSize` for output-derived scaling, or optional color/depth `texture` metadata input; outputs graph-only `size: RenderSize` |
| Raster | `mode`, `vertex_layout: RendererStatic`, `material` (`DefaultOpaque` or `DefaultMasked`), `depth_load`, `depth_store`; also `color_load`, `color_store` for ColorAndDepth | Inputs Scene/View/DepthTexture, plus ColorTexture for ColorAndDepth; outputs written depth/color versions |
| Accumulate | `samples` (1..4096); optional `enabled` ([disable a node](#disable-a-node)) | Required `color: ColorTexture` input and written `color: ColorTexture` output; [linear ray mean](#accumulate-ray-samples-explicitly) |
| Denoise | `quality` (`Fast`, `Balanced` or `High`); optional `enabled` ([disable a node](#disable-a-node)) | Required `color: ColorTexture` input and written `color: ColorTexture` output; [OIDN filtering](#denoise-ray-output-with-oidn) |
| ToneMap | `exposure` (0.01..64 linear multiplier); optional `curve` (`Reinhard` by default, or `PbrNeutral`) and `enabled` ([disable a node](#disable-a-node)) | Required `color: ColorTexture` input and written `color: ColorTexture` output; [exposure, display curve and sRGB encoding](#tone-map-ray-output-explicitly) |
| Subgraph | `asset`, `configuration` | Selected asset interface defines its input/output ports |
| Export | `type`; optional `enabled` ([disable a node](#switch-between-exported-routes)) | Input `texture` matching ColorTexture or DepthTexture; external output root when enabled |
| Present | None | Input `color: ColorTexture`; root for the written version of an imported presentation target |

The Raster input names are `scene`, `view`, `depth`, and (when available) `color`.
Outputs are `depth` and `color`. Types are `Scene`, `View`, `ColorTexture` and
`DepthTexture`; interface outputs and Export nodes accept only texture types.
Color targets use `RGBA8Unorm`; depth targets use `Depth32Float`. The initial
profile admits one sample and width/height each in 1..16384 pixels. These bounds
describe RG0's contract profile, not a hardware-capability guarantee. Unsupported
formats/samples/layouts/material families reject rather than invent variants.

All Boolean fields require JSON `true`/`false`; Boolean values are not integers.
Only imported targets may declare initialized previous contents. A presentation
target must be an imported color texture. Active presentation cameras require a
color target flagged for presentation; offscreen cameras require a target without
that flag. A valid active route must carry the camera's rendered result to Present
or Export on its designated physical resource. Presenting an already initialized
target without rendering the camera does not satisfy that requirement.

## Initialization, versions and order

Raster attachment load is `Clear`, `Load` or `Discard`; store is `Store` or
`Discard`. Clear initializes the complete attachment; Load requires defined prior
contents. Arbitrary scene geometry after Discard does not establish complete
initialization. Store preserves defined contents; Discard invalidates them even
after a clear. Undefined outputs cannot be exported/presented. Color/depth extents
and sample counts must match in a ColorAndDepth pass.

Writes produce a new logical version of the same physical target. Two passes
cannot independently write from the same preceding version: connect the first
pass's output to the second pass's input. Exports/Present must consume the final
physical version. A texture connection does not copy previous contents to another
physical allocation. Copies, history, resolve, stencil and sampled-texture/compute
nodes are outside RG0's profile and are rejected as unknown kinds/fields.

Dependencies determine order; the earliest ready node in the authored node array
breaks ties. Imported nodes expand at that position through their own deterministic
order. Within-frame cycles and recursive imports are errors. The dump preserves
nested instance paths, source asset/configuration, scene/view identity, technique,
attachment versions and initialization, dependencies and observable roots.

The text dump's **Logical resource uses** section gives the inclusive first and
last serial operation numbers for each logical texture or buffer. For example,
`000..001` on an upscale source means operation 000 writes it and operation 001
samples it. Export and Present roots appear alongside the resource with the
version they read. An initialized import passed directly to Export can show
`no pass use`. Under each range, the dump lists the expanded operation ID and
which version it reads or writes. A clear writes a new version without reading
the previous one. A discarded store marks the written version undefined.

To use the same report in a script, run `ludus --json render-graph dump
main.lurender.json --resource-uses`. The `resource_uses` array beside `plan` lists the qualified
`resource`, its `type`, ordered `uses`, and `roots` for the selected configuration.
Each use's zero-based `operation` indexes `plan.passes`; `read` and `write` are
version numbers, including version zero. Only writes carry `defined`. Each root
has an `id`, `kind`, and the `version` it reads. The Editor's Execution Plan
still displays serial operations and raw plan JSON; the resource list is
currently available through the CLI.

For physical memory and completion, see
[logical resource uses and submitted work](../architecture/render-graph-authoring.md#logical-resource-uses-and-submitted-work).

Two cameras contributing to one target need explicit ordering and preservation.
A later full Clear removes the earlier camera's contribution and its final route
fails. An explicitly authored Load technique receiving the previous version can
preserve both. Viewport rectangles/compositing remain later Renderer integration;
RG0 never infers merging or blending from two output connections.

Repeated instances reuse the same authored technique identity; the plan reports
the selected unique technique IDs. This is not a shader binary or device pipeline
count. Moving nodes through `layout` changes source hashes but not the semantic
digest or serial plan. Plans and source labels are deterministic after relocation
under the same package-relative paths.

## Bounds, errors and verification

Each asset is at most 128 KiB; a closure contains at most 32 files, 2 MiB of
source bytes and eight levels including the root. Each asset has at most eight
configurations; each configuration admits eight input/output ports, 128 nodes
and 512 edges. Expansion admits at most 1024 nodes and 256 serial operations.
The validator rejects capacity excess before publishing a plan.

CLI success exits 0; contract/source failures exit 1. `--json` returns schema 1
with `plan`, `library` or `created`; failure returns `error.code` and
`error.message`. Stable graph error codes have prefix `RenderGraph` and suffix
`Schema`, `Version`, `Capacity`, `Source`, `SourceChanged`, `Configuration`,
`DuplicateIdentity`, `Port`, `TypeMismatch`, `UnboundInput`, `UnboundOutput`,
`UnusedRequiredOutput`, `Recursion`, `Cycle`, `Initialization`,
`AttachmentMismatch`, `MultipleWriters`, `StaleVersion`, `CameraTarget` or
`CameraRouteMissing`. Messages identify the source/configuration or nested node
path; diagnostics are capped at 4 KiB of UTF-8. Directory-creation conflicts use
the existing host-tooling errors.

Run the source and CLI regressions with:

```bash
PYTHONPATH=scripts/python python3 -m unittest test_render_graph test_ludus_cli -v
```

The project-SDK CI job also installs the wheel and exercises saved/imported
presentation and depth roots outside the checkout. The macOS host-tooling suite
runs the graph regressions. RG0 assertions cover contracts and provenance; GPU
pixel, shader compilation and scene-coverage evidence must come from their later
stages and cannot be inferred from this validator's success.


## Build explicit shader packages (RG1)

RG1 delivers the bounded scalar/vector uniform raster profile of the
[build contract](../architecture/render-graph-authoring.md#deterministic-shader-and-graph-build).
It generates shared CPU/schema/shader declarations, resource bindings and entry
wrappers; calls the existing SDK shader helper; verifies target layouts and stage
links; and publishes all authored techniques/profiles/recipes as one immutable
package. It does not create device pipelines or execute the diagnostic graph.

Start with an RG0 closed root and create its sibling build source:

```bash
ludus render-graph new out/raster-sources
ludus render-graph new-build out/raster-sources/main.lurender.json --profiles metal wgsl
ludus --json render-graph build out/raster-sources/main.lushader.json out/raster-build \
  --helper /path/to/sdk/lib/cmake/Ludus/shaders \
  --compiler /path/to/pinned/slangc
```

Use the SDK built from this revision or later: its `shaders` directory includes
`compile_graph_stage.py`. The helper remains the owner of target compilation;
the editor/CLI share the build service, rather than introducing another compiler.
The host tools wheel owns the editable starter graph/functions. The source
checkout's `cmake/shaders` directory by itself lacks installed toolchain locks;
use an installed SDK. No command downloads tools, repairs game projects or
changes engine capabilities. See [shader toolchain setup](../decisions/0010-shader-toolchain-feasibility.md).

For the Linux Vulkan/browser chain, explicitly admit its three targets:

```bash
ludus render-graph new out/browser-raster
ludus render-graph new-build out/browser-raster/main.lurender.json --profiles spirv wgsl glsl
ludus render-graph build out/browser-raster/main.lushader.json out/browser-build \
  --helper /path/to/sdk/lib/cmake/Ludus/shaders \
  --compiler /path/to/pinned/slangc \
  --validator /path/to/pinned/spirv-val \
  --spirv-cross /path/to/verified/spirv-cross
```

Targets are `metal`, `spirv`, `wgsl` and `glsl` (ES 3.00). Slang must match the
SDK pin, SPIR-V uses the pinned validator, and GLSL additionally verifies the
SPIRV-Cross source/build identity and binary digest. Metal and WGSL can build on
macOS without a Linux SPIR-V validator. The initial build profile has vertex and
fragment functions, float scalar/vector fields, read-only uniform bindings in
set/group zero, and one color plus depth or depth alone. Matrices, arrays,
texture/storage bindings, compute/ray stages, custom fragment-depth outputs,
MSAA and broader attachment profiles reject; extend them with independently
qualified schema/target fixtures. Transform rows can use explicit `Float4` fields.
The illustrative starter vertex takes clip-space positions; it does not wire an
engine scene or implement scene-material/deformation/coverage parity.

### Source ownership and finite choices

The closed version-1 `.lushader.json` source has these fields:

| Field | Contract |
| --- | --- |
| `version`, `id` | Version 1 and an ASCII identifier |
| `profiles` | Nonempty, unique list of admitted targets; all are built |
| `schemas` | At most 16 named `Uniform`, `Vertex` or `Varying` schemas; at most 16 fields each |
| `programs` | Named stage/function/source records; input/output schemas and explicit uniform bindings |
| `techniques` | Explicit `DefaultStaticOpaque.ColorAndDepth`/`.DepthOnly` and/or `DefaultStaticMasked.ColorAndDepth`/`.DepthOnly` mappings and legal pipeline recipes |
| `budgets` | Author bounds for configurations and registered programs; legacy artifact/pipeline budgets are ignored |
| `settings` (optional) | Up to 128 typed shader constants exposed in Properties and the canvas Graph Settings dialog |

Each setting declares `id`, `label`, `type`, and `value`. Types are `UInt32`,
`Float32`, or `Bool`; numeric settings also require `minimum` and `maximum` with
`0 ≤ minimum ≤ value ≤ maximum ≤ 1,000,000`. UInt32 values/ranges must be JSON
integers; Float32 numbers must be finite. Bool values are booleans and omit ranges.
IDs are unique shader identifiers; labels are nonempty and at most 128 characters.
The builder emits global `static const` declarations before authored stage sources
and includes them in stage cache identity. They create no runtime uniform binding.
Save/rebuild applies a changed value; undo/redo and source edits use the same manifest.

Identifiers use 1–63 ASCII letters/digits/underscores and start with a letter;
reserved C++/Slang/wrapper names reject. A field has `id` and `type`
(`Float32`, `Float2`, `Float3`, `Float4`). Vertex/varying fields also declare
`semantic` and `location` in 0–15; ordinary varying locations are unique. Vertex inputs use Float2/3/4.
Vertex output has exactly one Float4 `SV_Position`; other supported semantics
are POSITION, NORMAL, TEXCOORD0–9 and COLOR0–9. System position is not a user
varying link. Field names are stable schema identities in this initial format;
a rename is a schema change, rather than an implicit migration.

A program declares `id`, `stage`, `source`, `function`, `input`, `output` and
`bindings`. Vertex input/output name Vertex/Varying schemas; fragment input names
a Varying schema and output is `Color` or `Depth`. Color functions return float4;
Depth functions return void and may implement authored coverage/discard. Entry
wrappers add stage and target semantics. Uniform bindings declare `id`, `schema`
and a unique `slot` in 0–7. Shader authors write functions using those generated
values, with no manually duplicated structs or resource register declarations:

```slang
float4 PSMain(RasterVarying value)
{
    return float4(material.tint * material.gain, 1);
}
```

Each technique declares `id`, `configuration`, `vertex`, `fragment` and nonempty
`recipes`. A graph raster with `material: DefaultMasked` selects the
`DefaultStaticMasked` technique of its mode. When both depth-only techniques are
declared, `DefaultStaticMasked.DepthOnly` must name its own authored coverage
program rather than the opaque void depth program. The starter manifest shows the entire source format. Every program
belongs to a technique; unknown, implicit or wrong-stage selections fail.
All root graph configurations and their import interfaces are validated, and
selected graph techniques must appear in the build manifest. Both authored
techniques are cooked even if the current root only selects one. Unused Color
never manufactures a depth-only program.

A recipe declares `id`, `color`, `depth`, `samples`, `topology`, `cull`, `front`,
`depth_compare`, `depth_write` and `blend`. The profile admits RGBA8Unorm or None,
Depth32Float, one sample, TriangleList, None/Back/Front culling,
Clockwise/CounterClockwise front face, Less/LessEqual/Equal/Always comparison,
explicit Boolean depth writes and Opaque blend. This describes portable prewarm
requests; device capability and Ready status remain pending. Load/store belongs
to the graph plan, rather than the shader program. Recipe keys compare complete
canonical state, stage identities, vertex schema and target binding layouts;
recipe/node names and camera/extent values do not create extra shader programs.

A manifest authors two budgets, `budgets.configurations` and `budgets.programs`.
Program counts have no separate fixed engine ceiling: `budgets.programs` is a
positive integer chosen by the author. Adding programs beyond 32 is supported
when that authored budget admits them; editor shader creation grows it as needed.
The configuration budget is at most 8. Target artifacts (registered programs
multiplied by target profiles) and target pipelines (raster recipes multiplied by
target profiles) follow from the manifest itself, so they have no authored budget:
only the supported ceilings of 1024 target artifacts and 64 target pipelines bound
them, and the error names the counts to reduce. Source and package byte/file limits
also apply. Manifests written by older tools may still carry `budgets.artifacts` and
`budgets.pipelines`; the builder accepts and ignores them, and the editor removes them
when it next changes the budgets, so a stale value can no longer fail a build after
programs are added. The configuration bound counts authored techniques and the root graph's own
configurations. Imported configurations that Subgraph nodes reach do not spend
it: they expand into the root plans, whose techniques, programs, ray variants,
expanded nodes, passes, files and depth keep their own bounds. The package
reports the reachable count as `graph_configurations`. Reports distinguish declared programs,
unique stage identities, target artifacts and unique recipe keys. Deduplication
never permits the authored count to exceed its bound or silently drops a target.

Shader sources and literal quoted includes must remain inside the package root.
Includes are relative to their shader file; graph imports are relative to the
package root. Module imports, dynamic/continued includes and source remapping
reject. An include cycle is captured when an unconditional leading `#pragma once`
in the cycle proves traversal can terminate; Slang still validates declarations
and rejects recursive shader calls or duplicate callbacks. Unguarded include cycles
report the complete cycle, separately from the include-depth limit. Conditional
includes are conservatively tracked; a conditional pragma is not treated as a guard.
The compiler reads staged captured sources only, and its dependency file is
checked against that closure. The combined build snapshot is bounded to 512
files/4 MiB, including graph metadata, authored shaders and SDK helpers; each
file is at most 128 KiB, with include depth 16. The native shader worker retains
its separate 64-file request limit, including the generated wrapper. Each stage
receives only its captured closure from the larger package snapshot. Source or
compiler limit failures preserve the prior package. Generated artifacts are at most 2 MiB each
and a generation is at most 64 MiB/8192 files, with a separately bounded 2 MiB integrity
index. These package-wide ceilings accommodate the shipped template catalog, which
currently declares 144 programs and 235 files (about 1.2 MB before SDK helpers),
without requiring deletion of built-in libraries. A catalog regression counts every
template plus SDK helpers against the source bounds, and all four profiles against
the artifact ceiling. This capacity check does not promise that every template can
execute on every profile or that every library combination shares a compatible ABI.
Authored files and SDK helpers use the same admission check before capture, so a helper
cannot silently overfill the snapshot. Use `--root` for a containing
package when the sibling root/manifest lives in a subdirectory; program source
paths are relative to that package root, not the manifest directory.

### Generated layouts and publication

`current.json` names a content-addressed directory under `generations/`.
`build-report.json` contains candidate job timing, cache hit/miss counts and the
[variant cost inventory](#attribute-shader-variant-costs) outside the immutable
generation. Only `current.json` determines activation; a failure
after reporting can leave an unactivated candidate report. Inspect the report's package path:

```bash
ludus --json render-graph verify-package /path/to/raster-build/generations/GENERATION_DIGEST
```

| File/directory | Purpose |
| --- | --- |
| `package.json` | Plans, explicit selections, counts/bounds, program descriptors, complete recipe keys, routes, pending runtime checks and provenance |
| `schemas.json`, `schemas.h` | Logical schema source and generated C++ values/per-program/target uniform packers |
| `programs/KEY/` | Target artifact, raw reflection, verified stage descriptor and generated wrapper |
| `sources/` | Captured graph/build/function/include sources for source-directed diagnostics |
| `integrity.json` | Complete bounded file inventory and SHA-256 identities |

Generated C++ uses Ludus primitive aliases and has no owning runtime containers,
allocation or exceptions. Include `schemas.h`, fill logical values, and call the
appropriate `ludus::render_graph_generated::Pack_PROGRAM_TARGET_BINDING` with
caller-owned native-endian upload bytes. Null/short output returns false and
preserves output; input/output must not overlap. Padding is zeroed, and bytes
beyond the target's occupied size remain untouched. The packer is usable on any
thread when callers provide independent storage; device uploads retain their
own RHI ownership/thread rules. A native C++ struct is never reinterpreted as the
shader buffer: `Float3` followed by `Float32` places the scalar at 16 in Metal
and at 12 in the qualified SPIR-V/WGSL/GLSL profile. Target reflection and emitted
Metal/WGSL/GLSL declarations are checked independently, including field identities
and offsets; inter-stage consumers must match a typed subset of vertex outputs.

Stage cache identities include captured transitive sources, generated wrappers,
used schemas, target/profile and the actual helper/generator/tool/library/lock
identities. Graph layout, camera count, extent and recipe state do not enter stage
identity. Pipeline state changes rebuild packages/recipes and reuse stages;
a changed included function rebuilds only its affected stage/targets. Cached
entries compare full identity and every artifact digest. Corrupt/missing entries
rebuild; a corrupt cooked generation is rejected, never reported ready. Metal
source debug paths are remapped to package-relative owners for clean-build
reproducibility, and saved wrappers/source snapshots retain provenance.

One nonblocking cooperative writer owns a build tree; a second CLI/editor job
reports Busy. Different trees do not share writable compiler state. Cancellation
is supported through the shared API callback and CLI interruption; compiler
process groups are terminated/reaped and private staging is removed. Source/tool
snapshots are rechecked before publication. Compiler/reflection/budget failures,
cancellation, stale sources and failed publication preserve the previous
`current.json`. Cache entries completed by a failed job may be reused later;
they cannot activate a partial package. A completed generation is published
before the pointer is atomically replaced, and old generations remain available.
This guarantees process-level publication, not power-loss durability across all
filesystems; raw edits to cache/generation/build trees are unsupported.

### Attribute shader variant costs

The `inventory` object in `build-report.json` shows which authored choice
produced each stage artifact and pipeline recipe. The JSON CLI prints the same
report under `build`:

```bash
ludus --json render-graph build graph.lushader.json /path/to/raster-build \
    --helper "$LUDUS_SDK/lib/cmake/Ludus/shaders" --compiler "$SLANGC"
```

| Field | Contents |
| --- | --- |
| `choices` | One entry per root configuration and qualified graph node that selects a technique, with its pass kind, admitted recipe IDs and, per profile, the stage artifact keys and recipe keys it uses |
| `techniques` | Every cooked technique, including manifest techniques with no root route (`routed: false`), with the routes that select it |
| `artifacts` | One entry per unique stage key: profile, stage, programs, bytes, the techniques and choices that share it, its number of requests, `cache` (`miss`, `hit` or `reuse`) and `compile_seconds` when this build compiled it |
| `recipes` | One entry per unique recipe key, with its technique, profile, recipe ID, stage keys and the choices that use it |
| `programs_without_artifacts` | Registered programs that emitted no stage, such as unfinished callbacks |
| `counts` | Distinct authored choices, techniques, unrouted techniques, stage requests, unique artifacts, compiled stages, local cache hits, reuses within the build, recipe keys and total artifact bytes |

A `hit` comes from the local artifact cache. A `reuse` is a stage key that an
earlier request in the same build already resolved, such as two programs with
identical definitions. Artifact bytes are charged once per key, however many
techniques or choices share it. `compile_seconds` measures one compiler request
after it acquires a worker lane; concurrent stages overlap, so their sum is not
the build's elapsed time. Timing, cache outcomes and host paths never enter
stage, recipe or generation identity. The inventory adds no budget: the authored
limits above still decide admission.

The report covers portable shader work only. Recipe keys describe the pipelines
a Renderer may request; they do not measure device pipeline creation, first-use
misses or driver memory, and artifact bytes are not a proxy for device residency.
[Device pipeline preparation](#device-pipeline-preparation) reports those on
the device, keyed by the same recipe keys.

To reduce a cost, find the choice that owns the expensive keys and check which
keys it shares. Reuse a compatible program, move a value into an existing
parameter, or split an explicitly chosen technique. Dropping a profile or
silently selecting another technique is not a repair.

#### Inspect and limit sampled shader bindings

Set `budgets.sampled_textures_per_stage` in the shader build manifest to enforce
a sampled-descriptor budget for one or more entries in `profiles`. For example,
`"sampled_textures_per_stage": {"spirv": 2}` admits up to two sampled
descriptors in each reflected SPIR-V stage. An omitted target has no authored
budget. The build counts live sampled views in compiler reflection, including
fixed descriptor-array elements. Samplers, storage textures and additional
reads from the same descriptor leave the total unchanged.

Inspect `sampled_resources` in the build report to join a stage's actual and
allowed counts to its artifact and recipe keys in `inventory`. Each entry lists
its reflected slot, name, kind and count. For merged scene-compute layouts, a
slot can read an authored input in one pass and use the renderer's black fallback
in a pass that leaves the same slot unwired. The report lists each route and its
graph location. Other reflected bindings can have unavailable provenance.

When a stage exceeds its budget, select the limit or binding row in the native
Editor diagnostic navigator or Error List to inspect the stage or authored
input. Remove an active sampled read and its unused input, or split the reads
across stages that use separate layouts. The same report is in the installed
CLI's JSON error. The budget check runs after target compilation and before
package publication. It preserves the current package and drawable preview.
The renderer separately admits the compiled layout against the enabled device
profile. A compiler that rejects a stage before reflection supplies its own
diagnostic.

The Vulkan `NamedColorInputs` qualification uses the existing scene-compute
graph. The enabled Vulkan RHI profile on Intel UHD Graphics 620 with Mesa
26.0.8 reported 256 sampled descriptors per stage, and Slang 2026.1.2 compiled
both counts. The at-limit stage reflects bindings 12 (`weights`) and 16 (`mask`).
The writer samples the renderer's black fallback at binding 16 and writes the
blue mask. Adding `diffraction` makes binding 17 live, so the authored cook
budget rejects three descriptors against two. Removing that input and read
restores the accepted package and preserves fallback attribution. A second load
from the weights binding leaves the reflected count at two. The accepted
variants produce cyan inside the writer's 8×8 dispatch footprint and black
outside. The installed CLI fixture compares both admitted and rejected entries
with Slang reflection and verifies that the prior package survives rejection.

The fixture follows Seidel and Heidrich's discussion of abrupt shader resource
exhaustion and Flanagan et al.'s approach of showing the evidence behind a
derived result. [Hardware Shading: State-of-the-Art and Future Challenges, GH '00](https://www.graphicshardware.org/previous/www_2000/presentations/invited.pdf#page=39) ·
[Static Debugging: Browsing the Web of Program Invariants, PLDI '96, §§2–3](https://doi.org/10.1145/231379.231387)

#### Masked color and depth fixture record

Measured on 14 November 2026 on an Apple M5 (10 CPUs) under a load average of
about 37, with pinned Slang 2026.1.2, Metal and WGSL profiles, an empty local
artifact cache for cold builds and concurrent stage compilation. Timings are
noisy under that load; the counts and bytes are deterministic. Each fixture
routes one technique from its root and cooks the other manifest technique
unrouted.

| | `masked_color` | `masked_depth` |
| --- | --- | --- |
| Routed choice | `Default` / `Main/raster/draw` → `DefaultStaticMasked.ColorAndDepth` | `Default` / `Main/raster/draw` → `DefaultStaticMasked.DepthOnly` |
| Unrouted technique | `DefaultStaticMasked.DepthOnly` | `DefaultStaticMasked.ColorAndDepth` |
| Stage requests / unique artifacts / recipe keys | 6 / 6 / 4 | 6 / 6 / 4 |
| Artifact bytes (all profiles) | 48,708 | 48,708 |
| Cold build elapsed, 3 runs | 2.2–3.9 s | 3.3–4.6 s |
| Warm build: compiled / hits / elapsed | 0 / 6 / 0.7 s | 0 / 6 / 1.4 s |
| Shared coverage edit: compiled / hits | 4 / 2 | 4 / 2 |

| Stage | Bytes, Metal / WGSL | Cold compile seconds, Metal / WGSL (range of the two fixtures' 3-run medians) | Shared by |
| --- | --- | --- | --- |
| `Geometry` vertex | 10,748 / 10,134 | 1.8–2.1 / 1.6–1.7 | both techniques |
| `MaskedColor` fragment | 7,527 / 6,988 | 1.8–1.9 / 1.7–1.9 | ColorAndDepth |
| `MaskedDepth` fragment | 6,946 / 6,365 | 1.6–1.8 / 0.7–1.4 | DepthOnly |

The coverage edit charges compile time only to the two fragment stages in each
profile, and each fragment keeps its reflected uniform layout and stage links.
The unrouted technique accounts for one third of each fixture's artifacts and
half of its recipe keys, and its fragment recompiles on every coverage edit.
Changing the per-draw `Threshold` changes no build input, so it requests no
compile; it is a runtime uniform value (see [Masked coverage](#masked-coverage)).

#### Device pipeline preparation

`RenderGraph::GetPipelineReport` reports what the device did with the recipes
of an initialized graph. It returns one row per used technique, keyed by recipe,
plus the device totals from `rhi::GetPipelinePreparationReport`
(`ludus/graphics/rhi/pipeline_preparation.h`). A generated package header
carries `RECIPE_KEYS`, the bytes of `inventory.recipes[].key` for each routed
technique and target. The row for the device's target therefore uses the same
key as `build-report.json`. Version 35 runtime generations (`.lurgrt`) carry the same keys for the routed
techniques and targets. Older generations, hand-built programs, and techniques
with ambiguous keys report `HasRecipeKey == false`.

| Field | Contents |
| --- | --- |
| `Recipe`, `HasRecipeKey` | Technique, the device's shader target and, when known, the recipe key |
| `NativePipelines` / `ReadyPipelines` | Native pipelines compiled from the technique's stages, and how many completed |
| `DrawnPipelines` | Of those, pipelines that an accepted draw used |
| `PrewarmSeconds` / `QueueSeconds` | Native creation time, and time spent queued in `RequestPipeline` before creation started |
| `FirstUseMisses` | Draw requests that found the recipe still preparing: rejected `Render`/`Encode` calls plus RHI draw-time uses of a preparing pipeline |
| `Device` | Session totals: resident and preparing pipelines, native creations, shared requests, first-use misses, failures, preparation seconds, driver memory |

Times are wall-clock time on the owner thread. A synchronous backend measures
the creation call. Asynchronous preparation also includes worker queueing and
the delay until the owner thread polls for completion. Timing never enters
recipe, pipeline or package identity. The RHI never creates a pipeline inside a
frame, so a first-use miss is a rejected or skipped draw, not a hidden stall.
No backend reports driver memory for a pipeline: `HasDriverMemory` is false on
Metal, Vulkan, Direct3D 12, WebGPU and WebGL 2. Artifact bytes are not used in
its place.

One recipe becomes several native pipelines. A technique's Renderer context
prepares surface and offscreen variants, conventional and reverse depth, and an
overlay. Rows do not include pipelines the Renderer owns, such as composite,
lighting, deferred resolve and compute pipelines. Those pipelines count only in
`Device`. Stage pipelines are created directly for each graph. A second graph or
activated generation with identical stages therefore prepares its own native
pipelines. Only `rhi::RequestPipeline` callers with identical stage handles and
state share one native pipeline (`SharedRequests`).

The bilinear upscale pass, including the MetalFX surface copy, is the exception.
Its pipelines are reported in `Upscale`, not `Recipes`. Graphs initialized with
the same `RenderGraphProgramCache` share its shaders and layout. They request
the pipeline through `rhi::RequestPipeline`, so equal targets share one native
creation. `RenderGraphActivation` passes one cache to its active and candidate
generations. `GetProgramCacheReport` returns created and shared dependency sets.

| `Upscale` field | Contents |
| --- | --- |
| `Requests` | Pipeline requests the graph owns, one per target it draws (surface, RGBA8) |
| `SharedRequests` | Of those, requests that joined a pipeline another graph or generation had queued or created |
| `ReadyRequests` | Of those, requests whose native pipeline completed |
| `PrewarmSeconds` / `QueueSeconds` | Native creation and queue time of the ready pipelines; a shared pipeline reports its single creation |

See the [managed pipeline pilot](../architecture/renderer-systems.md#first-migration-and-acceptance)
for ownership, cancellation and retirement.

Bilinear pilot, measured on 18 November 2026 on an Apple M5 with Metal under a
load average of about 40–50. The build was `macos-clang-debug`, with three runs
of a 48×32 to 96×64 surface upscale. An unshared graph drew first. Then an
active graph and a candidate graph drew with one shared cache:

| | Active graph | Candidate graph |
| --- | --- | --- |
| Upscale requests / shared | 1 / 0 | 1 / 1 |
| Native upscale creations | 1 | 0 |
| Upscale native preparation | 0.25–0.28 ms | shares the active creation |
| Upscale queue time | 0.04 ms | shares the active creation |
| `Render` CPU time, after preparation | 0.39–0.49 ms | 0.39–0.49 ms |

The shared graphs' pixels equal the unshared graph's pixels. Each graph still
creates its own scene-stage pipelines, as described above.

The installed-SDK consumer `tests/sdk_consumer/render_graph_bilinear.cpp` runs
the same three graphs through the public API. It runs natively in the macOS
and Linux SDK jobs, under the Vulkan validation layer on Linux. In the browser
it runs in Chromium on the SwiftShader WebGPU adapter, through
`render-graph-bilinear-browser-test.mjs` in the "Renderer browser tests
(baseline)" job. It fails unless the candidate joins the active graph's
pipeline and both shared exports equal the unshared export byte for byte. One
`bilinear graph=` log line per graph reports requests, shared requests and
upscale prewarm and queue microseconds. The same line gives the wall time until
the graph was drawable and the `Render` CPU time. Browser builds need the
Linux-pinned SPIR-V validator, so the browser case has no local run.

Masked color and depth fixtures, measured on 14 November 2026 on an Apple M5
with Metal under a load average of about 17–26. The build was `macos-clang-debug`,
with three fresh processes per fixture. The Metal driver's own shader cache was
not cleared or controlled:

| | `masked_color` | `masked_depth` |
| --- | --- | --- |
| Device row | `MaskedColorAndDepth`, Metal key `b7286773…` | `MaskedDepthOnly`, Metal key `1a905536…` |
| Build recipe keys / keys prepared on this device | 4 / 1 | 4 / 1 |
| Native pipelines / drawn | 6 / 1 | 6 / 1 |
| Recipe prewarm, 3 runs | 1.9–2.3 ms | 0.46–0.63 ms |
| Device creations after `Initialize`, including the composite | 7 | 7 |
| First-use misses | 0 | 0 |
| Creations added by a `Threshold` edit and a moved item | 0 | 0 |

The device prepares only the routed technique on its own target. The unrouted
technique and the WGSL keys in the build inventory cost the Metal device
nothing. Of the six native pipelines prepared for the routed recipe, one is
drawn by a single-pass offscreen graph. The surface, reverse-depth and overlay
variants are prepared but unused here. Vulkan and WebGPU records come from CI.
The native shader-worker reload fixture exports the recipe digest and preparation
counts for initial and replacement generations. Its owner-thread sample covers
polling and render submission while the driver's replacement work is paused.
First readback is measured separately. The queue and native time fields sum
individual pipelines and can overlap. The installed SDK runtime fixture checks
that the same recipe reported by its compiled header is ready before drawing
either activated generation. Use the [Qt edit trace](editor-workspace.md#trace-a-shader-edit-to-its-first-paint)
to correlate a native editor replacement with the first updated image.

#### Native renderer reload measurement

The shader-worker reload fixture used one 96×64 raster graph on Apple M5 and
the Metal implementation shipped with macOS 26.6 (25G72). Slang 2026.1.2 built
Metal and WGSL. Filling an empty cooked-artifact cache took 5.97 s with six
stage misses. Rebuilding the same graph took 1.41 s with six hits and produced
the same runtime SHA-256 (`351174d7…`). Changing the fragment color from red to
green kept the CPU interface identity (`7c90fffb…`) and compiled two stages.
The active Metal recipe changed from `4e5993a5…` to `2fc3249f…`.

The renderer ran twice in fresh processes with the same cooked files. Driver
caches were left under OS control and host load was high. These are two observed
runs with unknown driver cache state.

| Metal renderer measurement | First process | Fresh process repeat |
| --- | ---: | ---: |
| Startup, staging request to observed readiness | 2478 ms | 63.1 ms |
| Startup, first service to verified readback | 2514 ms | 84.6 ms |
| Startup recipe, summed native creation | 27.6 ms | 26.5 ms |
| Replacement, latest staging request to observed readiness | 924 ms | 19.8 ms |
| Replacement recipe, summed native creation | 71.3 ms | 10.7 ms |
| Owner-thread poll and submission while replacement held, p95 / maximum, 32 frames | 3.46 / 14.6 ms | 1.47 / 5.65 ms |

Each recipe prepared six pipelines, drew one, and reported zero first-use
misses and zero recipe queue seconds. During the injected hold, all sampled
frames matched the original red frame. The superseding generation produced
green. Failed native compilation and a mismatched CPU interface preserved
green. The CPU submission samples exclude readback and do not measure GPU work.
The first-process startup wait exceeds the time attributed to recipe creation.
These results leave the rest of setup and owner-thread scheduling unallocated,
so they do not establish grounds for a hybrid pipeline.

On the same Metal device, the independent installed-SDK fixture rendered
opaque and masked graphs through both compiled headers and cooked runtime
generations. It checked the recipe key and readiness before each dependent
draw and compared every exported pixel across both paths.

Cold startup and transitions in an independently packaged Release app, hosted
Editor Play with identical input, and the admitted browser viewport still
require qualification. Track the remaining measurements in
[#1253](https://github.com/The-Ludus-Project/Ludus/issues/1253).

### Acceptance evidence

The `[pipeline-preparation]` cases cover the device report. In
`ludus_rhi_render_tests` they check direct creation, two compatible requests
sharing one native pipeline and a first-use miss with paused native preparation.
In `ludus_renderer_render_tests` they check that the masked color and depth rows
carry the generated recipe keys and are fully prewarmed. They also check that a
`Threshold` edit or a moved item creates no native pipeline, and that a second
identical graph prepares its own. `test_render_graph_execution` checks that the
generated `RECIPE_KEYS` match `inventory.recipes` for the routed technique only.

`test_render_graph_build` covers deterministic clean/warm builds, transitive
invalidation, the variant cost inventory (cold/warm builds, shared-include and
isolated stage edits, a pass-order change, two configurations sharing a stage
and reuse within one build), independent target packing, budgets, strict source boundaries,
corrupt artifacts/descriptors, cancellation/staleness/compiler failures, Busy,
CLI/backend equivalence and unchanged prior publication. Pinned Slang acceptance
can be enabled with `LUDUS_RG1_SLANG`; optional `LUDUS_RG1_CXX` compiles/runs the
generated header. `tests/sdk_consumer/verify_render_graph_build.py` exercises the
installed wheel/SDK helper outside the checkout, clean/warm builds, real include
invalidation, compiler failure, relocated package verification and generated CPU
packing under ASan/UBSan. `render-graph-browser-test.mjs` validates emitted WGSL
and GLSL stages on pinned Chromium's software adapter; this is shader admission,
not a rendering or physical-GPU performance claim.

Local macOS evidence covers pinned Slang Metal/WGSL, pinned Chromium WGSL
admission and Clang 18 generated packing. On macOS 26.6 the local sanitizer
packing executable and an empty Clang 18 sanitizer control both stall at startup;
local ASan/UBSan acceptance is unavailable. CI runs the packing fixture with
sanitizers on its supported macOS/Linux hosts.
CI includes installed macOS Metal/WGSL and Linux SPIR-V/WGSL/GLSL acceptance.
Linux SPIR-V/GLSL evidence must pass that job; it is not inferred from macOS.
DeviceCapabilities, SceneCoverage, PipelineReadiness and GpuExecution remain
explicitly pending even after successful RG1 publication.


## Execute cooked static graphs (RG2)

Use an explicitly authored Renderer instance interface when creating build sources:

```bash
ludus render-graph new render-graphs --output offscreen
ludus render-graph new-build render-graphs/main.lurender.json --renderer-static --profiles metal wgsl
ludus render-graph build render-graphs/main.lushader.json out/raster-package \
  --helper /path/to/sdk/lib/cmake/Ludus/shaders --compiler /path/to/pinned/slangc
ludus render-graph emit-runtime out/raster-package out/RasterGraph.h --name RasterGraph
```

For a depth export, use `new ... --output depth`: the saved graph selects the
already declared DepthOnly technique. Neither disconnecting color nor
`emit-runtime` invents shader programs. Both declared techniques still enter the
bounded offline build; the generated execution header includes only selected
stages. A nonvoid depth function rejects at shader compilation instead of silently
discarding its return value. Generic `new-build` manifests (clip-space starter
inputs) still reject; executed techniques keep the `RendererStatic` instance
interface and may add the per-draw uniform bindings described below.

The source and installed SDK expose the same build helper:

```cmake
find_package(Ludus REQUIRED COMPONENTS GraphicsRenderer RenderGraphFormat)
add_executable(my_viewer main.cpp)
target_link_libraries(my_viewer PRIVATE Ludus::GraphicsRenderer)
ludus_compile_renderer_shaders(TARGET my_viewer SHADERS renderer_composite)
ludus_compile_render_graph(TARGET my_viewer NAME RasterGraph
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/render-graphs/main.lushader.json")
```

`LUDUS_SLANG_COMPILER`, and for declared SPIR-V/GLSL profiles
`LUDUS_SPIRV_VALIDATOR`/`LUDUS_SPIRV_CROSS`, identify prepared pinned host tools.
No configure/build step downloads tools. `ROOT` defaults to the manifest's
directory; use a dedicated source directory outside generated output. Nested
graph/shader paths are package relative; `new-build --root` preserves this owner.
`CONFIGURATION` defaults to Default. Target-local build outputs contain immutable
RG1 generations, a stage cache and the generated `RasterGraph.h`. Source and
installed helpers reuse the exact Python services; the SDK includes their stdlib
modules, so CMake generation requires Python but no installed wheel or checkout.

At setup, include `RasterGraph.h` and `renderer_composite.h`, call
`RasterGraph::MakePlan()` and `RasterGraph::MakePrograms()` in namespace
`ludus::render_graph_packages`. Pass the installed
`ludus::shaders::renderer_composite::Vertex()` and `Fragment()` descriptions to
`MakePrograms`; built-in recipe paths/entry points stay with Renderer. Initialize
`ludus::graphics::renderer::RenderGraph` with those values and the owned RHI
device. Ready permits Update; Pending requires Poll between frames. Generated
shader strings/reflection arrays have static storage. Pipeline/device/capability
failure never becomes a request to compile at draw time.

The World/extraction adapter supplies borrowed tables of `RenderGraphMesh`,
`RenderGraphItem` and generation-local `ViewDescription`, then a nonzero revision
and explicit coverage policy to Update. Emit one item for each intended
submesh/material slot, with a unique stable source identity; do not filter
incompatible items out beforehand. Static geometry and runtime transform/color
values are copied before Update returns. Camera input order and required target
indices are emitted into the plan. Each active camera must reach its designated
surface color or exported image, independently of another camera’s route.
View matrices must use the authored conventional [0,1] depth convention.

`RejectIncomplete` is the shipping policy. `DiagnosticColor` can admit an editor
marker route for unsupported material/layout inputs. Known static positions use
magenta overlay geometry; an unknown vertex layout requires explicit finite
mesh bounds and uses a bounds proxy without reading unknown vertex data.
Diagnostic overlay draws never write required depth, and the coverage record
stays Unsupported. Transparent, masked and deformation contracts remain
unsupported even when invisible or rendered diagnostically. Explicit exclusions
are reported separately. Duplicate source identities or unapproved repeated
camera/role coverage remain conflicting under either policy.

`GetReport()` describes the latest candidate; `GetDrawableSceneRevision()`
identifies the last Ready extraction. `GetOutputSceneRevision()` identifies a
valid completed producer’s pixels; it returns zero while that producer is pending
or invalid and never relabels old pixels after a new scene becomes Ready. Actual
platform presentation/external consumer completion remain the caller’s ownership.
Pending or failed replacements preserve
that extraction. A rejected newer report remains rejected if an older pending
candidate becomes drawable. Coverage records belong to the graph until the next
Update/Reset. Mesh streaming and camera changes cause a fresh scan/preparation;
there is no coverage cache that can hide changed inputs.

For an export-only graph, prewarm its consumers with GetExportAllocation after
initialization. This borrows the allocation/aspect without claiming valid pixels.
Begin one caller-owned RHI frame, call Encode, then draw the prepared consumer
(e.g. Renderer composition) in that same frame. Encode does not acquire or present
a surface. End that frame with an actual submission token and pass it to
ConfirmSubmission whenever HasUnconfirmedEncoding is true, including after a
partial encoding failure. A missing/failed submission invalidates output; a
foreign token rejects. The actual token must belong to the encoded frame.
Update/Poll/Render cannot replace that unconfirmed encoding. Completion and
GetOutputSceneRevision/GetExport remain separate from submission admission.
This path lets offscreen rendering and presentation share one submission.

Render is a whole-frame convenience that acquires, clears and ends the carrier
surface under existing RHI rules, including for export-only roots; use Encode
when the caller owns frame composition. Call Render between frames with the
surface owner’s current drawable pixel width
and height and an empty completion token. It submits retained Ready views in
authored serial order and creates no shaders or pipelines. Resize preflight,
pending producer or device failure preserves the drawable extraction. The
acquired dimensions are rechecked; if a resize races acquisition, ending that
frame may clear/present the surface. Failed partial encoding returns actual
completion when available and invalidates export correctness; it does not roll
back accepted GPU work or promise unchanged surface pixels.

After producer completion, GetExport returns the graph-owned texture allocation
and Color/Depth aspect. Create the matching sampled RHI view; finish every
consumer before another Render or Reset. Export ownership is borrowed, not
transferred. Reuse is conservatively completion gated. Distinct logical depth images cannot
share one private color/depth allocation, and one plan has at most one acquired
surface owner; such topology is rejected before GPU setup. Depth is the allocation’s
private depth aspect; a depth-only graph currently pays for a compatibility RGBA8
allocation as well. Resize, foreign image import and history need another
qualified profile/generation; they reject here instead of silently changing
allocation identity. Reset before destroying the device.

The profile is bounded to 16 passes, 32 logical resources, 8 cameras, 1024 draw
items and 256 meshes. It qualifies RGBA8/Depth32, single-sample static geometry,
TriangleList, no culling, counter-clockwise front and conventional
Less/depth-write, for the opaque and explicitly authored masked families. A depth
export does not establish pre-Z equivalence for later shading with another
comparison, transparency, custom depth or deformation path. Arbitrary programs
with those semantics require explicit author qualification and parity fixtures.

### Per-draw uniform values

Add RG1 uniform bindings to the techniques' programs in a `--renderer-static`
manifest. Fields are `Float32`–`Float4` in slots 0–7, as in RG1. The emitted
header exports `UNIFORM_VALUE_COUNT` and one `UNIFORM_VALUE_<SCHEMA>_<FIELD>`
offset per schema field, for example:

```cpp
ludus::foundation::StaticArray<ludus::foundation::float32, RasterGraph::UNIFORM_VALUE_COUNT> values{};
values[RasterGraph::UNIFORM_VALUE_MATERIAL_TINT + 0] = 1; // Tint is Float3.
values[RasterGraph::UNIFORM_VALUE_MATERIAL_GAIN] = .5F;
item.Uniforms = {values.GetData(), values.GetSize()};
```

Values are grouped by uniform schema in identifier order; techniques reading one
schema share its values. Every item that is not intentionally excluded must supply
exactly `UNIFORM_VALUE_COUNT` finite values. An unbound plan requires none. Values
are copied before Update returns. Renderer packs them with the selected backend's
reflected layout: Metal, SPIR-V, WGSL or GLSL ES, never by reinterpreting a host
struct. Equal value sets share one immutable uniform buffer and binding snapshot
and stay instanced. Each bound technique admits at most 16 distinct sets per
extraction; more return CapacityExceeded and preserve the drawable scene.
`GetLastRejection` then reports `UniformSets`, and the report's
`UniformSetTechnique`, `UniformSetSourceId` and `UniformSetExcessItems` name the
technique, the first item beyond the limit and how many items match none of the
admitted sets. Each
item carries at most 64 logical values, a plan at most 16 bindings, and each block
at most 1024 bytes. A vertex and fragment stage may share a slot only with an
identical schema and layout. Changing values republishes the extraction and never
creates a shader or pipeline. The diagnostic magenta route is unavailable when the
opaque color technique binds uniforms, because it cannot honor the instance color.
Coverage stays Unsupported. Per-view values, matrices, arrays, textures and storage
bindings remain unqualified.

### Masked coverage

Declare `material: DefaultMasked` on the graph raster and author both
`DefaultStaticMasked` techniques. Share the coverage function between their
fragments through an include, and give the depth-only fragment its own program.
The checked-in [masked fixtures](../../tests/sdk_consumer/rg2/masked_color/main.lushader.json.in)
discard by a per-draw mesh-space threshold:

```slang
void ApplyCoverage(RasterVarying value)
{
    if (value.PositionMesh.x < mask.Threshold)
    {
        discard;
    }
}
```

Masked techniques cover only items declared `RenderGraphMaterial::Masked`, and
opaque techniques cover only `Opaque` items. A graph with both families serves
mixed scenes, each item drawn only by its own family's passes. `Transparent`,
`Unsupported` and deformation contracts are still rejected under either family.
Renderer rejects a masked depth-only fragment identical to the opaque depth
fragment, or a masked geometry stage that differs between the masked techniques. Renderer prewarms additional
finite built-in state combinations; these physical PSOs are separate from RG1’s
authored recipe budget. RG2 makes no scheduling/memory/performance improvement
claim. Interactive editor adoption, graph editing and reload are RG3.

#### Masked visibility producers

A visibility consumer reads the identity/depth pair that the raster immediately
before it writes. That producer clears and stores both aspects from the
consumer's view and may be `DefaultOpaque` or `DefaultMasked`. Masked
techniques draw only masked items, so a scene with opaque and masked items
uses two producers: a raster of one family clears and stores the pair, then a
raster of the other family loads and stores it, immediately before the consumer.
Each pixel then keeps the nearest fragment that either family's coverage keeps,
and the consumer reconstructs that surface. Both producers use the visibility
vertex layout and fragments that call `EncodeVisibility`. The masked producer's
fragment applies the same coverage function as its depth-only technique and
reads each item's per-draw uniform values. The
[masked visibility fixture](../../tests/sdk_consumer/rg2/masked_visibility/main.lurender.json)
wires an opaque producer, a masked producer that discards by a mesh-space
threshold, and a software-traversal resolve.

The cooker rejects a Load producer without an immediately preceding Clear
producer of the pair, and two producers of the same family, which would draw
each of their items twice; its message names both passes. The renderer applies
the same rule when it initializes a plan, and records both producers in the
consumer's ordered graph. The `[visibility][masked]` GPU test renders the
fixture's two quads and changes one item's threshold through its uniform values.

`test_render_graph_execution` checks lowering, rejection, deterministic header
publication, profile bounds and the RG1 nested-root/packer-name regressions. It
also checks uniform table lowering, merged stage slots, the interface identity
changing with uniform schemas and layouts, masked technique lowering, masked
coverage needing its own depth function, and still-rejected transparent
materials, deformation layouts and masked plans without masked techniques.
Renderer `[render-graph]` unit tests cover per-draw packing for the selected
target, set deduplication and its bound, incomplete or nonfinite values,
mismatched stage interfaces, malformed and missing target layouts, masked family
coverage, mixed opaque/masked views, and masked depth/geometry admission. Native
GPU tests render the `bound` fixture's per-draw values, compare its cooked
`.lurgrt` uniform tables and pixels with the compiled header, and require the
`masked_color` and `masked_depth` exports to agree byte for byte in depth and
pixel for pixel in coverage.
Renderer’s deterministic tests cover mixed material slots, visibility-independent
coverage, missing/conflicting routes, streaming readiness/failure and preserved
revisions, resize preflight and export initialization/completion. Native GPU tests
compile the actual graph package via the shared CMake helper, render changing
camera/instance inputs, compare direct/offscreen color byte for byte within one caller-owned frame and sample
DepthOnly output at independently expected geometry/background depths. The
installed `verify_render_graph_execution.py` fixture checks relocated CLI/CMake
header equivalence and rejects a nonvoid depth function with real Slang.

Local qualification uses warning-clean Clang 18 production code, pinned Slang
Metal/WGSL and Metal pixel regressions. CI additionally compiles/renders the
SPIR-V/Vulkan profile and qualifies installed SPIR-V/WGSL/GLSL headers. WGSL
stage admission alone does not establish browser runtime graph execution. The
installed RG3 runtime fixture (see [RG3 acceptance evidence](#rg3-acceptance-evidence))
also executes a compiled-header graph on WebGPU in the browser CI job. The RG2
Renderer unit suite also passes UBSan locally; ASan still stalls before
main in an empty control executable on this host. RG2 WGSL stages pass pinned
Chromium software-adapter admission.


## Edit and reload graphs (RG3)

RG3a delivers the editing, diagnostics and activation half of the
[RG3 contract](../architecture/render-graph-authoring.md#editor-interaction-diagnostics-and-hot-reload):
a tree, field inspector, connection table and source editor, and runtime
generations with atomic activation. RG3b adds the node canvas and the trusted
in-editor preview; see [Node canvas and preview (RG3b)](#node-canvas-and-preview-rg3b).

### Edit in the Render Graph document

Open a project and open the **Render Graph** document. It shows the project's
`graphs/Main/main.lurender.json`, or else the
[engine default](#start-customizing-the-renderer). To edit another graph, choose
**File → Open Render Graph...** and select a root `.lurender.json` inside the
project, or double-click a render graph or shader in Project Explorer. Its
directory is the package root. The document
loads every `.lurender.json`, `.lushader.json` and `.slang` file below it; hidden
and `out` directories and symlinks are skipped. Its limits are what the CLI accepts:
the 32 graph documents of `ludus_tools.render_graph` plus the 128 manifest and shader
files of one `ludus_tools.render_graph_build` snapshot, so 160 files of at most
128 KiB each and 6 MiB in total. The editor reads these numbers from the two modules
when it is configured, so a package the CLI can build always opens.

When a template or an edit would exceed a limit, the message names the limit, the
package's current count and what the change needs, and the draft is preserved. To
make room, remove a template or library you no longer use: right-click its Subgraph
node on the root canvas and choose **Delete Subgraph and Library**. That one undoable
edit deletes the node, its library graph and the shader programs and sources that only
that library uses, such as a template's `veach_guibas_mis/main_shaders/` files; **Save**
publishes the deletions. See [remove a template or library](#remove-a-template-or-library)
for what it keeps.

For a project without graph sources, the document shows the engine default, and build
actions work on it right away. Use **File → New Render Graph...**, as described in
[graph creation](#create-a-saved-graph-and-import-it), to start another graph.

![The Render Graph document at 1280×800: source tree and node canvas in the centre, the node inspector in Properties on the right](images/editor-render-graph-document-1280.png)

The document is the package's source tree beside three views, switched by the
segmented control in the document header: **Canvas**, **Source**, **Plan** (and
**Textures** on native builds). The header's first row has the **Outline** button,
that control and the open graph's path; its second row has the root **Configuration**
to validate and cook. The document has
no command buttons of its own; its commands are in the **File** and **Build** menus
and on the Render Graph toolbar (see the
[editor workspace layout](editor-workspace.md#workspace-layout)).

- **Properties** (the tool window, F4) edits the node selected on the canvas, in the
  source tree or by Error List navigation: its authored fields by stable ID, its
  layout position, removal (which also drops its connections and layout position),
  new nodes, and `node.port` connections in the configuration. Layout x/y edits
  only change the `layout` record; consecutive moves of one node coalesce into one
  undo step.
- **Source** edits graph, build-manifest/schema and shader text directly in the
  shared document draft/history. Save publishes accepted changes; rejected text
  admission restores the previous accepted source. See
  [in-app source editing](#edit-shader-sources-inside-ludus) for commands,
  undo grouping and native shader formatting. Generated wrappers and packages
  are build products and never editable sources.
- An explicit **Compile Shaders** or **Build & Preview** registers missing techniques
  for complete pipelines in older graph packages as one undoable draft edit.
  **Save** publishes the repaired manifest; shader sources are preserved. Automatic
  saved-source Live Preview does not rewrite the saved package.
- **Plan** shows the deterministic serial plan of the last validation, or the last
  build's report.
- Edit > Undo/Redo and Save act on the render-graph draft while the Render Graph is
  the active document, including while you edit it in Properties.
  Save writes only changed files, each through an atomic replacement, and first
  checks that disk still holds the bytes that were loaded or last saved. An
  external change returns a conflict and writes nothing. Template shader directories
  are created before any changed files are published in an existing package. A
  blocked or linked parent directory fails Save before graph/manifest references
  change, leaving the draft available for retry. Graph documents are
  saved in the same canonical form as `ludus render-graph new`.

Closing the project, opening another one or launching a build asks to save or
discard a dirty render-graph draft.

### Validate, build and cook a draft

**Build → Validate Render Graph** (Ctrl+F7), **Build Render Graph** (F7) and **Cook
Render Graph Runtime** run the installed
`ludus --json render-graph` backend as a separate process; the GUI never waits
for it; **Cancel Render Graph Job** (Ctrl+Break) stops the running job. Results and
diagnostics appear in the **Error List**; double-click a row to select its graph
node or open its source line. The workspace status area stays bounded when a compiler
returns a long report; scroll it to read the full message or select text to copy it.
Validate and Build first write an immutable copy of the current draft to
`out/render-graph/drafts/` in the project and delete it afterwards, so unsaved
edits can be checked without touching saved sources. The same files give the
same result through the CLI:

```bash
ludus --json render-graph dump graphs/main.lurender.json --root graphs
```

A result names the draft revision it checked; a later edit marks it as describing
an older revision. Results from a cancelled job, an earlier request or another
project are discarded. Build resolves the saved project's current native profile
through the same SDK resolver as ordinary project builds: a saved local SDK
selection takes precedence over an installed locked SDK in the shared store.
Its installed `lib/cmake/Ludus/shaders` directory supplies the shader helper and
toolchain pins. Ordinary offline compilation does not require the optional
`native_worker.py` client, so SDKs that predate native-worker support remain usable.
That client is required and included in tool identity only when a native worker
is selected. Slang and, when needed, the SPIR-V validator and SPIRV-Cross come
from the selected local setup preset or the editor's prepared shader tools.
No path entry is needed for **New Graph → Build & Preview**. Loading and building
do not download tools, repair the project or write into the engine/SDK.

Stages missing from the stage cache compile concurrently: up to half the host's
logical CPUs (at most eight compiler processes), and never more native-worker
requests at once than the worker reports it serves (`concurrency` in its replies;
workers that omit it serve one). Results publish to the cache in build order, so a
concurrent build produces the same generation as a serial one. When stages fail,
the build reports the first failing stage in build order, as a serial build would;
stages after it are cancelled, while earlier ones still complete and are cached.
A rebuild after an SDK or tool change, which invalidates every stage, therefore
takes about as long as its slowest stage rather than the sum of all of them.

Build publishes to `out/render-graph/<graph>/build`. Cook Runtime writes
`out/render-graph/<graph>.lurgrt` from that build tree. These paths are resolved
from the project's canonical location, so a project opened through a symlink
still builds inside its own folder. Build and Cook Runtime refuse a graph whose
package lies outside the project.

### Build settings

**Tools → Options... → Render Graph** holds the render-graph build settings and
shows the paths the last automatic build resolved. Its **Override detected shader
tools (advanced)** checkbox explicitly enables manual paths for an exceptional tool
setup; an override needs at least the SDK shader helper and the Slang compiler, and
the dialog refuses OK until both are set. Turning the override off keeps the paths
for later but builds detect tools again. Old editor-wide path preferences do not
override project detection, and switching projects clears these overrides.
Each automatic build resolves selection again, so SDK switches and repairs take
effect without restarting the editor. Missing/incomplete SDKs or tools report a
setup error; use **Project → Repair Project Setup**. A selection change during
compilation/cooking rejects publication and retains the previous runtime.
**Native shader worker** is an editor preference that stays across projects (see
[editor and game clients](#editor-and-game-clients)).

The same automatic path is available to tooling without the editor:

```bash
ludus render-graph build graphs/Main/main.lushader.json out/graph-build \
  --project /path/to/game --tooling-root /path/to/prepared/ludus \
  --runtime-package out/graph.lurgrt
```

`--tooling-root` is unnecessary when the selected local preset records all required
shader-tool paths. Explicit `--helper`/`--compiler` arguments remain supported for
standalone packages. Pin/version, reflection and publication checks still apply.

### Mapped diagnostics

With `--json`, a failure's `error.location` names its authored owner:

| Failure | Location fields | Editor action |
| --- | --- | --- |
| Source/document error | `source`, optional `configuration` and `node` | Selects the configuration or node |
| Expanded-plan error | `source`, `configuration`, `node`, `instance` (nested path such as `Main/raster/draw`) | Selects the node in its own library |
| Shader compiler error | `source`, `line`, optional `column` and `length`; `diagnostics` lists up to 32 compiler messages | Opens the function file at that line and column; the Code tab marks each message |
| Generated wrapper error | `generated: wrapper.slang`, `program`, `line` | Opens the program record in the build manifest |

`column` is a one-based Unicode scalar column and `length` counts Unicode scalars
(0 marks a position, such as a missing `;` at the end of a line). The tool takes
them from the caret Slang prints under the source line, after checking that
Slang's echo, with its four-column tab stops and byte-counted columns, matches
the captured source. When Slang truncates a long line or prints no caret, the
location stays line-only rather than guessing.

Locations are package-relative and never contain machine paths. Activate a
diagnostic (double-click or Enter) to navigate to it. Wiring diagnostics add
`port` and `direction` (`input` or `output`); the canvas rings that connector and
marks its owner. A removed connector falls back to the owner. Editable field
diagnostics use a stable `field` key, such as `invocation.dimensions` or
`depth_load`, to open the shared canvas node editor, select its tab and highlight
the control. These actions work with Properties hidden and do not change the draft
or undo history. Markers clear on graph rebuild or replacement of the report.
Reactivating a report after its captured source identity changes labels it as an
earlier source version and asks for validation again.

Graph validation returns an ordered `diagnostics` array with `code`, `severity`,
`message` and `location`. Supported wiring, missing-input, pipeline profile and
ray launch errors also include bounded `expected`, `actual` and `repair` strings.
The Error List shows each record once; selecting a row displays its complete
message and repair guidance in a scrollable details area. The CLI's text mode
prints each issue and these details too. For compatibility, top-level `error.code`,
`message` and `location` still describe the first issue.

#### Locate the authored JSON value

For a wire type mismatch, the message names the producer, the type it supplies,
the consumer, the type its input accepts and a compatible reconnection. The
**Sites** menu in the Error List opens either endpoint assignment in Source.
When the producer type comes from an authored target, interface or pipeline
port, **Producer declaration** opens the type field, including in an imported
graph. If two consumers report the same unexpected type, inspect that
declaration before changing either wire.

Invalid interface port types with the same schema rule and structural field
in one file share a summary row. Open **Sites** to see each configuration, JSON
property path and position. The error count includes each failing occurrence.
Editing one value and validating again refreshes the list. Double-clicking an
individual wire diagnostic still opens its canvas connector.

In CLI JSON output these destinations appear in each diagnostic's `sites`.
Each site carries a package-relative `source`, a JSON Pointer `path`, and the
SHA-256 of the exact UTF-8 input. A known range starts at zero-based
`byteOffset` and occupies `byteLength` bytes, including the quotes around a
string. `line` and `column` are one-based and the column counts Unicode scalars.
An unknown range retains its path and omits the offset and position fields.
The editor checks the request, document revision and source digest before
opening a site. After an edit, including whitespace or undo, validate again
for fresh locations. Source edits enter the usual undo history. Saving a draft
preserves its text. Validate and Build & Preview both run strict checks before
accepting a plan or publishing a new runtime package.

Collection stops between dependent phases: invalid source/schema/imports prevent
wiring analysis; broken wiring prevents execution checks; missing bindings or
pipeline declaration errors prevent resource lowering. Independent wires across
loaded configurations and missing ports/profile failures across retained nested
subgraphs are collected in authored order. Resource-version and initialization
checks remain fail-fast because later checks depend on successful lowering. Reports
contain at most 32 records (31 issues and an explicit omission notice when the
limit is exceeded); repair the reported issues and validate again. No partial plan
is published and failed validation preserves the last drawable preview.

Shader failure messages are portable too. The helper's own command echoes
(`+ <tool> <arguments>`, with absolute tool and temporary paths) are dropped,
because the stage descriptor and build manifest already identify tools and
inputs, and they would otherwise use up the 4 KiB message bound before the
compiler's diagnostics. In the remaining text, captured sources appear
package-relative, stage outputs as `artifact/`, helper files as `helper/` and the
compiler by its file name.

The shader helper (`compile_shader.py`) reports a compiler failure as one stderr
line prefixed `Ludus shader build: `, so the compiler's first diagnostic arrives as
`Ludus shader build: main_shaders/color.slang(3): error 30015: ...`. The mapper
accepts that prefix; later compiler lines arrive unprefixed. The installed CLI
consumer and the editor tests assert the location from the pinned compiler's real
output.

### Runtime generations and activation

```bash
ludus render-graph cook-runtime out/raster-package out/main.lurgrt --configuration Default
```

`cook-runtime` accepts the same verified `--renderer-static` packages as
`emit-runtime` and writes the same plan records, stages and CPU interface
identity into a little-endian file described by
`ludus/content/render_graph_format/runtime_package.h` (layout version 11, with
independent raster shader pairs, native-only ray roles, structured storage records,
optional visibility/depth reads, per-pixel buffer strides, per-pass Scene data masks, view-relative size policies, pass names, uniform
binding/block/field records and GLSL ES block names; native-ray packages from
versions 6 through 10 with the current ray-image interface and raster packages from
versions 2 through 10 remain readable, with versions 2 through 4 implying full Scene
data. Older ray-image interfaces and software-ray packages require recooking). `emit-runtime`
headers also export `INTERFACE_IDENTITY`, which covers the vertex/instance
interface and the per-draw uniform schemas with their target layouts. With CMake, add `RUNTIME_PACKAGE` to
`ludus_compile_render_graph`; it sets `<NAME>_RUNTIME_PACKAGE` to the cooked file.

A graph cooked with [one kernel per ray program](#link-one-kernel-per-ray-program) is
version 50. It carries each extra program's kernel in its own stage role, one per
`Pass::RayProgram`, and ends with a mask of those programs. Each extra kernel shares the
bindings and workgroup of the persistent compute kernel, or of the record reader kernel
for a reader program. `RenderGraphPrograms::ProgramComputeArtifacts` and
`ProgramComputeMask` expose them, from decoding and from `emit-runtime` headers alike. The
decoder rejects a mask bit without a kernel, a kernel without a bit, a bit that no pass
dispatches and a version 50 package with native ray stages.

At runtime, decode the file into a `RenderGraphPackage` (bytes are copied, so the
source buffer may be released immediately) and pass it to a
`RenderGraphActivation` initialized with the host's `INTERFACE_IDENTITY` and the
installed composite recipes:

1. `Stage` prewarms the candidate beside the drawing generation. A different
   CPU interface returns Unsupported with `RestartRequired` and stages nothing.
2. Call `Poll` between frames. While pipelines are pending the active generation
   keeps drawing. When the report says `NeedsUpdate`, call `Update` with the
   current extraction; the candidate must prepare it before activation.
3. `Poll` publishes the candidate once it is Ready, only when the active graph has
   no unconfirmed encoding. `ActiveGeneration` changes, so re-query
   `GetActiveOrNull` and exports. The new graph reports no output revision until it
   renders, so it never relabels the previous generation's pixels.
4. A failed setup, failed pipeline or a candidate that rejects an extraction the
   active generation accepts reports `Failed` with `LastFailure`; the active
   generation, its pixels and output revision are unchanged. A newer `Stage`
   supersedes an unactivated candidate.

A host that fills per-draw uniform values by field name, rather than through its
compiled `UNIFORM_VALUE_*` offsets, can also admit generations whose uniform
schemas differ from its own. Headers export `VERTEX_INTERFACE_IDENTITY`, the same
digest without the uniform schemas. After `Initialize`, pass it to
`RenderGraphActivation::AdmitNamedUniforms`. `Stage` then accepts a package whose
interface identity differs when its `RenderGraphPackage::GetVertexInterfaceIdentity`
matches; any vertex or instance difference still returns `RestartRequired`. Packages
with uniform values carry that identity from runtime package version 49. Earlier
packages report their whole interface identity in its place, so recook them before a
by-name host admits their uniforms. The host reads each field's value offset from
the `uniforms` list of the resource names file (see the
[texture viewer's resource names](#texture-viewer)) and supplies exactly
`UniformValueCount` values for every drawn item, as `RenderGraph::Update` requires.
While a candidate prepares, the drawing generation and the candidate may read
different fields. Pass a `RenderGraphGenerationItems` to `Update`, with each table
packed for its own generation. Both tables list the same instances in the same
order. The Editor fills them from World
[renderable coverage](editor-workspace.md#masked-coverage-and-per-draw-values).

Export consumers of the active generation must finish before a `Poll` that may
activate, as before `Render`/`Reset`. The replaced graph's GPU uses retire through
RHI completion; unloading game code is a separate GameHost obligation and never
implied by activation.

### Schema changes and parameter migration

```bash
ludus --json render-graph schema-diff out/old-build out/new-build
ludus --json render-graph migrate out/old-build out/new-build --values values.json --defaults defaults.json
```

`schema-diff` compares logical schemas field by field and every program/target
binding layout. Any changed Uniform or Vertex schema or layout makes
`cpu_interface` `RestartRequired`: rebuild the host/game interface before
activating that generation. `migrate` maps `schema -> field -> numbers` (a
`Float32` uses one number). A value is kept only when the field identity and type
are unchanged. An added field or a changed type needs an explicit default, or the
result is `Rejected` with no values and exit status 1. Removed values are reported
as dropped. Field IDs are stable identities, so a rename is a removal plus an
addition. Neither command writes sources, values or packages.

### RG3 acceptance evidence

What each fixture establishes:

- `test_render_graph_authoring` covers mapped graph/shader locations, CLI JSON
  locations, draft-snapshot plan equality, layout-only digest stability,
  migration and restart verdicts, deterministic runtime packages and header/package
  identity agreement.
- Renderer `[activation]` tests cover decoding and malformed packages, first
  activation, pending replacements that keep drawing without creating pipelines,
  failed reloads that preserve output revisions, `RestartRequired`, activation
  waiting for a confirmed submission, completion-gated retirement and superseded
  candidates. They also check that caller bytes can be released after decoding.
- SPIR-V decoding: a generation carrying Metal, SPIR-V, WGSL and GLSL ES stages
  decodes each SPIR-V word little-endian, from a source buffer at an odd address,
  beside the text targets and their entries. A SPIR-V artifact that is not a whole
  number of words, or a vertex stage without its fragment stage for that target, is
  rejected as malformed. A role the generation does not carry stays empty, as it
  does in a compiled header.
- DXIL decoding: a generation may also carry Direct3D 12 DXIL stages (target 4,
  `ShaderTarget::Dxil`). Their container bytes, which include zero and non-UTF-8
  bytes, reach `ShaderDescription::Dxil` and `DxilEntry` unchanged and are never
  read as text. An unknown target past DXIL is rejected as malformed. The cooker
  writes DXIL stages as bytes and requires a `DXBC` container. On Direct3D 12,
  Renderer prepares a graph from its DXIL stages, as it does from SPIR-V on Vulkan.
- DXIL builds: a manifest may list the `dxil` profile. Its stages compile on a
  Windows host through the pinned DXC: shader model 6.0, `LUDUS_DXIL` defined, and
  a container that `dxil.dll` must sign. Pass the directory holding the pinned
  `dxcompiler.dll` and `dxil.dll` as `--dxc-path`; `ludus_compile_render_graph`
  passes `LUDUS_DXC_DIRECTORY` there automatically on Windows. Without it a
  `dxil` build stops with `dxil requires --dxc-path`. The two libraries join each
  DXIL stage's cache identity only, so changing them recompiles DXIL alone. DXIL
  stages accept the bindings the Direct3D 12 raster profile allows: one resource
  per binding, uniform buffers, sampled color or depth textures and structured
  buffer reads in raster stages, and storage writes only in compute. Ray traversal
  programs are refused for `dxil`. On the Windows lane,
  `ludus_render_graph_dxil_tests` builds the rg2 pixel fixtures for `dxil`
  alone, cooks them, and checks that each `surface` and `bound` color stage decodes
  to a signed DXIL container with its entry. The same executable runs the portable
  RG2/RG3 pixel suite, the RG4 pool suite and the default-graph suite (clustered
  deferred against clustered forward, the forward-lit template, bilinear
  upscaling, mesh area lights and shadows) on packages cooked for `dxil`,
  headlessly on Direct3D 12 (WARP in CI); depth exports are read through
  depth-aspect views, and the deferred lighting resolve reads its light tables as
  fragment-stage structured SRVs. On Windows the default graph's manifest lists
  `dxil` alone. Graphs whose stages need ray traversal, descriptor arrays or
  storage writes outside compute do not build for `dxil`.
- The cooked-fixture `[render-graph][activation]` test decodes the CMake-cooked
  `rg2_surface.lurgrt` and compares it with its compiled header: plan records,
  CPU interface identity and every stage artifact (SPIR-V words, DXIL bytes,
  Metal/WGSL/GLSL text, entries and inputs). The host's native target (Metal on
  macOS, DXIL on Windows, SPIR-V elsewhere) must be present, and WGSL too outside
  Windows, whose fixtures carry `dxil` alone.
- The `[render-graph][gpu][activation]` test loads the same `.lurgrt`, activates
  it twice and compares its pixels byte for byte with the compiled-header graph.
- The installed-SDK check (`tests/sdk_consumer/verify_render_graph_execution.py`)
  requires identical `.lurgrt` bytes from three cooks of one package: the installed
  CLI's `cook-runtime`, the relocated CMake helper's `RUNTIME_PACKAGE`, and the
  source-tree tool. The generation's identity must equal the emitted header's
  `INTERFACE_IDENTITY`. The installed CLI also runs `schema-diff`.
- The installed runtime consumer (`tests/sdk_consumer/render_graph_runtime.cpp`)
  is built against the installed SDK for the host's single target: Metal, SPIR-V,
  or WGSL in the browser. It qualifies two cooked offscreen graphs in turn: the
  opaque static graph, and the `masked_color` graph, whose authored masked
  coverage reads a per-draw uniform value. For each graph it renders the compiled
  header's frame, then decodes the embedded `.lurgrt` and activates it twice. After
  each activation it reads the exported color back through the RHI and compares
  every byte with the compiled-header frame. The masked graph must also keep its
  covered half and leave the discarded half at the cleared background.
- Editor `[render-graph]` tests cover canonical JSON bytes, draft/save separation,
  undo coalescing, save conflicts, snapshots and diagnostic navigation. They run
  the real CLI to check that the editor and CLI produce the same plan and the same
  mapped failure.

`render_graph_authoring.py`, which provides `schema-diff` and `migrate`, ships in
the `ludus-tools` package behind the installed `ludus` CLI. The relocated CMake
helper installs only the build and execution modules. `cook_runtime` lives in
`render_graph_execution.py`, so the helper never imports the authoring module.

Platform status:

| Platform | Established | Evidence |
| --- | --- | --- |
| macOS / Metal | Decode, artifact equivalence, activation pixel parity, installed CLI/CMake/source byte equivalence, installed runtime consumer | Local Clang 18 runs; CI macOS jobs run the same suites |
| Linux / Vulkan (Mesa llvmpipe) | Activation pixel parity under the Khronos validation layer | The October 16, 2026 batch validation of `develop` commit `c2d299d0` ran the 20 non-hidden `ludus_renderer_render_tests` cases with none skipped, including this parity case, and reported no validation messages |
| Linux / Vulkan, added checks | SPIR-V decode and artifact equivalence; a dedicated `[render-graph]` step that fails on any skipped case; installed `.lurgrt` equivalence for SPIR-V/WGSL/GLSL; installed runtime consumer under the validation layer | CI "Development and SDK" job; not runnable on the macOS development host |
| Browser / WebGPU | `GraphicsRenderer`, including `RenderGraphPackage` and `RenderGraphActivation`, is part of the web SDK. A WGSL-only `.lurgrt` is decoded and activated twice in Chromium on the SwiftShader WebGPU adapter, with byte-identical exported pixels | `render-graph-runtime-browser-test.mjs` in the "Renderer browser tests (baseline)" job. First passed on October 17, 2026 (Chromium 140): two generations activated, zero mismatched bytes. Browser builds need the Linux-pinned SPIR-V validator, so this fixture has no local run |

Remaining gaps:

- WebGL 2 / GLSL ES: the browser fixture cooks only WGSL and requests WebGPU; no
  runtime generation is qualified on the WebGL 2 fallback.
- Browser delivery: the fixture embeds the `.lurgrt` bytes in the module. Fetching
  a generation at run time, and browser editor preview, are not established.
- Physical GPUs: Linux and browser evidence uses software adapters (llvmpipe and
  SwiftShader).
- RG3b editor preview on Linux/Vulkan is not covered by this evidence.
- No scheduling, memory or performance claim; RG4 owns measured pooling, aliasing
  and scheduling (see [RG4a pooling](#pool-transient-attachments-rg4)). The editor renders runtime generations only through the RG3b
  preview below.

## Node canvas and preview (RG3b)

RG3b completes the editor half of the
[RG3 contract](../architecture/render-graph-authoring.md#editor-interaction-diagnostics-and-hot-reload):
a visual node canvas over the same draft, and a trusted preview of the cooked
runtime generation on the editor's existing viewport device.

### Rename a node

Choose **Edit Node...** from the canvas context menu, edit **Name**, and press
**Rename** or Enter. **Rename Node...** in the same menu opens a focused name
editor. The Name controls are also available in Properties. Names must be unique
within their configuration: 1–63 ASCII letters, digits, underscores or hyphens,
starting with a letter. `input` is reserved for the configuration interface.
Rejected names show a repair beside the field and preserve the draft.

Renaming updates incoming and outgoing connections, configuration output sources
and canvas positions together in one Undo/Redo step, retaining selection under
the restored name. Other configurations, shared shader/program IDs and source
files retain their names. Cancel leaves the draft unchanged; **Save** publishes
the accepted rename with the graph.

### Edit shader sources inside Ludus

Choose **Open Source** from the graph to work in **Code**. The selected node's
shader opens when one is assigned. The package file picker opens other shaders,
editable graph JSON and the shader manifest. All tabs edit the same package
draft that the canvas uses. **Return to Graph** restores the node selection.
**Validate**, **Compile Shaders** and **Live Preview** are available while a package
tab is shown, including when reading generated source.

The editor provides line numbers, Slang coloring, current-line and matching-bracket
highlighting, and native text selection, clipboard and navigation. Strings and comments are excluded from
bracket matching; matching is bounded for responsiveness. Shader formatting and
unified source/canvas undo, native shader completion and signature help are
available. Symbol hover remains a future increment, described in the
[shared editor architecture](../architecture/editor-gui-systems.md#source-editing-direction).

When you open or paste Slang code, the editor converts Unicode line separators
(U+2028) to the file's usual newlines. Separators inside literals and comments
are preserved. The repair is undoable, and **Save** publishes the repaired draft.

Use **Focus Source** or **Shift+Alt+Return** while a package tab is active to
hide the surrounding tool windows and Shader API reference. **Restore Layout**
or the same shortcut restores the previous arrangement, selection and active
source. The View menu's **Focus Viewport** command also supports Source.
**Shader API** shows or hides the reference for the shader in context, including
when a definition opens generated source. It remembers its visibility and split
width across focus and source changes.
External editor and reload actions are grouped under the **Source** menu.

The compact editor strip exposes **Edit**, text size in points, **Wrap** and
indentation **Guides**, plus the caret's line/Unicode-scalar column and a
clickable diagnostic count. Text defaults to 13 points; size (8–32 points),
wrapping and guides persist for subsequently opened editor views. These are
presentation preferences: they never alter source bytes or undo history.
Wrapping is visual; it does not insert newlines. The Edit menu lists commands
with their shortcuts, and the context menu offers the same editing commands.

The status beside the source separates the current draft revision and unsaved
changes from compilation and the generation actually presented in the viewport.
**Save** publishes files. **Live Preview** builds saved sources, and the draft once
shader typing pauses; when it is off, use **Build & Preview** explicitly. A successful compile alone does not mean its
frame is presented. Verified presented sources show their captured document
revision and whether their renderer inputs match the current draft (layout-only
changes are excluded from that comparison). Pending or failed work keeps
the last drawable view; project/setup failures are identified separately in the
Error List. Older failed reports are labeled as earlier versions.

On macOS, use Command where
Ctrl is shown below (Qt's native shortcut mapping):

| Action | Shortcut |
| --- | --- |
| Find / replace | Platform Find / Replace shortcuts, also in the context menu |
| Go to line | Ctrl+G |
| Quick Open source in this package | Ctrl+P |
| Go to shader symbol in the current source | Ctrl+Shift+O |
| Go to definition / find references | F12 or Ctrl+click / Shift+F12 |
| Go to implementation | Ctrl+F12 |
| Go to symbol in the shader context | Ctrl+T |
| Navigate Back / Forward | Ctrl+Alt+Left / Ctrl+Alt+Right, or the mouse's side Back / Forward buttons over the editor |
| Indent / outdent selected lines | Tab / Shift+Tab |
| Toggle Slang line comments | Ctrl+/ |
| Duplicate selected lines, or current line | Ctrl+D |
| Move selected/current lines | Alt+Up / Alt+Down |
| Delete selected/current lines | Ctrl+Shift+K |
| Format shader document (native desktop) | Ctrl+Shift+I |
| Increase / decrease text size | Platform Zoom In / Zoom Out shortcuts |
| Reset text size to 13 points | Ctrl+0 |
| Next / previous diagnostic in the current source | F8 / Shift+F8 |
| Focus Source / restore layout | Shift+Alt+Return |

Enter retains the current indentation and adds one level after an opening Slang
brace. Slang automatically pairs parentheses, square brackets and braces outside
comments and strings, skips an existing closing bracket, and deletes an empty
pair together with Backspace. Enter inside an empty brace pair creates an indented
line with the closing brace on its own line. Disable **Auto-close Brackets** in Edit or the
context menu to retain ordinary insertion. Line commands, pair insertion/deletion
and Replace All each form one document undo step.
Find supports forward/backward wrapping, case matching, and replacement; Escape
closes its controls and returns focus to the source. Go to line uses one-based
line numbers. Ordinary text and JSON sources share the commands, with Slang
coloring/comment toggling enabled only for `.slang` files.
Slang coloring is lexical: besides keywords, built-in types, comments, strings and
numbers, it colors a name before `(` as a function, an all-capitals name as a
macro or constant, and a name after `struct`-like keywords or before another
name as a type. It reads only the current line, so it can differ from the
compiler's view; parameters, locals and members keep the text color.

#### Source navigation

The **Edit** and context menus expose source navigation alongside editing commands.
**Quick Open Source** searches the current package's source paths, including unsaved
added files. Type words to filter, use Up/Down and Enter to choose, or Escape to
cancel. Filtering never previews a jump or changes a draft.

**Go to Symbol** searches Slang's symbols in the current authored source, including
functions, types and members. Hold Ctrl (Command on macOS) to underline the name
under the pointer, and click it to request **Go to Definition** for that name.
Names in comments, strings and keywords are not links. **Go to Definition** jumps directly when the compiler
returns one mapped location; multiple definitions open a filterable chooser.
**Find References** lists its results in the **References** tool window
(**View → References**), grouped by file with each use's line, column and text.
The list stays while you follow it: activate a row to open that location. After
you edit the shader, the rows describe the earlier text, so activating one says
so instead of jumping to a wrong place; **Find Again** searches from the same
symbol in the current text.

**Rename Symbol** (F2, also in the editor's context menu) renames a name and
every use the language server finds. A box opens over the name with it
selected: type the new name and press Enter. When the rename also changes other
package files, or when you press **Shift+Enter**, a preview lists every file and
each change first; choose **Apply** or **Cancel**. The rename is one edit to the
package draft, so a single **Undo** reverts every file it changed, and nothing
is saved until you save. Escape or clicking elsewhere leaves the name as it was.
A rename that would change generated code, read-only shader context, a file
outside the shader's context, or an older version of the text is refused with
the reason, and nothing changes. The pinned `slangd` and `luslc` do not support
rename yet, so the command is disabled with that reason for them.

**Code actions** are fixes and refactorings the language server offers at the
caret, such as declaring a missing name. When the caret rests on a line that
has some, a light bulb appears in the gutter. Click it, or press **Ctrl+.**
(Command+. on macOS, **Show Code Actions** in the context menu), to list them;
the server's recommended fix is listed first in bold. Choosing one applies its
change as one edit that a single **Undo** reverts, in every file it touched.
Entries the server marks as unavailable, and actions that would run a server
command, are listed but disabled, with the reason in their tooltip. An action
that would change generated or read-only code is refused, and nothing changes.
The pinned servers offer no code actions yet. **Go to Declaration**, **Go to Type Definition** and
**Go to Implementation** (in the editor's context menu) behave the same way. **Go
to Symbol in Workspace** asks the server for symbols named like the word at the
caret across the captured context and lists those in authored sources. References cover the selected captured compiler context,
including its declaration, rather than a project-wide text search. These commands
share completion's native Slang process and selected program context, use the
current unsaved draft and reject replies/selections after source, caret, binding,
revision or context changes. Fix the reported syntax/tool/context problem and
request the command again if a result is unavailable.
Reference search is enabled only when the selected `slangd` advertises support;
otherwise its menu entry explains the limitation. Use **Find** for text matches.
An unsupported operation preserves the ready server, current source and selection.

A definition in the current file opens in place. Definitions in other package
files open in the main Code workspace, using an existing file tab or a reusable
preview tab. Exact unchanged package includes map back to editable drafts.
Generated interfaces, rewritten compatibility dependencies and inlined
surrounding context open as read-only source previews where you can inspect and
copy code. Unknown server URIs and invalid UTF-16 ranges
are omitted, never opened as arbitrary files. The context owner supplies exact
snapshot URI/file/hash records; navigation does not parse shader declarations or
guess source paths. Go to Symbol excludes generated surroundings.

**Navigate Back / Forward** returns through explicit source, symbol, line, Find and
diagnostic jumps across the package's Code tabs. It retains up to
64 locations in each direction and clears Forward on a new jump. Positions follow
edits while their buffer is open; after a source rebind they use clamped line/column
positions. Replacing a graph or project/epoch clears this view history. It does not
edit source, add an Undo step, save files or start a build. Ordinary arrow-key
movement remains native Qt navigation; the history shortcuts add Ctrl+Alt to avoid
taking over word movement. Use Command for Ctrl on macOS as in the table above.

Semantic symbol/definition/reference navigation requires native Slang and the same
mapping limits as completion below. Quick Open, line/diagnostic jumps and history
also work without Slang, including in the session-only browser editor.

#### Shader completion and signature help

In a native Source editor, press **Ctrl+Space** to complete a symbol, or type
one of the language server's trigger characters (`.` for members with `slangd`
and `luslc`). Type a prefix to narrow the suggestions. Up/Down selects an
item; Enter or Tab accepts it; Escape dismisses assistance. Completion uses the
current unsaved draft, including package includes, manifest-generated types and
bindings, scene/material APIs and shader functions. An accepted completion and
its additional source edits form one undo step; Save remains explicit.

Suggestions come from the language server, from built-in snippets (`if`, `for`,
`struct`, `func` and `compute` for Slang and LUSL) and from words in the shader
files you have open. They are ranked together by how well they match what you
typed, as in the command palette, so `acc` finds `accumulated`. After a `.`,
only the server's members are offered. A multi-line snippet is indented to the
line you insert it on.

The highlighted suggestion's documentation appears beside the list. When the
server supports it, the editor asks for a suggestion's details only once you
highlight it, so the list opens quickly and fills in as you move through it.
Some suggestions are **snippets** with placeholders, such as a call with its
arguments: accepting one selects the first placeholder. Type to replace it,
then press **Tab** for the next and **Shift+Tab** for the previous; a
placeholder that appears more than once changes everywhere as you type. After
the last placeholder, Tab moves the caret to the snippet's end. **Escape**, or
moving the caret out of the snippet, leaves the placeholders as they are. A
snippet with a transform (`${1/…/…/}`) is refused with a message, and the text
is unchanged.

Press **Ctrl+Shift+Space** inside a call, or type `(` or `,`, for signature help.
A command the selected language server does not support (for example signature
help with `luslc`, or Find References with an older `slangd`) is disabled, and
its tooltip names the reason.
The active parameter is emphasized. **Alt+PageUp/PageDown** selects another
overload when available. These two Space shortcuts use the physical **Control**
key on macOS, unlike the Command mapping of the ordinary editing shortcuts above.
The Edit/context menus also offer both commands.

The **Shader context** selector identifies the linked program/stage used for
semantics. A shared source can have several contexts; select the one whose
bindings and callbacks you are editing. The selector's text is selectable and
copyable; its tooltip names the owning package manifest. Context IDs identify
linked compiler units, including generated scene kernels, rather than canvas
node scopes. Changes to sources, schemas, authored settings or tool selection
invalidate earlier assistance. Compilation and validation remain authoritative
for target capabilities and build errors.

Assistance starts Slang's `slangd` lazily beside the project's selected `slangc`
(or the compiler override in **Tools → Options → Render Graph**). It captures a
temporary draft package and uses the same source-generation owner as shader
compilation. It does not download tools or save project files. Missing tools,
invalid graph/interface inputs and process failures appear directly below the
selector with a repair message. After repairing them, use **Retry assistance**
to refresh available contexts and start again. If the server exits unexpectedly,
assistance restarts it after one second, then two; after a third exit within a
minute it stays stopped until **Retry assistance**. LUSL sources use `luslc lsp`
from the project SDK the same way. The code status bar follows the active tab
and shows when its server is starting, ready, restarting or failed. Ordinary
editing stays available.

The initial provider needs an executable program context. Unassigned source files,
legacy compatibility rewrites of the editable file, repeated inclusion of that
file in one linked unit and include cycles through that file report an explicit
mapping limitation. Completion edits must stay inside the current authored file;
generated-file edits are rejected. Literal package
includes follow the build owner's existing rules; module imports are unsupported.
The static browser editor has no native Slang process and reports that completion
and signature help are unavailable. The searchable Shader API reference remains
available independently.

#### Hover and live analysis

Rest the pointer on a name for a moment, or choose **Show Hover** from the
editor's context menu, to see the language server's description of it together
with any messages at that position. Hover uses the prepared shader context only:
it never prepares one, so before the first completion or navigation request it
shows local messages alone.

Once a context is prepared, the server analyses the draft as you type and its
messages appear with a dotted underline. They are labelled
`Analysis (slangd)` (or `luslc`) in tooltips and hover, and listed in the
**Error List** with that origin, apart from the build's squiggles and rows,
which remain authoritative for build errors. Analysis rows never bring the
Error List forward while you type; activating one opens that shader's tab and
selects the message's range. Editing the draft clears its existing Analysis
underlines and rows while the server checks the new text. Reports for generated
surroundings or with a superseded document version are discarded. **Show Log**,
beside **Retry assistance**, shows the server's diagnostic output since it last
started.

With a prepared context, names are also colored by what the server knows about
them, over the editor's own syntax colors: `slangd` distinguishes, for example,
functions, parameters, properties and user types. The colors follow your edits
at once; a name you are changing keeps its syntax color until the server
analyses the new text. When a server reports folding ranges, it adds only kinds
the editor's grammar does not produce (such as `imports`), so folds you have
collapsed never move while a server starts, restarts or stops.

`slangd` also shows **inlay hints**: the parameter each argument binds (`value:`
before it) and the type a `let` deduces (`: float` after its name), drawn in a
muted box inside the line. Turn them off with **Show Inlay Hints** in the
editor's context menu (the choice is remembered); while they are off, hold
**Ctrl+Alt** (Command+Option on macOS) to show them until you release a key.
A hint at the very start of a line is not shown. None of these layers changes
the text, the clipboard, the undo history or the saved file.

#### Compiler messages in the source

After a Validate, Build or live preview build fails, the Code tabs mark the
compiler messages for each open source file. Each message gets a gutter marker beside
its line number and a wavy underline under the reported token (red for errors,
amber for warnings). A message without a column underlines the line's text.
Hover over the underline or the gutter marker to read the message. Activating a
row in the Error List opens the file with the caret on that token. The Error List
shows the column beside the line when one is known.

Markers stay on their text as you edit. The first edit marks them out of date:
the marker turns hollow, the underline turns dotted, and the hover text says
the report is for an earlier version. A report that already describes another
version is out of date when shown. Examples are a draft changed during the
build, or a live build of the saved file while the shown draft has unsaved
edits. The next result replaces the markers, and a successful build clears
them. Messages for generated wrappers stay in the Error List, which opens their
program record in the manifest.

Edits enter the package draft immediately. Text, canvas and inspector changes
share one Undo/Redo order, including keyboard, source context-menu and shell
commands. Adjacent typing coalesces within a word/time boundary; commands, source
switches, navigation and Save end the group. Undo returns to the affected source
and restores its selection. Save publishes accepted draft text without an Apply
step; external-file conflicts preserve it. An oversized/invalid edit restores the
last accepted text without blocking later navigation or adding an undo item.
Existing UTF-8 BOMs, Unicode text and CRLF line endings survive ordinary edits.

On native desktop, use **Format Document** in the source context menu or its
shortcut. It requires the pinned `clang-format` version in
`config/tool_versions.json` (currently 23.1.3). Ludus tries the build toolchain,
then `clang-format-23`/`clang-format` on PATH; **Choose Formatter...** selects an
executable explicitly. The process verifies its version before formatting.
Project `.clang-format` is resolved from the source path; without a style file,
clang-format's default style applies. Include sorting and qualifier rewriting
are disabled. Slang uses a C++-syntax profile, so validate/compile the result;
not every Slang extension is qualified. This command is shader-only and
unavailable in the browser host.

Formatting runs asynchronously, preserves selection/scroll and is one undoable
draft edit. Continuing to type makes the result stale; switching source/project
cancels it. Failure, timeout, incomplete parse or output beyond document limits
preserves the source. Formatting never saves a file or runs automatically on
Save. The shared document/controller and formatter boundary can be reused by
scripting without a dependency on shader compilation or graph schemas.

Ordinary edits convert only inserted UTF-16 ranges to UTF-8; whole-source byte
copies use implicit sharing until changed. Tree/interface/watch refreshes remain
debounced. Source editing itself requires no compiler or language server.
Extreme single-line files remain a known Qt layout performance limit; the
ordinary-line and plain-Qt comparison probes are opt-in `[.benchmark]` tests in
`ludus_code_editor_tests`.

### Create a shared shader file

1. Open a render graph, choose **Open Source**, then use **Source →
   New shared shader file…** in Code. You can also select a pipeline on the canvas and
   choose **Shaders → New shared shader file…** in its **Edit Node…** dialog
   or Properties.
2. Choose **LUSL include (.luslh)** or **Slang include (.slang)**. The dialog
   uses the source in context for the starting folder and language. Without a
   shader in context, it defaults to LUSL. Enter a package-relative path and
   click **Create Shared File**.
3. Keep **Include from …** selected to add a compatible include from the
   current source when creating the shared file. Both edits undo together.
   In a source that needs a file you already created, use **Source → Insert
   Shared Include…**. Shader tabs in the Code workspace offer the same action
   for dependencies such as a nested record declared in another header.
4. Add your declarations or helpers in the shared file. You can edit the
   quoted include manually using a path relative to the source. **Save**
   publishes the draft. Run **Compile Shaders** to check the includes.

For a layout that sets a Buffer's capacity, use the [struct sizing
workflow](#size-an-ordered-buffer-from-a-shader-struct), which also accepts
structs already declared in ordered Slang shader programs.

### Edit shader sources in a code editor

On native desktop, open a package file in **Code** and choose **Source →
Open in Code Editor**. The first use opens a native application picker; **Source >
Choose Code Editor…** changes that saved preference. On macOS, select the editor's `.app`
from Applications. No command-line launcher or shell command is required.
The selected application receives the saved project file; completion and
formatting come from that application's language support. This first launcher
opens the file without a diagnostic line argument. External application launch
is unavailable in the browser editor.

If the graph or text pane has unsaved changes, opening asks to save them first.
For the engine default, opening asks to create an editable copy in the project;
the engine sources stay unchanged. Cancelling retains the current text/draft.

Save in the code editor, then use **Build & Preview**. Validation and builds
refresh external saves when the draft is clean; **Reload Sources** performs the
same refresh without starting a job. Refresh uses the existing package limits
and creates one undoable revision. When local and external changes conflict,
the current draft is retained and the job does not start. Undo local edits or
reopen the graph to resolve the conflict. Apply or revert unapplied text before
reloading; source refresh never silently replaces that text.

Use **Shader API** to show the **Inputs / Outputs** reference beside a Slang file.
It reads the current draft build manifest and expands input and output schemas
into field names, types, semantics and locations, with read-only uniform bindings
and their slots. Every program sharing the source is listed by function and stage.
Fragment color output is labeled `Color : float4 → SV_Target0`; depth-only
functions return `void`, with depth supplied by rasterization and writes governed
by the pipeline recipe. These shader interfaces differ from the canvas's pass
resource ports (`scene`, `view`, `color`, `depth`). The reference describes authored
metadata, not compiler reflection or validation of unapplied shader text. Edit
schemas and program contracts in the manifest and apply the text to refresh it;
undo and external source reload also refresh it. Missing or invalid manifests and
unregistered sources show an unavailable message. The reference is separate from
the editable source, preserving saved bytes and compiler diagnostic line numbers.

### Create a subgraph without leaving the editor

Select the containing configuration in **Outline**, then choose **Create
Subgraph...** above the canvas or from the source-tree/canvas right-click menu.
Enter a unique name starting with an ASCII letter, followed by letters, digits,
`_` or `-` (up to 63 characters). The action creates `<name>.lurender.json` in
this graph package as an unsaved draft, adds a Subgraph reference to the selected
configuration and opens the new library's empty `Default` configuration.

When a Subgraph node is selected, **Create Subgraph...** instead points that node
to the new library. Its previous source remains intact; connections are retained
for explicit interface editing. Existing files and asset IDs are never replaced.
Cancel leaves the draft unchanged. Creation and reference changes are one undo
step; **Save** publishes the new file. Undoing a saved creation and saving again
removes the created file if its disk contents still match the editor's saved copy.
An external change reports a conflict and is preserved.

Add nodes using Properties or **Create Node** in the right-click menu. Choose
**Edit Inputs / Outputs...** above the canvas or in its right-click menu to define
the library interface. The empty library has no ports or rendering work until
authored. It does not add ray-tracing or compute
support; the supported node kinds above still apply. The original root remains
the execution root when editing the library.

Right-click a node in **Outline** or on the **Canvas** to use its menu:

- **Create Node** lists Scene, Camera, Target, Raster, Subgraph Reference, Export
  and Present. It is also available on empty canvas space and configuration/file
  rows in the Outline. Choose a type to add it to the displayed configuration
  with a unique ID, selected and scrolled into view. This uses the same undoable
  operation as Properties' **Add Node**. Creation is disabled while a job runs or
  Source text needs applying/reverting. **Subgraph Reference** adds a reference
  node; **Create Subgraph...** creates a new library source as well.
- A selected Subgraph node's **asset** and **configuration** are dropdowns in
  Properties. **asset** lists the package's other `.lurender.json` graphs (never the
  graph that contains the node). **configuration** lists the selected asset's
  configurations. Choosing an asset that lacks the current configuration
  switches to that asset's `default`, or to its first configuration if it has no
  default. Changing either selection automatically removes connections to missing
  or incompatible ports and clears affected parent configuration-output sources,
  retaining their declarations. Compatible wires and unrelated nodes stay intact.
  The selection and cleanup form one undoable edit; **Save** publishes both. This
  applies to Properties, the canvas field editor and rebinding with **Create Subgraph...**.
  A missing asset or configuration is still listed, so you can see it
  and replace it. Validation still decides whether the reference is legal,
  including whether it creates a cycle.
- **Open Subgraph** opens the referenced configuration; a missing source disables
  this item. **Create Subgraph...** can supply a new source for that node.
- **View Shaders** on other nodes lists the source files mapped by the root build
  manifest to the Raster pass's material/mode technique. Choose a file to open it
  in the in-app Source editor. Scene, camera, target and output nodes have no
  shader sources, so this item is disabled for them.
- **Remove Node** removes that node and its connections as one undoable edit.
  Referenced subgraph files are retained.

Double-click a Subgraph to enter it, or any other node to show its editable details.
The source selector and **View Shaders** menu give access to mapped shader sources. Accepted Source edits stay in the shared draft when navigating or
creating nodes.

### Edit on the canvas

The **Canvas** view sits beside the source tree and shows the selected
configuration (a selected file shows its `default`); Properties shows the selected
node. It is another view of the same typed draft: every canvas edit is a
`RenderGraphDocument` operation, so undo, explicit save, validation and Properties
stay in step.

Use **Outline** in the document header to hide or restore the graph outline. It lists each
file's configurations and shows the nodes of the displayed configuration; other
configurations stay collapsed until you open them. The outline's visibility
and splitter width are remembered between sessions. The status
strip reserves one line; longer reports remain scrollable. **View → Focus
Viewport** (Shift+Alt+Enter; Shift+Option+Return on macOS), while the graph is
active, hides the surrounding tool windows and graph navigation to give the
canvas the window. Run it again to restore the layout and source-tree choice.
Opening the graph or completing its build collapses a visible Error List tab
group when no producer has errors or warnings. An explicitly selected Output,
Timing or Profiling tab stays open; new problems reveal Error List again.

Properties puts selected-node fields first, with **Graph settings** in a
collapsible section below them. Narrow forms wrap labels above controls; graph
setting explanations and labels wrap within the panel. These are the same draft
controls used by the canvas editors, with the same undo and Save behavior.

Every graph-authoring operation in Properties also has a canvas gesture or
context-menu entry. Right-click the background to create nodes and subgraphs or
edit the configuration interface; right-click a node to edit its fields or remove
it; right-click wires and ports to manage connections. Properties remains an
additional way to perform those same document edits.

Background menus contain Quick Add, categorized **Create Node** entries,
configuration/interface editing and package operations. **Configurations** groups
Add, Apply Template and Delete. Node menus contain editing, copy, removal and
the selected kind's actions; they do not inherit graph-wide commands from a
previous selection. Wire and port menus contain connection operations.

Choose a node type in Properties and click **Add Node**. It uses the configuration
currently shown on the canvas, including a selected file's default; selecting a
configuration row or entering an ID is unnecessary. IDs are generated from the
type (`scene`, `scene2`, `scene3`, and so on), avoiding existing IDs in that
configuration. The new node is selected and scrolled into view. Any failure is
explained beside **Add Node** and leaves the draft unchanged. Addition is one
undoable edit; **Save** writes it to the project.

#### Add nodes with Quick Add

Quick Add finds a node, snippet or existing package graph by name without scrolling through a list. Open it
with **Shift+A** over the canvas, by double-clicking empty canvas, or with
**Quick Add...** at the top of the canvas context menu. It opens where you asked:
Shift+A uses the pointer (or the view centre when the pointer is outside), and a
double-click or context menu uses that spot.

| Control | Effect |
| --- | --- |
| Type in the search field | Matches names, purposes and common terms, such as `hdr` for ToneMap or `fsr` for the FSR upscalers; the category list shows how many matches each category has |
| Up/Down, Enter or a click | Choose a result. A node is added at the opening position in one undoable edit; an Upscale preset places its Upscale node there and arranges its helpers automatically |
| Choose a snippet | Opens **Apply Configuration Template** with that snippet selected, so you still name the configuration and confirm any budget increase. Snippets: ReSTIR DI, Tiled vbuffer NEE, [Compute ray tracing](#use-the-compute-ray-tracing-template), [Simple triangle loop](#use-the-simple-triangle-loop-template), Visibility buffer + depth, Opaque material resolve and Visibility + secondary rays |
| Choose a graph | Inserts a Subgraph reference to its default configuration at the opening position, in one undoable edit; change the referenced configuration afterward through the canvas node fields or Properties |
| Tab / Shift+Tab | Switch between All, Snippets, Nodes and Graphs |
| Click a category | Show only that category |
| ☆, or **Pin** | Keep a template under Suggested |
| Esc or click outside | Close without editing the draft |

The list shows at most eight results. When more match, a "+N more" line asks you
to keep typing or pick a category. With an empty search it opens on your three most
recent templates and your pinned ones; the editor remembers both between sessions.
When the search also matches complete graphs, a link opens **New Render Graph** with
the best match selected. Quick Add never creates a complete graph on the canvas.
The **Graphs** tab lists graph assets loaded in the package, including unused sources;
**All** searches them alongside nodes and snippets. Search matches graph names, paths,
configuration names, descriptions and exposed port names/types. The detail preview shows
the package-relative path, default configuration and its inputs/outputs. Insertion adds
a reference without copying or changing the graph source. Graphs that would introduce
a dependency cycle, have a missing default configuration or an unavailable dependency
stay visible with the reason and insertion disabled. Recent and pinned graph entries
use the asset path, so identically named graphs remain distinct. Reopening refreshes
the catalog from the current draft; insertion rechecks the default and dependencies.

Templates that cannot preview in this editor, such as Denoise without the OIDN
denoiser, stay listed with the reason, because the graph remains portable.

To add a node that is already connected, start from an output instead. Drag a wire
from an output port and release it on empty canvas, or click an output port without
dragging. Quick Add opens with a context line such as
`Connect from tonemap.color · ColorTexture` and lists only nodes that have an input
accepting that output. Each candidate input goes through the same link pre-check as a
drag onto an existing input, including type, cycle and texture-contract checks, so an
incompatible node template is never offered. Compatible graph references are ranked
first; other graphs stay visible with insertion disabled and an explanation. When you
choose a node or graph, Quick Add adds it with
the first accepting input lined up on the drop point, or one column gap to the right of
a clicked port. The node, its layout position and the new connection form one undoable
edit. An Upscale preset connects the wire to that input instead of creating a helper
target for it. Snippets are not offered while the filter is on: they apply through
**Apply Configuration Template** as a separate edit, so the wire could not be part of
the same undo step. **Show all**, or Backspace in an empty search, clears the filter.
After that, a chosen node or graph is added at the same spot without a connection. Esc closes
the palette and leaves the draft unchanged. Releasing on a port connects or rejects as
usual. Releasing on a node body is described in
[Drop a wire on a node](#drop-a-wire-on-a-node).

| Gesture | Draft operation |
| --- | --- |
| Drag nodes (Ctrl-click adds to the selection) | One `MoveNodes` edit per gesture, applied on release: one undo step however far the drag went. A drag that returns to its start commits nothing. |
| Drag from an output port to an input port | `Connect`, after the pre-check below |
| Drag from an output port to empty canvas, or click an output port | Opens port-filtered Quick Add; choosing a node is one `AddNode` edit with its layout position and connection |
| Select a link and press Delete, or right-click a wire/port and choose Disconnect | `Disconnect` |
| Drag an output onto an occupied input | Replace its source as one undoable edit; invalid links preserve the existing source. |
| Drag an output onto a node body, away from its ports | Connect its first free compatible input; otherwise add a matching input and connect it in one undo step ([details](#drop-a-wire-on-a-node)) |
| Right-click a port → Connect from / Connect to | Choose a compatible endpoint, replacing an occupied input in one undo step. |
| Right-click an output → Connect to New Input | Add a matching input to a listed node, or a configuration output, and connect it in one undo step |
| Right-click a node → Edit Node... | Edit the same authored fields, pipeline controls and layout coordinates as Properties, without opening that panel. |
| Right-click Accumulate, Denoise or ToneMap → Disable Node | Toggle its `enabled` field as one undoable edit; the compiler [forwards its input](#disable-a-node) |
| Select a node and press Delete | `RemoveNode` (also drops its links and layout position) |
| Right-click a Subgraph node → Delete Subgraph and Library | `RemoveSubgraphLibrary`: also deletes its library graph and the shader files only that library uses ([details](#remove-a-template-or-library)) |
| Double-click a Subgraph node | Opens its asset’s configuration on the canvas and in the tree |
| Double-click an ordinary node | Opens Details; pipeline parts share their controls with Properties |
| Pinch apart/together on a supported trackpad | Zoom in/out around the gesture position; does not edit the draft |
| Mouse wheel, or Ctrl/Command+scroll from any device | Zoom around the pointer, including smooth pixel scrolling |
| Two-finger scroll on a touchpad | Pan the view only, including momentum scrolling |
| Two-finger double-tap on a macOS trackpad | Frame the whole graph; does not edit the draft |
| Left-drag empty space | Box-select nodes; Shift adds to the selection |
| Middle-drag or Space+left-drag | Pan the view only |
| Fit Graph toolbar button, or Home | Frame all node boxes, including configuration interfaces |
| Fit Selection toolbar button, or F | Frame selected authored nodes; no selection leaves the view unchanged |
| 100% toolbar button, or Ctrl/Command+0 | Restore normal magnification around the view centre |

The framing toolbar stays above the canvas and shows the current zoom percentage.
Its shortcuts apply while the canvas has focus; typing in Properties or a source
editor does not frame the graph. Framing preserves selection, authored positions,
draft bytes and undo history. It ignores transient hints and diagnostic labels.
Fit commands use the current viewport size and keep magnification within the
same 1%–800% limits as wheel and pinch zoom. **Fit Graph** and Auto Layout leave
the minimap's corner free, so a fitted graph starts with no card under it. When
you pan cards under the minimap it turns see-through until you point at it;
**M** or the minimap button hides it. An empty graph has nothing to frame;
**Fit Selection** is disabled until an authored node is selected.

The canvas recognizes a touchpad from its scroll phases (macOS and Wayland) or
its reported device type. A driver that sends two-finger scrolling as plain
wheel steps, as some Windows drivers do, zooms like a mouse wheel; pan there with
Space+left-drag.

Header colours show what a card does. Pass cards take the colour of their work:
teal raster (GraphicsPipeline, Raster), raspberry compute (ComputePipeline) and
indigo ray tracing (RayTracingPipeline). A Subgraph card takes the colour of the
heaviest work inside it, following nested subgraphs: ray tracing, then compute,
then raster; one with no passes stays purple. Other processing (tone map,
accumulation, denoising, Present) is orange, scene and camera blue, resources
(Target, Export, sizes) green, and a configuration's `input` ports and outputs
grey. A card that cannot run on this device also turns grey. The swatch button in
the canvas toolbar lists every colour, and the minimap uses the same colours. Port colours
show the value type. Nodes without a `layout` position are arranged by
dependency order for display only; nothing is written until you move them.
Configuration output links can be selected and deleted, just like pass connections.
They edit the configuration output's source rather than adding an ordinary edge.

#### Drop a wire on a node

Drag a wire onto a node's body, away from its ports. You don't have to hit the
port exactly, and you don't have to add an input before connecting to it. The
target appears as soon as the wire enters the card; there is no hover delay.

- If one of the node's shown inputs is free and accepts the wire, that port is
  ringed and the hint says **Connect to** it. Dropping connects that input.
- Otherwise, if the node can take a new input, the card shows a dashed row
  such as `+ texture : ColorTexture` below its last input, and the wire ends
  there. Dropping adds that input and connects it in one undo step. One Undo
  removes both. The status line names the new port.
- Otherwise, the hint gives the reason in red and dropping changes nothing.

The new port takes the name of the output the wire starts at, numbered when the
node already uses that name, and the output's type. What it adds depends on the
target:

| Target | Added port |
| --- | --- |
| ComputePipeline, GraphicsPipeline or RayTracingPipeline | A required **Read Input**. Connected shaders read it through the generated `Resources` parameter ([example](#read-a-color-texture-from-an-earlier-pass)). |
| Subgraph | An input on the referenced configuration's interface, connected in this caller. |
| The configuration's **outputs** box | An optional configuration output whose source is the wire's output. |

These targets refuse a new input, and the hint says what to do instead:

- **Fixed inputs.** Scene, Camera, Target, Export, Accumulate, ToneMap and
  other built-in kinds have fixed ports. Drop on one of their input ports.
- **SharedProgram.** Another pipeline node runs the same shader program, and a
  shared shader function needs the same resources on every node. Add the input
  to each node in **Read Inputs**, or give this node its own program.
- **SharedConfiguration.** Other Subgraph nodes use the same configuration, and
  every caller must connect each of its inputs. Add the input in **Edit Inputs
  / Outputs...** and connect it in each caller.
- **Capacity.** The node or configuration already declares the most ports it can
  (eight).
- Scene and baked-lighting pipeline inputs change the pass profile or must stay
  optional, so add them in **Read Inputs**.

Type, cycle and attachment-contract rejections are the same as for a port drop.
To do this without dragging, right-click an output and choose **Connect to New
Input**. It lists every node that would accept the new input.

### Arrange, align and distribute nodes

Right-click the canvas background or a selected node and open **Layout**. These
commands remain available in Focus Viewport mode with Properties hidden.

- **Auto-arrange Selection** places only selected authored nodes in dependency
  columns. **Auto-arrange All** places every authored node in the displayed
  configuration, including inactive, disabled and incomplete nodes.
- Dependencies between the affected nodes determine columns. Cyclic components
  stay in one column; node IDs give a stable order within columns. Card sizes
  determine spacing, so tall cards do not overlap other affected cards. This is
  a simple dependency layout, without a wire-crossing minimization pass.
- **Align Left / Horizontal Centres / Right** and **Align Top / Vertical Centres /
  Bottom** align two or more selected cards against their combined bounds.
- **Distribute Horizontally / Vertically** spaces three or more selected card
  centres evenly between the outermost centres. It preserves those endpoints
  and the perpendicular coordinates; cards can still overlap when the available
  span is too small. Move the outer cards farther apart before distributing.

Each command writes saved integer layout positions in one undo step. Undo and
Redo restore the whole operation; Save publishes the positions. A repeated
command that produces the same saved positions does not create another undo
step. Selection and upstream/downstream tracing remain active. Auto-arrange
frames the affected cards afterward; alignment and distribution keep the view.

Selection commands leave unselected nodes fixed and use only dependencies within
the selection. They do not avoid collisions with those fixed nodes. Configuration
input/output boxes are automatic interfaces and are never saved or moved by
these commands. Subgraphs remain single cards; their internal configurations are
unchanged. Layout does not change fields, connections, execution or build identity.

Arrangement starts at the affected cards' previous top-left bounds. A common
translation keeps positions within the document's coordinate limits; an
arrangement too large to fit, or an alignment/distribution outside those limits,
is rejected without a partial edit. Commands are
unavailable during a node or connection gesture. Menu actions that need a larger
selection are disabled.

### Label pipeline stages with comment frames

Select the nodes for a stage, then right-click the canvas and choose **Add Comment
Frame…**. The new frame surrounds the selection with space for a title and notes.
With no selected nodes, it starts at the context-menu position. Set a title,
plain-text notes and a colour using **Choose Colour…** or an RGB `#RRGGBB` value.
Cancel leaves the draft and undo history unchanged. These controls work in Focus
Viewport mode with Properties hidden.

Double-click the frame header, or right-click its header and choose **Edit Comment
Frame…**, to edit its title, notes and colour. Notes appear as a compact plain-text
preview; hover for the complete text. The frame's context menu also offers
**Remove Comment Frame**, which keeps every node and connection.

Drag the header to move the frame and every authored node fully enclosed by its
rectangle at the start of the drag. Node selection is independent: enclosed nodes
move even when unselected, while selected nodes outside the frame stay fixed.
Partially intersecting cards stay fixed. Each frame is independent; overlapping
frames can enclose the same nodes, and moving one frame leaves other frames fixed.
Configuration input/output boxes remain automatic. Drag the bottom-right handle
to resize only the frame; its new bounds determine the next move's group.

Each completed edit, resize, group move or removal is one undo step. Save publishes
the metadata and moved node positions. Escape or loss of canvas focus cancels an
active frame gesture without clearing node selection or dependency tracing. A
configuration switch discards its pending preview. Stale modal edits are rejected
if the document changes while the controls are open. Failed transactions restore
the saved presentation. Frames participate in **Fit Graph**; **Fit Selection**
continues to frame the selected nodes. Node arrangement/alignment/distribution
leave frames fixed.

Frames are editor metadata in each configuration's `layout.frames` array, beside
`layout.positions`. Each record has `id`, `title`, `notes`, `colour`, `x`, `y`,
`width` and `height`. IDs use the graph identifier grammar and are unique within
the frame array, independently of node IDs. There are at most 64 frames per
configuration; titles are nonempty single lines of up to 128 Unicode code points,
and notes allow up to 4,096. Frames have a minimum size of 160 × 100 scene units;
integer corners stay within ±32,768. These limits are shared by the editor and
offline validator. Source/package byte limits also apply. Malformed frame arrays
are skipped with a status message and must be repaired in Source before frame
editing resumes.

Comment metadata does not affect dependencies, semantic build identity, compiled
passes or rendering. The CLI validates and preserves it as authored source, and
the editor's live-build identity excludes it with the rest of `layout`.

### Collapse pipeline stages

Right-click a comment frame and choose **Collapse Stage** to show a compact stage
card. Choose **Expand Stage** from its context menu, or double-click the collapsed
card, to restore the full frame. Title, notes and colour remain editable from the
same menu. Only nonempty frames whose saved rectangles do not intersect another
frame can collapse; nested and overlapping frames stay expanded, including when
Source requests collapse. Membership is full containment of authored node cards
in the saved expanded rectangle. Configuration interface boxes remain visible.

The collapsed card shows its node count and node-targeted report error count.
**No report**, **stale** and **unverified** labels distinguish unavailable or older
results from current validation. Graph-level problems remain in the diagnostic
toolbar and Error List. Hover an abbreviated count to read it in full.

Boundary ports represent the original endpoints of connections crossing the stage,
with separate input and output ports even when they share a name. Shared output
endpoints appear once for fan-out; hover for the complete node/port name and type.
Internal connections are hidden. Boundary ports support the existing connection
replacement/removal and **Inspect Resource** actions. Tracing still follows the
complete logical graph, highlighting stage cards and crossing wires. Selection,
pan, zoom, node coordinates and saved wire routes survive collapse and expansion.
**Fit Selection** frames a collapsed card when its selected nodes are hidden.
Saved reroutes on wires touching a collapsed stage are retained but not displayed
or edited until the stage expands.

Dragging the collapsed card moves its saved expanded rectangle and all enclosed
nodes together in one undo step. Its compact dimensions never replace the saved
expanded dimensions. Expand before resizing the frame. Collapse/expand uses the
same document undo history as other frame edits; Save retains the optional boolean
`collapsed` field in `layout.frames`. Missing means expanded. It does not affect
build identity or rendering. Moving, arranging or deleting nodes re-evaluates
membership from the saved rectangle; no separate node group is serialized.

**Find Node**, node reveal and diagnostic navigation temporarily expand the
containing stage so the real node, port or field can be inspected. These reveals
do not edit the saved collapse state or create an undo step. Use **Collapse Stage**
on the revealed frame to fold it again. Back/Forward snapshots restore temporary
reveals alongside selection, pan, zoom and tracing. Switching configurations starts
with their saved collapse states; returning through history restores that visit.

### Inspect the execution plan on the canvas

Validate the selected root configuration, then enable **Execution Plan** in the
canvas toolbar. The Plan page lists accepted serial operations in compiler order,
with the expanded instance/node and authored source beside each entry. **Raw JSON**
shows the accepted compiler plan. Double-click an operation, press Enter, or use
**Reveal on Canvas** to navigate to its authored node. The jump creates one
Back/Forward visit, follows the exact subgraph caller chain and temporarily reveals
collapsed stages. Opening a shared library directly has no unique caller context;
its badges say **Plan unavailable** until a specific instance is visited.

Open **Resources** to inspect declared texture and buffer uses for that same
accepted configuration and source revision. Each qualified resource row includes
the first and last pass uses and the number of pass uses and roots. Select a
resource and press Enter to move to its **Read**, **Write**, **Export** and
**Present** relationships. Each relationship shows the operation's qualified path
and the resource version. An initialized import can have an Export root reading version `@0`
with **No pass use**. Resource spans describe logical plan order. GPU execution
time and allocation retirement depend on the runtime.

Use **Reveal First Use**, **Reveal Last Use**, or Enter on an individual use to
visit its authored operation. **Go to Writer** selects the declared writer of
the version read by the selected use or root. In **Operations**, the list below
the selected operation shows only that operation's resource relationships. Press
Enter on one to open the matching Resources row. The Plan keeps both selections
when you switch panes, including when a later validation fails. Back from a
canvas visit restores the previous canvas view. Return to Plan to resume the
selected relationship. The Plan explains when a retained target cannot be
revealed in the current draft.

The Editor uses the same declared-use report as
`ludus --json render-graph dump <graph> --resource-uses`. Its visible operation
numbers start at 1. The CLI JSON indexes the same operations from 0. When a
compatible tool omits the report or the report exceeds the Editor response
budget, the operations and raw accepted plan remain available.

Badges use one-based order numbers. A Subgraph badge aggregates its descendant
operations; collapsed stage summaries count distinct operations and list their
orders alongside the number of pruned members. **Active value** means a retained
Scene, Camera, Target, size provider or other value node with no serial operation.
**Pruned** means the current accepted plan omitted that node. It also covers
bypassed disabled nodes, which emit no operation. Interface boxes have no badge.
These are serial contract operations, including Export/Present and processing
that may be folded into another native pass. The numbers do not describe GPU
queue timestamps, execution duration or separate GPU dispatch counts.

The compiler emits `source` for the root graph and an additive `activity` array
in each plan. Every visited instance records its `instance`, package-relative
`source`, `configuration` and retained node IDs in compiler order, after resolving
requested outputs, overrides and disabled-node bypass. The retained lists share
the existing expanded-node budget. This provenance distinguishes callers of the
same library and includes value providers without inferring activity from wires
in the current draft. Existing pass IDs, order, semantic digest and numeric runtime
plan records retain their contracts. Older results without supported provenance
remain readable as raw JSON and label the overlay unavailable.

**Current plan**, **Stale plan** and **Unverified plan** distinguish the accepted
snapshot from the current root selection and draft/saved source identities.
Layout-only edits do not stale the plan. Stale/unverified snapshots retain known
order badges with explicit labels; they never mark newly absent nodes as pruned.
Stage summaries report unknown pruning in those states. Failed, cancelled or
unsupported later results retain the last accepted plan and identify the latest
outcome in the Plan page and tooltips. Missing or changed source nodes/caller
bindings disable navigation without editing the graph or adding a history visit.

Toggling the overlay and refreshing results preserve selection, dependency tracing,
pan, zoom, stage collapse preferences, node positions, wire reroutes and document
undo. Explicit Plan navigation selects and frames its target; Back restores the
previous selection, trace and view. All controls work with Properties hidden.

### Route wires around pipeline stages

Double-click a wire, or right-click it and choose **Add Reroute Point**, to insert
an ordered point on the clicked segment. Drag a point to change the route. Select
a point and press **Delete/Backspace**, or right-click it and choose **Remove
Reroute Point**, to remove it. Removing the last point restores the direct wire.
Nodes and ports take priority where they overlap a point. Each point has a screen
size hit target at every zoom level.

Adding, removing and completing a changed drag each create one undo step. Escape
or loss of canvas focus cancels a drag; a click without movement creates no edit.
Failed or stale edits preserve the document and restore the saved wire. Node
selection and upstream/downstream tracing remain active while routing. Routed
segments retain connection highlighting and their ordinary disconnect menu;
reroute points never become graph nodes or dependencies. **Fit Graph** includes
points. **Fit Selection** continues to frame the selected nodes.

Points stay fixed in canvas coordinates when nodes or comment frames move,
including auto-arrange, alignment and distribution. Node renaming updates route
endpoints. Structured authoring operations remove routes whose exact connection
pair disappears, including node deletion, disconnection, producer replacement
and interface repair; undo restores connection and layout together. A replaced
connection starts with a direct wire. Source edits and disk refresh preserve exact
source bytes; invalid routes can be repaired in Source rather than being rewritten
while typing.

Routes are optional editor metadata in each configuration's `layout.routes`,
beside `positions` and `frames`. Each record has `from`, `to` and a nonempty
`points` array of integer `{ "x": 100, "y": 200 }` positions. Endpoint pairs must
be unique and match an authored edge, or a configuration output source paired
with `#outputs.<output-id>`. The independent layout budget is 512 routes per
configuration and 16 points per route; coordinates stay within ±32,768 scene
units. Source/package byte limits also apply. The editor and offline validator
share these limits. Invalid route arrays are skipped with a status message;
route edits remain blocked until repaired. Structurally malformed arrays survive
other authoring edits for Source repair.

Save publishes route metadata. It does not affect resource ownership, dependency
traces, semantic build identity, compiled passes or rendering. The CLI validates
and preserves routes, while the semantic digest and live-build identity exclude
them with the rest of `layout`.

### Inspect a resource from the canvas

Right-click a wire, reroute point or input/output port and choose **Inspect
Resource**. A modeless window shows the endpoint type, its producer and consumers
in the displayed configuration, the existing draft size/format description, and
the fully expanded resource name when the caller instance can be established.
Unconnected, ambiguous, removed or cyclic bindings show an explanation. Graph
values such as Scene and RenderSize can be described but are not texture images.

The window follows other ports and wires as you hover while it is open and
unpinned. **Pin resource** holds the endpoint, breadcrumb caller path and resolved
resource identity while selecting, navigating or tracing other nodes. A changed
binding cannot silently substitute another resource: the window reports
Unavailable until you unpin or explicitly inspect again. An explicit **Inspect
Resource** request deliberately replaces the current pin. Closing (including
Escape), opening another package or changing projects releases it. This window
works with Properties hidden and never changes selection, pan, zoom, dependency
trace, navigation visits, document undo or saved layout.

Draft details and generation metadata are separate. The latter reuses the existing
texture viewer's verified resource-name catalogue, dimensions, formats and uses:

- **Current** means the presented generation's verified build source identity and
  root configuration match the draft. Layout-only changes do not make it stale.
- **Stale** means the presented generation describes older graph/shader sources
  or another root configuration. Its generation details stay explicitly labelled.
- **Unverified** means the runtime package has no verified source provenance from
  an accepted build. Names may still be verified against that exact package;
  **Build & Preview** supplies source provenance for the package it builds.
  The cooker reports its runtime SHA-256 (`runtime.sha256`); admission checks both
  that digest and the build-generation identity, so configurations sharing a build
  generation cannot inherit each other's provenance. Resource-name sidecars also
  carry `runtime_sha256`; port inspection requires that exact runtime binding.
  Legacy catalogues remain usable in the existing viewer, and the inspector asks
  for Build & Preview to regenerate their exact binding.
- **Unavailable** explains a missing port/resource, unbound caller, missing names,
  absent native preview, buffer/presentation surface, or active generation still
  awaiting presentation for its current drawable extent/device session. The existing
  last drawable view is retained.

**Open in Textures** selects the exact expanded resource in the existing Textures
page. It rechecks the attached and presented generation at activation time.
An older named image can still be opened with the Stale/Unverified label visible.
Buffers and presentation surfaces have metadata but no viewer image. A library
opened directly has no unique caller instance: enter it through the root graph's
Subgraph breadcrumbs instead. Repeated instances are resolved by the full caller
path, never by matching a node-name suffix.

Inspection and hover only read metadata. Opening Textures reuses its existing
single target selection and GPU readback; no additional device, image copy or
readback loop is created. While pinned, ordinary node clicks do not automatically
retarget that viewer. The viewer displays the generation's final resource
contents, rather than a historical version at the clicked wire; its own readback
status and pixel probe remain authoritative for the sampled image. Current refers
to graph sources, not to completion of a pending World edit or GPU readback.

### Find existing nodes and trace dependencies

Choose **Find Node…** on the canvas toolbar, or press **Ctrl/Command+F** while the
canvas has focus. The popup searches authored nodes in the current configuration
by name or kind, including inactive, disabled and incomplete nodes. Every word
must match either field; matching ignores case. Exact names appear first, then
name prefixes, then other matches, with names sorted within each group. Empty
search lists every authored node. Configuration interface boxes are not search
results because they are not authored-node selections.

Use Up/Down to choose a result and Enter or a double-click to select and frame
it. The selection also updates the Outline and Properties. Search does not
preview selection as you type: Escape or clicking outside closes the popup and
keeps the previous view and selection. No matches leaves the popup open on Enter.
Edits, rebuilds and configuration switches close stale results. Text editing in
Properties or source editors keeps its own Find shortcut.

Select one or more nodes, then choose **Upstream** or **Downstream** on the canvas
toolbar. Upstream follows every producer recursively; downstream follows every
consumer. Multiple selections trace the union of their paths. The active button
stays checked; its tooltip reports the number of nodes and connections. Matching
wires and ports are emphasized, and unrelated nodes and wires are faded without
moving or hiding them. Hovering a port does not replace an explicit trace.

Tracing describes authored connections in the displayed configuration, including
configuration input/output links. It includes inactive and disabled branches;
their activity labels and dimming remain independent. A trace is not validation
or proof of execution. Subgraph nodes stay opaque: enter their configuration to
inspect its internal paths. Cycles terminate safely and missing node endpoints
are ignored.

The trace follows selection changes and refreshes after edits, undo and rebuilds.
Clearing the selection, deleting all its roots, or an ordinary configuration switch
clears it. Back/Forward and ancestor breadcrumbs restore each saved view's trace. **Clear Trace**, or Escape on the canvas while no drag/link gesture is active,
restores normal selection/hover highlighting and keeps the selected nodes. Escape in
Find Node cancels only the search. Search and tracing never change draft bytes,
authored positions, port geometry or undo history.

### Navigate subgraphs with breadcrumbs and history

Double-click a Subgraph node, or choose **Open Subgraph** in its context menu, to
enter its configuration. A breadcrumb bar above the canvas framing controls shows
the root graph/configuration followed by the Subgraph instance names. For example,
`Main#Default → left#Default → nested#Default` records the caller instances, so two
nodes that reference the same library can have different navigation paths and
saved views. Hover a breadcrumb for its package-relative file and configuration.
Long paths remain accessible through the toolbar's overflow menu.

Use **Back** and **Forward**, the platform navigation shortcuts shown in their
tooltips while the canvas has focus, or a mouse's side Back/Forward buttons over
the canvas and its toolbars, to return through visited configurations. A side
button press is ignored while another mouse button is held, such as during a pan
or wire drag.
Returning restores the saved node selection, magnification, scene centre and
upstream/downstream trace mode. The Outline, Properties and the Source file also
follow the restored location. The scene centre remains the reference point if the
window size changed while you were away. Scrollable background space may expand
to keep that point reachable; node positions and port geometry do not change.
The breadcrumb bar stays available in Focus Viewport mode with the Outline and
Properties hidden.

Click an ancestor breadcrumb to return to its saved view. This is a new visit and
discards Forward history, as does entering another Subgraph or jumping to another
configuration through the Outline. Selection changes and ordinary rebuilds in
the current configuration do not add visits. Navigation is separate from document
undo: it always shows the current draft, preserves draft bytes/revisions and does
not undo edits made since the previous visit.

History is kept only for the open package: up to 64 visits and 32 breadcrumb levels
including the root. Reopening or replacing the package/project clears it. Failed
opens keep the current package and history. Missing configurations are skipped.
If a caller is deleted or rebound, its broken instance path becomes a direct
location in the still-available asset rather than following a different binding.
Unambiguous instance renames repair the breadcrumb; ambiguous renames are not
guessed. Saved selection IDs that no longer exist are dropped, and no remaining
selection clears tracing.

### Navigate canvas diagnostics

The canvas toolbar shows error and warning counts for the latest accepted graph
report, plus **Previous** and **Next** diagnostic controls. Press **F8** for Next
or **Shift+F8** for Previous while the canvas has focus. The controls remain
available in Focus Viewport mode; a narrow canvas uses the toolbar overflow menu.
Source and Properties text editing and modal field editors keep their own keys.

Counts cover report errors/warnings across the open package. Compiler summary
rows are excluded when detailed messages follow them; informational messages are
not problems. The position label counts available **canvas** targets, which can
be fewer than the report's problems. Source-line/generated messages stay in the
Error List, and missing nodes/configurations are skipped by the canvas controls.
Next/Previous follow report order and wrap. A new report resets the cursor;
success or cancellation clears available problem targets. Pending work leaves the
last accepted report visible. Results for another request/project cannot replace it.

A jump selects and reveals the authored node in its configuration. Errors use a
red outline; warnings use an amber outline and **Warning:** label. A named port
receives a ring when it still exists, otherwise its owner stays highlighted.
Configuration interface diagnostics reveal their input/output box. A field
message opens the shared canvas node editor, selects its relevant tab, scrolls
to the control and highlights it, including with Properties hidden. Invalid
Error List graph targets preserve the current view and selection.

Every graph diagnostic jump creates a navigation visit, including a jump within
the same configuration. **Back** restores the preceding selection, pan, zoom and
dependency trace; **Forward** returns to the visited view. A same-configuration
jump retains its Subgraph instance breadcrumb path. Cross-configuration jumps
use direct graph locations because reports identify authored assets, rather than
one unique caller instance. Navigation never changes saved layout, draft bytes or
document undo. Diagnostic markers clear on a rebuild or configuration change;
Next/Previous reveal the current report's marker again.

**Current** means the captured semantic input identity matches the current draft
and the report's build-source version. A saved-source report with different
unsaved semantic edits is **Stale** (validate again), even when its saved inputs
are unchanged. Layout/comment edits do not make a matching report stale. Undoing
semantic edits can make it Current again. A report without an input fingerprint
is **Unverified**. The tooltip names its saved/draft source and captured revision;
these labels describe the report, independently of the last drawable preview.
Stale/unverified diagnostics can still reveal targets that remain available.

### Read canvas feedback

Canvas labels adapt to magnification without moving nodes, wires or port hit
targets. At 75% and above, cards show their full identity/kind title, port names,
activity and resource footer. Between 45% and 75%, cards show their identity,
port names and compact activity. Below 45%, port names disappear, leaving an
overview of node identities, activity and coloured connections. Small labels are
kept readable and elided within their cards. A title always stays on one line and
is shortened at its end (`RaoBlackw…`), never wrapped into clipped word pieces;
its tooltip holds the full title. A card keeps its title until it is narrower
than 40 screen pixels (about 21% zoom), so a fitted overview never shows blank
cards. Badges below a card need 60 pixels, and compact activity also needs 38
pixels of card height. Zoom in or hover for full names, resource contracts and
explanations.
This display choice does not collapse ports or change which nodes execute.

Diagnostic outlines and port rings retain their screen-space line width, even
on inactive nodes. Their labels remain visible at every zoom level, reducing to
**!** when a card is too small for text. The tooltip and accessible diagnostic
description retain the full message. Returning to a detailed view restores the
labels automatically; reference-size refreshes and rebuilds respect the current
zoom level.

Select a node to emphasize its incoming and outgoing wires, their ports and the
connected nodes, while fading unrelated wires. Hovering a port temporarily
focuses just that port's connections, including every consumer of an output.
Leaving the canvas restores the selection highlight; clearing selection restores
normal activity styling. In a dense configuration (40 or more wires) resting wires
are drawn fainter, and fainter still in the overview, where the cards are the
subject; the wires of the hovered or selected card stay at full strength. Long
wires leave and enter their ports horizontally and bend softly in between. A dense configuration also draws
resting wires as hairlines and rests wires that span two or more columns quieter than short ones, because the long
wires make most of the tangle while the short wires between neighbouring cards carry the structure. A focused wire is
lifted over the resting wires (still under every card). These styles are set when wires are laid out or when focus
changes, never per frame, and there is no per-wire routing. Highlighting never edits the draft or changes undo
history. It describes connectivity, independently of validation or execution.

When a configuration is first shown, saved cards that touch or overlap at the current card size (closer than 12 scene
units) are nudged straight down, in top-to-bottom order and by the smallest whole-unit step that clears them, so a
layout saved before a card grew taller is readable again. Cards that already clear each other never move. The nudge is
view-only: the saved positions are not rewritten, and a notice says how many cards are shown moved apart and offers
**Tidy layout**, which saves a clean arrangement as one undo step. Later edits keep the nudged cards where they
are; a card you move is kept exactly where you drop it, even over another card, and **Keep my layout** hides the
notice.

Each node has a draft-route label. **Inactive branch** nodes and their incoming
wires are dimmed: they have no route to an exposed configuration output,
Export/Present effect or active camera. Hover the node or label for the reason.
These nodes remain selectable and editable. **Disabled · bypassed** nodes are
dimmed the same way, but their upstream branch stays on the route because the
compiler [forwards their input](#disable-a-node). **On draft route** means a dependency
is retained, including the complete input contract of a retained Subgraph; it
does not establish that its shaders, bindings or execution profile are valid.
**Activity unknown** keeps normal visibility when broken wires, unresolved or
cyclic imports, dependency cycles or an inspection bound prevent classification.
Validation still checks structural errors in unused branches.

Opening a library configuration alone assumes all of its exposed outputs are
requested. The node tooltip states this scope; it does not claim which branches
a particular enclosing instance will use.

Texture and RenderSize ports show inferred dimensions in their tooltips and a
compact node footer. Fixed/shared sizes, texture metadata, writable pipeline
targets and nested bindings use the same inference as connection checks. When
resource ports have different inferred sizes, the footer says **Mixed sizes**;
hover individual ports for their contracts. Missing, cyclic or unbound library
inputs say **Size unresolved**.

View-relative policies show their ratio and, when a World drawable reference is
available, the resolved physical pixel dimensions. For example, `View 1/2` at
1919 × 1079 resolves to 960 × 540 using integer ceiling. Resizing refreshes the
annotations. Without a current reference they say **awaiting viewport**; they
do not substitute nominal dimensions. Oversized results show an extent-limit
message. All feedback describes the current draft, independently of any older
image retained by the viewport after a pending or failed build.

While dragging a wire, the hovered port and preview wire turn green for a
compatible pre-check or red for a rejection. A nearby text hint gives the reason,
including type, cycle or attachment-contract mismatches. For a valid drop on an
occupied input, the hint names the current source, proposed source and destination.
A dashed stroke follows the wire that will be removed, including its reroute
points. Moving off the canvas clears the cue. Drop commits the replacement in
one edit. Undo restores the previous connection and route. Rejection or Escape
preserves the draft and history. Hovering never saves or starts a build.

### Add configurations and reuse node groups

Right-click a graph file, configuration, or empty canvas and choose **Add
Configuration...** to create a named configuration in the selected `.lurender.json`.
Names must be unique within that file, begin with an ASCII letter, and contain at
most 63 ASCII letters, digits, underscores or hyphens. A file supports up to eight
configurations. The new empty configuration opens immediately; its ports can be
added through **Edit Inputs / Outputs...**. The existing asset default stays the
same. Creation is one undo step, and Save publishes it.

Choose **Delete Configuration** in the source-tree or canvas right-click menu to
remove the selected configuration, including its nodes, connections, ports and
layout. The tree also accepts Delete on a single configuration row. Deletion is
one undo step; Undo restores the configuration and its selection, Redo removes
it again, and Save publishes the deletion. At least one configuration must remain.
Deleting the asset default makes the first remaining configuration its default.
If a surviving Subgraph node in the loaded package references the configuration,
deletion is rejected with the caller's location: remove or rebind that node first.

Choose **Configurations > Duplicate Configuration...** to copy the selected
configuration under a new name in the same file. The copy keeps its inputs,
outputs, nodes, connections, options, comment frames and layout, opens
immediately, and does not change the asset default. The dialog suggests an
unused `<name>Copy`; the naming rules and eight-configuration limit above apply.

Choose **Duplicate Graph...** to copy the selected `.lurender.json` file, with every
configuration, as a new `<name>.lurender.json` in the package root whose graph `id`
is the new name. The name follows the same identifier rules and must not match an
existing graph `id` or file, including one differing only in case. Subgraph nodes
that call another configuration of the copied file are retargeted to the copy;
calls into other graph files keep their targets. Nothing references the new graph
until you insert it with **Quick Add** or rebind a Subgraph node, so the World
output does not change. The copy opens on its default configuration.

Both duplications are one undo step that never modifies the original; Undo removes
the copy, and Save publishes it. Invalid names, a full file, package source
limits or an unresolved external source conflict preserve the draft and show the
repair in the status line.

Choose **Configurations > Rename Configuration...** on the canvas, or **Rename
Configuration...** on a configuration row in the graph tree, to give the selected
configuration a new name. The dialog starts with the current name; the naming
rules above apply, and the name must not belong to another configuration of the
same file. In the same undo step the rename updates the file's `default` when it
names the configuration, the file's `light_transport` names, and every Subgraph
node in the loaded package that calls the configuration, including calls from
its own file. Calls into other configurations keep their targets. When the World
viewport builds the renamed root configuration, it keeps building it under the
new name. Undo restores the old name and selects it again, Redo reapplies the
rename, and Save publishes every changed file. An invalid or used name, or an
unresolved external source conflict, preserves the draft and shows the repair in
the status line.

The root graph's RGB and Wave [render modes](#switch-between-rgb-and-wave-rendering)
follow these edits: deleting a mapped configuration clears them in the same undo
step, renaming one keeps it mapped under its new name, a duplicated configuration
is not mapped, and a duplicated graph keeps the declaration for its copied
configurations.

Left-drag empty canvas space to box-select nodes. Shift-drag adds to the selection;
Shift-click adds a node and Ctrl-click toggles one. **Select All** and **Escape**
select or clear the group. Pan with middle-drag, hold Space while left-dragging,
or scroll with two fingers on a touchpad; pinch, the mouse wheel and
Ctrl/Command+scroll zoom. Dragging a selected node moves
the whole group in one undo step.

Use the platform **Copy** and **Paste** shortcuts (Command+C/Command+V on macOS,
Ctrl+C/Ctrl+V elsewhere), or **Copy Selected Nodes** and **Paste Nodes** in the
right-click menu. Paste targets the displayed configuration, at the viewport
center for keyboard paste or the canvas context-menu position. Copied node fields,
relative positions and connections within the group are retained; conflicting
node IDs receive unique suffixes and internal endpoints are remapped. Links to
unselected nodes and the configuration’s input/output declarations are excluded. Reconnect
those boundaries in the destination. Paste and group removal each have one undo
step. Save writes the edited graph file.

The Graph sources tree supports the same copy/paste operations for node rows in
one configuration. Right-clicking a selected row keeps the selected group; a
right-click on an unselected row selects that row. Mixed file/configuration
selections stay visible but do not form a copyable node group. Paste can target a
different configuration or graph file. Shader programs and Subgraph assets remain
shared references: copying does not duplicate their sources. Across packages,
referenced graph files, shader sources and the root shader manifest must match
in the destination. Missing or mismatched dependencies reject the paste with a
message, preserving the destination draft and history.

### Add an optional post-process subgraph

Place a Subgraph on the color connection between a scene pass and the root
Export. For a ray color route, create a library with **Bypass** and **Mapped**
configurations and give both the same interface: a `color: ColorTexture` input
and a required `color: ColorTexture` output.

1. In **Bypass**, connect the input box's `color` directly to the output box's
   `color`. The compiler forwards the original texture version without a copy
   or an additional pass.
2. In **Mapped**, wire `color` through a [ToneMap](#tone-map-ray-output-explicitly) node
   before connecting the output box. Keep the Export in the parent graph, so it
   observes whichever texture version the selected child returns.
3. In the parent, connect the ray color to the Subgraph input and its output
   to Export. Set the Subgraph's **configuration** in its canvas field editor.
   Matching port IDs and types let you switch modes with the same parent wires.

Validate each choice from the parent. In the [Execution Plan](#inspect-the-execution-plan-on-the-canvas),
**Bypass** exports the ray pass's version directly. **Mapped** lists ToneMap
between the ray pass and Export, and Export reads the mapped version. Use
**Build & Preview** to try the selected route. Save that selection before
[cooking the app's runtime package](#runtime-generations-and-activation).

### Edit configuration inputs and outputs

Choose **Edit Inputs / Outputs...** above the canvas or in the source-tree/canvas
right-click menu. It edits the configuration currently displayed on the canvas,
including a selected file's default. Double-click an existing grey interface box
to open the same dialog.

- On **Inputs**, choose **Add Input**, enter a unique name and select its type.
- On **Outputs**, choose **Add Output**, enter a unique name and select its resource
  type. Choose a compatible **Source** from the dropdown, or leave it **Unconnected**
  and wire it on the canvas after applying. **Requires consumer** means every
  containing Subgraph instance must consume that output.
- Select rows and choose **Remove Selected** to remove ports. Names must begin
  with an ASCII letter and contain at most 63 letters, digits, `_` or `-`.
  Each direction supports up to eight ports. Types follow the graph's version.
- Review the repair preview beneath the tables. Renaming an existing row preserves
  compatible links inside the child and at every instance in the loaded package,
  including callers in other files or configurations. Removing a row or changing
  its type disconnects affected incompatible links. Compatible uses stay connected.
- Choose **Apply** to commit the interface and all listed caller repairs as one
  undoable draft edit; **Cancel** discards the dialog's edits. **Save** publishes
  all changed sources. Rejected edits keep the dialog open with an explanation
  and preserve the document.

The grey input/output boxes appear as soon as their first ports are applied.
Drag configuration input ports to pass inputs; drag pass outputs to configuration
output ports. Compatible resource inputs can also pass directly to configuration
outputs. Select a link and press Delete, or use a wire/port's right-click menu,
to disconnect it. Each input and configuration output has one source; dropping a
new wire onto it replaces that source in one undo step. Type or cycle rejection
preserves the previous source. Unconnected outputs are incomplete
drafts and must be connected before validation/build succeeds.

When a changed port invalidates a configuration output's source, repair clears
the source and retains that output's name, type and **Requires consumer** flag.
This leaves a visible incomplete draft for reconnection; it does not propagate
a different output type through further enclosing interfaces. Removing a
producing node likewise retains its configuration outputs as unconnected ports.

Edit an existing row's name to rename it. Removing a row and adding a different
name creates a new identity and disconnects the removed port's uses. Swapping
two existing row names is supported; reusing a renamed port's old name for a new
row, or renaming over a removed row's old name, needs separate Apply steps to
avoid ambiguous identities. Source choices track the original row while showing
its candidate name. The preview lists at most 128 repair details, with a count
of any remaining repairs; Apply includes them all.

Repair covers direct references to this configuration in the loaded package.
Malformed graph JSON blocks caller inspection until its Source is fixed. Raw
Source edits do not run interface repair. Typed Subgraph asset/configuration
changes repair that instance's direct connections automatically, as described
above. Editing interfaces does not change the admitted GPU pipeline
profile or rewrite pipeline port declarations.

Before a link reaches the draft, the canvas checks it against the configuration
and rejects it with the shared validator's error name and a reason in the status
line:

| Code | Rejected link |
| --- | --- |
| `Port` | Unknown output or input, or a link that starts at an input or ends at an output |
| `MultipleWriters` | The input already has a connection; disconnect it first |
| `TypeMismatch` | The output and input types differ, for example `DepthTexture` into a color input |
| `Cycle` | The link would make a node depend on its own result within a frame |

The pre-check gives immediate feedback; **Validate Render Graph** still runs the shared
CLI backend, which owns legality and reports the same codes as
`RenderGraph<Code>` for drafts edited another way.

### Preview a cooked generation

1. Build and **Cook Runtime** as above, so `out/render-graph/<graph>.lurgrt`
   exists. **Build & Preview** does both, then previews the result. An unedited
   engine default skips this step and uses the generation cooked with the editor.
2. Open a World and start its viewport; the preview borrows that device and the
   World extraction. It never starts a device of its own. The preview follows
   the viewport the World shows: the scene viewport of an imported-scene World
   (such as a converted `.lulevel` or a World with a `scene` section), otherwise
   the schema-bound render panel. Switching Worlds re-attaches the preview and
   re-stages the requested generation on the newly shown viewport's device.
3. The native World viewport shows that graph automatically. The optional **Render Preview**
   tool window (**View → Render Preview**) mirrors it; **Preview Runtime** explicitly reloads
   the last cooked file when needed.

Each accepted build reads the cooked file and stages it in a `RenderGraphActivation`
beside the generation already shown. Live Preview rebuilds saved graph/shader sources,
and the draft once shader typing pauses; unsaved graph edits alone build nothing. A result for an older saved version never
replaces the current request. Validation, compilation and activation failures preserve
the last drawable view; successful replacements publish only after readiness.
If the World preview's graphics session has failed, **Build & Preview** and a
successful **Live Preview** rebuild open the cooked runtime on a fresh session.
An activation failure appears in the **Error List** with its runtime status and
candidate generation, independently of compiler results. When the renderer cannot
attribute a scene-level cause, the message names the step that rejected the
generation and its repair. The steps are: setup, resize, pipeline or scene
preparation, admitting the extraction, the camera's values, the objects' per-draw
values, materials and scene resources, meshes, the Atmosphere tables of ray
passes, the light transformer model, and the ray-traced scene. For example:
"Renderer generation 3 was rejected (InvalidDescription) while resolving the
Atmosphere's sky and haze for its ray passes. …" The renderer exposes the step as
`RenderGraphActivationReport::CandidateFailureStage`, and as
`RenderGraph::GetLastFailureStage` for its latest `Poll` or `Update`. The viewport and Render
Preview retain the last drawable view and show the failure. A successful graph
build does not establish successful activation: its success row is hidden while
the current renderer reports a problem. A replacement candidate clears the prior
activation error; switching projects or graph documents clears diagnostics from
the previous context. Repeated polling of the same failure does not reopen the Error List.
Scene asset validation reports only validation, without claiming the renderer
has updated. By default the viewport shows the configuration's first exported
`ColorTexture`, using the World's current camera or orbit. Its output selector can
instead show any attachment after producer completion. Each World object becomes one static
item with its flat tint (object tint times the surface's flat tint); a
straight tint with alpha below one is declared `Transparent`, and the editor's
`DiagnosticColor` coverage policy draws unsupported items in magenta instead of
hiding them. Textures, lights and other materials are outside the current static
profile. An authored surface's flat tint is its schema tint.

Triangle-ray graphs on 64-bit hosts admit up to **6 GiB of CPU preparation** and
**6 GiB of GPU preview resources**; 32-bit hosts retain 2 GiB ceilings. These are ceilings, not allocations made when a graph opens.
CPU preparation includes frozen triangles, BVH construction, material and texture
data, fingerprints and upload scratch. The GPU ceiling includes current and
replacement previews until retained GPU uses retire. The device-wide RHI resource
budget and each device's storage-buffer binding range apply independently; a
larger graph ceiling cannot override either one. The supplied imported Sponza
World's complete 3,747,018 triangles require more than the former 2 GiB CPU
preparation ceiling, and the Sample project's 5,744,350-triangle Sponza World more
than the former 4 GiB. The editor device separately admits the ray GPU budget plus
1 GiB for raster geometry, material textures and graph targets, so replacement
can retain the last drawable scene while the next complete scene prepares.
Native ray geometry and acceleration-structure build scratch use the backend's
enabled allocation range, rather than the former fixed 64 MiB ceiling. Each
creation still checks its explicit byte budget. Packed opacity metadata retains
its separate exact-float32-addressing bound; a larger native allocation range
does not enlarge that representation.

When measured byte admission fails, `RenderGraphReport::SceneDiagnostics` names
the exceeded budget and records required and available bytes. The editor displays
those values with the rejection while keeping the last drawable frame. CPU scene,
CPU scratch/upload, GPU preview, device-wide RHI resources and device storage-buffer
range have separate diagnostics. Available bytes are the remaining allowance at
that stage, not free physical RAM or VRAM. Allocation failures and non-memory
capacity failures retain their own status without inventing a byte requirement.

Ray-scene preparation retains off-screen geometry: authored shadow, reflection
and secondary rays may intersect it. Camera-frustum or raster occlusion rejection
alone does not establish that geometry can be removed from a ray BVH.

Imported and merged Worlds are cooked: their geometry lives only in the decoded
scene definition, which the extraction borrows (and keeps alive) without copying.
Their base color lives only in textures, which the static profile does not sample.
The preview approximates each cooked material by one flat color instead:

- A textured material's flat tint is the mean of its base-color texture's mip-zero
  texels in linear space. Each sRGB byte is decoded before averaging; every texel
  has equal weight. White and black texels average to linear one half, not to the
  decode of sRGB code 128.
- Alpha is one. The World viewport draws cooked materials `Opaque` and ignores
  sampled alpha, so a texture with partial alpha previews opaque rather than as a
  magenta `Transparent` item.
- An untextured cooked material stays black, as the cooked format defines it.
- The mean is computed once per texture when the World is decoded and stored on
  each material that uses it. Decoding has already applied the scene format's
  texture limits (4096 texels per axis, 16 MiB per texture, 32 MiB per scene), so
  the work is linear in a bounded byte count.

This is a coverage-free average, not a lit or textured image: a texture with
strong detail or high contrast previews as its overall color. Merged Worlds bake
each authored object's schema tint into its cooked texture, so authored objects in
a merged World render in their schema color. This static graph does not sample the
texture or provide the former viewport's Lit material path.

The runtime profile admits finite projections in either depth convention. The
World viewport's editor camera is an infinite reverse-Z perspective, so the preview
asks for a finite reverse-Z projection of the same camera
(`RenderPreview::DescribeGraphView`):

- An infinite perspective lens becomes a finite one whose far plane is 1% beyond
  the farthest corner of the World's geometry bounds from the camera (at least
  twice the near plane). Finite authored perspective and orthographic lenses keep
  their planes. The viewport computes those bounds once, when a scene is
  published, so each camera change during navigation does not transform every
  vertex again.
- A graph whose passes are all raster scene passes outside the visibility codec,
  or image operations, draws that camera in reverse-Z: depth clears to 0, opaque
  geometry passes `Greater`, and colour after a depth prepass passes
  `GreaterEqual`. The default graph, with or without its prepass, is such a graph;
  `RenderGraph::CanUseReverseDepth` reports it. For the tested receiver at 50 m
  and 120 m, the deferred resolve reconstructs the reverse-Z position within
  micrometres. The same camera in conventional depth with the editor's 1 cm near
  plane misses it by centimetres. Surface ordering has a separate
  [precision qualification](#float32-depth-separation).
- Any other graph, with ray tracing passes or a visibility buffer, receives the
  exactly equivalent conventional camera: `RenderGraph::Update` rewrites clip z
  as `w - z` for the whole graph, so its depth targets and captures are
  conventional. The rewrite is exact only for a finite projection; applied to an
  infinite one it would leave a degenerate far plane at depth 1, so an
  infinite-far camera is rejected as `Unsupported`. Conventional depth has less
  precision far from the camera; distant coplanar surfaces can z-fight in such a
  graph where the viewport does not.
- Position, orientation, field of view, near plane and the clip x, y and w rows
  are unchanged, so the image matches the viewport framing.
- A World without finite geometry bounds reports that in the preview status
  instead of drawing.

An authored recipe's depth comparison names the conventional order. The Renderer
prepares each raster program's mirrored reverse-Z pipelines (`Greater`,
`GreaterEqual` after a prepass, and a reverse-Z depth prepass) together with the
program, as it already does for the viewport's built-in drawing, so a reverse-Z
camera needs no second graph configuration and no preparation on first use.

The image changes only when a complete copy of a frame from the **active**
generation arrives:

- While a candidate prepares (`Preparing` or `NeedsUpdate`), the previous frame
  stays; the active generation keeps rendering World changes.
- A rejected file (unreadable, larger than 16 MiB, malformed or an unsupported
  version), a candidate that fails setup, coverage or device admission, and a
  `RestartRequired` interface mismatch all keep the previous frame and its
  generation number. The status line names the failure.
- Configurations that render to a presentation surface are not previewed; they
  run in the game host. A configuration without an exported color texture is
  reported instead of shown.
- When the World viewport stops, the preview releases every generation before the
  device is destroyed and keeps showing the last presented frame, labelled as such.
  Starting the viewport again re-stages the last requested file.

The status line distinguishes the shown frame (`Showing generation N at World
revision R`) from the candidate's state. The copy to the CPU is asynchronous and
always finishes before the preview polls for activation or renders again, so a
replaced generation is never reset while its export is being read.

The editor is built against the RendererStatic interface of the
[engine default graph](#start-customizing-the-renderer). CMake cooks it into the
editor, and its interface identity is the one every previewed generation must
match. A compile-time check keeps the checked-in
[offscreen fixture](../../tests/sdk_consumer/rg2/offscreen/main.lurender.json),
which the preview parity tests cook, on the same interface. Graphs scaffolded with
`ludus render-graph new-build --renderer-static` use that interface. Hot-swapping
a candidate whose camera count differs from the active generation's fails, because
one extraction feeds both; preview it after a viewport restart instead.

Camera navigation reuses the accepted scene's meshes, material tables, packed ray
scene and native acceleration structures. The editor gives `RenderGraph::Update`
a separate nonzero `contentRevision`; only a scene/material/light/transform change
advances it. Applications may opt into the same contract: a matching identity
ignores mesh/item/shader inputs and stages only camera views. Zero retains full
extraction behavior. Relative-size replacements and newly staged generations
still prepare the complete scene. Camera candidates publish together after every
new view/binding is Ready and the prior producer completes. Pending or failed
preparation retains the drawable revision and its display image.

Ray camera updates replace the small parameter buffer and its binding snapshot.
They retain geometry, texels, accumulation allocations and authored structured
buffers. Authored buffer contents survive camera updates; callbacks can use the
new source generation to invalidate camera-dependent data. An epoch in the
renderer kernel resets each pixel's history on its first invocation with the new
camera, including prior error state; no full-image CPU clear/upload is required.
Epoch exhaustion falls back to a complete scene replacement when geometry inputs
are supplied, as they are by the editor. Camera-only API calls instead return
`IdentityExhausted` and keep the drawable view; a full Update restarts the identity. Opaque-only scenes
force opaque native ray traversal. Scenes containing alpha-masked surfaces keep
the candidate alpha test. These are engine-kernel choices; authored callbacks and
sampling policies are unchanged.

The renderer image recipe draws one fullscreen quad and reads computed colors
through a fragment storage buffer. Draw geometry is constant with image size.
Project runtime packages using the prior pixel-instance image interface need
recooking with the matching SDK; incompatible artifacts are not reinterpreted.
The GUI recomputes camera/extraction inputs only after navigation, scene or target
size changes. GPU timing is collected at completed frames and by the profiling
controller, rather than on each completion poll. While a producer is pending,
only the completion clock runs; the fallback clock resumes afterward. Explicit
wakes remain coalesced and do not wait for the fallback interval.


### Float32 depth separation

Two surfaces can tie even when the depth attachment has a spare representable
value between their ideal projections. Vertex inputs, transforms, projection
and raster interpolation all affect which depth is stored. For a finite lens
with near distance `n` and far distance `f`, reverse-Z depth `d` decodes to
`n*f / (n + d*(f-n))`. Substitute `1-d` for conventional depth. With a 1 cm
near plane and a 400 m far plane at 120 m, decoding the rounded depth and its
adjacent binary32 value toward 1 gives about **5.24 µm** in reverse-Z and
**85.85 mm** in conventional depth. These are attachment-only axial spacings.
See [Lapidous and Jiao, GH ’99](https://diglib.eg.org/bitstream/handle/10.2312/EGGH.EGGH99.067-074/067-074.pdf)
and [Akeley and Su, GH ’06](https://www.cs.cmu.edu/afs/cs/academic/class/15869-f11/www/readings/akeley06_triseparation.pdf).

Run `ctest --test-dir <native-build> -V -R '^ludus_renderer_depth_separation: '`
to measure ordering through the shipping `Default` and `ZPrepass` configurations.
The fixture uses the same framing for both depth conventions and sweeps normal
separation at 0.12, 1.2, 12 and 120 m. The near and far tests also change the plane
slope, field of view and horizontal subpixel phase while keeping the requested
normal gap. The report gives the 96 × 64 physical extent, the two interior pixel
centres, the largest unresolved gap and the smallest larger tested gap after
which every sample passes. Passing requires the correct colour and matching
front-surface depth bits in both draw orders.

Each transition table gives an independent binary64 ray-plane result, CPU
binary32 estimates of transformed positions and projected depth, actual depth
bits from each surface alone, and the paired depth and winner. The controls
cover equal depths, a gap rounded away at input and distinct transformed
positions that tie in the conventional attachment. The estimates can locate
input rounding. The readback alone cannot assign a remaining discrepancy to
GPU arithmetic, interpolation or attachment storage. This range and
checkpoint approach follows [Misback et al., UIST ’23](https://doi.org/10.1145/3586183.3606819).

On Apple M5 Metal, both graph configurations resolved the front-facing pair at
120 m in reverse-Z starting at a tested gap of **15.26 µm**. The **7.63 µm** gap
tied or misordered despite exceeding the **5.24 µm** attachment-only estimate.
At the same depth, the conventional front-facing control landed near a rounding
boundary and resolved at **7.63 µm**. Tilting the quads changed its transition by
orders of magnitude. Treat these brackets as measurements of this fixture,
sample phase and backend.

The macOS native batch also runs `tests/sdk_consumer/depth_separation/verify.py`.
The Editor opens the saved two-quad World and records the view actually
presented by the selected default graph. The installed SDK draws that exact
exported scene and camera through both graph configurations and conventions,
with isolated draws and both orders at the 1280 × 720 framebuffer centre.
Its report records the World and scene hashes, attachment bits, winner,
graph package and backend. On the Apple M5, both SDK graph configurations
kept the front quad's colour and depth in both orders. The saved camera placed
the conventional depths one binary32 code apart (`0x3f7ffffe` and `0x3f7fffff`).

### Texture viewer

The Renderer tab's **Textures** page shows any texture of the previewed generation,
not only its export: every Target (colour and depth), including transient
attachments that are never exported. It needs the native GPU preview, the same as
the Preview page.

- **Select** a texture from the list, or click a node on the canvas:
  - A Target node selects its texture.
  - A Raster node, or a Subgraph node containing Raster passes, selects the
    attachments the pass writes. Clicking it again cycles from colour to depth.
  - An Export or Present node selects the texture it publishes.
  - A Camera node selects its destination target.
  - A Raster node in a subgraph document opened on its own matches every
    instance of that subgraph.
- **Channel** offers RGBA, R, G, B, A, or Rec. 709 luminance. Single channels and
  luminance show as grey, and alpha is never composited. A depth texture has one
  channel.
- **Range** is either *Manual* (minimum and maximum) or *Auto min/max*.
  - Auto measures the finite shown values. For depth, it leaves out the cleared
    far plane (exactly 1), so a scene's depth spans black to white. Switching to
    Manual starts from the measured range.
  - RGBA8 colour starts on Manual [0, 1]. Depth and float data start on Auto.
  - NaN and infinite values show in magenta.
- **Exposure** (in stops) scales HDR formats before the range is applied, and is
  hidden for other formats. The cooker currently admits only `RGBA8Unorm` and
  `Depth32Float`, so it is hidden for every graph texture today. The viewer's
  `RGBA16Float` decoding is unit tested for when HDR targets are admitted.
- **Mip and layer:** graph attachments are single-mip, single-layer 2D textures
  (the cooker's admission rule), so there is nothing to pick. The info line says
  "1 mip, 1 layer".
- **Zoom and pan** use nearest-neighbour sampling, so texels stay square. The
  wheel zooms about the cursor, dragging pans, and a double-click fits the view.
- **Pixel probe:** hovering shows the texel under the cursor, and clicking pins
  it. The probe shows the coordinates and the raw stored value: RGBA8 bytes with
  their normalized values, or the binary32 depth with its bits (for example
  `depth 0.5 (0x3f000000)`).
- **Info line:** the expanded resource name, resolution, format, and each use
  with its load and store operations, for example
  `colour attachment of Main/raster/draw (Clear → Store)`. It also notes
  `exported by …`, the shared allocation for a depth texture, or `transient`.

Inspection is visibility-aware and uses independent snapshots:

- Hiding the Textures page (including switching tabs or hiding its dock) cancels
  pending inspection and stops new reads and CPU image conversion. Selection and
  the last completed image survive. Showing it requests a fresh snapshot.
- Selecting or reselecting a texture requests a snapshot of the presented frame.
  While visible, subsequent frames refresh it at most four times per second.
  A pending refresh does not delay rendering during that interval.
- Between frames, colour textures receive an exact-format GPU copy into an owned
  texture. RHI readback is RGBA8 only, so the editor's
  `apps/editor/shaders/texture_depth_pack.lusl` packs depth IEEE bits into an
  owned RGBA8 attachment instead. Both preserve the captured frame's pixels.
- Only GPU snapshot completion gates reuse of the source attachment. Subsequent
  band reads use the owned texture while the live graph renders newer frames or
  activates another generation. Nothing waits on a fence inside a service call.
- Diagnostic bands yield shared readback capacity to viewport output. Inspection
  images can arrive later during heavy output readback.
- Range scanning, channel remapping and display image creation run on a native
  worker using immutable CPU snapshots. The GUI only schedules work and publishes
  completed images; it never joins or helps execute conversion. Visible readback
  refreshes remain capped at four per second; control edits queue conversion directly.
- Each viewer admits one active conversion and one replaceable latest request.
  New snapshots or controls cancel superseded work, checked between rows in both
  range scanning and pixel conversion. Hidden viewers drop queued work and cancel
  the active conversion. Destruction disconnects completion without waiting; the
  retiring worker owns its inputs until it exits.
- Only the latest request may publish. Selection, preview/device replacement and
  generation changes invalidate pending conversion. Image, probe bytes, applied
  range and displayed generation/revision publish together, preserving the last
  completed image on cancellation or failure. Worker completion uses the GUI event
  loop and does not require another rendered frame.
- Textures come from `RenderGraph::GetResourceAllocation`, which exposes the
  non-surface allocation after its producer completes, for diagnostics only.

What the viewer shows is the allocation's contents at the end of the frame:

- A depth resource shares its colour resource's allocation (in the private
  depth aspect).
- A pooled transient shows its last write in this graph.
- A subresource whose last pass discards it (`Store = Discard`) or that nothing
  writes has no stored contents. The viewer says so instead of showing stale
  data.

With **Live Preview**, the selection is kept by name:

- New World revisions request a refresh at the bounded rate while visible.
- Rebuilt generations request a refresh after their first presented frame.
- If a rebuild removes the texture, the viewer reports that it is not part of
  the active generation.

**Resource names:** the runtime package is numeric, so `ludus render-graph`
cooking writes `<name>.lurgrt.resources.json` beside it. The file holds the
generation identity, each resource's expanded ID, type, format and extent in
record order, the expanded operations with their attachments, and the camera
targets. Its `uniforms` list names each per-draw uniform schema and field in
logical value order, with `value_offset` and `components`, and
`vertex_interface_identity` repeats the package's vertex interface identity. A host
that fills `RenderGraphItem::Uniforms` by name reads them after it checks the
file's `runtime_sha256` against the package bytes.

- The editor uses the file only when its generation and every record's extent and
  kind match the package.
- Otherwise the textures are listed as `Resource N`, uses are described per pass,
  and canvas selection is unavailable. The info line says why.
- Runtime activation never reads the file.

**Browser editor:** the texture viewer is disabled there. The render-graph
preview it reads from is native only (`LUDUS_EDITOR_NATIVE_PREVIEW`): the browser
editor has no RenderGraph preview device, so there is nothing to inspect. The
packing shader is portable Slang, and the readback uses only RGBA8 texture
transfers, so enabling it in the browser needs a browser render-graph preview
first.

### RG3b acceptance evidence

- Editor `[render-graph][canvas]` tests cover domain and port display, dependency
  placement without edits, a ten-step drag committing one undo step (and undo
  restoring every moved node), separate steps for separate gestures, a real mouse
  drag, Delete removal with undo, each rejected link code with an unchanged draft,
  a legal link as one undoable `Connect`, the CLI reporting `RenderGraphTypeMismatch`
  for the edge the canvas rejects, and double-click Subgraph navigation.
- Editor `[render-graph][preview]` tests run on a headless RHI device (skipped
  without a GPU adapter). They cover the World extraction mapping; a pending first
  candidate showing nothing; the first successful frame; truncated, foreign-interface
  and missing generations keeping the previous frame and generation; a pending
  replacement keeping the previous frame until it presents; and the last
  frame surviving a device stop. A cooked (definition-backed) scene composed by
  `RenderScene::Merge` checks that the extraction borrows the definition's geometry,
  that the reverse-Z editor camera yields a finite conventional view with the same
  x, y and w rows and in-range depths, and that the scene renders through the
  graph from the editor camera in its red base-color texture's flat color. Merged
  scenes with a non-white 1×1 texture (straight alpha 128) and a white/black 2×1
  texture check the linear mean, opaque coverage and the untouched lit tint. A World test checks that the Render Graph document's preview source
  follows a schema World's render panel, an imported World's scene viewport and
  back. A Renderer test builds a broken `color.slang` with the pinned compiler and
  opens line 3 from the diagnostic. Preview/live parity renders the frozen fixture
  through the preview (cooked `.lurgrt`, activation, World extraction adapter) and
  through the live runtime path (the compiled header and a directly owned
  `RenderGraph` with independently written inputs) and requires identical bytes.
- Editor `[texture-viewer]` tests cover:
  - binary16 and binary32 decoding, and probe text per format (RGBA8, RGBA16F,
    Depth32F);
  - channel selection, luminance, remapping (including empty, NaN and infinite
    inputs), automatic ranges that leave out the depth background, display images
    with exposure and magenta non-finite texels, and the zoom, pan and probe
    mapping;
  - the fixture's names sidecar, with uses, canvas resolution for Target, Subgraph,
    Export and Camera nodes and for a subgraph document, and refusal of a stale
    sidecar;
  - on a headless device, the transient depth target read bit-exactly (plane depth
    0.5, background 1) and the colour target byte-identical to the presented frame;
  - a reader that reports never-written attachments as undefined and returns
    Pending before completing over later polls;
  - Live Preview refresh across a World revision and a rebuilt generation, keeping
    the selection by name.

  The renderer's `[render-graph]` tests cover `GetResourceAllocation` admission
  (out of range, before and after producer completion, and the transient depth
  that GetExport refuses).

Local qualification ran these suites with Clang 18 on macOS (Metal) under the
offscreen Qt platform. A native (cocoa) editor run on a copy of an imported
staircase World (17 objects, 6 meshes) attached the preview to the World's scene
viewport, presented the offscreen fixture's generation from the editor camera, and
opened `main_shaders/color.slang` line 3 for an undefined identifier while keeping
the presented generation. They prove the preview's renderer output and publication
rules, not native Qt presentation of the Render Preview tool window or a live GameHost
session.
Linux/Vulkan and browser execution are not established by these local runs, and
RG3b makes no scheduling, memory or performance claim.

## Pool transient attachments (RG4)

RG4 is delivered as individually measured optimizations, each with a serial
control that issues legal commands. RG4a is the first: exact-descriptor pooling
of transient attachments, with proof of RHI completion before reuse. Physical heap
aliasing, pass merging, parallel recording and async queues are later, separate
slices; none of them is part of RG4a. The contract is in the
[architecture](../architecture/render-graph-authoring.md#pipeline-readiness-and-execution).

### Choose the allocation mode

`RenderGraphActivation::Initialize` takes a `RenderGraphAllocation`:

- `ExactPool` (the default) gives every staged generation one shared
  `RenderGraphAttachmentPool`.
- `SerialControl` is the diagnostic control. Each generation creates all of its
  attachments and destroys them on Reset, exactly as before RG4.

Both modes encode the same commands. `GetPoolReport` copies the pool counters, and
`TrimPool` destroys idle allocations between frames, for example under memory
pressure. A directly owned `RenderGraph` takes an optional pool in `Initialize`.
Pass null for the control; otherwise pass a pool initialized on the same device
that outlives the graph and is Reset before the device is destroyed.
`GetAllocationReport` reports a graph's export and transient allocations and how
many it created or reused.

### What is pooled

A transient backing is an allocation behind logical resources that are neither
exported nor the presentation surface. On Reset the graph returns it to the pool.
A later acquisition reuses an idle allocation only when both of these hold:

- Its complete RHI texture description (format, extent, sample count, mips,
  layers, dimension, attachment usage and private depth/stencil) is equal.
- `RasterTextureState::Dependency`, the ordered submission of its last frame use,
  has completed. A completed later submission also covers earlier ones.

If every exact match is still in flight, the acquisition creates an allocation and
counts as `DeferredAcquisitions`. An entry whose proof fails (failed submission or
lost device) is destroyed instead of reused. Exports are never pooled, because
their consumers may keep views or bindings beyond the graph. Surfaces allocate
nothing. A pool keeps at most its `idleCapacity` idle entries (default and maximum
`RENDER_GRAPH_POOL_CAPACITY`, 32) and evicts the least recently released one. Idle
entries keep their RHI texture records and bytes, which count against
`StorageLimits::ResourcesPerKind` (default 128) and `ResourceBytes`. Choose a
smaller capacity, or trim, when those budgets are tight.

A depth-only backing keeps its compatibility RGBA8 image, at 4 logical bytes per
pixel. The RHI private-depth contract cannot express a depth-only attachment:

- Attachment textures always pair a color image with private depth.
- `RasterPassDescription` has no depth-only form.
- Every raster pipeline targets one to four color formats.

Removing the image needs RHI support for depth-only attachments and color-less
pipelines on every backend, which is outside this slice.

### Which graphs benefit

In a cooked [bilinear upscale](#run-a-bilinear-upscale), the smaller scene color
and its private depth share a backing. The upscale pass samples the color and
writes a separate destination. When neither aspect of the scene backing is
exported, activation can pool it. The destination follows its own Export or
Present contract.

The original RG2 fixtures in the pooling suite lease nothing from the pool.
For the RG4a measurements below, `tests/sdk_consumer/render_graph_scratch.h`
rewrites one such offscreen `.lurgrt`:

- every pass approves repeated coverage;
- unexported scratch color + depth backings follow, each drawn by one more pass;
- all resources take a chosen extent, so a resize is a reload of a generation with
  another extent, as a re-cooked graph would be.

### Qualify an authored bilinear intermediate on Metal

The saved document in `tests/sdk_consumer/rg2/authored_bilinear` shares the
offscreen fixture's raster subgraph, manifest and shader sources. The raster
pass writes color and private depth to one half-resolution backing. The
bilinear pass samples its color and writes a full-resolution export. The SDK
consumer embeds the runtime package emitted by the installed graph compiler.
The editor test saves the same document through the Renderer workspace.

With the native Mac development SDK installed and the standalone
`tests/sdk_consumer/renderer` CMake project configured in `out/renderer-sdk`
against that SDK, run from the repository root:

```sh
cmake --build out/renderer-sdk --target ludus_sdk_authored_pooling
cmake --install out/renderer-sdk --component AuthoredPooling --prefix "$PWD/out/packaged-consumer"
out/packaged-consumer/bin/ludus_sdk_authored_pooling
QT_QPA_PLATFORM=cocoa out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.authored-pooling-viewport]'
```

The standalone executable runs the serial control first and keeps its complete
RGBA8 exports. The pooled run must match every byte for the same camera,
geometry, material and extent. Each mode captures six same-descriptor stages,
six resizes alternating 95 × 127 and 127 × 95, and six replacements immediately
after submitting another frame. Alternating the triangle color distinguishes
a retained export from its replacement. The comparison covers 217,170 pixels
(868,680 bytes) per mode.

The consumer checks the actual attachment and export handles, both aspects of
the scene backing, the intermediate's sampled state and the completion of its
last use. It creates a private depth view of each exported backing and checks
that no later acquisition reuses that backing. During replacement it holds a
native read lease over staging, drains it before activation can publish, and
keeps the old export's completed readback ticket across publication. It compares
that ticket's full image with the original after rendering the replacement.
The renderer's `[render-graph][bilinear][pool]` test controls completion of the
submission containing both the producer and sampler. It checks the deferred
allocation and subsequent reuse of the original intermediate.

On November 18, 2026, the native Cocoa World viewport presented the saved
project's `Main/upscale` output on an Apple M5 (8 GPU cores, macOS 26.6,
build 25G72). Orbit changed the presented frame. Resizing changed both the
graph target extent and the captured framebuffer. The editor used shared Metal
textures throughout. The manifest carries both Metal and WGSL vertex layouts
to match the Mac editor's compiled CPU interface. The run executed on Metal.

A standalone consumer built against the Development SDK installed from
`fd7a6d3eb` ran twice from outside the project directory. Both runs matched
every export byte and gave these allocation results:

| Mode | Created, reload / resize / in-flight | Reused, same phases | Deferred | Pending at replacement, of 6 | Idle backings |
| --- | --- | --- | ---: | ---: | ---: |
| SerialControl | 12 / 12 / 12 | 0 / 0 / 0 | 0 | 6 | 0 |
| ExactPool | 8 / 7 / 6 | 4 / 5 / 6 | 0 | 6 | 2 |

| Mode | Logical high-water bytes across runs | Sampled peak logical / Metal API bytes | Steady logical / API bytes | Idle logical / API bytes released by trim |
| --- | ---: | ---: | ---: | ---: |
| SerialControl | 243,216–243,660 | 242,748 / 393,772 | 121,652 / 197,164 | 0 / 0 |
| ExactPool | 267,792 | 267,324 / 442,924 | 170,804 / 295,468 | 49,152 / 98,304 |

The logical high-water mark includes overlap throughout the RHI storage epoch.
The paired logical and API samples cover RHI buffers and textures. Steady is
the final drawable generation before trim. The pool retained one 64 × 48 and
one 48 × 64 backing. Metal reports allocation sizes including padding. Physical
residency and allocator-block bytes were unavailable.

| Mode | Mean CPU Stage (µs), run 1 / 2 | Mean CPU submit (µs), run 1 / 2 | Mean GPU frame (µs), run 1 / 2 |
| --- | ---: | ---: | ---: |
| SerialControl | 998 / 864 | 183 / 120 | 452 / 807 |
| ExactPool | 567 / 644 | 89 / 99 | 164 / 167 |

CPU Stage covers the 12 stages. CPU submit and GPU frame time cover the 18
captured frames. Each process ran the serial control first. Timings describe
these runs only. The acceptance checks use pixel equality, allocation identity
and completion. A separate package built against the earlier installed SDK
at `bba94d877` also passed on the M5 with the same creation and reuse counts.

### RG4a acceptance evidence

What each fixture establishes:

- Renderer `[render-graph][pool]` unit tests (deterministic reference RHI, where
  submissions complete only when the test says so):
  - reuse only after the last frame's completion, with two frames in flight;
  - exact descriptors under alternating extents;
  - exports, of either aspect, never pooled;
  - least-recent eviction, trimming, and an unbound or stale-device pool;
  - identical draw and pass counts in the pooled and control paths;
  - generation reloads through `RenderGraphActivation`, including reuse deferred
    while a retired generation's frame is in flight, a superseded candidate
    returning its transients, alternating-extent reloads, and the serial control.
- `[render-graph][gpu][pool]` runs the scratch generation through
  `RenderGraphActivation` in both modes on the host GPU: six captured reloads
  alternating two extents, four reloads that each retire a generation with its
  frame in flight, and a final captured reload. Every exported RGBA8 byte of the
  pooled run must equal the control's, over an image that differs from the clear
  color.
- The installed measurement consumer
  (`tests/sdk_consumer/render_graph_pooling.cpp`) is built against the installed
  SDK for the host's single target: Metal, SPIR-V, or WGSL in the browser. Run it
  natively, or in Chromium with `render-graph-pooling-browser-test.mjs`. It runs
  two workloads at the named 640×360 profile: export-only (the cooked offscreen
  generation) and scratch-2 (two scratch backings). Each workload runs first with
  the serial control, then pooled. A run has six reloads, then six alternating
  360×640 and 640×360, then six in flight, then one final reload, and then times
  120 `Encode` calls. Every captured export of the pooled run is compared with the
  control's byte for byte, and the run fails on any mismatch or on reuse where none
  is expected.

The consumer logs one `RG4 run` line per run. Its fields are:

- attachments created and reused in each phase (counts include exports);
- the pool's deferred acquisitions;
- RHI `GetAllocationTelemetry` logical bytes and, where the backend exposes them,
  API allocation bytes: sampled after each completed capture (steady) and the
  maximum sampled after staging (peak);
- idle pool bytes, measured as the telemetry drop on `TrimPool`;
- p50/p95 CPU microseconds of `Stage` (graph initialization, including pipeline
  prewarm and attachment allocation or reuse) and of `Encode`.

Measured on macOS 26.6 / Metal, Apple M5 (10 cores), Clang 23.1.3, installed
SDK built RelWithDebInfo, five consecutive runs on October 18, 2026. Counts and
bytes were identical in all five runs except where a range is shown.

| Workload | Mode | Created (reload / resize / in flight) | Reused | Deferred | Logical bytes steady / peak | Metal API bytes steady / peak | Idle pool bytes (logical / API) |
| --- | --- | --- | --- | --- | --- | --- | --- |
| export-only | serial control | 6 / 6 / 7 | 0 | 0 | 1,843,668 / 3,686,892–5,530,536 | 1,982,932 / 3,965,420–5,948,328 | 0 / 0 |
| export-only | exact pool | 6 / 6 / 7 | 0 | 0 | 1,843,668 / 3,686,892 | 1,982,932 / 3,965,420 | 0 / 0 |
| scratch-2 | serial control | 18 / 18 / 21 | 0 | 0 | 5,530,452 / 11,060,076 | 5,948,244 / 11,895,660 | 0 / 0 |
| scratch-2 | exact pool | 10 / 8 / 7 | 8 / 10 / 14 | 0 | 12,903,252 / 14,746,476 | 13,878,100 / 15,860,588 | 7,372,800 / 7,929,856 |

Medians of the per-run p50 / p95 CPU times (µs), with the range of the per-run
p50 over the five runs in parentheses:

| Workload | Mode | Stage p50 / p95 | Encode p50 / p95 |
| --- | --- | --- | --- |
| export-only | serial control | 558 (551–578) / 750 | 17.0 (16.6–17.6) / 20.0 |
| export-only | exact pool | 564 (545–577) / 635 | 17.1 (16.5–17.8) / 18.8 |
| scratch-2 | serial control | 604 (598–618) / 641 | 38.8 (38.7–39.1) / 43.1 |
| scratch-2 | exact pool | 592 (590–603) / 658 | 38.7 (38.6–39.1) / 40.2 |

What these numbers show:

- Allocations: pooling cuts scratch-2's attachment creations from 57 to 25 over
  the 19 generations. After warm-up, each reload creates only its export.
- Memory: the cost is retained memory. Steady logical bytes rise from 5.5 MB to
  12.9 MB because both extents' scratch sets stay idle, and the sampled peak rises
  from 11.1 MB to 14.7 MB. Trimming returns the 7.4 MB idle pool.
- CPU time: there is no CPU-time claim. `Stage` is dominated by pipeline prewarm,
  and the export-only pair, which does identical work in both modes, differs by as
  much as the scratch pair. `Encode` is unchanged.
- In flight: no deferred acquisition was observed locally, because this small
  workload's frames completed before the next staging. Deferral is covered
  deterministically by the reference-backend tests, and was observed in CI below.

One run of the same consumer in the CI macOS job (GitHub `macos-15` runner,
"Apple Paravirtual device", October 18, 2026, ci run 39144503034):

| Workload | Mode | Created (reload / resize / in flight) | Reused | Deferred | Logical bytes steady / peak | Idle pool bytes (logical) | Stage p50 / p95 µs | Encode p50 / p95 µs |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| export-only | serial control | 6 / 6 / 7 | 0 | 0 | 1,843,668 / 5,530,536 | 0 | 1458 / 2127 | 30.1 / 104.6 |
| export-only | exact pool | 6 / 6 / 7 | 0 | 0 | 1,843,668 / 5,530,536 | 0 | 1513 / 2457 | 35.7 / 129.0 |
| scratch-2 | serial control | 18 / 18 / 21 | 0 | 0 | 5,530,452 / 16,590,504 | 0 | 2621 / 4563 | 68.9 / 311.3 |
| scratch-2 | exact pool | 10 / 8 / 9 | 8 / 10 / 12 | 2 | 16,589,652 / 20,276,904 | 11,059,200 | 1644 / 4484 | 73.8 / 316.2 |

On this virtual device two in-flight acquisitions found only unfinished exact
matches, created new attachments instead, and left six entries idle. Exports
stayed byte identical. The single virtualized run's CPU times vary too much to
support a timing claim either way.

The same consumer also ran once in Chromium WebGPU on October 18, 2026, in the
"Renderer browser tests (pooling)" job of browser run 39166437459. It used the
pinned headless Chromium 140.0.7339.186 on a GitHub `ubuntu-24.04` runner, with
the SwiftShader adapter, which reports itself as software and exposes no adapter
name or IDs. The run built `develop` 9de35f00 plus the
one-line OBJ reader wasm32 tidy fix ([#380](https://github.com/The-Ludus-Project/Ludus/pull/380)), which does not touch the renderer.
The page was cross-origin isolated, and the smallest observed `performance.now()`
step was 5 µs, so the CPU times are quantized to 5 µs. WebGPU telemetry exposes
no API allocation bytes:

| Workload | Mode | Created (reload / resize / in flight) | Reused | Deferred | Logical bytes steady / peak | Idle pool bytes (logical) | Stage p50 / p95 µs | Encode p50 / p95 µs |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| export-only | serial control | 6 / 6 / 7 | 0 | 0 | 1,843,668 / 3,686,868 | 0 | 805 / 1135 | 145 / 185 |
| export-only | exact pool | 6 / 6 / 7 | 0 | 0 | 1,843,668 / 3,686,868 | 0 | 800 / 835 | 145 / 195 |
| scratch-2 | serial control | 18 / 18 / 21 | 0 | 0 | 5,530,452 / 11,060,052 | 0 | 950 / 1040 | 280 / 365 |
| scratch-2 | exact pool | 10 / 8 / 7 | 8 / 10 / 14 | 0 | 12,903,252 / 14,746,452 | 7,372,800 | 850 / 935 | 275 / 340 |

The allocation counts and the 7.4 MB idle pool match the local Metal runs, and
every captured export of the pooled runs was byte identical to the control's. Every
peak is 24 bytes below the local Metal one. No deferred acquisition was observed: the
SwiftShader frames completed before the next staging. The scratch-2 `Stage` p50 is
100 µs lower pooled, but this is a single run on a software adapter, and the
export-only pair, which does identical work in both modes, differs by 300 µs at
p95. That supports no CPU-time claim. `Encode` is unchanged.

Platform status:

| Platform | Established | Evidence |
| --- | --- | --- |
| macOS / Metal (Apple M5; GitHub paravirtual device) | Unit and GPU byte parity, ASan/UBSan, and the measurement consumer above | Local runs, October 18, 2026; the CI macOS job runs the consumer and uploads `rg4-pooling-metal` (ci run 39144503034) |
| Linux / Vulkan (Mesa llvmpipe) | Not yet established. The GPU byte-parity cases are part of the existing `[render-graph]` validation-layer step; the measurement consumer step is pending | The consumer step and its `rg4-pooling-vulkan` artifact exist only in `develop`'s `ci.yml`. Batches and the nightly run use `main`'s workflow files, and `main` (5d8d2090 on October 18, 2026) predates RG4a, so no run has produced the artifact. A branch dispatch skips "Development and SDK", because its source-policy step compares against `main`. The numbers arrive with the first batch or nightly run after promotion |
| Browser / WebGPU (Chromium 140 SwiftShader) | Byte parity between the pooled and control runs, and the measurement consumer above, in the "Renderer browser tests (pooling)" suite | Browser run 39166437459, October 18, 2026; the suite uploads `report.json` in `renderer-browser-pooling-evidence` |

Unsupported or not established:

- Authored bilinear pixel parity and retained memory have been measured on Metal.
  Equivalent authored-workload measurements on other backends remain open.
- The depth-only compatibility RGBA8 image remains.
- Physical heap aliasing, pass merging, parallel recording and async queues are
  separate RG4 slices with their own controls.
- The Vulkan measurement is not established yet (see the platform table).
  WebGL 2 / GLSL ES is not measured. Linux and browser CI use software
  adapters, so no physical-GPU numbers will exist for Vulkan or WebGPU.
- Idle entries are bounded by count, not bytes: a large-extent workload retains
  correspondingly more memory until it is trimmed.

## Lower an offscreen pass to the ordered graph (pilot)

The RG2 runtime normally records each raster pass through its Renderer path.
`RenderGraph::SetExecution(RenderGraphExecution::OrderedGraph)` instead lowers
the drawable scene to one RHI ordered graph per frame. It is a pilot for the
[execution boundary](../architecture/render-graph-authoring.md#logical-resource-uses-and-submitted-work)
and records the same commands; `Direct` stays the default and the comparison
control.

### What it admits

`SetExecution` checks the cooked plan and returns `Unsupported` for anything else,
keeping the current mode:

- exactly one `ColorAndDepth` pass;
- outside the forward, clustered deferred, visibility-buffer and light-transformer
  profiles;
- one offscreen RGBA8 allocation holding the pass's color and depth, with both
  aspects cleared.

`PrepareEncoding`, which `Render` calls, then checks the drawable scene between
frames, before the graph is created:

- the view holds only flat opaque packets: no materials, per-draw uniform values,
  overlays or world grid (`Unsupported` otherwise);
- the draw packets fit the device's `StorageLimits::DrawsPerPlan`;
- the attachment, the view's instance table and each distinct mesh's vertex and
  index buffers fit `StorageLimits::ResourcesPerGraph`, which also bounds one
  pass's declared uses (`CapacityExceeded` otherwise).

A rejection records no command. The last output, its export and
`GetOutputSceneRevision` stay valid, and the next `Render` retries. To repair a
capacity rejection, draw fewer distinct meshes or request larger storage limits
before device creation. Switch back to `Direct` to keep rendering the scene
meanwhile.

### Read the lowering report

`GetExecutionReport` copies the latest lowering, kept after encoding consumes the
graph:

| Field | Meaning |
| --- | --- |
| `Result`, `FailedPass` | `Ready`, or the rejection and the cooked pass that raised it. |
| `DrawCount` / `DrawLimit` | Required draw packets and the device's plan limit. |
| `ResourceCount` / `ResourceLimit` | Required RHI resources and the device's graph limit. |
| `GraphPasses[pass]` | RHI pass ordinal of each cooked pass, or `ABSENT`. |
| `GraphResources[resource]` | RHI resource of each logical resource's physical backing, or `ABSENT`. |
| `FirstPass`, `LastPass` | Cooked passes of the backing's RHI lifetime. |
| `RasterPasses`, `DependencyCount` | Planned raster passes and semantic dependencies. |

Pass indices are cooked serial operations, so they compare with the intervals of
the [plan dump](#initialization-versions-and-order). Logical color and depth
share one backing and therefore one RHI resource, which reports the union of their
intervals. An export stays in use after its last pass, until its consumers finish.

### Consumers and lifetime

The export is imported with its exact RHI state and ends ready for fragment
sampling. Both paths share the RHI state and completion ledger:

- a consumer encoded after `Encode` in the same frame samples the written image;
- a consumer in a later frame reads the completed export, and the next graph frame
  overwrites it only after that read;
- `Render` refuses with `NotReady` while the previous frame is in flight, so the
  graph never rewrites a pending export.

Each frame builds a new graph between frames. A published scene, camera or
resized generation discards a prepared, unencoded graph, and so does a mode change.

### Pilot acceptance evidence

`[render-graph][gpu][ordered-graph]` in `ludus_renderer_render_tests` runs the
cooked `rg2_offscreen` fixture on the host GPU:

- Direct and ordered frames export identical color bytes and stored depth bits,
  before and after a moved triangle, and report one pass, one raster pass, four
  RHI resources and the shared color/depth backing.
- On a device limited to four graph resources, a second mesh is rejected with
  `CapacityExceeded` and the required and limit counts. The previous export and
  scene revision stay valid, and removing the mesh renders again.
- Same-frame and later-frame compositor consumers, and back-to-back renders with
  frames in flight, give identical pixels in both modes.
- Generations alternating two extents, some retired with frames in flight, export
  identical bytes in both modes.

Only this one-pass profile is admitted. Widening it to more passes, materials or
uniform values needs cross-pass import deduplication and the declared uses of
material textures and uniform ranges.

## Programs written in LUSL

A program's `source` may name a `.lusl` file instead of a `.slang` one. The build
lowers it with `luslc` and compiles the generated Slang module in its place; see
[Render-graph programs](../modules/tooling/shader-language.md#render-graph-programs)
for the SDK headers, the `LUDUS_LUSL_STYLE` style setting, the optional
`budgets.specializations` budget, the LUSL section of `build-report.json` and
the current limits.

## Native shader worker and live development builds

Shader iteration is a development capability shared by the editor, standalone
applications and headless tooling. Slang runs in a persistent native worker;
Python retains graph/schema generation, independent layout validation and package
cooking. Compilation never requires starting the editor, GameHost or an RHI device.
The portable artifact and runtime-generation formats remain the shared boundary.

### Build and run the headless compiler

After preparing the pinned tools, select the host's native preset. For example:

```bash
cmake --preset macos-clang-development -B out/build/shader-worker \
  -DLUDUS_SHADER_WORKER_ONLY=ON -DLUDUS_BUILD_TESTS=OFF
cmake --build out/build/shader-worker
cmake --install out/build/shader-worker --prefix "$PWD/out/shader-sdk"
python3 tools/shader-worker/verify_install.py out/shader-sdk
```

Use `linux-clang-development` on Linux and `windows-msvc-development` on Windows.
Build the whole tools-only tree before installing; it also installs `luslc`. Install
into a new, empty prefix. `verify_install.py` checks the installed worker's version,
runtime libraries and licenses, and compiles one request through its endpoint. `LUDUS_SLANG_ROOT` selects an already
verified Slang distribution; default is `out/shader-tools/slang`. Configuration
and compilation perform no tool downloads. The tools-only closure contains Base,
Memory, Hash, Strings, Containers, Filesystem and Parsing, plus the compiler and
client, and the LUSL front end with `luslc`, which the worker uses for `.lusl`
sources ([LUSL in compiler requests](../modules/tooling/shader-language.md#lusl-in-compiler-requests));
it does not configure Qt, Platform, RHI, audio or game modules. A full SDK
can instead enable `LUDUS_BUILD_SHADER_WORKER=ON`. Native editor builds with 3D
preview enable the worker automatically.

The worker/API library supports native Linux, macOS and Windows. The pinned upstream
macOS Slang API library requires macOS 15; the compiler target advertises that
deployment minimum. Windows uses a named pipe instead of a Unix socket; see
[Windows worker](#windows-worker). Browser builds can consume cooked generations, but
cannot run this native worker or its client. Existing offline helpers remain
available, including the older multi-entry fullscreen compatibility path.

Create a private directory for the socket, then keep the worker running:

```bash
worker_directory=$(mktemp -d)
out/shader-sdk/bin/ludus-shader-worker --serve "$worker_directory/compiler.sock"
```

The standalone prefix contains the worker and native libraries. Install the
`ludus-tools` Python CLI separately; `$SDK` below names an existing full SDK
containing the graph/schema validation helpers, and `$SLANG` its verified compiler
distribution. These are build inputs and do not initialize the engine.

In another terminal, use that endpoint explicitly (or set
`LUDUS_SHADER_WORKER_SOCKET` for the graph CLI):

```bash
ludus --json render-graph build graphs/main.lushader.json out/graph-build \
  --helper "$SDK/lib/cmake/Ludus/shaders" --compiler "$SLANG/bin/slangc" \
  --worker-socket "$worker_directory/compiler.sock" \
  --runtime-package out/render-graph/main.lurgrt --configuration Default
```

`worker_directory` must name the same directory in both terminals. CI and
packaging use the same one-shot `build` command and its exit status. Add the
pinned validator/translator arguments when the manifest declares SPIR-V or GLSL.
CMake's graph and renderer raster/compute helpers accept
`LUDUS_SHADER_WORKER_SOCKET`; for an external installed worker, also set
`LUDUS_SHADER_WORKER_EXECUTABLE` to make its binary an explicit build dependency.
When the worker target is part of the build, that dependency is automatic.
Built-in recipe selection continues to belong to
`ludus_compile_renderer_shaders` and its manifest.

For continuous source iteration, replace `build` with `watch`. It observes the
explicit source root, debounces changes, and emits JSON only for completed builds
or errors. It requires a native worker and `--runtime-package`. Stop with Ctrl-C.
The watcher preserves the last runtime file on source, compile, validation or cook
failure, and rejects source changes detected before publication. The source tree
must be separate from generated output; `out/` and hidden directories are ignored.
An unchanged failure is retried after the next source edit or a restarted command.

A socket endpoint compiles several connections at once: half the online CPUs, at
most four, each on its own thread with its own Slang session (Slang compiles
concurrently only through separate global sessions). The first session starts with
the worker; the others start on first use. Every reply reports the endpoint's
`concurrency`: the sessions it can run, which drops to the running ones if a further
session cannot start. Graph builds keep no more requests outstanding than that, so a
queued request never waits behind more compiles than the worker runs. `--stdio`
serves one request at a time and reports a concurrency of one.

The native executable also accepts `--stdio`: each request/reply has a four-byte
little-endian byte length followed by versioned UTF-8 JSON, bounded to 16 MiB.
It supports multiple requests until EOF and needs no Unix socket in this mode.
One request carries a stage's whole source snapshot: at most
`shader_compiler::MAX_SOURCE_FILES` (256) files and `MAX_SOURCE_BYTES` (4 MiB)
combined. A ray kernel's snapshot holds the engine ray helpers (about 60 files)
plus the authored include closure. The graph build checks both limits before
sending and names the counts. A worker that cannot read a request replies with
status `InvalidRequest`, identity 0 and diagnostics naming these limits. The
client reports those diagnostics, not a protocol mismatch.
`--version` reports the pinned Slang version. An occupied socket is refused;
normal termination removes the worker's socket. SIGTERM or SIGINT stops the
worker at once, even during a compile, and the client sees a failed request.
Add `--stop-with-parent` as the last argument (after `--stdio` or the socket path)
to also stop the worker when the process that launched it exits, including a
crash or SIGKILL. The editor launches its workers this way. On Linux the kernel
tracks the launching thread, so start such a worker from a thread that lives as
long as its owner. After a crash, use a new private
endpoint or explicitly remove the abandoned socket after confirming no worker
owns it. Clients never silently switch to an offline compiler after worker failure.

### Windows worker

Windows file APIs accept paths of fewer than 260 characters unless a program
opts in to long paths, which the pinned Slang and DXC do not. A graph build
stages each program's sources under
`<output>/.rg1-<random>/<index>-<target>/source/`, where `<index>` is the stage's
position in build order, so program IDs do not lengthen staged paths. A deep
build tree with a long target or graph name can still push a staged include past
that limit; the build
then stops with `RenderGraphBuildSource`, naming the longest staged path and
asking for a shorter build directory or graph target/NAME, rather than letting
`slangc` report the include as missing. The Windows lane's
`ludus_render_graph_dxil_tests` fixtures' longest staged path, the clustered
`ZPrepass` cook's `_ludus_forward/renderer_atmosphere_transport.slang`, sits
about 30 characters below the limit.

On a Windows host, bootstrap the pinned tools with `python scripts/shader-probe
bootstrap`, then add the worker to the MSVC runtime preset. The worker builds only
on a Windows host because it loads the pinned DXC:

```powershell
cmake --preset windows-msvc-runtime -DLUDUS_BUILD_SHADER_WORKER=ON
cmake --build --preset windows-msvc-runtime --target ludus-shader-worker
.\out\build\windows-msvc-runtime\modules\tooling\shader_compiler\ludus-shader-worker.exe --serve \\.\pipe\ludus-shader-$PID
```

The endpoint is a local pipe name, `\\.\pipe\<name>`; remote and file-system
names are rejected. The pipe grants access only to the user who started the worker
and refuses remote clients. A name another process already owns is refused, as an
occupied socket is elsewhere. Sixteen listening instances act as the connection
backlog. Requests are still compiled one at a time (replies report a concurrency
of one), and a connection that makes no
progress for 30 seconds is dropped. A client finding every instance busy gets
`Unavailable` from `ludus::tooling::shader_compiler::Client` at once. The Python
helpers retry until a free instance appears. Pass the same pipe name wherever a
socket path is accepted on other hosts: `--worker-socket` and
`LUDUS_SHADER_WORKER_SOCKET`.

Requests may select `Target::Dxil` (wire value 4). The worker compiles it as the
offline Windows build does: shader model 6.0, with `LUDUS_DXIL` defined to 1. The
pinned `dxil.dll` signs every container; an unsigned container is reported as
`Unavailable` and never returned. The build verifies `dxcompiler.dll` and
`dxil.dll` against `config/shader_toolchain.json` and copies them beside the
worker with the Slang runtime libraries. Their hashes join the worker identity.
`cmake --install` puts the worker and these libraries in `bin`. The DXC license
texts go in `share/ludus-shader-tools/licenses/dxc`. The worker refuses to start
when DXC cannot be loaded from its own directory. Other hosts report DXIL
requests as `Unavailable`.

Ctrl-C, Ctrl-Break and closing the console stop the worker at once, even during a
compile. `--stop-with-parent` registers a wait on the launching process and stops
the worker when that process exits, including `TerminateProcess`. The process
creation times guard against a reused parent process identifier. In `--stdio`
mode the standard handles are often anonymous pipes, which cannot time out; the
worker serves them until the owner closes its input.

The tools-only install works on Windows too. `windows-msvc-development` with
`LUDUS_SHADER_WORKER_ONLY=ON` installs the worker, `luslc`, Slang, DXC and their
licenses, as described in [Build and run the headless compiler](#build-and-run-the-headless-compiler).

To rebuild a runtime graph through this worker, list `dxil` in the manifest's
profiles and pass the named pipe and pinned DXC directory to `render-graph build`
or `render-graph watch`. For example, after starting the worker on
`\\.\pipe\ludus-shader-dev`, run this from your project with `$SDK` and `$tools`
set to the runtime SDK prefix and the pinned `out/shader-tools` directory:

```powershell
ludus --json render-graph watch graphs/main.lushader.json out/graph-build `
  --helper "$SDK/lib/cmake/Ludus/shaders" --compiler "$tools/slang/bin/slangc.exe" `
  --dxc-path "$tools/dxc" --worker-socket '\\.\pipe\ludus-shader-dev' `
  --runtime-package out/render-graph/main.lurgrt
```

The producer checks the worker's Slang and DXC library hashes before it reuses
cached stages or compiles new ones. The editor's embedded editors and live
viewport arrive with the Windows editor port. The Windows lane runs
`ludus_shader_compiler_tests` and
`ludus_shader_worker_protocol` for compilation and protocol failures, and
`ludus_shader_reload_gpu` for producer-to-renderer reload. See the
[Windows D6c milestone](../architecture/windows-direct3d12.md#d6-deliver-runtime-and-developer-workflows).

### Editor and game clients

The editor starts and connects its bundled native shader worker automatically.
For an advanced shared-worker setup, optionally set **Native shader worker** in
**Tools → Options... → Render Graph** to its endpoint. **Build & Preview**
builds/cooks an immutable draft and previews a
successful result only if its project/request and semantic source/configuration
identity still match. Native World rendering enables **Live Preview** automatically for
background builds after graph/shader saves and paused shader typing;
layout-only moves do not schedule a build. Saving is independent. **Cancel Render
Graph Job** disables live building; failures retain the last drawable preview. The existing preview's
static-material/profile restrictions still apply.

The World viewport follows project graph sources through **Live Preview**. It does
not require users to distinguish engine recipe reload from project shader reload.
The engine's rendered editor setup includes its worker automatically; endpoint
preferences remain available for advanced shared-worker setups. See
[Start customizing the renderer](#start-customizing-the-renderer).

Standalone native games can link `Ludus::ShaderDevelopment` and create a
`ludus::runtime::shader_development::ReloadSession` over their producer's final
`.lurgrt` path and existing `RenderGraphActivation`. `Initialize` pins the output
directory and starts one dedicated file-read worker. Call `Service` between frames
with a monotonic timestamp, then drive the activation's existing `Poll` and
`Update` protocol. Metadata observation/open can access disk; shader payload reads
are asynchronous. A newer publication cancels/drains the old read before its
buffer is reused. Failed reads/decodes never stage a partial generation. Inspect
`ReloadReport` separately from the activation report and presented image.

`Ludus::ShaderDevelopment` also builds on Windows, where the producer publishes DXIL
generations for Direct3D 12 (WARP in CI). The `ludus_shader_reload_gpu` journey starts the named-pipe
worker and uses the same producer as the build and watch commands. It runs the
renderer with the first DXIL package, rejects an invalid source edit while
preserving the published package, then publishes a compatible edit and checks
that the running renderer changes from red to green. A truncated replacement
then fails delivery while the green frame stays drawable.

Applications needing direct source compilation can link
`Ludus::ShaderCompilerClient`. `Client::Submit` copies an immutable set of relative
source paths/texts plus target/stage/entry and a caller-owned request identity;
`Poll` advances nonblocking IPC. Cancel discards the reply locally. Callers validate
the echoed identity, reflection and their own interface contract before creating
replacement resources. This lower-level API does not bypass graph admission or
pipeline readiness. `Ludus::ShaderCompiler` is the optional in-process API library
for tools or applications that explicitly choose to embed the compiler. Its
synchronous `Compile` belongs on a dedicated worker thread; one compiler instance
is confined to one thread. Neither client library initializes an engine/editor.
The standalone install exposes these components through `LudusShaderTools`:

```cmake
find_package(LudusShaderTools REQUIRED COMPONENTS ShaderCompilerClient)
target_link_libraries(my_development_tool PRIVATE Ludus::ShaderCompilerClient)
```

Request `ShaderCompiler` and link `Ludus::ShaderCompiler` when embedding the API.
Target reflection includes `nativeEntryPointResourceUsage`, a map from global
parameter names to booleans queried from Slang's generated-code metadata. Slang's
API JSON alone omits the CLI's per-entry usage records; consumers must retain this
metadata when deriving live resource bindings. The graph and recipe adapters
validate it before comparing emitted target layouts.

The worker copies at most 64 source files and 4 MiB of source bytes into a closed
in-memory Slang filesystem. It cannot fall back to source files on disk. It retains
one global Slang session and reuses its latest module/session only while the entire
snapshot and root source are identical. Any changed file creates a fresh session;
objects from the old session are released first. Sequential requests avoid sharing
non-reentrant Slang state between threads. Outputs are bounded to 2 MiB each for
artifact/reflection; diagnostics to 64 KiB. The graph cache includes native worker
implementation identity and the actual API-library digest alongside existing
source/schema/tool identities. Native and command-line compiler cache entries are
distinct; a worker replacement during a graph build is rejected.

Graph native ray-query compute stages also use the persistent worker. Their explicit
`Target::SpirvRayQuery` profile emits SPIR-V 1.5 with `spvRayQueryKHR`; the Metal
adapter translates that output with the pinned SPIRV-Cross tool. This profile
accepts compute stages only and uses a separate session from portable raster
targets. An older worker rejects the new target rather than compiling it with
the wrong profile. Rebuild/install the shader tools and restart the editor's
worker when updating this implementation.

Ray callback edits invalidate the linked compute stage. The image vertex and
fragment stages track the renderer helper bundle independently of authored
callbacks. Engine helper dependencies remain conservative; conditional authored
includes still participate in invalidation even when disabled. Macros remain
compile-time definitions. Returning to a previously compiled source variant can
reuse its verified artifact cache entry.

Each build hashes the compiler/helper contents afresh. Repeated tool validation
within that build reuses a hash only when the newly opened file has the same
device, inode, size, nanosecond modification time and change time. These stamps
and hashes never persist between build jobs. Replacements, deleted files,
symlink retargets and edits that restore modification time remain detectable;
stale tools reject publication and discard new cache entries. Debounced file
notifications queue their build without a second editor debounce.

### Portable artifacts and device compilation

SPIR-V and DXIL are intermediate representations themselves. Slang's serialized
modules are an earlier, compiler-specific IR that can preserve frontend work;
they are not device machine code. This worker emits SPIR-V, WGSL or MSL as selected
by the caller. Existing RHI shader/pipeline creation still lets the graphics
implementation compile for the actual adapter and driver before activation.
Measure that device preparation separately from source compilation.

A future server can distribute portable artifacts or compiler modules, and may
also distribute validated device-cache blobs for matching hardware/driver keys.
Vendor name alone is insufficient: Vulkan's pipeline-cache header includes vendor
ID, device ID and a pipeline-cache UUID. Retain portable-artifact fallback when
opaque cache data is rejected. No device-cache server or portable vendor-machine-
code format is introduced here. See the [Vulkan pipeline cache contract](https://docs.vulkan.org/spec/latest/chapters/pipelines.html#pipelines-cache)
and [Slang's compilation API and sessions](https://docs.shader-slang.org/en/latest/compilation-api.html).

### Benchmark and acceptance

`tools/shader-bench/macro_toggle.py` measures macro reloads on a copy of an existing
shader package. Supply `--source` (the package directory), package-relative
`--shader`, `--macro`, a new `--output`, the complete installed shader `--helper`
bundle, `--compiler`, and any required `--spirv-cross`/`--validator`. Use
`--worker-socket` for an already running private worker and `--python-path` to
compare another checkout's tooling. For example:

```sh
python tools/shader-bench/macro_toggle.py \
  --source /path/to/project/graphs/Main \
  --shader main_shaders/closest.slang --macro DEBUG_LIGHT_SOURCES \
  --helper /path/to/sdk/lib/cmake/Ludus/shaders \
  --compiler /path/to/slangc --spirv-cross /path/to/spirv-cross \
  --worker-socket /path/to/compiler.sock --output out/macro-toggle
```

Each sample starts a fresh CLI process and includes validation, shader building,
runtime cooking and atomic runtime publication. Fresh-variant samples alternate
the macro and add a unique harmless source comment to require compilation;
cached-variant samples alternate the exact two previously built sources. Raw
samples and medians are written to `report.json`. Worker startup, editor debounce
and GPU pipeline activation are excluded, so these times alone do not establish
save-to-present latency. The benchmark never edits its input package.

`tools/shader-bench/benchmark.py` measures real CLI builds without a device. Run
it once without `--worker` and once with `--worker /path/to/ludus-shader-worker`,
using different empty `--output` directories and the same pinned `--compiler`.
It writes raw JSON samples under the selected ignored output directory. The
native run starts one worker and retains it for all samples; compiler startup
is outside per-request times. Cold refers to an empty artifact cache, not flushed
OS caches. Both runs use a fresh Python CLI process per sample.

On October 18, 2026, macOS arm64, pinned Slang 2026.1.2, seven samples per case,
three static-profile programs and Metal/WGSL targets, the pre-implementation
baseline measured 1402.90 ms for an empty artifact cache and 735.72 ms for one
shader edit. Repeating both paths after implementation produced:

| Case | Existing CLI median | Persistent native median |
| --- | ---: | ---: |
| Empty artifact cache | 1595.25 ms | 888.27 ms |
| Cached artifacts | 399.29 ms | 390.52 ms |
| Single shader edit | 734.33 ms | 562.72 ms |
| Shared include edit | 741.80 ms | 601.58 ms |
| Invalid shader edit | 389.79 ms | 270.37 ms |

The final native run's one-time worker startup was 522.60 ms, measured
separately. An installed, relocated tools-only consumer also compiled WGSL using
only installed headers/libraries. ASan/UBSan passed the compiler and socket tests.

These small-fixture wall times do not establish large-project throughput or GPU
pipeline latency. Graph preparation still invokes Python validation helpers, and
the first worker has one compilation lane. Cache misses are currently sequential.

The native API tests cover deterministic output, source/include invalidation,
all three targets, closed inputs and diagnostics. The worker integration test
uses the real native client and compiler to cover cancellation, malformed and
abandoned connections, cached graph builds, changed shaders, compile failures,
occupied endpoints and worker exit. The dedicated `ludus_shader_reload_gpu` test
passes worker-produced generations through the native game loader, driver
pipeline preparation and real pixel readback; it checks changed pixels, failed
publication preservation, superseded reads and interface-mismatch preservation.
Before asynchronous driver preparation, the first local Metal run's
changed-generation read/preparation/activation took 65.3 ms, and its largest
delivery-service call, including initial driver preparation, took 251.3 ms.

Activation now explicitly queues native shader compilation, reflection checks and
graphics/compute pipeline creation on a dedicated preparation lane. The owner
thread consumes completions through normal RHI polling; it never waits for a
replacement's driver compilation. The old generation stays active until every
replacement pipeline is Ready and the latest accepted scene extraction is ready.
Superseding a candidate detaches it immediately; its native dependencies remain
retained until late completions can be retired safely. CPU interface mismatch,
queue exhaustion, allocation failure and native compile failure leave the active
view intact. RHI shutdown drains preparation before releasing device resources.
Browser backend policy is preserved; see the
[native RHI preparation contract](fullscreen-rendering.md#portable-raster-r1).

The strengthened Metal regression pauses actual pipeline work on its worker,
draws eight frames from the previous generation, supersedes that blocked
candidate, and then admits the successful replacement. It also corrupts a valid
MSL artifact to trigger a native asynchronous compiler failure and verifies the
active green image survives. In the first local run of that regression, the
largest delivery-service call took 0.371 ms, and replacement processing took
24.67 ms including deliberately paused frames and supersession. These are single
observations with different workloads, not percentile estimates or a comparable
end-to-end speedup against the earlier synchronous run. Owner-side file observation,
validation, allocation, completion collection and scene updates still have costs;
no universal frame-time bound is claimed. The test reports service/pipeline timing
separately from source compilation and refuses a skipped GPU case. Linux, browser
and physical-device qualification remain distinct from any local macOS result.

## Trace scene optical connections

The **Wave tracing — scene optical transport** template (`wave-tracing`) uses the
selected World's camera, geometry, lights, emissive meshes, textures and supported
materials. It samples truncated spectral surface paths, with coherent scalar
connections to every light at each path's wavelength
([spectral optical connections](#spectral-optical-connections)); directional lights and
the environment connect from a [virtual source plane](#distant-and-environment-emission). Glass reflection and refraction carry a connection on instead of ending
it ([relayed connections](#relayed-connections-through-glass)). `WT_BIDIRECTIONAL` `1` adds light subpaths
that connect to the camera subpaths ([bidirectional connections](#bidirectional-optical-connections)).
`WT_WAVE_SAMPLING` `1` draws next-event estimation's point on an emissive triangle from
the interference of the connection's coherent terms ([wave-aware light sampling](#wave-aware-light-sampling)).
`WT_POLARIZATION` `1` (the default) carries polarization along every path, with optional
polarizers at the camera and the lights ([polarimetric wave tracing](#polarimetric-wave-tracing)).
`WT_OPTICAL_CONNECTION` selects the connection
operator: `0` (the default) propagates a Gaussian mode through an angular-spectrum
lattice, `1` adds [UTD edge diffraction](#utd-edge-diffraction-connections) to the
straight ray, `2` adds
[Fraunhofer edge diffraction](#fraunhofer-edge-diffraction-connections), and `3`
adds UTD diffraction by [several edges in a row](#multiple-edge-diffraction) to `1`. Its CPU
oracle and GPU implementation estimate the same declared integral for each
operator; transport, shading and accumulation execute on the GPU when GPU compute
is selected.

The design adopts scene interaction regions and coherent field sums from Shlomi
Steinberg and Matt Pharr,
[Wave Tracing: Generalizing The Path Integral To Wave Optics](https://doi.org/10.1111/cgf.70322),
Computer Graphics Forum 45(2), e70322 (2026), Sections 3.1 and 4.2, the free-space
elliptical cone of Section 5.1 (Eq. 12), and its UTD-based and Fraunhofer edge-based
free-space diffraction from Section 5.2.2. Thank you to the
authors; to Shlomi Steinberg, Ravi Ramamoorthi, Benedikt Bitterli, Arshiya
Mollazainali, Eugene d'Eon and Matt Pharr,
[A Free-Space Diffraction BSDF](https://doi.org/10.1145/3658166), ACM Transactions on
Graphics 43(4), Article 113 (2024), for the edge-based formulation of Fraunhofer
diffraction; to Robert G.
Kouyoumjian and Prabhakar H. Pathak,
[A Uniform Geometrical Theory of Diffraction for an Edge in a Perfectly Conducting Surface](https://doi.org/10.1109/PROC.1974.9651),
Proceedings of the IEEE 62(11), 1448–1461 (1974), for the wedge coefficient and its
transition function; and to Umut Emre, Aryan Kanak and Shlomi Steinberg,
[High-Performance Elliptical Cone Tracing](https://doi.org/10.1111/cgf.70230),
Computer Graphics Forum 44(7), e70230 (2025), for the cone/triangle geometric
formulation. These implementations are original; no noncommercial reference
implementation code is incorporated.

```sh
ludus render-graph new graphs/Waves --template wave-tracing \
  --renderer-static --output offscreen --profiles metal
```

Choose `spirv` for Vulkan. The Renderer canvas template picker and **Add
configuration** menu create the same editable package; Graph settings are
available on the canvas and in Properties. Hardware ray tracing is not required.
The template uses the renderer's packed scene BVH, including geometry that a
beam's centre ray misses. It does not require a manually positioned screen or a
replacement light source.

- **Optical** renders surface emission and next-event lighting through the optical
  connection operator. `WT_SPECTRUM` `1` (the default) samples one wavelength per
  path over 380–780 nm and integrates the result against the camera's CIE 1931
  sensor, so diffraction separates colours. `WT_WAVELENGTH_NANOMETERS` (550 by
  default) is the optical wavelength of 550 nm light; each path scales it by its
  sampled wavelength. `WT_SPECTRUM` `0` evaluates `WT_WAVELENGTH_NANOMETERS` alone,
  and its scalar transmission multiplies the authored RGB light.
- **Geometric** traces matching surface paths and light proposals with ordinary
  binary visibility. At rough vertices both paths use next-event estimation for light
  endpoints (Optical also uses light vertices with `WT_BIDIRECTIONAL` `1`), and
  emitter/environment hits after a rough vertex are omitted to
  avoid inconsistent MIS weights when optical and geometric visibility differ.
  Emitter and environment hits after a glass event keep full weight, because no
  light sample reaches a delta direction. Optical weights the emitter by its relayed
  connection; Geometric weights it by one.
- **Transmission** shows the first receiver's sampled light-connection power,
  relative to the unobstructed Gaussian mode, at the path's wavelength, without
  tone mapping. It is zero
  without a contributing light sample. Diffraction can redistribute power above
  one locally. Linear capture data retains that range; RGBA8 presentation clips
  values above one.

`WT_PATH_VERTICES` defaults to three surface scattering vertices, with a maximum
of eight. Every vertex uses the current material's scattering model, including
normal maps, diffuse, rough conductor, coated diffuse and glass inputs. Finite point,
spot and mesh-light connections use the optical operator over the light-to-receiver
length. Directional lights and the environment use the same operators from a
[distant-source plane](#distant-and-environment-emission) beyond the scene, so an
outdoor scene lit by the sun or the sky also diffracts. Directional lights and the
environment source no [light subpaths](#bidirectional-optical-connections).

### Switch between RGB and wave rendering

In the World viewport, the **Render mode** menu offers **RGB** and **Wave** when
the active graph declares both modes. The selection renders the current World
with that graph's corresponding configuration. Graphs without this declaration
use their ordinary configuration menu.

The **Ray tracing with wave optics** template (`wave-ray-tracing` in the CLI)
provides both modes for the same camera, lights and materials:

- **RGB** uses straight-ray visibility and authored RGB light and material values.
- **Wave** evaluates each optical connection at `WT_WAVELENGTH_NANOMETERS`. The
  selected operator adds the fields for the connection before computing its
  power, which scales the authored RGB shading.

RGB and Wave are two modes of one graph, not two renderers. Both configurations
normally run the same passes and the same geometric ray traversal; they differ
only in what each ray carries: RGB radiance, or a wavelength and a complex
amplitude whose fields add before squaring. A common setup calls the same
Subgraph configuration from both and sets a different value for its transport
option in each node's `overrides` (see
[Expose finite choices on reusable nodes](#expose-finite-choices-on-reusable-nodes)).

To add the same control to an existing graph, choose its render modes in the
Renderer workspace. The graph needs at least two configurations in its root
graph file. If it has one, use **Configurations > Duplicate Configuration...**
to copy it, then change the copy's transport option.

- **Canvas:** open one of the root graph's configurations, right-click the canvas
  background or the configuration in the graph tree, and choose **Configurations
  > Use as RGB Mode** or **Use as Wave Mode**. If the other mode has no
  configuration yet, the **Render Modes** dialog opens with your choice made; pick
  the other configuration there. **Configurations > Render Modes...** chooses both
  at once, and **Clear Render Modes** removes them.
- **Properties:** with no node selected, the **Render modes** section offers an
  **RGB** and a **Wave** choice. The same controls appear in the canvas dialog.

Each change is one undoable edit, and **Save** publishes it. The World viewport's
**Render mode** menu updates as soon as both modes are set. Choosing **None**
for either mode clears both, because the declaration needs a pair. Choosing the
configuration the other mode already uses swaps the two. A half-chosen pair stays
in the controls, with a hint, until you pick the other configuration. When the
draft rejects a choice, for example because the configuration was deleted, the
dialog or Properties section shows the reason and the configurations you can
choose.

Configuration edits keep the declaration valid:

- **Delete Configuration** on a mapped configuration clears both modes in the
  same undoable edit, and the status line says so. Undo restores both.
- **Rename Configuration** on a mapped configuration updates the declaration in
  the same undoable edit, so the mode keeps its configuration under the new name.
- **Duplicate Configuration** leaves the modes on the original configurations;
  the copy is not mapped.
- **Duplicate Graph** keeps the declaration in the copy, where it names the
  copied configurations. It takes effect only if that copy becomes a root graph.

Render modes belong to the root graph. The actions are disabled, with the reason
in their tooltip, while a library graph file is open.

The Editor stores the choice as a `light_transport` object in the root
`.lurender.json`. Both names are required, must differ and must be configurations
of the same file; the CLI validator rejects anything else. The names below are
examples.

```json
"light_transport": {
  "rgb": "DirectLighting",
  "wave": "CoherentLighting"
}
```

Each configuration selects its transport. If you import a Wave Tracing
subgraph, its **Light transport** option offers `ShadeGeometricRgb` and
`ShadeSingleWavelengthWave` for those configurations. `ShadeWave` follows
`WT_SPECTRUM`. The editor prefixes imported program names to fit the destination
package.

### Write wave shading in a custom graph

Your own compute or ray-tracing graph can render RGB and Wave modes from one graph:
the same passes, the same ray generation and the same geometric traversal. Rays stay
rays in both modes, including primary hits, shadow and visibility rays and edge
sampling. The mode changes only what each path carries and how contributions combine:

- **RGB.** A path carries linear RGB radiance or throughput, and contributions add as
  powers.
- **Wave.** A path carries a wavelength, and each light connection carries a complex
  field whose phase advances with path length (`k = 2*pi/lambda`). Emission and
  material factors are evaluated at the wavelength. The connection's direct
  (geometric-optics) field and its edge-diffracted fields add as complex values
  before squaring, so they interfere and the shadow boundary is counted once. The
  power is then resolved to RGB.

Scene shaders reach these helpers through `scene_shader.slang`, which generated
wrappers include. LUSL programs include `scene_shader.luslh`. They are defined in
`wave_field.slang`, `wave_utd_edge.slang`, `wave_sampling.slang`,
`wave_polarization.slang` and `spectral_sensor.slang`, which the Editor's Shader API
panel lists.
[Wave-aware light sampling](#wave-aware-light-sampling) lists the light-point proposal's
helpers.

| Operation | Meaning |
| --- | --- |
| `MultiplyWaveField`, `DivideWaveField`, `MakeWavePhase` | Complex arithmetic on `float2` (real, imaginary) fields. Add and scale fields with `float2` arithmetic, and take a field's power with `dot(field, field)`. `MakeWavePhase(phase)` is `exp(i*phase)` |
| `ScaleWaveWavelengthWorld(designWavelengthWorld, nanometres)` | Optical wavelength in metres of light of the given vacuum wavelength, when `designWavelengthWorld` belongs to 550 nm light |
| `TryMakeUtdEdge(begin, end, firstOpposite, secondOpposite, faceCount, out edge)` | A `UtdEdge` from a mesh edge and the third corner of each triangle that has it: one face for a boundary edge (a half-plane), two for a shared edge (a wedge). Returns false for a zero-length edge, a degenerate triangle or another face count |
| `EvaluateUtdEdgeField(edge, source, receiver, wavelengthWorld)` | One edge's diffracted field for a point source, relative to the unobstructed field, and its diffraction point |
| `BeginWaveConnectionField(source, receiver, wavelengthWorld, isVisible)` / `BeginDistantWaveConnectionField(propagation, receiver, wavelengthWorld, isVisible)` | A connection holding its direct field: `(1, 0)` when the straight connection is visible, otherwise zero. The distant form takes a directional light's unit propagation direction |
| `AddUtdEdgeToWaveConnectionField(inout connection, edge)` | Add one edge's diffracted field. Returns whether the edge diffracts this connection |
| `GetWaveConnectionPower(connection)` | The squared magnitude of the field: the factor that multiplies the connection's unshadowed contribution |
| `EvaluateWaveFreeSpaceField(source, receiver, wavelengthWorld)` | `exp(-i*k*r)/r`, the unobstructed field of a unit point source: the reference that every relative field above is divided by |
| `SampleWavelengthNanometers`, `EvaluateUpliftedSpectrum`, `ConvertSpectralRadiance`, `EvaluateSensorSensitivity` | The [spectral camera](#spectral-optical-connections): a uniform wavelength draw, the spectral value of an authored RGB colour and the RGB estimate of a spectral radiance |
| `MakeWaveSensorPolarization(propagation, analyzerAxis, hasAnalyzer)` | A camera path's [polarization state](#polarimetric-wave-tracing): the measurement's Stokes covector for light travelling along `propagation`, through an ideal analyzer when `hasAnalyzer` |
| `ScatterWavePolarization(inout state, incident, normal, mueller, polarizingWeight)` | Scatter the state back through an event: rotate into its s/p frame, apply the normalized Mueller matrix with weight `polarizingWeight` and depolarize the rest |
| `MakeWaveConductorMueller(cosine, eta)`, `MakeWaveDielectricMueller(cosine, eta, isThin, isViewerInside, isReflected)` | Normalized Mueller matrices of Fresnel reflection by a complex index, and of solid and thin glass events |
| `ScatterStandardBsdfPolarization`, `ScatterDielectricPolarization` | The same for a `MaterialSample`'s rough event or glass event |
| `MeasureWaveUnpolarized(state)`, `MeasureWaveLinearPolarizer(state, axis)` | The measured fraction of natural light, or of light that left an ideal linear polarizer along `axis` |
| `ComputeWaveFresnelCoefficients`, `ApplyWaveFresnelMueller`, `RotateWaveStokes`, `ApplyWaveLinearPolarizer`, `ConvertWaveReflectanceToIndex` | Complex Fresnel coefficients `(f_ss, f_pp)`, Eq. (29)'s Mueller matrix, a Stokes frame rotation, an ideal polarizer's intensity and Gulbrandsen's index of a reflectance, shared with the `steinberg-physical-optics` template |

#### Fields, phases and wavelengths

Every field is relative to the unobstructed free-space field of the connection's
source at the receiver: `exp(-i*k*r)/r` for a point source at distance `r`, or the
plane wave's value for a distant source. In that normalization the direct field is
one or zero, and `EvaluateUtdEdgeField` returns the diffracted field `u_e(R)` of
[UTD edge diffraction](#utd-edge-diffraction-connections). Its phase is the delay of
the longer path `s' + s - r` through the diffraction point, with the `exp(-i*k*r)`
convention: a path `d` metres longer carries `MakeWavePhase(-2*pi*d/lambda)` relative
to the direct path. The connection's power relative to the unshadowed light is
therefore

```text
P = |V + sum over edges e of u_e(R)|^2
```

where `V` is the binary visibility of the straight connection. Multiply the
connection's ordinary unshadowed contribution by `P`: for example, the light sample's
incident coefficient times the BSDF and the receiver cosine, divided by the sample's
probabilities.

Written out for a point source `y`, a diffraction point `Q` and a receiver `x`, with
`s' = |Q - y|`, `s = |x - Q|` and `r = |x - y|`, the relative edge field is

```text
u_e(x) = E_d(x) / E_free(x),    E_free(x) = exp(-i*k*r) / r
       = (r / s') * D * A(s', s) * exp(-i*k*(s' + s - r))
A(s', s) = sqrt(s' / (s * (s' + s)))
```

`D` is the wedge coefficient (its incident terms) with distance parameter
`L = s*s'*sin^2(beta0)/(s + s')`. The coefficient's `1/sin(beta0)` cancels against
`sqrt(L)`, so the product reduces to `r/(s' + s)` times the coefficient's bracket:
the spreading factor of the formula in [UTD edge diffraction](#utd-edge-diffraction-connections). A light-tracing
(splat) estimator can store this relative value directly. It samples `Q` and a
diffracted direction on Keller's cone, traces to a landing point `x`, and adds
`EvaluateUtdEdgeField(edge, y, x, lambda).Field`, divided by its sampling densities,
to the texel of `x`. The landing point satisfies Keller's law for `Q` by
construction, so the helper's diffraction point equals the sampled one. A shade pass
then multiplies the unshadowed contribution by `|V + T|^2`, where `T` is the texel's
sum.

Relative fields from different source points have different references, so how they
combine is the caller's choice of source coherence:

- **Incoherent source.** Fields add only within one source point. Different source
  points, such as an area light's samples, add powers. The wave-tracing template and
  its CPU oracle assume this: they square each light sample's connection before
  adding.
- **Coherent source.** Fields add across source points. Convert each relative field
  to an absolute one with `MultiplyWaveField(relative, EvaluateWaveFreeSpaceField(y, x,
  lambda))`, multiply by the source's amplitude and phase at `y`, `exp(i*Phi0(y))`,
  and add. The power of the absolute sum is then an irradiance, not a factor on the
  unshadowed light. The wave-tracing template renders no coherent extended sources.

Wavelengths are lengths in the scene's world units (metres). The phases are exact
in binary32 only while the wavelength is a reasonable fraction of the geometry: a
physical 550 nm wavelength across a metre-scale scene loses the phase. Choose a
design wavelength in world units, as `WT_WAVELENGTH_NANOMETERS` does (5 mm in the
UTD checks below). The scalar wave equation is unchanged when every length and the
wavelength scale together, so a 5 mm design wavelength renders the diffraction of
the scene shrunk by `550 nm / 5 mm`.

#### Build edges from your mesh data

`UtdEdge` stores the edge segment and, for each face, the unit direction that lies
in the face and points away from the edge. Pass `TryMakeUtdEdge` the edge's two
corners and the third corner of each triangle that has the edge. The faces need no
winding or outward normal: the operator treats the angular sector between them that
holds the source as the exterior. Two coplanar faces form a flat edge, which never
diffracts. The engine's own connection operators treat triangles as sharing an edge
when their corner positions are bit-for-bit equal.

`AddUtdEdgeToWaveConnectionField` evaluates an unoccluded edge. It does not trace
the diffracted path from the source through the diffraction point to the receiver.
Test that path's visibility yourself when other geometry may block it, and add the
field only when it is clear.

#### Toggle RGB and Wave with a Graph setting

Write one shader source whose sampling and visibility code both modes share. Keep
the carried quantity behind a small set of functions: how a path starts, how an
authored RGB factor becomes the carried value, how a light connection combines, and
how the result becomes RGB. A Graph setting then chooses the mode, so the graph keeps
one configuration, one pipeline node and one entry function.

Declare the settings in the package's build manifest (`main.lushader.json`):

```json
"settings": [
  {
    "id": "UTD_LIGHT_TRANSPORT",
    "label": "Light transport: 0 RGB, 1 Wave",
    "type": "UInt32",
    "value": 0,
    "minimum": 0,
    "maximum": 1
  },
  {
    "id": "UTD_WAVELENGTH_NANOMETERS",
    "label": "Wave wavelength (nm)",
    "type": "Float32",
    "value": 550,
    "minimum": 380,
    "maximum": 780
  },
  {
    "id": "UTD_DESIGN_WAVELENGTH_WORLD",
    "label": "Optical wavelength of 550 nm light (m)",
    "type": "Float32",
    "value": 0.005,
    "minimum": 0.000001,
    "maximum": 1
  }
]
```

The build declares each setting as a constant at the top of every program in the
package, including the ray kernel that runs your ray-generation callback, so the
shader below reads `UTD_LIGHT_TRANSPORT` directly. The other graphs that share the
manifest see the same settings; only shaders that read them change.

```slang
// UTD_LIGHT_TRANSPORT, UTD_WAVELENGTH_NANOMETERS and UTD_DESIGN_WAVELENGTH_WORLD are
// Graph settings; the build declares them as constants before this source.
static const uint UTD_LIGHT_TRANSPORT_RGB = 0;
static const uint UTD_LIGHT_TRANSPORT_WAVE = 1;

/// What one camera path carries. Both modes trace the same rays; only these values and the
/// functions below differ.
struct UtdCarrier
{
    bool IsWave;
    float WavelengthNanometers;
    float WavelengthWorld;
};
UtdCarrier BeginUtdCarrier(bool isWave)
{
    UtdCarrier carrier = (UtdCarrier)0;
    carrier.IsWave = isWave;
    // A fixed wavelength; or draw one per path with SampleWavelengthNanometers.
    carrier.WavelengthNanometers = UTD_WAVELENGTH_NANOMETERS;
    carrier.WavelengthWorld = ScaleWaveWavelengthWorld(UTD_DESIGN_WAVELENGTH_WORLD, carrier.WavelengthNanometers);
    return carrier;
}
/// An authored RGB factor (emission, albedo, BSDF value) as the carried quantity: RGB as is,
/// or its spectral value at the path's wavelength in every channel.
float3 CarryUtdFactor(UtdCarrier carrier, float3 linearRgb)
{
    return carrier.IsWave == true ? float3(EvaluateUpliftedSpectrum(linearRgb, carrier.WavelengthNanometers))
                                  : linearRgb;
}
/// One light connection's power relative to its unshadowed power. RGB adds the direct
/// visibility and each edge's diffracted power; Wave adds the direct field and each edge's
/// field, then squares once.
float CombineUtdConnection(UtdCarrier carrier, float3 lightWorld, float3 receiverWorld, bool isVisible)
{
    WaveConnectionField connection =
        BeginWaveConnectionField(lightWorld, receiverWorld, carrier.WavelengthWorld, isVisible);
    float power = isVisible == true ? 1 : 0;
    for (uint index = 0; index < GetMeshEdgeCount(); ++index)
    {
        MeshEdge mesh = LoadMeshEdge(index); // Your graph's edge buffer.
        UtdEdge edge;
        if (TryMakeUtdEdge(mesh.BeginWorld,
                           mesh.EndWorld,
                           mesh.FirstOppositeWorld,
                           mesh.SecondOppositeWorld,
                           mesh.FaceCount,
                           edge) == false)
            continue;
        if (carrier.IsWave == true)
        {
            AddUtdEdgeToWaveConnectionField(connection, edge);
        }
        else
        {
            UtdEdgeField diffracted = EvaluateUtdEdgeField(edge, lightWorld, receiverWorld, carrier.WavelengthWorld);
            power += dot(diffracted.Field, diffracted.Field);
        }
    }
    return carrier.IsWave == true ? GetWaveConnectionPower(connection) : power;
}
/// The carried value as linear RGB.
float3 ResolveUtdCarrier(UtdCarrier carrier, float3 value)
{
    return carrier.IsWave == true ? ConvertSpectralRadiance(value.x, carrier.WavelengthNanometers) : value;
}
float3 ShadeUtd(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, bool isWave)
{
    UtdCarrier carrier = BeginUtdCarrier(isWave);
    // Shared by both modes: trace the camera ray, sample a light and test the straight
    // connection. lightWorld is Incident.PositionWorld of the light sample.
    ...
    float3 unshadowed =
        CarryUtdFactor(carrier, lightRgb) * CarryUtdFactor(carrier, bsdfRgb) * cosine / probability;
    return ResolveUtdCarrier(carrier,
                             unshadowed * CombineUtdConnection(carrier, lightWorld, hit.PositionWorld, isVisible));
}
float3 GenerateUtd(SceneContext scene, RayLaunch launch, inout RayQueryContext queries)
{
    return ShadeUtd(scene, launch, queries, UTD_LIGHT_TRANSPORT == UTD_LIGHT_TRANSPORT_WAVE);
}
```

`UTD_LIGHT_TRANSPORT` is a compile-time constant, so the compiler removes the other
mode's branches. The RGB branch above keeps an incoherent diffraction term. It counts
the shadow boundary twice: the binary visibility drops there, and the edge's power
adds a quarter of the unshadowed power on both sides. Return `power` without the edge
loop for plain geometric shadows.
`GetMeshEdgeCount`, `LoadMeshEdge` and `MeshEdge` stand for your graph's own edge
records. For a directional light, begin with `BeginDistantWaveConnectionField` and
the light's propagation direction (the negated direction towards the light).

To switch modes, change **Light transport** in **Graph settings** (Properties, or
right-click the canvas and choose **Edit Graph Settings...**), save, and rebuild, or
let Live Preview rebuild the saved graph. Settings are
[compile-time](#use-the-built-in-restir-di-template): each change rebuilds the
shaders and starts a new runtime generation, so accumulated samples restart.

Two other ways to select the mode trade the rebuild for a second configuration:

- **An option on the program.** Write `GenerateUtdRgb` and `GenerateUtdWave` entry
  functions, and declare an Enum option that targets the ray-generation program,
  for example `"target": "shaders.raygen.program"` with values
  `["UtdRaygenRgb", "UtdRaygenWave"]`. Options are build-time choices of a
  configuration or a Subgraph use ([Expose finite choices on reusable nodes](#expose-finite-choices-on-reusable-nodes)),
  so each mode is a configuration with its own `overrides`. They work on
  `RayTracingPipeline` ray-generation stages and on `ComputePipeline` programs.
- **The viewport's Render mode menu.** Map those two configurations with
  `light_transport` ([Switch between RGB and wave rendering](#switch-between-rgb-and-wave-rendering)).
  The package cooks both, so the menu switches without a rebuild. The
  wave-ray-tracing template composes its `transport.lurender.json` this way.

#### Resolve the wavelength to RGB

In Wave mode the path carries a spectral value at its wavelength.
`ConvertSpectralRadiance(value, lambda)` returns the camera sensor's linear RGB
response to it, scaled by the 400 nm range:

- **A sampled wavelength.** Draw `lambda = SampleWavelengthNanometers(u, 0)` from one
  of your random dimensions, and use
  `ScaleWaveWavelengthWorld(UTD_DESIGN_WAVELENGTH_WORLD, lambda)` as the connection's
  wavelength. The conversion is then an unbiased one-sample estimate. Its average over
  samples is the [spectral integral](#spectral-optical-connections), so white light
  separates into coloured fringes.
- **One fixed wavelength**, for example from a graph option. The image shows that
  spectral line in its own hue: one term of the spectral integral, not an estimate of
  the full-colour image. A white surface under white light renders in the line's
  colour.

The wave-ray-tracing template's `ShadeSingleWavelengthWave` (`WT_SPECTRUM` `0`) takes
a third choice: it keeps the authored RGB factors and multiplies the RGB
contribution by the connection power at one wavelength. Diffraction then does not
separate colours.

The UTD field keeps the incident shadow-boundary terms of Kouyoumjian and Pathak's
wedge coefficient. Each edge acts as an absorbing (Kirchhoff) edge, and corner
diffraction at edge endpoints is omitted. `AddUtdEdgeToWaveConnectionField` adds
single diffraction by each edge. Diffraction by several edges in a row needs the
engine's [multiple edge diffraction](#multiple-edge-diffraction) operator.
Thank you to Robert G. Kouyoumjian and Prabhakar H. Pathak,
[A Uniform Geometrical Theory of Diffraction for an Edge in a Perfectly Conducting Surface](https://doi.org/10.1109/PROC.1974.9651),
Proceedings of the IEEE 62(11), 1448–1461 (1974), for the coefficient; to Joseph B.
Keller, [Geometrical Theory of Diffraction](https://doi.org/10.1364/JOSA.52.000116),
Journal of the Optical Society of America 52(2), 116–130 (1962), for the diffraction
point; and to Shlomi Steinberg and Matt Pharr,
[Wave Tracing: Generalizing The Path Integral To Wave Optics](https://doi.org/10.1111/cgf.70322),
Computer Graphics Forum 45(2), e70322 (2026), Section 5.2.2, for summing the
free-space and edge fields coherently. The spectral camera's sources are cited under
[spectral optical connections](#spectral-optical-connections).

Evidence, on an Apple M5 with Metal:

- `wave_edge_diffraction_tests.cpp` (`[wave-utd]`) checks the CPU twins:
  a knife-edge mesh triangle's connection power matches Fresnel–Kirchhoff diffraction,
  with one quarter of the power at the shadow boundary; a wedge gives the same field
  for either face order; flat, zero-length and degenerate edges are rejected or never
  diffract; the distant form equals the plane-wave field plus the direct term; and
  the free-space field has zero phase at whole wavelengths and inverse-square power.
- `wave_tracing_parity_tests.cpp` (`[wave-utd][wave-analytic]`) builds the edge on the
  GPU with `TryMakeUtdEdge` and sums the connection with `WaveConnectionField`. It
  matches Sommerfeld's half-plane and the conducting right-angle wedge within the
  `5e-4` GPU bound of the [analytic validation](#analytic-validation-of-the-utd-operator).
  The GPU's `EvaluateWaveFreeSpaceField` matches its CPU twin to within the binary32
  distance error times `2*pi*r/lambda`. The phase of an absolute field degrades with the
  number of wavelengths; relative fields take theirs from path differences and keep it.
  The `[wave-spectral]` case checks `ScaleWaveWavelengthWorld` against its CPU twin.
- `test_render_graph_ray.py` checks that a Graph setting reaches the ray kernel that
  runs a ray-generation callback, ahead of the callbacks, and that a new value builds
  a different kernel. It also checks that an option on a ray-generation program
  selects each configuration's callbacks, and that the package cooks both sets.

### Polarimetric wave tracing

`WT_POLARIZATION` `1` (the default) carries polarization along every path of the
`wave-tracing` template, as Section 3 of Steinberg and Pharr's Wave Tracing does for
its fields. A reference capture selects the same transport with
`ReferenceOpticalPolarization::Polarimetric` (issue #2282). `WT_POLARIZATION` `0`
and `ReferenceOpticalPolarization::Scalar` keep the intensity transport described in
the rest of this section. Both settings, and the polarizers below, are Graph settings
that recompile the graph.

| Graph setting | Reference capture field | Meaning |
| --- | --- | --- |
| `WT_POLARIZATION` | `OpticalPolarization` | `0` scalar intensity, `1` polarimetric Stokes transport |
| `WT_CAMERA_POLARIZER` | `HasOpticalAnalyzer` | Put an ideal linear analyzer in front of the camera |
| `WT_CAMERA_POLARIZER_DEGREES` | `OpticalAnalyzerAxisWorld` | Analyzer axis: degrees from the image's right towards its up, or a world axis |
| `WT_LIGHT_POLARIZER` | `HasOpticalLightPolarizer` | Put an ideal linear polarizer in front of every light |
| `WT_LIGHT_POLARIZER_DEGREES` | `OpticalLightPolarizerAxisWorld` | Light polarizer axis: degrees from world +X towards +Y, or a world axis |

A reference capture rejects a polarizer without `Polarimetric`, `Polarimetric`
without an optical wavelength, and an axis that is zero or not finite.

#### Representation

Light is described by Stokes vectors `S = (S0, S1, S2, S3)` and scattering by Mueller
matrices, as in the
[`steinberg-physical-optics` template](#render-practical-physical-optics), whose
conventions these are. A camera path does not carry a Stokes vector: it starts at
the sensor, where the light it will meet is not yet known. It carries the sensor's
**adjoint Stokes covector** `c` instead. The measured intensity of light `S`
arriving along the path is `c·S`, and an event with Mueller matrix `M` turns the
covector into `M^T c`, so the path keeps four numbers rather than a product of
matrices. Each light's natural, unpolarized emission `L (1, 0, 0, 0)` then gives the
measurement `c0 L`. The covector, its frame and its propagation direction are
`WavePolarization` in the engine helper `wave_polarization.slang`; the CPU oracle
uses the binary32 twin `wave_polarization.cpp` with the same operation order.

The classical throughput of a path keeps the unpolarized value of every event. The
Mueller matrices are normalized so that their `m00` is one, and the covector supplies
only the polarization-dependent factor. A path whose events do not polarize light,
and a path with one event seen by an unpolarized sensor, therefore measure what the
scalar transport measures.

#### Frames and the rotation between vertices

A covector is expressed in the frame `(x, y, P)`, where `P` is the direction in which
the measured light travels and `y = P × x`. At each scattering event of a path:

1. The **plane of incidence** contains the incident light direction `i` and the
   event's normal `n` (the half vector of a rough lobe, the oriented shading normal of
   glass). Its normal is `s = normalize(i × n)`. At normal incidence, where `i × n`
   vanishes, the event uses `i × P`, and for exact backscatter the frame's current
   `y`; any `s` across the normal gives the same Mueller matrix there.
2. The covector **rotates** into the outgoing s/p frame, `x = p = s × P`, `y = s`.
   The angle `phi` from the current `x` to `p` enters only as `cos 2phi = px^2 - py^2`
   and `sin 2phi = 2 px py`, where `(px, py)` are `p`'s components in the current
   frame, so no inverse trigonometric function is evaluated.
3. The event's Mueller matrix applies, and the frame becomes the incident light's
   s/p frame, `x = s × i`, `y = s`, `P = i`.

`x` is the p axis, as in the `steinberg-physical-optics` template: `S1 > 0` is light
polarized in the plane of incidence.

#### Mueller matrices of the events

Every event's matrix has the form `[[a, b, 0, 0], [b, a, 0, 0], [0, 0, c, d],
[0, 0, -d, c]]` of an isotropic interface in its s/p frame, normalized by `a`.

- **Fresnel reflection** uses Eq. (29) of Steinberg, Sen and Yan's
  [Towards Practical Physical-Optics Rendering](https://doi.org/10.1145/3528223.3530119),
  ACM Transactions on Graphics 41(4), Article 132 (2022), as the
  `steinberg-physical-optics` template does:
  `a = (|f_pp|^2 + |f_ss|^2)/2`, `b = (|f_pp|^2 - |f_ss|^2)/2` and
  `c + i d = f_ss conj(f_pp)`, with the complex amplitude coefficients
  `f_ss = (cos_i - eta cos_t)/(cos_i + eta cos_t)` and
  `f_pp = (eta cos_i - cos_t)/(eta cos_i + cos_t)`. `cos_t` is the principal square
  root of `1 - sin_i^2/eta^2` with a nonnegative real part, so total internal
  reflection and conductors take the decaying branch.
- **Solid glass** (`Dielectric`) reflects with the Fresnel matrix of its relative
  index, inverted inside the glass, and transmits with
  `((T_s + T_p)/2, (T_p - T_s)/2, sqrt(T_s T_p), 0)`.
- **Thin glass** (`ThinDielectric`) sums its incoherent internal reflections per
  polarization: `2R/(1 + R)` reflects and `(1 - R)/(1 + R)` transmits. Its cross term
  is `f_ss conj(f_pp) [1 + T_s T_p/(1 - R_s R_p)]` for reflection and
  `T_s T_p/(1 - R_s R_p)` for transmission.
- **Rough events** are a mix. The single-scattering GGX lobe's share `w` of the
  event's value has the Fresnel matrix at its half vector; the rest (diffuse and
  multiple-scattering compensation) is an ideal depolarizer:
  `M = w M_Fresnel + (1 - w) diag(1, 0, 0, 0)`. Conductor lobes use the channel means
  of their `Eta` and `K`. Metallic-roughness and anisotropic-metal lobes use the
  index of the channel mean of their normal reflectance (the base color for
  anisotropic metal, `0.04 (1 - Metallic) + BaseColor Metallic` otherwise) through
  Ole Gulbrandsen's [artist-friendly metallic Fresnel](https://jcgt.org/published/0003/04/03/)
  with the edge tint equal to the reflectance, as the `steinberg-physical-optics`
  template does. Coated, project-BRDF, diffuse and closure-program events depolarize.

#### Sources and sensor

- **Lights** emit natural, unpolarized light. With `WT_LIGHT_POLARIZER` `1`, light
  leaves every light through an ideal linear polarizer whose axis is the setting's
  world axis projected across the light's direction: the measurement becomes
  `(c0 + c1 cos 2theta + c2 sin 2theta)/2`. A direction along the axis passes nothing.
- **The camera** measures the intensity, covector `(1, 0, 0, 0)`. With
  `WT_CAMERA_POLARIZER` `1`, an ideal linear analyzer at the setting's angle from the
  image's right towards its up measures `(1/2, 1/2, 0, 0)` in a frame whose `x` is
  the analyzer axis. A reference capture's analyzer is a world axis, projected
  across each camera ray.

#### Connection operators and polarization

The polarization factor multiplies a connection's scalar transmission. Each operator
treats polarization as follows:

- **Angular-spectrum lattice** (`0`) and **Fraunhofer edge diffraction** (`2`) remain
  scalar. In the paraxial approximation both transverse field components propagate
  with the same scalar kernel, so the connection keeps the polarization state that
  enters it. This approximation omits the vector coupling of order `theta^2` at the
  connection's diffraction angles `theta`. The polarization dependence of the
  diffracted edge field is also omitted: Steinberg et al.'s free-space diffraction
  BSDF is a scalar formulation.
- **UTD** (`1`) and **multiple-edge UTD** (`3`) treat every edge as an absorbing
  edge, whose coefficient is the mean of the soft and hard coefficients and is the
  same for both polarizations. The connection therefore multiplies the Stokes vector
  by `|u|^2` and leaves its polarization unchanged. A conducting wedge's different
  soft and hard coefficients are not modelled.
- **Relays through glass** apply each glass event's Mueller matrix to the camera
  path's covector. The coherent chain's field ratio is a scalar common to both
  polarizations, so a relayed emitter's measurement factors into
  `T_path * L_e * |u_chain|^2` times the covector's measurement of the light at the
  emitter.

Next-event estimation scatters a copy of the path's covector at the receiver towards
the light. A light vertex of a [bidirectional connection](#bidirectional-optical-connections)
scatters it at the receiver towards the vertex, then at the vertex towards its
light. [Wave-aware light sampling](#wave-aware-light-sampling) draws the light point
from the scalar interference proposal; the polarization factor is part of the
integrand, and the estimator divides by the proposal's exact density, so the
estimate stays unbiased.

#### Approximations and omissions

- One wavelength-independent index per rough lobe: the channel means of the RGB
  conductor data or of the normal reflectance. Spectral conductor data would remove
  this approximation.
- Smooth conductors are not delta events in Ludus: conductors are GGX lobes with an
  alpha floor, so a polished copper mirror scatters through the rough mix. The
  single-bounce copper control of issue #2282 (amplitude and relative phase of
  `r_p/r_s`, after Berger et al., IEEE CG&A 32(2)) waits for a smooth conducting
  interface; until then the helper's Fresnel coefficients are checked against it.
- Birefringent media, such as the retarder plate of Steinberg's EGSR 2019 control,
  are not modelled; every medium is isotropic.
- Circular polarizers, partially polarized or coherent sources and a sensor with a
  polarization-dependent response are not available.
- Subsurface scattering does not combine with optical captures; skin materials are
  rejected as before.

#### Evidence for polarimetric wave tracing

On an Apple M5 with Metal:

- `wave_polarization_tests.cpp` (`[wave-polarization]`, CPU) checks the helpers
  against binary64 references: Malus's law through two polarizers from 0 to 180
  degrees, Brewster's angle (the in-plane analyzer reads at most `2e-5` of the
  unpolarized reflection) and the s and p fractions at 10, 30, 70 and 85 degrees, a
  copper-like index's `|r_p/r_s|` and relative phase at 45 and 70 degrees, solid and
  thin glass, total internal reflection, the frame independence of a measurement
  over two events, Malus's law through a mirror at normal incidence (the frame
  fallbacks), and Gulbrandsen's index.
- `reference_compute_tests.cpp` renders the same controls with reference captures
  on the CPU oracle and the GPU: Malus's law at four analyzer angles and Brewster
  reflection by glass at Brewster's angle and at 30 degrees match the analytic
  fraction of the scalar capture within `2e-5` per pixel, and every capture without
  polarizers reproduces the scalar capture. Two raw-AOV cases through polarizers, one
  of them bidirectional with wave-aware light points and multiple-edge UTD, match the
  CPU oracle within the existing per-pixel bounds, and the LUSL kernel commits the
  same bytes as its Slang original.
- The [wave-aware light sampling](#wave-aware-light-sampling) double slit, repeated
  with a glossy metal wall between a light polarizer and a diagonal analyzer, keeps
  the classical and wave-aware estimates within four standard errors of each other:
  differences of `-5.8e-5 ± 5.0e-4` on the CPU oracle and `8.0e-5 ± 1.8e-4` on the GPU,
  for an image mean of 0.117.
- `wave_scene_graph_tests.cpp` cooks the template between crossed polarizers: a
  diffuse receiver measures a quarter of the shipped cook's light at every pixel,
  and a polished metal seen at normal incidence keeps less than a tenth.
- The largest per-program SPIR-V kernel, multiple-edge UTD with bidirectional
  connections and wave-aware light points, grows from 1,586,868 to 1,689,632 bytes
  with `WT_POLARIZATION` `1`, within the 2 MiB limit.

### Declared scalar connection integral

For a finite light-to-surface connection of length `L`, wavelength `lambda` and
wavenumber `k = 2*pi/lambda`, the source mode is a circular Gaussian waist with
`Sigma = L/k`. Its free-space field, with the common axial phase omitted, is

```text
psi(x,y,z) = Sigma/(Sigma + i*z/k)
             * exp(-(x*x + y*y)/(2*(Sigma + i*z/k))).
```

The connection measures the field on the mean axis at `z=L`, divided by the
unobstructed analytic field. Its power is the squared magnitude of this ratio.
Distinct light/path samples add powers; open parts of one connection add complex
fields before squaring, preserving cross-opening interference.

An elliptical cone of Section 5.1's free-space form (Eq. 12) encloses the mode
over the connection. The mode's amplitude radius at depth `z` is
`w(z) = w0*sqrt(1 + (z/L)^2)`, with waist `w0 = sqrt(Sigma)` (the Rayleigh range
is `L`). The cone's footprint and opening angle are declared from it:

```text
radius(z) = 3*w0 + z*tan(alpha),    tan(alpha) = 3*w0/L = 3/(k*w0)
w0        = sqrt(L*lambda/(2*pi))
```

The footprint is three amplitude radii of the waist, and the opening slope is three
times the mode's far-field divergence `1/(k*w0)`, the diffraction-limited spread of
that waist. Because `sqrt(1 + t*t) <= 1 + t`, the cone holds three amplitude radii
at every depth, where the mode's amplitude is at most `exp(-4.5)` (about 1.1%) of
its axis value. The footprint grows from `3*w0` at the light to `6*w0` at the
receiver, so it scales with `sqrt(lambda*L)` and its slope with
`sqrt(lambda/L)`; each path's wavelength sets both
([spectral connections](#spectral-optical-connections)). The cone is circular for
a straight connection, because the scalar mode is circular, and its major axis is the
connection's transverse frame. A [relay](#relayed-connections-through-glass) continues the cone
across each glass event; oblique refraction makes it an elliptical cone whose
axes turn from leg to leg ([astigmatic relays](#astigmatic-relays)). The profile previously used a cylinder of radius
`3*sqrt(2)*w0`: it was wider than the cone over the first 41% of the connection
and narrower beyond. The staircase2 and glass-sphere CPU/GPU differences quoted
in the evidence below were measured with that cylinder. Their tests pass with the
cone, within the same bounds.

BVH traversal of the cone (Emre, Kanak and Steinberg's cone/triangle formulation)
finds the nearest axial intersection, then gathers every intersecting triangle in a
frustum of depth twice the cone's radius at that intersection. Probes from the
receiver end use a cylinder of the cone's receiver radius, which encloses the
narrowing cone. Distances have working-precision axial padding
so a second gather cannot lose the triangle that established the nearest hit.
Each region projects its triangle union along propagation onto its midpoint
plane. Coverage is evaluated directly in transverse coordinates, avoiding
reconstruction of tiny samples in large world coordinates; fixed-mip texture and vertex alpha determine coverage. Successive masks
multiply the complex field, with propagation between them.

The propagation lattice has 16 by 16 complex samples over a half-width of
`3*sqrt(2)*w0`, three amplitude radii of the mode where it is widest (at the
receiver), with four coverage samples per cell. The window is narrower than the
cone near the receiver; geometry outside it is not sampled. Separable FFTs apply the
paraxial angular-spectrum transfer function
`exp(-i*pi*lambda*dz*(fx*fx + fy*fy))`. The finite periodic window and spatial
sampling are part of the declared approximation. More camera samples do not
refine this lattice. Very fine apertures and near-grazing geometry need independent
spatial convergence studies before making quantitative optical claims.

Ballistic escape starts at the larger of two wavelengths and eight binary32
epsilons times the connection's world-coordinate scale. It grows by four up to
65536 wavelengths (or the initial rounding guard, if larger), checking the
centre-ray segment while seeking a clear, finite-thickness beam probe. The probe
thickness is the initial rounding guard, avoiding numerically degenerate
zero-thickness intersections. Both offset endpoints are retained explicitly. Escape is applied at the source,
receiver and after interactions to
avoid repeated self-intersections. At the escape cap this scalar profile retains
a ballistic connection through the remaining interval; it does not simulate
near-wall guided modes. The optical kernel requires positive finite distances,
unit directions and `lambda/L <= 1/32`. Invalid inputs and exhaustion of the
256-triangle region or 64-region connection limit reject the contribution
with an actionable diagnostic, preserving the last accepted image.

This is a scene-capable **scalar paraxial connection profile**, with classical
scattering of uplifted spectra at rough surfaces and coherent relays through glass.
[Polarimetric wave tracing](#polarimetric-wave-tracing) adds Stokes transport through
the surface events and keeps this scalar connection for both polarizations. It is not
the paper's full bidirectional cone path tracer: UTD corner diffraction,
interference-aware material-direction rejection sampling, diffraction by the edges of
glass and mirrors, polarization-dependent edge diffraction and absorbing glass are not
implemented here. The [UTD](#utd-edge-diffraction-connections) and
[Fraunhofer](#fraunhofer-edge-diffraction-connections) connections cover single
edge diffraction.

### Qualify the angular-spectrum FFT

The renderer's `[wave-fft]` fixtures use a binary64 direct DFT on the admitted
16 by 16 periodic lattice. The array is row-major, with x changing within each
row and y between rows. The axis spacing is `2*halfWidth/16`, and the period
is `2*halfWidth`. For an aperture the spatial origin is at sample `(8,8)`.
Unshifted frequency bins on each axis are `0…8, -7…-1`, in units of one over
the period. The forward exponent is `-2*pi*i*(kx*x+ky*y)/16`. The inverse
reverses the sign and divides by 256. The test sums those definitions and uses
the same unit-modulus paraxial transfer function as the production propagator.

The tests compare the actual CPU and device-computed forward spectra and
propagated fields for an off-centre impulse, a constant, modes on both axes
(including bin 7), an asymmetric field and coherent superpositions. A
forward-spectrum check exposes sign and indexing errors even when the
propagation operator is invariant under simultaneous reversal of the forward
and inverse signs. The fixtures also check zero distance, distances 0.375 m
then 0.625 m against 1 m, and power conservation. Each backend receives the
same representable binary32 inputs.

For each component, the propagated-field error budget is `A*S + R*abs(ref)`,
where `S` is the peak input amplitude. `(A,R)` is `(2e-13,2e-13)` for binary64
CPU FFT and `(4e-6,8e-6)` for binary32 GPU FFT. Forward spectra scale the
absolute budget and phase floor by 256 for the unnormalized transform. Below
`0.001*S` the fixtures use the absolute term and mark phase unresolved.
Above that floor they also check wrapped phase. One coherent input pair nearly
cancels at `(8,8)`, and a comparable pair adds constructively. A fixture-only
real residual of `5e-5*S` must exceed the near-null budget. The replay records
real, imaginary and power errors independently for each backend.

The asymmetric screen covers `x >= 0.047 m, y >= -0.071 m` within its
finite rectangular bounds at `z=2 m`. The straight connection travels 4 m at
wavelength 1/64 m. The independent control evaluates the Gaussian at the
declared interaction midpoint, classifies the four subcell samples against
the rectangle and propagates the masked grid by direct DFT. At the receiver the
normalized field is approximately `0.78368455 - 0.10882391i`, with power
`0.62600412`. CPU and GPU scene-query tests compare their raw complex result
and power with this control. Their agreement qualifies the numerical transform
for this discrete mask and periodic model. Window truncation, cell coverage,
spatial aliasing and the paraxial approximation require their own
convergence and physical-model studies. The existing Gaussian and diffraction
tests cover independent physical controls.

On macOS, the **Metal Editor reference capture resolves the optical FFT aperture
and its replacement** test runs the same authored test graph as the detached
`tests/sdk_consumer/wave_fft` CMake project. The SDK project builds and loads its
own cooked graph through `find_package(Ludus)`. One sample stores the encoded
real and imaginary components and unencoded power in the linear Accumulate
buffer. Both captures compare against the direct DFT and repeat with the screen
translated away from the connection, where field and power are exactly one.
An out-of-profile wavelength exercises the capture failure; the SDK checks the
latched optical connection reason. The device executes the scene queries,
propagation and accumulation. Reading the buffer back occurs during validation
and is outside the runtime propagation cost.

Set `LUDUS_WAVE_FFT_EDITOR_EVIDENCE` to an existing directory to save the named
Editor captures. Run the **GPU optical FFT matches the independent binary64
DFT** case with `LUDUS_WAVE_FFT_REPLAY` set to a fresh CSV path, then generate
the offline diagnostic image and numeric report.

```bash
python3 tests/sdk_consumer/wave_fft/replay.py fields.csv phase.svg errors.json
```

The diagnostic uses cyclic hue for phase and a common amplitude scale across
panels. Unresolved cells are gray. The script checks the wrapped differences
at sample `(1,0)` after deliberate phase-sign reversal and transposition of
the single mode. Both edits retain the power while changing the phase. The
numeric checks determine acceptance.

![Native Metal and CPU FFT phase replay with direct DFT and injected faults](images/optical-fft-phase-replay.svg)

On Apple M5 Metal (macOS 26.6, Clang 23.1.3), the direct near-null amplitude was about
`1.13e-9`, below the `1.12e-3` phase floor. The signed component and power
errors below use the direct DFT as the reference.

| Receiver control | Backend | Real error | Imaginary error | Power error |
| --- | --- | ---: | ---: | ---: |
| Near null | CPU | -2.28e-17 | -9.45e-17 | +1.53e-25 |
| Near null | Metal | +6.56e-9 | -2.22e-9 | +3.78e-17 |
| Constructive | CPU | -2.08e-17 | -9.37e-17 | +3.31e-19 |
| Constructive | Metal | +2.51e-9 | -1.45e-9 | -6.30e-12 |

The phase faults measured `-0.6872234 rad` for sign reversal and
`-2.7488936 rad` for the axis swap at `(1,0)`. The Metal aperture result
differed from the direct DFT by `(-1.77e-7, +2.18e-7)` in the complex field
and `-3.14e-7` in power. The detached Metal capture reproduced that field
to the capture's tolerance using installed SDK revision `38be182fb`.
The displaced screen gave `(1,0)` and power
`1`. The qualification dispatch readbacks took about 11 ms for the grid suite
and 18 ms for the aperture on this run, including host polling and copy.

The Fourier transform and transfer pipeline follow the terminology of
[Moreland and Angel, *The FFT on a GPU*, §§2–4](https://www.kennethmoreland.com/fftgpu/fftgpu.pdf).
The near-null checks draw on
[Darulova and Kuncak, *Trustworthy Numerical Computation in Scala*, §§1–2](https://lara.epfl.ch/~kuncak/papers/DarulovaKuncak11TrustworthyNumericalComputationinScala.pdf).
The diagnostic uses phase coloring from
[Poelke and Polthier, *Domain Coloring of Complex Functions*, §3](https://www.mi.fu-berlin.de/en/math/groups/ag-geom/publications/db/ieee_article_old_low_v3_1.pdf).

### UTD edge diffraction connections

Set `WT_OPTICAL_CONNECTION` to `1` to replace the angular-spectrum lattice with the paper's
UTD-based free-space diffraction (Section 5.2.2). A finite light connection from
source `S` to receiver `R`, of length `r`, then has the field, relative to the
unobstructed free-space field `exp(-i*k*r)/r`,

```text
u(R) = U_ballistic + sum over diffracting edges e of u_e(R)
u_e(R) = -exp(-i*pi/4) * r / (s' + s) * [c+ G(k*L*a+) + c- G(k*L*a-)] / (2*n*sqrt(2*pi))
         * exp(-i*k*(s' + s - r))
```

`U_ballistic` is one when the straight segment is clear and zero when it is
blocked, using the same fixed-mip coverage as ordinary visibility. Each edge
contributes at its diffraction point `Q`, where incident and diffracted rays make
equal angles with the edge (Keller's law), with `s' = |Q - S|` and `s = |R - Q|`.
The bracket is the incident shadow-boundary half of Kouyoumjian and Pathak's wedge
coefficient for exterior wedge angle `n*pi`, with their distance parameter
`L = s*s'*sin^2(beta0)/(s + s')`. `G(X) = F(X)/sqrt(X)` is their transition
function divided by `sqrt(X)`. Each `c` is `cot((pi ± beta)/(2n))*sqrt(a)`, which
stays finite at the shadow boundary, so the edge supplies exactly minus half the
ballistic field there. The total is continuous, and the power is one quarter on
the boundary of a straight edge. Distinct light samples add powers; the edges of
one connection add fields before squaring, so slit and aperture fringes interfere.

The operator treats every opaque edge as an absorbing (Kirchhoff) edge. Ludus
surfaces scatter through their classical BSDFs, so there is no coherent reflected
field for the coefficient's reflection-boundary terms to complete. Both
polarizations then share the same coefficient, and near the shadow boundary the
result reduces to Fresnel knife-edge diffraction. Edges are admitted per
connection:

- Edges come from the triangles that the connection's envelope cone gathers in
  each interaction region. That is the same cone as the lattice operator's. A
  diffraction point must lie inside its region and inside the cone at the point's
  own depth. Diffraction from farther edges is omitted. Near the light the cone is
  narrower than the earlier cylinder (`3*w0` against `4.24*w0` at the light), so
  edges between those radii there no longer diffract. Near the receiver it is wider
  and admits edges up to `6*w0` off the axis.
- Triangles share an edge when their corner positions are bit-for-bit equal. One
  face makes a thin half-plane (`n = 2`), and two faces make a wedge whose exterior
  is the angular sector holding the source. An edge with three or more faces is not
  diffracted. Faces that are transparent at the diffraction point do not bound the
  edge.
- The receiver must lie in the same exterior. The edge must be a silhouette seen
  from the source or the receiver, with exactly one face front-facing. Flat edges
  between coplanar triangles and concave edges therefore never diffract.
- The diffraction point must lie strictly inside the edge segment. Diffraction by
  edge endpoints (corner diffraction) is omitted.
- The incident ray `S` to `Q` and the diffracted ray `Q` to `R` must both be clear,
  ignoring the edge's own faces.
- With `WT_OPTICAL_CONNECTION` `1`, each connection takes at most one diffraction;
  `3` adds chains of edges in successive regions
  ([multiple edge diffraction](#multiple-edge-diffraction)). Edges inside the
  endpoints' escape distances, or inside spans that the region walk skips past
  grazing geometry, do not diffract.

The GPU evaluates the same formula in binary32. The path difference `s' + s - r`
is computed from the unfolded geometry as `2*rho*rho'*(1 + cos(phi - phi'))/(s' + s + r)`,
so its relative error stays near binary32 precision. At visible wavelengths and
metre-scale distances from the shadow boundary, an absolute phase error of about
`k * 1e-7 m` remains. Fringes between several distant edges are therefore
qualified at the 5 mm design wavelength, and near the shadow boundary at 550 nm.
The same input admission, region capacity and propagation limits apply as for
the lattice operator.

Evidence for the UTD connection, on an Apple M5 with Metal:

- `wave_edge_diffraction_tests.cpp` (`[wave-cone]`) checks that the envelope cone's
  growth changes UTD connections measurably. At 5 mm over 1.5 m, a knife edge
  0.165 m off the axis, 80% of the way to the receiver, lies inside the cone
  (radius 0.187 m) and outside the earlier cylinder (0.147 m). It diffracts and
  changes the power by more than 0.02, matching the synthetic edge's UTD field
  within `1e-12`. An edge 0.135 m off the axis, 20% of the way, lies outside the
  cone (0.124 m) and inside the cylinder. Its connection is exactly the ballistic
  field, where the cylinder's would have differed by more than 0.02.
- `wave_edge_diffraction_tests.cpp` (`[wave-utd]`, CPU only) checks the transition
  function against an independent quadrature (within `1e-8`). It checks the knife
  edge against Fresnel–Kirchhoff diffraction: within 1.5% of the power from 3.5
  Fresnel units inside the shadow to 1.2 units into the lit side, and one quarter on
  the boundary. It checks a right-angle wedge for continuity and reciprocity across
  its shadow boundary, the admission rules, and the double-slit scene against the
  Fresnel–Kirchhoff two-slit pattern (within 0.01 of the unobstructed power, with
  25 mm fringes). It also checks a blocked diffracted ray.
- `wave_tracing_parity_tests.cpp` (`[wave-utd][parity]`) runs the production kernel
  on the GPU for the double slit and the wedge at 5 mm, and for a knife edge at
  550 nm. Its largest field-component differences from the float64 oracle are
  `2.3e-6` and `6.7e-5`; the test admits `5e-4`.
- The `[wave-utd]` raw-AOV case of `reference_compute_tests.cpp` meets the same CPU
  oracle and GPU compute bounds as the lattice operator's optical case.
- `wave_scene_graph_tests.cpp` cooks the template with `WT_OPTICAL_CONNECTION` `1` and
  renders the open, blocked and half-screen Worlds. On the half screen it checks
  transmission between 0.15 and 0.25 on the shadowed side and between 0.25 and 0.4
  on the lit side.
- On staircase2 (33,447 triangles, 64 × 32, 16 spp, 3 vertices, 550 nm), UTD CPU and
  GPU captures differ by RGB RMSE 0.0167. In the same build, the lattice operator
  differs by 0.0167. In both, one pixel takes a different surface-path branch in
  float32 (one closest query more on the CPU). Without that pixel the RMSE is
  0.00128 for UTD and 0.00110 for the lattice, with largest component differences
  of 0.032. The two operators' mean radiances differ by 0.006%.

#### Analytic validation of the UTD operator

The [diffraction reference scenes](../architecture/scene-source-format.md#diffraction-reference-scenes)
fix the geometry of these comparisons (issue #1612). The comparison itself is frozen
as follows:

- **Wavelength.** The scenes' 5 mm design wavelength. The knife-edge scene is also
  checked at 550 nm. Fields depend only on `k*rho` and the angles, so other
  wavelengths are the same comparisons at scaled distances.
- **Boundary conditions.** The faces are perfect conductors. The scalar operator keeps
  only the incident shadow-boundary terms, and these are the same for both
  polarizations. It therefore equals the mean of the soft (Dirichlet) and hard
  (Neumann) solutions. In that mean, the reflected geometric-optics waves and the
  reflection-boundary terms cancel exactly. Each reference is evaluated for both
  conductors, and the operator is compared with their mean.
- **Illumination.** A unit plane wave, or the fixtures' point source, with the field
  taken relative to the incident field at the receiver. For the knife edge, a
  directional light gives illumination matched to Sommerfeld's plane-wave solution.
  For the wedge, the fixture's source at (−0.5, 0, 0.5) m is used, with virtual
  receivers on an arc about the edge.
- **References.** All are original test code with no production code in common
  (`wave_diffraction_reference.h`):
  - Sommerfeld's exact half-plane solution, following Mielenz's 2003 comparison of
    half-plane theories (Appendix A).
  - Kouyoumjian and Pathak's conducting-wedge coefficient (Eq. 25), written in its
    four-cotangent textbook form and including the reflected waves.
  - The right-angle wedge's exact eigenfunction series (Macdonald's solution, as
    collected by Bowman, Senior and Uslenghi, Chapter 6). Bessel functions come from
    Schläfli's integral.
  - Fresnel integrals use the Simpson quadrature of `wave_fresnel_reference.h`.

Limitations:

- No coherent reflected field. The operator cannot reproduce either conductor on its
  own. On the reflection boundary, each conductor differs from the operator by half
  of its reflected wave (0.36 at the 0.5 m arc).
- Silhouette edges only. An edge diffracts only when the source or the receiver sees
  it as a silhouette. When both faces of a convex wedge are front-facing from both
  ends, the operator drops the smooth incident terms. For the right-angle wedge lit
  from 3π/4, with receivers between π/2 and π, these terms reach 0.021 of the field at
  10 wavelengths.
- Asymptotic accuracy. UTD is the high-frequency asymptote of the exact wedge
  solution. The difference falls roughly as `1/(k*rho)`.
- Reflection boundaries at the coefficient level. Receivers on the reflection
  boundary are checked against the edge field directly. Whole connections cannot
  reach them, because the connection envelope excludes edges far from the straight
  connection.

Evidence on an Apple M5 with Metal. `wave_edge_diffraction_tests.cpp`
(`[wave-analytic]`) holds the CPU oracle:

| Comparison | Reference | CPU oracle (binary64) | Bound |
| --- | --- | --- | --- |
| Half-plane, plane wave at normal, tilted and edge-oblique incidence; 24 receivers on a 10 λ circle | Sommerfeld (mean of soft and hard) | below 1e-10 | `1e-7` |
| Knife-edge scene, directional light, wall at z = −1 (±10 cm at 5 mm, ±2 mm at 550 nm) | Sommerfeld | 7e-10 | `1e-7` |
| Right-angle wedge, fixture point source, 40 receivers on a 0.5 m arc plus both boundaries | Kouyoumjian–Pathak mean | 6e-10 | `1e-7` |
| Reflection boundary (3π/4) and incident boundary (5π/4), ±1e-7 rad | continuity of soft, hard and operator fields | jumps 3.7e-5, 3.6e-5 and 1.5e-6 | `2e-4` |
| Right-angle wedge, plane wave, 36 receivers at 5, 10 and 20 λ | exact eigenfunction series | 4.3e-4, 2.1e-4, 9.7e-5 (decreasing) | `6e-4`, `3e-4`, `1.5e-4` |
| The series for n = 2 | Sommerfeld, soft and hard | 7.6e-9 | `1e-6` |
| Wedge lit on both faces (declared omission) | Kouyoumjian–Pathak mean | 0.021 | between 0.01 and 0.025 |
| Double slit near the axis (existing case) | Fresnel–Kirchhoff two-slit pattern | within 0.01 of the power | `0.01` |

The GPU path is checked by `wave_tracing_parity_tests.cpp` (`[wave-analytic][parity]`).
Its edge-field mode runs `EvaluateUtdIncidentEdgeField` on the GPU, and its scene
modes run whole UTD connections. Both GPU and CPU-oracle fields come from the same
binary32 inputs and are compared with the same references:

| GPU comparison (16 cases each) | Largest GPU difference | Bound |
| --- | --- | --- |
| Half-plane, normal plane wave, 10 λ circle (Sommerfeld) | 5.0e-7 | `5e-4` |
| Half-plane, plane wave oblique to the screen and edge (Sommerfeld) | 3.0e-7 | `5e-4` |
| Wedge point source on the 0.5 m arc, including ±1e-4 rad at both boundaries (Kouyoumjian–Pathak mean) | 3.2e-6 | `5e-4` |
| Wedge plane wave at 10 λ (Kouyoumjian–Pathak mean; exact series) | 8.7e-7 | `5e-4`; series `8e-4` |
| Knife-edge scene, directional light, 5 mm and 550 nm (Sommerfeld) | 1.7e-6 and 7.3e-5 | `5e-4` |
| Wedge scene, directional light across the incident boundary (Kouyoumjian–Pathak mean) | 1.3e-6 | `5e-4` |
| Double-slit scene, ±5 cm about the axis (Fresnel–Kirchhoff power; mirror symmetry) | 0.0046 power | `0.01`; symmetry `1e-4` |

The `5e-4` GPU bound is the operator's existing CPU-oracle parity budget for binary32
geometry and phases. In every case the CPU oracle meets the reference within `1e-7`.

### Multiple edge diffraction

Set `WT_OPTICAL_CONNECTION` to `3`, or `ReferenceOpticalConnection::UtdMultipleEdgeDiffraction`
for a reference capture, to diffract a connection at several edges in a row (issue #2579).
This is the case shown in the paper's Figure 3 (Section 5.1), where light diffracts over the
slits and then over the reflectors. The operator keeps every term of
[UTD edge diffraction](#utd-edge-diffraction-connections) and adds, coherently, the field of
every chain of two or three edges. Each edge of a chain lies in a later interaction region of
the same leg than the edge before it. This follows Section 4.2's chained region operators
(Eq. 9): an edge in region `j` joins the source, or the previous edge, to an edge in a later
region, or to the receiver. A receiver behind two screens, each of which blocks the other's
single-diffraction path, gets no field from operator `1`. It gets the double-diffraction
field from operator `3`.

```text
u(R) = u_UTD(R) + sum over chains (e_1, ..., e_m), m = 2 or 3, of u_chain(R)
u_chain(R) = (r / s_0) * [prod_j C_j + sum_j sigma_j] * prod_j 1/sqrt((1 + kappa1_j s_j)(1 + kappa2_j s_j))
             * exp(-i*k*(s_0 + s_1 + ... + s_m - r))
```

- **Diffraction points.** The points `Q_j` on the edges are found jointly. They are the
  stationary point of the path length `|Q_1 - S| + |Q_2 - Q_1| + ... + |R - Q_m|`, which
  is Keller's law at every edge. The path length is convex in the points' coordinates
  along their edge lines, so Newton's method converges from the points nearest the
  source-receiver line. The Hessian is tridiagonal. The method stops when a step moves
  every point by less than `LUDUS_WAVE_UTD_CHAIN_STEP_WAVELENGTHS` (1/16) wavelengths or
  the connection's coordinate roundoff, after at most
  `LUDUS_WAVE_UTD_CHAIN_NEWTON_STEPS` (16) steps. A chain that does not converge, or whose
  points fall outside their segments, contributes nothing.
- **Edge coefficients.** `C_j` is the operator's incident shadow-boundary coefficient
  for edge `j`, with `s_j` the distance from `Q_j` to the next point (or to `R`).
- **Incident wave at each edge.** Edge `j` sees the astigmatic wave that edge `j - 1`
  diffracts, or the spherical wave of the source. That wave has one caustic on the
  previous edge (curvature `1/s_{j-1}` across its Keller cone) and one at the previous
  incident caustic in the edge-fixed plane (curvature `kappa_e/(1 + kappa_e s_{j-1})`).
  Its principal curvatures are `kappa1_j` and `kappa2_j`, and `kappa_e` is its curvature in
  the plane that holds the incident ray and edge `j`. Kouyoumjian and Pathak's general
  distance parameter `L_j = s_j sin^2(beta_j)(1 + kappa_e s_j)/((1 + kappa1_j s_j)(1 + kappa2_j s_j))`
  then enters `C_j`, and their straight-edge spreading reduces to the last product above.
  Curvatures rather than radii keep a plane wave finite.
- **Slope diffraction.** The field that edge `j` diffracts varies across edge `j + 1`.
  Each adjacent pair therefore adds
  `sigma_j = -(s_j/(i*k)) (dC_j/d delta)(dC_{j+1}/d delta) * prod_{other} C`. Here `delta`
  displaces `Q_{j+1}` across the ray and the edge. This is the next term of the
  edge-endpoint expansion of the half-line integral at edge `j + 1`. The derivative of
  each incident term is analytic. Its cotangent factor takes a Taylor series within
  `LUDUS_WAVE_UTD_SLOPE_SERIES_LIMIT` (0.125 rad) of the shadow boundary, where the direct
  form cancels. Slope diffraction cuts the error against the double Fresnel integral
  from 2.6% to 0.23% in the two-screen double shadow.
- **Admission.** Every point must lie inside the envelope cone at its depth, with depths
  increasing along the chain. Every face that an edge needs must be covered at its point,
  as for single edges. Each edge must diffract its neighbours as an exterior silhouette,
  which rejects flat edges. The incident ray, the rays between points and the final ray
  must be clear. Each ray between two points is tested in two halves, so that each half
  ignores the faces of the edge it touches. Distant sources take a plane wave at the
  first edge, and relayed legs test their outer rays within the leg, as single edges do.

**Limits and failure.** At most `LUDUS_WAVE_UTD_MAX_CHAIN_EDGES` (3) edges diffract in a row.
The limit applies to each leg, which may hold at most `LUDUS_WAVE_UTD_CHAIN_CANDIDATES` (8)
candidate edges: manifold, not flat, and crossing the envelope within their region's slab.
An edge that continues through several regions counts once. A leg with more candidates,
or with candidates in more than three successive regions, fails with `CapacityExceeded`
(GPU `WaveQuery::Capacity`). Reference captures then record `OpticalRegionCapacity`, and
the template records `WaveCapacity`. Both messages name the repair: select single-edge UTD,
or narrow the beam by reducing the wavelength. No chain is truncated silently: a receiver
that needs more edges than the operator models is reported, not darkened. The single-edge
field stays exactly the one-edge case; a connection with one screen returns the operator-`1`
field bit for bit.

Declared departures:

- **Overlapping transition regions.** The cascade treats the wave that one edge diffracts
  as a ray field at the next edge. When the next edge lies in the previous edge's
  transition region, near the shadow boundary of the source's ray, the transition terms
  of the uniform multiple-edge solutions are omitted. Those solutions are J. B. Andersen,
  [UTD multiple-edge transition zone diffraction](https://doi.org/10.1109/8.596898), IEEE
  Transactions on Antennas and Propagation 45(7), 1093–1097 (1997), and C. Tzaras and
  S. R. Saunders,
  [An improved heuristic UTD solution for multiple-edge transition zone diffraction](https://doi.org/10.1109/8.982446),
  IEEE Transactions on Antennas and Propagation 49(12), 1678–1682 (2001).
  A fixture with the second edge 1 mm above that ray (Fresnel number 0.4) differs from
  the double Fresnel integral by up to 9.7%. A test freezes that error rather than
  fixing it.
- **Chains within one leg.** Within a glass relay, edges chain within one leg, and the
  legs still combine by single diffraction.
- **No same-region chains.** Edges that diffract into each other inside one region, such
  as the two edges of one slit, are not chained.
- **No corner diffraction.** Corner diffraction is omitted, as for single edges.

References: Steinberg and Pharr's Sections 4.2, 5.1 and 5.2.2. Kouyoumjian and Pathak (1974)
for the coefficient, its general distance parameter and the straight-edge caustic. Joseph B.
Keller, [Geometrical Theory of Diffraction](https://doi.org/10.1364/JOSA.52.000116), Journal of
the Optical Society of America 52(2), 116–130 (1962), for the generalized Fermat principle of
multiply diffracted rays. Lewis E. Vogler,
[An attenuation function for multiple knife-edge diffraction](https://doi.org/10.1029/RS017i006p01541),
Radio Science 17(6), 1541–1546 (1982), for the multiple knife-edge integral and its
evaluation on rotated contours, which the test reference uses. The implementation is
original.

Evidence on an Apple M5 with Metal. `wave_multiple_diffraction_tests.cpp`
(`[wave-utd-multiple]`, CPU oracle) compares chains with the paraxial n-fold Fresnel
integrals of `wave_knife_edge_reference.h`. That reference shares no code with the
operator. It integrates free coordinates analytically and evaluates the rest on contours
rotated by π/4 with Simpson quadrature, and it reduces to Fresnel's single edge within
`2e-5`. The fixtures use screens 1 m apart at 25 µm wavelength, with edge angles below
0.03 rad, so the paraxial reference is accurate well below the bounds:

| CPU comparison | Largest relative field error | Bound |
| --- | --- | --- |
| Two equal knife edges, receiver on the axis (single diffraction gives exactly 0; chain power 5e-5) | 0.0023 | `0.005` |
| Two-edge chain alone in the double shadow, edges at 12.5 and 20 mm, 4 receivers each | 0.023 | `0.035` |
| Two-screen scene, 37 receivers from the double shadow into the lit region, equal edges and a 2 mm/16 mm pair | 0.013 | `0.02` |
| Three screens (11, 15, 11 mm), receiver on the axis, triple Fresnel integral | 0.021 | `0.03` |
| Plane wave over two edges (rising 12.5 mm per metre) | 0.0089 | `0.015` |
| Second edge in the first edge's transition region (declared departure) | 0.097 | `0.12` |

Further CPU checks: the scene field equals the single-edge field plus the chain field
within `1e-12`. One screen reproduces operator `1` exactly. Four screens, or nine
candidate edges, report `CapacityExceeded`; the single-edge operator accepts both.

The GPU evaluates the same cascade in binary32: Newton solve, curvatures, coefficients,
slope terms, coverage and segment tests. Transport and accumulation stay on the GPU
(`AddUtdChainSequenceField` in `wave_edge_diffraction.slang`). The candidate table holds
each edge's face triangles and packed corners (three words per edge), and the edge is
rebuilt where it is used, so the per-thread table stays small. GPU evidence:

- `wave_tracing_parity_tests.cpp` (`[wave-utd-multiple][parity]`) runs whole connections
  on the GPU past two knife edges (0.15 m at 1 and 2 m) and three (0.13, 0.18 and 0.13 m)
  at the 5 mm design wavelength. Each sweep has 16 cases, from the double shadow into
  the lit region. Against the float64 oracle on the same binary32 inputs, the largest
  difference is `8.4e-6` relative to the field (`3.8e-6` absolute). The test admits
  `2e-3` relative plus `2e-6`, besides the operators' shared `5e-4` absolute bound. The
  relayed mirror and glass-slab sweeps also run the new operator, with one edge per leg.
- `reference_compute_tests.cpp` (`[wave-utd-multiple]`) checks the raw AOVs of a
  multiple-edge reference capture against the CPU oracle, with the same bounds as the
  single-edge UTD case.
- `wave_scene_graph_tests.cpp` cooks the template with `WT_OPTICAL_CONNECTION` `3`:
  - The open, blocked and half-screen Worlds meet the single-edge bounds.
  - Behind two half screens (edges 0.5 mm past the axis, at z = 2.6 and 1.8 m between
    the light at 3 m and the receiver at 1 m), the single-edge cook transmits exactly
    zero. The chained cook transmits `1.0e-3` to `3.0e-3` of the unobstructed power.
    The double Fresnel integral gives `6.8e-4` to `3.6e-3` over that receiver span
    and 380–780 nm; the test admits `5e-4` to `5e-3`.
  - Cooked with `WT_BIDIRECTIONAL` `1`, the double-shadow transmission matches the
    camera-subpath cook within `1e-6`, and the lit corner's bidirectional estimate agrees
    with the camera-subpath estimate within four standard errors, for a lamp and a
    directional light (`[wave-utd-multiple][wave-bidirectional]`).

**Kernel size.** `WT_OPTICAL_CONNECTION` `3` with `WT_BIDIRECTIONAL` `1` was not compiled
at first: its merged ray kernel exceeded the runtime package's 2 MiB artifact limit, and
out-of-line helpers made Metal graph kernels nondeterministic (PR #2460), so the
combination reported `WaveOperatorSettings`. The template now cooks
[one kernel per ray program](#link-one-kernel-per-ray-program), where that combination's
largest kernel fits, and it compiles and traces light subpaths with the chained operator
([issue 2283](https://github.com/The-Ludus-Project/Ludus/issues/2283)). Its current
per-program sizes are in that section. The merged ray kernel's sizes in bytes when the
operator was added (SPIR-V cooked from a scratch copy, since Linux cooks `spirv`; Metal
from the Mac cook), against origin/develop:

| Cook | SPIR-V (develop) | SPIR-V (this change) | Metal (develop) | Metal (this change) |
| --- | --- | --- | --- | --- |
| Default (`0`, lattice) | 1,309,180 | 1,309,544 | 819,491 | 819,633 |
| `1` (UTD) | 1,407,616 | 1,427,872 | 894,231 | 908,095 |
| `2` (Fraunhofer) | 1,367,752 | 1,368,164 | 866,008 | 866,197 |
| `3` (multiple-edge UTD) | — | 1,587,552 | — | 1,009,205 |
| `WT_BIDIRECTIONAL` `1` | 1,902,684 | 1,903,164 | 1,209,225 | 1,209,437 |
| `WT_BIDIRECTIONAL` `1`, `1` (UTD) | 2,039,328 | 2,066,304 | 1,311,099 | 1,329,402 |
| `WT_BIDIRECTIONAL` `1`, `2` (Fraunhofer) | 1,986,232 | 1,986,776 | 1,273,103 | 1,273,311 |
| `WT_BIDIRECTIONAL` `1`, `3` (then gated, reporting `WaveOperatorSettings`) | — | 1,487,472 | — | 941,815 |

The limit is 2,097,152 bytes. Ungated, the bidirectional multiple-edge cook exceeded it.
The UTD cook grows by about 20 KB, because the shared edge driver carries the candidate
bookkeeping. The largest shipped combination, bidirectional UTD, kept 30,848 bytes of
headroom in the merged kernel. The table records the merged kernels of that change;
[Link one kernel per ray program](#link-one-kernel-per-ray-program) gives the current
per-program sizes.

### Fraunhofer edge diffraction connections

Set `WT_OPTICAL_CONNECTION` to `2` to replace the angular-spectrum lattice with the
paper's Fraunhofer edge-based free-space diffraction (Section 5.2.2), which follows
Steinberg et al.'s free-space diffraction BSDF. The connection keeps the lattice
operator's Gaussian mode. For a receiver on the axis at `z = L`, a point at depth
`z` and transverse position `rho` couples through the kernel
`exp(-beta(z)*rho*rho/2)`, the mode at that depth followed by Fresnel propagation to
the receiver:

```text
beta(z) = 1/(Sigma + i*z/k) - i*k/(L - z)
u(R)    = U_ballistic + sum over boundary edges e of
          (1/(2*pi)) * integral along e of exp(-beta(z)*rho*rho/2) * dot(rho, m)/dot(rho, rho) ds
```

`U_ballistic` is the same binary straight-ray term as the UTD connection. The
obstacle is the union of the interaction region's triangles projected along the
connection axis, and `m` is the unit normal of a projected edge, pointing away from
the obstacle. For a thin screen at one depth, the divergence theorem makes this
exact: Kirchhoff's obstacle integral of the Gaussian kernel equals the ballistic
step plus this boundary-diffraction wave (the Maggi–Rubinowicz decomposition).
Each edge diffracts exactly half the ballistic field where it crosses the axis, so
the field is continuous across shadow boundaries. A straight knife edge gives one
quarter of the power on its boundary.

The edge integral is the paper's Fraunhofer edge-diffracted wave (Steinberg et al.,
Eqs. 22, 23, 26 and 27). Each edge is cut into segments. On each segment the kernel's
amplitude is linear between its ends and its phase is linear, the Fraunhofer
approximation. The segment then integrates in closed form to
`exp(i*phi_mid)*(mean*sinc(x) - i*change*(cos(x) - sinc(x))/(2*x))`, where `x` is
half the phase change along the segment. That closed form is multiplied by the exact
segment average of `dot(rho, m)/dot(rho, rho)`, the angle the segment subtends at
the axis divided by its length. Segments start at `0.2/sqrt(|beta|)` at the edge's
stationary point, its closest point to the axis. They lengthen by a tenth of their
distance from that point, with at most 160 segments on each side. Edges are clipped
to the envelope cone's radius at the edge's deeper end, its largest along the edge.

This connection departs from the BSDF paper in two ways:

- **Coherent sum instead of the clamped term.** The paper renders a clamped
  diffracted term (its Eqs. 28–30) that removes each edge wave's central lobe. A
  point-to-point connection always observes inside the beam's central lobe, so that
  term removes nearly all of the diffraction. In a prototype of the knife edge, at
  one Fresnel unit into the shadow, the clamped term carried 12% of the Kirchhoff
  power with 16 segments and 0.5% with 79. The connection instead adds the
  unclamped edge waves coherently to the ballistic term.
- **Exact segment weights.** The paper evaluates `dot(m, xi)/dot(xi, xi)` at a point
  of each edge. The connection uses the segment average instead, because the point
  value diverges as an edge approaches the axis.

Edges are admitted per connection:

- Triangles share an edge when their corner positions are bit-for-bit equal, and
  each shared edge is evaluated once. An edge with three or more faces is skipped.
- A segment bounds the obstacle when the edge's own faces cover exactly one side
  of it. Coverage is tested at the segment midpoint, with fixed-mip texture and
  vertex alpha. The open side must also be uncovered by every projected triangle
  in the region, sampled 1/64 of the segment length away (at least the
  connection's rounding guard). Interior and flat edges therefore cancel, and back
  faces bound the obstacle just as front faces do. Partly covered edges diffract
  only along their open parts. Polygon corners are included.
- Each point uses the kernel at its own depth. Edges with an end outside the
  connection, or inside the endpoints' escape distances, are skipped.
- Single diffraction. The source must see an edge's stationary point up to the
  region's near plane, and the receiver must see it past the far plane, ignoring the
  edge's faces. Otherwise the whole edge is dropped. Edges of different regions
  add coherently. One edge's wave is never diffracted by another edge.
- The screen is absorbing (Kirchhoff). Section 5.2.2 notes that Fraunhofer
  diffraction ignores wedge geometry and boundary conditions; use the UTD
  connection for wedges. Coincident edges of separate meshes that do not share
  corners may be counted twice. Alpha-tested holes inside a triangle are not edges.

The GPU evaluates the same segments in binary32. Edge-phase magnitudes stay near
`9*L/(L - z)` radians, so the phase error is roughly `1e-7` of that.
The same input admission, region capacity and propagation limits apply as for the
lattice operator. Too many segments report a propagation capacity failure.

Evidence for the Fraunhofer connection, on an Apple M5 with Metal:

- `wave_fraunhofer_diffraction_tests.cpp` (`[wave-fraunhofer]`, CPU only) compares
  the operator with the Kirchhoff area integral of the same Gaussian beam, evaluated
  by separable Simpson quadrature with no shared code. The cases are a knife-edge
  sweep across its shadow boundary (exactly one half on the boundary), five
  rectangles with corners (blocking and clearing the axis), and the knife-edge and
  double-slit screens as scene connections. The largest field-component difference
  is 0.0018; the test admits 0.003. A screen wound the other way agrees to `1e-12`.
  The test also checks the rejection of depths outside the connection and of an
  invalid beam.
- `wave_tracing_parity_tests.cpp` (`[wave-fraunhofer][parity]`) runs the production
  kernel on the GPU for the double slit and the wedge at 5 mm, and for a knife edge
  at 550 nm. Its largest field-component differences from the float64 oracle are
  `1.2e-7`, `1.0e-7` and `5.5e-8`; the test admits `5e-4`.
- The `[wave-fraunhofer]` raw-AOV case of `reference_compute_tests.cpp` meets the
  same CPU oracle and GPU compute bounds as the lattice operator's optical case.
- `wave_scene_graph_tests.cpp` cooks the template with `WT_OPTICAL_CONNECTION` `2`
  and renders the open, blocked and half-screen Worlds. On the half screen,
  transmission is 0.203 to 0.245 on the shadowed side and 0.255 to 0.305 on the lit
  side, inside the same bounds as the UTD case.
- On staircase2 (64 × 32, 16 spp, 3 vertices, 550 nm), the Fraunhofer CPU and GPU
  captures differ by RGB RMSE 0.0167, with the same float32 path-branch pixel as the
  other operators. Without that pixel the RMSE is 0.00125, with a largest component
  difference of 0.032. The mean radiance differs from the lattice operator's by
  0.008%.

### Relayed connections through glass

Steinberg and Pharr's region-to-region operator `T` (Section 4.2) generalizes the
BSDF, and Section 5.2 applies it at every interaction. Section 3 admits materials
whose scattering is specified in expectation by a statistically stationary process,
over a region large compared with its correlation length. A smooth Fresnel
interface carries the incident field on as reflected and transmitted fields. A rough
statistical surface scatters incoherently in expectation, and its classical BSDF is
that expectation, the point limit of `T`. The profile therefore admits two classes of
interaction:

- **Coherent relays.** Glass events, the delta reflection and transmission of the
  `Dielectric` and `ThinDielectric` models, relay a connection. These are the only
  delta lobes of the standard materials.
- **Incoherent scattering.** Diffuse, rough conductor, their Mix, metallic-roughness,
  coated diffuse (a thin layer), project BRDF and closure-program materials scatter
  through their classical BSDFs. Each one squares the field it receives, as before.

No light sample reaches a delta direction, so a path that leaves a rough vertex (or
the camera) through glass events reaches finite emitters only by hitting them. Such
a hit keeps full weight. Its field is the light's connection relayed back through
the glass events to that vertex, divided by the unobstructed field of the same chain:

```text
L_relayed = T_path * L_e * |u_chain|^2
```

`T_path` is the path's classical throughput, including each glass event's Fresnel
weight and the radiance scaling of refraction. `u_chain` is the field ratio that the
selected operator evaluates along the chain of straight legs. The legs run from the
emitter, through the glass events in reverse, to the receiver:

- Each leg of geometric length `l` in a medium of index `n` propagates paraxially as
  `l/n` in vacuum at the vacuum wavelength (its reduced length). One Gaussian mode
  with `Sigma = L/k` spans the chain, where `L` is the sum of the reduced lengths.
  So does its envelope cone, as a function of reduced depth. On a leg of index `n`
  the cone's radius grows by `tan(alpha)/n` per metre of geometric length, and the
  edge operators' virtual connection sees the same cone at apparent depth.
  Reflections and normal incidence keep transverse coordinates. Oblique refraction
  magnifies them anamorphically, which makes the mode astigmatic: see
  [astigmatic relays](#astigmatic-relays).
- The lattice carries its field across the legs. Its transverse frame is mirrored by
  each reflection, a Householder transform about the difference of the two
  directions that reverses the handedness, and rotated by each transmission. Each
  region is projected onto the midpoint of its slab in reduced depth, as the
  unfolded straight connection would project it.
- The edge operators evaluate each leg as the virtual straight connection that a
  paraxial observer in its medium sees. The source and receiver sit at apparent
  depths, `n` times their reduced distances along the leg, with wavenumber `n*k`.
  This connection has the reduced chain's Gaussian kernel. Each leg visits only its
  own interaction regions, and diffracted rays are tested for clearance only within
  their leg. Legs combine by single diffraction: the product of the legs' ballistic
  fields, plus each leg's diffracted field times the other legs' ballistic fields.
- A mirror reflection is an isometry, so a relay through it equals the straight
  connection to the light's mirror image.

A glass event infers the medium on each of its sides by the dielectric's own
convention. A solid dielectric fills the viewer's side when the viewer is behind its
front face, a reflection stays on that side and a transmission crosses it. A thin
dielectric has air on both sides. Legs shorter than twice the endpoint escape
propagate without interaction regions, because the camera path traced them clear.
Interfaces near the ends of a leg are escaped, as endpoint surfaces are.

The profile rejects the rest explicitly with `WaveInterface`
(`ReferenceFailure::OpticalInterface` in reference captures):

- a leg that two glass events infer differently, such as touching or nested glass of
  different indices;
- a chain of more than eight glass events (`LUDUS_WAVE_CONNECTION_LEGS` is nine).

The region, propagation and wavelength limits of the selected operator apply to the
whole chain, with its 64 regions shared by all legs. The relay has these
limitations:

- Coherence ends at every rough vertex. Its scattered field is not relayed further.
- Interfaces are locally planar and unbounded. The focusing of curved glass and
  diffraction by the edges of a glass pane are not modelled, so a pane's rim casts a
  ray-optical boundary.
- Other glass that a leg's envelope gathers obstructs like opaque geometry. Only the
  chain's own events transmit.
- Point and spot lights are not relayed through glass. Their delta positions cannot
  be hit, so light from them that is refracted or reflected by glass (caustics) is
  absent. Relays reach emissive meshes and the environment, whose
  [distant connection](#distant-and-environment-emission) starts beyond the last glass
  event.
- The interface coefficient's magnitude stays in the classical throughput, and its
  uniform phase cancels in `u_chain`. With `WT_POLARIZATION` `1` each glass event's
  [Mueller matrix](#polarimetric-wave-tracing) scatters the path's Stokes covector.
  Thin-film interference and the phase of a slab's internal reflections are not
  modelled.

Evidence for relayed connections, on an Apple M5 with Metal:

- `wave_relay_tests.cpp` (`[wave-relay]`, CPU only) checks the transported frames
  and the media inference, including the rejection of touching glass and of a
  chain that is too long. A mirror relay equals the straight connection to the
  light's mirror image within `1e-9`, for all three operators. The fixture is a slit
  whose two edges lie on opposite legs, and its power differs from the classical step
  by more than 0.02. Off-axis squares, one on each leg, check the lattice's mirrored
  handedness: the wrong handedness would change the power by more than 0.02.
  A UTD knife edge before the mirror matches Fresnel–Kirchhoff diffraction at the
  unfolded distance within 1.5% of the power. A knife edge before, inside and behind a
  2 m slab of index 1.5 equals the straight connection with the slab shortened to its
  reduced thickness. The bound is `1e-6` for the lattice and Fraunhofer, limited by
  binary32 scene depths, and `2e-3` for UTD, which evaluates exact geometry around
  its apparent-depth endpoints. Inside the glass, the edge operators' powers differ
  from a relay that ignores the index by more than 0.02. A UTD knife edge inside the
  glass matches Fresnel–Kirchhoff diffraction at reduced distances within 1.5%.
- `wave_tracing_parity_tests.cpp` (`[wave-relay][parity]`) runs the production chain
  kernels on the GPU for the mirror slit and the knife edge in glass, with all three
  operators and 16 shifted chains each. The largest field-component difference from
  the float64 oracle is `4e-6`; the test admits `5e-4`.
- `reference_compute_tests.cpp` (`[wave-relay]`) renders the glass-sphere scene at
  550 nm with each operator. The GPU compute raw radiance differs from the CPU oracle
  by RMSE `2.4e-8` (lattice), `4.8e-8` (UTD) and `8.6e-6` (Fraunhofer). The optical
  capture issues more visibility queries than the geometric one (10,285 against
  10,273), so relays are exercised, if sparsely.
- `wave_scene_graph_tests.cpp` (`[wave-relay]`) cooks the template with each operator
  and renders a lamp seen through a thin glass pane. The template previously omitted
  that emission. Unobstructed, the Optical and Geometric outputs agree within 1%. A
  half screen below the pane leaves the lit pixels 0 to 0.7 Fresnel units from its
  shadow boundary, at 0.33–0.46 (lattice), 0.38–0.66 (UTD) and 0.32–0.45 (Fraunhofer)
  of the Geometric output. The test admits 0.25 to 0.75. Classical scattering at the
  pane would give one.

### Astigmatic relays

Refraction at an oblique planar interface compresses or stretches a beam in its plane
of incidence. Paraxial matrix optics gives the magnification

```text
m = cos(theta_t) / cos(theta_i)
```

of transverse coordinates in that plane, and `1/m` of reduced angles. The
perpendicular (sagittal) plane is unchanged. Reflections and normal incidence have
`m = 1`. Successive planes of incidence can turn, so the beam becomes a general
astigmatic Gaussian beam: its footprint is an ellipse that grows, turns and shears.
The relay declares that mode for every operator, on the CPU oracle and the GPU,
including the template.

**The astigmatic mode.** Let `M` be the product of the interface magnifications
before a leg, mapping the first leg's transverse coordinates to the leg's carried
frame. In the first leg's coordinates the chain is free propagation over a matrix
reduced distance `D(s)`, which grows by `(l/n) * M^-1 * M^-T` over a leg of
geometric length `l` and index `n`. The mode is the Gaussian beam with the complex
symmetric 2x2 beam matrix

```text
Q(s)   = Sigma0 + i*(D(s) - W)/k
psi(x) = sqrt(det(Sigma0)/det(Q(s))) * exp(-x^T * Q(s)^-1 * x / 2)
Sigma0 = D(L)/k
```

with `W = 0` for a finite source and `W = D(L)` for a
[distant source](#distant-and-environment-emission), whose waist lies at the
receiver. In a leg's own coordinates the beam matrix is `M * Q(s) * M^T`.

- **Parameters.** `Sigma0` generalizes the matched waist `Sigma = L/k`: along each
  principal axis of `D(L)` the beam widens by `sqrt(2)` from the waist to the
  receiver, as the stigmatic mode does. Without an anamorphic interface, `D(s)` is
  the scalar reduced depth times the identity and the mode is the stigmatic one;
  such chains run the stigmatic operators unchanged.
- **Wavelength dependence.** `M` and `D(s)` depend only on the legs' directions and
  indices. A spectral path refracts at its own wavelength's index, so dispersive glass
  changes its refraction angles and with them `M` and `D(s)`
  ([spectral connections](#spectral-optical-connections)). `Sigma0`, the envelope and
  every operator scale with `1/k`, as for the stigmatic mode.
- **Interaction dependence.** Only transmissions between different indices at
  oblique incidence change `M`. Mirror and glass reflections keep it, but mirror the
  carried frame. Rough vertices end coherence; the next connection starts a new
  mode.
- **Unobstructed field.** At the receiver `sqrt(det(Sigma0)/det(Q(L)))` equals the
  stigmatic value, `1/(1 + i)` or `1`, so an unobstructed chain still has field
  ratio one.

The derivation adapts the complex beam parameter of Herwig Kogelnik and Tingye Li,
[Laser Beams and Resonators](https://doi.org/10.1364/AO.5.001550), Applied Optics
5(10), 1550–1567 (1966), and its generalization to a 2x2 complex matrix by Jacques
A. Arnaud and Herwig Kogelnik,
[Gaussian Light Beams with General Astigmatism](https://doi.org/10.1364/AO.8.001687),
Applied Optics 8(8), 1687–1693 (1969). With flat interfaces the transverse ray
matrix from the first leg to any leg is `[[M, M*D], [0, M^-T]]`, which gives the
form above. That reduction is original.

**Envelope.** The stigmatic envelope bounds three amplitude radii by
`3*(w0 + z*w0/L)`. The astigmatic envelope bounds them by the same sum, taken along
every transverse direction `v`:

```text
3*(sqrt(v^T*Sigma*v) + |Sigma^(-1/2) * (B(z) - W) * v|/(n*k))
```

Here `Sigma` is the leg's waist matrix and `B(z)` the source's apparent-depth matrix
at virtual depth `z`. At each end of a leg the sum of the two ellipses is enclosed by
`(1 + c)*A + (1 + 1/c)*G`, where `c` is the ratio of their root-mean-square radii.
This is exact when both are circles. The bound is convex in depth, so an elliptical
cone of fixed shape that encloses both ends encloses the leg. The cone takes the
shape of the leg's far end and is a cylinder where the near end is wider. A distant
source's cone is the cylinder of `sqrt(2)` times its waist ellipse. The cone/triangle
and cone/box tests of Emre, Kanak and Steinberg trace it unchanged. Its flattest
admitted cross-section has a minor/major ratio of `0.001`
(`LUDUS_WAVE_CONNECTION_MIN_MINOR_TO_MAJOR`); a flatter cone is widened to it.

**Operators.**

- **Lattice.** The lattice keeps the first leg's coordinates. Its half width per
  axis is three amplitude radii of the bounding box of `sqrt(2)` times the waist
  ellipse; the beam stays inside it at every depth. It maps each coverage sample into
  the leg's frame by `M`. The transfer function becomes
  `exp(-i*pi*lambda * f^T*D*f)` for each step's matrix reduced distance.
- **Fraunhofer.** The kernel becomes the matrix
  `beta(z) = k*(Q(z)^-1 - i*Br(z)^-1)`, where `Br` is the receiver's apparent-depth
  matrix, in the leg's frame. The boundary-diffraction wave weighs each segment's
  subtended angle by `sqrt(det(beta)) * rho^2 / (rho^T*beta*rho)`. That weight is the
  flux of `rho * exp(-rho^T*beta*rho/2) / (rho^T*beta*rho)`, whose divergence is the
  kernel. It integrates in closed form over a segment, as a complex arctangent
  continued along it. Segments are walked from the stationary point of the kernel's
  phase, and edges are clipped to the envelope's ellipse.
- **UTD.** UTD traces rays, so each edge is diffracted by an equivalent stigmatic
  connection. For an edge with transverse direction `e`, normal `nu` and offset `c`
  from the axis, the paraxial Fresnel–Kirchhoff integral over its half plane reduces
  to one dimension across the edge. Its distance parameter is
  `nu^T * (Bs^-1 + Br^-1)^-1 * nu`, from the source's and receiver's apparent-depth
  matrices, and its stationary point moves by `-c*(e^T*P*nu)/(e^T*P*e)` along the
  edge, with `P = Bs^-1 + Br^-1`. The equivalent connection keeps the source at
  `nu^T*Bs*nu` before the edge and sets the receiver's distance to reproduce the
  parameter. Both are shifted along the edge to that stationary point. A distant
  source keeps its plane wave. A chain of edges (`WT_OPTICAL_CONNECTION` `3`) fits its
  source side to its first edge and its receiver side to its last edge, each from its
  own matrix; this is exact for edges across one principal axis.

**Limits.** The mode is paraxial and interfaces are planar, as for the stigmatic
relay; curved glass still neither focuses nor adds astigmatism of its own. UTD's
equivalent connection matches the astigmatic field to paraxial order near each
edge's shadow boundary.

**Evidence.** On an Apple M5 with Metal:

- `wave_astigmatism_tests.cpp` (`[wave-astigmatic]`, CPU) checks a plate of index 1.5 tilted
  by one radian. Its reduced-distance matrix matches the textbook tangential and
  sagittal plate distances to `1e-9`, and a normal-incidence slab stays stigmatic
  exactly. The envelope holds three amplitude radii of the exact beam at every depth
  and direction, and is `6*w0` along each principal axis at the receiver.
- The same file sweeps knife edges behind the plate, inside it, and behind two plates
  whose planes of incidence differ by 45 degrees, across and oblique to the plane of
  incidence. Each operator is compared with an independent reference built from the
  textbook plate distances:
  - UTD matches the point source's Fresnel knife edge at the astigmatic distance
    parameter within 1.5% of the power, where the stigmatic mode's prediction differs
    by 0.04–0.20.
  - Fraunhofer matches the matrix Gaussian-beam integral within `0.003`, where the
    stigmatic beam differs by `0.015`–`0.12`.
  - The lattice stays within `0.15` of that integral; on a normal-incidence slab its
    own half-cell quantization already reaches `0.125`. Inside the glass, where
    astigmatism changes the field by `0.09`–`0.12`, its squared error against the
    astigmatic reference is 5 to 18 times smaller than against the stigmatic one.
- `wave_tracing_parity_tests.cpp` (`[wave-relay][parity]`) runs the production chain
  kernels on the GPU for an oblique knife edge behind the tilted plate and an edge
  inside it, with all four operators and 16 shifted chains each. The largest
  field-component difference from the float64 oracle is `4.5e-6`; the test admits
  `5e-4`.
- The glass-sphere relays of `reference_compute_tests.cpp` and the dispersive prism, in
  reference captures and in the template (`wave_scene_graph_tests.cpp`), now take the
  astigmatic mode at their oblique refractions; their CPU/GPU and analytic bounds are
  unchanged and pass.

### Distant and environment emission

The finite connection's Gaussian mode is declared by the light-to-receiver length `L`
(`Sigma = L/k`, [declared integral](#declared-scalar-connection-integral)). A
directional light or the environment has no such length, and Section 4.2 of the
paper sources emission only from a bounded initial region `R_0` (its Eqs. 7–8,
written in Section 5 as an incoherent sum of Gaussian beams, Eq. 11). The profile
therefore declares a **distant-source operator**:

- **Source plane.** For a receiver `R` and the unit direction `t` towards the light,
  the source lies on the plane across `t` that is tangent to the sphere bounding the
  scene hierarchy's root, moved out by four endpoint escapes and at least 64
  wavelengths from `R`. Its distance is `D`. Every triangle lies beyond the plane's
  escape, so the operator's source escape never skips scene geometry.
- **One spatially coherent beam per direction.** The light is an incoherent
  superposition over directions (one for a directional light, the sampled direction
  of the environment, or a sampled point of a sun's disk). Each direction is a
  spatially coherent beam, and the receiver observes the beam whose axis passes
  through it, as the finite connection observes its own mode. That beam is the
  narrowest Gaussian beam that reaches `R` from the plane: its waist
  `w0 = sqrt(D/k)` lies **at the receiver**, and its Rayleigh range is `D`. It is the
  finite connection with its ends exchanged. At depth `z` from the plane the beam has
  the complex parameter `Sigma + i*(z - D)/k`, and the lattice and Fraunhofer
  operators propagate it exactly as they propagate the finite mode. The field is
  divided by the unobstructed beam at `R`.
- **Envelope.** The beam is widest, `sqrt(2)*w0`, on the source plane and narrows to
  `w0` at the receiver. Its envelope is therefore the cylinder of radius
  `3*sqrt(2)*w0`, which is also the lattice window, with zero slope. The elliptical
  cone of Eq. 12 has a nonnegative slope from its source, so the narrowing beam is
  enclosed by its widest radius, as the finite connection's receiver probe already is.
- **UTD takes the plane wave itself.** The UTD operator idealises its source as a
  point, so the distant source is the limit of a receding point source: a unit plane
  wave along `-t`. The distance parameter becomes `L = rho*sin(beta0)`, the path
  difference `L*|u + u'|^2/2` and the spreading factor one, where `rho` is the
  receiver's distance from the edge line and `beta0` the angle between the edge and
  the propagation direction (Keller's cone). Incident rays run parallel to the axis
  from the plane. The UTD operator ignores the beam's Gaussian taper, as it does for
  finite lights, so the envelope alone bounds which edges diffract.
- **Relays.** The environment reached through glass relays the same beam back
  through the glass events, from the source plane beyond the last event, with the
  waist at the receiver of the whole chain.

**Coherence assumptions.** The beam is fully coherent across its width, and different
directions add incoherently. For an obstacle at distance `d` from the receiver, the
beam's Fresnel kernel `1/(Sigma - i*d/k) - i*k/d` differs from the plane wave's
`-i*k/d` by a relative `d/D`, and an edge at Fresnel number `v` sees the beam's taper
`exp(-pi*v^2*d/(2*D))`. The lattice and Fraunhofer results therefore equal plane-wave
diffraction where `d << D` and the edge's Fresnel number satisfies `v^2 << D/d`; for
obstacles near the source plane they describe a beam of finite coherence width `w0`,
not an ideal plane wave. Without a declared width, the beam's coherence width grows
with the scene (`sqrt(D)`) instead of being a property of the light. A sun with a
positive angular radius samples its disk, and the incoherent sum over sampled
directions reduces fringe visibility, as the van Cittert–Zernike theorem predicts, but
the per-direction beam stays coherent over `w0`.

**Declared coherence width.** A real distant source is partially coherent: sunlight's
transverse coherence width is a few tens of micrometres
([Mashaal, Goldstein, Feuermann and Gordon, "First direct measurement of the spatial
coherence of sunlight", *Optics Letters* 37(17), 3516–3518, 2012](https://doi.org/10.1364/OL.37.003516)).
A directional light (`DirectLight::CoherenceWidthMeters`) and the environment
(`ReferenceCaptureDescription::EnvironmentCoherenceWidthMeters` for captures,
`SceneShaderInputs::EnvironmentCoherenceWidthMeters` and the scene interface's
`GetDistantCoherenceWidth` for graphs) may declare a width `l` in metres, in
`[0, MAX_DISTANT_COHERENCE_WIDTH_METERS]`. Only optical wave transport reads it.

- **Model.** A positive `l` declares a Gaussian Schell-model field across each of the
  light's directions: the degree of coherence of two points a distance `s` apart across
  the direction is `exp(-s^2 / (2*l^2))`, after Edward Collett and Emil Wolf, "Is
  complete spatial coherence necessary for the generation of highly directional light
  beams?", *Optics Letters* 2(2), 27–29 (1978),
  [doi:10.1364/OL.2.000027](https://doi.org/10.1364/OL.2.000027). Thank you to the
  authors.
- **Estimator.** A statistically homogeneous field of that degree of coherence is an
  incoherent superposition of plane waves whose transverse wavenumbers are normal with
  standard deviation `1/l`, and free propagation keeps that spectrum. Its intensity
  behind any screen is therefore the average of the coherent intensities of those plane
  waves. Each distant connection draws one of them: it tilts the sampled direction `t`
  along its two transverse axes by `sigma_theta = lambda/(2*pi*l)` times two standard
  normal deviates (Box–Muller), and every operator connects along the tilted direction.
  The lattice and Fraunhofer operators propagate the tilted beam, and UTD takes the
  tilted plane wave. The derivation and estimator are original.
- **Wavelength.** `l` belongs to the declared 550 nm optical wavelength
  (`OpticalWavelengthWorld`, `WT_WAVELENGTH_NANOMETERS`). Spectral paths keep the same
  angular spread, so their coherence width scales with their wavelength, as the van
  Cittert–Zernike theorem gives for a thermal source of fixed angular size.
- **Scope.** The tilt enters only the optical connection. Light sampling, shading and
  geometric visibility keep the sampled direction. A sun's disk (`AngularRadiusRadians`)
  already sums its directions incoherently, so declare the width that a delta light
  lacks, or only the coherence its disk does not model.
- **Default and limits.** Zero, the default, declares no width and draws nothing, so
  existing captures, cooks and their random addresses are unchanged. The model is
  paraxial: a capture rejects a positive width below `OpticalWavelengthWorld`, which
  would spread directions by more than `1/(2*pi)` radians, as `InvalidDescription`.
- **Random dimensions.** Reference captures draw each tilt from two dimensions after
  every subsurface dimension (`LUDUS_REFERENCE_COHERENCE_*` in
  `renderer_reference_layout.h`): next-event estimation, the light vertex's light segment
  and the environment relayed through glass each have their own pair per depth. The
  template draws them after its light-vertex dimensions.

Code: `ComputeDistantCoherenceDeviation` and `SampleDistantCoherenceDirection`
(`wave_connection.cpp` and `wave_connection.slang`), called by
`SampleReferenceCoherenceDirection` (`reference_path.cpp`, `renderer_reference.slang`
and `renderer_reference_transport.luslh`) and the template's
`SampleWaveCoherenceDirection` (`shade.slang`).

Evidence for declared coherence widths, on an Apple M5 with Metal. Each reference is the
field's mutual intensity propagated through the screen, or the coherent Fresnel pattern
averaged over normal tilts by quadrature; neither shares the operators' plane-wave draws:

- `wave_distant_source_tests.cpp` (`[wave-distant]`, CPU): a directional light through a
  10 cm slit 1 m above the receivers, at the 5 mm design wavelength, with widths of 5, 2
  and 1 cm. Averaged over the ensemble's draws by quadrature, UTD and the far-plane
  Fraunhofer operator match the Gaussian Schell-model slit power within `0.0023` and
  `0.0038` (bound `0.008`). The fringe contrast inside the slit's image falls with every
  narrower width, and the 1 cm width keeps less than a quarter of the coherent contrast.
  The lattice's tilted beams match the averaged beam integral within its coherent error
  plus `0.01`. A zero width returns the direction bit for bit.
- `reference_compute_tests.cpp` (`[wave-distant]`): the same slit captured with a 4 cm
  width at 64 samples per pixel. CPU oracle and GPU compute draw identical tilts and
  agree within `2.5e-6` (UTD), `1.8e-6` (Fraunhofer), `1.0e-6` (lattice) and `7.2e-7`
  (environment). The UTD capture matches the Gaussian Schell-model slit within `0.031`
  (bound `0.02` plus four standard errors of the rows), and its fringe contrast is less
  than half the coherent light's. A width below the wavelength is rejected.
- `wave_scene_graph_tests.cpp` (`[wave-distant]`): the template's UTD cook with a
  directional light of a sun-like 60 µm width past its half screen 1 m above the
  receiver. Its 1.46 mrad spread blurs the knife edge over about 2.8 Fresnel units, so
  the boundary's power rises from `0.255` (coherent) to `0.473 ± 0.009`, against
  `0.493` from the knife-edge power averaged over the tilts and the template's
  wavelength distribution. The UTD envelope, `3*sqrt(2)*w0` (about 2 mm here), omits
  edges that the largest tilts move beyond it, which accounts for part of the
  difference.

**Strategies.** Next-event estimation at a rough vertex connects a directional or
environment light through the selected operator. In the template and in captures, the
environment seen through glass relays its connection. The environment seen directly
by the camera, and after a rough vertex, keeps its existing rule: full weight from the
camera, and omitted after rough scattering (only next-event estimation reaches it).

**Distant light subpaths.** With `WT_BIDIRECTIONAL` `1` or
`ReferenceOpticalPathSampling::Bidirectional`, directional lights and the environment
also source [light vertices](#bidirectional-optical-connections):

- **Selection and direction.** The light subpath selects the light as next-event
  estimation does. Optical captures admit only `UniformArea` light sampling, whose draw
  includes the directional lights. The subpath then draws the direction `t` towards the
  light from next-event estimation's distribution: a point of a sun's disk, the delta
  direction of a directional light without a disk, or the environment's direction.
  Reference captures importance-sample an environment map and sample a constant
  environment uniformly; the template's scene interface samples the sphere uniformly.
  These directions do not depend on the receiver, so next-event estimation at the light
  vertex `y_1` proposes the same `t` with the same density.
- **Light disk.** Let `C` and `R` be the centre and radius of the sphere bounding the
  scene hierarchy's root, the sphere that bounds the source plane above. The light ray
  starts at a uniform point of the disk of radius `R` across `t`, centred at `C + 2*R*t`,
  one radius clear of the sphere, and travels along `-t` to its first surface `y_1`.
  Every triangle's projection lies inside the disk.
- **Area density.** The disk point has density `1/(pi*R^2)`, so `y_1` has the area
  density `p_light(y_1) = |cos theta_(y_1, t)| / (pi*R^2)` under the light strategy.
  Next-event estimation's path density holds the same light selection and direction
  density, which cancel in the power heuristic, so the weights compare `p_light(y_1)`
  with the camera's `p_camera(y_1)`, as for a finite light.
- **Landing test.** The light strategy reaches a path only when the light ray lands on
  `y_1`'s triangle first. Next-event estimation at `y_1` traces the ray from `y_1`'s
  projection onto the disk, `y_1 + t * dot(C + 2*R*t - y_1, t)`, along `-t`, and takes
  its power-heuristic weight only when that ray lands on `y_1`'s triangle. Where the ray
  is blocked, for example in a diffracted shadow that only the optical connection
  lights, next-event estimation keeps weight one.
- **Light segment.** The light vertex evaluates the light segment's connection exactly
  as next-event estimation at `y_1` does: through the distant-source operator from the
  source plane, not from the disk. The disk only places light rays. Its depth and radius
  do not enter the field.

The declared integral is unchanged. The strategy, the disk and the landing test are
original. The disk and its positional density follow the distant-light emission sampling
of Matt Pharr, Wenzel Jakob and Greg Humphreys,
[*Physically Based Rendering*, 3rd edition](https://pbr-book.org/3ed-2018/Light_Transport_III_Bidirectional_Methods/The_Path-Space_Measurement_Equation#SamplingLightRays),
section 16.1.2 ("Sampling Light Rays"). Thank you to the authors. Code:
`TryPlaceDistantLightEndpoint` and `ConnectLightVertex` (`reference_path.cpp`), with their
twins in `renderer_reference.slang`, `renderer_reference_transport.luslh` and the
template's `MakeWaveDistantEndpoint` and `PrepareWaveLightVertex` (`shade.slang`).
Connection preparation retains the transport order and query charges; one shared
optical solver call site evaluates the prepared next-event, light-vertex and
specular-emitter chains without duplicating the solver across those branches.

The operator is original. Its plane-wave UTD terms are the limit of Kouyoumjian and
Pathak's spherical-wave coefficient. No noncommercial reference code is incorporated.
Code: `TryMakeDistantWaveSourceDistance`, `TryMakeDistantWaveConnectionChain` and
`TryMakeDistantWaveRelayChain` (`wave_connection.cpp`) with their Slang twins in
`wave_connection.slang` and `wave_relay.slang`, `EvaluateUtdPlaneWaveEdgeField`
(`wave_edge_diffraction.cpp`) and `EvaluateUtdIncidentEdgeField`
(`wave_edge_diffraction.slang`).

Evidence for distant emission, on an Apple M5 with Metal:

- `wave_distant_source_tests.cpp` (`[wave-distant]`, CPU only) checks the operator against
  independent references (Simpson quadrature, sharing no code with the operators):
  - The plane-wave UTD edge field is the limit of a receding point source: within
    `5.7e-5` of it at 10 km and up to `0.061` away at 10 m.
  - A directional light past a knife edge 1 m above the receivers matches plane-wave
    Fresnel–Kirchhoff diffraction with UTD within 0.33% of the power, and through a
    10 cm slit within `0.0023` of the power. A mirror relay of the same knife edge
    matches it at the unfolded distance within 0.59%.
  - The Fraunhofer operator matches the declared beam's own integral (waist at the
    receiver) within `0.0017` of the field. With a far marker that moves the source plane
    640 m away, it matches plane-wave slit diffraction within `0.0038` of the power.
  - The lattice's 2 x 2 coverage samples per cell quantize an edge to half a cell, about
    0.27 Fresnel units at the fixture's scale, so it departs from the beam's integral by
    up to `0.207`. That is within its error for a finite source with the same mode, which
    is `0.239`. Its half plane through the axis passes `0.249998` of the power.
  - The source plane lies at the bounding sphere's tangent plus four endpoint escapes.
    The envelope is the `3*sqrt(2)*w0` cylinder, and the open, opaque and empty-scene
    limits are exact.
- `wave_tracing_parity_tests.cpp` (`[wave-distant]`) builds each chain on the GPU from a
  receiver and a light direction, for an oblique light and an axis-aligned light through a
  slit and for the environment through a mirror. All three operators match the CPU oracle
  within `5e-4`. The axis-aligned case found a Metal fault: `atan2(1, -0)` returned
  `-pi/2`, which put an exactly perpendicular plane wave on the wrong side of one edge.
  `MeasureWaveAngleAbout` now resolves quarter turns itself.
- `reference_compute_tests.cpp` (`[wave-distant]`) captures a directional light through a
  10 cm slit onto a white wall with every operator. The CPU oracle and GPU compute
  captures agree within `4.3e-6` (UTD), `2.5e-6` (Fraunhofer) and `1.6e-6` (lattice). The
  UTD capture matches plane-wave Fresnel–Kirchhoff slit power within `0.011` (bound
  `0.02`), with a fringe contrast of 1.33 inside the slit's image.
- `wave_scene_graph_tests.cpp` (`[wave-distant]`) lights, blocks and diffracts the template's
  half screen with a directional light. The UTD and Fraunhofer cooks stay within the
  point-light case's knife-edge powers. The lattice only lights, blocks and diffracts,
  as for a point light: its coverage samples quantize the edge to half a cell, about
  `1e-4` m at 550 nm, wider than that receiver's whole pixel span.
- `reference_compute_tests.cpp` (`[wave-distant][wave-bidirectional]`) checks distant
  light subpaths in a 1 m scene. A directional light with a 0.05 rad disk, or a constant
  environment, shines through a 10 cm slit onto a white floor, which lights a white wall,
  with the UTD operator at the 5 mm design wavelength. The scene is small, so the light
  disk's density on the floor is comparable with the wall's BSDF density there. Paired
  with camera-subpath captures that share their samples, the Indirect differences have
  zero mean within four standard errors in every column and over the image:
  - Directional: -0.00043 ± 0.00060 of a mean of 0.052 on the CPU oracle (16 by 8
    pixels, 256 samples), and -0.00012 ± 0.00020 of 0.050 on the GPU (16 by 64 pixels).
  - Environment: -0.00087 ± 0.0025 of 0.175 on the CPU, and 0.00006 ± 0.00086 of 0.176
    on the GPU.
  - Doubling the light disk's density in the light-vertex contribution moves the CPU
    image by 11.8 (directional) and 16 (environment) standard errors, so light subpaths
    carry about a fifth and two fifths of the floor's light.
  - The Direct outputs are bit-identical. CPU oracle and GPU compute captures agree
    within `5e-6` for the directional light. The environment's Indirect outputs agree
    within `2e-3`; its Direct outputs differ by up to `3.4e-3`, as the camera-subpath
    captures do, between binary32 and float64 UTD connections past the slit edges.
- The raw-AOV scene (`[wave-bidirectional]`) runs bidirectional captures of its
  directional light and constant environment, and a second case with two directional
  lights and an importance-sampled environment map (`[wave-distant]`). CPU oracle and
  GPU compute meet the raw AOV bounds, and the LUSL kernels match their Slang original
  bit for bit.
- `wave_scene_graph_tests.cpp` (`[wave-distant][wave-bidirectional]`) renders the
  template's lit corner with a directional light and with a constant environment. The
  shipped cook and its `WT_BIDIRECTIONAL` `1` cook agree within four standard errors:
  0.00001 ± 0.0010 of a mean of 0.77 (directional) and -0.0080 ± 0.0044 of 1.06
  (environment), over 16 by 16 pixels at 64 samples. Doubling the light disk's density
  in the light-vertex contribution moves them by 18.8 and 10 standard errors.

Merged ray kernel SPIR-V of the cooked template (`spirv` profile, bytes), against the
2 MiB (2,097,152-byte) artifact limit:

| Template cook | Distant connections | Distant light subpaths |
| --- | ---: | ---: |
| Default (lattice) | 1,309,544 | 1,309,544 |
| `WT_OPTICAL_CONNECTION` `1` (UTD) | 1,427,872 | 1,427,872 |
| `WT_OPTICAL_CONNECTION` `2` (Fraunhofer) | 1,368,164 | 1,368,164 |
| `WT_OPTICAL_CONNECTION` `3` (multiple-edge UTD) | 1,587,552 | 1,587,552 |
| `WT_BIDIRECTIONAL` `1` | 1,903,164 | 1,916,616 |
| `WT_BIDIRECTIONAL` `1`, `WT_OPTICAL_CONNECTION` `1` | 2,066,304 | 2,079,756 |
| `WT_BIDIRECTIONAL` `1`, `WT_OPTICAL_CONNECTION` `2` | 1,986,776 | 2,000,228 |

The first column is develop before distant light subpaths, including the later
multiple-edge operator; the distant-source operator itself had reduced the default and
bidirectional cooks from 1,344,124 and 1,884,964 bytes. Distant light subpaths add
13,452 bytes to each bidirectional cook and nothing to the others. They reuse the light
vertex's chain, operator call and light ray, so no new operator call site is compiled.
Bidirectional UTD kept 17,396 bytes of headroom in the merged kernel; with
[one kernel per ray program](#link-one-kernel-per-ray-program) its largest kernel keeps
578,412.

Each light connection builds one chain and calls the out-of-line operator for
`WT_OPTICAL_CONNECTION` directly. Calling the shared `EvaluateWaveChain` dispatch, which
takes the operator as an argument, added about 0.17 MB per call site, and the first draft
of this profile exceeded the limit with `WT_BIDIRECTIONAL` `1`. No out-of-line helper was
added.


### Bidirectional optical connections

Steinberg and Pharr's Section 6.1 renders with bidirectional path tracing: each
connection strategy traces its beams from both of its path vertices. They note that
multiple importance sampling then changes, because optical occlusion can differ between
strategies, and they use classical MIS as an approximation. This profile declares its
integral so that every strategy evaluates the same integrand, and the classical weights
are then exact.

**Declared integral.** A path runs from the camera through rough vertices
`x_1 ... x_k` (with glass events between them) to a point `y_0` on a finite light.
Its contribution is the product of the classical BSDF and geometry factors. Each
segment between rough vertices, or from the camera, carries binary visibility. The
*light segment*, from `y_0` to the first rough vertex `x_k`, carries the selected
operator's connection power `|u|^2`, oriented from the light (relayed through glass when
glass events lie on it). This is the integral that the camera-subpath estimator already
estimates, so `WT_BIDIRECTIONAL` and `OpticalPathSampling` change the estimator, not the
image's expectation.

**Strategies.** Two strategies sample the light segment of a path whose last two rough
vertices are `x = x_(k-1)` and `y_1 = x_k`:

- *Next-event estimation* (the camera strategy): the camera path reaches `y_1` by BSDF
  sampling at `x`, then samples `y_0` on the light and evaluates the light segment's
  connection from `y_0` to `y_1`.
- *Light vertex*: at every rough camera vertex `x`, a light subpath samples `y_0` with
  the same light selection, samples a direction from it and traces a light ray to its
  first surface `y_1`. When `y_1` is rough, it connects `y_1` to `x` by a binary
  visibility segment and evaluates the light segment's connection exactly as
  next-event estimation at `y_1` does, with the same endpoint offsets. Light directions
  are cosine-weighted about an emissive triangle's emitting side (either side, with
  probability one half, for a two-sided emitter) and uniform over the sphere for point,
  spot and analytic area lights.

Both strategies sample `x` and `y_0` with the same densities, so their path densities
differ only in the area density of `y_1`:

```text
p_camera(y_1) = p_bsdf(x -> y_1) * |cos theta_(y_1, x)|   / |y_1 - x|^2
p_light(y_1)  = p_dir(y_0 -> y_1) * |cos theta_(y_1, y_0)| / |y_1 - y_0|^2
w_camera = p_camera^2 / (p_camera^2 + p_light^2),  w_light = 1 - w_camera
```

The cosines use `y_1`'s geometric normal. The light-vertex contribution is next-event
estimation's estimate at `y_1`, times the camera's area factor
`f(x) * cos theta_x * |cos theta_(y_1, x)| / |y_1 - x|^2`, divided by `p_light(y_1)` and
weighted by `w_light`. Glass at `y_1` (the light ray meets glass first) gives no light
vertex: those paths, and relays through glass, keep the camera strategies with their
full weight. The light strategy can produce a path only when the light ray from `y_0`
towards `y_1` lands on `y_1`'s triangle first. Next-event estimation therefore traces that
ray (one closest-hit query) before it takes `w_camera`; where the light ray is blocked,
for example in a diffracted shadow that only the optical connection lights, the camera
strategy keeps weight one. The weights ignore Russian roulette, which both strategies
compensate on their own. They need not see it to sum to one.

**Scope.** Light subpaths have one rough vertex, and they connect only to rough camera
vertices, not to the camera: light tracing to the camera would splat into other pixels.
Deeper light subpaths, relays through glass on the light side and connections at glass
vertices are not implemented. Directional lights and the environment start their light
subpaths on a light disk across the sampled direction
([distant emission](#distant-and-environment-emission)). The first rough vertex's
next-event estimate (the Direct output of captures) is unchanged. The strategy adds up
to three queries per rough vertex: a light ray, its connection's visibility and its
light segment's connection, plus the landing query of each later next-event estimate.
In the template only the Optical output traces light vertices; Geometric keeps
camera subpaths, which estimate the same expected image. The light-vertex code adds
about 0.4 MB to the cooked `ShadeWave` kernel. When the template merged every output's
callbacks into one kernel, a second copy would have pushed its SPIR-V artifact past the
runtime package's 2 MiB artifact limit (1.88 MB with one copy, 1.34 MB without). The template's scene interface
declares 24 surface and 16 visibility queries,
and `WT_BIDIRECTIONAL` `1` admits at most six `WT_PATH_VERTICES` (three shadow queries
per vertex), rejecting more with the visibility-budget diagnostic. Light vertices draw
their own random dimensions after the wavelength, so camera subpaths and their samples
are unchanged.

The implementation is original. It follows the combination of bidirectional strategies
in Eric Veach, [*Robust Monte Carlo Methods for Light Transport Simulation*](https://graphics.stanford.edu/papers/veach_thesis/),
PhD thesis, Stanford University (1997), Chapters 9 and 10, and Matt Pharr, Wenzel Jakob
and Greg Humphreys, [*Physically Based Rendering*, 3rd edition](https://pbr-book.org/3ed-2018/Light_Transport_III_Bidirectional_Methods/Bidirectional_Path_Tracing),
section 16.3. Thank you to the authors.

`ReferenceCaptureDescription::OpticalPathSampling` selects `CameraSubpaths` (the default)
or `Bidirectional` for reference captures; `Bidirectional` without an optical wavelength
is rejected. Raw `LUHDR01` exports set flag 16384 for it.

Evidence for bidirectional connections, on an Apple M5 with Metal:

- `reference_compute_tests.cpp` (`[wave-bidirectional]`) renders a white wall that a
  small two-sided area light lights through a white floor, past a 10 cm slit, with the
  UTD operator at the 5 mm design wavelength. Both captures share their camera subpaths,
  so the per-pixel differences of their Indirect outputs carry only the light vertices
  and the next-event weights; their means are zero within four standard errors in every
  column and over the image. Over the image, the difference is -0.00036 ± 0.0011
  (0.3 standard errors) of a mean of 0.081 on the CPU oracle (16 by 8 pixels, 256
  samples), and 0.00006 ± 0.0004 of 0.079 on the GPU (16 by 64 pixels). The Direct
  outputs are bit-identical. The light vertices lower the Indirect output's column
  standard error by 30% (CPU) and 24% (GPU), for 61% more closest-hit and 5% more
  visibility queries. Taking next-event estimation's weight as one, which double-counts
  the light vertices, moves every column by about 8 standard errors, so the check
  detects a wrong weight. The CPU oracle and GPU compute captures agree within the raw
  AOV bounds.
- The raw-AOV scene (`[wave-bidirectional]`) runs bidirectional captures with the
  lattice, spectral UTD and Fraunhofer operators. Its emissive triangle, point, spot and
  area lights source light vertices, and so do its directional light and constant
  environment, from their light disks.
  CPU oracle and GPU compute meet the bounds of the camera-subpath cases, and the LUSL
  kernels match their Slang original bit for bit.
- The glass-sphere relays (`[wave-relay][wave-bidirectional]`) run a bidirectional
  lattice capture whose light rays meet glass, within the relay cases' bounds.
- `wave_scene_graph_tests.cpp` (`[wave-bidirectional]`) cooks the template with
  `WT_BIDIRECTIONAL` `1` and renders a white wall lit by a lamp directly and through a
  white floor. Paired with the shipped camera-subpath cook, the per-pixel differences
  have zero mean within four standard errors: 0.0020 ± 0.0032 of a mean of 1.33 over
  16 by 16 pixels at 64 samples. With next-event estimation's weight taken as one, the
  difference is 0.118, 49 standard errors.

### Wave-aware light sampling

Next-event estimation classically draws its point on an emissive triangle uniformly
by area. Through a slit, a grating or past an edge, most of a small light's
contribution comes from the interference of a few coherent terms, and the uniform
point ignores it. Steinberg and Pharr's Section 5.2.1 importance-samples an
interaction's direction from its interfering terms by rejection. With
`WT_WAVE_SAMPLING` `1`, or `ReferenceCaptureDescription::OpticalLightSampling`
`WaveTerms` in reference captures, next-event estimation redraws its light point
the same way. The selected operator still evaluates the connection, so the
proposal changes the estimator, not the declared integral.

**Which interactions are sampled.** Section 5.2.1 samples an interaction's outgoing
direction. In this profile's [declared integral](#bidirectional-optical-connections) only
the light segment carries a coherent field: segments between rough vertices carry binary
visibility, glass reflection and refraction are delta events with no direction to choose,
and a relay through glass ends on an emitter or the environment that the BSDF direction
found. The light segment's free variable is next-event estimation's point on the light,
which fixes the direction of the segment's interactions with the edges between them, so
that point is what this proposal redraws. Continuation directions keep the material's
BSDF proposal, and relayed emission keeps its full weight.

**Terms.** At a receiver `x`, next-event estimation selects a light and a triangle as
before. The straight connection from the triangle's centroid `c` to `x` then records the
UTD single-edge decomposition of the light segment
([UTD edge diffraction](#utd-edge-diffraction-connections)): the ballistic term, whose
point is `x`, and each clear diffracting edge, whose point is its diffraction point.
Every operator uses this model, including the lattice, Fraunhofer and multiple-edge
operators, because their fields have no decomposition into a few terms. At most
`LUDUS_WAVE_SAMPLING_TERMS` (8) terms are kept, the strongest when more edges diffract.
Each term `l` has its field `A_l` at `x` and the unit direction `t_l` from `c` to its
point.

**Proposal and acceptance.** Linearizing each term's path length about `c`, a source at
the triangle's barycentric point `b = (b_1, b_2)` (the weights of its second and third
corners `v_1`, `v_2`) gives the terms

```text
a_l(b) = A_l * exp(i k t_l . (v_0 - c)) * exp(i (alpha_l b_1 + beta_l b_2))
alpha_l = k t_l . (v_1 - v_0),  beta_l = k t_l . (v_2 - v_0),  k = 2 pi / lambda
```

The proposal is the classical area-uniform point. A trial at `b` is accepted with
probability

```text
a(b) = |sum_l a_l(b)|^2 / B,  B = (sum_l |A_l|)^2 <= N sum_l |A_l|^2
```

`B` bounds `|sum_l a_l|^2` everywhere by the triangle inequality, so the rule never
exceeds one. It is at most Section 5.2.1's bound `N sum |A_l|^2` (Eq. 16) for `N` terms,
which keeps the acceptance rate at least as high.

**Trial cap and density.** The first trial tests the classical point. Trials continue
with fresh area-uniform points; after `LUDUS_WAVE_SAMPLING_TRIALS` (`K` = 8) trials the
last point is taken without a test, so the cost stays bounded when the acceptance rate
is low. The drawn point's density, relative to the uniform one, is then exactly

```text
rho(b) = a(b) (1 - (1 - P)^(K - 1)) / P + (1 - P)^(K - 1),  P = mean over the triangle of a(b)
```

`P` is closed-form: each pair of terms contributes
`2 Re(A'_l conj(A'_m) F(alpha_l - alpha_m, beta_l - beta_m))`, where
`F(alpha, beta)` is the triangle's characteristic function, twice the second divided
difference of `exp` at `i {0, alpha, beta}`, evaluated by a power series when its three
phases span less than two radians and by divided differences otherwise. The estimator
divides by the classical density times `rho(b)`. The density is exact for any `K`,
including the trials that reach the cap, so the estimator stays unbiased whether or not
the model describes the true field well; a poor model only raises variance.

**Fallbacks.** The classical point, with `rho = 1`, is used when the connection records
fewer than two terms, when `B` or `P` is zero or not finite, or when recording the terms
fails. Only emissive triangles redraw their point; point, spot, directional and
environment lights keep their proposals.

**Bidirectional sampling.** The [light-vertex strategy](#bidirectional-optical-connections)
reaches `y_1` with the classical light point, and its weight against next-event
estimation compares their densities. Wave-aware points are therefore drawn only where no
light vertex competes: at the first rough vertex, after a glass event, and everywhere
without `WT_BIDIRECTIONAL` `1` or `OpticalPathSampling` `Bidirectional`. The MIS weights
stay exact.

**Random dimensions.** One light point draws `LUDUS_WAVE_SAMPLING_DIMENSIONS` (22)
dimensions per vertex: `d_0` tests the classical point, and trial `k` takes its point from
`d_(3k-2)` and `d_(3k-1)` and its test from `d_(3k)`. The reference capture places the
block at `LUDUS_REFERENCE_WAVE_SAMPLING_FIRST_DIMENSION` after every vertex's coherence
dimensions; the template places it after its own coherence dimensions. Other dimensions
are unchanged, so classical and wave-aware captures share their paths and differ only in
the redrawn points.

**Cost.** Recording the terms runs the UTD edge walk of the selected operator once per
redrawn point, before next-event estimation, through the template's single solver call
site; it charges no visibility query. The lattice operator adds the UTD edge walk to its
kernel for these terms. Raw `LUHDR01` exports set flag 65536 for `WaveTerms`, which
requires an optical wavelength.

Engine helpers, in `wave_sampling.slang` and the scene interface, let other graphs use
the same proposal:

| Operation | Meaning |
| --- | --- |
| `TryMakeWaveSamplingConnection(scene, receiver, light, out chain)` | The straight connection from the centroid of `light`'s mesh triangle to `receiver`. Evaluate it with `EvaluateWaveEdgeChain(..., isRecordingTerms = true, terms, field)` |
| `MakeWaveTriangleSamplingModel(scene, triangle, terms, wavelengthWorld)` | The triangle's model for the recorded terms; `IsWaveSamplingRejecting` is false for a fallback |
| `SampleWaveSamplingBarycentric(model, classical, draws)` | The rejection procedure over `LUDUS_WAVE_SAMPLING_DIMENSIONS` draws, starting from the classical point |
| `EvaluateWaveSamplingDensityRatio(model, barycentric)` | `rho(b)`: multiply the classical density by it |
| `EvaluateMeshIncidentLight(scene, light, triangle, barycentric, receiver)` | The classical incident proposal of a mesh light at a chosen point of its triangle |

The implementation is original; no code of the authors' noncommercial `wave_tracer`
is incorporated. It adapts the rejection sampling of Shlomi Steinberg and Matt Pharr,
[Wave Tracing: Generalizing The Path Integral To Wave Optics](https://doi.org/10.1111/cgf.70322),
Computer Graphics Forum 45(2), e70322 (2026), Section 5.2.1 (Eqs. 15 and 16), from an
interaction's outgoing direction to next-event estimation's light point, with a
tighter bound, a capped trial count with its exact density, and UTD single-edge terms
for every operator. Thank you to the authors.

Evidence, on an Apple M5 with Metal:

- `wave_sampling_tests.cpp` (`[wave-sampling]`) checks the model on the CPU: the
  characteristic function against Simpson quadrature over the triangle within 1e-10,
  the closed-form `P` against the grid mean of `a(b)` within 2e-4, the density's
  normalization, a 4 by 4 histogram of 400,000 drawn points against `rho`, an unbiased
  estimate through the density, and the classical fallback.
- `reference_compute_tests.cpp` (`[wave-sampling]`) renders the double slit of the
  [diffraction scenes](https://github.com/The-Ludus-Project/Ludus/issues/1611) at their
  5 mm design wavelength: a 4 cm two-sided light shines through two 4 cm slits 20 cm
  apart onto a white wall, with the UTD operator. Classical and wave-aware captures share
  their paths, so the per-pixel differences of their Direct outputs carry only the
  redrawn points; their means are zero within four standard errors in every column and
  over the image. Over the image the difference is -0.00046 ± 0.0012 of a mean of 0.305 on
  the CPU oracle (16 by 8 pixels, 256 samples) and 0.000015 ± 0.00045 of 0.304 on the GPU
  (16 by 64 pixels). The GPU follows the oracle's wave-aware samples within 2.6e-7
  (root mean square 6.5e-8). Over eight seeds at 32 samples, the wave-aware points lower
  the pixel variance by a factor of 1.73 on the CPU oracle and 1.59 on the GPU. They cost
  more per sample: the GPU's efficiency, variance times time, improves by a factor of
  1.39 (0.29 s against 0.25 s per capture), and the CPU oracle's falls to 0.89 (0.47 s
  against 0.24 s).
- The raw-AOV scene (`[wave-sampling]`) runs wave-aware captures with the lattice and
  Fraunhofer operators, and a bidirectional capture with multiple-edge UTD; CPU oracle
  and GPU compute meet the bounds of the classical cases.
- `wave_scene_graph_tests.cpp` (`[wave-sampling]`) cooks the template with the UTD
  operator at a 1 mm optical wavelength, with `WT_WAVE_SAMPLING` `0` and `1`, and renders
  the same double slit at a fifth of its size. Every pixel sees one wall point, so the
  pixels are independent samples. The paired differences have zero mean within four
  standard errors: 0.00017 ± 0.00021 of 0.0128 between the slits' images, which only
  diffraction lights, and -0.0004 ± 0.0046 of 1.03 inside one image, over 32 by 32 pixels
  at 4 samples. The pixel variance falls by a factor of 1.67 between the images and 1.07
  inside one.
- The template's repeated-export check passes 64 runs in a row on Metal.

**Kernel size.** The per-program `ShadeWave` SPIR-V artifact, in bytes, for each operator
(`kernel_linking` `PerProgram`; the runtime package admits at most 2,097,152 bytes per
artifact). Without `WT_WAVE_SAMPLING` the model stage folds away, and every kernel stays
within 6.2 KB of the template before this change. With it, the other optical ray kernel
grows by up to 0.11 MB, to at most 0.73 MB, and the Geometric kernel is unchanged. No
out-of-line helper was added.

| `WT_OPTICAL_CONNECTION` | `WT_BIDIRECTIONAL` | Before | `WT_WAVE_SAMPLING` `0` | `WT_WAVE_SAMPLING` `1` |
| --- | --- | ---: | ---: | ---: |
| `0` (lattice) | `0` | 827,084 | 827,788 | 1,040,668 |
| `1` (UTD) | `0` | 865,216 | 859,040 | 970,592 |
| `2` (Fraunhofer) | `0` | 855,792 | 856,512 | 1,032,712 |
| `3` (multiple-edge UTD) | `0` | 932,520 | 933,224 | 1,044,916 |
| `0` (lattice) | `1` | 1,427,024 | 1,429,308 | 1,582,400 |
| `1` (UTD) | `1` | 1,465,156 | 1,460,560 | 1,512,324 |
| `2` (Fraunhofer) | `1` | 1,455,732 | 1,458,032 | 1,574,444 |
| `3` (multiple-edge UTD) | `1` | 1,532,460 | 1,534,744 | 1,586,648 |

### Spectral optical connections

Diffraction depends on the wavelength, so a white light's fringes separate into
colours. Steinberg and Pharr's Section 3 (*Dispersion and color*) treats wave optics
as spectral rendering, with emission and sensitivity spectra and wavelength-dependent
media; this section declares the integral that the template's `WT_SPECTRUM` `1` and
`ReferenceOpticalSpectrum::Visible` estimate. Each camera channel `c` of a pixel is

```text
I_c = integral over lambda in [380, 780] nm of s_c(lambda) * L(lambda) d lambda
L(lambda) = sum over paths of (product of U[f_i](lambda)) * U[L_e](lambda) * |u(lambda)|^2
```

- `s_c` is the camera's sensitivity: the CIE 1931 2° observer, from Wyman, Sloan and
  Shirley's fit, converted to linear sRGB with negative lobes clipped and each channel
  normalized so that a unit equal-energy spectrum reads white. It is the
  [spectral camera](#what-the-passes-compute) of the Steinberg templates, from one
  owner (`spectral_sensor.slang`, with the CPU twin `spectral_sensor.cpp`).
- `U[x](lambda)` uplifts an authored linear RGB value `x` to a three-band spectrum.
  The sensor reads back `x` within numerical precision when all three computed band
  values are nonnegative. Uplift clips negative bands to zero, so saturated inputs
  can shift. For example, pure red reads back with some green. Each light and
  emissive surface uses the uplift of its authored RGB as its emission spectrum
  `U[L_e]`. The scene format declares no other emission spectra.
  Each `f_i` is a path vertex's classical BSDF weight or a
  glass event's Fresnel weight, evaluated in RGB and uplifted at `lambda`. Products of
  uplifted factors are spectral products, so multiple bounces between coloured
  surfaces differ from the RGB profile's channel products.
- `u(lambda)` is the selected operator's field ratio of the light connection, or of the
  [relayed chain](#relayed-connections-through-glass), evaluated at the optical
  wavelength `W * lambda / 550 nm`. `W` is `WT_WAVELENGTH_NANOMETERS` or
  `OpticalWavelengthWorld`, the optical wavelength of 550 nm light. The scalar wave
  equation is unchanged when all lengths and the wavelength scale together, so a `W`
  above 550 nm renders the colours of the scene shrunk by `550 nm / W`. The UTD
  checks below use this to keep fringe phases exact in binary32.
- Glass relays propagate each leg at `lambda/n(lambda)`, and glass reflects and
  refracts at `n(lambda)`. A `Dielectric` or `ThinDielectric` declares its index as
  `n_d` and an Abbe number, evaluated by the two-term Cauchy equation
  ([dispersive dielectrics](../architecture/renderer-systems.md#dispersive-dielectrics)).
  Glass with a zero Abbe number keeps one index, and RGB transport (`WT_SPECTRUM` `0`,
  monochromatic captures) uses `n_d`.

Each path draws one wavelength, uniform over the 400 nm range, from its own random
dimension (`LUDUS_REFERENCE_WAVELENGTH_DIMENSION` in captures; after every vertex's
dimensions in the template). The estimate is `400 nm * s_c(lambda) * L(lambda)`.
Rough vertices, the camera path, light selection and the connection operators are
unchanged. Only their inputs are spectral. Directional lights and the environment
connect at the path's wavelength too, from their
[distant-source plane](#distant-and-environment-emission). The **Geometric** output samples the same wavelengths with binary
visibility. For wavelength-independent paths and weights with a single nonwhite
factor, its expectation agrees with the RGB profile when that factor's uplift
round-trips through the sensor. The **Transmission** output averages the
connection power over the sampled wavelengths.
The implementation is original. It departs from the paper in three ways:

- **One wavelength per path.** Hero wavelength sampling would multiply the cost of
  the optical connections, which dominate a sample. Colour noise therefore converges
  at the path rate.
- **Uplifted RGB inputs.** Emission and reflection spectra come from the three-band
  uplift, not from measured or analytic spectra.
- **Catalogue dispersion.** Dielectrics declare `n_d` and an Abbe number (two Cauchy
  terms), not measured or Sellmeier spectra.

Evidence for spectral connections, on an Apple M5 with Metal:

- `wave_tracing_parity_tests.cpp` (`[wave-spectral]`) checks that the CPU twin's
  sensor reads a unit equal-energy spectrum as white and uplifted colours back
  within `1e-3`, and runs the Slang camera on the GPU at 16 wavelengths, including
  both sides of the uplift's band edges and clamped band values. The GPU sensitivity,
  colour-matching values, uplift and wavelength draw agree with the CPU twin within
  `1e-5` relative. Its UTD and Fraunhofer sweeps also run the production kernels
  on a slit at 16 wavelengths across the spectrum (scaled from 5 mm at 550 nm), within the
  same `5e-4` field bound as the other connection parity cases.
- `reference_compute_tests.cpp` (`[wave-spectral][wave-utd]`) renders a white-light
  slit fixture: a point light 0.5 m before a 10 cm slit, and a white diffuse wall 1 m
  behind it, at 5 mm for 550 nm light. Each column's RGB, divided by the unobstructed
  geometric capture, is compared with the sensor-weighted spectral integral of
  Fresnel–Kirchhoff slit diffraction. That reference uses 200 midpoint wavelengths
  and Simpson Fresnel integrals, and shares no code with the operators. The bound is four standard errors of the
  one-wavelength estimate, from the same quadrature, plus 0.02 for the UTD operator's
  agreement with Fresnel–Kirchhoff diffraction. The fringes are coloured: the
  analytic red and blue differ by up to 0.230 of the unobstructed power. At 4096
  samples per column the CPU oracle stays within 0.105 of the analytic value (52% of
  its bound). At 65,536 samples per column the GPU stays within 0.025 (39%), and its
  strongest tint is -0.230 against the analytic -0.230. CPU and GPU follow the same
  samples and agree within `2e-5`.
- The raw-AOV scene (`[wave-spectral]`) and the glass-sphere relays (`[wave-relay]`)
  run spectral captures with each operator. CPU oracle and GPU compute meet the same
  bounds as their monochromatic cases; on the raw-AOV scene every radiance component
  agreed within `1e-5`.
- Dispersion: `reference_compute_tests.cpp` and `wave_scene_graph_tests.cpp`
  (`[dispersion]`) render a white strip through a flint prism (pbrt-v4's `glass-F11`)
  with the CPU oracle, the GPU reference and the template. Each column matches the
  analytic spectral integral of the refracted rays that land on the strip within four
  standard errors plus 0.01 (captures) or 0.02 (template), and the columns sweep from
  violet to red. A nondispersive control at the same `n_d` stays white, and RGB
  captures equal the nondispersive glass's bit for bit
  ([dispersive dielectrics](../architecture/renderer-systems.md#dispersive-dielectrics)).
- `wave_scene_graph_tests.cpp` renders the spectral template. A single spectral sample can leave a channel dark where
  the sensor does not respond, so these checks use the channel sum, and the glass-relay case compares image means. The
  unobstructed Optical and Geometric outputs sample the same wavelengths and agree within 1%.

### CPU oracle and validation

Set `ReferenceCaptureDescription::OpticalWavelengthWorld` to a positive wavelength
in metres to select the same connection profile in reference captures. Zero
preserves the geometric reference profile. `ReferenceCaptureDescription::OpticalConnection`
selects `AngularSpectrum` (the default), `UtdEdgeDiffraction` or
`FraunhoferEdgeDiffraction`; an edge operator without a wavelength is rejected.
`ReferenceCaptureDescription::OpticalSpectrum` selects `Monochromatic` (the
default, one wavelength) or `Visible`, the [spectral integral](#spectral-optical-connections)
of the template's `WT_SPECTRUM` `1`; `Visible` without a wavelength is rejected.
Select `CpuOracle` or `GpuCompute` and `UniformArea` light
sampling; incompatible native-query or resampled requests reject explicitly.
`GpuCompute` evaluates these connections only in the `renderer_reference_optical`
kernel: cook it beside `renderer_reference` and pass it to the four-argument
`EnableReferenceRendering`, or an optical capture reports `Unsupported`. See
[GPU-compute reference](../architecture/renderer-systems.md#gpu-compute-reference).
Changing the wavelength, operator or spectrum resets progressive accumulation. Raw
`LUHDR01` exports retain the wavelength at byte 92, optical flag 256 and, for UTD,
flag 2048 or, for Fraunhofer, flag 4096. Flag 8192 marks a `Visible` capture, and flag
16384 a [bidirectional](#bidirectional-optical-connections) one.

The existing scene benchmark accepts an optional final wavelength in nanometres:

```sh
ludus_reference_benchmark COOKED_SCENE 64 32 16 3 cpu 1 550
ludus_reference_benchmark COOKED_SCENE 64 32 16 3 gpu 1 550
```

`LUDUS_REFERENCE_BENCHMARK_OUTPUT` saves raw linear RGB for matched comparisons.
`LUDUS_REFERENCE_BENCHMARK_OPTICAL_CONNECTION=utd` selects the UTD connection and
`fraunhofer` the Fraunhofer connection; `angular-spectrum`, the default, selects the
lattice.
The benchmark retains authored analytic lights and HDR environments. It does not
add lights when the authored scene is dark.

Primitive regressions cover off-axis geometry, clipped extrema and degenerate
rays; BVH queries are compared with brute force. CPU/GPU tests compare region
membership, complex fields and raw reference AOVs. Analytic fixtures test an
unobstructed beam, an opaque screen, the quarter-power half-plane boundary,
cross-opening interference and propagation through two separated regions. A
cooked production-graph regression checks authored lighting and diffraction in
geometric shadow. The Metal compiler boundary preserves emitted SPIR-V
`DontInline` controls for the optical solver, traversal and FFT routines. Keeping
these routines isolated prevents live-state corruption in a merged ray kernel;
before MSL translation the helper gives those functions unique portable debug
names, including scoped Slang names such as `GraphSource0.ShadePolygonalLights`.
Only `OpName` strings change; function identities, controls, instructions and
resource interfaces remain intact. Other helpers retain their inline policy.
The translated helper gate and cooked staircase capture cover this path. The
former manually authored Gaussian-aperture graph remains
a test fixture, with its separate analytic Fresnel and double-slit checks.

The macOS Metal validation uses the existing cooked scenes with their authored
camera, geometry, reflection materials, alpha/normal/emission maps and lights.
Raw linear RGB comparisons at 550 nm and three surface vertices give:

| Scene | Triangles | Capture | RGB RMSE | Maximum component difference |
| --- | ---: | --- | ---: | ---: |
| staircase2 | 28,815 | 64 × 32, 16 spp | 0.000552 | 0.0324 |
| Bistro | 2,838,960 | 32 × 16, 8 spp | 0.0000256 | 0.000788 |
| Sponza | 3,747,018 | 32 × 16, 8 spp | 0.000000000813 | 0.0000000152 |

The scene checks admit RMSE below 0.001 and relative mean radiance difference
below 0.1%; these are numerical comparisons of matched inputs, without denoising
or temporal reuse. Rare float32 surface-path branch differences prevent a uniform
per-pixel bound as tight as the analytic field fixtures. Sponza's authored mean
radiance is about 0.000000882, so that capture mainly establishes geometry and
material compatibility, not a strong illuminated diffraction test. The small
analytic and authored-point-light fixtures establish nonzero diffraction and
cross-opening interference. The graph scene adapter also retains zero-area primitive diagnostics and shares
camera-relative inversion with the deferred renderer, so a distant conventional
camera is admitted without changing its authored view. Local Metal evidence does
not qualify physical Vulkan, browser or editor interaction paths.

`wave_tracing.hpp` also exposes allocation-free Gaussian moment propagation
(Eqs. 20–21) and a float64 Fresnel aperture oracle. These retain independent
numerical checks; an aperture-only result does not establish scene capability.

### Check a diffraction render's power budget

Render an absorbing mask and an unobstructed control with the same source,
camera and uniform Lambertian receiver on a world XY plane. Use a finite beam
and frame a receiver large enough to capture it and the diffracted lobes. The
receiver must fill the image and have the same reflectance in both scenes.
Exclude other surfaces from the camera view and disable environment light,
receiver emission and indirect lighting. Choose the radiance output and turn off
debug colouring. Use the [capture workflow](editor-workspace.md#capture-the-render-graph)
to export completed scene-linear `.luhdr` or `.lurgcap` files.

Supply the fraction of incident power that passes through the mask, determined
independently from illumination on the aperture plane. Integrate the incident
irradiance over the openings and divide by its integral over the whole beam.
A straight half-plane through the centre of a symmetric beam gives 0.5. The
physical width of a slit alone does not determine this fraction.

```sh
python3 scripts/check-render-power masked.lurgcap open.luhdr \
  --receiver-z -1 --channel red --expected-fraction 0.5 --tolerance 0.01
```

The tool projects the pixel corners onto the receiver and sums scene-linear
radiance times the resulting world-space pixel area. On a uniform Lambertian
receiver, reflected radiance in a channel is incident irradiance times the same
reflectance over pi in both captures, so this factor cancels in the power ratio.
Choose a channel with signal in the open capture. The JSON report gives the measured
and expected fractions of open power and the signed residual. A tolerance of
0.01 allows one percentage point of open power on either side of the expected
fraction. Exit codes are 0 within tolerance, 1
outside it, and 2 for invalid inputs.

The border fraction reports the share of measured power in the outer 5% of rows
and columns on each side, rounded up to whole pixels. Widen the camera and
receiver until the integrated fractions stabilize, and verify convergence with
resolution and sample count. The budget covers the framed receiver and uses
one radiance value per pixel. See [Steinberg et al., *A Free-Space Diffraction BSDF*,
supplemental Eq. S1.4](https://research.nvidia.com/labs/rtr/publication/steinberg2024diffraction/steinberg2024_fsd_supplemental.pdf).

To locate excesses and deficits, add a third capture using **`--expected-capture`**.
Use an independent expected diffraction pattern for the same mask, source,
receiver, camera and resolution, exported as a completed linear capture. The
unobstructed control sets the overall scale. The expected diffraction capture
sets how the transmitted power should be distributed.

```sh
python3 -m pip install Pillow
python3 scripts/check-render-power masked.lurgcap open.luhdr \
  --receiver-z -1 --channel red --expected-fraction 0.5 --tolerance 0.01 \
  --expected-capture expected-masked.luhdr --heatmap residual.png
```

The tool scales the expected pattern to the independently supplied transmitted
fraction. Each pixel's residual is the difference from that pattern times its
receiver footprint area, divided by the open capture's integral. Orange is
excess, blue is deficit, and black is an exact match. The brightest colour in
each report uses a common scale for both signs, set by the largest absolute
pixel residual. The JSON gives this scale, the locations of the strongest
excess and deficit, and their totals across the image. Their difference is the
whole-image residual, so a passing power budget can still have visible
mismatches. The unscaled integral of the expected capture is reported for
checking its original normalization. Omit `--heatmap` to get the spatial
numbers without Pillow.

## Use the forward-lit template

Choose **New Render Graph → Template → Forward lit**, or create an editable package:

```bash
ludus render-graph new graphs/Forward --template forward-lit --output offscreen \
  --renderer-static --profiles metal wgsl
```

Use `spirv wgsl` for Vulkan. The package's shared RenderSize uses the current view
extent. Its Graphics Pipeline consumes the complete Scene bundle and produces
linear RGBA8 color with conventional Depth32 depth. It requires portable raster,
sixteen vertex attributes and the renderer-authored material binding/uniform limits;
it does not require ray tracing. Unsupported profiles reject preparation explicitly.

The technique opts into `"scene_interface": {"version": 1, "profile": "ForwardLit"}`.
The two editable shader functions use the renderer-authored `Input`/`Varying` types:
`VSMain` calls `VertexMain`, and `PSMain` calls `FragmentMain`. The builder captures
those engine functions and dependencies through the installed renderer recipe
manifest, with cache identities and stale-input checks. This initial profile has
one opaque ColorAndDepth technique with one pipeline recipe. Additional resource declarations or changes
to its engine binding/vertex ABI require a separately qualified profile.

Submit meshes, instances and `SceneShaderInputs` through `RenderGraph::Update`.
The existing editor World extraction already supplies these inputs. Material
slots and per-instance overrides resolve before drawing; each nonempty slot becomes
an explicit draw. Mesh normals are required. Base-color, packed normal/roughness/
metallic and emission maps use the existing authored material evaluation. Constant
and HDR environments reuse Renderer lighting/environment preparation. Fixed source
mip zero is used for these scene maps; this does not introduce texture streaming.
Base texture alpha and the material cutoff control masked coverage in the
color and depth attachments. The forward profile evaluates the authored strand
direction for [hair cards](../architecture/renderer-systems.md#raster-hair-cards).
Unassigned slots use the neutral material. Invalid references, error
materials, transparent coverage and missing normals reject the candidate.
The previous drawable scene remains available while a replacement is pending or fails.

The template connects **Baked Lighting** from **Scene** to its forward raster
subgraph. Disconnect the wire and rebuild to preview realtime diffuse only.
With the wire connected, the native editor supplies the World's ready
[always-on surface charts](editor-workspace.md#baking-always-on-lights).
Forward scene preparation checks each placement and chooses a separately
compiled chart fragment for matching draws. A chart samples incoming diffuse
irradiance and replaces realtime diffuse for the covered lights. The material
still supplies albedo and live specular. Ordinary draws use the realtime
fragment, which has no chart texture binding. The first profile requires all
forward raster passes in a configuration to agree on the bake connection. A
depth-only prepass has no lighting and is exempt. The `ClusteredForward`
profile does not accept the connection.

The SDK accepts the same typed chart inputs through `SceneShaderInputs`.
Callers supply charts matching the submitted scene revision and item order.
The editor owns its on-disk chart format. The engine's default deferred graph
reads the same charts through its own G-buffer fragment
([Baked lighting: probe GI and surface charts](#deferred-baked-probe-gi)).

Direct lighting uses L4's declared selection: validate at most 128 unique sources,
then retain the eight smallest source identities. `GetReport().Resources.DroppedLights`
reports omitted sources. Emission is visible on the emitting surface; this profile
does not generate area-light proxies, indirect illumination or shadow maps.
Linear RGBA8 clips values above one. Consumers own tone mapping/output encoding;
ordinary raster navigation remains independent of path tracing.

A private graph/device-local scene resource owner shares exact mesh/texture
incarnations across instances, passes and replacements. It compares complete copied
content and texture descriptors, including row-normalized texels; caller addresses
and fingerprints never establish equality. Current and pending scenes pin their
assets independently. Idle cached assets may be evicted under pressure; Renderer
and RHI retain outstanding submitted uses after logical release. The cache admits
128 MiB of CPU identity-copy payload across current, pending and idle assets;
one preparation key can additionally use up to 128 MiB of scratch. Metadata,
material preparation and HDR preprocessing are separate allocations. HDR preparation
has a 384 MiB CPU budget per retained generation, enough for a 4096×2048
latitude/longitude source, its sampling distribution and temporary encoding.
The caller's borrowed/copy-in pixel array and pending/retained generations are
additional storage. Device GPU/upload limits remain
independently enforced by RHI. Count/byte exhaustion rejects replacement.

For camera-only updates, retain the existing `contentRevision` promise, or provide
a fully nonzero `RenderGraphSceneRevisions` record for geometry, instances, materials,
lights and environment. Unchanged domain identities and coverage policy permit
camera-only preparation. All-zero domains preserve the legacy behavior; partial
records reject. Changing a domain stages a new generation and still permits exact
mesh/texture reuse. Domain identities are caller promises, not change detection.
`GetReport().Resources` exposes cumulative created/reused mesh/texture counts;
these are logical cache acquisitions, not driver allocation or GPU completion metrics.

The installed [forward consumer](../../tests/sdk_consumer/forward_lit.cpp) cooks
this same canonical template, renders a scene and replaces its material while
checking mesh reuse. The template is owned by
[Renderer's source package](../../modules/graphics/renderer/render_graphs/forward_lit/main.lurender.json).

## Prepare point features and neighborhoods

The engine provides native SDK preparation APIs for point-based/neural rendering.
The portable Light Transformer encoder, query decoder and executable template are
available below. The existing authored scene-compute limits described above
remain in force; encoder dispatches use a prepared compute prefix. General preprocessing uses
[prepared RHI workloads](fullscreen-rendering.md#prepared-buffer-only-workloads-and-caches)
and shares their device, dependency and completion ledger.

`<ludus/graphics/renderer/surface_points.hpp>` exposes
`PrepareSurfacePointCloud(scene, sampling, output)`. Supply a complete static
`RenderGraphSceneDescription` with the material interface and explicit point-count,
attempt and logical memory budgets. Preparation reuses ordinary scene admission,
transforms, material assignment, texture filtering, vertex color, normal mapping,
emission and alpha coverage. It samples triangles by transformed area and samples
uniform barycentrics, rejecting masked holes within `MaximumAttempts`. Equal inputs
and seed replay the same points without camera/time dependence. It does not trace
transport, prune occluded surfaces, normalize for a specific model or generate
analytic/environment light samples. Those sources remain separate authored inputs.

The output contains World positions/normals and linear albedo/emission, source
identities and source generation. `ProposalAreaWorld` is triangle area before
mask rejection, not the normalization of accepted masked samples. Fully masked
geometry can exhaust any attempt budget. On failure the previous cloud survives;
reduce Count, raise the exhausted budget, or repair geometry/coverage as appropriate.
The memory budget covers candidate logical scene/output/sampling storage, excluding
old caller-owned output, allocator capacity slack and driver memory.

Build `FoundationGeometry::PointSearchTree` over embedding anchor positions, then
cook `renderer_point_neighbors` with `ludus_compile_renderer_shaders`.
`PreparePointNeighborWorkload` uploads that tree plus query positions and prepares
a buffer-only compute workload. Its result allocation is
`POINT_NEIGHBOR_RESULT_BUFFER`, containing query-major `PointNeighbor` records:
original anchor indices and squared World distances. Query counts need not be
multiples of the workgroup width. The preparation helper validates uploaded counts against every bound range;
the kernel bounds dispatch IDs and traversal against those trusted counts and uses `ABSENT_POINT_NODE` on malformed tree/query failures; a model decoder must
reject that sentinel before gathering embeddings. The CPU tree is qualified
against exhaustive distance sorting; GPU regression compares the portable recipe
against the CPU query. Physical backend qualification is reported separately.

### Decode trained Light Transformer queries

`<ludus/graphics/renderer/light_transformer.hpp>` implements the released model's
128-dimensional, six-block query decoder. Cook `renderer_light_transformer_decoder`
with the installed `ludus_compile_renderer_shaders` helper. The decoder, the encoder and the
encoded-query recipes are LUSL (`renderer_light_transformer_*.lusl`, sharing
`renderer_light_transformer_decoder.luslh`); the renderer binds each by its generated slot table. The implementation uses
ordinary float32 compute and point-tree queries on Metal and Vulkan. It includes
both query MLPs, inference BatchNorm folding, LayerNorm, vector attention over the
32 closest anchors, residual/feed-forward blocks and Softplus. Value projection
consumes the **projected keys**, matching the released network. Keys are processed
in two tiles so the declared group-shared arrays fit the Vulkan minimum 16 KiB;
128 invocations cooperate on each query. Metadata/tree and feature packets keep
the shader within four storage-buffer bindings. Dispatch uses a two-dimensional group
grid when the query count exceeds the device's X dispatch limit.

Adapt an externally supplied checkpoint with the optional offline tool:

```sh
python scripts/export-light-transformer /path/to/checkpoint.ckpt \
  --decoder-output /path/to/model.decoder.lltd
```

The tool requires PyTorch 2.6+ and NumPy 2+ in its own environment. The SDK installs
it at `lib/cmake/Ludus/render_graph/export-light-transformer.py`, with its shared
layout beside the renderer shader recipes. Neither package enters the engine
runtime. The adapter accepts a tensor-only state dictionary or a `model` dictionary,
with a consistent optional `module.` prefix. It checks every consumed tensor's
shape, finite values and running variance, and rejects unexpected decoder tensors.
It always uses restricted `weights_only` loading. Only the published checkpoint's
verified SHA-256 enables its narrowly enumerated NumPy optimizer-metadata types;
other checkpoints must load through the ordinary restricted tensor path. An export
failure preserves an existing destination file.

The decoder asset is little-endian. Its eight uint32 header words contain magic
`0x44544c4c`, version `1`, the exact packed scalar count, then five reserved zero
words. The payload contains finite IEEE binary32 parameters in the shared
`light_transformer_layout.h` order: folded query affines; for each block, attention
and feed-forward LayerNorm scale/bias, Q/K/V matrices, position MLP, attention MLP,
attention output affine and feed-forward MLP; finally the RGB output affine.
Affine weights use `[output,input]` row order followed by biases, except bias-free
Q/K/V. This layout is an inference asset, not a Python checkpoint or optimizer dump.

Read it with `ReadLightTransformerDecoderWeights`, then call
`PrepareLightTransformerDecoder` with the parameters, `LightTransformerAnchor`
records and `LightTransformerQuery` records. Positions must already use the
**same model coordinate system** as the encoder. Normals must be nonzero and
finite and are normalized during preparation; albedo is linear RGB in `[0,1]`.
Anchor latents must be genuine, finite encoder outputs; raw scene features or
zero-filled latent arrays do not implement the paper. Equal-distance neighbors
use original anchor index order, making the adapter's tie convention explicit.

Preparation validates storage/dispatch limits before allocating query scratch,
consumes source borrows synchronously and preserves an empty workload on failure.
Run its ordered graph through the RHI. `LIGHT_TRANSFORMER_RESULT_BUFFER` contains
query-major float4 predictions (raw network RGB, reserved W zero). For the
diffuse irradiance model, reconstruct outgoing radiance as
`emission + albedo * prediction / PI`. No GPU readback is required to consume that buffer through subsequent GPU
work. This standalone helper uploads CPU-provided latents and query records. The
encoder and template below keep scene latents on the GPU.

The regression fixture uses an independent PyTorch calculation, synthetic
parameters and stable distance sorting, with absolute tolerance `1e-5` plus
relative tolerance `1e-4` on raw RGB. A local checkpoint qualification uses the
same fixture generator's `--checkpoint` option and supplies its output through
`LUDUS_LIGHT_TRANSFORMER_TEST_FIXTURE`. No released weights or upstream scene data
are stored in those fixtures. Decoder agreement on supplied latents does not establish full-scene GI quality
or interactive performance. No CUDA, vendor-specific tensor API, training runtime
or upstream weights are bundled.

`RenderGraph::GetPersistentBuffer` borrows a stable graph-owned Buffer allocation
and capacity for prepared compute producers/consumers. Use it as a workload
buffer's `External` input, keeping the graph alive. A wired authored scene-compute
pass can consume GPU-produced data through `GraphBuffer0/1`. Calls during pending
scene/attachment replacement, open recording or unfinished graph production return
`NotReady`. Reacquire and rebuild external bindings after pixel-buffer resize or
graph replacement. Submit external work through the RHI and build the consuming
graph after that accepted write so its imported revisions/dependencies are current.
The caller coordinates these generations; the borrowed handle grants no ownership
and never authorizes writes into a pending cache candidate's active generation.

The point-feature motivation follows Bing Xu, Mukund Varma T, Cheng Wang,
Tzu-Mao Li, Lifan Wu, Bartlomiej Wronski, Ravi Ramamoorthi and Marco Salvi,
*A Generalizable Light Transport 3D Embedding for Global Illumination*, SIGGRAPH
2026, section 3.2 ([paper](https://arxiv.org/abs/2510.18189)). The implementation follows the released inference architecture; the numerical
and scene limitations below are explicit parts of this adapter.


### Encode a trained scene and use the Light Transformer template

Create an editable native template with the CLI or choose **Light Transformer**
from the editor graph canvas template menu:

```sh
ludus render-graph new /path/to/graph --template light-transformer \
  --output offscreen --profiles metal spirv
python scripts/export-light-transformer /path/to/checkpoint.ckpt \
  --model-directory /path/to/graph/light_transformer \
  --world-units-per-model-unit <fixed-training-scale>
```

Use the same fixed scale as the checkpoint's training dataset, in World units per
model unit. Paper appendix A.3 translates each scene by its minimum and divides
by a **dataset-wide constant**. Ludus never fits each scene independently to a
unit cube. The consulted release does not provide an authoritative numerical
value for that constant; the template leaves it unset rather than inventing one.
A scene extending beyond that fixed extent fails with a repair diagnostic.

Export validates both networks before writing. It writes versioned little-endian
`encoder.llte` and `decoder.lltd`, then `model.json` with asset SHA-256 identities,
scale, seed, surface point count, GPU buffer budget, independent CPU surface
preparation budget and sampling attempt limit. Keep all three files together.
The editor verifies those identities before staging a candidate; a partial export
cannot silently pair different models. These external assets are not authored
shader sources and are not bundled with Ludus or downloaded at preview time.
The editable template includes only a setup placeholder. Preserve the model
subdirectory when moving the graph package. An installed SDK consumer supplies
`LightTransformerModelDescription` to `RenderGraph::Initialize` or activation
`Stage` when `RenderGraphPackage::HasLightTransformer()` is true.

`<ludus/graphics/renderer/light_transformer_encoder.hpp>` exposes the standalone
encoder. Cook the `renderer_light_transformer_encoder` recipe and call
`PrepareLightTransformerEncoder` with finite model-space position, normal, albedo
and emission records. The CPU prepares farthest-point samples, exact neighbors,
sparse voxel pairs, serialization orders and pooling maps. Both scene MLPs,
neighbor encoders, sparse convolutions, all 22 Point Transformer V3 blocks,
hierarchical pooling/unpooling and final feature gathering execute on the GPU.
Every kernel shares one prepared program; only descriptors and dispatch records
vary. Weight chunks stay below Vulkan's minimum storage-buffer range guarantee.
The algorithm uses binary32 compute, four storage bindings and bounded shared
memory, with no subgroup-width or floating-point atomic requirement.

Sparse preparation counts the points in each occupied neighboring voxel before
allocating pair storage. The encoder checks the total logical bytes for aligned
weight chunks, dispatch records, topology and the activation arena against
`maximum_buffer_bytes`. If the estimate exceeds that budget, the native Editor
shows both byte counts and keeps the presented frame. Reduce `scene_points` and
preview again. CPU scratch for sorting and row counts is measured independently
of this GPU budget. Within budget, the encoder writes the original point index
and kernel offset directly into the final topology buffer in stable order.

Run `ludus_light_transformer_render_tests "[occupancy]"` for the matched-count
append and two-pass comparison. It reports monotonic elapsed times, container
allocations and peak live array capacity for one sparse table. The measurements
exclude the input coordinates, allocator metadata, and other encoder stages.
The full encoder test reports host-observed GPU submission-to-completion time.
To exercise the public encoder against an installed native SDK, configure
`tests/sdk_consumer/light_transformer` with the SDK and Catch2 on the CMake
prefix path, build, and run CTest in that build directory. The consumer checks
the generated weights against the independent CPU oracle and checks preservation
of the caller’s encoding after budget rejection.

The following macOS arm64 Development measurements use 256 anchors and seven
runs per fixture. Times are medians in microseconds on a shared build host.
Spread places one anchor every four voxels, concentrated places all anchors in
one voxel, and adjacent distributes them equally among four consecutive voxels.

| Occupancy | Kernel width | Pairs | Topology bytes | Peak CPU bytes, append / two-pass | Append µs | Count µs | Fill µs |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Spread | 3 | 256 | 3,076 | 8,196 / 7,172 | 306 | 274 | 244 |
| Spread | 5 | 256 | 3,076 | 8,196 / 7,172 | 1,245 | 1,402 | 1,516 |
| Concentrated | 3 | 65,536 | 525,316 | 791,556 / 529,412 | 596 | 27 | 81 |
| Concentrated | 5 | 65,536 | 525,316 | 791,556 / 529,412 | 1,035 | 25 | 31 |
| Adjacent | 3 | 40,960 | 328,708 | 791,556 / 332,804 | 425 | 29 | 26 |
| Adjacent | 5 | 57,344 | 459,780 | 791,556 / 463,876 | 1,237 | 41 | 47 |

Each two-pass fixture allocated twice during counting and once during fill.
Appending allocated eight times for spread input and sixteen times for either
clustered input. Reusing counts gives exact allocation and checked admission.
The second neighborhood lookup costs time on spread input. For clustered input,
copying identical rows within each voxel reduces fill time. All six fixtures
matched the previous row starts and pair words byte for byte. A 5,000-anchor
single-voxel count described 25,000,000 pairs in 550 µs using 100,004 bytes of
array storage, before allocating any of the 200,000,000 pair bytes.

`LightTransformerEncoding::Workload` buffer 3 contains a packet prefix with its
World-to-model transform, point-search tree, positions and 128-channel GPU latents.
`PacketBytes` excludes scratch. Optional decoder parameters make that packet
self-contained for the template. Run the encoder before its consumers.
`PrepareLightTransformerEncodedQueries` prepares cooperative batched decoding
against that packet; `PrepareLightTransformerPacketQueries` accepts a packet
borrowed from a completed graph frame. Neither helper reads latents back.

The template samples the selected World's material-aware surfaces deterministically
(20,000 points by default, twice reduced by FPS to 5,000 anchors), encodes them
on its first accepted frame and after scene changes, and reuses the packet for
camera-only updates. The encoder and visible-surface decoder share one ordered
GPU graph and resource dependency ledger. The decoder traces the authored World,
queries its visible surfaces and reconstructs diffuse outgoing radiance with
mesh emission. Pending or failed candidates preserve the last drawable image.
The template's declared 8 MiB embedding buffer admits its maximum packet; smaller
authored capacities fail with the required byte count and a concrete repair.

This first template admits typed diffuse materials with zero metallic response,
complete material assignments, mesh emission, and no analytic lights or environment
illumination. Unsupported inputs fail explicitly. It evaluates per-pixel queries
at one eighth the viewport width and height by default; edit the graph's render
size for other quality/cost tradeoffs. Serial surface decoding prioritizes the
existing graph callback ABI and portability. Interactive performance and trained
full-scene image quality have not been qualified.

The numerical policy is deterministic fixed Morton/Hilbert and transposed orders,
no inference dropout, stable original-index distance ties and binary32 attention.
The upstream implementation shuffles orders and uses half-precision FlashAttention.
Duplicate sparse voxels sum all indexed point contributions; upstream sparse
runtime duplicate-index behavior is not a bitwise contract of this adapter.
The released FPS near-origin exclusion is retained. These choices may change
predictions relative to an upstream CUDA execution.

The default CPU PyTorch oracle fixture has procedurally generated weights and
exercises all encoder stages without shipping trained assets. A local released
checkpoint comparison on Metal passed all 128 latent channels at 32 anchors with
absolute tolerance `5e-4` plus relative tolerance `5e-4`; it compares an independent
CPU inference calculation using the declared ordering/precision policy, not the
vendor sparse/FlashAttention runtime. A larger 4,100-input/1,025-anchor trained
comparison also passed every channel with the same tolerance, including a partial
1,024-point attention patch. Hilbert codes were separately checked
against the authors' serialization. End-to-end regressions compare template
surface output against cooperative packet decoding and retain the old scene after
failed replacements. Metal execution and SPIR-V compilation are distinct evidence;
Vulkan device execution must be qualified on the corresponding native batch runner.
