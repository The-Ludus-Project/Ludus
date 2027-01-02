# Building the browser editor

The Pages application compiles `apps/editor` with Qt Widgets for WebAssembly.
The UI, project/configuration models and serializers are shared with the desktop
editor. Browser file import/download and explicitly unavailable native-process/audio-playback
adapters are private implementations selected by the editor target. The game
viewport remains a separate graphics concern; this port does not replace Qt
with the engine's unfinished UI toolkit.

Qt can remain the common editor shell for Linux, macOS and the browser. macOS
editor setup, launching and native validation remain separate work, as does
its Metal game viewport. Platform-specific shells would duplicate commands and
workspace behavior without solving the renderer/backend gap.

## Reproduce the Pages payload

Use Python 3.12 or newer on Linux x64, with Clang/LLD 23 installed:

```sh
python scripts/build-web-editor --bootstrap
python scripts/build-web-editor --test-host-folder
python scripts/build-web-editor --check-package
python -m unittest discover -s scripts/python -p test_editor_web.py -v
```

The bootstrap installs the pinned CMake/Ninja, Emscripten SDK, official Qt host
tools and verified Qt source archive into ignored `out/` directories. Qt's pin
is in `config/editor_web_toolchain.json`; the compiler/WebGPU pins remain in
`config/web_toolchain.json`. Qt is built from source with the engine SDK because
prebuilt WebAssembly Qt requires its matching Emscripten version. A source build
with Ludus's newer pinned SDK needs validation whenever either pin changes.
The editor [restores the WebGPU port](web-packaging.md#restore-the-webgpu-port)
from the checked-in Dawn source ZIP before preparing Qt.

The same build also prepares the pinned Luau compiler/analyzer and shader tools,
then builds Cornell Box, Live Edit Game and Scripted Game as standalone static
web players. These compile the existing sample C++ implementations; Scripted
Game cooks its actual Luau package on the build host and links the Wasm provider.
Cornell Box yields asynchronous device/pipeline creation through Asyncify. The
players use the public browser RHI with WebGPU/WebGL 2 fallback and independent
canvases; closing their iframe releases the entire player runtime. Native
GameHost processes and dynamic module loading are not needed for web playback.

Live Edit Game and Scripted Game present the paused image once and redraw
it when the framebuffer size changes. The browser callback still checks
the window and graphics state and drains pending input. In
`tools/web-browser-tests/web_samples.mjs`, the center pixel checks the image
and `#status[data-frames]` counts successful presentations. The count should
stay fixed during an unchanged pause and advance after a resize. This checks
rendering work only. Measuring electricity use requires a separate device test.

Player assets under `players/<sample>/` are required and hash-checked alongside
the editor payload. Every Wasm module uses the bounded single-threaded memory
policy. The package includes Luau and WebGPU notices. A project opts into a
shipped player with `ludus.web.json` (`version: 1`, `player` equal to a shipped
sample identifier). Arbitrary URLs and unknown identifiers are rejected.

This static Qt build uses no C++ exceptions, one thread and Asyncify for the
existing modal dialogs. Keep `app.exec()` in `apps/editor/main.cpp`. [Qt 6.11
requires that call with Asyncify](https://doc.qt.io/qt-6.11/wasm.html#application-startup-and-the-event-loop).
The build needs no cross-origin isolation headers. The editor
starts with 64 MiB of WebAssembly memory (`QT_WASM_INITIAL_MEMORY`), which must hold its static data and stack, and
may grow to 2 GiB (`QT_WASM_MAXIMUM_MEMORY`), enough to cook and
preview photographic scenes in process. Do not silently
switch it to shared memory: Pages cannot supply arbitrary response headers.

An existing host Qt installation of the pinned version can be supplied with
`--qt-host /absolute/path/to/Qt/6.11.3/gcc_64` (or `macos`). To rebuild modified
Qt sources in `out/editor-tools/src/6.11.3/qtbase`, use `--rebuild-qt`. The source and
rebuild scripts are available to users of the statically linked LGPL Qt build;
license texts and bundled dependency notices accompany the payload.

To check the host tools alone on Linux or macOS, run
`python scripts/build-web-editor --bootstrap --test-qt-host`. The bootstrap
uses aqtinstall 3.3.0 for qtbase and, on Linux, ICU. The check runs `moc`,
`rcc` and `uic` and verifies their versions. A manual Ludus Wiki workflow
run also checks both macOS host architectures.

CMake reads the exact Qt version from the browser Editor pin. The content
target uses `CorePrivate` for the `qstdweb::EventCallback` compatibility
wrapper in both `editor_files.cpp` and `browser_host_folder.cpp`. File imports
check size before reading via `qstdweb::FileReader`. Qt owns suspend/resume
dispatch. Neither adapter needs `GuiPrivate`. Recheck both in a browser on
each Qt upgrade.

Qt 6.11 offers a native browser file picker. The WebAssembly entry point sets
`Qt::AA_DontUseNativeDialogs` before creating the application so **New World**
and **Open World** still select paths in the mounted project. Browser
downloads use a separate JavaScript bridge with copied bytes and explicit names.
Project and scene folders do not use the import wrapper; they open in place
through `browser/host_folder.js` (see [Project folders on disk](#project-folders-on-disk)),
which couples to the pinned Emscripten's file system as recorded in the
[design](../architecture/editor-browser-strategy.md#host-project-folders).

Static analysis still uses Clang 23. `web_build.analysis_commands` enables
`-frelaxed-template-template-args` for the standard template-matching rule that
is already the default in the newer SDK compiler; this is required to parse
Emscripten's `val.h`. The language mode remains C++23 and diagnostics remain errors.

### Ludus changes to Qt

The browser Editor builds the [Qt 6.11.3 qtbase archive](https://download.qt.io/official_releases/qt/6.11/6.11.3/submodules/)
with Emscripten 7.0.5 and Emdawnwebgpu v20261105.214757. The bootstrap
checks the [published SHA-256](https://download.qt.io/official_releases/qt/6.11/6.11.3/submodules/qtbase-everywhere-src-6.11.3.tar.xz.sha256).
`NOTICE.txt` identifies the source and names `licenses/Qt-source-changes.diff`,
which records the two Ludus changes below. The package
check compares that notice and the Qt pin in `build-info.json` with the
checkout and rejects leftover `licenses/Qt-source-changes.diff` files.

Both fixes previously applied to 6.10.3 shipped in Qt 6.11. Thanks to
Even Oscar Andersen and the Qt reviewers for the
[reentrant event sender](https://code.qt.io/cgit/qt/qtbase.git/commit/?id=3a217d2592).
It checks the remaining queue as it runs, so a nested event loop can drain
events without its caller reading past the end. The
[pointer target check](https://code.qt.io/cgit/qt/qtbase.git/commit/?id=e76143287b)
compares the first path element with the window. After dispatch, the path is
empty and the comparison fails safely. Qt also ignores clicks with an empty
path. The [suspended input bridge](../architecture/editor-browser-strategy.md#host-project-folders)
preserves the target of a mouse click or drag while a folder call waits.
The Chromium folder test holds a project read open, checks that multiple
hover events have queued with empty
paths, then resumes and verifies that the Editor drains the events and saves
an edit to the folder.

Emscripten 7.0.5 needs two changes, listed in `QT_SOURCE_CHANGES` in
`scripts/python/editor_web.py`:

- `src/corelib/compat/removed_api.cpp` includes `<exception>` for `std::terminate`,
  which the SDK's libc++ no longer includes indirectly.
- `cmake/QtPublicWasmToolchainHelpers.cmake` accepts `$CFGDIR`. The SDK manager writes
  its configuration file with paths relative to that directory. Qt read the prefix as
  part of the path and could not find the compiler when an application configures.

The build applies each change to the extracted source by replacing one exact excerpt.
A source that matches neither the pinned excerpt nor the change stops the build;
delete `out/editor-tools/src/<version>/qtbase` and rerun `--bootstrap` to restore the
pinned source. Changing the list rebuilds Qt.

Any JavaScript exception thrown while Qt sends a browser event stops the editor, so
verify event handling in a browser when changing the Qt pin.

To roll back, restore `qt`, `qtbase_archive` and `qtbase_sha256` in
`config/editor_web_toolchain.json` and both 6.10.3 entries of
`QT_SOURCE_CHANGES` in `scripts/python/editor_web.py` together. Rerun
`--bootstrap` and the checks above. The version selects separate source,
build and installation directories. With Emscripten 7.0.5, Qt 6.10.3 needs the
five entries in `git show f8f6d06ed:scripts/python/editor_web.py`.

### Qt security patch inventory

Checked the production sources in the archive against Qt's
[6.10 patches](https://download.qt.io/official_releases/qt/6.10/) and
[6.11 patches](https://download.qt.io/official_releases/qt/6.11/) on
2026-12-27. This inventory covers qtbase, the only Qt source module built
here. Publication dates alone do not establish inclusion.

| qtbase patches | Status in 6.11.3 |
| --- | --- |
| 6.10 QXmlStreamReader (CVE-2026-16762, both parts, and CVE-2026-78253), QDom (CVE-2026-19248 and CVE-2026-82292), QtNetwork cookie parsing (CVE-2026-76151) | Included |
| Other 6.11 fixes through release day (CVE-2026-95620, CVE-2026-96432, CVE-2026-105923, CVE-2026-105924, CVE-2026-105946 and CVE-2026-107157) | Included |
| QAuthenticator (CVE-2026-105943), posted December 7 | Already included |
| HTTP response limits (CVE-2026-116337, November 9), QXmlStreamReader (CVE-2026-131915, December 8 ZIP), COLRv1 fonts (CVE-2026-124650, December 14), HTTP/2 reconnect (CVE-2026-134946, December 21) | Published after release and absent. This build applies none of these patches. |

## Project folders on disk

**File → Open Project...** opens a project folder from your computer in place.
Nothing is uploaded and the folder is not copied: the editor lists its files,
then reads each file from disk the first time it is opened. A 37 MB project
such as Dolomites Survival opens without reading its assets until a World or
scene needs them. The folder appears in the editor as
`/browser-folders/<n>/<folder name>`.

| Browser | Picker | Saves |
| --- | --- | --- |
| Chrome, Edge (`showDirectoryPicker`) | The browser asks to let the site view and edit the folder | Written to the files in the folder. **File → Reopen Last Project Folder** opens the same folder in a later session after the browser asks again |
| Firefox, Safari | The browser asks to upload the folder's files to the page; nothing leaves the computer | Kept in the tab only. The editor says the folder is read-only; use **Download Project** to keep edits |

A save is on disk when the editor reports it saved: QSaveFile and Ludus
persistence publish with `rename()`, which waits for the folder. A failed disk
write fails the save, keeps the edit in the tab and names the file, the cause
and the next step. Plain file writes and deletions reach the folder a moment
after they finish; the page asks before leaving while any are pending. Files
under `out`, `build`, `.git`, `.ludus` and `node_modules` are neither listed nor
written back: build outputs and caches stay on the desktop, and the browser's
own caches stay in the tab.

Limits come from one constant, `BROWSER_FILE_BUDGET_BYTES`: a quarter of the
editor's 2 GiB maximum WebAssembly memory, 512 MiB. No single file may exceed
it, and the editor keeps at most that much of the folder's files in memory,
reading older ones again when they are next opened. The folder's total size is
not limited; at most 4096 files outside the generated folders are opened. The
same budget caps files copied by single-document, audio and `.zip` imports and
a **Download Project** archive. Every refusal names the file or the count, the
limit and what to do next (move or split the file, remove files the project does
not need, or use the desktop editor).

**Import scene… → Scene folder…** opens a scene folder the same way, read-only.
One scene file with its companions, or a `.zip`, is still copied into the tab.

The browser cannot run CMake, compile the project's C++ or start its game, so
a folder opened here is for authoring and preview; build and run it with the
desktop editor. Check the file-system layer without Qt, through a small Wasm
harness and mock folder handles:

```sh
python scripts/build-web-editor --test-host-folder
```

## New projects

**File → New Project** creates the same files as the desktop editor's New
Project: the CLI's `minimal` template, its version-2 descriptor and an
unresolved lock. The browser cannot run that Python tooling, so the editor build
renders the template once at configure time
(`ludus_tools.create.write_session_template`) with every value except the
project's identity, and embeds it as a Qt resource. Creating a project then
substitutes only two placeholders: `{{ TARGET }}` with the CMake target derived
from the name exactly as `ludus create` derives it, and `{{ NAME }}` (only inside
a JSON string) with the JSON-escaped name. `test_ludus_tools.SessionTemplate`
checks that the substituted template equals `create_project` output byte for
byte; the editor's tests check the same target derivation cases.

The dialog asks only for a name and creates the folder below the session's
`projects` directory; an existing folder of that name is refused before anything
is written. The engine requirement is the editor's own engine version and the
preset is `linux-clang-development`. No SDK is selected, nothing is configured
or built, and no GitHub workflow is offered. Download the project folder, open
it in the desktop editor and use **Project → Repair Project Setup…** to select an engine and
build it.

## Scene import and viewport

World authoring works on the session's in-memory (MEMFS) file system, where a
project folder opened from disk is mounted in place. **Import scene…** offers a
scene folder, read in place like a [project folder](#project-folders-on-disk),
or **Scene files or .zip…**, which copies an archive or an entry and its
flat companion files into MEMFS. The file picker accepts `.pbrt`, `.gltf`,
`.glb`, `.obj`, `.vox`, `.luvox.json` and `.luscene.json` entries. Use a folder or a ZIP for assets
that reference subdirectories. ZIP entries may be stored or deflated, with
no ZIP64. See the [scene picker and desktop handoff guide](../wiki/guides/browser-editor.md#import-a-static-gltf-scene-and-hand-it-off).
The linked SceneCook importer then cooks the scene to LUSCN in process, exactly
as on the desktop. MEMFS has no `flock`, so the cook lock is skipped there
(one thread owns the file system). MEMFS also has no hard links: immutable
artifacts use an existence check followed by rename without yielding. Existing
identical artifacts are reused, while conflicting contents reject publication.
These writes publish session memory and promise no disk durability. Native cooks
retain their atomic hard-link publication. The build is single-threaded, so the cook
runs on the UI thread after the status text has painted; large scenes block
input until the cook finishes.

The interactive viewport renders imported scenes through the engine's GPU raster
renderer on a separate **WebGPU** or **WebGL 2** canvas (see
[Viewport graphics API](#viewport-graphics-api)). Qt retains its own canvas for widgets. Scene meshes, textures and materials use the same GPU generation and
camera path as the native editor; the renderer tone-maps its display image and
composites it to the browser surface in one submission, without CPU pixel
readback or image upload. Orbit, pan, zoom, focus, shading and resize update the
current scene. Output is bounded to 1024 physical pixels on its longest side.

**Solid** is the neutral navigation visualization; **Albedo** shows unlit surface
colors; **Lit** uses admitted authored direct lights, emission and environment.
Authored raster shadows use the shared shadow atlas path. Shadow preparation
records offscreen submissions without acquiring or clearing the visible
canvas (WebGL 2 leaves the canvas drawing buffer untouched), so pending candidates retain the last presented view. The browser
profile does not run the native worker-based static lighting bake. Emissive geometry does not imply real-time indirect lighting.
Resizing the window or a panel also keeps the last view, stretched to the new
rectangle, until the frame for the new size draws.
Pending resource preparation retains the last presented view; rejected candidates
report a failure without replacing it. A completed image is required before an
import is published.

### Viewport graphics API

The viewport starts **WebGPU** first. WebGPU needs a supported browser and device
and a secure context (HTTPS or localhost). When WebGPU cannot start (no `navigator.gpu`,
no compatible adapter or device, or a canvas or limit failure), the viewport creates a
fresh canvas and starts **WebGL 2** instead, with the same shaders compiled to GLSL ES
3.00 by the browser build. The statistics overlay's first line names the API in use,
for example `API: WebGL 2 (WebGPU unavailable: no compatible GPU adapter)`.
Only startup failures fall back: a device that started and later fails or is lost
reports that failure instead of switching APIs. A scene import keeps waiting for its
first image while the viewport retries on WebGL 2, including when WebGPU fails only
after its device request (for example when no adapter is found).

To pick the API yourself, add `viewport-backend` to the page address:
`?viewport-backend=webgl2` forces WebGL 2, `?viewport-backend=webgpu` forces WebGPU
(with no fallback), and `auto` or no value lets the editor choose. A forced API that
cannot start is reported with the step to remove the override.

If neither API can start, the viewport names each one with its reason and the next
step (turn on hardware acceleration, use a browser with WebGPU or WebGL 2, or use the
desktop editor), and document editing remains usable. It never rasterizes on the CPU.
An import that was waiting for the viewport fails with that same cause and next step,
for example `Scene import failed: The 3D viewport is unavailable: neither WebGPU (…)
nor WebGL 2 (…) could start in this browser. … Previous scene and level retained.`
The page mirrors the failure in `#screen[data-viewport-error]` and the text drawn over
the empty viewport in `#screen[data-viewport-prompt]`, which the browser acceptance
test reads.
Device loss stops the GPU session and preserves documents. Reopen the
scene or restart the preview to request a fresh device. The separate canvas
follows the Qt viewport rectangle and hides with its tab, popups and modal dialogs;
mouse and keyboard navigation continue through Qt.

Clicking an object selects it, and the selection outline, transform handles and drag
readout appear over the frame as in the desktop editor, with WebGPU and WebGL 2 alike.
A second transparent canvas above the viewport canvas
(`#ludus-gpu-viewport-N-overlay`) shows them; it follows the same rectangle and lets
pointer input through. The outline is found on the CPU, as in the desktop editor's
readback view; see [Select and transform objects in the World viewport](editor-workspace.md#select-and-transform-objects-in-the-world-viewport).

### Preview an SDK-cooked graph

Cook the requested configuration and its raster alternatives together with
[the installed SDK](render-graph-shader-editing.md#choose-a-browser-raster-fallback).
Put the runtime files in the project folder. Add `browserGraph` to the existing
`authoring/render.preview.json` alongside its World bindings, as shown here.

```json
{
  "browserGraph": [
    {"name": "Compute", "package": "graphs/compute.lurgrt"},
    {"name": "Linear8", "package": "graphs/linear.lurgrt"}
  ]
}
```

The first entry is the request. The remaining entries are preferred raster
fallbacks in authored order. Open the project and its World in the browser
Editor. The viewport shows the request, the effective configuration and any
missing capabilities. A refused configuration keeps the last authored image
available. With no authored image yet, the built-in viewport remains available
for World editing. Save graph changes, cook them on the host, copy the new
packages into the project and reload the browser Editor to read them again.

Use offscreen ColorTexture exports and static World inputs without custom
per-draw uniform schemas. The viewport displays the first exported color
resource through the engine's SDR conversion and preserves sRGB codes from
an authored ToneMap. Graphs use the current World
extraction, including the saved material values and the Editor camera. Graphs
can be edited and saved in the browser. Shader builds and runtime cooking run
on the host. Native ray stages and OIDN denoising need a desktop device and
tools. See [device badges on the graph canvas](render-graph-ray-passes.md#see-which-nodes-cannot-run-here).

### LUSL assistance

Render-graph sources in LUSL have diagnostics, parameter colors, completion,
signature help, Go to Definition and code actions in the browser too. They work as
in the [native editor](code-editor.md#lusl-parameters-and-arguments); nothing is
installed or sent to a server. Press Ctrl+Space in a source to start.

Programs that include `graph_resources.luslh` or `graph_payload.luslh` work too: the
Editor generates both headers from the graph and its sources, and again after you edit
a port, a record or a setting. Two kinds of Buffer record still need the native editor:

- a record declared in a `.slang` source. Declare it in a `.luslh` header to use it here;
- a record that a Buffer brings in from another graph, through a Subgraph.

The status line under the source names the Buffer. Editing, syntax colors and Format
Document still work. Slang sources and target code also need the native editor. See the
[language service reference](../modules/tooling/shader-language.md#language-server) for how the headers
are generated.

## Preview the complete website

Build MkDocs and the API reference first, then copy the editor payload; MkDocs
cleans its output directory on each build:

```sh
python -m mkdocs build --strict
python scripts/build-api --bootstrap
cp -R out/editor-pages/. out/wiki/editor/
python scripts/check-wiki
```

Serve the complete site beneath `/Ludus/` to match the production project path.
Test loading, editing, importing and downloaded JSON in an actual browser after
changing Qt, the SDK or the editor. Artifact checks cannot prove the application
runs. The [browser editor guide](../wiki/guides/browser-editor.md) describes the
supported workflows and session storage contract.

## Pages and caching

The wiki workflow validates the editor independently and downloads its artifact
only after MkDocs/API generation. The final editor cache key includes editor,
engine/dependency, CMake/toolchain, loader and HTML sources. Ordinary guide and
API prose updates reuse that payload. A second cache retains the source-built
Qt and SDK for editor source changes. Each cache hit still runs package
validation; only the main Pages deployment publishes the combined artifact.
