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
| Know what the default graph draws | [Default clustered deferred lighting](#default-clustered-deferred-lighting) |
| Add, connect or arrange nodes | [Author pipeline nodes](#author-pipeline-nodes) and [Edit on the canvas](#edit-on-the-canvas) |
| Write a ray tracing or compute pass | [Execute a triangle ray pipeline](render-graph-ray-passes.md) and [Author scene-aware ray shaders](#author-scene-aware-ray-shaders) |
| Start from a ready-made technique | [Built-in templates](#built-in-templates) |
| Control rendering from a script or C++ | [Author render scripts](#author-render-scripts-in-the-rendering-workspace) and [Write a render callback in C++](#write-a-render-callback-in-c) |
| Render diffraction and other wave effects | [Trace scene optical connections](wave-optics-rendering.md), [polarized light](polarimetric-wave-tracing.md) and [diffraction templates and detectors](render-graph-diffraction-templates.md) |
| Find out why a graph fails | [Mapped diagnostics](#mapped-diagnostics) and [Explain failed pixels](#explain-failed-pixels) |
| Work without the Editor | [Create a saved graph and import it](#create-a-saved-graph-and-import-it) and [Build explicit shader packages](#build-explicit-shader-packages-rg1) |

Section names with RG0 to RG4 refer to [implementation stages](#implementation-stages-rg0-to-rg4).
You don't need them to edit a graph.

### Built-in templates

| Technique | Section |
| --- | --- |
| Compute path tracing | [Compute ray-tracing template](render-graph-ray-passes.md#use-the-compute-ray-tracing-template) |
| Many lights | [ReSTIR DI](render-graph-restir-templates.md#use-the-built-in-restir-di-template) and [projected solid angle sampling](render-graph-ray-passes.md#resample-many-area-lights-with-projected-solid-angle-sampling) |
| Indirect light | [ReSTIR GI](render-graph-restir-templates.md#use-the-built-in-restir-gi-template) and [Guided ReSTIR FG+](render-graph-restir-templates.md#use-the-built-in-guided-restir-fg-template) |
| Light and material sampling | [Compare light and BSDF sampling with MIS](render-graph-ray-passes.md#compare-light-and-bsdf-sampling-with-mis) |
| Forward lighting | [Forward-lit template](#use-the-forward-lit-template) |

More templates are described under [Execute a triangle ray pipeline](render-graph-ray-passes.md).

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
Choose **Final** and check [which features can replace the lighting shader](#lighting-views).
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
The draft also declares no reactive, responsive or transparency-and-composition
mask. FSR, XeSS and MetalFX accept such masks, and DLSS does not. Without one, an
adapter cannot weight surfaces that have no motion, such as particles and
transparency. An adapter that admits that content must first define a portable
mask input and its mapping to each algorithm. See
[temporal technique selection](../architecture/renderer-systems.md#modern-technique-selection).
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

### Present a fixed pixel grid on macOS

For a low-resolution raster project, keep the camera projection and the dither
pattern on the authored grid. The [Metal SDK fixture](../../tests/sdk_consumer/raster_baseline/pixel_grid.py)
builds two versions of the same `Default` graph. Each renders five opaque cubes
through the saved World camera to a single-sample **320 × 240** RGBA8Unorm
target with matching Depth32Float depth. The offscreen camera targets
`Main/color`. Use the `Main/output` Export in both hosts.

1. Leave **Four levels and ordered dither** (`EnablePixelPalette`) off to
   preserve the authored RGB bytes. Enable it and rebuild to run the
   [project fragment shader](../../tests/sdk_consumer/raster_baseline/pixel_grid.slang)
   in the color pass. Each channel rounds to adjacent codes among 0, 85, 170
   and 255. The upper code wins when the fractional interval reaches the
   threshold. From the top left, the repeating 2 × 2 thresholds are
   `[1, 5] / 8` above `[7, 3] / 8`. Black clear pixels stay black.
2. In the app, resolve `ScreenFit::IntegerFit` for the **backing pixel** extent
   from `GetNativeWindowInfo()`. Rebuild the presentation after resizing. Pass
   the exported texture, mapping and `PresentationTransfer::Srgb` to
   `PrepareSdrPresentation` and call `DrawPresentation` inside the acquired
   frame. The nearest sampler replicates the stored display codes. Keep the
   graph and export alive through submission.
3. On Retina, a resize from 320 × 240 to 640 × 480 points at backing scale 2
   changes the drawable from 640 × 480 to 1280 × 960. Applying the scale again
   would double both dimensions. Below 1×, `FractionalFallback` selects a
   centered aspect fit. Nearest minification skips texels and can lose dither
   phases.

| Drawable pixels | Content pixels | Left and top margins | Sampling |
| --- | --- | --- | --- |
| 640 × 480 | 640 × 480 | 0, 0 | 2 × 2 blocks |
| 1280 × 960 | 1280 × 960 | 0, 0 | 4 × 4 blocks |
| 854 × 602 | 640 × 480 | 107, 61 | 2 × 2 blocks |
| 256 × 200 | 256 × 192 | 0, 4 | 0.8× fractional fit |

**Scope.** The static raster profile has no general sampled input for a second
full-screen color pass. This fixture applies the effect to the final opaque
fragment before storage. Subsequent overlays would need their own policy.
World preview uses the fixed export and fits it to the widget. The Qt display
path has its own filtering, so inspect the export at native size to judge
phase. The app owns integer presentation. The built-in bilinear upscale
would interpolate the palette.

#### Run the pixel comparison

Use a logged-in Mac with Metal, the [development tools](../wiki/contribute/index.md),
Qt 6 including Quick and `macdeployqt`, Pillow, a development SDK with bundled
dependencies and the preview-enabled `ludus_editor_tests` executable. Supply
the Qt base prefix and choose a fresh output directory.

```bash
python3 tests/sdk_consumer/raster_baseline/pixel_grid.py \
  --editor out/build/macos-clang-development/apps/editor/ludus_editor_tests \
  --sdk out/install/macos-clang-development --qt "$(brew --prefix qtbase)" \
  --output out/pixel-grid
```

The driver stages a standalone consumer, cooks both graphs with the installed
SDK, bundles and signs the app locally, then moves it before launch. It compares
the World viewport raster capture at an 854 × 602 requested size and the SDK
export against independently projected RGB patches. Each mode repeats the
stationary pose and pans the orthographic camera by 0.025 m and 0.05 m from
the start. Edges move one and two source pixels left. The threshold at a given
screen pixel stays fixed even as a material moves through it.

The Metal drawable is framebuffer-only. The app checks the acquired size and
draws the same export and mapping to a readable RGBA8 attachment in the same
frame. Every RGB byte of that attachment, including magenta margins, must
match nearest replication or the fractional reference. This covers GPU
composition through submission. It does not measure panel scanout or the
window compositor. Inspect the per-case PNGs, logs and `results.json` under
the output directory. A pixel mismatch writes a difference image.

On 19 December 2026, World preview and the relocated Metal app passed
all 48 RGB comparisons on an Apple M5 at backing scale 2. Both hosts
used engine revision `eb224cba8`. The checks covered eight World exports,
eight SDK exports and 32 GPU presentations.
The west patch at (80, 160) was (40, 64, 180) throughout the bypass tile.
With the palette enabled the top row was (85, 85, 170), (0, 85, 170) and
the bottom row was (0, 0, 170), (85, 85, 170). In each mode the repeat
changed zero pixels. The two pans changed 576 and 1,152 pixels respectively
against the stationary export.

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

If a view-relative ray buffer would exceed 256 MiB, **Live Preview** reduces
the viewport reference proportionally until all such buffers fit. The Render
Preview panel shows the adjusted and original dimensions. Shrinking the window
restores full resolution as soon as the buffers fit. The saved graph, fixed
targets and explicit capture sizes stay unchanged. For an oversized capture,
reduce the requested resolution or the connected **RenderSize** scale.

The compiler normalizes scale fractions, propagates them through texture metadata
and subgraph bindings, and retains them in generated plans/runtime packages.
Attachment compatibility compares policies as well as nominal dimensions: a fixed
320 × 240 image and a half-view image are not guaranteed to match. A ray pass
that returns an image to a view-relative target uses **Match color target**.
A [storage texture dispatch](render-graph-ray-passes.md#write-a-texture-by-port-name-from-a-ray-shader)
can use a fixed launch with a view-relative texture.

For direct SDK use, pass the drawable width/height after the optional pool argument
to `RenderGraph::Initialize`. For `RenderGraphActivation`, call `Resize(width, height)`
before `Stage`. To prepare a replacement at a different resolution while the
current graph keeps drawing, use `StageAtSize`. It sets only the candidate's
initial reference. The next `Resize` applies to both graphs.
Supply an explicit reference for an offscreen export that uses a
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
texture/history imports remain unsupported. See [ordered ray passes](render-graph-ray-passes.md#order-ray-passes-and-share-persistent-buffers).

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
authors describe it as an inexact method. Appendix B, Theorem B.1 gives the
expected shortfall of each holding weight as `(1-rho)/(1-r2)`, where `rho` is
the state's mean acceptance probability and `r2` the mean squared rejection
probability of its proposals. It depends on the state, not on the capture
length, so unlike the ratio's finite-sample bias it need not vanish as the
capture grows. The shortfall is largest at states that rarely
accept a move. Under the `min(1, p(proposed) / p(current))` test, these are
paths much brighter than their proposals, so RB can darken isolated bright
features. A wider **MH_SMALL_STEP_RADIUS** makes such states more common. When
the RB `color` output stays darker than `standard` as the capture lengthens,
trust `standard`. Finite depth truncates the transport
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
arXiv:2605.09117v1 preprint, May 2026, section 5.4, Algorithm 5.2 and
Appendix B (bias of the truncated holding time).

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
[RIS and projected-solid-angle template](render-graph-ray-passes.md#resample-many-area-lights-with-projected-solid-angle-sampling)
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
| GetDistantCoherenceWidth | Declared spatial coherence width in metres of a directional light (`DirectLight::CoherenceWidthMeters`) or, for `GetEnvironmentLightIndex`, of the environment (`SceneShaderInputs::EnvironmentCoherenceWidthMeters`); zero for other sources, for a source without a declared width, and without the lights scene data. See [distant and environment emission](wave-optics-rendering.md#distant-and-environment-emission) |
| GetLuminaireCount / GetLuminaireInfo | The World's [panel luminaires](render-graph-ray-passes.md#sample-a-directional-luminaire-with-slice-sampling) in source-identity order: center, half extent, orthonormal tangent/bitangent/normal frame and beam profile. The current catalog excludes panels while their directional beam proposal is specialized; zero without the lights scene data |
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

#### Choose a visibility receiver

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

#### Migrate calls to direction operators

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

### Query scenes through interface v2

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

### Reduce mixed scene queries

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

### Share primary interactions between hybrid visibility and ray-only paths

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

### Trace voxel grids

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

### Trace bounded distance fields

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

#### Bounds and transform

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

#### How a march converges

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

#### When a march fails

A failed march is never reported as a miss.

| Case | Closest query | Visibility query |
| --- | --- | --- |
| The steps run out before the march can decide | Fails with **Traversal**, unless a certified hit of any representation is nearer than the undecided part | Reports a blocker when anything else certainly blocks the ray; otherwise fails with **Traversal** |
| The field does not change sign across the hit, such as a sheet thinner than the tolerance | Fails with **Scene data**, because there is no normal | Reports a blocker |

Raise **Maximum steps** for the first case and **Rounding** or a half size for
the second. A click in the viewport names the field, the case and the steps
spent. In C++, read `BoundedFieldStatus` and `BoundedFieldHit::Steps`.

#### Keep shadows when edges are missing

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

#### When the provider is missing

A graph that traces rays without `Field` refuses the World and names the
distance field, the closest-hit and visibility queries, and the repairs. The
viewport keeps its last image. A Scene that
[excludes the Field class](#declare-scene-domains-per-role) from every role the
graph traces is accepted.

#### Evidence

- The `[bounded-field]` renderer cases compare the CPU march with the closed-form
  intersection of the same solid as three boxes, twelve cylinders and eight
  spheres. They cover inside, tangent, grazing and unevenly scaled rays.
- The mixed-query GPU cases force an exhausted march and a sheet without a
  normal. They check the nearest surface and an off-camera blocker where a field
  crosses a mesh and a plane.
- The mixed path test compares raw linear GPU radiance with a CPU path tracer that
  uses the closed form. The integrator is the one used for the other
  representations.

#### Limits of this release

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

### Trace analytic spheres and planes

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

### Reuse engine shader functions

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
the [emitter chords](render-graph-ray-passes.md#sample-lights-along-lines) of line sampling and the default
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

### Find the visible parts of a segment

`FindVisibleLineIntervals` answers a visibility question for a whole segment at
once: which parts of it does a receiver see past opaque scene triangles? It is the
line query of Niels Billen and Philip Dutré,
[*Line Sampling for Direct Illumination*, Computer Graphics Forum 35(4), EGSR 2016](https://doi.org/10/f84z2h),
section 4, which intersects the shadow triangle spanned by the receiver and the
segment with each occluder. The [line-sampling template](render-graph-ray-passes.md#sample-lights-along-lines)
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
in the [line-sampling template](render-graph-ray-passes.md#sample-lights-along-lines)'s shading pass and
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
**Visibility + secondary rays — barebones**, **Visibility + secondary rays** or [**Tiled vbuffer NEE**](render-graph-ray-passes.md#select-emitters-per-screen-tile-tiled-vbuffer-nee).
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
| [Compute ray tracing — primary hits + direct lighting](render-graph-ray-passes.md#use-the-compute-ray-tracing-template) | `scene: Scene`, `view: View`, `color: ColorTexture` | `color: ColorTexture` |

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
[numbered copy](render-graph-ray-passes.md#when-template-names-are-already-in-use). The same canonical libraries back the New Render Graph starters and are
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
| **Tiled vbuffer NEE — many-light direct lighting** (`tiled-vbuffer-nee`) | The same raster producer feeds three ray passes that build one emitter-selection table per 16 × 16 tile and shade direct mesh-emitter lighting with MIS, then Accumulate. Exports visibility and depth for inspection. Requires native Metal or Vulkan ray tracing. See [Select emitters per screen tile](render-graph-ray-passes.md#select-emitters-per-screen-tile-tiled-vbuffer-nee). |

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
[Masked visibility producers](#masked-visibility-producers). The resolve uses the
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

#### Shadow analytic lights with rays

The **Hybrid shadows** starter is the first RT2 effect: raster primary visibility
with ray-traced visibility for the World's directional, point and spot lights.
[`main_shaders/shade.lusl`](../../modules/graphics/renderer/render_graphs/hybrid_shadows/main_shaders/shade.lusl) calls `LoadVisibilitySurface`, evaluates the resolved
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
so the template does not double light what [tiled vbuffer NEE](render-graph-ray-passes.md#select-emitters-per-screen-tile-tiled-vbuffer-nee)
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

#### Migrate existing shader draws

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

#### Sample the environment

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

#### Trace rough reflections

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
[tiled vbuffer NEE](render-graph-ray-passes.md#select-emitters-per-screen-tile-tiled-vbuffer-nee) and the later indirect-diffuse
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

### Declare scene domains per role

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

#### Edit the domains

1. Right-click the Scene node on the canvas and choose **Scene Domains → Edit
   Scene Domains...**. The same check boxes are in Properties and in the node's
   modal Details.
2. Check a role to declare it, then check its classes. A checked role without
   classes is excluded.
3. Save and build. Undo and redo treat each change as one step.

After a build is drawing, **Declare Used Roles** fills in the roles
that its passes serve. **Clear Scene Domains** removes the declaration.

#### What each pass serves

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

#### See how one object takes part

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

#### Empty work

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

#### Limits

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

### Antialias raster output

Add **Antialias** from the canvas's **Add Node** menu or Properties, after the
ToneMap of a clustered deferred raster pass. It smooths the visible edges of the
finished display image with FXAA 3.11. The
[engine default](#default-clustered-deferred-lighting) includes the node in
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

### Switch between color inputs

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

### Disable a node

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
An enabled active camera needs a rendered route to its target
(`RenderGraphCameraRouteMissing`). A graph without an enabled Export, Present
or exported configuration output fails with `RenderGraphUnboundOutput`.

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

**Inspect a contribution.** Create a [Veach & Guibas MIS graph](render-graph-ray-passes.md#compare-light-and-bsdf-sampling-with-mis)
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
   you give to players. See [what ships](#run-render-scripts-in-a-player).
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

### Declare and check render script access

RS1 checks metadata. It never opens the script source, evaluates Luau, loads a
provider, submits GPU work or changes graph eligibility. See [Run a scalar callback](#run-a-scalar-callback-in-a-source-build) for the opt-in host.
[Read GPU results](#read-gpu-results-with-a-render-script) covers the source-build readback service.
To do all of this from the canvas instead, follow [Author render scripts in the Rendering workspace](#author-render-scripts-in-the-rendering-workspace).
Uploads from scripts remain [planned work](../architecture/render-graph-authoring.md#project-render-scripts-and-debug-text).
An absent `ludus.render-scripts.json` grants nothing. Ordinary `resolve` still
works independently of this sidecar.

For the Menu example above, suppose the selected `Flat` configuration has
a retained ToneMap node called `map` in the root asset `Main`. Add this member
to the configuration in `graphs/Menu/main.lurender.json`, alongside `nodes`
and `edges`.

```json
"script_endpoints": {
  "version": 1,
  "ports": [
    {"id": "gain", "kind": "Input", "producer": "Main/map", "port": "exposure",
     "version": 0, "layout": "Float32", "access": "Write", "cadence": "BeforeRender"}
  ]
}
```

Check the closed root with `ludus render-graph validate graphs/Menu/main.lurender.json --configuration Flat`.
Create a regular project file `scripts/meter.luau`. Put the following in
`ludus.render-scripts.json` beside `ludus.rendering.json`.

```json
{
  "version": 1,
  "attachments": [
    {
      "id": "meter", "source": "scripts/meter.luau",
      "targets": [{"world": "assets/title.world.json"}],
      "graph": "menu", "root": "graphs/Menu/main.lurender.json", "configuration": "Flat",
      "ports": [
        {"id": "gain", "kind": "Input", "producer": "Main/map", "port": "exposure",
         "version": 0, "layout": "Float32", "access": "Write", "cadence": "BeforeRender"}
      ]
    }
  ]
}
```

```bash
ludus --json render-graph resolve-scripts --project . --world assets/title.world.json
```

Read `bindings.scripts.invocations` for the selected target, root and configuration.
The command accepts the same switches as [resolve](#resolve-a-world-or-scene-graph).
Native clients request `GraphBindingQuery::ScriptGrants` through `MakeGraphBindingRequest`.
Each invocation includes its ID, source, cadence, bytes and checked ports.
The graph semantic digest accompanies linked results. Invocations preserve
attachment order within each cadence. An error returns no invocations.
Inspect the reported field, correct the reference or rebind it and run again.

- Use the outermost World even for a scene imported into it. A direct scene
  needs its own `{"scene":"…luscene.json"}` target. List 1–256 distinct targets
  or explicitly choose `"targets":"allEligible"` to include every target
  eligible for this graph. Engine Raster has no ports. In legacy projects set
  both `graph` and `root` to the discovered project-relative root path.
- The root configuration alone exposes ports. Spell the full producer path
  with asset ID, every caller ID and node ID, for example `Main/left/draw`.
  Reusing a library in `Main/right` grants nothing there. Paths to allocations
  use the same convention. Copy each requested port from the declaration.
  Only a Buffer range may narrow. A changed path, layout, version, access or
  cadence requires rebinding. Labels never select ports.
- Use one cadence per attachment. Stage writes at `Activated`, `HostFrame` or
  `BeforeRender` on version 0. Read a named writer's positive version with
  `OnDemand`, `AfterAccumulation`, `EveryRender` or `{"every":4}` (2–65,535).
  Reads cannot drive writes in the same invocation. The sidecar has no feedback
  edges. [RS4 staging](#stage-script-writes-and-optional-gpu-work) declares them in C++.
  A second active writer to any part of the same input or buffer range fails,
  including through another endpoint ID or cadence.

Two more examples of individual ports follow. Use the real paths and
versions from your graph. The first requests two records beginning at byte 8.
The second reads an entire final texture.

```json
[
  {"id": "history", "kind": "Buffer", "producer": "Main/shade", "port": "history",
   "resource": "Main/history", "version": 3, "offset": 8, "count": 2,
   "layout": {"stride": 8, "fields": [{"id": "power", "type": "Float32"}, {"id": "index", "type": "UInt32"}]},
   "access": "Read", "cadence": {"every": 4}},
  {"id": "image", "kind": "Export", "producer": "Main/map", "port": "color",
   "resource": "Main/color", "version": 2, "layout": {"format": "RGBA8Unorm", "extent": [8, 4]},
   "access": "Read", "cadence": "OnDemand"}
]
```

| Version 1 boundary | Supported values and limits |
| --- | --- |
| Input | `ToneMap.exposure` is Float32 and `Accumulate.samples` is UInt32. The authored value remains the default. |
| Buffer | Fixed persistent `Buffer` with explicit bytes. For writes use its allocation path as producer and `buffer` as port. Reads name the actual pass output. One packed layout per allocation, 1–32 ordered Float32, Int32 or UInt32 fields. Stride is four bytes per field. Offset is stride-aligned, count is positive and the whole range must fit. |
| Export | Final offscreen export with fixed width and height, in RGBA8Unorm, RGBA16Float or Depth32Float. Export the result before requesting it. Presentation and transient images are unavailable. |
| Metadata | 256 KiB sidecar, up to 64 attachments. Each declaration or request lists 1–64 ports. Use the binding path and identifier rules above, with distinct IDs even across case variants. Both schemas reject unknown fields, duplicate keys and unsupported versions. The existing graph file budget still applies. |
| Transfers | Up to 64 MiB in total for the selected invocations, counting each requested range, scalar and image. This is an admission bound. No transfer is performed. |

### Author render scripts in the Rendering workspace

RS5 adds, runs and repairs the attachments above without leaving the live
view. It edits the graph's `script_endpoints`, `ludus.render-scripts.json` and
the callback together. One action is one Undo step, and one Save writes all
three. Everything here works with **Properties** hidden.

**Add a script**

1. Open a project graph and a World that [can select it](#bind-a-graph-to-worlds-and-scenes).
   If the graph is not bound yet, Add explains why and offers **Bind to World
   or Scene…**.
2. Right-click a node and choose **Add Render Script…**. The same command is
   in the canvas menu, in node Details and in the **Scripts** view.
3. Pick the endpoint. The list holds what the active configuration really
   offers: a ToneMap exposure or an Accumulate sample limit to drive, and a
   persistent Buffer or a fixed-size export to read. An entry that cannot be
   used is disabled and says why.
4. Pick the implementation: a ready operation (hold, ease, pulse, watch,
   running average, change), an existing `.luau` file, or another endpoint of
   an existing script. **New C++ callback** copies a typed stub that binds the
   endpoint in your own host. The Editor does not run that stub. For C++ that
   the Editor builds and runs, [compute render variables in **View > Logic**](#write-a-render-callback-in-c).
   Those callbacks have no graph endpoint, so Scripts leaves them to Logic.
5. Pick the trigger, the Worlds or scenes it runs for and the builds that
   include it, then **Add Script**. Choose **Development builds only** for a
   script that measures or reports. A
   [shipping player](#run-render-scripts-in-a-player) leaves it out.

The node gets a badge below its card. Right-click the node to run, cancel,
bypass, edit, rebind or remove the script.

**Edit and run**

The **Scripts** view lists every script of the graph beside its code. Typing
checks the draft with the project tools and applies it to the live view after
a short pause. The draft is not saved, the graph is not edited and no shader is
built. **Save** writes the callback with the graph. The code has its own Undo.

Adding, rebinding or removing a script edits the graph's endpoints, so the graph
builds again. Editing a body does not. On an Apple M5, a debug Editor took 1.1 to
1.8 seconds from the last keystroke to the live value while other builds loaded
the host, including the typing pause, the strict check and the compile. The
[GPU coverage ledger](gpu-coverage-ledger.md#ledger) records the run.

| State | Meaning |
| --- | --- |
| Inactive | The open World or the active configuration does not select it |
| Pending | Accepted, but no result from this version yet |
| Live | The value or result belongs to the newest request. The next frame draws a new value |
| Previous | A newer request exists. The last accepted value stays in use |
| Suspended | The callback failed while running. Edit it or choose **Run** |
| Problem | The request or source needs a repair. The version before it keeps running |
| Bypassed | Off for this session. The graph draws its authored values |

**Requested** names the newest render the script was asked about. **From** names
the render that its value or result came from. They differ while a result is
late. Switching Worlds starts a new activation: a result of World A never
reaches World B, nor a later visit to World A. Two viewports of one World show
the same rendered graph, so a script runs once per render, not once per
viewport. Hiding overlays or the Scripts view does not stop a script.

**Repair**

| Cause | What happens | Repair |
| --- | --- | --- |
| Renamed node or configuration | Endpoints and attachments follow in the same edit | None needed |
| Removed node, disconnected export, changed layout | The attachment stays and shows the failing endpoint | **Rebind…** lists endpoints of the same kind and layout |
| Disabled node | The attachment stays and names the node | Enable the node, or **Rebind…** |
| Missing source file | The attachment stays | **Choose Another Source…** |
| Compile error | The line is marked and the accepted version keeps running | **Go to Problem** |
| Callback edited elsewhere while you edit it | The Editor finds the change at once or when you return to it, and Save stops before it overwrites the file | **Keep My Version** or **Reload File** in Scripts |
| Value outside the input's range | The authored value draws | Write a value in the range that the message names |
| Failed shader build | The last good graph keeps drawing with its script values | Repair the shader |

**Remove Script** asks first and names the endpoints it takes away. The source
file stays in the project.

**Set up the provider.** Authoring and endpoint checks need only the project
tools. Running a callback also needs the Luau tools and a source build of the
Editor. When they are missing, Scripts shows these commands with a Copy button.

```bash
./scripts/script-provider bootstrap
./scripts/configure <preset> -DLUDUS_BUILD_RENDER_SCRIPTS=ON
./scripts/build <preset>
```

The Editor runs callbacks in a separate `ludus_render_script_worker` process
that has no project, file or device access. If it stops, the accepted values
stay, labelled Previous, and **Run** starts it again.

**Limits.** The live preview drives ToneMap exposure (0.01–64) and Accumulate
samples (1–4096). It reads RGBA8 exports as one mean per channel and Buffers as
up to 32 values, or as one sum per field beyond that. Buffer writes and other
formats are listed with a reason but do not run in the preview. Attachments that
read or write variables run too; [author them in **Variables**](#author-variables-and-events). Ray-path, capture-profile and library captures use the authored
values. **Play** and packaged Worlds
[run the scripts in the player](#run-render-scripts-in-a-player). The browser
Editor can edit attachments but cannot run them.

**Stable identities.** `GetRenderScriptIdentity` returns the attachment ID, its
endpoint IDs and its trigger as `<attachment>/<cadence>`. Rebinding, renaming a
producer or moving the source keeps the attachment and endpoint IDs, so other
views can refer to them.

### Author variables and events

RV3 keeps values between events without a handwritten script. A **variable**
holds one value, such as an exposure or a sensor sum. An **event** computes a
variable, supplies a graph input, or compares and logs results. Both are the
[declarations](#declare-project-render-variables) and
[scheduled operations](#schedule-operations-from-changes-and-render-events) of
`ludus.render-scripts.json`. One action is one Undo step, and Save writes them
with the graph. Everything works with **Properties** hidden. Running events
needs the same [provider](#author-render-scripts-in-the-rendering-workspace) as
scripts.

**Follow a World light with the exposure**

1. In World, select the light. Right-click **Intensity** and choose **Create
   Render Variable…**. Accept the form. The variable follows the field.
2. In **Rendering → Variables**, choose **New Variable…**. Name it, for example
   *Gain*, and set its default to 0.5.
3. On the canvas, right-click the ToneMap node and choose **Variables → Supply
   exposure from a Variable…**. Keep **New variable** and name it *Exposure*.
   It starts with the authored exposure, so the image does not change yet.
4. In **Variables**, choose **New Event…**. Pick **Multiply**, check the light
   variable and *Gain*, and save to *Exposure*.

The exposure now follows the light. Moving the camera does not run the
multiplication again.

**Sum a sensor**

1. Give the graph a result that can be read: a persistent Buffer, or an RGBA8
   export with a fixed size.
2. Right-click its node and choose **Variables → Save a Result of … to a
   Variable…**. **Sum** is selected. It runs once after accumulation, or after
   every render when the graph does not accumulate. The form lists only the
   triggers that the graph reaches.
3. Add a **Log** event that reads the new variable to list the last 64 runs, or
   a **Compare** event to show its difference from a reference as a percentage.

**Ways to reach each operation**

| Task | Pointer | Keyboard |
| --- | --- | --- |
| Create from a port | Right-click the node, or drop a variable on it | Menu key on the selected node |
| Create from a World field | Right-click the field | Menu key in the field |
| Read a variable | Drag it onto an event | **Connect** in the details, or the row's menu key |
| Write a variable | Drag the event onto it | **Connect** |
| Rename, edit, remove | Row menu | F2, Return, Delete |

Drag a variable over the **Canvas** button to show the canvas first. Below 760
pixels the view shows **Variables**, **Events** or **Details**, one at a time,
and keeps the selection. The desktop Editor has no controller navigation, so
this view has none.

**Choose a scope**

The form says how many values exist and when they reset.

| Choice | Saved scope | Reset |
| --- | --- | --- |
| Project | `Project` | The project closes |
| World | `Target` | Another World or scene opens, also on return |
| Graph | `Graph` | Another graph or configuration draws |
| Camera view | `View` | The view closes |
| Frame, Render, Capture | same name | Each new one |

An event can write a variable only if one instance of it receives one value. A
value per camera view cannot feed a value per World. The refused draft offers
to match the scopes.

**Operations.** **Sum**, **Average**, **Minimum**, **Maximum**, **Multiply**,
**Divide**, **Compare**, **Supply a Graph Input**, **Watch** and **Log** write
ordinary project Luau in `scripts/render/`. **New Luau Callback** writes a typed
stub. **Edit Code** opens either in **Scripts**. Inputs are numbered in ID order,
current values first, then previous ones. When a connection changes, the Editor
renumbers `event.Inputs[N]` and the write calls. A line that used a removed input
stops with an error that names it. Undo restores the earlier text. An event that
loses its last variable keeps its code: one with a graph port moves to
**Scripts**, and any other asks you to connect a variable or remove it. Watch
and Log are left out of shipping builds.

**Choose when an event runs.** A new event runs **When inputs change** or right
after its producer. **Edit…** adds watched sources: a World field, a change of
one object, any light or geometry, a Graph setting, time, the camera or the
seed. An event that reads a value written later in the frame receives the
previous one, which needs a default.

**Inspect the live values.** Select a row to see its value and state, what
changed it, the frame it came from, its writer and readers, and its size. An
event also shows its numbered inputs, what it wrote, how often it ran, how many
renders reused the result, and its time on the CPU side. That time comes from
the host clock, so it needs no GPU timing queries.

| State | Meaning |
| --- | --- |
| Current | Produced from the newest inputs |
| Previous | An accepted value from before the last change |
| Pending | The producer is running or waiting |
| Failed | The last run failed. The accepted value stays in use |
| Blocked | An input is unavailable. Repair its producer |
| Unset | No value yet |

**Draft and live.** The last accepted version keeps running until your edit is
checked and every changed callback has loaded. The top line says so, names the
problem and offers the repair, such as **Give Gain a Default**, **Read the
Previous Gain**, **Keep One Gain per World** or **Go to Problem**. **Replay
Last Inputs** evaluates one event again with its frozen inputs, in a separate
script host. It writes nothing and draws nothing. **Return to Live** ends it.

Renaming a variable or editing a callback builds no shader. Adding an event with
a graph input or result edits the graph's endpoints, so the graph builds once.
An idle view runs nothing.

**Limits.** A callback reads up to 16 numbers and writes Float32 and UInt32
values. Vectors, records and arrays belong to
[C++ callbacks](#write-a-render-callback-in-c), which this view lists but
**View > Logic** edits and runs. A World field variable follows the World that
the viewport draws, including Inspector edits that you have not applied yet. [A built game](#run-render-scripts-in-a-player) keeps the value the World
was saved with. A value that the next render reads causes one more render, never
a loop. [Save a value as a baseline](#save-and-compare-a-baseline) to check a
later implementation against it. The browser Editor edits variables but cannot
run events.

**Evidence.** Two automated journeys, `[.render-logic-journey]`, start from a
clean project. A test drives the forms, menus and keys above with Properties
hidden, so the times measure the Editor and not a person. The sensor journey
first gives the graph's targets a fixed size by editing the graph file.

At commit `935c91701` (2026-12-26) each journey created its project against an SDK
installed outside the source tree. Project creation verified the setup, first
build and tests before the clock started, and the Editor resolved the shader
tools from that project's SDK selection. The debug Editor and the Luau provider
came from the source build, which scripts require. The host was an Apple M5 with
Metal, macOS 26.6 and a device pixel ratio of 2.

| Exposure that follows a light | Seconds | Sum of a rendered sensor | Seconds |
| --- | --- | --- | --- |
| Template draws the World | 30.0 | Template draws the World | 29.2 |
| Variable follows the light | 36.0 | Sensor graph draws | 33.7 |
| Exposure is live | 53.7 | Sum is live | 40.1 |
| Light and camera edits checked | 57.6 | Log added, sum follows the light | 55.6 |
| Failed build recovered | 81.1 | Replay and return to live, complete | 81.2 |
| Saved, conflict settled, reopened | 90.4 | | |
| Narrow and idle views, complete | 96.0 | | |

- **No shader rebuild.** A label edit and then a body edit started 0 shader builds
  and kept the presented graph.
- **No idle refresh.** With nothing changing, the exposure view ran 0 events and
  drew 0 frames in 2 seconds. The sensor view ran 0 events in the same time.
- `ludus_render_graph_configuration_tests "Label and body edits build no shaders*"`
  checks both without a display.

The test sends the input method events for the Korean names and the event that the
author returned to the Editor. Nobody has typed with a live input method. The
journeys need a display session: run them with `QT_QPA_PLATFORM=cocoa` and
`LUDUS_RENDER_SCRIPT_WORKER`. Set `LUDUS_SETUP_TEST_SDK` to an installed SDK prefix
to use it; without it they take the shader helper from the build tree.

### Save and compare a baseline

A **baseline** keeps an accepted value in the project with its unit, scene,
view, inputs, method, sample evidence and tolerance. Later you compare the live
value, or another saved one, with it. Saving is always your action: no render,
replay or comparison writes a baseline.

**Save one**

1. Draw the graph in the viewport and wait until the value is **Current**.
2. In **Rendering → Variables**, select the variable and choose **Save as
   Baseline…**. The row's menu key and the canvas menu **Variables** offer the
   same command. The values freeze when the form opens.
3. Name it and tick the values to keep. Set their uncertainty and the allowed
   difference, in the value's unit, as a percentage, or both. The larger limit
   applies.
4. Under **Must stay the same**, tick the Graph settings and input variables
   that define the problem, such as a wavelength or a receiver width. Leave
   sampling choices clear. Clear **Depends on the camera and viewport size** when
   no saved value uses the view.
5. Choose **Save**. The file is `render-baselines/<name>.json`. Commit it with
   the project.

A name that exists asks before it is replaced and names what would be lost;
Cancel is the default. If the file cannot be written, the form stays open with
the reason and the earlier file is unchanged.

**Choose the uncertainty**

| Choice | Use it for |
| --- | --- |
| None | A value without noise, such as a setting or a deterministic render |
| Unknown | A sampled value whose noise you have not measured. Its difference is shown, but it never passes |
| Enter a standard deviation | A noise level you measured |
| Standard deviation in … | Another variable with the same unit that estimates the noise |

A value that a completed render produces starts as **Unknown**, because the
Editor cannot tell whether that render is deterministic.

**Compare with it.** Choose **Compare with Baseline…** in the same places. The
window lists the value, its signed and absolute difference, the limit, the
uncertainty and every changed input. **Copy Report** copies it as text.

| Verdict | Meaning |
| --- | --- |
| Passed | The difference and its uncertainty are within the limit |
| Failed | The difference exceeds the limit by more than its uncertainty |
| Unresolved | The uncertainty is unknown or too large to decide, or a percentage has no meaning because the baseline is zero or lost in its noise |
| Not comparable | An input that defines the problem changed, or a value is missing, stale, not finite or in another unit. The message names the repair |

The uncertainty of a difference is twice the root of the summed squares of both
standard deviations. Set an absolute limit for a baseline near zero.

**Compare another method.** A changed graph, shader, event, or an input you left
clear stops the comparison until you tick **Allow a method change**. Use it to
check a sampled estimate against an exhaustive one. The World, its asset files,
the fixed view, fixed inputs and units must still match. Samples, the device and
tool versions are listed and never stop a comparison. A seed is an ordinary Graph
setting or variable, so it is listed under its own name. A changed quadrature
convention is a changed event or shader: check that it still estimates the same
quantity before you allow it.

**Without the Editor.** The command reads the same files with the same
comparator, and needs no GPU. `--check` exits with an error unless the verdict is
Passed. Paths inside a record are relative, so a moved or cloned project works.

```bash
ludus render-graph list-results --project .
ludus render-graph compare-results render-baselines/exhaustive.json render-baselines/slice.json --allow-method-change --check
```

To check a new implementation, save its value under a second name and compare the
two records. `save-result` and `compare-result` read a frozen capture from
standard input; the Editor uses them.

**Link the picture.** **Capture record** accepts the `comparison.json` of a
[render capture](editor-workspace.md#capture-the-render-graph) inside the
project. The baseline stores its path and digest, and comparing reports a missing
or changed capture. The baseline itself holds no image.

**Limits.** Each value is compared on its own, up to the declared
[variable limits](#declare-project-render-variables). A record holds typed values
and descriptions, never a script, a live context or a device handle. Its digest
detects an edited or damaged file; it is not a signature. Save again instead of
editing it. The browser Editor has no live graph, so it cannot save one.

**Evidence.** At commit `db5f6dfb7` (2026-12-29) the sensor journey of
[Author variables and events](#author-variables-and-events) also saved its sum
and compared it, on the same Apple M5 host with Metal. The project was created
against an installed SDK, and the Luau provider came from the source build.

![Save form with one sensor sum, no uncertainty and an allowed difference of 1 percent](../assets/editor/render-baseline-save.png)

- An unchanged render passed, and comparing it presented no new frame.
- An event that multiplies the sum by 1.05 was not comparable until the test
  allowed the method change. Then it failed: +5 % against a 1 % limit.
- A changed light was refused, although the value itself had moved by only 0.11 %.
- With the records moved to another folder, `compare-results --check` passed.

![Failed comparison: signed difference 5 percent, allowed 0.01061](../assets/editor/render-baseline-bias.png)

![Not comparable: the light component and the scene assets changed](../assets/editor/render-baseline-light.png)

The times are not comparable with the table above, because the host was busy. Set
`LUDUS_RESULT_IMAGES=<folder>` to save the pictures of a run. A damaged file, a
failed write and nonfinite values are covered without a device by
`scripts/python/test_render_graph_results.py` and
`ludus_render_graph_configuration_tests "[render-logic]"`.

### Run a scalar callback in a source build

The opt-in RS2 host runs on the presentation owner thread. Its headless
test graph consumes the `gain` input above. The Editor's
[Scripts view](#author-render-scripts-in-the-rendering-workspace) runs the same
host in a worker process. The player does not yet run these callbacks. This stage covers scalar commands and
CPU-supplied completion events. [Device reads](#read-gpu-results-with-a-render-script)
supply those events from completed renders. The RV2
[dependency schedule](#schedule-operations-from-changes-and-render-events)
can run `InputsChanged` programs as its operations. Uploads and installed
player packaging have
[separate milestones](../architecture/render-graph-authoring.md#delivery-and-performance-checks).

After normal checkout setup, prepare the paired compiler and analyzer.
Use your native development preset in place of the Linux one below.
The feature adds no dependencies to an ordinary build with scripting off.

```bash
./scripts/script-provider bootstrap
cmake --preset linux-clang-development -DLUDUS_BUILD_RENDER_SCRIPTS=ON -DLUDUS_WARNINGS_AS_ERRORS=ON
cmake --build --preset linux-clang-development --target ludus_render_script_tests
ctest --preset linux-clang-development -V -R '^ludus_render_script_tests$'
```

For the Menu example, save this complete callback body in
`scripts/meter.luau`. The cooker supplies the function signature.
The first port is `gain`. Each view has its own counter.

```lua
--!strict
api.WriteFloat32(1, 1 + event.State * 0.01)
api.SetState(event.State + 1)
```

From the engine checkout, run
`python3 scripts/python/render_script_cook.py --project /path/to/project --world assets/title.world.json`.
The command resolves the same grants as `resolve-scripts`, checks strict
types and emits JSON with base64 bytecode on each selected invocation.
Use a trusted project and send only the paired cooker's output to the host.
Never load downloaded bytecode. An empty selection needs no provider.
A missing directive, source over 128 KiB, incompatible type or unsupported
transfer fails the cook. Repair the named source or rebind the port before
applying. A script-only edit repeats this cook without compiling shaders.

#### Drive the host

Link the source target `Ludus::RenderScripts` and include
`<ludus/runtime/render_scripts/host.hpp>`. Use the
`ludus::runtime::render_scripts` namespace. See
`modules/runtime/render_scripts/tests/host_tests.cpp` for the presentation
loop and native adapter. It supplies synthetic presentation deltas in
[the presentation phase](../architecture/frame-update.md#presentation-and-rendering).
A real host supplies elapsed seconds after gameplay ticks and before view
preparation. Call only on that owner thread, outside encoding.

1. Keep the resolved target, root, configuration, digest and ordered grants
   together. For each invocation in order, build one `Program` with the
   resolved `Trigger`, ordered `Ports` layouts and decoded `Bytecode`.
   Alternatively register a trusted static `NativeOrNull` function with the
   same grants. Never grant ports by display name. Use a separate portless
   `Observe` subscription for lifecycle diagnostics.
2. Call `Host::Apply` with nonzero session, target activation, graph instance
   and increasing script generation IDs. Use a separate host and nonzero
   capture ID for a private run. A new generation starts with zero state.
   Apply prepares VMs and runs activation before retiring the old generation.
   Keep the previous plan on failure. On success discard its outstanding
   work and consume the new activation batch.
3. Dispatch committed `InputsChanged` revisions, then one `HostFrame` per
   presentation. Frame serials start at one. Supply zero simulation delta
   on pause. Both deltas are clamped to 0–250 ms. A capture accepts one
   frozen presentation and forces zero simulation delta.
4. Dispatch `BeforeRender` only for scheduled views, with a nonzero view
   ID and increasing logical render serial per view. Include the sample
   index and optional epoch. On `Committed`, consume all commands in
   attachment order and writes in declared port order. Resolve each
   zero-based attachment and one-based port against the saved grants.
   Repeated bands of the current execution return `Reused`. Use its
   frozen inputs without replaying effects. Other statuses leave the
   caller's batch unchanged.
5. Dispatch `Submitted` on accepted enqueue. Include a new increasing
   request ID if a CPU summary will follow. Send `AccumulationComplete`
   for the final submitted sample of each increasing epoch before replacing
   that execution. Deliver `ResultsReady` only after completion, using the
   original owner, frame, view, render and request IDs. This can be later
   than another presentation. It never advances time. Call `Retire` to
   cancel a capture or end an activation. Stale deliveries cannot publish.

The read-only Luau event mirrors the C++ numeric fields, with instance
fields directly on `event` and `Phase` numbered from zero in declaration
order. `Result` and the read-only `Results` array are absent until results
are ready. `Result` is the first value. Use `api.WriteFloat32`
or `api.WriteUInt32` once per granted input, `api.Report` for a finite
numeric diagnostic and `api.SetState` for a finite callback-local scalar.
State is shared across host phases and separate per view for view events.
Validation failure discards all commands and state changes for the event.
A VM fault requires a fresh Apply. Native adapters must bound their own
work and stage all effects through `Commands`. They have no plugin loader.

Each generation supports 64 programs, eight view IDs and one outstanding
CPU request per view. Deliver or cancel the request before reserving another.
The default per-program VM heap is 1 MiB, with a separate bytecode copy
bounded by the same size. Initialization and each call allow 10,000 Luau
interpreter steps by default, plus the runtime safepoint guard. The event
budget is 64 commands including diagnostics. Reduce work, live data or
message volume on rejection. The test reports cook and replacement
latency separately and measures 1,000 disabled and enabled presentations.

### Read GPU results with a render script

RS3 copies selected results of a completed render without waiting for the GPU
and reduces them on the CPU. The renderer-owned `ResultReadback` service in
`<ludus/graphics/renderer/result_readback.hpp>` orders the copies. The RS2 host
delivers each result once to the `ResultsReady` callback. No GPU work happens
until a stream asks for a read. The Editor's
[Scripts view](#author-render-scripts-in-the-rendering-workspace) schedules
reads of the live preview. The player does not yet; a native host drives the
loop below.

1. Call `ResultReadback::Initialize` once per device. Give each attachment a
   `ReadbackSchedule` per view with the grant's cadence. Use `OnDemand`,
   `AfterAccumulation`, `EveryRender` or `EveryNRenders` with 2–65,535.
   Call `Demand` for a manual run. A second click while a read is armed or in
   flight returns `Busy`.
2. After each service turn, call `ShouldRead` with whether a render was
   submitted, the epoch, whether its final sample was submitted and
   `HasOutstanding` for that attachment and view. True means request one set
   now. Periodic reads that fall due while a set is in flight are coalesced
   to the newest render and counted by `GetSkippedReads`.
3. Between frames, after the producing render completed and before the next
   `Render`, resolve each granted source with `ResolveGraphReadback`. Use a
   persistent buffer range, a ray pass's accumulation buffer or a final
   RGBA8 export rectangle. `Pending` means the producer has not completed.
   Describe the typed fields: `Float32`, `Int32`, `UInt32` or `Unorm8`, as one
   `Value` or a compensated `Sum` over a stride. Call `Request` with the
   render's identity and the request serial sent with `Submitted`.
4. Keep rendering. On later service turns call `Poll`. A `Ready` result
   carries values in field order with its original view, frame, render,
   revision, epoch, sample and request. Pass them to `Host::Dispatch` as a
   `ResultsReady` event with `Results`. On `Failed` or `DeviceLost`, call
   `Host::Cancel` with the same identity so the view can request again.
5. On resize, input edits that invalidate a read, retirement or device
   teardown, call `Cancel` with the owner and optional view, or `Reset`.
   Released copies are never delivered.

| Outcome | Meaning and repair |
| --- | --- |
| `Busy` | This attachment and view already have a set in flight. Wait for it; the request counts as skipped. |
| `Capacity` | Bytes, set slots or RHI readback slices are exhausted. Use `Measure` for the required bytes, then read a smaller range or reduce on the GPU. |
| `Unsupported` | Only RGBA8Unorm and RGBA8Srgb 2D textures are copied. Depth, RGBA16Float and transient attachments need an RGBA8 export or a buffer summary. |
| `InvalidRequest` | A range, alignment, stride or field lies outside its source, or the request serial is reused. Repair the selection. |
| `Previous` | The host's revision changed after the render was prepared. The callback compares against the captured revision; its state change is discarded. Label it Previous. |

A set holds 1–4 sources and up to 32 fields. Each source uses one RHI readback
slice, at most `TransferBytes`, 256 KiB by default. A texture rectangle counts
each row at the RHI's 256-byte staging pitch. The device has four slices
shared with other readbacks. The default service budget is all four slices.
One set per attachment and view is in flight, and at most eight sets per
service. Texture copies are tightly packed top-down rows, so only the
requested rectangle is copied. Each copy is submitted when requested. The
RHI orders it before later writes to the source and keeps the copied version
alive after the graph resizes or destroys it. `Unorm8` reads stored codes;
an sRGB export reports encoded values, not linear light.

`GetReport` counts requested, delivered, failed, cancelled and skipped sets,
copied bytes, pending polls and the longest request-to-delivery latency.
The `[readback]` cases of `ludus_renderer_tests` drive completion order,
queue pressure, cancellation, source retirement and device loss on the
reference backend. `ludus_result_readback_render_tests` reads a 64 KiB buffer
and a 32×16 rectangle on a device adapter and compares a scalar and three sums
with the CPU. The `ludus_render_script_tests` loop checks typed delivery, a
frame completing after the next one, an edit between submission and copy, and
cancellation in native and Luau callbacks.

On an Apple M5 under Metal (macOS 26.6, debug build), 17 sets of 67,584
copied bytes each matched the CPU sums in two runs. Mean request-to-delivery
latency was 1.2 ms with one pending poll per set, and 3.1 ms with two on a
heavily loaded machine. The longest delivery took 7.1 ms. 100 idle polls
copied nothing. The [GPU coverage ledger](gpu-coverage-ledger.md#ledger)
records Vulkan, D3D12 and WebGPU as gaps.

### Declare project render variables

Use version 2 of `ludus.render-scripts.json` for host values. Version 1 and the
graph endpoint schema stay unchanged. To extend the Menu example above, save
a separate draft with `version` set to 2. Add these two top-level members
beside `attachments`.

```json
"variables": [
  {"id":"gain01", "namespace":"Camera", "name":"Exposure gain",
   "type":"Float32", "unit":"ratio", "scope":"View", "default":1,
   "bounds":[0,16], "readers":["meter"], "writer":null}
],
"sources": []
```

Add this member to the `meter` attachment. Keep its original graph port.
Reading a variable and writing a graph input require separate permissions.
The host must supply the computation that maps one to the other.

```json
"bindings": [
  {"id":"gain01", "type":"Float32", "unit":"ratio", "scope":"View", "access":"Read"}
]
```

Preview the normalized file, inspect the diff, then explicitly apply it.
Use a separate input file so shell redirection cannot truncate the original.
Omitting `--apply` leaves the project untouched. Validation or replacement
failure preserves the previous sidecar.

```bash
ludus render-graph save-scripts --project . < draft.json > preview.json
ludus render-graph save-scripts --project . --apply < preview.json
ludus --json render-graph resolve-scripts --project . --world assets/title.world.json
ludus render-graph compile-variables --project . --world assets/title.world.json > variables.hpp
```

The project-owned `variables` array is the editable metadata for the editor
route. For a C++ owner instead, remove that row and use
`"sources":[{"path":"scripts/meter.cpp","variables":[]}]`. Put a single
literal annotation per line in the named file.

```cpp
// ludus-variable-v1 {"id":"gain01","namespace":"Camera","name":"Exposure gain","type":"Float32","unit":"ratio","scope":"View","default":1,"bounds":[0,16],"readers":["meter"],"writer":null}
```

Only explicit save and compile read C++ declarations. The marker is a
line-based data format independent of preprocessing, including in disabled
blocks. Save regenerates each source's `variables` array. Edit its C++ owner
and preview again if compile reports stale metadata. Resolution reads saved
metadata and checks paths without opening provider code. No command builds,
loads or runs a provider. A missing sidecar or no active variable bindings
creates no slot plan. The ordinary `resolve` command ignores the sidecar.

**Declaration contract**

- Keep IDs stable across moves and label changes. Use graph identifiers for
  IDs and namespaces, and unique display names within a namespace. Names
  and optional units are printable, trimmed text up to 128 characters.
  Pin the unit in each binding, using `""` for a unitless value. Grant
  access by attachment ID in `readers` and one `writer` (or `null`).
  Request `Read` or `Write` once per ID in each attachment. A variables-only
  attachment uses `ports: []`, a named RS1 `cadence` and nonempty bindings.
  Scope, unit and type must match exactly. To repair a denied binding,
  correct the owner's grant or remove the request.
- Use Boolean, Int8/16/32/64, UInt8/16/32/64, Float32 or Float64.
  Numeric scalar `bounds` are an optional inclusive pair. Float32 values
  round to binary32. A typed `default` initializes a real value, including
  zero. A null default requires a producer and starts Unset. The selected
  plan rejects missing required producers, same-execution cycles, reads
  before production and ambiguous writes from narrower scopes.
- A vector such as `{"vector":"Float32","length":3}` takes exactly 2–4
  components according to its length. A record such as
  `{"record":[{"id":"power","type":"Float64"}]}` takes an object with
  those exact fields (1–32). An array such as
  `{"array":"UInt32","capacity":8}` takes a list of 0–8 elements.
  Maximum capacity is 256. Nesting is limited to four aggregate levels.
  Values carry no device handles or implicit shader conversions.
- The 256 KiB sidecar admits 64 declarations across at most 64 C++ files
  (1 MiB each). The logical payload limit is 4 KiB per value and 16 KiB
  per catalog, counting full array capacity plus a UInt32 active count.
  Native storage also includes alignment, keys and revisions. Graph port
  and transfer limits still apply independently.

**Use the compiled plan**

Link the installed `Ludus::RenderVariables` target and include the generated
header for one selected plan. `bindings.scripts.variables` lists slots in
stable ID order, a dependency order of invocation indices and a digest.
Recompile when the contract changes. The generated namespace
`ludus::runtime::variables::generated` provides `Storage`, `Slot0::Value`,
`Slot1::Value` and so on. Record members follow declaration order starting
at `Field0`. Arrays have `Count` and `Elements`. In the one-slot example,
the host can read the first invocation's granted input as follows.

```cpp
using namespace ludus::runtime::variables;
generated::Storage storage;
Context context{.Session = 1, .Target = 1, .View = 1};
Column<generated::Slot0>::Instance instance;
generated::Slot0::Value gain{};
ludus::foundation::uint64 version = 0;
if (storage.Values0.Open(context, instance) == true &&
    storage.Values0.Read(instance, 0, gain, version) == State::Ready)
{
    // Consume this revision of gain.
}
```

Use one host thread and issue fresh nonzero IDs at the
[scope boundaries](../architecture/render-graph-authoring.md#scope-and-lifetime).
`Target` means an outer World or direct scene activation. Renew it even on
re-entry. Use a new `Graph` for an accepted configuration, keep `View`
independent, share `Frame` across views, and reuse `Render` across retries.
Open at admission and cache handles. Reads and writes check numeric grants
without looking up names. Keep live storage out of project files. For a
transaction, stage a copy and publish it only if every operation succeeds.

Each column has 16 entries shared by live instances and frozen versions.
Use `Fork` to copy selected inputs to a private `Capture` before opening its
other slots. Use `Freeze` for delayed consumers and `Retire` for each ended
instance, including outstanding copies when delivered or cancelled. A full
column refuses admission. Release completed work before retrying.

To carry a result forward, give a View or Target a typed default, no writer,
and `"carry":{"from":"result01","missing":"Keep"}` naming a written Render
of the same type and unit. The host explicitly selects the producer at
the boundary and calls `Carry` with an increasing serial per destination.
`Keep` retains the previous value on an unavailable result. `Reset` restores
the default. No automatic reduction occurs. The schedule below decides when
operations run; carrying a result stays an explicit host call. The
[first-person player](#run-render-scripts-in-a-player) makes that call after
each presented render.

The native `ludus_render_variables_tests` fixture compiles a generated header.
`InstalledToolsTests.test_relocated_render_variables` exercises the installed
CLI with a moved project, compares the header across a rename and checks
failed saves and stale sources. These are host checks with no GPU work.

### Schedule operations from changes and render events

RV2 compiles when each host operation runs and which edits wake it. A source
build or an installed project runs it on the presentation owner thread. The
Editor's live viewport drives it for the
[Variables view](#author-variables-and-events), and the
[Logic window](#write-a-render-callback-in-c) runs portless C++ callbacks in a
preview.

A portless attachment with variable bindings is an operation. Its `cadence`
chooses when it runs.

| Cadence | Runs |
| --- | --- |
| `Activated` | Once, before the first presentation |
| `InputsChanged` | On first use, then once at the next boundary after a watched source or read variable publishes a new version |
| `HostFrame` | Once per presentation |
| `BeforeRender` | Once per scheduled view and logical render |
| `OnDemand`, `AfterAccumulation`, `EveryRender` or `{"every": N}` | Once per finished render of a prepared view |
| `RunOnce` | Only when the host calls `Run` |

Add `watch` to choose the exact sources. Variables read with `Read` are
watched automatically. This integral wakes for slit placement and shape,
two light fields, added or removed geometry and its own sample count.
Camera motion does not wake it. It also keeps its previous result.

```json
{"id":"integral", "source":"integral.luau", "targets":[{"world":"assets/slit.world.json"}],
 "graph":"main", "root":"graphs/main.lurender.json", "configuration":"Default",
 "ports":[], "cadence":"InputsChanged",
 "watch":[
   {"entity":"slit", "changes":["Placement", "Topology"]},
   {"entity":"lamp", "component":"Light", "fields":["Intensity", "Wavelength"]},
   {"collection":"AnyGeometry", "changes":["Membership"]},
   {"setting":"samples"}],
 "bindings":[
   {"id":"power01", "type":"Float64", "scope":"Target", "unit":"W", "access":"Write"},
   {"id":"history01", "type":"Float64", "scope":"Target", "unit":"W", "access":"Write"},
   {"id":"history01", "type":"Float64", "scope":"Target", "unit":"W", "access":"Previous"}]}
```

**Watched sources**

- `{"entity": ID, "changes": [...]}` watches one stable entity for any of
  `Topology`, `Deformation`, `Placement`, `Material` and `Light`. Placement
  includes parent motion. Topology and Material include imported asset
  revisions. The World host reports them as changes of that entity.
- `{"entity": ID, "component": ID, "fields": [...]}` watches named fields.
- `{"collection": "AnyLight" | "AnyGeometry" | {"components": [...]}, "changes": [...]}`
  watches a filtered set, adding `Membership` for added and removed members.
- `{"setting": ID}` watches an operation-local producer setting.
  `{"host": "Time" | "Camera" | "Seed"}` makes time, the camera or a random
  seed an explicit input. Report `Time` only while simulation advances, so a
  paused presentation wakes nothing.

Use graph identifiers. An operation accepts up to 32 selectors and watches
each source once. An `InputsChanged` operation must watch a source or read a
variable. A source without field revisions should report a coarser change
rather than miss one.

**Order and feedback**

- Phases run in the order `Activated`, `InputsChanged`, `HostFrame`,
  `BeforeRender`. A consumer can read a producer in the same or an earlier
  phase. Completion and `RunOnce` results serve only consumers with the same
  cadence. Carry them to reuse them elsewhere.
- A cycle is rejected with its path, such as `integral -> residual -> integral`.
  To feed a result back, request `Previous` access. It reads the version
  published before the run, adds no edge and never wakes the operation. It
  needs a reader grant and a typed default as the initial value. It may
  accompany the operation's `Write` of the same ID, but not a `Read`.

The resolved plan adds `channels`, `schedule` and `dependents`. `channels` lists
the sorted source and variable keys, such as `entity:slit:Placement`. `schedule`
holds one entry per invocation in stable topological order. Each entry names
its trigger and its input, previous and output channels. `dependents` lists the
reverse edges: the entries reading each channel. Indices never depend on file
order or labels. `compile-variables` emits the same tables with `MakePlan()`
and `ATTACHMENTS`, which maps a schedule position to its attachment index for
column grants.

**Drive the schedule**

Include `<ludus/runtime/render_variables/schedule.hpp>` with the generated
header. Implement `Evaluator` with three owner-thread calls. `Evaluate`
receives the frozen read versions and the reason: `FirstUse`, `ExplicitRun`,
`Changed`, `Presentation`, `Render` or `Completion`. It stages outputs or, if
`CanDefer`, starts one worker job and returns `Deferred`. `Publish` commits
staged outputs together and sets one bit per changed output. Only changed
outputs advance versions and wake consumers. `Discard` drops a result or asks
a job to stop without waiting.

1. Call `Activate(generated::MakePlan(), evaluator)` and map source keys to
   channel indices once from the JSON plan. Nothing runs yet.
2. Report each committed edit set with `Change`. Several changes before a
   boundary coalesce. Undo and redo are ordinary changes. A deleted required
   source uses `Remove`, which blocks its consumers, and `Restore` after rebinding.
3. Call `Present` once per presentation. It runs first uses and changed
   operations in topological order, then `HostFrame`. Call `Prepare` for each
   scheduled view and render before encoding. `Pending` means a required input
   is computing: keep presenting the last complete view. `Blocked` names a
   removed source or a failed producer. A repeated admitted render is `Reused`.
   Call `Finish` after a render completes and `CloseView` when a view is destroyed.
4. Keep the invocation's `Ticket` (operation and run) with each job. Poll
   worker completions between frames and report them with `Complete`. A
   result whose inputs changed meanwhile is discarded as `Stale`. The next
   boundary evaluates the newest revision. `Cancel`, a failed job or a failed
   evaluation marks the outputs failed until `Retry`, `Run` or a new input
   version. `Refresh` re-evaluates a current operation. `Run` executes an
   `Activated`, `InputsChanged` or `RunOnce` operation now. A repeated `Run`
   while its job is pending starts nothing. `Retire` discards outstanding jobs.

A schedule holds 64 operations, 128 channels, 1,024 channel references,
64 outputs per operation, four running jobs and eight prepared views. It uses
about 29 KiB of fixed storage and allocates nothing. `GetCounters` reports
evaluations per reason, skipped, blocked, stale and visited operations. Clean
boundaries visit nothing.

In the RS2 host, `InputsChanged` programs may declare outputs as ports. The
evaluator passes up to 16 finite scalar inputs in read order. Luau reads them as
the one-based `event.Inputs` array and writes output ordinals with
`api.WriteFloat32` or `api.WriteUInt32`.

`ludus_render_variables_tests` covers first use, coalesced edits, undo, removal,
two views, retried renders, pause, jobs, stale results, cancellation, refresh,
failure recovery and a `WorkerQueue` job. It reports cold, burst and
1,000-frame timings. `ludus_render_script_tests` replays one trace through
native and Luau providers and requires identical results. Linux batch jobs run
both suites, and `tests/build_contract/windows_qualification.py` requires both
from the MSVC runtime and AddressSanitizer builds. Browser presets have no
Catch2, so `tools/web-render-variables-probe` compiles the same test sources
for Wasm against the stand-in in `tools/web-catch2` and runs them under Node as `ludus_web_render_variables_tests`. The
`WorkerQueue` case is skipped there because the browser build has no worker
thread; the deferred-job cases still cover `Complete`, `Cancel` and `Retry`.
The Luau replay is native-only. To run the browser suite:

```bash
./scripts/build web-emscripten-development --target ludus_web_render_variables_probe
out/host-tools/venv/bin/ctest --preset web-emscripten-development -R '^ludus_web_render_variables_tests$'
```

### Write a render callback in C++

A C++ callback computes [render variables](#declare-project-render-variables)
from other render variables. The desktop Editor creates, builds, runs and
debugs it in the **Logic** window. A shipped player registers the same source
statically. The Editor never loads project code.

Before you start, set up the project with an installed SDK, select a native
Debug or Development preset and
[bind a render graph to a World](#declare-and-check-render-script-access).

1. Choose **View > Logic** and select the **Target**: a World or scene, its
   graph and a configuration.
2. Choose **New C++ Callback**, enter a name such as `meter` and keep
   **Add a worked example** checked. The Editor creates
   `render/callbacks/meter.cpp` and `render/callbacks/meter_sampler.cpp`,
   declares their variables and opens the source.
3. Choose **Build & Apply**. The first build of a project asks whether you
   trust it. The Editor saves open code, compiles the callbacks and starts them
   in a separate process.
4. Read the results. **Value** shows each published variable or the status of
   each callback. The lower list shows trace output. Double-click a row to open
   its source line.
5. Edit the source and choose **Build & Apply** again. Only changed files
   compile, and an unchanged build is reused.

The example shows the parts of a callback. `meter_scale` is an editable input.
`meter_sampler` turns it into `meter_samples`, a list of up to eight values.
`meter` depends on that list and publishes the scalar `meter_average`, or a
status that explains why it cannot.

```cpp
#include <ludus_render/meter.hpp>

namespace ludus_render::meter
{
Status Evaluate(const Inputs& inputs, Outputs& outOutputs, const Event& event, Trace& inoutTrace) noexcept
{
    if (inputs.meter_samples.Count == 0)
    {
        return Fail(Outcome::Unresolved, "meter_samples is empty. Run its producer first.");
    }
    const ludus::foundation::float32 first = inputs.meter_samples.Elements[0];
    inoutTrace.Report("first sample", first);
    outOutputs.meter_average = first;
    return Succeed();
}
} // namespace ludus_render::meter
```

**The callback contract**

- `Inputs` and `Outputs` have one member per binding, named after the variable
  ID. A list has `Count` active entries in `Elements`. `event` names the
  reason for the run.
- Return `Succeed()` to publish every output together. Return `Fail` with
  `InvalidInput`, `Unresolved` or `Failed`, a cause and a repair to publish
  nothing. The previous values stay visible, and callbacks that need the
  output wait. A nonfinite or out-of-bounds output also fails the run.
- `inoutTrace.Report` records a number and `inoutTrace.Print` a message with
  the calling line. Text printed to standard output or standard error appears
  in the same list.
- Compute only from `inputs`. Static state, time and random numbers make the
  player differ from the preview.

**Change declarations**

Each declaration has one owner, shown in the **Owner** column.

| Owner | Create | Change |
| --- | --- | --- |
| Editor | **More > New Variable**, or an output in the callback dialog | **More > Edit** |
| C++ file | A `ludus-variable-v1` comment, then **More > Read Declarations from C++** | Edit the file, then **Build & Apply** |

Use **More > Edit** on a callback to choose which variables it reads, writes or
reads from the previous run, and when it runs. The Editor checks each edit
before it changes a file. It asks first when an edit removes a declaration or
resets a value, and names both. If a C++ declaration changes its type, scope or
unit, choose **Update Callbacks** to accept the new contract. These edits are
not in the undo history. Source files are never deleted.

Generated headers under `.ludus/render-callbacks/` are read-only views. **Go to
Definition**, compiler errors and Error List rows that point into them open the
owner instead: the callback source, the C++ declaration or the variable's row.
Go to Definition needs clangd, a configured project and one callback build.

**Build, run and repair**

- A compile error, a crash, a timeout or an incompatible build leaves the last
  accepted build and its values active. **Open Source** leads to the first
  compile error.
- A new build keeps computed values and evaluates again where needed. It resets
  a value whose type, scope or unit changed, or that no longer exists, and names
  it. Inputs always show their current default. **More > Reset State** resets
  everything.
- **Run** evaluates the selected callback and its consumers. **Cancel** stops a
  build, a check or a run without changing published values. **More > Retry**
  runs a failed callback again.
- **More > Compare with Player** evaluates the callbacks from their defaults in
  the preview process and in a program that registers them statically. It
  compares every value bit for bit and names the first difference.

The preview process has your user account's permissions. It protects the Editor
from a crash or an endless loop, but it is **not a sandbox**. Build only
projects you trust. The Editor stops an evaluation after five seconds.

**Ship the callbacks**

Add the registry to your player. The path selects the same World as the target
in the Logic window.

```cmake
ludus_add_render_callbacks(game_render_callbacks WORLD assets/title.world.json)
target_link_libraries(game PRIVATE game_render_callbacks)
```

Add `SHIPPING` to leave out callbacks that the Logic window includes in
**Development builds only**. A required callback that needs a value from a
removed one stops the build and names both.

The first-person player links this registry for you when it is
[built with your project's callbacks](#run-render-scripts-in-a-player). In
your own player, include `<ludus_render/callbacks.hpp>` and activate
`ludus::runtime::render_callbacks::Session` with `ludus_render::GetPlan()` and
a `StaticExecutor` over `ludus_render::GetRegistry()`. Call `RequestRun`,
`Advance` and `GetValue` on one thread.

**Limits**

- Callbacks compute on the CPU from variables. Graph ports in the live viewport
  belong to [Luau render scripts](#author-render-scripts-in-the-rendering-workspace),
  and scheduling with rendered frames to
  [the player](#run-render-scripts-in-a-player). The preview uses one private
  target and view, and a presentation, render or completion cadence runs only
  when you choose **Run**.
- Luau attachments do not run in this preview. The live viewport runs them, and
  [**Rendering > Variables**](#author-variables-and-events) shows their values.
- Preview sources can include Ludus SDK and project headers. Other libraries of
  the game are not linked.
- Release, web and mobile presets show the declarations and disable
  **Build & Apply** with the setting to change.

On an Intel Core i5-8265U with Ubuntu 26.04 and the Development preset, the
installed example took 1.5 s for a cold build (0.7 s configure, 0.8 s compile),
0.6 s after a one-line change and 0.2 s when unchanged. Reproduce it with
`tests/sdk_consumer/verify_render_callbacks.py --sdk <prefix> --output <folder>`.
The same steps run inside the Editor window with
`LUDUS_SETUP_TEST_SDK=<prefix> ludus_editor_tests "[.render-callback-journey]"`.
`ludus_render_callbacks_tests`, `ludus_render_callback_worker_tests` and
`ludus_editor_render_callback_tests` cover values, scheduling, crashes,
timeouts, late replies, retention and the window itself. No GPU work is
involved.

### Compare PEC aperture and sensor power

Use this installed-project example to answer two questions. Does slice sampling reproduce
the exhaustive calculation on this grid? How much of the calculated opening power reaches
the finite sensor? Even a precise answer to the first question leaves the second open.

From a tooling checkout with a Linux x64 Development SDK, Clang 23 (`clang++-23`),
Ninja, CMake 3.29.6, Python 3.12, Wayland development files, Vulkan and the pinned
Slang compiler, run the following in a Python virtual environment. Choose a new output
directory. The headless check creates a disposable project and explicitly saves its
reference. It never updates an existing project.

```bash
python -m pip install numpy==2.6.0 wgpu==0.33.0
python -O tests/sdk_consumer/utd_power/verify.py \
  --sdk "$PWD/out/install/linux-clang-development" \
  --slang "$PWD/out/shader-tools/slang/bin/slangc" --output out/pec-check
```

The driver takes the centered rectangle, point source and detector from
`tests/sdk_consumer/world_boundaries/aperture.world.json`. It uses a 128 × 128
midpoint grid on each plane, independent of the viewport and the detector's display
resolution. `project/src/oracle.cpp` calls the SDK's binary64 soft-PEC edge operator.
The driver lowers `project/graphs/main/measure.lusl` with the installed `luslc` and
dispatches the matching compute kernels via wgpu-native. This diagnostic runs on demand
outside the viewport graph. The reduction reads back one record after successive
64-lane sums. The audit also keeps the raw signed current in W/m² and frozen probes
in `opening.npz` and `sensor.npz`. In each file the first two columns of `cpu` and
`gpu` hold exhaustive and sampled values, in row-major order. `report.json` records
the adapter, grids, seed, area per point, power in W, controls and comparison.

**Inspect the project.** Open `project/ludus.project.json` and choose
`aperture.world.json`, graph `main`, configuration `Default` in **View > Logic**.
Inspect the Target inputs `aperturePower`, `slitWidth` and `measuredWidth` and
the Render input `tiles`. The latter holds 16 area-weighted partial sums from the
frozen sensor. Select the C++ callback `power`, use **Build & Apply** and **Run**.
The callback adds the partials once and reports both residuals in percent, seed,
samples per replica, sensor watts and the unresolved balance. **Compare with Player**
checks the same callback without Luau. Set `slitWidth` to a different value to
exercise its rejection. Restore the measured value to replay the snapshot.

The check saves `sensorPower` with `isSampled` off as
`project/render-baselines/pec-exhaustive.json`. It reopens the file with
`isSampled` on and allows the method change. The fixed World includes the aperture,
source and detector. The camera is independent. A slit edit rejects the comparison,
and a result returned after its revision changed is marked **Previous**. The
check uses the same comparator as [Compare with Baseline](#save-and-compare-a-baseline).
Logic previews consume frozen inputs. Editing the World does not launch a measurement
or replace the accepted reference. Recompute both planes for a new physical setup.

**Reproduce the integral.** The fixture has a 0.10 × 0.06 m hole in a thin ideal
conductor, a 1 W isotropic point source 0.5 m upstream and a 0.8 m square absorbing
sensor 1 m downstream. The scalar soft (Dirichlet) polarization uses
`exp(-ikr)/r` with wavelength 0.005 m. This fixes the normalization independently
of the light's RGB intensity. Sum the visible direct field and the four finite
first-order UTD edges coherently. Both edge legs are clear in this single-plane
fixture. Integrate `-Im(conj(u) ∂u/∂n) / (4πk)` toward the sensor with
`k = 2π/λ`, central offsets of λ/64 and one area weight per point. Evaluate the
opening independently over its own footprint λ/32 downstream to keep both offsets
on the transmitted side. The unobstructed solid angle checks only the direct term.

A draw chooses the vertical or horizontal edge pair with equal probability and doubles
that pair's contribution. The signed mean of the draws is the difference of the two
counts divided by their sum. Two independent binomial counts per point give means
`A` and `B` (NumPy seed 3895, two spawned streams). Each replica keeps its draw
across the derivative stencil. Pair each field with the other replica's derivative
and average both orders. The resulting current is
`J₀ + (A+B)L/2 + ABQ`, where `J₀` uses the full field and the other terms use
one or two factors of the difference between pairs. Its variance for N draws
per replica is `L²/(2N) + Q²/N²`. Add independent point variances with squared
area weights. Reusing a single stream adds `Q/N` in expectation.

**Recorded run.** Revision `9289ebcbc`, SDK `8c76e8cfb`, Debian 13,
SwiftShader Vulkan from Chromium 156.0.8078.79. The CPU measured 1.882306 mW
at the opening, 1.937409 mW exhaustive and 1.938170 mW sampled at the sensor.
The largest binary32 versus binary64 differences across all four raw columns
were 0.000092 and 0.0000078 W/m² against limits of 0.0002 and 0.00003 W/m²
respectively. Each integrated difference must stay below 0.0000002 W.

![Signed normal flux from the software Vulkan run. Both estimators resolve the same two bright lobes. The right panel shows signed sampling error on its own scale.](../assets/renderer/utd-sensor-power.png)

| Check | Result |
| --- | --- |
| Sampling, (sampled − exhaustive) / exhaustive | +0.0392%. Adding two standard errors (2 × 1.616 µW) keeps the absolute residual below 1%. |
| Independent runs | Across 32 seeds, measured standard deviations fell from 32.32 to 6.55 to 1.60 µW for 1, 16 and 256 draws. Reusing one stream at one draw added 0.808 mW on average. |
| Sensor footprint | At widths of 0.2, 0.8 and 1.6 m the exhaustive totals were 1.225, 1.937 and 1.972 mW. The clipped result fails comparison. |
| Refinement | Doubling each grid dimension from 128 to 256 changed each integral by less than 1%. Halving the derivative step changed each by less than 0.5%. |
| Balance, (exhaustive − opening) / opening | +2.9274%, **inconclusive** against 2%. Neither the omitted flux nor the first-order near-rim model error is bounded. |

See the [measurement contract](../architecture/render-graph-authoring.md#measure-diffraction-without-a-special-editor-panel)
and [GPU evidence](gpu-coverage-ledger.md#ledger) for scope and hardware gaps.

### Stage script writes and optional GPU work

RS4 supplies the native pieces that turn committed script values into graph
work. The Editor's live preview changes
[pass inputs](#author-render-scripts-in-the-rendering-workspace) directly and
does not call them, and neither does the
[first-person player](#run-render-scripts-in-a-player), which drives pass
inputs the same way. Use these pieces in your own C++ player and declare
branches and feedback edges as shown here. The sidecar has no schema for them.

**Stage a render on the owner thread**

Link `Ludus::RenderScriptStaging` and include
`<ludus/runtime/render_script_staging/staging.hpp>`. The target is Qt-free
and has no RHI dependency.

1. Describe every input, write range, optional branch and feedback edge in a
   `PlanDescription`. An input names its shader word type, host type, explicit
   `Conversion`, initial value and producer. `RoundToNearest` is allowed only
   from `Float64` to `Float32`. A range names a destination resource, its byte
   size, a record offset and count, and 1–32 typed fields of four bytes each.
   A branch names the resources it reads and the private result it writes.
   A feedback edge connects one branch to one `Producer::Feedback` input.
2. Call `Stager::Compile` with an increasing generation. It rejects duplicate
   IDs, unaligned or overlapping ranges, duplicate producers, a branch that
   reads its own or a later result (`Cycle`), and an edge to a missing branch
   (`MissingBranch`). A failed compile keeps the previous plan.
3. For each render, call `Begin` with a nonzero view and an increasing render
   serial for that view. Then `WriteInput` with a nonzero increasing version,
   `WriteRange` with the range version the script read, and `RequestBranch`.
   A range write bumps that version. Writing from an older version returns
   `Stale`. Bytes are copied at once, so the caller may reuse its buffer.
4. `Commit` returns the frozen `Stage`: every input word in declaration
   order, written ranges, requested branches, `HasInputChanges` and
   `ShouldResetSamples`. One failed write rejects the whole batch at commit.
   The accepted inputs, versions and history stay as they were. Copy
   `Stage::Bytes` before the next `Begin`.
5. When a requested branch's result has been read back, call
   `PublishFeedback` with the view, the render that produced it and the edge.
   The value applies to the next committed render of that view. A render that
   is already open keeps the previous value. Results from a render that did
   not request the branch are rejected, as are older, duplicate and mistyped
   results. `ResetView` restores initial values and clears pending feedback.
   `ResetPolicy::RestoreInitial` also restores a feedback input when the
   samples reset.

**Encode the GPU work**

Include `<ludus/graphics/renderer/render_script_work.hpp>`. Create one
`RenderScriptPrograms` per device from the `renderer_script_writes` and
`renderer_script_sum` recipes. Compile them with
`ludus_compile_renderer_shaders`.

- `RenderScriptUpload::Prepare` copies up to 32 word-aligned,
  non-overlapping segments of at most 64 KiB in total into a private staging
  buffer. Each render then calls `Append`, which adds one *Apply script
  writes* compute pass that produces the destination's next graph version.
  Consumers read that version, so the graph orders the write before them
  without a CPU wait. A second producer of the same version returns
  `InvalidDescription`. Prepare uploads only for a render that has input
  changes or range writes.
- `RenderScriptSum::Initialize` binds a `float32` source of up to
  1,024 × 65,535 elements. `Append` adds two passes, *Script sum tiles* and
  *Script sum result*, that read the consumer's output version. Append the
  branch every render. Add a `GraphRoot::Readback` on its result only when
  `Stage::Branches` requests it. Otherwise the compiler culls both passes,
  so an unrequested render dispatches no branch work. Read back the single
  `float32` after the submission completes and send it to `PublishFeedback`.

A diagnostic-only request writes no consumer input and leaves
`ShouldResetSamples` false, so accumulation continues.

**Check the evidence**

```bash
cmake --build --preset macos-clang-debug --target ludus_render_script_staging_tests ludus_render_script_work_tests
ctest --preset macos-clang-debug -R '^ludus_render_script_(staging|work)_tests$' --output-on-failure
```

The staging test runs without a GPU. It covers plan rejection, per-view
conversions, read/modify/write versions, atomic batch failure, late and
stale renders, feedback eligibility, resets and 1,000 clean renders. The
Metal test renders per-view exposure, a table update and a 5,003-element
sum in one submission. It checks the dependencies and culled passes, and
compares with a static control both bitwise and by CPU and GPU timings.

### Run render scripts in a player

**Play** and packaged Worlds run the scripts of the bound graph. Each World
that you enter starts its scripts from their declared defaults. Nothing needs
to be connected by hand.

**Choose what ships**

1. In **Scripts**, choose **Edit Trigger, Targets, Source and Builds…** from
   the script's menu on the canvas, or **Edit…** in the Scripts view.
2. Set **Included in**:
   - **Every build** for a script that the picture or the game needs.
   - **Development builds only** for a script that measures, watches or reports.
3. For a C++ callback, select it in **View > Logic**, choose **Edit…** and set
   the same field.

The sidecar stores the choice as `"purpose": "Development"`. A script without
the field is required.

| | Play in the Editor, `cook-bindings` | World Release, `cook-bindings --shipping` |
| --- | --- | --- |
| Required scripts | Run | Run, with the same values |
| Development scripts | Run | Removed, with their variables and source digests |
| Exports that only a removed script reads | Drawn and copied | Removed, with the passes, targets and copies that only they needed |
| `api.Report` and C++ `Trace` text | Shown over the viewport | Not formatted or shown |
| Script IDs and paths in the package | IDs of all scripts | IDs of required scripts, for error messages. No development names |
| Captures, watches and Luau or shader tools | Never packaged | Never packaged |

Shipping never removes the presented image. That is the first color export that
follows the view size, or the first color export if none does. A shipping cook
stops when a required script needs a value that only a development script
produces. The message names both scripts and the variable. Set the producer to
**Every build**, or give the consumer a default from another source.

A merged ray kernel holds all of its programs. If shipping removes one of
them, its pass, bindings and dispatches are gone, but its instructions can
remain in the kernel.

**Measure the picture**

A script can read a small copy of the finished image, for example to adapt the
exposure of the next frame:

1. On the canvas, add **Upscale — Bilinear** and connect the finished color to
   its `color`.
2. Give its `destination` a color Target with a fixed extent, such as 4 × 2.
3. Connect the Upscale output to a new **Export**.
4. Read that export with an **EveryRender** script. Write the result to a
   variable that a **BeforeRender** script reads.

The pass takes one filtered sample per target texel. It does not average the
whole image. Clustered deferred graphs, such as the default one, accept Upscale
passes but still draw exactly one scene color pass.

**Cook and play from the command line**

```bash
ludus render-graph cook-bindings out/play --project . --script-tools "$SDK/share/Ludus/behavior"
ludus render-graph cook-bindings out/ship --project . --script-tools "$SDK/share/Ludus/behavior" --shipping
```

`--script-tools` is needed only when a cooked graph has Luau scripts. An
installed SDK with the Behavior component finds its own tools. The cook compiles
each script once and writes one logic payload per distinct selection. Worlds
that share a graph and its scripts share the payload. The table records the
SHA-256 of every source, the graph artifact and the script compiler.

Pass `--trace-render-logic` to the player to log one `[render-trace]` line for
each required script when a World starts, before each render and after its
results arrive. The line holds the activation, the capture identity, the render
number, the state and the exact output bytes. A development player also logs
`[render-text]` lines. Traced runs wait for every result, so two runs of the same
route produce the same lines. A player built in the Release configuration leaves
out informational logs and prints neither kind of line; trace with a Development
or Profile SDK.

**When scripts run**

| Trigger | In the player |
| --- | --- |
| `Activated`, `InputsChanged` | Before the first render of a World, then when a value they read changes |
| `HostFrame`, `BeforeRender` | Once before each presented render |
| `EveryRender`, every N renders | After the present, once the copied values arrive |
| `AfterAccumulation` | Once when the graph has all its samples |
| `OnDemand`, `RunOnce` | Only from the Editor's **Run**. A development cook keeps them idle. A shipping cook rejects a required one |

The player waits at most 50 ms for the results of the last render. After that
it drops the read, reports it once and keeps the last values. An output that a
script does not write also keeps its value. A failed script keeps its accepted
values and logs its message once. If a required script fails while a World is
being entered, the current World stays on screen.

Render- and Target-scoped values belong to one activation. A second visit to a
World starts from the defaults and never sees a result of the first visit.
Project-scoped values continue when the next World declares the same variable.
A `--capture-next-frame` launch has its own identity, so its results never mix
with an ordinary run.

**Use C++ callbacks in the first-person player**

The prebuilt player contains no project code. Build it from source with the
callbacks of the World that uses them:

```bash
./scripts/configure macos-clang-development \
  -DLUDUS_PLAYER_CALLBACKS_PROJECT=/path/to/project \
  -DLUDUS_PLAYER_CALLBACKS_WORLD=assets/title.world.json
./scripts/build macos-clang-development
```

`LUDUS_PLAYER_CALLBACKS_GRAPH`, `LUDUS_PLAYER_CALLBACKS_CONFIGURATION` and
`LUDUS_PLAYER_CALLBACKS_SHIPPING` select another choice or the shipping flavor.
The payload names the exact registry that it needs, and one player holds one
registry. World Release uses the prebuilt player, so it asks you to write the
required callbacks in Luau.

**Repair a rejected World**

The player checks all logic before it enters a World. A message starts with
`[render-logic:Status]`.

| Status | Cause | Repair |
| --- | --- | --- |
| `Damaged`, `UnsupportedVersion` | The payload is incomplete or from another player version | Cook the bound graphs again |
| `Stale` | The logic was cooked for another graph artifact or build flavor | Cook the bound graphs again |
| `MissingProvider` | The player has no Luau provider, or no C++ callbacks | Use a player built with Behavior, or build the callbacks in |
| `StaleProvider` | The compiler or registry differs from the player's | Cook with the SDK that built the player, or rebuild it |
| `Capacity` | Not enough memory | Close other apps and play again |
| `Failed` | A required script failed on its first run | Fix the script named in the log and cook again |

A development script that the player cannot run is skipped with a warning. The
other scripts still run.

**Platforms**

| Player | Luau scripts | C++ callbacks | Rendered results |
| --- | --- | --- | --- |
| macOS first-person player, hosted in the Editor or standalone (Metal) | Yes, with Behavior | Built from source | Yes |
| macOS World Release (Metal) | Yes, from an SDK that lists `PlayableWorldRenderLogic` | No. Rejected before packaging | Yes |
| Windows and Linux (D3D12, Vulkan) | No first-person player | In your own player | In your own player, with `ResultReadback` |
| Browser (WebGPU) | No first-person player | In your own player | In your own player, with `ResultReadback` |

**Limits.** A script drives ToneMap exposure and Accumulate samples. Buffer
writes and [staged GPU branches](#stage-script-writes-and-optional-gpu-work)
need your own C++ player. Exports must be `RGBA8Unorm` and arrive as one mean
per channel. A script receives at most 16 inputs. One World's selection holds
at most 64 values, counting each written graph input.

**Check the evidence**

```bash
cmake --build --preset macos-clang-development --target ludus_first_person_player ludus_player_render_logic_tests ludus_editor_tests
ctest --preset macos-clang-development -R '^ludus_(first_person_world_render_logic|player_render_logic_tests)$' --output-on-failure
```

The first test shares one graph between two Worlds. It plays the same route in
an Editor viewport and a relocated player, and requires equal values. The
relocated player repeats the route with a shipping cook, which must give equal
values and pixels with no text and a smaller graph. The test also starts one
World in a moved World Release app and requires a rejection for damaged, stale
and unsupported logic. The second runs the same schedule with native callbacks and
Luau without a GPU. `scripts/python/test_render_graph_logic_cook.py` checks that
a shipping cook removes only the passes that development exports needed and
leaves every other pass unchanged.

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

### Check masked coverage with ZPrepass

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

### Clustered light assignment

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

#### Point-light floor replay on Metal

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

#### Directional allocation beyond the near split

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

##### Separate contact from lost coverage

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

##### Static far receiver control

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
identify the qualified static profile described below; arbitrary mesh/material
compatibility is never inferred from those labels.

## Create a saved graph and import it

In the native editor, open your game project and choose **File → New Render Graph...**.
(Without any graph, the Render Graph document already shows the
[engine default](#start-customizing-the-renderer).) Choose a **Template**.
Below its description, **Needs** lists any special preview requirements.
If the current device lacks a requirement, the dialog explains where you can
preview the graph. You can still choose **Create** to work on it for another
device.

Enter a graph name and choose **Create**. The editor creates `graphs/<name>/` inside the selected game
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
Every node accepts the optional [`enabled` Boolean](#disable-a-node).

| Node kind | Additional fields | Inputs / outputs |
| --- | --- | --- |
| Scene | Optional [`domains`](#declare-scene-domains-per-role) | Outputs `scene: Scene`; declares a future scene-snapshot binding |
| Camera | `active`, `role` (`Presentation` or `Offscreen`), `target_type` | Input `target` of the specified texture type; output `view: View`. An inactive camera may leave target unbound and needs no route, but cannot drive a raster pass |
| Target | `type`, `format`, `extent: [width, height]` or `"RenderSize"`, `samples`, `imported`, `initialized`, `presentation` | Optional `size: RenderSize` input; outputs `texture` of the specified texture type; names physical resource version 0 |
| Buffer | Fixed `bytes`, `bytes_per_pixel` and `extent: "RenderSize"`, or [`shader_struct`](render-graph-ray-passes.md#size-an-ordered-buffer-from-a-shader-struct) | Optional `size: RenderSize` input for per-pixel sizing, plus a shared persistent `buffer: Buffer` output for [ordered ray passes](render-graph-ray-passes.md#order-ray-passes-and-share-persistent-buffers) |
| StructuredBuffer (version 2) | `stride` in bytes, `count` as a positive integer or `"ColorTarget"` | Outputs zero-initialized `buffer: Buffer`; native ray storage follows the [reservoir workflow](#create-structured-reservoir-buffers) |
| OutputSize (version 2) | `extent: "Viewport"` or fixed `[width,height]` | Outputs graph-only `size: RenderSize`; the viewport mode uses physical drawable pixels |
| RenderSize (version 2) | `extent: "OutputSize"` with `scale: [numerator,denominator]`, fixed `extent`, `"Texture"`, or `{"reference":"View","scale":[numerator,denominator]}` | `output: RenderSize` for output-derived scaling, or optional color/depth `texture` metadata input; outputs graph-only `size: RenderSize` |
| Raster | `mode`, `vertex_layout: RendererStatic`, `material` (`DefaultOpaque` or `DefaultMasked`), `depth_load`, `depth_store`; also `color_load`, `color_store` for ColorAndDepth | Inputs Scene/View/DepthTexture, plus ColorTexture for ColorAndDepth; outputs written depth/color versions |
| Accumulate | `samples` (1..4096) | Required `color: ColorTexture` input and written `color: ColorTexture` output; [linear ray mean](#accumulate-ray-samples-explicitly) |
| Denoise | `quality` (`Fast`, `Balanced` or `High`) | Required `color: ColorTexture` input and written `color: ColorTexture` output; [OIDN filtering](#denoise-ray-output-with-oidn) |
| ToneMap | `exposure` (0.01..64 linear multiplier); optional `curve` (`Reinhard` by default, or `PbrNeutral`) | Required `color: ColorTexture` input and written `color: ColorTexture` output; [exposure, display curve and sRGB encoding](#tone-map-ray-output-explicitly) |
| Subgraph | `asset`, `configuration` | Selected asset interface defines its input/output ports |
| Export | `type` | Input `texture` matching ColorTexture or DepthTexture; external output root when enabled |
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
only the supported ceilings of 1536 target artifacts and 64 target pipelines bound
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
authored file is at most 128 KiB and each SDK helper at most 256 KiB, with include
depth 16. Slang modules lowered from LUSL sources are derived data and do not count
toward the 4 MiB; their total is bounded to 8 MiB. The native shader worker retains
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

#### Diagnose a reflected texture conflict

In the Vulkan scene-compute build, a handwritten shader declaration can overlap
a graph-owned sampled color binding. When both declarations are live, the
target reflection check rejects the duplicate slot before descriptor budgets,
runtime cooking, or pipeline creation. The diagnostic identifies the selected
configuration, qualified pass, input and slot. It shows the expected graph
binding and the conflicting shader kind and access together at the input
on the canvas. The diagnostic's source links lead to declarations verified
against the build's source snapshot. Follow the repair for the identified
consumer when the graph's producer and input are intentional.

Direct pass-through subgraphs can name their selected instance and ports. The
diagnostic verifies the producer against the exact lowered resource version
before displaying that path. Unsupported paths are marked unavailable.
Stock Slang emits an overlap warning with a source caret. Reflection alone
supplies the declaration and slot, so a compiler response without a caret
can leave the location unavailable. The RHI still owns device-specific
capability, synchronization and resource-state checks.

The Editor reports the rejected draft and the generation that produced the
retained preview. Open the binding diagnostic from the canvas with Properties
hidden to compare the graph input and reflected declaration, then use the
source links to reach the conflicting shader. On the SDK route, read the
first `error.diagnostics` record with code
`RenderGraphBuildResourceContract`. Its `resource_contract` object reports
the same binding and declarations. The failed candidate leaves the prior
build pointer and runtime package readable.

The two-pass Vulkan fixture uses binding 12 for `weights` and keeps the
adjacent mask at binding 16. `NamedColorInputs` reads a forwarded
`Texture2D<float4>`. The fixture replaces that read with a live
`Texture2D<float>` or `RWTexture2D<float4>` declaration at binding 12. Both
drawables initially render cyan at (0, 0) and black at (95, 63). Once the
consumer reads the graph-owned texture again, changing the producer's weights
color changes the selected consumer's first pixel to blue. The package
qualification checks the kind and access variants, including the kind
declaration in both source orders.

From a clean installed SDK and installed `ludus` CLI, run the fixture with
a new output directory.

```sh
python3 tests/sdk_consumer/verify_resource_contract.py \
  --cli "$LUDUS_CLI" --sdk "$LUDUS_SDK" --compiler "$SLANGC" \
  --validator "$SPIRV_VAL" --output out/resource-contract
```

The fixture writes the exact one-shot invocation, SDK source revision,
per-variant exit statuses and the diagnostic excerpt to `acceptance.json`.
The invocation has this form.

```sh
"$LUDUS_CLI" --json render-graph build \
  out/resource-contract/source/main.lushader.json out/resource-contract/build \
  --runtime-package out/resource-contract/published.lurgrt --configuration NamedColorInputs \
  --helper "$LUDUS_SDK/lib/cmake/Ludus/shaders" --compiler "$SLANGC" --validator "$SPIRV_VAL"
```

In a Linux Editor build, `ctest --test-dir out/build/linux-clang-development
-R ludus_editor_resource_contract --output-on-failure` exercises the same
sources through Build & Preview with Properties hidden. Set
`LUDUS_RESOURCE_CONTRACT_EVIDENCE` to an output directory to capture the
accepted, rejected and repaired views, with grayscale and compact views of
the binding comparison. For the formative walkthrough, give a reviewer the
rejected canvas and visible preview, then
give them the SDK excerpt in a separate pass. Ask them to point to the evidence
for the failing pass, declaration to change, failed draft and displayed
generation. Compare the canvas at normal and smallest readable scales with
color removed, and score confusion about the displayed generation separately
from binding, field and repair accuracy. Record the time for each repair
choice in the canvas and text presentations. Keep the kind-only and
access-only variants separate. Record the reviewer observations
alongside the fixture's generation and pixel evidence.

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

#### Change part of a mesh

By default, a raster graph compares every byte of each static mesh with the meshes it
holds and uploads a changed one whole. For a mesh that changes often in small parts, fill
in `RenderGraphMesh::Content`:

1. Take an `Identity` from `MakeRenderGraphMeshIdentity()` once for each mesh.
2. Increase `Revision` with every change of the geometry. Vertices can be added but not
   removed. Leave an unused vertex in place without a triangle.
3. List the changed runs of vertices and indices with the revision that changed them, and
   set `BaseRevision` to the oldest revision that the list leads from. Keep a few
   revisions of history, because a copy that is updated may be several behind. If you do
   not know the changes, set `BaseRevision` to `Revision`; the graph then uploads the
   mesh whole.

The graph compares revisions, keeps the bounds of each 64-vertex block, and writes the
runs into a GPU copy that no frame and no drawable scene uses. The scene with the changed
copy becomes drawable like any other candidate, so frames in flight keep their data and a
failed update leaves the last drawable scene. If no copy is free, or a write fails, the
graph uploads the mesh whole.

This costs memory: an identified mesh has two GPU copies from the start and three when
changes come faster than frames finish. Each has room for an eighth more elements, and at
least 1,536. The graph releases spare copies when the scene would otherwise exceed a
resource limit. `GetReport().Resources` counts reused, updated and created meshes.

The graph trusts the revisions. If the geometry changes under the same revision, or a run
is missing, the picture is wrong. Meshes with `MaterialSlots` or a baked surface chart
are still compared by their bytes. Do not give a height-field terrain an identity,
because an identified mesh gets no terrain levels.

The GPU test `Meshes updated in place draw the same pixels as meshes uploaded whole`
checks both paths pixel by pixel after each of eight edits.

#### What a changed scene keeps

When you pass nonzero `RenderGraphSceneRevisions`, a new scene also keeps parts of the
drawable scene that it replaces:

- **Materials.** A draw keeps its material when all of the material's inputs are equal:
  its values and textures, the lights, the light cluster bounds and the packed shadow
  regions. The graph compares the values, so a new `Materials` revision alone creates
  nothing. In a clustered graph, a geometry change that moves the scene bounds creates
  every material again.
- **The environment map**, while the `Environment` revision stays the same.
- **The deferred G-buffer** and the images allocated with it, while the `Instances` and
  `Materials` revisions and the output stay the same.

A failed update changes none of them for the drawable scene. Without revisions, every
changed scene prepares all of them again. `GetReport().Resources` counts created and reused
materials, and `GetAllocationReport().ReusedDeferredTargets` counts kept G-buffers.

`RejectIncomplete` is the shipping policy. `DiagnosticColor` can admit an editor
marker route for unsupported material/layout inputs. Known static positions use
magenta overlay geometry; an unknown vertex layout requires explicit finite
mesh bounds and uses a bounds proxy without reading unknown vertex data.
Diagnostic overlay draws never write required depth, and the coverage record
stays Unsupported. Missing transparent, masked or deformation routes remain
unsupported even for items outside the view. Explicit exclusions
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

Masked techniques cover only items declared `RenderGraphMaterial::Masked`.
An ordinary opaque technique covers only `Opaque` items. A flat color pass can
instead select [transparent draws](#select-and-order-draw-items). Deformation
and `Unsupported` items still need a compatible route.
Renderer rejects a masked depth-only fragment identical to the opaque depth
fragment, or a masked geometry stage that differs between the masked techniques. Renderer prewarms additional
finite built-in state combinations; these physical PSOs are separate from RG1’s
authored recipe budget. RG2 makes no scheduling/memory/performance improvement
claim. Interactive editor adoption, graph editing and reload are RG3.

#### Select and order draw items

In **Properties → Invocation** or the canvas node's **Details → Invocation**,
choose **Coverage / Order** on a Graphics Pipeline. This edits the invocation
and associated pipeline state in one undo step. The optional version-2 JSON
fields are `invocation.coverage` (a nonempty array of distinct classes) and
`invocation.order` (a string). The defaults are `["Opaque", "Masked"]` and
`"State"`. The selection narrows the material technique. A single technique
still handles just one compatible class.

| Coverage | Order | Technique and behavior |
| --- | --- | --- |
| Opaque, Masked or both | State | Include Opaque for DefaultOpaque or Masked for DefaultMasked. Keep the existing overlap-aware state sort and depth writes. |
| Transparent alone | BackToFront | Use DefaultOpaque's flat ColorAndDepth vertex and color interface with premultiplied blending and read-only depth testing. |

To add panes, connect the opaque pass's stored color and depth outputs to a
second Graphics Pipeline with the same Scene and View. Choose **Transparent /
Back to front** and export its color. The preset sets both loads to `Load`,
`blend` to `Premultiplied`, `depth_compare` to `Less` and `depth_write` to
`false`. These settings must match the manifest recipe. Use a separate
technique ID for each blend state even if both reuse the same shader programs.
See the [two-pass graph](../../tests/sdk_consumer/rg2/transparent/main.lurender.json)
and its [recipes](../../tests/sdk_consumer/rg2/transparent/main.lushader.json.in).

Pass straight linear RGBA through `RenderGraphItem::Material.Color`. The
renderer multiplies RGB by alpha before the vertex stage. Return premultiplied
RGBA from the fragment shader. Within each view, smaller `SortLayer` values
draw first (default zero), then farther projected world bounds centers, then
ascending source ID for deterministic ties. Changing the camera recomputes
depth. Opaque depth occludes the panes. Transparent draws leave depth intact.
Object sorting cannot resolve intersecting geometry or order triangles within
one mesh. This pass supports flat RendererStatic raster graphs only. It
provides no refraction, lighting, visibility IDs or authored layer masks.

Selection never removes an intended item from coverage reporting. An unmatched
pane reports Unsupported with its camera and source. Restore the blended pass
or explicitly exclude the item. Existing Raster nodes, migrated nodes and
older packages retain state order. Rebuild with the updated SDK to use the
new selection. Runtime package 53 appends one selection word per pass after
the color encodings. The selection determines the only legal order. Older
readers require an SDK update to load version 53.

At `f8e8b8a17` on an Apple M5 using Metal, the editor's `[draw-selection]`
test rendered this graph from the World extraction. Removing the blended
pass reported both panes and retained the displayed frame until repair.
The relocated SDK's `ludus_sdk_render_graph_runtime_consumer` compared all
768 covered pixels against a CPU source-over composite within two linear
RGBA8 codes per channel. Reversing submission between the compiled plan
and each of two runtime activations preserved every exported byte. The
checks also covered an opaque blocker, equal depths and a layer override.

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

The document is the package's source tree beside its views, switched by the
segmented control in the document header: **Canvas**, **Source**, **Plan**,
**Textures** on native builds and [**Scripts**](#author-render-scripts-in-the-rendering-workspace). The header's first row has the **Outline** button,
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
| Choose a snippet | Opens **Apply Configuration Template** with that snippet selected, so you still name the configuration and confirm any budget increase. Snippets: ReSTIR DI, Tiled vbuffer NEE, [Compute ray tracing](render-graph-ray-passes.md#use-the-compute-ray-tracing-template), [Simple triangle loop](render-graph-ray-passes.md#use-the-simple-triangle-loop-template), Visibility buffer + depth, Opaque material resolve and Visibility + secondary rays |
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
straight tint with alpha below one is declared `Transparent` unless explicitly
masked. A World containing panes requires complete coverage. A replacement
missing their [blended pass](#select-and-order-draw-items) reports the repair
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

Versions are the `@N` of the [plan dump](#initialization-versions-and-order) with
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
layout-only moves do not schedule a build. When the unedited engine default is already
loading or drawing, Live Preview keeps it; **Preview** and **Build & Preview** load it
again. Saving is independent. **Cancel Render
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
([Baked lighting: probe GI and surface charts](#baked-lighting-probe-gi-and-surface-charts)).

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
pass can consume GPU-produced data through named Buffer ports. Calls during pending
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

One invocation evaluates a pixel's whole six-block query, because a scene
callback may run in divergent control flow, where workgroup barriers are unsafe.
The query bounds its memory latency rather than its arithmetic. It reads the
weight base once, keeps activations in four-channel words and issues the weight
loads of four input words for four output channels before accumulating them.
Every output channel keeps the model's bias-first, input-ordered binary32 sum.
On Intel UHD 620 with Mesa 26.2, one query takes about 130 ms of GPU time. That
GPU preempts compute only between dispatches, and i915 resets the context when a
dispatch outlives its preemption timeout (640 ms on the measured machine).
Interactive preview submits the whole surface in one dispatch, so surfaces
above roughly 4,000 queries can still reach that limit there.
[#3815](https://github.com/The-Ludus-Project/Ludus/issues/3815) tracks bounding
interactive dispatches.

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
- <a id="select-emitters-per-screen-tile-tiled-vbuffer-nee"></a><a id="select-emitters-per-screen-tile"></a>[Select emitters per screen tile (tiled vbuffer NEE)](render-graph-ray-passes.md#select-emitters-per-screen-tile-tiled-vbuffer-nee)
- <a id="profile-tile-preparation"></a>[Profile tile preparation](render-graph-ray-passes.md#profile-tile-preparation)
- <a id="when-template-names-are-already-in-use"></a>[When template names are already in use](render-graph-ray-passes.md#when-template-names-are-already-in-use)
- <a id="use-the-simple-triangle-loop-template"></a>[Use the simple triangle-loop template](render-graph-ray-passes.md#use-the-simple-triangle-loop-template)
- <a id="use-the-compute-ray-tracing-template"></a>[Use the compute ray-tracing template](render-graph-ray-passes.md#use-the-compute-ray-tracing-template)
- <a id="compare-light-and-bsdf-sampling-with-mis"></a>[Compare light and BSDF sampling with MIS](render-graph-ray-passes.md#compare-light-and-bsdf-sampling-with-mis)
- <a id="resample-many-area-lights-with-projected-solid-angle-sampling"></a>[Resample many area lights with projected solid angle sampling](render-graph-ray-passes.md#resample-many-area-lights-with-projected-solid-angle-sampling)
- <a id="compare-brdf-importance-sampling-for-polygonal-lights"></a>[Compare BRDF importance sampling for polygonal lights](render-graph-ray-passes.md#compare-brdf-importance-sampling-for-polygonal-lights)
- <a id="sample-a-directional-luminaire-with-slice-sampling"></a>[Sample a directional luminaire with slice sampling](render-graph-ray-passes.md#sample-a-directional-luminaire-with-slice-sampling)
- <a id="preview-two-rough-reflections-with-slice-sampling"></a>[Preview two rough reflections with slice sampling](render-graph-ray-passes.md#preview-two-rough-reflections-with-slice-sampling)
- <a id="sample-lights-along-lines"></a>[Sample lights along lines](render-graph-ray-passes.md#sample-lights-along-lines)
- <a id="combine-point-and-line-samples"></a>[Combine point and line samples](render-graph-ray-passes.md#combine-point-and-line-samples)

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
