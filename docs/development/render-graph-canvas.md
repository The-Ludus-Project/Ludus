# Edit graphs on the canvas

Add, connect, arrange and inspect nodes in the Render Graph document.
See [Save, validate and build render graphs](render-graph-authoring.md) for other render graph tasks.

## Author pipeline nodes

The node type picker offers **GraphicsPipeline**, **ComputePipeline** and
**RayTracingPipeline** for GPU work. Scene, Camera, Target, RenderSize, Subgraph, Export and
Present remain supporting nodes; OutputSize is the final-resolution provider. A new pipeline has no inputs, outputs or shader
assignments. It is an editable draft, not a ready rendering pass.

Double-click the pass to open **Details** or select it in Properties.
**Read Inputs** declares resources and values the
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
There is no **Apply Pipeline** button. **Build & Preview** builds the accepted
graph and shader drafts together. **Save** publishes the package. Removing a
writable row removes both ports. Disconnect affected links before removing,
renaming or changing the type of a connected port. A rejected edit preserves
the draft and identifies the affected endpoint and repair. Duplicate or invalid
port names are explained beside the controls; graph validation names missing
connections and incompatible output/input pairs with concrete repair actions.
Undo restores the complete record and document version. Double-click any ordinary
node to open **Details**. Like Properties, Details also edits the draft while a
build runs or while an external source conflict is unresolved. **Save** still
refuses to replace a file that changed on disk. Details closes if an external
change removes its node.
A pipeline's clickable parts are **Read Inputs**,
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
receives a unique name from the node and shader IDs, such as `Shader_edges_trace`;
a row whose ID repeats the node's ID gets `Shader_edges`. The new file takes that
name without the `Shader_` prefix (`edges_trace.lusl`). To put new files in a
folder, type or pick a package-relative folder such as `passes/edges` in the
folder box beside the language before clicking **Add**; an empty box (shown as
*Package root*) keeps them beside the manifest. The box lists the
folders that already hold shaders and starts at the folder of the node's first
shader. **Save** creates a new folder. Program IDs belong to the root
shader manifest and are shared across all imported graphs and configurations;
graph-local node names do not create separate program namespaces. Generated names
choose an available suffix on creation and shader-row rename, including when a
source file already occupies the suggested name.

In **Properties** or the node’s **Details** dialog, select a row in **Shaders**.
The fields above the table show the **Program ID**, **Entry point** and **Source file**
for that stage, including any active program override. You can copy each value.
Choose **Open Entry Point** to jump to the function this pass uses, even when
several programs share one file.

- Choose **Entry point** to assign a compatible function from the current shader
  draft. The list matches top-level definitions by return type, parameter types
  and directions, and stage attributes. It skips prototypes and overloaded names.
  The editor reuses a matching program or registers a new one for this row.
  Other rows keep their assignments. If an option selects the program, change it
  under **Options** first.
- Choose **Add Entry Point…** to name a function. The editor appends a starter
  implementation with this stage’s interface to the same file and assigns it.
  Use **Open Entry Point** to edit its body. A normal build checks the result.
  For macro-generated or conditional definitions, move the macros to an include
  and keep the entry definition in the selected file.
- **Unassign** removes the selected shader row and keeps its program and source.
  **Remove + Clean Up** can also reclaim unused, untouched generated drafts.
- **Delete Entry Point…** lets you pick a compatible function in this file.
  Review the function, file and manifest before choosing **Delete Function**.
  Deleting the current function also removes this row. If another pass, option,
  technique or manifest still uses it, inspect **Used By** and reassign those
  references first. Other possible calls or ambiguous definitions also block
  deletion. The file and its other functions stay in place.

Each accepted action is one **Undo** or **Redo** step. **Save** publishes the
edited shader, manifest and graph together.

