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
| Add, connect or arrange nodes | [Author pipeline nodes](render-graph-canvas.md#author-pipeline-nodes) and [Edit on the canvas](render-graph-canvas.md#edit-on-the-canvas) |
| Write, build and preview a graph's shaders in the Editor | [Edit, build and preview graph shaders](render-graph-shader-editing.md) |
| Write a ray tracing or compute pass | [Execute a triangle ray pipeline](render-graph-ray-passes.md) and [Author scene-aware ray shaders](render-graph-scene-shaders.md) |
| Send values from entities to a shader | [Send World Data to render graphs](render-graph-world-data.md) |
| Start from a ready-made technique | [Built-in templates](#built-in-templates) |
| Change the render size, upscale, denoise or tone map | [Scale, denoise and tone map output](render-graph-output.md) |
| Control rendering from a script or C++ | [Author render scripts](render-scripts.md#author-render-scripts-in-the-rendering-workspace) and [Write a render callback in C++](render-scripts.md#write-a-render-callback-in-c) |
| Render diffraction and other wave effects | [Trace scene optical connections](wave-optics-rendering.md), [polarized light](polarimetric-wave-tracing.md) and [diffraction templates and detectors](render-graph-diffraction-templates.md) |
| Find out why a graph fails | [Mapped diagnostics](render-graph-shader-editing.md#mapped-diagnostics) and [Explain failed pixels](render-graph-diagnostics.md#explain-failed-pixels) |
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

### Edit graphs on the canvas

Moved to [Edit graphs on the canvas](render-graph-canvas.md).

- <a id="author-pipeline-nodes"></a>[Author pipeline nodes](render-graph-canvas.md#author-pipeline-nodes)
- <a id="remove-a-template-or-library"></a>[Remove a template or library](render-graph-canvas.md#remove-a-template-or-library)
- <a id="expose-finite-choices-on-reusable-nodes"></a>[Expose finite choices on reusable nodes](render-graph-canvas.md#expose-finite-choices-on-reusable-nodes)
- <a id="switch-between-color-inputs"></a>[Switch between color inputs](render-graph-canvas.md#switch-between-color-inputs)
- <a id="disable-a-node"></a>[Disable a node](render-graph-canvas.md#disable-a-node)
- <a id="switch-between-exported-routes"></a>[Switch between exported routes](render-graph-canvas.md#switch-between-exported-routes)
- <a id="node-canvas-and-preview-rg3b"></a>[Node canvas and preview (RG3b)](render-graph-canvas.md#node-canvas-and-preview-rg3b)
- <a id="rename-a-node"></a>[Rename a node](render-graph-canvas.md#rename-a-node)
- <a id="create-a-subgraph-without-leaving-the-editor"></a>[Create a subgraph without leaving the editor](render-graph-canvas.md#create-a-subgraph-without-leaving-the-editor)
- <a id="edit-on-the-canvas"></a>[Edit on the canvas](render-graph-canvas.md#edit-on-the-canvas)
- <a id="add-nodes-with-quick-add"></a>[Add nodes with Quick Add](render-graph-canvas.md#add-nodes-with-quick-add)
- <a id="drop-a-wire-on-a-node"></a>[Drop a wire on a node](render-graph-canvas.md#drop-a-wire-on-a-node)
- <a id="arrange-align-and-distribute-nodes"></a>[Arrange, align and distribute nodes](render-graph-canvas.md#arrange-align-and-distribute-nodes)
- <a id="label-pipeline-stages-with-comment-frames"></a>[Label pipeline stages with comment frames](render-graph-canvas.md#label-pipeline-stages-with-comment-frames)
- <a id="collapse-pipeline-stages"></a>[Collapse pipeline stages](render-graph-canvas.md#collapse-pipeline-stages)
- <a id="inspect-the-execution-plan-on-the-canvas"></a>[Inspect the execution plan on the canvas](render-graph-canvas.md#inspect-the-execution-plan-on-the-canvas)
- <a id="route-wires-around-pipeline-stages"></a>[Route wires around pipeline stages](render-graph-canvas.md#route-wires-around-pipeline-stages)
- <a id="inspect-a-resource-from-the-canvas"></a>[Inspect a resource from the canvas](render-graph-canvas.md#inspect-a-resource-from-the-canvas)
- <a id="find-existing-nodes-and-trace-dependencies"></a>[Find existing nodes and trace dependencies](render-graph-canvas.md#find-existing-nodes-and-trace-dependencies)
- <a id="navigate-subgraphs-with-breadcrumbs-and-history"></a>[Navigate subgraphs with breadcrumbs and history](render-graph-canvas.md#navigate-subgraphs-with-breadcrumbs-and-history)
- <a id="navigate-canvas-diagnostics"></a>[Navigate canvas diagnostics](render-graph-canvas.md#navigate-canvas-diagnostics)
- <a id="read-canvas-feedback"></a>[Read canvas feedback](render-graph-canvas.md#read-canvas-feedback)
- <a id="add-configurations-and-reuse-node-groups"></a>[Add configurations and reuse node groups](render-graph-canvas.md#add-configurations-and-reuse-node-groups)
- <a id="add-an-optional-post-process-subgraph"></a>[Add an optional post-process subgraph](render-graph-canvas.md#add-an-optional-post-process-subgraph)
- <a id="edit-configuration-inputs-and-outputs"></a>[Edit configuration inputs and outputs](render-graph-canvas.md#edit-configuration-inputs-and-outputs)
- <a id="float32-depth-separation"></a>[Float32 depth separation](render-graph-canvas.md#float32-depth-separation)
- <a id="texture-viewer"></a>[Texture viewer](render-graph-canvas.md#texture-viewer)
- <a id="compare-a-shader-edit"></a>[Compare a shader edit](render-graph-canvas.md#compare-a-shader-edit)
- <a id="readback-and-refresh"></a>[Readback and refresh](render-graph-canvas.md#readback-and-refresh)
- <a id="rg3b-acceptance-evidence"></a>[RG3b acceptance evidence](render-graph-canvas.md#rg3b-acceptance-evidence)

### Edit, build and preview graph shaders

Moved to [Edit, build and preview graph shaders](render-graph-shader-editing.md).

- <a id="edit-and-reload-graphs-rg3"></a>[Edit and reload graphs (RG3)](render-graph-shader-editing.md#edit-and-reload-graphs-rg3)
- <a id="edit-in-the-render-graph-document"></a>[Edit in the Render Graph document](render-graph-shader-editing.md#edit-in-the-render-graph-document)
- <a id="validate-build-and-cook-a-draft"></a>[Validate, build and cook a draft](render-graph-shader-editing.md#validate-build-and-cook-a-draft)
- <a id="build-settings"></a>[Build settings](render-graph-shader-editing.md#build-settings)
- <a id="mapped-diagnostics"></a>[Mapped diagnostics](render-graph-shader-editing.md#mapped-diagnostics)
- <a id="locate-the-authored-json-value"></a>[Locate the authored JSON value](render-graph-shader-editing.md#locate-the-authored-json-value)
- <a id="runtime-generations-and-activation"></a>[Runtime generations and activation](render-graph-shader-editing.md#runtime-generations-and-activation)
- <a id="choose-a-browser-raster-fallback"></a>[Choose a browser raster fallback](render-graph-shader-editing.md#choose-a-browser-raster-fallback)
- <a id="schema-changes-and-parameter-migration"></a>[Schema changes and parameter migration](render-graph-shader-editing.md#schema-changes-and-parameter-migration)
- <a id="rg3-acceptance-evidence"></a>[RG3 acceptance evidence](render-graph-shader-editing.md#rg3-acceptance-evidence)
- <a id="edit-shader-sources-inside-ludus"></a>[Edit shader sources inside Ludus](render-graph-shader-editing.md#edit-shader-sources-inside-ludus)
- <a id="source-navigation"></a>[Source navigation](render-graph-shader-editing.md#source-navigation)
- <a id="shader-completion-and-signature-help"></a>[Shader completion and signature help](render-graph-shader-editing.md#shader-completion-and-signature-help)
- <a id="hover-and-live-analysis"></a>[Hover and live analysis](render-graph-shader-editing.md#hover-and-live-analysis)
- <a id="compiler-messages-in-the-source"></a>[Compiler messages in the source](render-graph-shader-editing.md#compiler-messages-in-the-source)
- <a id="format-shader-source"></a>[Format shader source](render-graph-shader-editing.md#format-shader-source)
- <a id="automatic-shader-formatting"></a>[Automatic shader formatting](render-graph-shader-editing.md#automatic-shader-formatting)
- <a id="create-a-shared-shader-file"></a>[Create a shared shader file](render-graph-shader-editing.md#create-a-shared-shader-file)
- <a id="rename-or-move-a-shader-file"></a>[Rename or move a shader file](render-graph-shader-editing.md#rename-or-move-a-shader-file)
- <a id="edit-shader-sources-in-a-code-editor"></a>[Edit shader sources in a code editor](render-graph-shader-editing.md#edit-shader-sources-in-a-code-editor)
- <a id="preview-a-cooked-generation"></a>[Preview a cooked generation](render-graph-shader-editing.md#preview-a-cooked-generation)
