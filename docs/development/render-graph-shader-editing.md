# Edit, build and preview graph shaders

Write shader sources inside the Editor, build the draft and inspect the result.
See [Save, validate and build render graphs](render-graph-authoring.md) for other render graph tasks.

## Edit and reload graphs (RG3)

RG3a delivers the editing, diagnostics and activation half of the
[RG3 contract](../architecture/render-graph-authoring.md#editor-interaction-diagnostics-and-hot-reload):
a tree, field inspector, connection table and source editor, and runtime
generations with atomic activation. RG3b adds the node canvas and the trusted
in-editor preview; see [Node canvas and preview (RG3b)](render-graph-canvas.md#node-canvas-and-preview-rg3b).

### Edit in the Render Graph document

Open a project and open the **Render Graph** document. It shows the project's
`graphs/Main/main.lurender.json`, or else the
[engine default](render-graph-authoring.md#start-customizing-the-renderer). To edit another graph, choose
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
publishes the deletions. See [remove a template or library](render-graph-canvas.md#remove-a-template-or-library)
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
[texture viewer's resource names](render-graph-canvas.md#texture-viewer)) and supplies exactly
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
  bytes in byte-address storage (see
  [Access an ordered Buffer](render-graph-ray-passes.md#access-an-ordered-buffer-by-port-name)). On the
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
  and scheduling (see [RG4a pooling](render-graph-pass-scheduling.md#pool-transient-attachments-rg4)). The editor renders runtime generations only through the RG3b
  preview below.

## Edit shader sources inside Ludus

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

### Source navigation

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

### Shader completion and signature help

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

### Hover and live analysis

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

### Compiler messages in the source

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

### Format shader source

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

#### Automatic shader formatting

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

## Create a shared shader file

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

## Rename or move a shader file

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

## Edit shader sources in a code editor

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

## Preview a cooked generation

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
  [precision qualification](render-graph-canvas.md#float32-depth-separation).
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
