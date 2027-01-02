# Save, validate and build render graphs

A render graph lists the passes that turn a World into an image. Every project can
use the engine's default graph, so you can start from a picture that already works
and change one shader.

Find your task here, then follow its link. Each page covers one kind of work.

| You want to | Start with |
| --- | --- |
| Change a shader and see it in the World | [Edit a graph and shader beside World](#edit-a-graph-and-shader-beside-world) |
| Change how the World is lit | [Change how the World is lit](#change-how-the-world-is-lit) |
| Check whether your version is closer to a reference | [Compare an edited graph with the original](editor-workspace.md#compare-an-edited-graph-with-the-original) |
| Find or edit the shader behind a pass | [Follow, pin and return to a shader stage](#follow-pin-and-return-to-a-shader-stage) |
| Make a graph for your project and choose where it is used | [Start customizing the renderer](#start-customizing-the-renderer) |
| Know what the default graph draws | [Default clustered deferred lighting](default-render-graph.md) |
| Add, connect or arrange nodes | [Author pipeline nodes](#author-pipeline-nodes) and [Edit on the canvas](#edit-on-the-canvas) |
| Write a ray tracing or compute pass | [Execute a triangle ray pipeline](render-graph-ray-passes.md) and [Author scene-aware ray shaders](render-graph-scene-shaders.md) |
| Send values from entities to a shader | [Send World Data to render graphs](render-graph-world-data.md) |
| Start from a ready-made technique | [Built-in templates](#built-in-templates) |
| Change the render size, upscale, denoise or tone map | [Scale, denoise and tone map output](render-graph-output.md) |
| Control rendering from a script or C++ | [Author render scripts](render-scripts.md#author-render-scripts-in-the-rendering-workspace) and [Write a render callback in C++](render-scripts.md#write-a-render-callback-in-c) |
| Render diffraction and other wave effects | [Trace scene optical connections](wave-optics-rendering.md), [polarized light](polarimetric-wave-tracing.md) and [diffraction templates and detectors](render-graph-diffraction-templates.md) |
| Find out why a graph fails | [Mapped diagnostics](#mapped-diagnostics) and [Explain failed pixels](render-graph-diagnostics.md#explain-failed-pixels) |
| Work without the Editor | [Create a saved graph and import it](render-graph-packages.md#create-a-saved-graph-and-import-it) and [Build explicit shader packages](render-graph-packages.md#build-explicit-shader-packages-rg1) |

Section names with RG0 to RG4 refer to [implementation stages](#implementation-stages-rg0-to-rg4).
You don't need them to edit a graph.

### Built-in templates

| Technique | Section |
| --- | --- |
| Compute path tracing | [Compute ray-tracing template](render-graph-templates.md#use-the-compute-ray-tracing-template) |
| Many lights | [ReSTIR DI](render-graph-restir-templates.md#use-the-built-in-restir-di-template) and [projected solid angle sampling](render-graph-templates.md#resample-many-area-lights-with-projected-solid-angle-sampling) |
| Indirect light | [ReSTIR GI](render-graph-restir-templates.md#use-the-built-in-restir-gi-template) and [Guided ReSTIR FG+](render-graph-restir-templates.md#use-the-built-in-guided-restir-fg-template) |
| Light and material sampling | [Compare light and BSDF sampling with MIS](render-graph-templates.md#compare-light-and-bsdf-sampling-with-mis) |
| Forward lighting | [Forward-lit template](render-graph-templates.md#use-the-forward-lit-template) |

More templates are described in
[Use path tracing and light sampling templates](render-graph-templates.md),
[Use the ReSTIR templates](render-graph-restir-templates.md) and
[Use diffraction templates and detectors](render-graph-diffraction-templates.md).

## Edit a graph and shader beside World

1. Open a project in the native editor with [3D preview](editor-workspace.md#enable-the-rendered-authoring-surface).
   Open or create a World. For an empty World, add a cube and a Sun, then save
   World. Start with the shipped **Default** raster configuration. It works
   without ray tracing.
2. Choose **View → Rendering Workspace**. The first time, the editor suggests
   **Pipeline Development**: Graph above Code, beside World. Choose another
   arrangement from **View → Rendering Layout**; the project remembers it (see
   [Rendering layouts](editor-workspace.md#rendering-layouts)). The editor keeps
   the active package shader. If none is active, it opens a shader from the
   selected pass or the first available program in the package manifest. Use
   the source picker to change files. Drag a node on the canvas, edit the
   shader and orbit the World. Drag any divider to adjust the split. Switching
   layouts keeps the draft, history, pins, camera and current graph, and never
   saves or compiles.
3. With Graph or the package shader active, Undo and Redo follow the same
   package history. **Save Render Graph** writes both edits. The first save
   of the engine default creates the project's `graphs/Main/` package.
   With World active, Save writes World. Moving focus to a tool keeps the
   last editing document active.
4. **Build & Preview** targets the open graph. In a bound project first
   [select the same graph and configuration](#choose-a-bound-viewport-graph) in World.
   It builds the draft without saving it. With Live Preview enabled, pausing
   after a shader edit also builds accepted graph changes. Use **Build &
   Preview** for graph-only changes. Moving panes or nodes needs no compile.
5. Read the two lines below World. The first describes the draft and any
   build, preparation or failure. The second identifies the image that reached
   the viewport by generation, World revision and output. It names the engine
   default or the verified package graph, configuration and source revision.
   Hover for the full text. A successful build can still be preparing while
   you see the previous image. If a shader fails, open **Error List**, repair
   the source and rebuild. Until a frame arrives the second line says that
   no graph frame has been presented.
6. Save with the shader active and reopen the project. The canvas layout and
   shader come from the same saved package. Closing a pane leaves its draft
   available through the [document well](editor-workspace.md#workspace-layout).

### Change how the World is lit

The **Default** configuration lights opaque surfaces in one shader,
`main_shaders/lighting.lusl`. Choose it in the source picker above the code.
`ResolveDeferredLighting` returns the lit pixel. Change the result before you
return it:

```lusl
#include "graph_schemas.luslh"

DeferredLightingOutput LightingMain(in DeferredVarying value)
{
    DeferredLightingOutput shaded = ResolveDeferredLighting(value);
    // A flat warm fill light, easiest to see in shadow.
    shaded.Color.xyz += float32x3(0.03, 0.024, 0.018);
    return shaded;
}
```

`Color` is scene-linear radiance before the graph's **ToneMap**. Return `Depth`
unchanged. To keep the original for comparison, make the edit in a second graph
from **File → New Render Graph...**, then
[compare the two](editor-workspace.md#compare-an-edited-graph-with-the-original).

If the picture stays the same, check **Last frame** and the caption beside
the viewport. In a [bound project](#choose-a-bound-viewport-graph), select the
edited graph and **Default** in the viewport before **Build & Preview**.
Choose **Final** and check [which features can replace the lighting shader](default-render-graph.md#lighting-views).
The caption names the feature responsible for the frame on screen.

## Follow, pin and return to a shader stage

A pipeline pass can compile several programs. The visibility and secondary
rays template's `trace` pass, for example, has a ray generation, a miss and a
closest-hit program. Each is a *stage* of the pass. Open a stage from the canvas,
then keep the shader you edit while you inspect other passes.

1. Select one pass on the canvas. A strip above the node lists its stages, such
   as **Generate**, **Miss** and **Closest**, once the view is zoomed in far
   enough to show port labels. Hover a stage to see its source, entry
   function, full program ID and manifest. Click a stage to open its source in
   Code at the entry function. The editor asks shader assistance for that
   program's context, so completion and **Target Code** describe the stage you
   opened. The same stages are under **View Shaders** in the node's context
   menu and on the shader buttons in node Details.
2. Use the keyboard instead of the pointer. **Return** opens Details for the
   selected pass, or enters the selected Subgraph. On a keyboard with a
   **Menu** key, that key opens the selected node's context menu.
3. Read the row above the shader. It names the pass instance, stage, source
   and entry, for example `transport / trace · Generate · generate.lusl ›
   GenerateRay`. The instance includes the Subgraph callers, so `transport /
   trace` and `transport2 / trace` stay separate even though both compile the
   same program. Hover the row for the full program ID and its manifest.
   Stage buttons on the row switch to another stage of the same pass.
4. With Code beside the canvas, selecting another pass follows into its
   source: the same stage of the new pass, or its only stage. Following never
   takes keyboard focus from the canvas. When the new pass has several stages
   and none matches, the row keeps the current source and lists the choices.
5. Choose **Pin** to keep the shader and its pass. The tab becomes permanent
   and canvas selection no longer follows into it. You can enter another
   Subgraph instance and inspect its resources while unsaved shader edits stay
   in the pinned tab.
6. Choose **Back** to return. Leaving a pinned pass records its caller path,
   canvas framing, caret and shader context, and Back restores all of them.
   **Forward** goes to the location you left. Opening a stage from the canvas,
   a menu or Shader Explorer also records where you were.

Navigation checks the draft before it moves anything. If a stage cannot open
(its program is not registered or its source is missing), the canvas shows the
reason beside the node. If Back or Forward names a pass, node or file that was
removed, the row says why that location was skipped and the canvas, tabs and
focus stay where they are. If you edit the graph or manifest so that the pinned
pass compiles a different program or source, the row explains the change and
offers **Reselect** to pin what the pass compiles now, or **Unpin**. If the
pinned pass is removed, only **Unpin** is offered. Closing the pinned tab
releases the pin.

To browse every stage without the canvas, use
[Shader Explorer](code-editor.md#shader-explorer).

## Follow a pass binding

1. With **Properties** hidden, add a **ComputePipeline** on the canvas. Double-click
   it and add a **Read Input** and a **Writable Resource**. Connect the two inputs
   from compatible producers. Use the writable output for the next pass. For an
   executable [scene compute pass](render-graph-ray-passes.md#author-scene-compute-passes), add the Scene
   and View inputs and use a package with a scene interface.
2. In **Details → Shaders**, add a compute stage. Keep the generated program or
   enter a compatible program ID from the package manifest. Open the stage at
   its entry point.
3. Right-click an input or output on a compute or ray-generation pass and choose
   **Reveal Binding**. **Shader API** selects that direction of the pair. The
   binding list shows the pass instance, program and draft revision. When shader
   analysis resolves a named member, its row also shows `resources.Member`.
   A returned color target can have a port without a named member.
4. Pick a binding and choose **Show Port** to return to that caller and highlight
   its connections. Unpin before revealing a different pass. If the assignment or
   context changed, reopen the stage from its port. The list describes the draft.
   Only reflection from a specific compiled artifact verifies its bindings.
   After a graph or include edit, wait for analysis to refresh before using
   completion. If preparation fails, fix the reported input and retry assistance.
5. To change a returned texture to named access, choose **Shader read/write**
   under **Writable Resources**. If a legacy scene callback needs a resource
   parameter, expand **Details** in the confirmation to review the source diff,
   users and links. **Cancel** keeps the accepted draft. **Repair and apply**
   changes the port and callback together. One **Undo** restores both. An
   ambiguous signature needs a manual edit at the named function.
6. Choose **Build & Preview**. Check the presented generation below World.
   After an error, correct the draft and rebuild. Save with Graph or Code active
   and reopen the package to see the accepted files together.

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
[authored ray profile](render-graph-ray-passes.md) below. A Compute Pipeline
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

## Start customizing the renderer

You don't need to create a render graph first. The engine ships a default one, and
the editor uses it for any project that has no graph of its own.

1. **Look at the default.** Open a project and open the **Render Graph** document
   from the **Window** menu (or a render graph in Project Explorer). If the project has
   no `graphs/Main/main.lurender.json`, the document shows the **Engine default
   renderer**. This is the static opaque `RendererStatic` graph: Scene and Camera feed
   `RasterizeGraph` into color and depth targets, and its color output passes through a
   PBR Neutral **ToneMap** (see [Default clustered deferred lighting](default-render-graph.md))
   before it is exported.
   Both targets follow an **OutputSize → Viewport pixels** provider through a
   **RenderSize** at 1/1, so the default renders at the drawable's physical pixel
   size and resizes with it. Change the output or render scale in
   **Project Settings → Rendering resolution** (see
   [Output and render resolution](render-graph-output.md#output-and-render-resolution)); the first edit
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

### Resolve a World or scene graph

Use the installed `ludus` CLI or replace `ludus` with `./scripts/ludus` in a
checkout. These commands work without a GPU, shader compiler or saved Editor
session. The Editor edits the same file
([Bind a graph to Worlds and scenes](#bind-a-graph-to-worlds-and-scenes)) and uses
the result for [viewport selection](#choose-a-bound-viewport-graph).
[Cooking](#cook-bound-graph-choices) packages the same choices. Play still
uses its existing selection path.

Start in the directory containing `ludus.project.json`. For a project with
`assets/title.world.json` and a Menu package exposing `Flat`, put this example
in **a separate draft** such as `bindings-draft.json`.

```json
{
  "version": 1,
  "graphs": {"menu": "graphs/Menu/main.lurender.json"},
  "shared": {
    "allowed": ["engine:raster"],
    "default": {"graph": "engine:raster", "configuration": "Default"}
  },
  "targets": [
    {
      "world": "assets/title.world.json",
      "allowed": ["menu"],
      "default": {"graph": "menu", "configuration": "Flat"}
    }
  ]
}
```

```bash
ludus render-graph save-bindings --project . < bindings-draft.json
ludus --json render-graph resolve --project . --world assets/title.world.json
ludus render-graph resolve --project . --world assets/title.world.json --graph menu --configuration Flat
```

Save validates the whole draft, including every target and root, then replaces
`ludus.rendering.json` atomically with compact, sorted-key UTF-8 JSON and one
final newline. List order is preserved. A failed save leaves the previous file
intact. Commit the file with the project. Keep the same relative paths when
moving it. Never redirect output over the saved file.

For a direct scene use `--scene assets/study.luscene.json` and a row with
`"scene"` in place of `"world"`. For the same scene imported into a World,
pass only the World path. The [multi-target example](../architecture/render-graph-authoring.md#world-and-scene-graph-bindings)
shows both outcomes.

1. Without a bindings file, lookup follows project discovery. Main wins,
   then the first named package, then Engine Raster. Legacy keys are relative
   root paths. When adopting bindings, name the roots you want to keep in
   `graphs` and list the generally available keys in `shared.allowed`.
2. With a file, an exact target row replaces the whole shared list and
   default. Unlisted targets inherit only `shared`. A root restricted to a
   single World stays out of `shared`, even if it is Main.
3. Omit both selection flags to use the effective default. An explicit
   `--graph` must be allowed. Switching to another root uses that package's
   default unless `--configuration` selects a different exposed root configuration.
   The built-in key `engine:raster` has only `Default` and no file entry.
4. Read `bindings.source` (`legacy`, `shared` or `target`), `allowed`, `graph`,
   `root` (null for Engine Raster), `configuration` and `configurations` in
   the JSON response. Native callers submit `MakeGraphBindingRequest` through
   `RenderGraphJob`. A `RenderGraphBinding` error identifies the field and
   repair. Fix the reference or select an allowed choice. Invalid bindings
   never trigger discovery. Root interface checks leave execution, device
   admission and scene coverage to graph validation and preparation.

| Version 1 input | Limit or required form |
| --- | --- |
| Draft and saved file | 256 KiB each. Only the fields shown above, with unique JSON keys. |
| Project roots | Up to 64 distinct `main.lurender.json` files. Keys start with an ASCII letter and contain up to 63 ASCII letters, digits, underscores or hyphens. Case aliases are rejected. |
| Targets | Up to 256 unique rows. Exactly one project-relative `.world.json` or `.luscene.json` path per row. |
| References | Up to 1,024 UTF-8 bytes. Match spelling and case on disk. Use regular files with `/` separators, without links, empty components or dot segments. |
| Choices | One to 65 distinct keys including any built-in choice. Every default belongs to its list. Root configurations use the graph's exact IDs and have no unbound inputs. Library files cannot be selected. |

### Bind a graph to Worlds and scenes

The Editor edits `ludus.rendering.json` as one **Project Settings** draft with
its own Undo history. Three routes change the same draft. They work with
Properties hidden. Nothing is written until you save Project Settings. Saving
uses the same validation as `save-bindings`. The draft never changes a World,
scene or graph package. Opening or editing a graph never binds it.

1. **First setup.** Open **Project → Project Settings → Render graph bindings**
   and choose **Set Up Bindings**. The proposal declares every package
   discovery finds today as a shared choice and keeps today's starting graph.
   The [resolve](#resolve-a-world-or-scene-graph) and `describe-bindings`
   commands report the same proposal. Engine Raster is offered under
   **Add**. Before setup, the project keeps legacy discovery.
2. **Choose a target.** **Targets** lists the shared choices, every World or
   scene with its own row and the Worlds and scenes that inherit. Each entry
   names its starting graph. **Customize** gives the selected target its own
   list, copied from the shared choices. **Use Shared Choices** removes the
   row so the target inherits again. Return moves from Targets to the graph
   list.
3. **Edit the list.** **Add** a declared graph, a package found in the project
   or Engine Raster. Select a graph and choose **Make Default** with its
   starting configuration. Press **Remove** or Delete to remove a graph.
   The list's default and its last graph cannot be removed. The message
   names the repair. Below the lists, the panel shows every target that can
   select the graph, including through inheritance. It also lists packages
   that are not yet bound.
4. **Save or back out.** Use **Edit → Undo/Redo** with focus in the section,
   or the History panel. **Save Bindings** or the project Save button writes
   the file. **Discard Changes** returns to the saved file in one undoable step.
   Closing the project with unsaved bindings asks before discarding them.

From a World, choose **World → Render Graphs → Customize for this World**.
Without a file, this command also sets bindings up in the same Undo step.
**Use Shared Choices** returns the World to inheritance. **Show Graph Bindings**
opens its row. Save the World inside the project first.

From a project root graph, right-click the canvas background and choose
**Bind to World or Scene…**. Check the shared choices, Worlds and scenes
that should be able to select the graph. Then choose its options:

- **Only selected targets** removes the graph from the shared choices and from every
  other list.
- **Start selected targets with this graph** sets the starting configuration.

The preview lists every target that gains or loses the graph or changes its
starting graph before anything changes. It includes targets that inherit.
A list that would lose its starting graph or become empty needs a
replacement. **Bind** stays unavailable until you choose one. **Cancel** is the
default button. A refused request stays in the dialog with its reason.
**Bind** makes one Project Settings edit. Undo it there before saving.

Common setups:

| Goal | Steps |
| --- | --- |
| A menu-only graph | Open `graphs/Menu/main.lurender.json`. Choose **Bind to World or Scene…**, check the title World, then check **Only selected targets** and **Start selected targets with this graph**. Other Worlds cannot select Menu. |
| One graph for two Worlds | Check both Worlds and leave **Only selected targets** clear. Each World gets its own list with the graph added. Its starting graph is unchanged. The shared choices and other targets are unchanged. |
| Make a project-wide graph exclusive | Bind it with **Only selected targets**. The preview lists every target that loses it, including inheriting ones. If the shared choices started with it, choose a replacement for them. Other targets keep their own starting graphs. |

The Editor stops a change that would leave the saved file or draft naming a
missing file or configuration:

- Removing a bound World, scene or graph package from **Project Explorer**
  stops before anything moves. **Open Graph Bindings** opens the binding to
  repair.
- Renaming or deleting a root configuration that a list starts with is
  refused in the graph's status line, with the affected targets.

After an external move, the missing World, scene or graph stays listed and
is marked missing:

- **Rebind Target…** moves a row to the World or scene at its new path.
- **Rebind Graph…** points a key at the package's new root.
- **Remove Graph** removes a graph that no list starts with.

A failed save keeps the file and the draft. It names the field to repair.

New graph packages and copied packages start unbound. New and duplicated Worlds
inherit the shared choices. An external edit to `ludus.rendering.json` replaces
a draft without unsaved changes. A draft with unsaved changes is kept. Choose
**Reload** to use the file, or **Replace File** to save your draft over it.
An unreadable file is shown with its error, **Open as Text** and Reload. It is
never replaced by discovery.

```bash
ludus --json render-graph describe-bindings --project .
```

`describe-bindings` writes nothing. It returns the saved document, or its
first error and the field. It also returns each root's configurations, the
project's Worlds and scene sources, and the first-setup proposal. The Editor
reads this answer, and other tools can use it.

### Choose a bound viewport graph

Open a saved World in the native Editor. In a project with `ludus.rendering.json`,
the first two viewport selectors show the allowed root keys and configurations.
The World owns the choice even when it imports a scene with its own binding.
Reopening the World starts at its saved default. A change in the toolbar lasts
for this visit. Saving new bindings rechecks that choice and drops it if revoked.

You can open any project graph for source editing. To draw its draft, select
the same root and configuration in the viewport, then use **Build & Preview**
or enable **Live Preview**. If the root is missing from the list, change the
[project binding](#resolve-a-world-or-scene-graph) first. Restoring a source tab
cannot switch the viewport. New Worlds need their first save before lookup.

While a switch builds, compare the requested pair with **Last frame**. The
previous image stays visible during preparation and after failure. Repair the
reported input and select the graph again to retry. After cancelling lookup,
reopen the World. **Rendering → Force raster (local diagnostic)** previews the
engine raster graph without editing the file. Turn it off and wait for the selected
pair to present before comparing or capturing the graph.

To check a native backend, run `ludus_editor_tests "[world-graph-bindings]"`
with the Editor's test environment and a physical adapter. The interactive
fixture switches between the engine renderer and a customized project graph,
changes the camera and viewport size, and retries a failed shader edit.
See the [coverage ledger](gpu-coverage-ledger.md#ledger) for qualification.

### Cook bound graph choices

`cook-bindings` turns the saved bindings into a portable package. It
holds one table of the Worlds and direct scenes it includes, each with only
its admitted graph and configuration choices and its default, and the cooked
runtime of every choice. The command needs the project's shader tools for
project graphs. Engine Raster choices cook without them. It never changes
project files. Run it from the project root:

```bash
ludus render-graph cook-bindings out/bound-graphs --project .
ludus render-graph cook-bindings out/title-only --project . --world assets/title.world.json
ludus render-graph cook-bindings out/title-ink --project . --world assets/title.world.json --graph ink --configuration Outline
ludus render-graph verify-bindings out/bound-graphs --world assets/gallery.world.json --graph menu
```

1. **Pick the targets.** Without `--world` or `--scene` the package includes
   every saved World and every scene with its own row. Name targets, repeating
   the options, to cook only those. A package carries only the roots its
   targets can select. Imported libraries, nested graphs and shader sources
   stay part of each root's build.
2. **Cook one choice.** `--graph`, `--configuration` or
   `--presented-generation` cooks one choice for the one named target. That
   choice must be allowed and becomes the package's default for the target.
   With `--presented-generation`, the build the viewport shows must match the
   saved sources. Otherwise save, Build & Preview and cook again.
   A graph with render scripts cooks them too. Add `--shipping` for the build
   you give to players. See [what ships](render-scripts.md#run-render-scripts-in-a-player).
3. **Read the result.** The JSON result names the package `identity`,
   its `scope` (`project`, `targets` or `choice`) and the binding revision.
   `invalidated` lists each target whose choices, default or runtime
   bytes differ from the previous package. `graph_cache_hits` and
   `graph_cache_misses` count reused and rebuilt shader stages.
4. **Check a request.** `verify-bindings` checks every file of a moved
   package without the project, caches or tools. With a target, it admits
   that request as a player does: the default, or a named graph and
   configuration from that target's own list. A choice allowed only for
   another target is denied, even when the package carries its bytes.

The output directory keeps one build tree per root, so a repeated cook
reuses unchanged shader stages. A clean output tree cooks identical table
bytes. Each published generation is named by its table identity.
`current.json`, written last, names it and the previous good generation.
These requests stop before publication and keep both:

| Rejected request | Repair |
| --- | --- |
| A missing, misspelled or outside target, or a malformed or unreadable bindings file | Fix the reference or the file. Errors name the field, as for [resolve](#resolve-a-world-or-scene-graph). |
| A graph or configuration the target may not select | Choose an allowed one or bind the graph to the target. |
| One choice for several targets, a repeated target, or a presented generation for Engine Raster (`Mixed`) | Name one target, or cook every admitted choice. |
| A root without `main.lushader.json`, or a profile its manifest or runtime lacks (`Unsupported`) | Build & Preview the root, or add the profile. |
| Graph sources, bindings or a presented build that changed during the cook (`Stale`) | Save, wait for the viewport, and cook again. |
| Cancelling, or an output inside a graph package | Cook again into an output outside the project's packages. |

Without `ludus.rendering.json` the package follows legacy discovery. Keys
are root paths and Engine Raster projects need no shader tools. Each table
row records its policy source (`legacy`, `shared` or `target`).

**Packaging boundary.** `bindings.json` records format `LudusBoundGraphs`
version 1, the binding SHA-256, the targets and each graph's root, build
manifest, generation and source digests. A package with render scripts or
callbacks uses version 2, which adds their payload and build flavor. Runtimes are
stored once under
`graphs/` by their SHA-256, each with its resource names. The table
holds no editor state, absolute path or tool location. Play on Device checks
its requested root and configuration through the same bindings and records
the revision in its demo. The Editor submits `MakeGraphBindingCookRequest`
through `RenderGraphJob`. The macOS first-person player reads the table
itself: see [Play a World with its bound render graph](../architecture/playable-world-workflow.md#play-a-world-with-its-bound-render-graph).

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
**Debug: Albedo**, **Normal**, **Depth**, **Roughness**, **Metallic**, **UV**, **Light count**,
**Wireframe** and **Opaque Wireframe**. These work with every graph, including ones that write no G-buffer, because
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
deferred resolve's [lighting views](default-render-graph.md#lighting-views): **Lighting: Direct lights**, **Sky diffuse**,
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
- The current runtime profile and CPU interface identity restrictions
  [of cooked graphs](render-graph-packages.md#execute-cooked-static-graphs-rg2) still apply.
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

## Implementation stages (RG0 to RG4)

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
transient attachments with a serial control.

**RG0 plans are contract diagnostics, not executable renderer packages.** They
do not compile shaders, evaluate scene draw-item coverage, negotiate device
capabilities or render pixels. Those checks are reported as pending. RG1 builds shader packages; RG2 owns
Renderer/RHI integration. `DefaultOpaque`, `DefaultMasked` and `RendererStatic`
identify the [qualified static profile](render-graph-packages.md#execute-cooked-static-graphs-rg2); arbitrary mesh/material
compatibility is never inferred from those labels.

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
[graph creation](render-graph-packages.md#create-a-saved-graph-and-import-it), to start another graph.

![The Render Graph document at 1280×800: source tree and node canvas in the centre, the node inspector in Properties on the right](images/editor-render-graph-document-1280.png)

The document is the package's source tree beside its views, switched by the
segmented control in the document header: **Canvas**, **Source**, **Plan**,
**Textures** on native builds and [**Scripts**](render-scripts.md#author-render-scripts-in-the-rendering-workspace). The header's first row has the **Outline** button,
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
tools (advanced)** checkbox reveals manual path fields. Supply both the SDK
shader helper and Slang compiler. If either is missing, **OK** returns to
this page and focuses the missing field. Turning the override off keeps the paths
for later but builds detect tools again. Old editor-wide path preferences do not
override project detection, and switching projects clears these overrides.
Each automatic build resolves selection again, so SDK switches and repairs take
effect without restarting the editor. Missing/incomplete SDKs or tools report a
setup error; use **Project → Repair Project Setup**. A selection change during
compilation/cooking rejects publication and retains the previous runtime.
**Native shader worker** is an editor preference that stays across projects (see
[editor and game clients](render-graph-packages.md#editor-and-game-clients)).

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

After a compiler failure, the CMake build step (`cmake/render_graph/build.py`) also
prints one `staged <source>: ...` line for each of the first four captured sources
the compiler output names. Each line gives the size and SHA-256 prefix of the bytes
the build captured, then compares the copy handed to the compiler and the file it
was captured from (an engine helper or an authored source) with them: `same`,
`differs` with that copy's size and hash, `unreadable`, or `generated` for sources
lowered from LUSL during the build. A failure that does not reproduce from the same
sources shows there whether the compiler's input differed
([issue 3548](https://github.com/The-Ludus-Project/Ludus/issues/3548)).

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

Runtime packages from version 51 carry a bounded program ID with each
stage for [native graphics capture labels](../architecture/graphics-debugging.md#delivered-g0-names-and-nested-scopes).
Version 50 introduced [one kernel per ray program](render-graph-ray-passes.md#link-one-kernel-per-ray-program).
A graph using that option carries each extra program's kernel in its own stage role, one per
`Pass::RayProgram`, and ends with a mask of those programs. Each extra kernel shares the
bindings and workgroup of the persistent compute kernel, or of the record reader kernel
for a reader program. `RenderGraphPrograms::ProgramComputeArtifacts` and
`ProgramComputeMask` expose them, from decoding and from `emit-runtime` headers alike. The
decoder rejects a mask bit without a kernel, a kernel without a bit, a bit that no pass
dispatches and a split-kernel package with native ray stages.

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

### Choose a browser raster fallback

Author the compute configuration and each raster alternative in the same root
graph. A browser manifest can cook WGSL compute and WGSL/GLSL ES raster recipes.
Give the shared World the same material and geometry inputs on each path. A flat
raster configuration can export a linear `RGBA8Unorm` or `RGBA16Float` color
attachment. Match the raster recipe and writable color output to the target's
format. `RGBA16Float` is an offscreen format and needs a renderable RGBA16F
attachment on the active device. Cooked packages with such an attachment carry
an encoding table in version 52. Earlier packages imply `RGBA8Unorm`.

```cmake
ludus_compile_render_graph(
    TARGET my_game NAME world MANIFEST graph/main.lushader.json
    CONFIGURATION Compute RUNTIME_PACKAGE
    RUNTIME_FALLBACKS Hdr16 Linear8)
```

Package `world_RUNTIME_PACKAGE`, `world_Hdr16_RUNTIME_PACKAGE` and
`world_Linear8_RUNTIME_PACKAGE` together. The helper cooks them from one accepted
shader inventory. On browser startup, pass their decoded packages and authored
names to `RenderGraphActivation::StageBrowserConfiguration`, with the requested
choice first. Use the explicit fallback order that you authored for this request.
A compatible request wins. If WebGL 2 cannot admit it, the first compatible
raster choice wins. An empty fallback list gives an unsupported result when the
request cannot run. Graph declaration order and unrelated enabled capabilities
have no effect on the order of preference.

Display the actual backend, the requested name, the effective name and missing
capabilities from `RenderGraphBrowserSelection`. On an unsupported result, offer
to build a compatible raster choice or launch with WebGPU. Keep the requested
name in saved project or game settings. Pass the same World extraction to the
drawing and candidate generations through `Update`. If the effective
configuration fails later, display its name and the activation report's failure
stage. For a shader preparation failure, have the user fix and rebuild that
configuration. The active generation and its frame remain available while the
replacement prepares and after a rejection. A new launch re-evaluates the
original request against the new device.

The installed-SDK browser fixture checks one shared material and the selected
recipe and reference pixel. The explicit hardware run uses Chromium 140 on Intel
UHD Graphics 620 (Mesa, ANGLE Vulkan). The default CI run uses SwiftShader.

| Browser route | Effective configuration | Center RGBA8 sample |
| --- | --- | --- |
| Forced WebGPU and Auto with WebGPU available | Compute | 124, 156, 143, 255 |
| WebGL 2 with RGBA16F attachment support | Hdr16 | 137, 188, 225, 255 after the SDR output transform |
| WebGL 2 without RGBA16F attachment support | Linear8 | 64, 128, 191, 255 |

The WebGL 2 control disables the float attachment extension before RHI probes
it. The fixture also reverses source declarations and enables anisotropic
filtering without changing the selected HDR recipe.

| Trigger | Phase | Response |
| --- | --- | --- |
| Compute needs storage and a raster choice is compatible | Capability admission | Name the selected raster configuration and the unmet compute requirements. |
| Compute is unsupported and the only raster choice requires unavailable RGBA16F | Capability admission | Show the attachment requirement and how to build a compatible route. Retain the previous pixel. |
| The compatible raster choice has a controlled shader error | Setup of the selected configuration | Name the configuration and failing stage. Retain the previous pixel, then publish the repaired raster configuration when ready. |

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
  buffer reads in raster stages, and storage writes only in compute. Hardware ray
  traversal is refused for `dxil`; ordered scene compute with a shared native
  record and **Compute BVH** traversal builds for it, with a record past 2,048
  bytes in byte-address storage (see "Use **Compute** invocation" above). On the
  Windows lane,
  `ludus_render_graph_dxil_tests` builds the rg2 pixel fixtures for `dxil`
  alone, cooks them, and checks that each `surface` and `bound` color stage decodes
  to a signed DXIL container with its entry. The same executable runs the portable
  RG2/RG3 pixel suite, the RG4 pool suite and the default-graph suite (clustered
  deferred against clustered forward, the forward-lit template, bilinear
  upscaling, mesh area lights and shadows) on packages cooked for `dxil`,
  headlessly on Direct3D 12 (WARP in CI); depth exports are read through
  depth-aspect views, and the deferred lighting resolve reads its light tables as
  fragment-stage structured SRVs. On Windows the default graph's manifest lists
  `dxil` alone. It also renders the `native_edge_table` fixture: two ordered
  scene compute passes share a 9,232-byte record through writable and read-only
  byte-address views of one allocation, and the test compares the record's bytes
  with a CPU oracle laid out from the fixture's declaration. Graphs whose stages
  need hardware ray traversal, descriptor arrays or storage writes outside compute
  do not build for `dxil`.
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
- The native consumer and Editor preview use the same nine edits in
  `tests/sdk_consumer/scene_lifecycle.h` for each camera traversal. They
  check counts, role coverage, every pixel and generation reuse in
  `scene_domains`. The consumer also checks the prepared pipeline count.
  See the [comparison](../architecture/rendering-algorithms.md#raster-camera-preparation).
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
| Right-click any node → Disable Node | [Disable or re-enable the node](render-graph-scene-shaders.md#disable-a-node) in one undoable edit, keeping its settings and wires |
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
dimmed too. Only inputs needed for a [bypass](render-graph-scene-shaders.md#disable-a-node) remain on that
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
   [pin the downstream shader](#follow-pin-and-return-to-a-shader-stage).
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

In a cooked [bilinear upscale](render-graph-output.md#run-a-bilinear-upscale), the smaller scene color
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
keeping the current mode. The plan must be outside the forward, clustered deferred,
visibility-buffer and light-transformer profiles, with an offscreen color export
and no shader textures, work items or storage textures. Each pass is one of:

- a `ColorAndDepth`-family pass (opaque, masked or transparent selection) whose
  color and depth share one RGBA8 backing, and which either clears both aspects or
  loads both from a backing an earlier pass wrote;
- a bilinear upscale whose source backing an earlier pass wrote and differs from
  its own.

`PrepareEncoding`, which `Render` calls, then checks the drawable scene between
frames, before the graph is created:

- the view holds only flat opaque packets: no materials, per-draw uniform values,
  overlays or world grid (`Unsupported` otherwise);
- the draw packets fit the device's `StorageLimits::DrawsPerPlan`;
- the attachment backings, each pass's instance table and each distinct mesh's
  vertex and index buffers fit `StorageLimits::ResourcesPerGraph`, which also
  bounds one pass's declared uses (`CapacityExceeded` otherwise).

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
| `RasterPasses`, `DependencyCount` | Physical raster passes after any merging, and semantic dependencies. |
| `MergedPasses` | Cooked passes the RHI merged into the physical pass before them (RG4b). |
| `PhysicalPasses[group]` | Each physical pass: its first and last cooked pass, backing, first loads, last stores, a later pass that samples the backing (`SampledBy`) and whether it is the final writer of an export. |
| `PhysicalPassOf[pass]` | The physical pass of each cooked pass. |
| `Boundaries[pass]` | Why the cooked pass starts a physical pass, or `Merged`; see [Qualify pass merging](#qualify-pass-merging-rg4b). |
| `BoundaryOperation`, `BoundaryResource`, `BoundaryVersion` | The cooked operation, logical resource and plan-dump version that force that boundary. |
| `PlannedLoadBytes`, `PlannedStoreBytes`, `PlannedSampledBytes` | Attachment bytes the physical passes' loads and stores and the upscales' reads would move, from the allocated extents. Planned, not measured counters. |
| `PassNames[pass]` | The GPU scope name of each cooked pass, so a saved report stays readable after a reload. |

Pass indices are cooked serial operations, so they compare with the intervals of
the [plan dump](render-graph-packages.md#initialization-versions-and-order). Logical color and depth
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

Widening the profile to materials or uniform values needs the declared uses of
material textures and uniform ranges.

## Qualify pass merging (RG4b)

`RenderGraphExecution::MergedOrderedGraph` compiles the ordered-graph lowering
with the RHI's raster pass merging. Two adjacent passes on the same backing merge
when the second loads the color and depth the first stored, both write color,
their depth access, viewport and scissor match and their declared uses match
except for the attachment chain (see
[RHI pass groups](../architecture/rhi-gdi.md#attachment-lifetime-and-pass-groups)).
The group keeps the first pass's loads and the last pass's stores, so an authored
final depth `Discard` ends the group and the intermediate depth is never stored.
The serial `OrderedGraph` lowering is the control: it differs only in the compile
option. Both stay opt-in; `Direct` remains the default for every target.

Select it per graph instance, or through `RenderGraphActivation::SetExecution`,
which applies the mode to the drawing generation and to every generation it
activates later, across resize and reload:

```cpp
static_cast<void>(activation.SetExecution(renderer::RenderGraphExecution::MergedOrderedGraph));
// After the next Render: one physical pass per merged group.
const renderer::RenderGraphExecutionReport report = activation.GetActiveOrNull()->GetExecutionReport();
```

### Read a boundary

`Boundaries[pass]` says why a cooked pass starts its own physical pass:

| Value | Meaning | `BoundaryOperation` / `BoundaryResource` / `BoundaryVersion` |
| --- | --- | --- |
| `Merged` | Joined the physical pass before it. | The group's first pass. |
| `Cleared` | Clears, or is an upscale. | — |
| `FirstUse` | First writer of its backing. | — |
| `MergingDisabled` | The serial control: the writer is adjacent and would merge. | The writer, the loaded color and its version. |
| `InterveningRead` | Another pass samples the loaded color between the writer and this pass. | The sampling pass, the sampled color and the version it read. |
| `InterveningOperation` | Another operation runs between the writer and this pass. | The writer, the loaded color and its version. |
| `Incompatible` | Adjacent to its writer, which the RHI refused to merge. | The writer, the loaded color and its version. |

Versions are the `@N` of the [plan dump](render-graph-packages.md#initialization-versions-and-order) with
`--resource-uses`, so a reviewer can find the forcing use in the dump of the same
cooked plan:

```bash
./scripts/ludus render-graph dump tests/sdk_consumer/rg2/merge_split/main.lurender.json --resource-uses
```

### In the Editor

Open a saved World whose graph is in the ordered profile, then turn on **Stats**.
In the viewport's **Rendering** menu, turn on **Ordered graph** for the serial
control and **Merge passes** for the candidate. The Stats **Execution** row names
the mode, the cooked and physical pass counts, the planned store, load and sampled
bytes, each merged pass, and each split pass with the operation, resource and
version that keep it split. The pass rows show one GPU scope per physical pass,
named after its first cooked pass, so they show the merged group directly. A graph
outside the profile keeps recording directly and the status says so. A World the
ordered lowering refuses, for example one with materials or per-draw values, keeps
the shown frame; the status names the refused pass and says to turn off **Ordered
graph**. Ordered recording draws the scene only: the viewport's ground grid is an
editor overlay and is left out, and the Execution rows say so. The choice is
session-local and survives resize and graph reload.

### Fixtures

- `tests/sdk_consumer/rg2/merge`: an opaque pass clears color and depth; a
  transparent pass loads both, tests depth without writing it, and discards depth
  at the end. Loaded depth decides which pane pixels are hidden.
- `tests/sdk_consumer/rg2/merge_split`: an opaque pass, a bilinear upscale that
  samples its color to a second export, then an opaque `overlay` pass with its own
  technique that loads color and depth. Transparent draws are admitted only in
  graphs whose operations are all raster passes, so this control draws the opaque
  scene alone. The overlay pass must stay split, and its boundary names the upscale
  and color version 1.

### RG4b acceptance evidence

`[render-graph][gpu][ordered-graph][merge]` in `ludus_renderer_render_tests` runs
both fixtures on the host GPU in Direct, the serial control and the candidate:

- every export is byte-identical across the three modes, and moving a pane in
  front of the opaque item changes the image, so loaded depth decides pixels;
- the serial control reports two physical passes and a `MergingDisabled` boundary
  at color version 1; the candidate reports one group with Clear/Clear loads, a
  color Store and a depth Discard, ending at the export;
- the split control keeps three physical passes in both ordered modes, with an
  `InterveningRead` boundary naming the upscale, the opaque color and version 1,
  the color's lifetime extended to the overlay pass, and the sampled bytes;
- same-frame and later-frame compositor consumers and back-to-back frames in
  flight give identical pixels in every mode;
- generations reloaded through `RenderGraphActivation::SetExecution` at two
  alternating extents, some retired with frames in flight, keep the mode, their
  group counts and planned bytes, and export identical bytes.

`[editor][render-graph][preview][ordered-graph]` drives the World preview through
the three modes on the merge fixture, a reload and the split control, comparing
each presented image with the direct one and checking the Stats summary.

The packaged SDK app `ludus_sdk_render_graph_merging`
(`tests/sdk_consumer/render_graph_merging.cpp`) is built against the installed
SDK on macOS:

```bash
cmake --build out/renderer-sdk --target ludus_sdk_render_graph_merging
cmake --install out/renderer-sdk --component RenderGraphMerging --prefix "$PWD/out/packaged-consumer"
out/packaged-consumer/bin/ludus_sdk_render_graph_merging
```

For each fixture at 1920×1080 it compares every export in the three modes with
Direct, again after a reload to 1080×1920 staged with a frame in flight and after
a reload back, and counts the raster operations the RHI timed in one frame of
each mode. It then alternates 200 serial and merged frames in one process, after
warm-up, and logs GPU frame and CPU `Render` p50 and p95 times, the paired
serial-minus-merged GPU difference and RHI logical bytes.

Results on an Apple M5 (macOS 26.6, Metal), December 19, 2026. There were six
runs, each with 200 frame pairs per workload. One ran on a lightly loaded host;
five ran while other builds held the load average at 83 to 126.

| Measure at 1920×1080 | Serial control | Merged candidate |
| --- | --- | --- |
| `merge`: physical raster passes (timed) | 2 | 1 |
| `merge`: planned load / store bytes | 16,588,800 / 24,883,200 | 0 / 8,294,400 |
| `merge`: GPU frame p50, range over runs | 312.4–335.8 µs | 235.5–239.2 µs |
| `merge`: paired GPU gain p50 | — | 76.9–92.5 µs, merged faster in 161–198 of 200 pairs |
| `merge-split`: physical raster passes | 3 | 3 |
| `merge-split`: paired GPU gain p50 | — | −0.1 to 3.5 µs, merged faster in 100–108 of 200 pairs |

Every export matched Direct byte for byte at both extents and across both
reloads in every run. The split control named `Main/upscale`, `Main/color` and
version 1 in both ordered modes. In the lightly loaded run, GPU p95 was within
1.5 µs of p50, and the merge pair's paired gain ran from 71.7 µs (p5) to 78.3 µs
(p95). Under load, p95 reached several milliseconds in both modes alike, so read
the paired p50 rather than p95. CPU `Render` time showed no
consistent difference: its paired p50 changed sign between runs. Merging leaves
allocations unchanged: the graph still owns the shared color and depth backing,
so merging removes only the intermediate store and load traffic, not memory. The
RHI logical peak over a run, both modes together, was 33,178,728 bytes for
`merge` and 66,356,224 bytes for `merge-split`.

The candidate meets the gate for this workload: the GPU gain repeats in every run
and the control shows none. `MergedOrderedGraph` is still opt-in, because the
ordered-graph profile is itself a pilot that `Direct` precedes, and only Metal has
measured it.

The remaining experiments have their own issues:
[reviewer traceability of a boundary](https://github.com/The-Ludus-Project/Ludus/issues/3856),
[a reviewer study separating eligibility from measured benefit](https://github.com/The-Ludus-Project/Ludus/issues/3857),
[attachment lifetimes across two legal pass orders](https://github.com/The-Ludus-Project/Ludus/issues/3858)
and, when a measured attachment budget justifies reuse within a frame,
[the final reader after pruning](https://github.com/The-Ludus-Project/Ludus/issues/3859).
Physical Vulkan, D3D12 and WebGPU evidence is
[its own issue](https://github.com/The-Ludus-Project/Ludus/issues/3869).

## Moved sections

These sections have their own pages. Old links to this page still arrive here.

### Trace scene optical connections

Moved to [Trace scene optical connections](wave-optics-rendering.md).

- <a id="in-focus-camera-aperture-diffraction"></a>[In-focus camera aperture diffraction](wave-optics-rendering.md#in-focus-camera-aperture-diffraction)
- <a id="switch-between-rgb-and-wave-rendering"></a>[Switch between RGB and wave rendering](wave-optics-rendering.md#switch-between-rgb-and-wave-rendering)
- <a id="write-wave-shading-in-a-custom-graph"></a>[Write wave shading in a custom graph](wave-optics-rendering.md#write-wave-shading-in-a-custom-graph)
- <a id="fields-phases-and-wavelengths"></a>[Fields, phases and wavelengths](wave-optics-rendering.md#fields-phases-and-wavelengths)
- <a id="build-edges-from-your-mesh-data"></a>[Build edges from your mesh data](wave-optics-rendering.md#build-edges-from-your-mesh-data)
- <a id="check-a-diffraction-point-on-a-mesh-edge"></a>[Check a diffraction point on a mesh edge](wave-optics-rendering.md#check-a-diffraction-point-on-a-mesh-edge)
- <a id="test-visibility-at-a-diffraction-point"></a>[Test visibility at a diffraction point](wave-optics-rendering.md#test-visibility-at-a-diffraction-point)
- <a id="regress-the-single-slit-visibility-fix-and-both-utd-legs"></a>[Regress the single-slit visibility fix and both UTD legs](wave-optics-rendering.md#regress-the-single-slit-visibility-fix-and-both-utd-legs)
- <a id="toggle-rgb-and-wave-with-a-graph-setting"></a>[Toggle RGB and Wave with a Graph setting](wave-optics-rendering.md#toggle-rgb-and-wave-with-a-graph-setting)
- <a id="resolve-the-wavelength-to-rgb"></a>[Resolve the wavelength to RGB](wave-optics-rendering.md#resolve-the-wavelength-to-rgb)
- <a id="declared-scalar-connection-integral"></a>[Declared scalar connection integral](wave-optics-rendering.md#declared-scalar-connection-integral)
- <a id="qualify-the-angular-spectrum-fft"></a>[Qualify the angular-spectrum FFT](wave-optics-rendering.md#qualify-the-angular-spectrum-fft)
- <a id="utd-edge-diffraction-connections"></a>[UTD edge diffraction connections](wave-optics-rendering.md#utd-edge-diffraction-connections)
- <a id="analytic-validation-of-the-utd-operator"></a>[Analytic validation of the UTD operator](wave-optics-rendering.md#analytic-validation-of-the-utd-operator)
- <a id="multiple-edge-diffraction"></a>[Multiple edge diffraction](wave-optics-rendering.md#multiple-edge-diffraction)
- <a id="fraunhofer-edge-diffraction-connections"></a>[Fraunhofer edge diffraction connections](wave-optics-rendering.md#fraunhofer-edge-diffraction-connections)
- <a id="relayed-connections-through-glass"></a>[Relayed connections through glass](wave-optics-rendering.md#relayed-connections-through-glass)
- <a id="astigmatic-relays"></a>[Astigmatic relays](wave-optics-rendering.md#astigmatic-relays)
- <a id="distant-and-environment-emission"></a>[Distant and environment emission](wave-optics-rendering.md#distant-and-environment-emission)
- <a id="bidirectional-optical-connections"></a>[Bidirectional optical connections](wave-optics-rendering.md#bidirectional-optical-connections)
- <a id="deeper-light-subpaths"></a>[Deeper light subpaths](wave-optics-rendering.md#deeper-light-subpaths)
- <a id="wave-aware-light-sampling"></a>[Wave-aware light sampling](wave-optics-rendering.md#wave-aware-light-sampling)
- <a id="spectral-optical-connections"></a>[Spectral optical connections](wave-optics-rendering.md#spectral-optical-connections)
- <a id="cpu-oracle-and-validation"></a>[CPU oracle and validation](wave-optics-rendering.md#cpu-oracle-and-validation)
- <a id="check-a-diffraction-renders-power-budget"></a>[Check a diffraction render's power budget](wave-optics-rendering.md#check-a-diffraction-renders-power-budget)

### Polarimetric wave tracing

Moved to [Polarimetric wave tracing](polarimetric-wave-tracing.md).

- <a id="representation"></a>[Representation](polarimetric-wave-tracing.md#representation)
- <a id="frames-and-the-rotation-between-vertices"></a>[Frames and the rotation between vertices](polarimetric-wave-tracing.md#frames-and-the-rotation-between-vertices)
- <a id="mueller-matrices-of-the-events"></a>[Mueller matrices of the events](polarimetric-wave-tracing.md#mueller-matrices-of-the-events)
- <a id="phase-matrices-of-volume-events"></a>[Phase matrices of volume events](polarimetric-wave-tracing.md#phase-matrices-of-volume-events)
- <a id="smooth-conductors"></a>[Smooth conductors](polarimetric-wave-tracing.md#smooth-conductors)
- <a id="spectral-conductor-indices"></a>[Spectral conductor indices](polarimetric-wave-tracing.md#spectral-conductor-indices)
- <a id="sources-and-sensor"></a>[Sources and sensor](polarimetric-wave-tracing.md#sources-and-sensor)
- <a id="circular-and-elliptical-polarization"></a>[Circular and elliptical polarization](polarimetric-wave-tracing.md#circular-and-elliptical-polarization)
- <a id="birefringent-plate"></a>[Birefringent plate](polarimetric-wave-tracing.md#birefringent-plate)
- <a id="connection-operators-and-polarization"></a>[Connection operators and polarization](polarimetric-wave-tracing.md#connection-operators-and-polarization)
- <a id="conducting-edges"></a>[Conducting edges](polarimetric-wave-tracing.md#conducting-edges)
- <a id="evidence-for-conducting-edges"></a>[Evidence for conducting edges](polarimetric-wave-tracing.md#evidence-for-conducting-edges)
- <a id="frame-and-grazing-singularities"></a>[Frame and grazing singularities](polarimetric-wave-tracing.md#frame-and-grazing-singularities)
- <a id="approximations-and-omissions"></a>[Approximations and omissions](polarimetric-wave-tracing.md#approximations-and-omissions)
- <a id="evidence-for-polarimetric-wave-tracing"></a>[Evidence for polarimetric wave tracing](polarimetric-wave-tracing.md#evidence-for-polarimetric-wave-tracing)

### Use diffraction templates and detectors

Moved to [Use diffraction templates and detectors](render-graph-diffraction-templates.md).

- <a id="render-partially-coherent-diffraction"></a>[Render partially coherent diffraction](render-graph-diffraction-templates.md#render-partially-coherent-diffraction)
- <a id="make-a-grating-and-a-natural-light-source"></a>[Make a grating and a natural light source](render-graph-diffraction-templates.md#make-a-grating-and-a-natural-light-source)
- <a id="what-the-passes-compute"></a>[What the passes compute](render-graph-diffraction-templates.md#what-the-passes-compute)
- <a id="render-practical-physical-optics"></a>[Render practical physical optics](render-graph-diffraction-templates.md#render-practical-physical-optics)
- <a id="materials-lights-and-coherence"></a>[Materials, lights and coherence](render-graph-diffraction-templates.md#materials-lights-and-coherence)
- <a id="what-the-passes-compute_1"></a>[What the passes compute](render-graph-diffraction-templates.md#what-the-passes-compute_1)
- <a id="read-a-planar-mask-in-a-graph"></a>[Read a planar mask in a graph](render-graph-diffraction-templates.md#read-a-planar-mask-in-a-graph)
- <a id="measure-a-field-on-a-virtual-detector"></a>[Measure a field on a virtual detector](render-graph-diffraction-templates.md#measure-a-field-on-a-virtual-detector)
- <a id="what-a-cell-holds"></a>[What a cell holds](render-graph-diffraction-templates.md#what-a-cell-holds)
- <a id="calibrate-a-planar-detector"></a>[Calibrate a planar detector](render-graph-diffraction-templates.md#calibrate-a-planar-detector)
- <a id="unresolved-cells"></a>[Unresolved cells](render-graph-diffraction-templates.md#unresolved-cells)
- <a id="virtual-detector-limits"></a>[Virtual detector limits](render-graph-diffraction-templates.md#virtual-detector-limits)
- <a id="qualify-an-incoherent-source-at-a-knife-edge"></a>[Qualify an incoherent source at a knife edge](render-graph-diffraction-templates.md#qualify-an-incoherent-source-at-a-knife-edge)
- <a id="bind-a-straight-diffraction-boundary"></a>[Bind a straight diffraction boundary](render-graph-diffraction-templates.md#bind-a-straight-diffraction-boundary)
- <a id="audit-measurement-ownership"></a>[Audit measurement ownership](render-graph-diffraction-templates.md#audit-measurement-ownership)
- <a id="evidence-for-the-virtual-detector"></a>[Evidence for the virtual detector](render-graph-diffraction-templates.md#evidence-for-the-virtual-detector)

### Execute a triangle ray pipeline

Moved to [Execute a triangle ray pipeline](render-graph-ray-passes.md).

- <a id="reuse-ray-callbacks-in-compute-pipelines"></a>[Reuse ray callbacks in compute pipelines](render-graph-ray-passes.md#reuse-ray-callbacks-in-compute-pipelines)
- <a id="bind-a-direction-proposal"></a>[Bind a direction proposal](render-graph-ray-passes.md#bind-a-direction-proposal)
- <a id="resolve-proposals-by-scene-role"></a>[Resolve proposals by scene role](render-graph-ray-passes.md#resolve-proposals-by-scene-role)
- <a id="bind-triangle-query-providers"></a>[Bind triangle query providers](render-graph-ray-passes.md#bind-triangle-query-providers)
- <a id="use-the-algorithm-library"></a>[Use the Algorithm Library](render-graph-ray-passes.md#use-the-algorithm-library)
- <a id="inspect-and-repair-a-direction-proposal"></a>[Inspect and repair a direction proposal](render-graph-ray-passes.md#inspect-and-repair-a-direction-proposal)
- <a id="query-provider-limits"></a>[Query provider limits](render-graph-ray-passes.md#query-provider-limits)
- <a id="qualify-dedicated-ray-stages"></a>[Qualify dedicated ray stages](render-graph-ray-passes.md#qualify-dedicated-ray-stages)
- <a id="support-developers-and-players-without-rt-hardware"></a>[Support developers and players without RT hardware](render-graph-ray-passes.md#support-developers-and-players-without-rt-hardware)
- <a id="see-which-nodes-cannot-run-here"></a>[See which nodes cannot run here](render-graph-ray-passes.md#see-which-nodes-cannot-run-here)
- <a id="order-ray-passes-and-share-persistent-buffers"></a>[Order ray passes and share persistent buffers](render-graph-ray-passes.md#order-ray-passes-and-share-persistent-buffers)
- <a id="link-one-kernel-per-ray-program"></a>[Link one kernel per ray program](render-graph-ray-passes.md#link-one-kernel-per-ray-program)
- <a id="intel-mesa-shader-uploads"></a>[Intel Mesa shader uploads](render-graph-ray-passes.md#intel-mesa-shader-uploads)
- <a id="size-an-ordered-buffer-from-a-shader-struct"></a>[Size an ordered Buffer from a shader struct](render-graph-ray-passes.md#size-an-ordered-buffer-from-a-shader-struct)
- <a id="access-an-ordered-buffer-by-port-name"></a>[Access an ordered Buffer by port name](render-graph-ray-passes.md#access-an-ordered-buffer-by-port-name)
- <a id="author-scene-compute-passes"></a>[Author scene compute passes](render-graph-ray-passes.md#author-scene-compute-passes)
- <a id="read-a-color-texture-from-an-earlier-pass"></a>[Read a color texture from an earlier pass](render-graph-ray-passes.md#read-a-color-texture-from-an-earlier-pass)
- <a id="write-a-texture-by-port-name-from-a-ray-shader"></a><a id="write-a-storage-texture-at-an-independent-launch-size"></a>[Write a texture by port name from a ray shader](render-graph-ray-passes.md#write-a-texture-by-port-name-from-a-ray-shader)
- <a id="trace-rays-in-a-buffer-only-scene-dispatch"></a>[Trace rays in a buffer-only scene dispatch](render-graph-ray-passes.md#trace-rays-in-a-buffer-only-scene-dispatch)

### Send World Data to render graphs

Moved to [Send World Data to render graphs](render-graph-world-data.md).

- <a id="resolve-world-optical-geometry"></a>[Resolve World optical geometry](render-graph-world-data.md#resolve-world-optical-geometry)
- <a id="pack-world-data-from-typed-host-values"></a>[Pack World Data from typed host values](render-graph-world-data.md#pack-world-data-from-typed-host-values)
- <a id="refresh-world-data-after-world-transforms"></a>[Refresh World Data after World transforms](render-graph-world-data.md#refresh-world-data-after-world-transforms)
- <a id="compute-world-data-in-project-c"></a>[Compute World Data in project C++](render-graph-world-data.md#compute-world-data-in-project-c)
- <a id="expand-entities-into-elements"></a>[Expand entities into elements](render-graph-world-data.md#expand-entities-into-elements)
- <a id="enumerate-the-boundaries-of-a-screen"></a>[Enumerate the boundaries of a screen](render-graph-world-data.md#enumerate-the-boundaries-of-a-screen)
- <a id="publish-finite-segments-and-corners"></a>[Publish finite segments and corners](render-graph-world-data.md#publish-finite-segments-and-corners)
- <a id="publish-world-data-across-frames-in-flight"></a>[Publish World Data across frames in flight](render-graph-world-data.md#publish-world-data-across-frames-in-flight)
- <a id="match-the-scene-inputs"></a>[Match the scene inputs](render-graph-world-data.md#match-the-scene-inputs)
- <a id="read-the-outcome"></a>[Read the outcome](render-graph-world-data.md#read-the-outcome)
- <a id="choose-the-bounds"></a>[Choose the bounds](render-graph-world-data.md#choose-the-bounds)
- <a id="publish-world-data-to-a-named-graph-input"></a>[Publish World Data to a named graph input](render-graph-world-data.md#publish-world-data-to-a-named-graph-input)
- <a id="bind-a-snapshot-by-name"></a>[Bind a snapshot by name](render-graph-world-data.md#bind-a-snapshot-by-name)
- <a id="share-and-validate-inputs"></a>[Share and validate inputs](render-graph-world-data.md#share-and-validate-inputs)
- <a id="prepare-world-collections-on-the-gpu"></a>[Prepare World collections on the GPU](render-graph-world-data.md#prepare-world-collections-on-the-gpu)
- <a id="map-world-fields-in-the-editor"></a>[Map World fields in the Editor](render-graph-world-data.md#map-world-fields-in-the-editor)
- <a id="repair-a-mapping"></a>[Repair a mapping](render-graph-world-data.md#repair-a-mapping)
- <a id="know-the-limits"></a>[Know the limits](render-graph-world-data.md#know-the-limits)

### Use the ReSTIR templates

Moved to [Use the ReSTIR templates](render-graph-restir-templates.md).

- <a id="use-the-built-in-restir-di-template"></a><a id="run-the-three-pass-restir-di-example"></a>[Use the built-in ReSTIR DI template](render-graph-restir-templates.md#use-the-built-in-restir-di-template)
- <a id="use-stochastic-pairwise-mis-for-large-spatial-kernels"></a>[Use stochastic pairwise MIS for large spatial kernels](render-graph-restir-templates.md#use-stochastic-pairwise-mis-for-large-spatial-kernels)
- <a id="use-the-method-in-custom-shaders"></a>[Use the method in custom shaders](render-graph-restir-templates.md#use-the-method-in-custom-shaders)
- <a id="run-the-production-restir-di-configuration"></a>[Run the production ReSTIR DI configuration](render-graph-restir-templates.md#run-the-production-restir-di-configuration)
- <a id="use-the-built-in-guided-restir-fg-template"></a>[Use the built-in Guided ReSTIR FG+ template](render-graph-restir-templates.md#use-the-built-in-guided-restir-fg-template)
- <a id="glossy-camera-parity-and-physical-receiver-edge"></a>[Glossy camera parity and physical receiver edge](render-graph-restir-templates.md#glossy-camera-parity-and-physical-receiver-edge)
- <a id="use-the-built-in-restir-gi-template"></a>[Use the built-in ReSTIR GI template](render-graph-restir-templates.md#use-the-built-in-restir-gi-template)
- <a id="use-the-conditional-restir-template"></a>[Use the conditional ReSTIR template](render-graph-restir-templates.md#use-the-conditional-restir-template)

### Use path tracing and light sampling templates

Moved to [Use path tracing and light sampling templates](render-graph-templates.md).

- <a id="select-emitters-per-screen-tile-tiled-vbuffer-nee"></a><a id="select-emitters-per-screen-tile"></a>[Select emitters per screen tile (tiled vbuffer NEE)](render-graph-templates.md#select-emitters-per-screen-tile-tiled-vbuffer-nee)
- <a id="profile-tile-preparation"></a>[Profile tile preparation](render-graph-templates.md#profile-tile-preparation)
- <a id="when-template-names-are-already-in-use"></a>[When template names are already in use](render-graph-templates.md#when-template-names-are-already-in-use)
- <a id="use-the-simple-triangle-loop-template"></a>[Use the simple triangle-loop template](render-graph-templates.md#use-the-simple-triangle-loop-template)
- <a id="use-the-compute-ray-tracing-template"></a>[Use the compute ray-tracing template](render-graph-templates.md#use-the-compute-ray-tracing-template)
- <a id="compare-light-and-bsdf-sampling-with-mis"></a>[Compare light and BSDF sampling with MIS](render-graph-templates.md#compare-light-and-bsdf-sampling-with-mis)
- <a id="resample-many-area-lights-with-projected-solid-angle-sampling"></a>[Resample many area lights with projected solid angle sampling](render-graph-templates.md#resample-many-area-lights-with-projected-solid-angle-sampling)
- <a id="compare-brdf-importance-sampling-for-polygonal-lights"></a>[Compare BRDF importance sampling for polygonal lights](render-graph-templates.md#compare-brdf-importance-sampling-for-polygonal-lights)
- <a id="sample-a-directional-luminaire-with-slice-sampling"></a>[Sample a directional luminaire with slice sampling](render-graph-templates.md#sample-a-directional-luminaire-with-slice-sampling)
- <a id="preview-two-rough-reflections-with-slice-sampling"></a>[Preview two rough reflections with slice sampling](render-graph-templates.md#preview-two-rough-reflections-with-slice-sampling)
- <a id="sample-lights-along-lines"></a>[Sample lights along lines](render-graph-templates.md#sample-lights-along-lines)
- <a id="combine-point-and-line-samples"></a>[Combine point and line samples](render-graph-templates.md#combine-point-and-line-samples)
- <a id="sample-one-more-vertex-with-a-geometry-hierarchy"></a>[Sample one more vertex with a geometry hierarchy](render-graph-templates.md#sample-one-more-vertex-with-a-geometry-hierarchy)
- <a id="use-the-rao-blackwellized-mh-template"></a>[Use the Rao-Blackwellized MH template](render-graph-templates.md#use-the-rao-blackwellized-mh-template)
- <a id="use-the-forward-lit-template"></a>[Use the forward-lit template](render-graph-templates.md#use-the-forward-lit-template)
- <a id="prepare-point-features-and-neighborhoods"></a>[Prepare point features and neighborhoods](render-graph-templates.md#prepare-point-features-and-neighborhoods)
- <a id="decode-trained-light-transformer-queries"></a>[Decode trained Light Transformer queries](render-graph-templates.md#decode-trained-light-transformer-queries)
- <a id="encode-a-trained-scene-and-use-the-light-transformer-template"></a>[Encode a trained scene and use the Light Transformer template](render-graph-templates.md#encode-a-trained-scene-and-use-the-light-transformer-template)

### Author scene-aware ray shaders

Moved to [Author scene-aware ray shaders](render-graph-scene-shaders.md).

- <a id="connect-or-expand-a-scene-bundle"></a>[Connect or expand a Scene bundle](render-graph-scene-shaders.md#connect-or-expand-a-scene-bundle)
- <a id="select-the-interface-in-the-manifest"></a>[Select the interface in the manifest](render-graph-scene-shaders.md#select-the-interface-in-the-manifest)
- <a id="bind-materials-and-lights-to-the-scene"></a>[Bind materials and lights to the scene](render-graph-scene-shaders.md#bind-materials-and-lights-to-the-scene)
- <a id="how-the-built-in-templates-treat-glass"></a>[How the built-in templates treat glass](render-graph-scene-shaders.md#how-the-built-in-templates-treat-glass)
- <a id="read-surfaces-sample-sources-and-trace-visibility"></a>[Read surfaces, sample sources and trace visibility](render-graph-scene-shaders.md#read-surfaces-sample-sources-and-trace-visibility)
- <a id="choose-a-visibility-receiver"></a>[Choose a visibility receiver](render-graph-scene-shaders.md#choose-a-visibility-receiver)
- <a id="migrate-calls-to-direction-operators"></a>[Migrate calls to direction operators](render-graph-scene-shaders.md#migrate-calls-to-direction-operators)
- <a id="name-results-and-kinds-with-the-scene-enumerations"></a>[Name results and kinds with the scene enumerations](render-graph-scene-shaders.md#name-results-and-kinds-with-the-scene-enumerations)
- <a id="share-primary-hit-records-between-passes"></a>[Share primary hit records between passes](render-graph-scene-shaders.md#share-primary-hit-records-between-passes)
- <a id="query-scenes-through-interface-v2"></a>[Query scenes through interface v2](render-graph-scene-shaders.md#query-scenes-through-interface-v2)
- <a id="reduce-mixed-scene-queries"></a>[Reduce mixed scene queries](render-graph-scene-shaders.md#reduce-mixed-scene-queries)
- <a id="share-primary-interactions-between-hybrid-visibility-and-ray-only-paths"></a>[Share primary interactions between hybrid visibility and ray-only paths](render-graph-scene-shaders.md#share-primary-interactions-between-hybrid-visibility-and-ray-only-paths)
- <a id="trace-voxel-grids"></a>[Trace voxel grids](render-graph-scene-shaders.md#trace-voxel-grids)
- <a id="trace-bounded-distance-fields"></a>[Trace bounded distance fields](render-graph-scene-shaders.md#trace-bounded-distance-fields)
- <a id="bounds-and-transform"></a>[Bounds and transform](render-graph-scene-shaders.md#bounds-and-transform)
- <a id="how-a-march-converges"></a>[How a march converges](render-graph-scene-shaders.md#how-a-march-converges)
- <a id="when-a-march-fails"></a>[When a march fails](render-graph-scene-shaders.md#when-a-march-fails)
- <a id="keep-shadows-when-edges-are-missing"></a>[Keep shadows when edges are missing](render-graph-scene-shaders.md#keep-shadows-when-edges-are-missing)
- <a id="when-the-provider-is-missing"></a>[When the provider is missing](render-graph-scene-shaders.md#when-the-provider-is-missing)
- <a id="evidence"></a>[Evidence](render-graph-scene-shaders.md#evidence)
- <a id="limits-of-this-release"></a>[Limits of this release](render-graph-scene-shaders.md#limits-of-this-release)
- <a id="trace-analytic-spheres-and-planes"></a>[Trace analytic spheres and planes](render-graph-scene-shaders.md#trace-analytic-spheres-and-planes)
- <a id="reuse-engine-shader-functions"></a>[Reuse engine shader functions](render-graph-scene-shaders.md#reuse-engine-shader-functions)
- <a id="find-the-visible-parts-of-a-segment"></a>[Find the visible parts of a segment](render-graph-scene-shaders.md#find-the-visible-parts-of-a-segment)
- <a id="raster-first-hits-and-secondary-rays"></a>[Raster first hits and secondary rays](render-graph-scene-shaders.md#raster-first-hits-and-secondary-rays)
- <a id="shadow-analytic-lights-with-rays"></a>[Shadow analytic lights with rays](render-graph-scene-shaders.md#shadow-analytic-lights-with-rays)
- <a id="migrate-existing-shader-draws"></a>[Migrate existing shader draws](render-graph-scene-shaders.md#migrate-existing-shader-draws)
- <a id="name-sampling-apis-and-proposal-hooks"></a>[Name sampling APIs and proposal hooks](render-graph-scene-shaders.md#name-sampling-apis-and-proposal-hooks)
- <a id="sample-scene-lights-from-the-invocation-stream"></a>[Sample scene lights from the invocation stream](render-graph-scene-shaders.md#sample-scene-lights-from-the-invocation-stream)
- <a id="sample-the-environment"></a>[Sample the environment](render-graph-scene-shaders.md#sample-the-environment)
- <a id="trace-rough-reflections"></a>[Trace rough reflections](render-graph-scene-shaders.md#trace-rough-reflections)
- <a id="trace-one-diffuse-bounce"></a>[Trace one diffuse bounce](render-graph-scene-shaders.md#trace-one-diffuse-bounce)
- <a id="select-emissive-triangles-by-power"></a>[Select emissive triangles by power](render-graph-scene-shaders.md#select-emissive-triangles-by-power)
- <a id="switch-between-color-inputs"></a>[Switch between color inputs](render-graph-scene-shaders.md#switch-between-color-inputs)
- <a id="disable-a-node"></a>[Disable a node](render-graph-scene-shaders.md#disable-a-node)
- <a id="switch-between-exported-routes"></a>[Switch between exported routes](render-graph-scene-shaders.md#switch-between-exported-routes)
- <a id="create-structured-reservoir-buffers"></a>[Create structured reservoir buffers](render-graph-scene-shaders.md#create-structured-reservoir-buffers)

### Check scene support and diagnose pixels

Moved to [Check scene support and diagnose pixels](render-graph-diagnostics.md).

- <a id="world-features"></a>[World features](render-graph-diagnostics.md#world-features)
- <a id="how-support-is-detected"></a>[How support is detected](render-graph-diagnostics.md#how-support-is-detected)
- <a id="find-what-a-graph-does-not-render"></a>[Find what a graph does not render](render-graph-diagnostics.md#find-what-a-graph-does-not-render)
- <a id="declare-scene-domains-per-role"></a>[Declare scene domains per role](render-graph-diagnostics.md#declare-scene-domains-per-role)
- <a id="edit-the-domains"></a>[Edit the domains](render-graph-diagnostics.md#edit-the-domains)
- <a id="what-each-pass-serves"></a>[What each pass serves](render-graph-diagnostics.md#what-each-pass-serves)
- <a id="see-how-one-object-takes-part"></a>[See how one object takes part](render-graph-diagnostics.md#see-how-one-object-takes-part)
- <a id="empty-work"></a>[Empty work](render-graph-diagnostics.md#empty-work)
- <a id="limits"></a>[Limits](render-graph-diagnostics.md#limits)
- <a id="explain-failed-pixels"></a>[Explain failed pixels](render-graph-diagnostics.md#explain-failed-pixels)
- <a id="capture-ray-paths-for-inspection"></a>[Capture ray paths for inspection](render-graph-diagnostics.md#capture-ray-paths-for-inspection)

### Scale, denoise and tone map output

Moved to [Scale, denoise and tone map output](render-graph-output.md).

- <a id="upscaling-presets"></a>[Upscaling presets](render-graph-output.md#upscaling-presets)
- <a id="run-metalfx-spatial"></a>[Run MetalFX Spatial](render-graph-output.md#run-metalfx-spatial)
- <a id="run-a-bilinear-upscale"></a>[Run a bilinear upscale](render-graph-output.md#run-a-bilinear-upscale)
- <a id="present-a-fixed-pixel-grid-on-macos"></a>[Present a fixed pixel grid on macOS](render-graph-output.md#present-a-fixed-pixel-grid-on-macos)
- <a id="run-the-pixel-comparison"></a>[Run the pixel comparison](render-graph-output.md#run-the-pixel-comparison)
- <a id="output-and-render-resolution"></a>[Output and render resolution](render-graph-output.md#output-and-render-resolution)
- <a id="share-render-sizes"></a>[Share render sizes](render-graph-output.md#share-render-sizes)
- <a id="denoise-ray-output-with-oidn"></a>[Denoise ray output with OIDN](render-graph-output.md#denoise-ray-output-with-oidn)
- <a id="build-and-platform-requirements"></a>[Build and platform requirements](render-graph-output.md#build-and-platform-requirements)
- <a id="tone-map-ray-output-explicitly"></a>[Tone map ray output explicitly](render-graph-output.md#tone-map-ray-output-explicitly)
- <a id="antialias-raster-output"></a>[Antialias raster output](render-graph-output.md#antialias-raster-output)
- <a id="accumulate-ray-samples-explicitly"></a>[Accumulate ray samples explicitly](render-graph-output.md#accumulate-ray-samples-explicitly)

### Control rendering from scripts and C++

Moved to [Control rendering from scripts and C++](render-scripts.md).

- <a id="declare-and-check-render-script-access"></a>[Declare and check render script access](render-scripts.md#declare-and-check-render-script-access)
- <a id="author-render-scripts-in-the-rendering-workspace"></a>[Author render scripts in the Rendering workspace](render-scripts.md#author-render-scripts-in-the-rendering-workspace)
- <a id="author-variables-and-events"></a>[Author variables and events](render-scripts.md#author-variables-and-events)
- <a id="save-and-compare-a-baseline"></a>[Save and compare a baseline](render-scripts.md#save-and-compare-a-baseline)
- <a id="run-a-scalar-callback-in-a-source-build"></a>[Run a scalar callback in a source build](render-scripts.md#run-a-scalar-callback-in-a-source-build)
- <a id="drive-the-host"></a>[Drive the host](render-scripts.md#drive-the-host)
- <a id="read-gpu-results-with-a-render-script"></a>[Read GPU results with a render script](render-scripts.md#read-gpu-results-with-a-render-script)
- <a id="declare-project-render-variables"></a>[Declare project render variables](render-scripts.md#declare-project-render-variables)
- <a id="schedule-operations-from-changes-and-render-events"></a>[Schedule operations from changes and render events](render-scripts.md#schedule-operations-from-changes-and-render-events)
- <a id="write-a-render-callback-in-c"></a>[Write a render callback in C++](render-scripts.md#write-a-render-callback-in-c)
- <a id="compare-pec-aperture-and-sensor-power"></a>[Compare PEC aperture and sensor power](render-scripts.md#compare-pec-aperture-and-sensor-power)
- <a id="stage-script-writes-and-optional-gpu-work"></a>[Stage script writes and optional GPU work](render-scripts.md#stage-script-writes-and-optional-gpu-work)
- <a id="run-render-scripts-in-a-player"></a>[Run render scripts in a player](render-scripts.md#run-render-scripts-in-a-player)

### Default clustered deferred lighting

<a id="default-clustered-forward-lighting"></a>Moved to [Default clustered deferred lighting](default-render-graph.md).

- <a id="try-dynamic-diffuse-global-illumination-ddgi"></a>[Try dynamic diffuse global illumination (DDGI)](default-render-graph.md#try-dynamic-diffuse-global-illumination-ddgi)
- <a id="try-screen-space-diffuse-gi"></a>[Try screen-space diffuse GI](default-render-graph.md#try-screen-space-diffuse-gi)
- <a id="mesh-light-culling"></a>[Mesh-light culling](default-render-graph.md#mesh-light-culling)
- <a id="check-masked-coverage-with-zprepass"></a>[Check masked coverage with ZPrepass](default-render-graph.md#check-masked-coverage-with-zprepass)
- <a id="clustered-light-assignment"></a>[Clustered light assignment](default-render-graph.md#clustered-light-assignment)
- <a id="baked-lighting-probe-gi-and-surface-charts"></a><a id="deferred-baked-probe-gi"></a>[Baked lighting: probe GI and surface charts](default-render-graph.md#baked-lighting-probe-gi-and-surface-charts)
- <a id="material-texture-minification"></a>[Material texture minification](default-render-graph.md#material-texture-minification)
- <a id="directional-shadows"></a>[Directional shadows](default-render-graph.md#directional-shadows)
- <a id="point-and-spot-shadows"></a>[Point and spot shadows](default-render-graph.md#point-and-spot-shadows)
- <a id="point-light-floor-replay-on-metal"></a>[Point-light floor replay on Metal](default-render-graph.md#point-light-floor-replay-on-metal)
- <a id="doorway-replay-on-metal"></a>[Doorway replay on Metal](default-render-graph.md#doorway-replay-on-metal)
- <a id="directional-allocation-beyond-the-near-split"></a>[Directional allocation beyond the near split](default-render-graph.md#directional-allocation-beyond-the-near-split)
- <a id="separate-contact-from-lost-coverage"></a>[Separate contact from lost coverage](default-render-graph.md#separate-contact-from-lost-coverage)
- <a id="static-far-receiver-control"></a>[Static far receiver control](default-render-graph.md#static-far-receiver-control)
- <a id="sky-visibility"></a>[Sky visibility](default-render-graph.md#sky-visibility)
- <a id="large-world-qualification"></a>[Large-World qualification](default-render-graph.md#large-world-qualification)
- <a id="lighting-views"></a>[Lighting views](default-render-graph.md#lighting-views)
- <a id="mesh-light-shadows"></a>[Mesh-light shadows](default-render-graph.md#mesh-light-shadows)
- <a id="measuring-a-penumbra-across-two-cube-faces"></a>[Measuring a penumbra across two cube faces](default-render-graph.md#measuring-a-penumbra-across-two-cube-faces)
- <a id="mesh-light-shadow-performance"></a>[Mesh-light shadow performance](default-render-graph.md#mesh-light-shadow-performance)

### Build render graph packages without the Editor

Moved to [Build render graph packages without the Editor](render-graph-packages.md).

- <a id="create-a-saved-graph-and-import-it"></a>[Create a saved graph and import it](render-graph-packages.md#create-a-saved-graph-and-import-it)
- <a id="offscreen-and-depth-only-roots"></a>[Offscreen and depth-only roots](render-graph-packages.md#offscreen-and-depth-only-roots)
- <a id="version-1-source-format"></a>[Version 1 source format](render-graph-packages.md#version-1-source-format)
- <a id="initialization-versions-and-order"></a>[Initialization, versions and order](render-graph-packages.md#initialization-versions-and-order)
- <a id="bounds-errors-and-verification"></a>[Bounds, errors and verification](render-graph-packages.md#bounds-errors-and-verification)
- <a id="build-explicit-shader-packages-rg1"></a>[Build explicit shader packages (RG1)](render-graph-packages.md#build-explicit-shader-packages-rg1)
- <a id="source-ownership-and-finite-choices"></a>[Source ownership and finite choices](render-graph-packages.md#source-ownership-and-finite-choices)
- <a id="generated-layouts-and-publication"></a>[Generated layouts and publication](render-graph-packages.md#generated-layouts-and-publication)
- <a id="attribute-shader-variant-costs"></a>[Attribute shader variant costs](render-graph-packages.md#attribute-shader-variant-costs)
- <a id="inspect-and-limit-sampled-shader-bindings"></a>[Inspect and limit sampled shader bindings](render-graph-packages.md#inspect-and-limit-sampled-shader-bindings)
- <a id="diagnose-a-reflected-texture-conflict"></a>[Diagnose a reflected texture conflict](render-graph-packages.md#diagnose-a-reflected-texture-conflict)
- <a id="masked-color-and-depth-fixture-record"></a>[Masked color and depth fixture record](render-graph-packages.md#masked-color-and-depth-fixture-record)
- <a id="device-pipeline-preparation"></a>[Device pipeline preparation](render-graph-packages.md#device-pipeline-preparation)
- <a id="native-renderer-reload-measurement"></a>[Native renderer reload measurement](render-graph-packages.md#native-renderer-reload-measurement)
- <a id="acceptance-evidence"></a>[Acceptance evidence](render-graph-packages.md#acceptance-evidence)
- <a id="execute-cooked-static-graphs-rg2"></a>[Execute cooked static graphs (RG2)](render-graph-packages.md#execute-cooked-static-graphs-rg2)
- <a id="change-part-of-a-mesh"></a>[Change part of a mesh](render-graph-packages.md#change-part-of-a-mesh)
- <a id="what-a-changed-scene-keeps"></a>[What a changed scene keeps](render-graph-packages.md#what-a-changed-scene-keeps)
- <a id="per-draw-uniform-values"></a>[Per-draw uniform values](render-graph-packages.md#per-draw-uniform-values)
- <a id="masked-coverage"></a>[Masked coverage](render-graph-packages.md#masked-coverage)
- <a id="select-and-order-draw-items"></a>[Select and order draw items](render-graph-packages.md#select-and-order-draw-items)
- <a id="masked-visibility-producers"></a>[Masked visibility producers](render-graph-packages.md#masked-visibility-producers)
- <a id="programs-written-in-lusl"></a>[Programs written in LUSL](render-graph-packages.md#programs-written-in-lusl)
- <a id="native-shader-worker-and-live-development-builds"></a>[Native shader worker and live development builds](render-graph-packages.md#native-shader-worker-and-live-development-builds)
- <a id="build-and-run-the-headless-compiler"></a>[Build and run the headless compiler](render-graph-packages.md#build-and-run-the-headless-compiler)
- <a id="windows-worker"></a>[Windows worker](render-graph-packages.md#windows-worker)
- <a id="editor-and-game-clients"></a>[Editor and game clients](render-graph-packages.md#editor-and-game-clients)
- <a id="portable-artifacts-and-device-compilation"></a>[Portable artifacts and device compilation](render-graph-packages.md#portable-artifacts-and-device-compilation)
- <a id="benchmark-and-acceptance"></a>[Benchmark and acceptance](render-graph-packages.md#benchmark-and-acceptance)