Rejected edits show their cause and repair instruction above the fields
in **Details**, preserving the accepted draft. To share a shader, enter an existing
program name with a matching stage. New sources appear immediately in **Source**;
**Save** writes them beside the manifest. Creation, manifest registration and node
assignments form one undo step. Completing an executable graphics or triangle ray
pipeline also registers its technique and pipeline recipe in the root manifest
in that same undo step, including pipelines in imported subgraphs. Recipe edits
retain existing recipes. Graphics passes in the same package can select different
vertex/fragment programs, including separate functions in one `.slang` source.
The editor registers an independent technique within the material/mode family
when a pair differs. Legacy Raster assignments remain unchanged. To share a file,
assign the same program ID on both rows, then pick a different **Entry point**
on one row. The compiler preserves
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

The optional [line visibility](render-graph-scene-shaders.md#find-the-visible-parts-of-a-segment) budget,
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
fields. See [scene-aware ray shaders](render-graph-scene-shaders.md) for callback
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
| `invocation` | Graphics mode, vertex layout, material family and Scene/View input names; compute dispatch `dimensions`; scene compute and ray launch `dimensions` as `"ColorTarget"` or explicit `[width, height, 1]`, plus optional [`traversal`](render-graph-ray-passes.md#reuse-ray-callbacks-in-compute-pipelines) (`NativeQuery`, `TriangleLoop` or `ComputeBvh`) |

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
[authored ray profile](render-graph-ray-passes.md). A Compute Pipeline
with a Scene input executes as a [scene compute pass](render-graph-ray-passes.md#author-scene-compute-passes)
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

The compact editor strip exposes **Edit**, **Font**, text size in points, **Wrap**
and indentation **Guides**, plus the caret's line/Unicode-scalar column and a
clickable diagnostic count. Text defaults to the system monospace font at 13
points; font, size (8–32 points), wrapping and guides persist for subsequently
opened editor views. **Font** lists the fixed-width fonts installed on the
computer; proportional fonts are left out because column selection and aligned
comments need equal character widths. If a chosen font is later uninstalled, the
Editor uses the system font until it returns. Ludus ships no code font, so
install one under its own license. These are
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
| Format shader document | Ctrl+Shift+I |
| Format selection or statement (LUSL) | Alt+Shift+F |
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
`luslc` offers the [LUSL fixes](../modules/tooling/shader-language.md#fixes); one that changes what the
shader computes shows its change first, with **Cancel** as the default. The
pinned `slangd` offers no code actions yet. **Go to Declaration**, **Go to Type Definition** and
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

#### Format shader source

In a LUSL or Slang source, put the caret in a statement and press Alt+Shift+F, or
choose **Format Selection or Statement** in the source context menu. With a
selection, the command formats the complete statements or declarations in it.
With several cursors, it formats each one's statement. **Format Document** formats
the whole file. Both keymap profiles use these shortcuts, and you can change them.
The commands work the same in the source view, in shader tabs and in shader files
opened from the Project Explorer.

Only the space between tokens changes. Each cursor and selection stays with its
code, folds and scroll position are kept, and one Undo restores the previous
layout. The two commands leave the file on disk unchanged.

When a selection starts or ends inside a statement, nothing changes and a menu
opens at the selection. **Expand to Statement** and **Select Enclosing
Declaration** highlight what they would format; choose one, or press Escape.

![A selection of two arguments, the whole call highlighted, and a menu with Expand to Statement, Select Enclosing Declaration and Format Document](../assets/editor/format-repair-menu.png)

![The same call after Expand to Statement: its arguments fill the line and the next statement is unchanged](../assets/editor/format-repair-result.png)

Formatting a read-only generated source shows a button that opens the file it
came from.

LUSL formatting is built in. Slang formatting needs the native desktop editor and
the pinned `clang-format` version in `config/tool_versions.json` (currently
23.1.3). Ludus tries the build toolchain, then `clang-format-23`/`clang-format` on
PATH; **Choose Formatter...** selects an executable explicitly. The process
verifies its version before formatting. The project's `.lusl-format` or
`.clang-format` sets the style, and the Ludus preset applies without either. See
[Format Slang](../modules/tooling/shader-language.md#format-slang) for the style
order, protected regions and the same command in the SDK.

Slang formatting runs asynchronously. Continuing to type makes the result stale;
switching source or project cancels it. If only the cursors moved, a layout is
still applied to the statements you asked for, but a refused selection reports its
reason without a menu. Repeating the command during a run formats the newest text
once that run ends. Failure, timeout, incomplete parse or output beyond document
limits preserves the source.

Ordinary edits convert only inserted UTF-16 ranges to UTF-8; whole-source byte
copies use implicit sharing until changed. Tree/interface/watch refreshes remain
debounced. Source editing itself requires no compiler or language server.
Extreme single-line files remain a known Qt layout performance limit; the
ordinary-line and plain-Qt comparison probes are opt-in `[.benchmark]` tests in
`ludus_code_editor_tests`.

##### Automatic shader formatting

In the desktop editor, right-click a shader and open **Automatic formatting
(LUSL)** or **Automatic formatting (Slang)**. These preferences are personal
and independent for each language. Start with **Modified functions** if you
want to keep reviews focused on the code you changed.

| Format on Save | What changes |
| --- | --- |
| Off (default) | Save your text as written. |
| Modified regions | Format edited statements and adjacent assignment rows in the same alignment group. |
| Modified functions | Format changed functions, structures and global declarations, including their attributes and leading documentation. |
| Entire document | Format the whole edited source. |

Save compares the draft with the last successful save or accepted load. Undoing
all edits or deleting a whole function leaves the surviving functions alone in
the two modified scopes. A graph save covers dirty shader files even after you
close their tabs. If a style error, incomplete statement or timeout prevents
formatting, **Saved without formatting** means the editor wrote your original
draft. Fix the reported problem and run **Format Document** to retry. A disk
conflict still requires resolution before the editor can write.

Enter continues a documentation prefix or indents a hanging call locally.
Enable **Format statement on ;** or **Format block on }** to request a
background edit after a short typing pause. These switches start off. The
editor ignores loop separators, comments, strings, initializer braces and
pasted punctuation. Keep typing to supersede a pending edit. Undo reverses
a finished background edit separately from the keystroke.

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
workflow](render-graph-ray-passes.md#size-an-ordered-buffer-from-a-shader-struct), which also accepts
structs already declared in ordered Slang shader programs.

### Rename or move a shader file

A program ID and its source file are separate names. The manifest `source` field
holds the file's package-relative path, which may be in any folder below the
package root.

1. Choose **Rename or Move File…** from one of these places. In a pipeline's
   Shaders table (Properties or the canvas **Edit Node…** dialog), select a row
   first. In **Code**, use the **Source** menu. In **Project**, right-click the
   shader file and choose **Rename or Move...**.
2. Enter the new package-relative path, such as `passes/edges/edge_table.lusl`,
   and click **Move**.

The Editor updates the moved file in one undoable step, and **Save** writes the
new file and removes the old one. The update covers every program `source` and
Buffer `shader_struct.source` that names the file. It also covers each package
`#include` or `extern slang` that reaches the file, and the moved file's own
includes. Comments, line endings and other includes stay unchanged. The suffix
must stay the same; to change the language, create a new program.

The build resolves an include only in the including file's folder or below. A
move is refused when an include would then need `..`. The message names the
including files and the fix: move the file into or below their folder, or move
those files too. A move is also refused when another file in the draft or on
disk already has that path, or a name that differs only in letter case.

When you rename a program, its file is renamed too, but only while the file
still has the generated name (or the older `shader_<program>` name). A file you
named yourself keeps its path.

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
| Choose a snippet | Opens **Apply Configuration Template** with that snippet selected, so you still name the configuration and confirm any budget increase. Snippets: ReSTIR DI, Tiled vbuffer NEE, [Compute ray tracing](render-graph-templates.md#use-the-compute-ray-tracing-template), [Simple triangle loop](render-graph-templates.md#use-the-simple-triangle-loop-template), Visibility buffer + depth, Opaque material resolve and Visibility + secondary rays |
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
| Right-click any node → Disable Node | [Disable or re-enable the node](#disable-a-node) in one undoable edit, keeping its settings and wires |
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
| ComputePipeline, GraphicsPipeline or RayTracingPipeline | A required **Read Input**. Connected shaders read it through the generated `Resources` parameter ([example](render-graph-ray-passes.md#read-a-color-texture-from-an-earlier-pass)). |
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

The title, and the rows of a collapsed stage, turn black on a light frame colour
and white on a dark one, so any colour keeps them readable.

![One comment frame in blue, yellow and teal, open above and collapsed below. The text is white on blue and black on yellow and teal.](../assets/editor/comment-frame-colours.png)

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
works with Properties hidden. Inspecting and pinning leave the canvas and undo
history intact. **Go to producer** visits the qualified producer in its exact
caller instance when the presented generation matches the draft. Use **Back**
to return. **Pin resource** keeps following refreshed values. To hold the
pixels of one frame, use **Freeze reference** in Textures.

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
For a **Stale** draft, use **Build & Preview** first. An **Unverified** package
with exact runtime names can still open its stored image. Producer navigation
requires verified source provenance.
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
These nodes remain selectable and editable. **Disabled** nodes are
dimmed too. Only inputs needed for a [bypass](#disable-a-node) remain on that
route. **On draft route** means a dependency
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
points. Scrolling while you hold a wire updates the hint and stroke for whatever
moves under the pointer. Moving off the canvas clears the cue. Drop commits the
replacement in one edit. Undo restores the previous connection and route.
Rejection or Escape preserves the draft and history. After a rejected drop, the
canvas shows the reason until you start another wire, make a connection or change
the selection. Hovering never saves or starts a build.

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

The root graph's RGB and Wave [render modes](wave-optics-rendering.md#switch-between-rgb-and-wave-rendering)
follow these edits: deleting a mapped configuration clears them in the same undo
step, renaming one keeps it mapped under its new name, a duplicated configuration
is not mapped, and a duplicated graph keeps the declaration for its copied
configurations.

Left-drag empty canvas space to box-select nodes. Shift-drag adds to the selection;
Shift-click adds a node and Ctrl-click toggles one. **Select All Nodes** in the
right-click menu, or its key (Command+A on macOS, Ctrl+A elsewhere), selects every
node, and **Escape** clears the group. Pan with middle-drag, hold Space while left-dragging,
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

Nodes can also be deleted while an external source conflict is unresolved. The
deletion edits only the draft, and **Save** still refuses to replace a file that
changed on disk. Resolve the conflict, or let a running graph job finish, before
renaming a node; a refused **Rename Node...** shows the reason and the repair in
the status line.

The Graph sources tree supports the same copy/paste operations for node rows in
one configuration. Right-clicking a selected row keeps the selected group; a
right-click on an unselected row selects that row. Mixed file/configuration
selections stay visible but do not form a copyable node group. Paste can target a
different configuration or graph file. Within one package, shader programs and
Subgraph assets remain shared references: copying does not duplicate their
sources.

Pasting into another package imports the shaders the pasted pipeline nodes use,
in the same undo step as the nodes:

- the shader manifest programs that their shader slots and program options name;
- those programs' sources and the files they `#include`, and the `shader_struct`
  source of a pasted Buffer;
- the schemas that the programs' `input` and `output` name, and the Graph
  settings that the imported sources or programs mention.

The destination keeps everything it already has. An identical program, file,
schema or setting is shared (a shared setting keeps its destination value). One
with the same name but different contents is not replaced: the imported copy
takes the first free numbered name, such as `Compute2`, `shaders/compute_2.slang`,
`Hits2` or `COUNT_2`, and the pasted nodes, include directives and identifiers in
the imported sources use that name. The status bar lists what was imported and
renamed. When the destination's `budgets.programs` is too small, or its Graph
settings would exceed the editor limit, a confirmation dialog offers
**Increase and paste** or **Remove and paste**; Cancel keeps the draft unchanged.

Paste does not change package-wide ray technique fields, such as the scene
interface's query budgets or payload. If a pasted pass needs more than the
destination allows, **Build Graph** reports it; raise it in
**Properties → Scene query budgets** on a ray pipeline. Subgraph assets and legacy Raster nodes are not imported. Their
graph files, shader sources and root shader manifest must match in the
destination; otherwise the paste is rejected with a message naming the
mismatched file, preserving the destination draft and history.

### Add an optional post-process subgraph

Place a Subgraph on the color connection between a scene pass and the root
Export. For a ray color route, create a library with **Bypass** and **Mapped**
configurations and give both the same interface: a `color: ColorTexture` input
and a required `color: ColorTexture` output.

1. In **Bypass**, connect the input box's `color` directly to the output box's
   `color`. The compiler forwards the original texture version without a copy
   or an additional pass.
2. In **Mapped**, wire `color` through a [ToneMap](render-graph-output.md#tone-map-ray-output-explicitly) node
   before connecting the output box. Keep the Export in the parent graph, so it
   observes whichever texture version the selected child returns.
3. In the parent, connect the ray color to the Subgraph input and its output
   to Export. Set the Subgraph's **configuration** in its canvas field editor.
   Matching port IDs and types let you switch modes with the same parent wires.

Validate each choice from the parent. In the [Execution Plan](#inspect-the-execution-plan-on-the-canvas),
**Bypass** exports the ray pass's version directly. **Mapped** lists ToneMap
between the ray pass and Export, and Export reads the mapped version. Use
**Build & Preview** to try the selected route. Save that selection before
[cooking the app's runtime package](render-graph-authoring.md#runtime-generations-and-activation).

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
straight tint with alpha below one is declared `Transparent` unless explicitly
masked. A World containing panes requires complete coverage. A replacement
missing their [blended pass](render-graph-packages.md#select-and-order-draw-items) reports the repair
and keeps the last drawable view. Otherwise the editor can draw unsupported
items in magenta under `DiagnosticColor`. Textures, lights and other materials are outside the current static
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
[engine default graph](render-graph-authoring.md#start-customizing-the-renderer). CMake cooks it into the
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
  - Enter a subgraph from its caller to follow an exact instance. A library
    opened on its own has no unique caller.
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
  hidden for other formats. Native readback currently supports `RGBA8Unorm`
  and `Depth32Float`. The CPU viewer also decodes `RGBA16Float`.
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

#### Compare a shader edit

1. Open a project in **Graphics Debugging**, build and preview the graph, and
   [pin the downstream shader](render-graph-authoring.md#follow-pin-and-return-to-a-shader-stage).
   Inspect its output, choose **Open in Textures**, then **Freeze reference**.
   The left pane keeps the accepted image, raw values, frame, World revision,
   generation, channels, exposure and applied range. Rendering continues.
2. Enter the upstream subgraph through its caller. Inspect a wire and check the
   qualified producer and consumers. Choose **Open in Textures** to change the
   live pane. Edit the pinned shader and preview the result. **Last image**
   identifies retained pixels while a new selection waits or fails.
3. For equal extents, zoom or pan either image and click to pin the same pixel
   in both. Different sizes keep independent views. Adjusting the channel,
   range or exposure affects only the live image. **Replace reference** accepts
   another completed image. **Clear reference** releases the frozen copy.
4. The probe subtracts frozen from live in raw linear RGBA before display
   mapping. Non-finite differences are labelled. Depth, display-encoded or
   unknown transfers, different formats or extents, unverified runtime names,
   different preview sources, cameras or progressive histories disable the
   difference. Rebuild and freeze a matching frame to compare again.

The viewer reserves 512 MiB per preview for image payloads. Up to 80 MiB is
available for the frozen raw and display pair. The rest covers the GPU copy,
readback and packed bytes, active and queued conversion inputs, conversion
output and the live pair, even during cancellation. Reduce the target size if
a snapshot exceeds its allowance. Failure preserves both completed images.
Opening another project or package clears the comparison.

#### Readback and refresh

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
- A pooled transient shows its last write in this graph. If a later logical
  resource overwrote the same allocation and aspect, select the final writer.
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
