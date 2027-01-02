# Native editor workspace and troubleshooting

The editor is an **optional, OFF-by-default** native developer tool
(`apps/editor`, target `ludus_editor`). It opens a project descriptor, edits its
native build/launch settings, saves, reopens, configures/builds, runs the
selected executable in a separate process, stops it, and reports failures. It
also provides scene placement and project-defined component authoring in World,
including the world-demo game adapter. Trusted authoring
rendering and gameplay use separate windows; the status area describes the runtime.

See the specification package for the authoritative contract:
`.kiro/specs/editor-workspace/{requirements,design,tasks}.md` and
`docs/architecture/editor-workspace-research.md`. The
[editor architecture](../architecture/editor-architecture.md) and
[interaction design](../architecture/editor-interaction-design.md) define S1
and subsequent authoring stages.

The editor embeds the approved [Ludus Block artwork](../architecture/editor-art-direction.md)
for its application/window icon, Welcome view and recent-project fallback icons.
macOS bundles include the derived ICNS resource for Finder and Dock. The shared
PNG sources live in `docs/wiki/assets/` and also supply the wiki and browser
editor package; launching the native editor does not need those files on disk.

Choose **Help → Ludus Guides** or search for **Ludus Guides** in the command
palette to open the [wiki home](../wiki/index.md). On Welcome, **First project guide**
opens the [first-project walkthrough](../wiki/getting-started/first-project.md).
Both links work before you open a project. The editor asks your browser to
open a guide only when you choose it. If the browser cannot open, choose
**Copy Address** in the message and paste the address into a browser.

macOS builds also bundle an external crash handler. **Help > Crash Reporting**
controls consent and shows local report status; see
[crash reporting setup and symbols](diagnostics.md#macos-editor-crash-reporting)
before distributing a build to labmates.

## Work areas and document ownership

The editor follows Visual Studio's layout: **documents** open as tabs in the
central document well, and **tool windows** dock around it (see
[Workspace layout](#workspace-layout)).

| Document | Purpose |
| --- | --- |
| Start Page | New, Open, sample projects and recent projects while no project is open |
| World | 2D/3D placement, game-owned entities/components, typed fields, references, shared history/save/recovery and trusted preview |
| Render Graph | The open render-graph package: its source tree beside the node **Canvas** and the validated **Plan**, with **Open Source** for the Code workspace ([render-graph authoring](render-graph-authoring.md)) |
| Code | Any project text file as a code tab: shared buffer, atomic save, external-change conflicts, crash recovery and the code status bar ([code editor](code-editor.md)) |
| Project Settings | One readable column (at most about 110 characters wide, left-aligned) of **Project** (name, folder, engine, components), **Build** (profile, setup status chip with its check details and Check/Repair actions, Build and run/Stop, collapsible build and launch details) and **Rendering resolution** sections sharing one left-aligned label column; values can be selected and copied, and **Save settings** is the page's primary action, enabled once something changed |
| Scripts | Project-owned script and sequence drafts |
| Audio | Content selection, definitions, save and preview |
| Configuration | Select a setting, edit **Value** and press Enter or choose **Apply preference**. Save the preferences when ready. This offline preview leaves the running game unchanged. |

| Tool window | Purpose |
| --- | --- |
| Project Explorer | The project's worlds, render graphs, shaders, scripts, audio and content; opening an item opens its document |
| Properties | Fields of the active document's selection (the selected World entity or render-graph node) |
| Error List | Render-graph, shader, render callback and build diagnostics; double-click navigates to the source |
| Output | Selectable build/tool/runtime diagnostics |
| Content | Content catalog, search and imports |
| Render Preview | The World viewport rendered through the selected render graph (Preview Runtime, status, image, World features and Shader sources) |
| Logic (desktop) | Declare, build, run and debug [C++ render callbacks](render-graph-authoring.md#write-a-render-callback-in-c) and the variables they share |
| Live Inspector | Copied runtime state and supported live property operations |
| Timing | Runtime-reported frame pacing and interval statistics for the running session |
| Profiling | Record editor CPU scopes, viewport GPU durations, or both into a Perfetto JSON trace |

The Project Explorer's top row is one search field (it matches whole file names
and folders) with two icon buttons beside it: **Add** (plus) and **Refresh**.
A refresh, including the one after a file is added, renamed or removed, keeps the
selection, the expanded categories, the keyboard's row and the rows in view.
Right-click a Project Explorer category, file, or empty area to open its context
menu. The **Add** button also offers **New World**, **New Render Graph**,
**New Shader**, **New Script**, **New Sound**, **New Music**, and the audio/content
import workflow. Worlds begin as unsaved drafts; Save creates the file. Render
graphs use the existing template/package creation dialog. Shader and Luau source
files start as unregistered source files: add their entry points/programs to the
owning manifest/package before building or cooking. Script files and shaders
without a graph owner open in the configured external code editor on native
platforms; that external launch is unavailable in the browser. The Scripts
category continues to open the project script workspace.

**Add Existing File** copies a selected authored file into an existing project
folder without replacing files. A file already inside the project is opened
without copying it. Single-file imports retain their references; add companion
files separately. Audio/content imports use the Content workspace's current
WAV/FLAC importer and publish through its catalog. New sound/music definitions
require an imported source selected in Audio. The audio/content categories keep
their workspace operations; they do not expose raw file deletion or duplication
of catalog-managed resources.

For one authored file, choose **Duplicate** (Ctrl+D / Command+D) or **Remove**
(Delete, or Backspace on macOS). A graph in a subdirectory duplicates its entire
containing package into a new sibling folder, preserving companion paths.
Root-level graphs, worlds, shaders and scripts duplicate only the saved file;
references outside the copied package stay shared. Copies never overwrite a
destination and reject child symlinks; package copies are bounded to 64 MiB,
4096 entries and 12 directory levels, and publish only after the full copy succeeds.

Select several files under **Render Graphs** and choose **Remove** or press
Delete (Backspace on macOS) to remove them together. Confirm the files in the
dialog. If their open package has edits, **Save and Remove** saves the
package first. The Editor reloads a surviving root graph or opens the project
default. When the project has no default graph, it uses the built-in graph.

**Render Graphs** groups files by their containing directory. Expand a folder
to open a graph. Search matches the full relative path and expands matching
folders. Clear the search to restore the previous expansion state. Graphs at
the project root appear directly under **Render Graphs**. When no document
matches, the Project Explorer says so below the tree.

To remove a whole package, right-click its folder or one of its graph files
and choose **Remove Render Graph Folder**. Check the folder path in the
confirmation. For example, selecting `Lighting` removes all of `graphs/Lighting/`,
including shaders, hidden files and subfolders, even when search hides them.
Close any Code tabs using files inside it and switch away from
any World or script loaded from it first. Choose **Save and Remove** to
include pending graph edits. The folder action is unavailable for graphs at the
project root. **Remove** and the Delete shortcut still remove only selected files.

To bring files back, right-click anywhere in **Project Explorer** and choose
**Restore Removed Files**. Choose a removal by local date and time and check
the list of original paths. **Restore** brings back the whole selection,
including hidden files and empty subfolders in a removed graph folder.
If a path is already taken, nothing moves. Rename or move the item at that
path and try again.

The Editor keeps removed files in the project's `.ludus-trash` folder.
New projects ignore this folder in Git. Run **Repair Project Setup** to add
the rule to an older project. References in other files keep their original
paths. Switch away from a loaded World, graph shader, or script source before
removing it.

The Configuration workspace retains its explicitly loaded preview/draft across
project changes. Quitting prompts for unsaved preferences. Project settings,
audio definitions, offline preferences and live values have separate save owners.
Applying to a session does not save a file; copying a live value to a tuning draft
requires a separate save. See [configuration](../wiki/guides/configuration.md)
and [native live editing](project-live-reload.md).

## Edit a character animation

Open a project in the native editor and choose **Tools > Character Animation**.
The dialog owns one derived take on the [A5 neutral character](../examples/character-demo.md).
**Save** writes `character-animation.json` beside the selected project descriptor.
The rig and source clips stay in the engine checkout or SDK. This tool previews
the character independently of the World camera and does not add a World entity.

![The blue wrist handle and sampled path on the neutral rig, with an orange elbow axis and a green planted sole](images/animation-reach.png)

*At 1 s the blue dot marks the evaluated left wrist. The path covers 0.6–1.4 s.
The orange line follows the elbow’s local X axis. The green square marks the
right sole through the two-second reach.*

1. Choose **Reach**, pause and use **Go to pose**. Drag the wrist in the plane
   parallel to the view. Use **Orbit** to change the viewing angle or type
   world displacements in metres. For a small test, set ΔZ to −0.04 m.
   The target is relative to the source wrist at **Pose time**.
2. Set the half-window in seconds. The correction falls smoothly to zero
   at both ends. The whole window must fit inside 0–2 s. Toggle **Show wrist
   path while paused** to compare the same seek with and without the trail.
   **Frame elbow** changes only the preview framing.
3. Keep **Pin right sole** on to check the planted interval. An unreachable
   wrist or a conflicting bend leaves the accepted take intact. Move the wrist
   closer or **Clear correction** before trying a separate **Elbow X** bend in
   radians. Escape during a drag restores the accepted take.
4. For locomotion, choose **Walk**, then raise **Carry weight** from zero to
   one. Only the chest subtree blends towards the action. Enable **Turn** and
   toggle **Align to foot strikes** to compare the two timing modes.
5. Use **Undo** or **Redo**, then **Save**. Reopen the tool to read the saved
   take or [replay it in the native demo](../examples/character-demo.md#replay-an-editor-take).
   If another writer changes the file, the editor preserves both the disk
   version and your open draft. Reconcile the changes before replacing either.

The timeline runs on elapsed time. It samples absolute clip times, so scrubbing
does not need to rebuild the previous simulation ticks. See the
[editing limits and checks](../architecture/skeletal-animation.md#editing-the-a5-take).

## Selection and keyboard shortcuts

Selectable lists, tables and trees support the host platform's usual gestures:
click to select, Ctrl-click on Windows/Linux or Command-click on macOS to toggle
individual items, and Shift-click for a range. Ctrl+A / Command+A selects all
selectable items in the focused view; Escape clears that view's selection. Arrow
keys navigate and Shift+arrow extends selection. Text fields keep their own
native selection, clipboard and undo shortcuts.

The World entity list nests children under their imported scene parents or
[Transform-only hinges](../architecture/sequencer-cinematics.md#key-a-hinge-in-the-world-viewport).
Expand or collapse a branch with its disclosure arrow. Selecting a child from
the viewport expands its branch.

Use **Search entities** to filter names, labels, stable IDs and
[project tags](#create-a-project-tag-and-inspect-matches) without changing
the document. Matching ignores case and surrounding spaces. The count shows
how many entities match. To select every entity with a tag, search for the
tag's ID or part of it, then press Ctrl+A / Command+A in the entity list. A
row's tooltip names its tags. Built-in components such as `light` are not
searched; use the type filter for those. Ancestors of matches stay visible for
context and can be selected when they also match the query. Filtering and collapsing
deselect rows that are no longer available for group edits. Picking a
filtered-out entity in the viewport clears the search and reveals its
selection. Search pauses while inspector edits need Apply or Reset. After a
rename, search and the tooltip use the new name. The renamed row stays listed
until you change the search or the filter, so its inspector stays open.

In the World entity list, Ctrl+D / Command+D duplicates the selected group;
Delete (also Backspace on macOS) asks to delete the group. Each group operation
is one World undo step and publishes only after the whole candidate validates.
Duplicated group references and scene parents point to their corresponding
copies; references outside the group remain unchanged. A surviving reference
blocks deletion of its target. Capacity or identity-generation failure leaves
the World unchanged. F2 focuses the name field for a single selected entity;
Return does the same on macOS. Multiple entities show a selection count in
Properties; select one entity to edit fields or attach components. The viewport
continues to use the primary selected entity for framing. World sessions retain
the selected entity IDs.

The render-graph canvas supports Ctrl+A / Command+A and Escape as well as
Ctrl-click / Command-click toggling and Shift-click additive selection (a canvas
has no list ordering for a range). Other document actions and inspectors retain
their current-item behavior; selecting multiple rows does not imply batch field
editing, reimport or opening every document. Existing Save, Undo/Redo and
clipboard shortcuts retain their document and focus routing.

Use **Window → Next Document** and **Previous Document**, or Alt+Tab and
Alt+Shift+Tab (Control+Tab and Control+Shift+Tab on macOS), to cycle through open
documents in tab order. Switching crosses split tab groups and wraps at either
end, focuses the selected document, and leaves closed documents closed. The
shortcuts also work while focus is in a text editor or a tool window. On
Windows/Linux, the desktop may reserve Alt+Tab for application switching; the
editor receives it only when the desktop shortcut is released or remapped.

## Project lifecycle: tasks and audiences

The **Project** tab shows the project folder, committed engine requirement and
components (v2 SDK projects), saved build profile, and the last read-only setup
check. A successful SDK check identifies the actual selected engine version,
revision, target, flavor, installation and selection source, including local
overrides. An unchecked or failed check is not a claim that the project is ready.
These results describe the saved project and computer inputs at check time;
recheck after changing installations outside the editor.

**Check setup**, **Repair setup**, **Save settings**, **Build and run**, and
**Stop** use the existing controller commands and their capability gates. Dirty
settings must be saved before checks/repair/build. Save settings saves the project
descriptor and pending edits in the active renderer graph, including the
[output resolution and render scale](render-graph-authoring.md#output-and-render-resolution)
shown in this tab. Audio, World documents, scripts and configuration keep their own
save owners. Opening a project still does not configure, download, repair or build it.
Repair's browser checkbox and engine selection retain their explicit behavior.

Name and build profile are visible. Profile labels explain **Development** for
everyday work, **Debug** for investigating code, and **Release** for distribution,
with Linux/macOS named explicitly. Version-1 descriptors disable profiles outside
their original Linux Debug/Development contract. Labels preserve the exact
underlying preset IDs; profile selection edits a draft and never switches engines or builds
implicitly. The saved preset ID remains visible in the overview. **Build and
launch details** reveals provider, source directory, executable target, working
directory and the exact argument list. Expanding/collapsing only changes the
presentation and preserves settings and history.

The following are designed use cases, not claims of interviews or usability
studies. Experience and discipline are independent: a professional artist may
need simple setup while a beginning programmer wants detailed build controls.
No role choice gates access to capabilities.

| Consumer and real task | Workflow and observable acceptance |
| --- | --- |
| First-time developer creates a game | Welcome → New Project → Name/Location → Create. Existing automatic engine selection stages and verifies the project. Errors retain the current project; no successful publication is claimed before build/tests. Project shows where files live and how to run. |
| Unity/Unreal/Godot user opens a team clone | Open the descriptor, read setup status, then explicitly Repair if tools/presets are missing. Learn the engine requirement and profile from the overview; no need to understand CMake fields to repair. |
| Experienced developer switches from iteration to a release build | Select the named profile, Save settings, Check/Repair its setup, then Build or Package through existing menus. Profile intent stays distinct from SDK acquisition and release packaging. |
| Designer, artist, sound designer or localization contributor joins a project | Open and diagnose setup without changing team metadata. Use the relevant work area; the Project tab explains that content documents save separately. Setup remains explicit rather than blocking access to readable content. Localization authoring itself remains a separate editor gap. |
| QA reproduces a launch issue | Expand build/launch details to inspect target, working directory and exact arguments; select the intended profile, save, run and stop. Copy Job Details in Output supplies exact process evidence. Failed builds never launch an older artifact. |
| Engine/tool engineer uses a local SDK | Repair with a selected installed engine; verify revision, prefix and local override in the successful check. Existing repair preserves custom presets and unrelated IDE settings; committed engine requirements are not rewritten. |
| Rendering researcher runs an experimental executable | Reveal target/preset/arguments, configure to discover executables, select the target and launch separately. Check reports the actual selected SDK; shader prerequisites remain explicit. This does not create a renderer authoring panel. |

### Delivery boundary and next lifecycle work

This first UX slice improves orientation and access to existing verified tooling.
It does not deliver an installed Editor distribution, SDK archive/store browser,
release-version upgrade/migration UI, arbitrary custom-preset discovery, or
browser/native workflow parity. Existing CLI owners remain the source of those
operations. Future UI must reuse their preview/validation/locking semantics and
show expected/actual engine identities before committing a change; upgrade must
preserve project-owned source and custom settings, support failure recovery, and
never conflate a machine-local override with a committed team engine update.

SDK setup identity travels through a bounded, job-tagged `setup_details` control
event (at most 16 KiB of UTF-8), separately from the reserved terminal summary
and output credit. The controller publishes it only after a successful setup
result; failure and cancellation show their own outcome. This private protocol
requires the matching editor/tooling version.

Built-in World Play (`play_world`) sends one `runtime_ready` control event, with
no fields beyond its job, when the first-person player logs that it presented
its first frame. The Editor rejects it from any other operation and after the
terminal result. It moves the Play notice from waiting for the first frame to the
game's controls; see
[Follow Play as it starts](../architecture/playable-world-workflow.md#follow-play-as-it-starts).

A setup check also sends one `engine_pin` event (at most 8 KiB) before running:
the selected engine install compared with the Editor's checkout revision
(`current`, `stale`, `invalid` or `unknown`). It is accepted only for
`project_check`, so a failed check can still offer **Use this editor's engine**.
Starting a check or repair clears the previous report. See
[engine drift](project-sdk-workflow.md#when-the-projects-engine-is-older-than-the-editor).

A repair that built this editor's engine (`project_setup` with `prepare_engine`)
may send one `ci_pin_offer` event (at most 8 KiB) before its result, when the
project's CI still builds another Ludus revision. The event carries the revision,
the files the move would write and a description. After a successful repair the
Editor shows the description in a confirmation dialog, with Cancel as the default.
When the user confirms, the Editor sends `project_ci_pin` with the offered
`tools_ref`, `refresh` and `files`. The tooling refuses with `Conflict` when the
checkout or the project's CI files changed after the offer. See
[update a project to a new engine revision](project-sdk-workflow.md#update-a-project-to-a-new-engine-revision).

Acceptance covers keyboard/mouse disclosure, profile identity and explicit save,
read-only checks with selected engine evidence, disabled commands, pending
argument text, history and project switching. Offscreen Qt tests validate behavior;
native screenshots validate layout separately. No automated result establishes
that representative users completed these journeys comfortably. Moderated task
sessions with programming and content disciplines remain a usability gate.

## Prerequisites (optional editor setup)

The editor needs Qt 6 (6.4-compatible) with the Core/Gui/Widgets modules and a
native platform plugin (Wayland on Linux, Cocoa on macOS), in addition to the normal reference toolchain
(`./init.sh` prepares pinned Clang 23 / LLD / managed CMake/Ninja/Conan and the
managed Python venv). Qt is not added to Conan or the SDK. Default initialization
skips editor setup; select **Build Ludus editor** in the setup window or use
`./init.sh --cli --with-editor` to install missing Ubuntu/Debian Qt packages or
Homebrew `qtbase` on macOS and
build the selected native Debug, Development or ASan/UBSan editor with 3D preview.
Editor setup also acquires the checksum-verified pinned shader tools: Slang on
macOS, plus SPIR-V Tools on Linux. Native editor builds with 3D preview automatically
build the shader worker. Native World viewports use the project's render graph
and start a private compiler worker for automatic shader rebuilds; no separate
compiler flag or socket configuration is needed. This requires macOS 15
or newer on macOS. In **Advanced setup**, clear **Include 3D
preview and live shaders** for a lightweight document-only editor, or use
`--no-editor-preview` with `--with-editor` in the CLI. That path skips shader-tool
setup and explicitly disables rendering, including in an existing build cache.
The preview choice is saved for the selected editor preset and applies to later
script, direct CMake and IDE builds. `--no-system-install` skips system package
installation; it does not skip the managed shader tools when preview is enabled.
`--no-editor` explicitly
disables the editor for the prepared presets. Initialization also excludes test
targets by default; use `--with-tests` to include editor tests or `--run-tests` to
build and execute the enabled tests after setup.
Editor tests also require Qt Test, supplied by the same Qt base development
package on Ubuntu/Debian.

To manage Qt yourself, install it once (names vary by distribution) and use
`./init.sh --cli --with-editor --no-system-install`:

- Debian/Ubuntu: `sudo apt-get install -y qt6-base-dev qt6-wayland`
- Fedora/Amazon Linux: `sudo dnf install -y qt6-qtbase-devel qt6-qtwayland`
- macOS: `brew install qtbase` (Core/Gui/Widgets/Test and Cocoa). Setup discovers
  Homebrew Qt and records `Qt6_DIR` only in the local build cache. A manual Qt
  installation can be selected with CMake `-DQt6_DIR=/path/to/lib/cmake/Qt6`.

For **Use my location**, install the optional Qt Positioning module before
configuring the desktop editor. On Ubuntu use `qt6-positioning-dev`. On macOS
use `brew install qtpositioning`. With a split Homebrew installation you can
pass `-DQt6Positioning_DIR="$(brew --prefix qtpositioning)/lib/cmake/Qt6Positioning"`
to CMake if needed.

Only the editor configure/build uses Qt. A default configure
(`LUDUS_BUILD_EDITOR=OFF`) and default engine browser builds never search for Qt. The separate
[browser editor build](browser-editor.md) explicitly prepares WebAssembly Qt.

## Build the editor (Editor ON)

The editor is gated behind `LUDUS_BUILD_EDITOR` (OFF by default). Configure a
native preset with the option ON using the managed CMake, then build the target:

```bash
./init.sh --cli --with-editor                # Qt + pinned shader tools + rendered editor
# Or manage Qt and the editor build yourself:
./init.sh                                   # pinned tools + managed venv (once)
# Editor ON configure/build (managed cmake shown as `cmake` for brevity):
./scripts/shader-probe bootstrap
cmake --preset linux-clang-development -DLUDUS_USE_INIT_OPTIONS=OFF -DLUDUS_BUILD_EDITOR=ON \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val"
cmake --build --preset linux-clang-development --target ludus_editor
```

Native `LUDUS_BUILD_EDITOR=ON` has Linux x64, macOS arm64/x64 and Windows x64 build paths.
Apple silicon is the validated macOS host; native Intel acceptance remains pending.
Browser editor builds use
the separate pinned Qt WebAssembly toolchain; ordinary browser engine setup does
not enable the editor. Browser scene import, in-process cook and the CPU
navigation viewport are documented in [browser-editor.md](browser-editor.md). Unsupported native hosts fail configuration explicitly.

On macOS, the launcher defaults to `macos-clang-development`:

```bash
./init.sh --cli macos-clang-development --preset-only --with-editor --with-tests --no-system-install
./scripts/editor --preset macos-clang-development
```

The macOS port includes New/Open/Save, SDK setup/check/repair, Configure/Build,
Build and Launch, Stop, project profile selection, layout/history, audio authoring
and preview, and Configuration. Qt supplies native Cocoa windows, text input,
file pickers, and platform shortcuts. Games run separately using their own
platform/RHI backend, including Metal. Version-2 descriptors expose all three
macOS game profiles; the Editor itself uses Debug, Development or ASan/UBSan.
Version-1 descriptors retain their original Linux preset contract.

Qt 6.12.0's Cocoa accessibility bridge incorrectly deletes a table's accessibility
identity when releasing a synthetic row, column or cell that borrows it. This can
crash a screen reader or UI inspector while reading selected cells. Releasing a
native row also deleted the cell interfaces that an accessibility client had read,
although the Qt item-view table still cached them. The next row insertion or
removal, such as an editor selector rebuilding its items with `clear()`, then
crashed with a null dereference in `QAccessibleTable::modelChange`. The editor
installs a process-local ownership correction before creating its widgets: real
elements retain Qt's cleanup for interfaces they own, while synthetic elements
never delete borrowed identities and native cells never delete interfaces that
their item-view table owns; the table releases those on model changes and
destruction. Other Qt versions are unchanged, and the system Qt installation is
not modified. An unexpected native layout fails startup with a diagnostic rather
than applying the correction blindly. Thanks to The Qt Company for the
[Cocoa accessibility implementation](https://github.com/qt/qtbase/blob/v6.12.0/src/plugins/platforms/cocoa/qcocoaaccessibilityelement.mm)
used to identify the ownership error. The macOS `ludus_editor_accessibility_tests`
exercise native selection, deselection, model resets and widget destruction for
tables, lists and trees, and rebuild a combo box after a client reads its items;
they require the Cocoa platform plugin.

Live Play and native reload support macOS Debug/Development profiles with
validated Mach-O UUIDs and immutable detached DWARF symbols. Live Play,
Build and Reload, Pause/Step, live edits and opt-in source watching share the
existing isolated host supervisor; see [native live editing](project-live-reload.md#macos-setup-and-symbols).
RAD debugging remains disabled on macOS, with a backend error if invoked directly.
Game release setup and packaging now share the
[macOS ad-hoc app backend](game-packaging-publishing.md#macos-app-packages).
Developer ID signing and notarization remain separate distribution work. The Editor is built from the tooling checkout; this port does not add
an installed/signable Editor application bundle to the runtime SDK. The local
macOS build produces `ludus_editor.app`, with the required Qt frameworks supplied
by the opted-in development installation; the File API launcher resolves its
executable inside the bundle.

### Windows authoring viewport

Use the [Windows runtime toolchain and dependencies](../architecture/windows-direct3d12.md),
the x64 MSVC Qt build with Qt Quick 6.6 or later, and the pinned Slang and DXC
tools. From a Visual Studio developer shell, include the Qt prefix in
`LUDUS_WINDOWS_DEPENDENCIES` alongside the prepared runtime dependencies.

```powershell
python scripts/shader-probe bootstrap
cmake --preset windows-msvc-runtime -DLUDUS_BUILD_EDITOR=ON
cmake --build --preset windows-msvc-runtime --target ludus_editor ludus_editor_tests ludus_rhi_d3d12_tests
ctest --preset windows-msvc-runtime -R '^(ludus_editor_d3d12_viewport|ludus_editor_d3d12_high_dpi|ludus_editor_hosted_play|ludus_rhi_d3d12_tests)$' --output-on-failure
```

With Qt's `bin` on `PATH`, run the editor from the repository root so it can
find the tooling checkout and bundled graph sources.

```powershell
$python = (Get-Command python).Source
& .\out\build\windows-msvc-runtime\apps\editor\ludus_editor.exe --tooling-root "$PWD" --python "$python" --adapter "$PWD/scripts/python/editor_tool.py"
```

The viewport renders the open World's camera and authored
scene through the shared Direct3D 12 queue. Use a raster graph with a DXIL profile
for ordinary navigation and editing. The native viewport test requires an
interactive Windows desktop and uses Qt's software renderer preference for WARP
coverage. The high-DPI test repeats the authoring journey at a 1.5 scale factor.
The hosted Play test also opens a second process, exercises game input
and resize, and checks that Stop or a game crash restores the authoring viewport.
For mixed-DPI or physical GPU checks, launch the editor on a Windows desktop
with the normal Qt GPU selection.

Windows GPU-reference capture remains unavailable. Its DXIL kernels fail shader
validation and are excluded from the Windows editor build. The traversal chooser
disables that option, and an explicit GPU-reference request reports the missing
kernel. Windows CPU/GPU reference parity remains unqualified.

## Launch

`scripts/editor` locates the already-built `ludus_editor` through the shared
CMake File API helper and starts it with the trusted managed Python interpreter,
the `editor_tool.py` adapter, and this tooling root. It never builds or installs
anything; if the editor is not built it prints the preparation commands above.

```bash
./scripts/editor --preset linux-clang-development \
                 --project examples/editor-workspace/ludus.project.json
```

Opening a descriptor reads metadata and queues a read-only setup check for v2
SDK projects. The check uses the selected CMake to list presets and reports
missing/stale setup in the status area and Output. It never configures, builds,
downloads, runs project hooks, or changes files. Configure, Build Game, Build and Launch,
and Stop remain explicit actions.

### Startup sound

The desktop editor plays the Ludus startup theme, about 4.5 seconds long, once
when its window first appears. That happens on every launch, whether the editor
opens the Start Page or a project given with `--project`.

- **Turn it off:** uncheck **Tools → Options... → General → Play the startup
  sound when the editor opens**. The choice is remembered for this computer.
- **Override it for one launch or a script:** set `LUDUS_STARTUP_SOUND=0` (or
  `false`, `off`) to silence it, or `LUDUS_STARTUP_SOUND=1` (or `true`, `on`) to
  play it even when the option is off. The variable beats the option either way.
- Closing the editor while the theme plays fades it out instead of cutting it.

Playback uses the engine's own Audio device path (CoreAudio on macOS,
PulseAudio or ALSA on Linux) on a worker thread, so it never delays the window.
Without an output device the editor stays silent and logs one
`Editor.StartupSound` line. The browser editor has no startup sound: browsers
start audio only after a click or key press. Editor tests never play it.

The theme ships inside the editor as the lossless FLAC
`apps/editor/resources/startup-theme.flac` (44.1 kHz, 16-bit stereo, peaks at
−1.1 dBFS). It was composed by Minha Ju in GarageBand and is distributed under
the repository's MIT license, like the rest of Ludus.

## Recent projects

From the **Start Page**, create a project, open an existing project or choose
**Open Sample** to explore a writable copy. Recent projects appear below these
actions when no project is open.
The **File → Recent Projects** menu remains available while authoring. Double-click
an entry, select it and press Enter, or choose **Open Selected**. The editor remembers ten successful opens
across restarts, including command-line and newly created projects. Missing paths
are labelled; a failed open preserves the current project. **Clear Recent Projects**
clears history without deleting projects. Recents no longer reserve a dock column.
The Start Page hides World Lists until a project opens. If you close the panel
yourself, reopen it from **Window → World Lists**.

On the Start Page, projects that cannot open sit under one quiet **Missing (N)** row
that starts closed, so stale paths never push a working project down the list. Click
it, or press Enter on it, to list them (each keeps its Missing chip); **Remove Missing**
stays beside the list and forgets them all without opening the group.

History is local to the user, in `$XDG_CONFIG_HOME/Ludus/Editor/recent-projects.json`
(normally `~/.config/Ludus/Editor/recent-projects.json` on Linux). An absolute
`XDG_CONFIG_HOME` override works on both native hosts; otherwise macOS uses
Qt's native config location (`~/Library/Preferences/Ludus/Editor`). It is saved atomically,
separately from project files. If preferences cannot be written, project opening
still works and history remains available for the current session.

## Create, initialize, repair and update projects

The **Project** menu provides **New Project**, **Check Setup**, and
**Repair Project Setup**. Setup actions require a saved, clean v2
CMake project; save pending edits first.

For Ludus-Sandbox, open its `ludus.project.json`, choose **Repair Project Setup**,
leave **Use this project's selected engine (recommended)** selected, and click
**Repair Project**. This reuses the project's saved engine selection or installed
locked release; no installation paths need to be entered.

An SDK is the installed engine's headers and libraries. A desktop engine is built
for this computer; a browser engine is built for the web. The dialog asks for a
folder only after choosing **Choose a different installed engine** or enabling
**Also set up browser builds**. The first offers this checkout's installs and the
compatible [shared SDK store entries](project-sdk-workflow.md#when-the-projects-engine-is-older-than-the-editor)
in a list. The latter needs an installed browser engine
matching the same engine release and enables the web Development and Release
profiles. Saved browser setup is shown and enabled initially. Turning it off
repairs only desktop builds and clears the saved browser selection and owned
web presets, so a missing old browser installation cannot block desktop repair.
Custom presets stay intact. The operation does not change the project engine
requirement or committed lock.

Repair verifies the managed CMake, Ninja, Clang 23, required SDK components,
dependency prefixes and shader tool paths. It generates marked
`ludus-local-<profile>` presets in ignored `CMakeUserPresets.json`, keeping custom
presets and their includes. Machine paths stay in ignored presets and
`.ludus/local.json`; the IDE uses preset mode and each preset selects its CMake
executable. Related stale IDE CMake-path overrides are removed; unrelated
settings are preserved. Real CMake configure/build/test preset discovery must
succeed, followed by a fresh configure, full build and native CTest. No-tests
is an error. Web profiles configure and build; browser runtime acceptance is
separate. The setup signature detects a moved or retargeted SDK (its path and ABI identity), changed presets and moved tools. It does not hash SDK library contents, so a refreshed engine install from `./init.sh` keeps existing projects' setup valid; each build folder's own SDK stamp reconfigures it on the next build.

The **Build and install the engine used by this editor** option explicitly
initializes and builds the trusted tooling checkout, then installs the desktop
SDK before repairing the game project. This can download dependencies; it
does not install system packages or execute the game project’s bootstrap hooks.
Web SDK acquisition remains an explicit engine-tooling step; select an installed
browser engine in this dialog. New Project asks for Name, Location and Template, with a Browse button and a
resulting-folder preview. Minimal is the default template. Choose **Create Project** to select the engine and verify
the project. **Advanced engine selection** allows a custom Development SDK;
normal creation requires no SDK path or preparation checkbox. **Add a GitHub Actions
build and test workflow** also generates the
[project CI workflow](project-sdk-workflow.md#continuous-integration-github-actions),
pinned to the tooling checkout's commit. It is unavailable, with the reason shown,
when Location is inside a Git work tree. All child commands use the existing streaming output,
Stop, process-group cleanup and single-operation ownership.

New Project creates the chosen bundled native template in a sibling staging
directory, verifies setup/configure/build/tests, then publishes to an absent
destination and opens it. Failure/cancellation before publication discards the
stage and leaves the current workspace intact. Staging build artifacts are
discarded because their CMake paths belong to the staging directory. The next
Configure builds at the final location. The browser editor creates the same
files without setup or verification; see
[New projects in the browser](browser-editor.md#new-projects).

The CLI calls the same backend:

```bash
ludus project check /path/to/Ludus-Sandbox --tools /path/to/Ludus
ludus project repair /path/to/Ludus-Sandbox --tools /path/to/Ludus --sdk /path/to/sdk
ludus project repair /path/to/Ludus-Sandbox --tools /path/to/Ludus --no-web
ludus project update /path/to/Ludus-Sandbox --tools /path/to/Ludus --sdk /path/to/new-sdk
ludus project create /path/to/new-game --name MyGame --sdk /path/to/sdk --tools /path/to/Ludus
```

`create --engine` without `--tools` can still generate metadata without an SDK.
Use `--tools` for verified creation. Without `--engine` or `--sdk`, CLI and
editor share automatic selection: explicit Advanced/CLI SDK, then an absolute
`LUDUS_SDK_PREFIX`, then the editor tooling checkout's current native Development
install, then automatic preparation of that engine. Invalid explicit/environment
selections fail visibly; they never fall back silently. A missing or stale
editor-owned install is prepared only after Create. ABI/compiler validation and
real preset discovery/configure/build/tests still gate publication. Paths remain
in ignored machine-local settings. Reuse requires matching checkout revision;
source-checkout builds are the supported editor distribution today.

```bash
ludus project create /path/to/new-game --name MyGame --tools /path/to/Ludus
```

## Workspace layout

![Editor layout at 1920×1080 before the viewport-first default: Project Explorer on the left, documents in the centre, Properties on the right, diagnostics closed](images/editor-workspace-vs-1920.png)

The layout follows Visual Studio, built on Qt Widgets' own docking:

- **Documents** occupy the centre. Opening a project opens its **World**, with
  **Project Settings** as a background tab. Open other documents from **Project
  Explorer**, **Project → Project Settings** or the document list at the bottom of
  the **Window** menu. A tab shows the document's file; while it has unsaved
  changes a dot stands where its close cross would be (the cross returns when
  the pointer reaches it), its tooltip says so, and the **Window** menu entry
  ends in `*`. The close cross shows on the open tab and the tab under the
  pointer only. Closing a tab (**Window → Close Document**, Ctrl+W) hides
  that view only; its draft stays open and quitting still asks about unsaved work.
- **Tab groups.** **Window → New Vertical Tab Group** puts the active document
  beside the others (for example a render graph next to the World);
  **New Horizontal Tab Group** puts it below. **Move to Next/Previous Tab
  Group**, **Merge All Tab Groups** and the tab context menu move documents
  between groups. Splitting a group across its row or column nests a new
  column or row inside it, so Graph and Code can stack beside World. The well
  holds up to four groups, nested at most three levels deep; the split
  commands are disabled beyond that. **Window → Float Document** moves the
  active document into its own window and **Dock Document** (or closing that
  window) puts it back; see [Rendering layouts](#rendering-layouts).
- **View → Rendering Workspace** (toolbar **Rendering**) shows the graph canvas,
  Code and World together in the layout this project last chose. The first time,
  it suggests one of the six [rendering layouts](#rendering-layouts) from the
  work at hand and says how to choose another; **Pipeline Development** stacks
  Graph above Code beside World. Graph layouts hide Properties, the tabbed Live
  Inspector and the docked World Lists on the right, and collapse the graph
  outline and World hierarchy. Reopen tools from **View** as needed. Use
  **Shader tools** next to the context selector for assistance, includes,
  usages and Target Code. Drag any divider to resize the panes; the project
  remembers it. Running the command again only focuses the working view.
  **Window → Merge All Tab Groups** returns to one group. The command reuses
  the current package, World and camera. It starts no build. Follow the
  [raster editing walkthrough](render-graph-authoring.md#edit-a-graph-and-shader-beside-world)
  to edit, preview and save a package.
- **View → Code and Viewport** (Ctrl+Alt+V; Command+Option+V on macOS), also in
  Code workspace's **Source** menu, opens the graph's Code tabs beside the
  existing interactive World document. It reuses the World's viewport, camera
  and render device. **Return to Graph** restores the canvas and node selection.
  The World's header and hierarchy also collapse so its viewport fills the pane;
  returning to a single World restores them and their splitter preference.
  Drag the divider to size the two panes. Existing horizontal group sizes are
  preserved when invoking the command again, and other open tabs and drafts stay
  open. The project remembers the groups, divider, graph and active package source
  when the editor closes normally or switches projects. These are
  view preferences, not a recovery copy of unsaved source text. Missing or invalid
  saved graphs leave the current graph intact. Live Preview keeps its existing
  saved-source policy; compilation progress remains in the status-bar activity
  chip. The Render Graph toolbar stays visible while package code is shown in
  either group, so moving between code and viewport keeps the document area stable.
- **Tool windows** dock around the documents. The viewport-first default keeps the
  documents, and so the World viewport, as large as the window allows: nothing
  docks on the left, where the World keeps its own entity hierarchy; Properties
  (tabbed with Live Inspector, and Ray Paths when a capture starts) runs the full
  height on the right, with the **World Lists** tool window (the World's Lights,
  Materials and Environment tabs, and Scatter in a World-demo World) under it, so
  the World's entity hierarchy keeps its whole column; and one **bottom panel** under the documents holds the
  project resources (Project Explorer, Content and Render Preview) with the
  diagnostics (Error List, Search, References, Output, Timing and Profiling).
  The diagnostics start **closed** and each opens when there is something to
  show: new errors or warnings reveal the Error List, Find in Files reveals
  Search, Find References in a shader reveals References, a build reveals
  Output, the first Play session of an editor run reveals Timing. The project
  resources start open only in a window at least 1300 px tall, where the viewport
  still keeps about half of the window beside them; a shorter window starts with
  the bottom panel collapsed. **View → Bottom Panel** (Ctrl+J; Command+J on
  macOS), or the panel button at the right of the status bar, collapses the open
  bottom tool windows and brings back the same tabs with the same one in front;
  when it collapsed none, it opens the project resources. Drag a title bar to
  move, tab or float a tool window. **View** shows and focuses one (Project
  Explorer Ctrl+Alt+L, Properties F4, Error List Ctrl+Alt+E, Output Ctrl+Alt+O,
  Render Preview). The **Window** menu lists every tool window with a check mark
  to show or hide it.
- **Window → Reset Window Layout** restores the default documents-first
  arrangement, contextual toolbars and the tool-window arrangement above, sized for
  the current window (Properties takes about a fifth of the width, 260 to 360 px;
  the World's hierarchy keeps 260 px and the viewport takes the rest). The
  project resources open at about a fifth of the height; a diagnostics tab
  opened into a closed panel opens it at about a quarter, enough for several
  Error List rows. If problems are already listed, Reset opens the Error List.
  Reset never changes drafts, saved files or a Play session. A saved layout is
  always restored as it was left: the viewport-first default kept layout version
  7, so it applies only to a new workspace or to Reset Window Layout.
- **View → Focus Viewport** (Shift+Alt+Enter; Shift+Option+Return on macOS)
  hides every tool window, the toolbars and the setup notice. When a render graph
  is active, it focuses that graph and hides its navigation, source tree and
  status strip. Otherwise it focuses the World viewport and hides the World's
  controls (file commands, render controls, hierarchy and status line), switching
  to the World document when needed. Run it again to restore the previous tool-window arrangement,
  sizes, toolbars and active document exactly. The viewport is never moved or
  recreated, only resized. Closing the editor while focused saves the arrangement
  Focus Viewport returns to, and Reset Window Layout also leaves it. New errors
  or warnings do not interrupt it; the status bar announces them instead.
- **Save, Undo and Redo follow the active document tab.** Focus in a tool
  window does not change the active document: editing a World entity in
  Properties and pressing Ctrl+S saves the World. Focus entering another
  document's tab makes that document active. Undo still acts on focused text
  first.
- **Properties** follows the active document. While the World is active it
  shows the entity inspector (name, component fields, Add Component, Apply and
  Reset). While the Render Graph is active it shows the node selected on the
  canvas, in the source tree or by Error List navigation: its authored fields,
  canvas position, Remove Node, Add Node and the configuration's connections.
  Edits there are Render Graph edits: Ctrl+S and Ctrl+Z act on the graph.
- **Render Preview** mirrors the graph selected for the World viewport.
  **Build → Build Render Graph and Preview** brings it forward; Live Preview
  rebuilds update it without moving focus or raising it. Its
  [Shader sources](code-editor.md#shader-sources-of-the-preview) list opens the
  source of each program the presented preview runs.
- **Error List** collects the last render-graph result (graph errors and mapped
  shader diagnostics) and compiler/CMake diagnostics found in build output.
  Toggle Errors, Warnings and Messages to filter. Double-click a render-graph
  row to select its graph node or open its source line in the Render Graph
  document; double-click a build row to select its line in Output. New errors or
  warnings from either source bring the Error List forward, opening it if it was
  closed, without taking focus; repeating an unchanged result does not, so a list
  you closed stays closed. Severity is an icon with the name in its tooltip, so
  the column never elides "Message". The Code column is hidden while no visible
  row has a code. A details pane under the table shows the selected description
  only when its row cannot: multi-line or elided descriptions.
- **Toolbars** share their commands with the menus. Standard holds Open, Save,
  Undo, Redo and **Find Command**. Use Find Command to search across menus
  without knowing which one to open. **Play and Build** holds the
  Play group, then the Build group. The Play group is **Play** (or **Live Play**), the
  one toolbar command drawn in the accent so it reads first, then **Pause** and
  **Resume**, which take turns in one place (Pause is shown, disabled, until a Live Play
  session runs; Resume replaces it while the session is paused), then **Stop**. The Build
  group is one **Build Game** split button: the button builds, and its arrow lists
  **Build and Launch** and **Build & Debug in RAD** (plus **Build and Run Without a
  Window** on macOS).
- **Render Graph** appears when a graph or its code is visible, including in a
  split view, and while a graph job is pending or running. It contains Validate,
  **Compile Shaders** (open its arrow for Build & Preview), **Live Preview** and
  Cancel. Use **View → Toolbars → Always Show Render Graph** to keep these tools
  on other tabs. The editor remembers this choice on close. **Window → Reset
  Window Layout** returns to automatic display. **View → Shader Tools** groups
  Shader Explorer, Algorithm Library, Used By and Target Code.
- **Live Play Session** shows Step, Fast-forward and Reload Code while the game
  runs or is paused.

  | Button | What it does |
  |---|---|
  | **Play** | Plays the project's saved Starting World with the built-in first-person player (macOS, projects without a custom game). The first Play asks where the player starts. |
  | **Live Play** | Shown in Play's place for a custom game: builds the game as a reloadable module and plays it in an editor session: pause, step, inspect values and reload changed code while it runs. |
  | **Build Game** | Compiles the game's code with the saved build profile. Nothing starts. |
  | **Build and Launch** (Build menu, Ctrl+F5) | Builds the game, then starts it as its own program, the way players run it. No editor session. |
  | **Build & Debug in RAD** (Build menu, F5) | Builds the game, then starts it in the RAD debugger. |
  | **Compile Shaders** | Compiles the render graph's shaders into `out/render-graph`. Game code is not built. |

  Toolbar buttons use short labels; tooltips say what each does. The primary
  commands (Open, Save, Find Command, Play or Live Play, Stop, Build Game) and the Render Graph
  group also show an icon beside the label; Undo, Redo, Pause, Resume and Cancel are
  icon-only; every other button stays text only. Project Explorer
  rows and the Error List severities carry icons too. The icons are Lucide
  drawings (ISC), drawn in the palette's button text colour (Play's in the accent,
  and an Error List row's error or warning in its status colour); see
  [Editor icons](#editor-icons) for attribution and contribution instructions.
  **View → Toolbars** hides or shows the Standard and Play and Build toolbars. Explorer rows show
  document names without file extensions, whatever their kind; the tooltip keeps the whole
  file name, and two rows that share a name and a folder name their type. The Render
  Graph document has no row of file or build commands: **File → New Render Graph...**
  and **Open Render Graph...** open graphs, and the **Build** menu holds every
  render-graph command, including Cook Render Graph Runtime and Cancel Render Graph
  Job. The World document keeps its own commands in the row above its viewport.
- **Empty and error states** share one `StateView`: an icon, one sentence, at most
  one primary action with its shortcut, and for an error the cause, what to do
  about it and a **Copy Details** button that puts all of it on the clipboard.
  The text wraps at the dock's width. A word too wide for it, such as a resource ID
  or a path, is shortened in the middle with the whole text in a tooltip, and
  **Show Details** opens the whole text with nothing shortened. In a narrow dock
  the buttons stack rather than clip.
  The Start Page (no recent projects), the World Inspector (no world open), the
  viewport when its GPU device or presentation fails, and a failed content
  refresh or import use it; cancelling an import is not an error.
- The right side of the status bar shows the **activity chip**: while a build,
  configure, render-graph job or content import runs it shows a dot and one
  label (an operation phase wins over a render-graph job, which wins over an
  import); a job that reports progress shows a determinate bar instead. The chip
  is hidden when nothing runs and never opens a toast. Beside it, **Problems**
  and **Warnings** counts from the Error List open that tool window when
  clicked. The chip applies at most ten changes a second, so a fast job cannot
  flicker the status bar.
- When a **code** view is active, the status bar also shows that view's cursor
  position, selection, indentation, encoding, line endings, language and
  language-server state; position, language and line endings are clickable to
  change where the current milestone supports it ([code editor](code-editor.md#status-bar)).
- While the **World** is shown, the status bar reports what an edit, import or
  save did and when its viewport pauses, plays a game or fails. Edit messages
  clear after eight seconds; a viewport failure, with its repair, stays until
  another message replaces it, and the viewport also shows it over its frame.
  Routine progress such as validation and frame statistics is not announced:
  the **Viewport** menu button's tooltip holds the latest viewport status. The
  World keeps no wrapped status line of its own, so a message never resizes the
  viewport or cancels a held drag or terrain stroke.
- **Tools → Options...** edits editor preferences. Its **Render Graph** page
  holds the advanced shader-tool overrides and the native shader worker socket
  ([build settings](render-graph-authoring.md#build-settings)). Its **General**
  page turns the [startup sound](#startup-sound) on or off.

Layout preferences are local to this computer. The window's tool-window layout
is saved in `workspace.json` (see [Workspace layout (S1)](#workspace-layout-s1));
each project also remembers its open documents, tab groups (with their nested
splits and floating document windows), World navigation and its
[rendering layout](#rendering-layouts) choice. Layouts you save with **Save
Layout As** are kept for every project in `rendering-layouts.json` beside
`workspace.json`. Layout version 5 added the Render Preview tool window: layouts saved by
older editors, other Qt versions, or invalid/corrupt files fall back to the
default, and a malformed document arrangement leaves the World open. A flat
document arrangement saved before nested splits restores as one row or column
with its sizes.

Qt Widgets docking has no auto-hide (pinned) tool windows and no drag-target
guide diamond, and a document floats through **Window → Float Document**
rather than by dragging its tab out. The
[docking evaluation](../architecture/editor-gui-systems.md#docking-middleware-evaluation)
records the libraries that would provide them.

The World hierarchy flanks the viewport inside the World document; the entity
inspector is the Properties tool window. **+ Add Component** sits under the
entity's name and ID and opens a menu of the components the entity can take (with
a search field once the list is long). Each component is a section with a thin
rule above it: click its header to fold it away (Properties remembers which
components you folded), and open its **⋯** menu for **Reset to Defaults**,
**Copy Values** and **Remove Component**; a lock beside the title marks a
component the project requires. Its help is one caption line with **More** for
the rest. **Apply Changes** and **Reset Fields** appear in a footer under the
fields only while there are unapplied edits, with how many fields changed.
Every section shares one label column, so labels and fields line up down the
whole dock; long labels shorten at their end (hover for the full label), check
boxes sit in the field column on their label's row, and clicking the label
toggles them. The inspector follows the tool window's width and never clips a
field: X/Y/Z and colour fields share one line while their values fit and stack
one per line when narrower, every section moves its labels above its fields
together when the dock is too narrow for the widest field beside the column (a
check box then carries its label), and texture, mesh and material references
shorten in the middle (hover for the full text). Properties is never narrower
than 224 pixels. Right-click the World viewport or
entity list for **Select All**, **Add Entity**, **Duplicate**, and **Delete**.
**Select All** (Ctrl+A / Command+A in the list) takes the rows the list shows, so
a search narrows it and a closed group is left out. Right-click an
entity to target it. Clicking a selected member of a group keeps the group
selected, and clicking the background keeps the current selection. Right-drag
still looks around, and holding the right button with the fly keys still moves
the camera. Above the viewport, one row holds
the World's path (hover for the full path), the **World ▾** menu (**New World…**,
**Open World…**, **Import scene…** and **Cook World Cells…**), the **Viewport ▾** menu and the commands
that apply now; **Restore Recovery**, **Cancel scene operation**, **Play This
World** with its Play mode, **Import report** and **Sequencer** appear only while
they apply. **Play This World** plays the open World from its saved file
(asking to save unsaved edits); the main toolbar's **Play** plays the project's
Starting World, and **Build and Launch** runs the built game outside the editor. The viewport's render controls share one row, and its
navigation help is the **?** button's tooltip (click it to show it at once);
the picture itself shows no tooltip. The keyboard context-menu key opens the World
menu at the frame's top-left corner, not over the framed subject.
The render surface receives the remaining height below its shading, framing and
navigation controls, including after resize.

In a default World (a project without `authoring/world.schema.json`), use
**Add World Preset** in the right-click menu or below the entity list to
create a **Cube**, **Plane**, **Sphere**, [**Analytic Sphere**, **Analytic Plane**, **Analytic Half-Plane**](#place-analytic-surfaces), [**Analytic Planar Mask**](#place-a-planar-mask), [**Virtual Detector**](#measure-a-field-on-a-virtual-detector), [**Voxel Grid**](#place-a-voxel-grid), [**Generated Human**](#place-a-generated-human), [**Distance Field**](#place-a-distance-field), **Point Light**, **Spot Light**, **Directional Light**, **Sun**,
**Luminaire** or [**Aperture Slit**](#apertures). Each command
selects the new entity and creates one undo step. Geometry is one metre across,
centred at the origin; the plane lies in XZ with its front face toward +Y.
Use **Properties** to edit Transform, visibility and colour, or a light's kind,
colour, intensity, range and spot angles, then **Apply Changes**. Every entity's
Transform, like a scene instance's, shows Position, Rotation and Scale as one
X Y Z row each with four significant digits, such as 1.878; the field's tooltip
gives the stored value, and **Apply Changes** keeps it unless you edit that field.
Save the World to retain the objects; duplication and deletion use the regular entity commands.

A **Cube**, **Plane** or **Sphere** has a constant material in its **Renderable**
section. **Colour** is its linear base colour. **Metallic** runs from 0 (paint, plastic, stone
or paper) to 1 (bare metal, which reflects in the tint colour). **Roughness** runs
from 0.045 (a small, sharp highlight) to 1 (matte). New objects start at 0 and
0.5. Both need a light: without one in the World, the viewport shows the unlit
colour, and a metal with nothing around it to reflect stays dark outside its
highlights. Lit viewports, render graphs, reference captures and packaged
Worlds read the same values. A World saved before these fields existed keeps 0 and
0.5 until you edit them. For material presets or texture maps, use an
[imported mesh](#material-presets-in-the-material-group). The Sphere is shaded
smoothly, so its highlight stays continuous, but its outline is a polygon. For an
exact outline, use an [Analytic Sphere](#place-analytic-surfaces).

Lights start two metres above and in front of the origin, aimed down 45 degrees.
**Sun** is a directional light of 10 lux, placed and aimed as described in
[Lighting a World that renders black](#lighting-a-world-that-renders-black).
They use -Z as their forward direction and require unit scale. Point and spot
intensity is candela; directional intensity is lux. Switch the viewport to
**Lit** and position lights to illuminate the geometry; creation adds no implicit
lighting. Renderer profiles retain their existing light support and limits.
A **Luminaire** is a 0.7 m analytic LED panel two metres above the origin, facing
down. Only render graphs that read luminaires, such as the
[slice-sampling-luminaire template](render-graph-authoring.md#sample-a-directional-luminaire-with-slice-sampling),
are lit by it; **Lit** and reference capture ignore it. Selecting it outlines the
panel and its emission direction in the viewport.

The same menu adds a [First Person Player](#explore-from-a-first-person-player)
for exploring the scene from a saved spawn.

**Add World Preset → Kit Assembly** lists the assemblies of the
[construction kits](village-construction-kit.md) installed in the project. Choosing one
adds and selects all its pieces in one undo step. Without an installed kit, the
menu points to **Tools → Environment Packs…**.

Choose **Add World Preset → Add Terrain…** or right-click the World
viewport and choose **Add Terrain…**. The Terrain panel opens beside the
viewport with a Rolling Hills draft. Use **Flat** for a level surface or
**Generate** for Rolling Hills and Ridges. Set the footprint and relief in
metres. **Randomize** chooses another seed. **Advanced** exposes the seed,
base elevation, feature size, roughness and samples per side. Width and depth
follow local X and Z, and elevation follows local Y.

The preview updates as you edit. In an empty World the editor frames the first
ready draft. In an occupied World it keeps the camera, and **Frame Preview**
fits the draft on request. Use the native viewport's dashed footprint handles
to change width and depth and the move gizmo to place the draft. The browser
canvas uses the numeric fields for sizing. **Create Terrain** adds and selects
the ready terrain in one undo step. **Cancel** returns to the committed World.

Select terrain and choose **Edit Terrain…** in the viewport toolbar, its
right-click menu, or Properties. The **Source** panel opens the stored recipe.
**Compare with committed** shows the original surface at the same camera
pose. Switch back and choose **Apply Source Changes** to keep the ready
recipe as one undoable edit. This preserves the terrain's entity and transform.
**Save World** keeps the source, settings and recipe version.

In the native editor, choose **Import → Choose Heightmap…** to open an 8- or
16-bit grayscale PNG. Each axis must have 2 to 64 samples and the file must fit
within 64 KiB. Black maps to **Base elevation** and white maps to base plus
**Relief**, in local metres. The top-left pixel starts at local negative X and
negative Z. Use **Flip X** and **Flip Z** to align the raster against the World
in the preview. The saved World embeds the sample grid and orientation, so it
can reopen in the native or browser editor without the original PNG.

To sculpt committed terrain, open **Edit Terrain…** and choose a **Sculpt
brush**. Set the radius in terrain-local metres, then drag on the ground. The
viewport reshapes the terrain while you drag, and the update rate follows how
quickly the viewport can prepare the World. Release to keep the stroke as one
undoable edit. The World document changes only on release. The brush has full
strength in the inner half of the radius and fades to zero at the edge. The
ring around the cursor lies on the ground at that edge, so on a slope it marks
the same ground that a stroke reaches.

![Terrain brush ring before and after on a slope: the ring now follows the ground around the orange area that a stroke reaches](../assets/editor/terrain-brush-ring.png)

- **Flatten** moves the surface toward an absolute local height. Enter the
  height or use **Pick from surface** to sample it.
- **Raise / Lower** adds a signed local height change. A positive value raises
  the surface, and a negative value lowers it.
- **Smooth** blends heights toward neighboring samples from the surface before
  the stroke. **Strength** controls how much to blend on each pass. The
  smoothing distance depends on how far apart the terrain samples are.
- **Paint** blends the chosen **Material** into the generated surface. Enable
  **Paint surface materials** and apply that change first. Choose Grass, Dirt,
  Rock, Mud or Snow, then set **Strength**. A value of 1 replaces the generated
  mix in the centre of the brush. The weights follow the original terrain
  samples across page edges. Use a radius large enough to reach a sample,
  especially on widely spaced imports. Paint leaves heights, normals and
  collision geometry unchanged.

While a brush is chosen, clicks in the viewport belong to the brush: they do not
select entities or show transform handles. Clicks made while the previous
stroke is still applying, or while unapplied source changes or **Compare with
committed** pause sculpting, start no stroke; the Terrain panel says what to
finish first. Choose **Off** to return to ordinary viewport editing. Press Escape or move
focus away during a drag to cancel it and restore the surface. Turn on **Show slope at cursor** while
using a brush to measure the surface angle in degrees from World horizontal.
A terrain can keep up to 16 sculpt strokes and 16 paint strokes. The first
paint stroke saves recipe version 5 unless the terrain already uses version 6. The World stores paint in a separate
ordered layer above the generated material weights, so the same marks reappear
after a compatible source or sculpt edit. Clearing **Paint surface materials**
hides the paint without discarding it.
**Save World** keeps the strokes and replays them in order after a compatible
source change. If shrinking the footprint would clip a stroke, the
confirmation names how many strokes the edit removes. Replacing an embedded
heightmap also requires confirmation.

**Paint surface materials** colours the terrain from its own shape. Gentle,
dry ground is grass, steeper ground turns to dirt and then rock, ground where
water collects turns to mud, and gentle ground above **Snow line** is snow. The
snow line is a local height in metres. The colours come from slope, wetness
and elevation computed on the final surface, after sculpt strokes, so a stroke
that steepens a bank or fills a hollow repaints it. Clear the box to keep one
plain surface. The baked colour reaches the raster viewport and the path
tracers through the same World surface.

To generate woodland, scree and rock together, use the
[Highland preset](../architecture/environment-generation.md#highland-dressing-eg3).
It uses elevation alone and keeps the marked routes and building footprints clear.

To replace the snow line profile, enable **Paint surface materials**, choose
**Start with example rules** and edit the JSON in the Terrain panel. For
example, these rules favour exposed rock on steep ground and snow in
north-facing hollows.

```json
{
  "seed": 2717,
  "rules": [
    {"name": "Scree", "material": 2, "weight": 1},
    {"name": "Cliff", "material": 3, "weight": 3, "slope": [1, 100, 0.5], "variation": 0.15},
    {"name": "Lee snow", "material": 5, "weight": 4, "altitude": [5, 128, 1],
     "facingDegrees": 0, "aspect": [0, 65, 30], "curvature": [-10, 0, 0.01]}
  ]
}
```

Use 1–16 uniquely named rules, a positive weight and a seed from 0 through
2147483647. The stable material IDs are Grass (1), Dirt (2), Rock (3), Mud (4)
and Snow (5). Several rules may feed one material. Each optional range gives
`[minimum, maximum, feather]`. The feather extends beyond both bounds.
Use local metres for `altitude`, rise over run for `slope`, 0–1 for `wetness`
and inverse metres for mean `curvature` (positive ridges, negative gullies).
Pair `aspect` with `facingDegrees`, clockwise from north (−Z). Aspect measures
the shortest angular distance in degrees from that bearing. Flat ground has
no bearing. A `variation` of 0.15 changes the strength by at most 15% before
normalization. If nothing matches, the first rule supplies the visual material.
Only an explicit `physicalId` (1–65535) writes the separate soil field.

Choose **Apply Source Changes** to keep the rules as recipe version 6.
With the brush **Off**, choose **Pick material weights** and click the terrain.
The nearest sample lists each contributing rule before paint, then the final
channel bytes by material ID and any physical ID. **Show cooked pages** reports
how many material pages the last cook rebuilt or reused. If five IDs overlap
a patch including its halo, narrow one of the listed rules or undo the paint
that introduced the fifth ID. The previous view stays available. Clear the
JSON to return to the snow line profile with your paint intact. See the
[material cook and Lagazuoi comparison](../modules/content/terrain.md#lagazuoi-material-comparison).

#### Layer textures on terrain materials

Turn on **Layered materials** under **Paint surface materials** to tile a
texture set over each material. The terrain then shows ground detail up close
and fades to each tile's average colour in the distance. Layers blend named
rules, so a terrain without any also gets the example rules. The JSON starts
with one built-in tile per material:

```json
{
  "tintStrength": 0.12,
  "tintWavelengthMetres": 12,
  "layers": [
    {"material": 1, "repeatMetres": 2, "projection": "Planar"},
    {"material": 3, "repeatMetres": 4, "normalScale": 1, "projection": "Cliff",
     "baseColor": "assets/rock-color.png", "normal": "assets/rock-normal.png",
     "roughness": "assets/rock-roughness.png"}
  ]
}
```

| Field | Meaning |
| --- | --- |
| `material` | Palette ID, 1–5, at most once. Omitted materials keep their built-in tile. |
| `repeatMetres` | Width one tile covers, 0.25–64 m |
| `normalScale` | Normal strength, 0–3. Zero keeps the terrain's own normal. |
| `projection` | `Planar` projects from above. `Cliff` projects on three axes, so steep faces do not stretch, for up to 26 texture samples per pixel instead of 10. |
| `baseColor`, `normal`, `roughness` | PNG paths inside the project. Images must be square, at most 2048 pixels per side and 4 MiB, and are resampled to 256 × 256. Green points up in normal maps. Roughness reads red. |
| `tintStrength`, `tintWavelengthMetres` | Broad brightness variation, 0–0.9, over 1–256 m |

Material weights, brushes and paint work as before. Layers change only the
look, never the heights, collision or physical IDs. A missing or non-square
texture names the material, its patches and the repair, and the last accepted
view stays drawn. Save with recipe version 10, which older editors refuse.

The **Raster** view, Play and the native player draw layers in a World with a
light. **Albedo**, **Normal** and **Roughness** show the blended values. A World
without lights, thumbnails and the software viewport show the baked colour.
Path tracing and ray-traced graphs reject layered terrain. Turn the option off
to use them. Rebuild a custom graph once so its lit shaders can sample layers.
See [the material contract](../architecture/terrain.md#layered-materials-in-world).

#### Lay out landforms

**Landform tool** in the Terrain panel lays ridges, valleys, basins and plateaus
on the source heights. Generated and imported heights stay as they are below the
guides, and rivers, sculpt strokes and lakes are applied on top. Work in the
viewport:

1. Choose **Draw ridge** or **Draw valley** and click the controls of the path.
   Click the last control again to finish. A click on another path's control
   branches from it, and the two then move together.
2. Choose **Draw basin** or **Draw plateau** and click around the area. Click the
   first control again to close it.
3. Choose **Drag controls** to move a control. The outline follows the pointer and
   the ground updates on release. **Insert control** adds one to the selected
   guide, or extends a path past its end.
4. Choose **Lock height** and click beside the selected guide to protect a place
   such as a saddle. The lock starts at the relief it has there.
5. Choose **Inspect section** and click the terrain. The panel names the guide and
   lock that shape that point and draws a cross-section across the guide: the
   source, the ground with the guides, and the final surface. The section updates
   after every edit until the panel closes.

Select a guide in the list to set its width, relief in metres, falloff, variation
and seed. Select one of its controls or locks to type its position, or a lock's
radius and relief. Every field and button has the same undo and save behaviour as
the viewport tools, and none of them needs the Properties panel.

If guides contradict each other, for example a ridge that crosses a valley, the
panel names both, selects the guide to change and keeps the last accepted ground.
A button under the message offers the repair, such as **Lock a pass in Ridge 1…**,
and asks before it edits the draft.

After each edit the panel reports the changed samples, their extent and how long
the preview took. **Apply Source Changes** keeps the draft as one undoable edit in
recipe version 9; **Cancel** drops it. A terrain made smaller asks before it
removes guides that no longer fit. The [World Map](#plan-a-world-on-the-map) draws the applied
guides with the terrain's footprint.

A lake needs a hollow, so a basin is a good place for one. See
[author rivers and lakes](#author-rivers-and-lakes) and the
[combination rules and conflicts](../modules/content/terrain.md#landform-guides).

#### Carve rivers

**Carve rivers** routes water downhill across the whole terrain and cuts a
channel wherever enough ground drains to one point. **River sources** is that
share of the terrain's area; smaller values carve more and shorter streams.
Channels deepen and widen downstream, and water fills each channel below its
banks. Rivers are carved into the generated or imported base before sculpt
strokes, so a stroke can still fill or deepen a channel. Water is presentation
of the terrain: clicks pass through it to the terrain, and it adds no walking
collision. Carving depends on the sample grid, so changing **Samples per side**
moves the channels. The fields, routing and carving are described in
[terrain fields, drainage, rivers and material rules](../modules/content/terrain.md).

#### Author rivers and lakes

Turn on **Carve rivers**, then **Edit lakes and outlets** to decide
where water goes. This solves the rivers after the sculpt strokes, so a stroke
moves them. With the setting off, terrain keeps the original carve and its exact
result. Placement works in the viewport and stops after one constraint:

1. **Place outlet**: click near the border where water leaves. Water then leaves
   only at outlets. Without one it leaves across the whole border.
2. **Place lake**: click a hollow. Set **Water level** in terrain-local metres.
3. **Place crossing**: click both landings, one on each side of a river. Their
   ground stays uncut out to **Landing radius**.

Select an entry in the list to edit its numbers or remove it. **Bank clearance**
sets how far from water the generated exclusion mask reaches. **Cut limit** is
the deepest channel allowed below the sculpted ground. The viewport outlines the
river paths, shores, outlets and landings while the panel is open.

If a constraint cannot hold, for example a lake above its basin's rim, the panel
names it and the viewport keeps the last accepted water. Where one change
resolves the conflict, a button under the message offers it, such as **Lower
lake 1 to 4.25 m…**, and asks before editing the draft. A stroke that would
break a constraint is refused in the same way; change the constraint first.
**Apply Source Changes** keeps everything as one undoable edit in recipe version
7. Reducing the terrain's size, or turning the setting off, asks before it
removes constraints.

Rivers, lakes and shores follow the sample grid, so changing **Samples per
side** changes them. Steep terrain with many rivers can need deep cuts; raise
**River sources** first. The solve is described in
[rivers, lakes and shores](../modules/content/terrain.md#rivers-lakes-and-shores).

#### Plan roads and trails

Turn on **Plan roads and trails** in the Terrain panel to connect named places.
Planning draws lines over the terrain and saves them with it. It never changes
the ground, and nothing is built.

1. **Place anchor**: click dry ground for each place that routes must reach,
   and give it a **Name**. **Protect area** keeps routes out of a circle.
2. Choose **Road** or **Trail** under **New routes**, then **Propose network**.
   The Editor adds junctions and routes that connect every anchor. **Add route**
   connects two places yourself; click near each of them.
3. Select a route to read its length, climb, cut, fill, crossing cost and
   switchbacks, and the rule that keeps it off the straight line. With nothing
   selected, the report describes the whole network.

Solid lines are accepted routes. A crossing has two rails with a tie at each
end. A refused route is dashed. Selecting a route also outlines its width. Every
crossing is an **unverified** proposal: the report says how many parts the
network has without its crossings, and only a crossing that is built and tested
connects them in the game.

![A terrain with a ridge and two rivers in the World viewport. A dashed line crosses it from west to east, and a solid line joins two places on the east side](../assets/terrain/routes-refused.png)

*Roads may not cross water here, so the road to the far bank is refused.*

![The same terrain with bridges allowed. One solid route crosses both rivers between double rails and ends at a junction that serves both eastern places](../assets/terrain/routes-bridged.png)

*With bridges allowed, one network connects all three places over two unverified
crossings.*

To change part of a network:

- Select a junction and turn on **Keep when proposing** to lock it in place. A
  junction that you place or move is kept already.
- Select a route and use **Add waypoint** to bend it through a clicked point.
  The route becomes a curve through its waypoints and is always kept. Other
  routes keep their lines and numbers.
- Use **Propose network** again to replace only the parts that are not kept.

A curve that breaks a rule stays visible as a dashed line, with each broken rule
and its limit. When no route exists, the report lists the single changes that
would admit one, with the shortest resulting route first. **Change a rule…** offers the same changes, such as **Allow
22.4 % grades on roads…**, and asks before it edits the draft. If the search
reaches its limit, the report says that a route may still exist.

**Edit road and trail rules** shows the width, grade, bend radius, cut or fill
limit, water policy and costs of each class. The fields are described in
[route classes](../modules/content/terrain.md#route-classes).

**Apply Source Changes** keeps everything as one undoable edit in recipe version
8. Reducing the terrain's size, or turning planning off, asks before it removes
places and routes. Routes follow the terrain's samples and its current ground
and water, so a later sculpt stroke or river can move them.

#### Lay out a settlement

Select an anchor under **Plan roads and trails** and enable **Plan settlement
at this gate**. Start on dry, nearly level ground. Connect the anchor to
another place with **Add route** or **Propose network**. The gate must have a
solved route and its snapped endpoint must lie on the street. Planning leaves
the ground unchanged. A proposed bridge still needs construction and physical
verification.

- **Centre X** and **Centre Z** position the rectangular boundary and its
  east–west street. The anchor's own **X** and **Z** move just the gate.
  **Block pairs** adds 12 m at each end per pair, with a 12 m deep district
  on either side. **Street half-width** reserves 2–8 m on each side of the
  centre line. Moving the boundary or changing the width moves its local lots.
- Choose **Cottage**, **Terrace**, **Farm**, **Green** or **Vacant** for
  each district. Cottages have pitched roofs and a 6 m frontage on the
  building. Terraces have flat roofs and an 8 m frontage. Parallel rows mark
  fields and an inset square marks public space. The first north-west lot
  starts as a public green.
- **Target homes** fills available residential lots from the centre outward.
  Select a **Parcel** to trace access from the gate. Its address combines the
  anchor ID, quadrant and distance along the street. **NE 1** is the first lot
  north of the street and east of the centre. **Pin use** reserves a particular
  use before filling demand, even when the housing target falls. Choose
  **Automatic** to release the pin.
- An X marks a refused parcel. Select it to see the reason in the viewport.
  Move overlapping boundaries apart, move a disconnected gate onto the street
  or fix the route. Extend the boundary to recover an outlying pin. Change
  district use or add a block pair for unfilled housing demand.

![The World viewport shows two settlements joined by one route. Farms and a protected landmark occupy the south side of the western street.](../assets/terrain/settlements.png)

*The Mill on the left has cottages, three farm plots and a protected circle.
The Port on the right has five terrace homes. Both reserve a public green.*

Every lot has 12 m of frontage. The planner checks the whole street and
each lot against the terrain triangles (maximum 20% grade), protected
circles, reserved banks and crossings. It keeps a 2 m buffer around cells
with wet corners and reserves the width of every solved route. Checks are
conservative on coarse grids. Houses leave at least 2 m on each side, a
2 m front yard and a 4 m rear yard. The modular planner checks a 2 m wide
entrance lane through the front room to the rear room and places window
bays around the opening. The wireframes are proposals. They do not add
collision, navigation, buildings or graded roads to the exported World.

![Two lines lead from the street to a cottage entrance. Four window bays flank the opening.](../assets/terrain/settlement-street.png)

*Mill NE 1 seen from 1.7 m above the street. Follow the two edges of the
reserved lane through the doorway.*

Use **Apply Source Changes** to save the settings with the anchor as one
undoable edit. Reopening the terrain rebuilds the plan. Removing an anchor
also removes its settlement.

**Show cooked pages** inspects the terrain as a game reads it. The Editor cooks
the ready view's final heights, after rivers and sculpt strokes, into a
versioned revision of height pages. It then reads every page back from its own
bytes and draws the page borders over the terrain at the decoded heights. The
panel names the revision, page grid, height step, largest difference from the
source heights and number of height pages rebuilt and reused. On the same grid
and codec, the Editor recooks the rectangle containing the changed samples
and all pages whose halos touch it. Paint alone reuses the entire height
revision. The viewport still prepares the full mesh and baked colour image. A terrain with up to 64 samples per side
uses at most four pages per axis. The revision is for inspection only; the World
keeps its recipe. The cooked format needs square cells. When **Width** and
**Depth** divide into cells of different sizes, the panel names the **Depth**
that matches. See
[inspect and read a cooked revision](../modules/content/terrain.md#inspect-and-read-a-cooked-revision).

The editor extracts a single indexed mesh of at most 64 samples per side,
including after reopening the World. The terrain uses the current viewport
shading and authored lights. In an unlit World, the default raster graph
shows the terrain's surface colour without adding mesh lights.
[Explore as Player](#explore-from-a-first-person-player) uses the applied terrain
mesh for walking collision when the Terrain entity has **Static Collider**.
Tiling material textures, erosion and streaming are
future work. See the
[viewport authoring design](../architecture/terrain.md#terrain-authoring-in-the-world-viewport)
for delivery boundaries.

The geometry and default schema ship inside the editor, so this workflow needs
no model import or project asset files. Imported scenes and these objects can
share a default World. Project-owned schemas keep their existing component and
asset contracts: the bundled creation commands are disabled for those Worlds;
use **Add Entity** and the project's components instead. Existing default Worlds
with empty entities remain readable without conversion.


Native World viewports use the [project render graph](render-graph-authoring.md#start-customizing-the-renderer).
With [World bindings](render-graph-authoring.md#choose-a-bound-viewport-graph), the toolbar lists the
graphs and configurations available to this World. Opening a shader or restoring a
source tab leaves that choice in place. Without bindings the Editor discovers the
project graph and uses the engine default when the project has none. The **Stats** toggle shows live update FPS, CPU/GPU time and readback
latency; see the [graph viewport measurement definitions](render-graph-authoring.md#start-customizing-the-renderer). The current static graph profile does not provide the former Lit material
preview; its input and presentation limits are documented with that workflow.

The viewport toolbar reads left to right in priority order: the configuration
and output choice, size and view (projection, axis views, field of view and
screenshot), then editing (object tool, **Edit Terrain…**, **Frame all**), the **Rendering ▾** menu, **Stats**,
**Reference…** and finally navigation help. For unbound projects the configuration menu appears only
when the graph defines more than one configuration. When the viewport is too
narrow, commands from the right end move into the **»** overflow menu whole,
rather than being squeezed until their text is cut off.

**Rendering ▾** gathers the renderer settings that used to be a run of switches
on the row: **Exposure** (a submenu with the exposure mode, compensation and
reset) and **Work Light**, then **Trial features** (**Screen-space GI (trial)**,
**DDGI (trial)**, **Glass refraction (trial)**), then **Force raster**. Each keeps its
own tick, tooltip and saved state; hovering **Rendering** lists the switches
that are on. The four-corner icon is **Frame all**; maximizing the viewport is
View → Focus Viewport (Shift+Alt+Enter).
The Rendering menu and the overflow menu have one column for state, one for icons and one for text, drawn by the
editor itself on every platform: each switch (**Work Light**, the trials, **Force raster**, **Stats**, **Live
shaders**) shows an empty box when off and a filled, ticked box when on, always the same state as the viewport, and
every label starts at the same edge whether or not its item has an icon. Hovering an item shows its tooltip.
**Glass refraction (trial)** bends light through smooth clear glass in **Final output**; off draws glass as opaque.

Turn on **Rendering → Work Light** to illuminate nearby surfaces while navigating or editing in a dark area. Its soft spotlight
follows the editor camera and starts off each editor session. It is available on **Final output** with the default
raster graph. Use **Rendering → Force raster** to switch to that graph if a project graph is active. The spotlight has a 12 m range
and casts no shadows. The toggle lives in the viewport session, so it never edits the World or changes lighting
diagnostics, Play mode or reference renders.

On macOS the Editor declares its windows as sRGB, and the system converts them for the display. A colour looks the
same in the viewport, a colour swatch and the built game, including on a wide-gamut (P3) display. Earlier Editors
showed colours there more saturated than the game did; stored values and exported images have not changed.

### Rendering layouts

**View → Rendering Layout** arranges the graph canvas, Code and World for a
rendering task. Each layout uses the tools that exist today; richer controls
join a layout as their owning features land.

| Layout | Documents | Tool windows |
| --- | --- | --- |
| **Material Authoring** | World | Shows Properties and World Lists |
| **Shader Development** | Code beside World | Hides Properties, Live Inspector and World Lists |
| **Pipeline Development** | Graph above Code, beside World | Hides Properties, Live Inspector and World Lists |
| **Graph Composition** | Graph beside World | Hides Properties, Live Inspector and World Lists |
| **Graphics Debugging** | Graph beside World | Also shows Render Preview |
| **Performance Analysis** | Graph beside World | Also shows Profiling and Timing |

- **First entry.** The first **View → Rendering Workspace** in a project
  suggests a layout: Performance Analysis from Profiling or Timing, Graphics
  Debugging from Render Preview, Shader Development from a package shader,
  Material Authoring from a World material being edited (the Material section
  of Properties or a Material document), otherwise Pipeline Development. A
  selected entity alone suggests Pipeline Development. The status bar names the suggestion. Choosing a layout from the
  menu makes it the project's choice; the project remembers it and the splits
  you drag, separately for each layout.
- **Navigation never switches layouts.** Following a canvas selection,
  **Back**, Shader Explorer and Error List rows change what a pane shows, not
  the arrangement. A layout change never saves, builds, closes a document,
  changes the current graph or World, moves the camera or releases a pin.
  Documents a layout leaves out stay open as background tabs beside World.
- **Save Layout As...** names the current arrangement, with its tool windows,
  for every project (up to 16 layouts, names up to 64 characters). Saving over
  an existing name asks first. Saved layouts appear under the presets;
  **Delete Saved Layout** asks before removing one, with Cancel the default.
- **Restore Preset Layout** returns the chosen layout to its original splits.
  **Previous Layout** returns to the arrangement before the last change, and
  again to come back.
- **Focus Pane** (Ctrl+Alt+Enter; Command+Option+Return on macOS) enlarges
  the active pane within the document area. Run it again, or open a document in
  a hidden pane, to restore the splits, scroll positions and keyboard focus.
  The enlarged pane is not saved: closing the editor saves the split it returns
  to. Focus Viewport still hides every tool window.
- **Float Document** and **Dock Document** (also in the **Window** menu and the
  tab context menu) move the active document into its own window and back.
  Closing a floating window docks its documents; nothing closes. The shell's
  shortcuts (Save, Undo, Close Document and the rest) work in a floating
  window. The live World stays in the main window, where its viewport keeps
  its render device; its float command explains why it is unavailable.
- **Displays and window size.** When a display is disconnected, floating
  documents, floating tool windows and the main window move onto a remaining
  display, and a saved floating window whose display is gone opens on the
  primary display. A layout chosen in a window narrower than 1280 px also hides
  Live Inspector, Project Explorer, Content, Shader Explorer, Algorithm Library
  and Shader Usages unless the layout shows them. Panes keep at least 360 × 240 px: a short
  window puts Graph and Code in one tab group beside World, a narrow one stacks
  them above World, and a tiny one shares one group. The status bar says which.
  A tool window you floated stays where you put it.
- **Text composition.** While an input method is composing text (preedit), a
  layout change waits; it follows as soon as the text is committed, so no
  composed text is lost.
- **Recovery.** A saved arrangement whose view is missing (for example a
  document that is not open in this project) shows the rest and names what was
  skipped. An arrangement that fails validation (too many groups, too deep,
  a view twice, a ratio that is not a positive fraction, a window outside any
  possible display) leaves the current arrangement unchanged and falls back to
  the layout's original splits. An unreadable `rendering-layouts.json` or
  project layout choice is reported in the status bar and the presets still
  work; the unreadable file is left as it was until the next **Save Layout As**.
- **Browser editor.** The browser editor has no floating windows: Float
  Document is disabled and a saved floating window opens docked, with a note.
  Graph layouts say that the browser editor cannot build previews or record GPU
  captures.

### Apertures

An aperture is an opaque flat screen with a centred slit whose sizes are entity
fields. Choose **Add World Preset → Aperture Slit** to create a 1 m screen at the
origin with a 0.5 m slit and a 5 cm opening, or import a
[scene source aperture](../architecture/scene-source-format.md#aperture), such as the
screen of `tests/scenes/diffraction/single-slit.luscene.json`.

Select the entity and edit the **Aperture** component in Properties, then **Apply
Changes**:

- **Opening** is the slit width across local X, in metres; zero closes the slit. It
  must be less than **Screen width**.
- **Slit length** runs along local Y, at most **Screen height**.
- **Screen width** and **Screen height** size the screen around the slit.
- **Colour** (Reflectance R, G and B) is the screen's linear Lambertian reflectance;
  the default black absorbs all light, like the ideal knife-edge screen of diffraction
  work.

The screen lies in the entity's local XY plane and faces +Z, so use Transform to place
and turn it. The editor rebuilds the screen from these fields whenever it extracts the
World, so the viewport and the ray templates show each applied opening, and **Undo**
restores the previous one. An edit that cannot form a screen, such as an opening as
wide as the screen, is refused in Properties with the field to change. An aperture
draws its own screen, so it cannot share an entity with Renderable, Terrain or
imported geometry. Like the other presets, apertures need a default World.

### Place analytic surfaces

An analytic surface is an exact sphere, an unbounded plane, a half-plane or a
[planar mask](#place-a-planar-mask) without a mesh. It is drawn only by a render graph that declares the
[`Analytic` query provider](render-graph-authoring.md#trace-analytic-spheres-and-planes).
The built-in Raster view and raster graphs omit it.

1. Choose **Add World Preset → Analytic Sphere**, **Analytic Plane** or **Analytic
   Half-Plane**. The sphere has a radius of 0.5 m and rests on the origin. The plane
   is a floor through the origin. The half-plane stands upright: it covers positive
   X, and its vertical edge passes through the origin.
2. Move, turn or scale it with the viewport handles or Transform. A sphere's scale is
   its radius; three different scales give an ellipsoid. A plane is unbounded, so its
   scale changes only its outline and texture coordinates. A half-plane's edge is its
   local Y axis, and has no ends at any scale.
3. Edit **Red**, **Green**, **Blue**, **Metallic** and **Roughness** in the
   **Analytic Surface** component, then **Apply Changes**. Clear **Enabled** to leave
   the surface out of rendering.

The selected surface always has an outline: three circles for a sphere, and for a
plane a square of one scale unit to each side with a line along its front normal. A
half-plane shows the covered half of that square and a longer line for its edge.
**Frame Selected** frames that square for a plane or half-plane.

While the viewport shows a graph with the provider, click a surface to select the
nearest one under the pointer. A label at the clicked point shows the distance from the camera, the
front normal and the source identity, for example
`6.250 m · normal (0.000, 0.000, 1.000) · source 00c1…`. The source identity
belongs to the entity, so it stays the same after you save and reopen the World.
The label goes away when you edit the World or select something else. In a view that
does not draw analytic surfaces, clicks pass through them to the mesh behind.

An Analytic Surface needs its own entity, without Renderable, Terrain, Aperture,
Absorbing Medium or imported geometry. A World holds at most 256 of them. They do not
collide in Play.

### Place a planar mask

A planar mask is a thin opaque screen with one or two openings, such as a knife edge,
a slit or a double slit.

1. Choose **Add World Preset → Analytic Planar Mask**. It stands upright at the origin
   with a vertical 50 mm slit.
2. In **Analytic Surface**, set the ends of the opening along the mask's X, in metres at
   scale 1. For a double slit set **Mask openings** to 2 and enter both openings from
   −X to +X. The screen between them stays opaque.

   | Mask | Mask openings | Opening 1 begin, end | Opening 2 begin, end |
   | --- | --- | --- | --- |
   | Single slit, 50 mm | 1 | −0.025, 0.025 | not used |
   | Double slit, 40 mm openings 200 mm apart | 2 | −0.12, −0.08 | 0.08, 0.12 |

3. For a knife edge set **Mask openings** to 1 and turn on **Open toward −X** or **Open
   toward +X**. The opening then has no end on that side, and its field there is not used.
4. Move or turn the mask with Transform. X scale multiplies the positions and widths.

The outline of a selected mask shows a long line for each boundary and the edges of the
opaque strips. Openings must be in order with an opaque strip between them. Properties
refuses other values and names the opening, its numbers and the field to change. Turn
**Enabled** off to pass through such a state while editing.

[Virtual detectors](#measure-a-field-on-a-virtual-detector) measure the light behind a
mask. This plot shows the CPU reference of the double slit in the table, one metre
behind the mask, with a point light half a metre in front:

![Relative power behind a double slit: two fringed peaks where the light is directly visible, weak fringes in the shaded centre](../assets/editor/planar-mask-double-slit.png)

[Read a planar mask in a graph](render-graph-authoring.md#read-a-planar-mask-in-a-graph)
lists the conventions, shader functions and where masks are available. Existing Worlds
open unchanged. Changing an Analytic Surface's **Shape** to **Planar Mask** starts from
the 50 mm slit. A project with its own `render.preview.json` reads masks after you add
the mask fields of the default file; until then a World with a mask names that file.

#### Edit strips in the viewport

1. In a default World, add **Analytic Plane**. This preset starts as a
   floor. Set Transform rotation X to 0°, apply it and look from the front
   to work across X. In **Analytic Surface**, choose **Subtract infinite
   strip** for a 50 mm opening or **Create opaque strip** for material
   between the two edges. Both commands also work on **Analytic Planar
   Mask**. Its direct interval fields stay in the file while the new
   construction takes over.
2. In **Edit operands**, drag the white diamond to move the centre.
   The two amber squares control the first copy's edges. **Symmetric
   resize** holds the centre fixed. **Independent edges** holds the opposite
   edge fixed. **Draw strip width** lets you drag between two points on
   the plane to replace the width and centre together. Release to commit
   once or press Escape to cancel. With the viewport focused, Left and
   Right move the centre by 1 mm. Up and Down move the upper edge by 1 mm.
3. Enter **40** in **Width (mm)** and press Enter or **Apply strip edit**.
   Select the strip and choose **Linear array**. The two centred cuts have
   **Spacing (mm)** 200 and a 160 mm opaque gap. Drag the accent square on
   the last copy to change spacing. Set **Count** to 3 and apply for six
   boundaries. Clear **Centred** to start at the original centre and step
   toward +U. **Frame (°)** rotates all the strips together about local Z.
   Choose **Root transform** to use the ordinary World gizmos.
4. Choose **Inspect boundaries**. The arrows point into opaque material.
   Pick a line to read its local coordinate, generating nodes, copy
   (numbered from 1) and original edge. Click between the two sides of an
   opaque strip to highlight both. Click repeatedly to cycle coincident
   projections edge-on, or select a line in the boundary list. If the
   topology changes, rebind an unresolved selection there. Guide ends are
   drawing aids. Only the evaluated result participates in ray queries.
   Raster views show the selection guides even when the graph omits
   analytic surfaces.
5. Select a node by its saved ID. **Disable** bypasses a modifier and
   **Enable** restores it. Disabling the difference restores an opaque
   plane. Disabling the surface removes the entire result from the scene.
   **Duplicate** makes an independent strip or array and joins it by
   union. **Move up** and **Move down** exchange strip inputs or adjacent
   modifiers. **Remove…** shows a confirmation. Undo and redo apply to
   each accepted edit. Save World and reopen it to keep editing.

In this example, dragging the upper edge changed the symmetric width
from 40 to 50 mm. Dragging the spacing handle reduced the centre spacing
from 200 to 180 mm.

![Two slits with the lower and upper width handles, centre and spacing handle labelled](../assets/editor/strip-handles.png)

Undo both drags, then set a count of 3 and a spacing of 180 mm. Each
40 mm opening now leaves a 140 mm opaque gap to its neighbour. The
selected upper edge of copy 2 lies at +20 mm. Its arrow points right
into the highlighted gap.

![Six evaluated boundaries and arrows pointing into the opaque regions, with the source of the selected edge](../assets/editor/strip-boundaries.png)

A rejected edit keeps the accepted revision. In **Strict slits**, increase
spacing above width or reduce width below spacing and apply again. Clear
**Strict slits** to merge touching cuts. A separate rotation would break
parallelism. Confirm **Rotate all and apply** to commit the common angle
and dimensions in one undoable edit, or cancel. Use finite values and
reduce the array count when the message names an exceeded budget.

#### Save a planar construction

The [strip tools](#edit-strips-in-the-viewport) store a `construction`
member in `components.analyticSurface`, with `shape` set to `planarMask`.
This example cuts the double slit in the table above.

```json
{
  "construction": {
    "version": 2,
    "angleDegrees": 0,
    "strictSlits": true,
    "root": 40,
    "nodes": [
      {"id": 20, "operation": "strip", "centreU": 0, "width": 0.04},
      {"id": 10, "operation": "plane"},
      {"id": 30, "operation": "linearArray", "first": 20, "enabled": true,
       "count": 2, "pitch": 0.2, "centred": true},
      {"id": 40, "operation": "difference", "first": 10, "second": 30, "enabled": true}
    ]
  }
}
```

The screen lies at local Z = 0 and faces +Z. Version 2 rotates U (local X)
and the infinite edges (local Y) by `angleDegrees` before applying Transform.
Dimensions are local metres before scaling. Moving or
rotating the entity reuses the local mask. The inspector hides the preset's
intervals while the construction supplies the shape. Remove `construction` to
use those intervals again. Older Worlds need no changes.

Version 1 has no angle and keeps the single-mask limit. Editing the
construction in Properties upgrades it to version 2. Both preserve node order. Give each node a unique positive signed 32-bit
`id`. Set `root` to the result ID. Operands refer to earlier IDs, independent
of their positions in the list. Each row requires exactly the fields below
in addition to `id` and `operation`.

| Operation | Fields and meaning |
| --- | --- |
| `plane` | None. Covers the whole plane |
| `strip` | `centreU` and positive `width` |
| `halfPlane` | `centreU` and `side` (`negative` or `positive`) select the occupied side |
| `union`, `intersection`, `difference` | `first`, `second`, `enabled`. Difference subtracts the second from the first |
| `linearArray` | `first`, `enabled`, positive integer `count`, centre spacing `pitch` and `centred`. Use positive spacing for multiple copies. Centre the copies on the original or start there and step toward +X |

Set `enabled` to false to pass through the first operand. With `strictSlits`
true, subtract separated strips from a plane. A pitch equal to the width
leaves no opaque gap. Increase it or set `strictSlits` to false to allow
touching cuts to merge. For a [screen assembled from opaque pieces](../architecture/scene-source-format.md#equivalent-slit-constructions),
use false and join the pieces with `union`.

The World allows 256 nodes, 32 levels, 4,096 expanded node visits and 4 MiB
for evaluation scratch and result arrays per construction. The [mask provider](render-graph-authoring.md#read-a-planar-mask-in-a-graph)
holds up to two openings in one record. Version 2 packs larger results as
one record per disjoint opaque interval. Three separated cuts use four
records. The World shares a budget of 256 analytic surfaces, so a screen
on its own can have up to 255 separated slits. Graphs and measurements
can impose smaller budgets.
Even a disabled surface must have a valid construction. A rejected edit or
reload leaves the accepted World and its mask intact.

To send the remaining edges to a shader,
[enumerate the boundaries of the screen](render-graph-authoring.md#enumerate-the-boundaries-of-a-screen)
in World Data.

#### Cut a rectangle in a screen

1. Add **Analytic Plane**, set Transform rotation X to 0°, apply and face it
   from the front. In **Analytic Surface**, choose **Cut rectangle in plane**
   or **Cut rectangle in finite plate**. Both start with a centred 100 × 60 mm
   opening. The plate measures 200 × 140 mm.
2. In **Edit operands**, select rectangle #2. Drag the centre or any of the
   four sides. **Symmetric resize** holds the centre fixed. **Independent edges**
   leaves the opposite side fixed. Release to commit one change or press
   Escape to cancel. Arrow keys move by 1 mm in the screen frame. Shift with
   Left or Right changes width by 1 mm. Shift with Down or Up changes height.
3. Set **Centre U**, **Centre V**, **Width** and **Height** in millimetres.
   **Rectangle (°)** turns the selected operand about its centre. **Frame (°)**
   turns the construction about local Z. Press Enter or **Apply rectangle edit**.
   Choose **Root transform** to move the supporting plane in the World.
4. Switch to **Inspect boundaries**. Arrows follow each loop with material
   on the right. Pick a side or a corner to select its source. The middle
   entry in a side label names its operand and side, flanked by the previous
   and next sides. A corner names its incoming and outgoing sides. Coincident
   contributors share one label. The boundary list also reaches features
   that overlap in the view.
5. **Duplicate** combines the selected rectangle and its copy by union.
   For example, on the infinite screen set the second cutter to 40 × 20 mm
   at (50, 0) mm. The right side of the original hole splits and the opening
   now has eight sides. If cuts touch at a single corner, separate them or
   move one farther into the other and apply again. A refused edit keeps the
   last accepted geometry and history.

In these front views, I1–I4 label the four unique corners of the opening.
O1–O4 label the plate corners. From each corner follow the arrow to the
next one, wrapping from 4 to 1. The opening runs counterclockwise and
the plate clockwise. The labels annotate the Editor's boundary overlay.
They show the geometry independently of lighting or diffraction.

![Centred 100 × 60 mm opening in a 200 × 140 mm plate with four inner and four outer sides](../assets/editor/screen-plate-before.png)

Set the cutter centre to (12, −6) mm and its size to 80 × 50 mm. Turn the
cutter 24° in its local frame and the frame −10° in the World. The opening
now sits at 14° to World X. The outer sides follow only the frame.

![Offset opening rotated within a clockwise-turned plate, with arrows and eight distinct corners](../assets/editor/screen-plate-after.png)

The World stores the construction as version 3 with `strictSlits` false.
The root, node IDs, backward references, Boolean operations and frame angle
use the version 2 fields. Use `plane` or `rectangle` for leaves. Each
rectangle has `centreU`, `centreV`, positive `width` and `height` in metres
and a local `angleDegrees`. Only the evaluated root reaches the renderer.
At most 32 directed segments may survive, including the plate boundary.
See [visibility probes and clipping controls](../architecture/scene-source-format.md#rectangular-aperture-controls).
To inspect the directed sides and unique corners in a shader, follow the
[saved aperture example](../architecture/rendering-workflows.md#send-a-rectangular-aperture-from-csg-to-lusl).

### Place a voxel grid

1. Save the bytes from [TryCookVoxelGrid](../modules/content/voxel.md) in the
   project, for example in `assets/blocks.luvox`. Keep the file with the project.
2. Choose **Add World Preset → Voxel Grid**. In **Cooked asset**, enter
   `assets/blocks.luvox` and choose **Apply Changes**. An empty path or a cleared
   **Enabled** checkbox leaves the grid out of the view.
3. Use **Transform** to position the corner at cell (0, 0, 0). You can rotate
   the grid and scale each axis independently. Keep all three scales nonzero.
4. Click a visible cell to select its entity and read the cell coordinates,
   enclosing 4³ block, enclosing 16³ chunk, local entry face, palette index and
   camera distance in metres. A nearer mesh or analytic surface can hide a cell.
5. Choose **Edit Voxels…** in the **Voxel Grid** section to add, remove or paint
   single cells or inclusive box regions, undo and redo edits, inspect the cell,
   block, chunk, material and bounds status (none in LUVOX v1), and import a
   `.vox` or `.luvox.json` source into the cooked asset. Each edit rebuilds only
   the touched chunks and their face-adjacent seam neighbors and reports the
   rebuilt chunk count; while a rebuild is pending or fails, the viewport keeps
   the previously published revision, and rejected edits report their cause and
   fix directly in the panel.
6. Save and reopen the World. Saving writes the World and the edited cells
   together. If either write fails, both files keep their previous versions, your
   edits stay open and the message names the file. Fix the cause and save again.

The panel lists the other saved Worlds and entities that use the same asset.
Saving changes the grid for all of them. Choose **Private Copy** to write the
cells to a new asset, such as `blocks-copy.luvox`, and use it for this entity
alone. Undo returns the entity and your open cells to the shared asset; the
copied file stays.

If another Editor or program changed the asset since you opened it, Save writes
nothing and offers **Save Private Copy**, which keeps both versions. **Cancel**
keeps your draft open.

If the Editor stops during a save, opening the World offers **Finish Save**,
which writes the saved World and grid, or **Restore Previous**, which discards
that save. If either file changed in the meantime, **Keep Both Versions** writes
the unfinished save to separate `-unfinished` files. See the
[recovery contract](../architecture/voxel-worlds.md#recovery-contract) for each
case and its limits.

The **Mixed geometry** ray template traces the grid natively and displays base
color plus emission. Surfaces that the World's first directional light does not
reach are darker. See [Trace voxel grids](render-graph-authoring.md#trace-voxel-grids)
for query limits and material behavior. Raster graphs draw the same grid from
its cached chunk meshes (without duplicating geometry in graphs that trace
`VoxelGrids` natively).

To walk on the grid, select its entity, choose **Add Component** →
**Static Collider** and put the First Person Player above a filled cell.
In **Explore as Player**, removing the floor makes the player fall. An
addition overlapping the player or the recovery spawn is rejected. Move
the player or clear the occupied cells before retrying. See
[voxel collision](../modules/content/voxel.md#collide-with-a-voxel-grid)
for limits and measurements.

Save the grid and World before launching **Play** to use the edited surfaces in
the player. Play draws every grid, and the player and other bodies collide with
the cells of a grid that has a **Static Collider**. Play then follows edits to the
cells, and the World uses realtime lighting. See
[Collide with edited cells](../modules/content/voxel.md#collide-with-edited-cells).

### Place a generated human

A generated human is cooked from a folder of face, surface and hair files. You
choose the style and dye of each hair region in Properties.

1. Copy a human's folder into the project. The Ludus sources have one in
   `tests/scenes/characters/neutral-human`.
2. Choose **Add World Preset → Generated Human**, then **Choose Human Folder…**
   in the **Generated Human** section. The first human has the folder's neutral
   face, plain appearance and first styles, without facial hair.
3. Choose a **Face**, an **Appearance** and a **Hairline**. For **Hair**,
   **Brows**, **Lashes** and **Facial hair**, choose a style, or **None**, and a
   dye. Each choice applies immediately and is one undo step.
4. Select the lock beside a region to protect its style and dye. No other choice
   changes a locked region. You can still change it yourself.
5. Save the World. It stores the choices, so keep the human's folder with the
   project.

![The same generated human twice in the World viewport. The bob is dyed black on the left and auburn on the right, with the same strands. A yellow selection outline follows the body on the right.](../assets/editor/generated-human-dye.png)

Some styles grow on the same skin. For example, the bob covers the sideburns
that the full beard needs. The list marks such a style with the part that
blocks it, and choosing it asks first:

![Properties of a generated human with a locked bob, next to the dialog that opens when the full beard is chosen. The dialog says that the full beard grows on the same skin as the locked bob, and offers Use Short beard and Cancel.](../assets/editor/generated-human-hair.png)

#### Compare hairstyles in pictures

Select **Choose Hair from Pictures…** in the **Generated Human** section. A
window shows every style of one hair region on this human, with the same camera
and dye. The pictures appear one after another while you keep working. You can
already choose a style whose picture is not finished.

![The hair picker for a generated human. Three pictures of the same head show no hair, a cropped cut and a bob, which is in use. Below them are the dye list, the closed lock, Reroll Unlocked Hair and the keyboard commands.](../assets/editor/generated-human-pictures.png)

Click a picture to use its style. As in Properties, it applies as one undo step,
and a style that another part blocks asks first. The line under the pictures
explains the marked style. For example, it names the part that was left out to
show a blocked style, or the file to restore if a style cannot be drawn. After
you restore the file, open the region again to draw the picture.

![The Facial hair pictures of a human with a locked bob. The full beard is drawn on the bald head and marked “blocked by Bob”. The line below says that it grows on the same skin as the locked bob and is shown without it.](../assets/editor/generated-human-blocked-picture.png)

You can do everything in the window without a mouse:

| Action | Keyboard | Controller |
| --- | --- | --- |
| Move between styles | Arrow keys | Direction pad or left stick |
| Use the marked style | Return or Space | A (Cross) |
| Previous or next region | Page Up, Page Down | LB, RB (L1, R1) |
| Previous or next dye | Shift+D, D | LT, RT (L2, R2) |
| Lock or unlock the region | L | Y (Triangle) |
| Reroll unlocked hair | R | X (Square) |
| Undo, redo | The Editor's shortcuts | View, Menu (Create, Options) |
| Close, or cancel a question | Escape | B (Circle) |

The keys work while the pictures have the keyboard focus. A controller works
while the window or its question is in front. With several controllers, the one
you pressed last is in use. Buttons count by position, so the labels on your
controller may differ. For example, Nintendo controllers print B on the button
that the table calls A.

| Editor | Controllers | Limits |
| --- | --- | --- |
| macOS | Those that macOS supports as game controllers | — |
| Windows | Xbox controllers, and others that support XInput | PlayStation and Nintendo controllers have no XInput support of their own, so the Editor does not see them. |
| Linux | Those whose driver follows the kernel's [gamepad layout](https://docs.kernel.org/input/gamepad.html), including Xbox and PlayStation controllers | Your account needs read access to the controller below `/dev/input`. systemd gives it to the person logged in at the computer. A controller without a driver of its own may have buttons in other places. |
| Browser | Those that the browser reports with its [standard layout](https://www.w3.org/TR/gamepad/#remapping) | Press any button once after opening the window, because a browser hides controllers until then. If the Editor is embedded in another page, that page must allow the `gamepad` permission. |

On Windows and Linux, a controller that you connect while the window is open
starts working within about two seconds. If the line of commands below the
pictures still names keys, the Editor has not found a controller. The keyboard
does everything the controller does.

These readers are tested with scripted readings. They have not been tried with a
physical controller yet.

#### Reroll hair

Select **Reroll Unlocked Hair** in Properties or in the picker. The Editor draws
a style for every region that has one and no lock, and one dye for all of them.
Locked regions, regions set to **None** and the hairline stay as they are.
The result always fits together and is one undo step.

Rerolls are repeatable. Undo a reroll and select the button again to get the
same result. Select it once more for the next one. If no other combination fits,
or everything is locked, nothing changes and the message says what to unlock.

#### Solve problems with a generated human

If the human cannot be cooked, the view keeps the last one and Properties names
the cause, such as a missing file. Play leaves generated humans out. See
[Choose hair in World](../architecture/human-character-generation.md#choose-hair-in-world)
for what is stored and which rules decide a conflict.

### Place a distance field

A distance field is a rounded box without a mesh. Rays find its surface by
marching a signed distance within a limited number of steps.

1. Choose **Add World Preset → Distance Field**. The new box is 1.2 m wide,
   including its rounding, and rests on the origin.
2. Move, turn or scale it with the viewport handles or Transform. The three scales
   may differ.
3. Edit the half sizes, **Rounding**, colour, **Metallic** and **Roughness** in the
   **Distance Field** component, then choose **Apply Changes**. Set all three half
   sizes to 0 for a ball.
4. Use the **Mixed geometry** ray template for the viewport.
5. Click the object. The label shows the distance from the camera, the front
   normal, the steps the march took and the source identity. The identity stays
   the same when you move the object or save and reopen the World.

If the label says **March unfinished**, the ray used up its steps before it
reached the surface. Raise **Maximum steps**. If it says that there is no normal,
the object is too thin at that point. Raise **Rounding** or a half size.

**Exclude from diffraction** is on for a new object. It states that the object
supplies no diffracting edges, because no edge model for distance fields exists.
Turn it off and choose **Show Render Participation** on the object. The Boundary
row then reads **Unsupported** and names the missing model. The object still casts
shadows. For the Blocker row to read **Covered** instead of **Unknown**, right-click
the graph's Scene node, choose **Scene Domains → Declare Used Roles**, and build.

A Distance Field needs its own entity, without Renderable, Terrain, Aperture,
Absorbing Medium, Voxel Grid, Analytic Surface or imported geometry. A World holds
at most 64 of them. The built-in Raster view and Play omit them, and they do not
collide. See
[Trace bounded distance fields](render-graph-authoring.md#trace-bounded-distance-fields)
for the convergence and failure rules.

### Absorbing media

An absorbing medium is an invisible box of homogeneous absorber, such as tinted
water or ink, that RT1 reference captures attenuate light through. Choose **Add
World Preset → Absorbing Medium** to create a 1 m box at the origin. Select the
entity and edit the **Absorbing Medium** component in Properties, then **Apply
Changes**:

- **Width**, **Height** and **Depth** (m) size the box along its local X, Y and Z
  axes. The box is centred on the entity, and its Transform moves, turns and
  scales it.
- **Absorption R**, **G** and **B** (1/m) are the linear Rec. 709 absorption
  coefficient σ<sub>a</sub> of each channel, from 0 to 10000 per metre. Light
  crossing a length *d* inside keeps exp(−σ<sub>a</sub> *d*) of the channel; 0 is
  vacuum. The defaults, 0.5, 1 and 2, match the
  [installed-SDK sample's medium](../examples/reference-scene.md#absorbing-medium-capture).

Below the fields, Properties shows each channel's **attenuation distance**,
1/σ<sub>a</sub>: the length over which the channel falls to 1/e (37%). A zero
coefficient reads **vacuum (no attenuation)**. It also shows how much of each
channel crosses the box's shortest side after the Transform scale. Compare the
distance with the size of the box: a box much shorter than the distance barely
tints, and one much longer is nearly opaque in that channel. The readout follows
the fields as you type, before **Apply Changes**. This follows the extinction
distance control described for Hyperion by Fong, Wrenninge, Kulla and Habel in
§7.5 of [Production Volume Rendering](https://doi.org/10.1145/3084873.3084907).

Properties refuses an edit that RT1 cannot transport and names the field to
change. That includes a coefficient outside 0 to 10000, a size that is not
positive, and a box that reaches more than 1,000,000 m from the origin. A World
holds one medium, because RT1 transports one medium per capture and does not
support overlapping or nested media. A second Absorbing Medium preset, a
duplicate of the medium, and Renderable, Terrain or Aperture components on its
entity are refused with the repair. Undo, Redo, Save and reopening restore the same
box and coefficients. **Delete** removes the medium.

The raster viewport and render graphs do not draw the medium, so ordinary
navigation is unchanged. Select the entity to see the box as an outline, and use
the Move, Rotate and Scale tools on it like any other entity. To see the medium,
open **Reference…** and capture with **CPU oracle** or **GPU compute**. A World
with a medium disables **Native ray queries**, whose tooltip explains why, and
moves a native selection to GPU compute, or to the CPU oracle without compute. The
status line notes that a render graph or raster comparison image ignores the
medium. See [Reference capture of the viewport](#reference-capture-of-the-viewport)
and the
[homogeneous absorbing medium reference](../architecture/renderer-systems.md#homogeneous-absorbing-medium-reference).
A capture freezes the medium with the rest of the scene, and the next capture
includes an applied edit. Importing a scene source with a
[`medium_interface` material](../architecture/scene-source-format.md#medium-interface)
is not supported yet: the import names the material, and the medium can be added
with this preset instead.

## Recording CPU and GPU profiling

For a scene-to-package performance check, see
[Check a GPU budget on target hardware](runtime-profiling.md#check-a-gpu-budget-on-target-hardware).
For hardware occupancy and barrier analysis on Radeon, see
[external Radeon GPU profiling](../architecture/graphics-debugging.md#external-radeon-gpu-profiling)
for standalone capture and target requirements.

In the native editor, choose **Tools > Profiling...** or **View > Profiling**.
Select **CPU**, **GPU**, or **Both**, then use **Record Profiling** in the tool
window's toolbar or Tools menu. **Ctrl+Alt+F9** (Cmd+Alt+F9 on macOS) uses the
same Record/Stop action in every keymap profile; some Mac keyboards require Fn.
Press it again to stop. (F9 toggles a breakpoint when a code editor has focus.)
Starting and stopping preserve the viewport size and the current tool window.
Open **View > Profiling** to configure mode and output before capture or review
the saved trace afterward. During capture, the panel shows elapsed time and
event counts. Mode and output stay locked until finalization finishes. The
status bar reports recording failures and the panel keeps their details. After
a successful save, the panel shows the trace's absolute path and enables
**Reveal Last Trace**. Even an idle CPU capture includes
`EditorRecordingStarted` and `EditorRecordingStopped` markers.

Each recording has a 30-second automatic limit, bounded CPU trace storage and
space for 4,096 completed GPU samples. GPU recording follows the visible World
viewport between recordings; an active recording retains its original source
while submitted timing results are collected.

CPU records instrumented scopes in the editor process, including viewport and
render-graph ticks. Renderer scopes separate `RenderGraphUpdate`,
`RenderGraphBuildScene`, `RenderGraphPrepareCameras`, `RendererPrepareView`,
`RendererSortOpaquePackets`, `RenderGraphPoll` and `RenderGraphRender`. A camera
change should use camera preparation rather than rebuild scene content; inspect
these scopes when navigation stalls. Texture inspection and readback conversion
appear as `EditorTextureValueRange` and `EditorTextureDisplayConversion`.
CPU recording is not a statistical sampler or a viewport-only CPU filter.
For source-line or instruction-level CPU evidence, use a separate
[sampling run](runtime-profiling.md#find-hot-code-with-a-sampling-profiler).
GPU requires an admitted scene viewport with timing support. Both
requires both sources and never silently falls back to CPU. Release builds with
profiling disabled report that recording is unavailable. Browser editor recording
remains separate work.

While a game plays in the World viewport, the window's **Target** row names it
and its process, and **GPU** records the game instead of the editor viewport.
The game measures its own passes, so it must render through a
`rhi::HostedGpuRecorder` with GPU timing enabled and name its passes with
`GpuScope`. The [World-demo game](../examples/world-demo.md#record-gpu-passes-from-the-editor)
does both, so Play it and record **GPU** to see its viewport passes. A game
without a recorder fails the recording with that reason. When the game's device
has no per-pass timestamp counters (for example a virtual machine's Apple
Paravirtual device), the recording still runs: the status says
**Per-pass counters unavailable on the game's device; frame timing only**, and
the trace holds one whole-frame duration per measured frame, with
`passTimingSupported` false.
**CPU** still records the editor; **Both** is refused while a game plays. The
saved trace belongs to the game: Perfetto names its GPU process after the game
and its process ID, and `ludusHostedProducer` in the JSON lists the recorded
frames, skipped and dropped counts and clock notes. Its timestamps use the
game's clock, so open it as a separate trace. If the game closes or crashes
first, the samples it already sent are saved and the status and trace say the
recording is incomplete. See
[Hosted recording](../architecture/editor-gui-systems.md#hosted-recording).

By default the trace is written to a unique file in the project's ignored
`out/profiling/` folder (the current directory's `out/profiling/` without a
project). An explicit output path must be new. Recording never replaces an
existing capture. Stop finalizes asynchronously, polling submitted GPU results
for up to two seconds without waiting on the GPU. Unresolved results are
reported in coverage; a suspended CPU event writer can delay the CPU join while
the editor remains responsive.

Use **Reveal Last Trace**, then **Open Perfetto** and load the JSON file. The
viewer is external; opening it does not upload the trace automatically. If
writing fails, use **Retry Save...** with a new destination or explicitly
**Discard Unsaved Recording**. A new recording cannot overwrite that retained
snapshot. The previous successful trace remains available after a later failure.
Closing during recording stops it and keeps the editor open until saving finishes.
After a save failure, retry Save or discard the retained recording before quitting.

CPU and Both also record the native project-graph viewport's wall-clock path.
In Perfetto, expand **Viewport N** tracks:

- **Frame to image ready** spans owner-thread preparation through output readback
  and display conversion. **Observed frame stages** splits submission, producer
  completion wait, readback requests/waits and CPU display conversion.
- **Between preview services** fills the gaps between service callbacks, labelled
  with the state waiting for the next callback. These intervals include timer
  pacing and other GUI work; they do not imply that the CPU or GPU was idle.
- **Qt presentation wait** covers image delivery to the World view until its
  paint handler starts. **Qt paint handler** measures that handler, and **Frame
  to Qt paint** includes the whole preparation-to-paint path. **Paint intervals**
  shows the interval between new images painted by the view.

Select a slice for `viewportId`, `frameId`, `deviceSession` and `outcome`.
Frame/device IDs match the GPU sample identities in Both mode. CPU scopes
`EditorGraphService`, `EditorGraphWorldExtraction`, `EditorReadbackRequestBand`,
`EditorReadbackPoll`, `EditorReadbackCopyBand`, `EditorReadbackCopyTextureBytes`,
`EditorGraphDisplayImageConversion` and `EditorWorldGraphPaint` distinguish actual
owner-thread work from the elapsed wait intervals. Instant markers identify
pending GPU readback bands and unavailable transfer capacity.

Waits end when a service callback observes readiness, so they include polling
latency. Qt paint completion is before compositor presentation or display scanout;
these tracks do not measure either. Frame, stage and scheduling tracks overlap:
use them to explain one frame's critical path, rather than summing their durations.
The overlay's Readback value includes polling and conversion as well as the copy.

Viewport capture reserves 32,768 spans before recording and allocates no span
storage on the recording path. `ludusViewportTiming` reports capacity, span count
and dropped spans. Capture boundaries clip in-flight intervals; unfinished waits,
failures, superseded images and cleared views have explicit outcomes. GPU-only
mode excludes these CPU-clock tracks. Recording observes the existing scheduling
and readback path without introducing waits or changing its service cadence.

GPU data appears as `GPU/FrameDurationNanoseconds` counters on a separate named
track. Each counter is placed at its **CPU submission marker**, with frame and
device-generation identity and collection time in a companion event. The value
is an elapsed device interval, rounded to the nearest integer nanosecond; its
encoded unit does not promise nanosecond accuracy. It is not a GPU execution
slice aligned with CPU scopes, utilization, or display latency.

GPU/Both also records named physical passes on supported Metal/Vulkan devices.
Look for `GPU/Pass/<name> [identity:ordinal:kind]/DurationNanoseconds` counters.
Authored graph labels and built-in `Viewport/Scene` and `Viewport/Composite`
labels share the renderer's native debug scopes. Merged physical passes produce
one duration with a logical member count. A scope containing multiple native
operations retains each operation's ordinal. Separate ray-query batch work is
not timed by these frame-command-buffer samples.

On Metal, and on Vulkan devices with calibrated timestamps, each named pass is
also drawn as a slice, like a CPU scope, under the **GPU** process on the
**GPU execution (calibrated)** track. Slice names are the
pass names with their kind, such as `Main/raytracing/raytracingpipeline (Compute)`.
Their times are the GPU's own start and end timestamps converted to the CPU trace
clock, so they line up with CPU scopes within the recorded
`clockUncertaintyNanoseconds` (typically under a microsecond on Metal and a few
microseconds on Vulkan drivers). Passes whose
execution overlaps, such as a render pass whose vertex stage starts while an
earlier compute pass is still running, appear on separate
**GPU execution (calibrated, overlap N)** tracks rather than as false parent and
child slices. If the clock conversion cannot be checked, for example after the
machine slept during a frame, that frame's passes remain counters only. On Linux
the editor enables `VK_KHR_calibrated_timestamps` (or the older
`VK_EXT_calibrated_timestamps`) when the adapter offers it; without the extension,
or when the driver reports more than 50 µs of calibration error, Vulkan passes
remain counters only.

The recorder holds at most 64 pass queries per acquired frame and shares its
4,096 sample slots between frame and pass results. `frameSampleCount` and
`passSampleCount` separate those totals; `queryDroppedPasses` and
`unresolvedPassBatches` report query pressure and unfinished batches. The status
reports when per-pass counters are unavailable; frame sampling can still work.
No Xcode, RenderDoc, or PIX installation is needed to record these timings.

Only completed samples count. The single frame probe and single pass batch may skip frames while a result
is pending; coverage reports eligible frames, invalid samples, dropped samples
and unresolved results. A legitimate quantized zero stays zero; missing data
never becomes a fabricated zero. GPU recording continues when **Stats** is
hidden, and both consumers share one sampler. An idle/hidden viewport may submit
no frames: navigate or edit to exercise the scene; a completely empty recording
reports no data instead of producing a misleading successful capture.

See the [GPU timing contract](../architecture/profiling-final.md#basic-gpu-timing-for-perfetto)
and [graphics-debugging plan](../architecture/graphics-debugging.md#perfetto-recording-in-the-editor)
for pass timing, clock calibration and later process targets.

### Find the authored operation for a GPU timing sample

In a fresh project, choose **Performance Analysis**, open a World and cook the
project graph. Wait for the World to draw. In **Profiling**, choose **Both**
to include CPU preparation, or **GPU** for device timings alone. Use
**Ctrl+Alt+F9** (**Cmd+Alt+F9** on macOS), move the camera, then use the same
shortcut to stop. After the save completes, select **Inspect GPU costs…**.
Use **Open trace…** for another Editor Perfetto JSON file up to 64 MiB.

1. Choose the recorded device session and frame. The viewer starts on the first
   frame with a duration. Each row identifies a scope and physical pass index.
   **Group only** gives one duration for all the operations underneath it.
   Compare CPU preparation on Perfetto's CPU tracks separately.
2. Use the arrow keys to select a qualified operation and expand its shader
   stages. Two instances ending in `draw` can have different configurations.
   Copy the full program ID, manifest, entry point or runtime hash from the
   details. The stages describe cooked bindings. Only a graphics debugger can
   establish which shader ran at a particular pixel.
3. Choose **Verify source…** and locate the graph or shader file from the
   recorded build. The read-only pane displays files up to 2 MiB whose SHA-256
   matches the recorded digest. For a stale file, locate the original revision.
   Change and rebuild the live graph, then return to the same recording. Its
   selections and timings stay pinned. Navigation leaves unsaved edits intact.
4. For execution history, **Frame capture controls** minimizes the viewer and
   focuses [Capture target](#capture-a-gpu-frame-for-xcode-or-renderdoc).
   Check the live target, revision and capability before capturing a new frame.
   The debugger cannot replay a historical timing sample.

**Missing timing** means the plan supplied a scope but the recording supplied
no duration. **Culled** identifies an omitted pass or subgraph instance.
An unsupported device can still report frame times. If the plan is unavailable
or the scope disagrees with it, the viewer preserves observed counters without
guessing membership. Rebuild and record again for missing source metadata.
The export embeds at most 16 distinct cooked plans. For older recordings and
offline analysis, keep a copy of each original sidecar.

#### Look up a scope offline

Keep the original Editor Perfetto JSON export and the
`.lurgrt.resources.json` sidecar from the cooked World graph. Each recorded
World graph frame carries the SHA-256 of the cooked package submitted on that
frame. Keep the sidecar for each revision you want to inspect after recooking.

From the source checkout, export a report for an inclusive frame range:

```sh
python3 scripts/python/render_graph_timing_lookup.py --editor-trace trace.json \
    --plan world.lurgrt.resources.json --first-frame 12 --last-frame 19
```

Use a row's frame, device session, scope identity and scope pass index to find
the measurement in the trace. For the reverse lookup, add
`--operation Main/West/draw` using the qualified operation ID from the saved
plan. Cooked raster and upscale operations carry scope mappings. Both members
of a measured merged scope resolve to the same group-wide
duration when the plan carries the member list. A group-wide duration only
supports conclusions about the whole group. If a saved sidecar predates scope
mappings, recook the original build generation and check that the cooked
package SHA-256 is the same. Supply additional saved revisions with repeated
`--plan`; the report lists the revisions it used in `plans`.

Each scope row reports what the capture establishes about pass membership and
about duration separately, with a reason drawn from the captured record:

| Case | `status` | `membership` | `duration` |
| --- | --- | --- | --- |
| Exact match | `measured` | `resolved` | `measured` |
| Merged group | `group_only` | `resolved` | `group_wide` |
| Planned scope without a sample in the frame | `timing_unavailable` | `resolved` | `not_observed` |
| Sample whose captured plan was not supplied | `plan_unavailable` | `unresolved` | `measured` |
| Sample that disagrees with its plan's scope | `scope_unmapped` | `unresolved` | as captured |

A scope the plan maps but the capture did not measure keeps its operations and
no duration; reacquire that measurement. A sample without its plan keeps its
observed duration, but its operations stay empty until you supply the sidecar
for the recorded SHA-256; a plan rebuilt with the same names never stands in.
A culled operation is absent from the captured plan: its reverse lookup has no
scope rows, and each frame reports `operation_not_in_plan`. Frame rows carry a
`reason` as well. SDK captures also report `dropped_passes`, the physical
passes the frame omitted for query capacity; the Editor export reports drops
only for the whole recording.

The World viewport records physical groups from the renderer's submission
report when [raster merging](../architecture/render-graph-authoring.md#delivery-optimization-gates-and-acceptance)
is active. Two frames with the same cooked package can have different groups.
Both the viewer and the offline lookup use the group recorded on each frame.

To produce a real recording with repeated pass names on macOS, run the hidden
`[.profiling-gpu]` case **World graph GPU scopes resolve same-named instances
through each frame's cooked plan** from `ludus_editor_tests`, with
`LUDUS_EDITOR_PROFILING_CAPTURE` set to an output prefix. It splits the default
graph's depth prepass into its own subgraph instance, so `Main/prepass/draw`
and `Main/raster/draw` share the pass name `draw`. A third instance,
`Main/unused/draw`, writes a target nothing reads and is culled. The case
cooks two revisions with different tone-map exposures before recording, so
shader compilation cannot consume the 30-second capture window. It presents
the first package, starts recording, then switches the live viewport to the
second package. It saves the trace as `<prefix>-instances.json` and each
revision's cooked package and sidecar as
`<prefix>-<runtime SHA-256>.lurgrt` and
`<prefix>-<runtime SHA-256>.lurgrt.resources.json`. The case needs the pinned shader
tools that `./init.sh --with-tests --with-editor` prepares:

```bash
build="$PWD/out/build/macos-clang-development"
QT_QPA_PLATFORM=offscreen LUDUS_LUSLC="$build/tools/luslc/luslc" \
    LUDUS_EDITOR_PROFILING_CAPTURE=out/instances \
    "$build/apps/editor/ludus_editor_tests" "World graph GPU scopes resolve*"
```

Pass both sidecars to the lookup. Frames submitted before the switch resolve
through the first plan and later frames through the second. A reverse lookup of
`Main/prepass/draw` and of `Main/raster/draw` returns separate samples, and the
raster instance can report several `scope_pass_index` values in one frame
because its scope encloses each physical pass it records. `Main/unused/draw`
reports `operation_not_in_plan`. Omit one sidecar to see that revision's frames
reported as `plan_unavailable`.

For the Metal [installed-SDK skylight fixture](render-graph-authoring.md#sky-visibility),
save the standard output of `skylight timing open` and pass it with
`--sdk-timing` in place of `--editor-trace`. Use the sidecar for the exact
cooked package staged in the app. GPU duration and the SDK fixture's CPU
preparation time appear in distinct fields, both in nanoseconds.

To time the package an Editor recording submitted, pass it as a third
argument, for example `skylight timing open <prefix>-<runtime SHA-256>.lurgrt`
with a package saved by the instance case above. The app reports that
package's SHA-256 as `plan_sha256`, so the same sidecar resolves both captures
and the reverse lookups of `Main/prepass/draw`, `Main/raster/draw` and
`Main/unused/draw` agree with the Editor's. The first frame records its cold
preparation passes and can exceed the 64 timed passes per frame; the report
then gives that frame's `dropped_passes` and notes on each of its rows that
other passes of the scope may be missing.

### Trace a shader edit to its first paint

Start a CPU or Both recording, change a graph shader, and build a preview. With
Live Preview on, stop typing for 500 ms or save the shader to start the build; the
**Await preview build request** stage then includes that idle delay. In Perfetto, find **Graph edit
to first Qt paint** and follow its `candidateId` through the replacement tracks.
The terminal slice for a painted candidate also carries the rendered
`graphGeneration`, `viewportId`, `deviceSession` and `frameId`. A stale build or
superseded candidate has its own outcome. Paints of the retained graph keep
their own frame and generation identities.

**Await shader build lane** measures dispatch to the build executor and, when
used, admission to the shader worker's advertised lanes. **Compile and validate
shader stage** covers the stage helper, which includes invoking the compiler or
exchanging with the native worker, dependency checks and reflection validation.
Internal worker queue and compiler boundaries are unavailable separately. The
trace records up to 64 cache-miss stages from a successful build. A cache hit
adds no stage compile slice. Failed builds or incompatible process clocks can
leave only the observed tool process interval.

**Prepare graph pipelines (observed)** runs from staging the decoded candidate
until the editor observes setup readiness. **Await graph activation** covers
the remaining admission and publication wait. Frame and paint tracks then
record output production and delivery to Qt. These are CPU monotonic wall-clock
intervals and may include time between callbacks. Use the device pipeline
report for native creation and queue time by [recipe](render-graph-authoring.md#device-pipeline-preparation).

On macOS, the editor's `[shader-edit-trace]` test exercises a warm reload and
two overlapping replacements with native pipeline work paused. Set
`LUDUS_EDITOR_SHADER_EDIT_TRACE_OUTPUT` to a new file under `out/` to save its
Qt wall-clock trace. The fixture starts from a cooked generation, so its
tool-process intervals are absent. The regular CPU or Both recording captures
the build stages when editing sources in the editor.

## Capture a GPU frame for Xcode or RenderDoc

To inspect one frame's draws, resources and shaders in an external graphics
debugger, choose **Tools > Capture GPU Frame**, or use the **Frame capture**
group in the Profiling window (**Tools > Profiling...**).

1. Pick the **Capture target**. **Editor scene viewport** captures the editor's
   own viewport device, and **Editor compositor** one frame of the editor window
   (see below). The **Capability** row shows the backend, the capture
   tool and whether it is ready, before anything is armed. While a game plays in
   the World viewport, it is listed separately as **Game playing in the
   viewport**, with its name and process ID (see below).
2. Select **Capture Frame**. The next frame the viewport draws is captured into
   a new folder under the project's ignored `out/captures/`. The status shows the
   captured frame number and the artifact's path, which you can select and copy.
3. Select **Open in Viewer** to open the capture in the application registered
   for it: Xcode for a `.gputrace`, RenderDoc for the `.rdc` inside a `.renderdoc`
   bundle. **Reveal Capture** shows the folder with the artifact and its
   `.manifest.json`.

The capture tool must be attached when the editor starts. On macOS, quit the
editor and relaunch it with `MTL_CAPTURE_ENABLED=1` in its environment, for
example from a terminal:

```bash
MTL_CAPTURE_ENABLED=1 out/build/macos-clang-development/apps/editor/ludus_editor.app/Contents/MacOS/ludus_editor
```

For Linux/Vulkan or Windows/D3D12, launch the editor executable from RenderDoc.
While the tool is unattached, the target says which relaunch it needs. For named
D3D12 frame and pass markers, place `WinPixEventRuntime.dll` beside the executable.
See the [Windows capture and replay workflow](../architecture/graphics-debugging.md#renderdoc-on-windows-and-direct3d-12)
for setup and qualification limits.

The manifest names the target: `targetRole`, `targetName`, `producerIdentity`
(the process ID), `surfaceGeneration` (the viewport's device session) and the
`world` being edited, beside the requested and captured frames. Two captures of
targets with the same name are told apart by these fields, without the session
that made them.

The selection is kept by process and device session. If the viewport's device
restarts, or the game you picked is replaced by another with the same name,
**Capture Frame** is disabled and the status says the target was replaced:
select it again to capture the current one. A capture never moves to another
target on its own. Until you pick a target, the panel follows the current editor
viewport.

**Cancel** stops an armed or running capture; a partial artifact, if the tool
left one, is named in the status. A failed or cancelled capture keeps the
viewport's last image and the previous completed capture. Capturing and
**Record Profiling** exclude one another: each is disabled while the other runs.

### Capture the editor window

**Editor compositor** captures one frame of the editor window as Qt draws it on
the GPU: the panels, overlays and the viewport image, including a game's image
while one plays in the viewport. It shows what the editor displayed, not how the
game drew it; capture **Game playing in the viewport** for the game's own draws.
It shares the editor viewport's device and tool, so it needs the same launch
setup. When the viewport is drawn without the GPU (readback), the compositor is
listed as unavailable with the reason. The manifest names it as
`EditorCompositor` with the scope `external frame on the device`.

### Capture the World in its own window

When the game in the viewport cannot be captured, select **Capture in
Standalone Window** in the **Frame capture** group. The editor plays the
project's starting World in its own window with GPU capture on (on macOS,
Metal's capture layer), captures the frame after the first playable one into a
new folder under `out/captures/`, and closes the window. The status then names
the captured frame and the player's process ID, and **Open in Viewer** and
**Reveal Capture** work as for the other targets. The manifest names the target
`Standalone`.

Play first saves the World if it has unsaved changes, as it does for an
ordinary Play, and uses the World and spawn chosen in **Play Settings**. If
Play cannot start, or the player closes without a capture, the status says why;
the player's log is in the **Output** panel. **Cancel** stops the standalone
window. The built-in first-person player runs on macOS.

### Capture the game playing in the viewport

The editor's own capture shows only the composited image, not the game's draws,
so a game playing in the World viewport captures its own frame when you ask.

1. Turn on **Enable GPU capture in Play** in the **Frame capture** group, then
   start Play in the viewport. On macOS this starts the game with Metal's capture
   layer (`MTL_CAPTURE_ENABLED=1`); the editor itself needs no relaunch. The
   choice is saved in your editor preferences and applies from the next Play.
2. Select **Game playing in the viewport** as the target. The editor asks the
   game what a capture would do, and the **Capability** row shows the game's
   tool and whether it is ready. A game started before the option was on is
   listed as unavailable; the editor turns the option on for you, and the status
   asks you to stop and start Play again.
3. Select **Capture Frame**. The game captures its next frame into a new folder
   under the project's `out/captures/`. The status shows the game's frame number
   and the frame number and surface generation the viewport showed it with, so
   you can tell which image you captured. **Open in Viewer** and **Reveal
   Capture** work as for the editor viewport. The manifest names the game as
   `HostedProducer` with its process ID and name; the built-in player that Play
   runs is "First-person player".

The capture belongs to the game it was sent to. If you stop Play, the game
quits, or Play starts a new game while the capture is pending, the capture ends
with that reason and the last image stays; nothing is sent to the new game.
Select the new game, then capture again.

A game that does not answer capture requests, or one on Linux that was not
launched from RenderDoc, is listed as unavailable with the reason. Use the
standalone fallback below instead. See
[Hosted capture](../architecture/editor-gui-systems.md#hosted-capture) for the
contract and
[Editor, hosted game and SDK workflow](../architecture/graphics-debugging.md#editor-hosted-game-and-sdk-workflow)
for what remains.

### Diagnose a missing mesh in a Vulkan capture

Open the **Editor scene viewport** capture for a mesh missing while editing,
or the game's own capture for a mesh missing during Play. If only the game
exhibits the problem, check a capture from its standalone executable when
hosted capture is unavailable. Capture a frame where the mesh is visible too,
if you can restore it by moving the camera or undoing one edit.

1. In RenderDoc's **Event Browser**, expand the pass that should draw the mesh
   and find the draw or instance by its bound geometry. Compare the same pass
   in the working frame to see which event to look for. If the expected
   submission is missing, check the selected World and the viewport's scene
   status. Pending or failed scene preparation can leave the previous scene
   on screen.
2. Select the draw and open **Pipeline State**. Check the bound vertex and
   index buffers, attribute layout, and object and camera transform data.
   In **Mesh Viewer**, compare the vertex input with the vertex shader output.
   If the input matches the mesh but the transformed positions fall outside
   the camera frustum, check which object and camera transforms the draw used.
   Verify them against the captured values, since the Mesh Viewer estimates
   the projection for its 3D display.
3. If the mesh reaches the view, check **Cull Mode** in **Pipeline State**.
   A camera inside an outward-facing cube sees back faces. Culling them can
   hide the cube, but the default Ludus Vulkan raster pipeline uses
   `VK_CULL_MODE_NONE`. With that state, winding alone cannot hide it.
   Check the viewport, scissor, depth and stencil tests. For a masked
   material, compare the combined alpha from the texture, tint and any
   vertex color with the cutoff.
4. Inspect the color and depth attachments immediately after the draw.
   If geometry contributes to an intermediate attachment, follow it through
   later passes in the **Texture Viewer**. Use **Pixel History** on the
   relevant attachment where supported to see which events affected a pixel.

For a worked example, compare the [recorded Vulkan captures](../architecture/graphics-debugging.md#g3-measured-headless-replay-evidence)
for `Default` and `DefaultCutout`. Both submit the foreground triangle in
`Deferred/Material`. At pixel `(40, 32)`, the opaque triangle writes reverse-Z
depth `0.75`. The cutout discards that fragment, leaving the middle triangle's
depth of `0.5`. At `(56, 32)`, both frames show the foreground depth of `0.75`.
The second pixel confirms that the same triangle still covers part of the image.

For a [selected World and Play comparison on Metal](../architecture/graphics-debugging.md#compare-a-missing-draw-with-a-rejected-mask),
the same green background appears when every foreground fragment fails the
mask and when the foreground mesh is removed. The three-index draw in the
material pass distinguishes those frames.

In Sascha Willems's example, the cube's vertex input stays the same between
captures. Moving the camera outside the cube changes the vertex shader output
and makes the cube visible again. A clean Vulkan validation log is compatible
with both results. [Tutorial diagnosis at 4:20](https://www.youtube.com/watch?v=xq6bMeqG07Q&t=260s)
· [Camera comparison at 5:42](https://www.youtube.com/watch?v=xq6bMeqG07Q&t=342s)
· [RenderDoc Mesh Viewer](https://github.com/baldurk/renderdoc/blob/v1.x/docs/window/mesh_viewer.rst)
· [RenderDoc Pixel History](https://github.com/baldurk/renderdoc/blob/v1.x/docs/how/how_inspect_pixel.rst#pixel-history)

For an SDK build, inspect the installed-SDK app's own frame using the same
steps. Keep the capture and its manifest together so the recording can be
matched to the original backend, target and frame. The
[detached capture workflow](../architecture/graphics-debugging.md#export-and-verify-a-detached-capture)
shows how to preserve and reopen the evidence away from the producer build tree.

## Closing and shortcuts

**File → Close Project** returns to Welcome without quitting. Save/Discard/Cancel
protect project settings and audio changes; Cancel or failed Save preserves the
project. Stop active jobs/Play before closing. Close clears the project identity,
setup result, discovery cache, document undo history and audio binding, preserving recent-project history and monotonically
increasing job IDs/epochs so callbacks cannot target a later project.
Quit also checks unsaved project settings before closing; Cancel or a failed Save
keeps the window and its draft open.

| Shortcut (Linux) | Action |
| --- | --- |
| Ctrl+N / Ctrl+O | New / Open Project |
| Ctrl+S | Save the active document (World, Render Graph, Scripts, Project Settings, Audio or Configuration) |
| Ctrl+Z / platform Redo | Undo / Redo in focused text, or the active document's history |
| Ctrl+W | Close the active document tab (its draft stays open) |
| Ctrl+Shift+T (Cmd+Shift+T on macOS) | Reopen the most recently closed workspace tab |
| Ctrl+Shift+W | Close Project |
| Ctrl+Shift+B | Build Game |
| Ctrl+F5 / F5 | Build and Launch / Build and Debug in RAD |
| F6 / Shift+F6 | Build and Start Live Play / Stop |
| Ctrl+F7 / F7 | Validate Render Graph / Compile Render Graph Shaders |
| Shift+F7 / Ctrl+Shift+F7 | Build Render Graph and Preview / toggle Live Render Graph Preview |
| Ctrl+Break | Cancel the running render-graph job (also turns Live Preview off) |
| Ctrl+Alt+L / F4 | Show Project Explorer / Properties |
| Ctrl+Alt+E / Ctrl+Alt+O | Show Error List / Output |
| Shift+Alt+Enter | Focus Viewport on or off |
| Ctrl+Alt+Enter | Focus Pane on or off: enlarge the active document pane within the document area |
| Ctrl+K / F3 | Command Palette (Ludus keymap; VS Code uses Ctrl+Shift+P) / Run Command in Context |
| Ctrl+Alt+F9 | Record Profiling (every keymap profile) |
| F9 | Toggle Breakpoint (when a code editor has focus) |
| Ctrl+M (Control+Shift+M on macOS) | Tab Moves Focus on or off: Tab leaves code editors instead of indenting |
| F1 | Keyboard Shortcuts help |

**Tools → Options → General → Keyboard shortcuts** lets you switch between
**Ludus** (default, Ctrl+K for the command palette) and **VS Code**
(Ctrl+Shift+P, leaving Ctrl+K free for chords). Choose **OK** to apply the
profile and remember it for future sessions. On macOS use Command for Ctrl.

**Window → Reopen Closed Document** opens the tab in the active group with its
draft intact. Repeat the command to step back through recent closes in the
current project session.

**Find Command** opens the **Command Palette**. Click a result to run it.
Search letters must appear in order. Consecutive letters, word starts and
short names rank higher. The matched letters are shown in bold, and each row
shows the command's menu and shortcut. A command that is not available now is
shown dimmed after the available ones and cannot run. **Run Command in Context**
(F3) lists only the commands that can run right now. Focus stays in the search
box: Enter runs the chosen command after the palette closes, Up and Down move
through the list (wrapping), Page Up and Page Down move a page and stop at the
ends, and Esc closes it. The search box's accessible description names the
chosen command and its shortcut for screen readers. Both read the window's own
QActions when they open and keep nothing while closed: the menu bar first, then
commands that live only on a toolbar or the window itself. A command added to a
menu or toolbar therefore appears in the palette and the F1 list with its label,
shortcut and availability.

### Keyboard focus and contrast

In **Tools → Options → General**, select **Always use high contrast** for
stronger edges and focus rings, or **Always reduce motion** to skip animations.
Clear either choice to follow your system. **OK** applies the choices and
remembers them. The environment variables `LUDUS_HIGH_CONTRAST` and
`LUDUS_REDUCE_MOTION` take priority when set to 1 or 0.

Every control shows keyboard focus with the same accent ring (2 logical px, 3 in
high contrast): buttons, fields, combo and spin boxes and tabs turn their edge
into the ring; check boxes, radio buttons, sliders and the current row of a
focused list, tree or table get the ring drawn around them. A selected row keeps
its tinted fill and still shows the ring when it is the current row, so
selection and focus never look the same. Tab walks the window's panels as one
loop and comes back round; no control keeps focus on Tab. Multi-line prose
fields pass Tab on. Code editors indent with Tab, so **Edit → Tab Moves Focus**
(Ctrl+M, Control+Shift+M on macOS, as in VS Code) makes Tab and Shift+Tab move
focus out of every code editor until it is turned off. The
`[editor][keyboard]` tests walk the main window with Tab and fail on a trap.

Colours come from [`config/design-tokens.json`](../../config/design-tokens.json).
Every colour there is in at least one contrast pair or names why it is exempt
(`contrastExempt`, decorative or inactive only), text pairs need WCAG AA 4.5:1
(7:1 in high contrast) and control edges and the focus ring 3:1 (4.5:1).
`scripts/python/test_design_tokens.py` and the `[design-tokens]` Editor tests
fail when a token or the palette's mapping of tokens to Qt roles breaks one.

The help dialog reads the same QAction bindings used by menus/toolbars, groups
them by menu and has a search box. Qt's
standard New/Open/Save bindings follow the platform; actions remain window-scoped
and use controller capability gates. Configurable mappings remain future work.
See [art direction](../architecture/editor-art-direction.md) and
[browser strategy](../architecture/editor-browser-strategy.md).

## Undo history

**Undo** and **Redo** name the edit they act on: the Edit menu reads
**Undo Rename Entity**, and the toolbar tooltip reads *Undo Rename Entity (Ctrl+Z)*.
With nothing to undo the item is disabled and its tooltip says so. Focused text
fields read **Undo Typing**, and the script graph reads **Undo Script Edit**.

When Undo or Redo changes the World, the Render Graph or Project Settings, a short
note such as *Undid: Move Entity* appears at the bottom of the document area for
about a second and a half. It never takes focus or blocks clicks. It fades in and
out unless reduced motion is on, in which case it appears and disappears at once.
Undo in a text field or code editor shows no note, because the change is already
visible at the caret.

**Edit → History** (also under View) opens the History tool window. It
lists the active document's edits, oldest first, under an **Initial state** row.
The current state is bold, undone edits are dimmed, and the caption counts the edits
and how many are undone. Click a row, or select it and press Enter, to undo or redo
straight to that state as one step; the note then reads, for example,
*Undid 3 edits, back to: Create Entity*. A new edit after a jump clears the
undone rows, as after Undo. Text fields and the script graph keep their own history,
so the History window explains that instead of listing rows. The list refreshes
only while the window is shown.

A shared Properties edit names the changed fields and object count in History.
Use the arrow keys to highlight a row and Tab to **Inspect Change**, or open
that action from the row's context menu. The details list gives each object's
qualified name and stable key with its before and after values and units.
Use the arrow keys to read individual changes. Escape closes the details and
leaves the current history position in place.

Every edit records a name. Edits on the same field that merge into one undo step keep
the first edit's name. A new command that commits to a document history passes a short
verb-first name in title case (**Add Node**, **Change Build Preset**); edits without a
name read **Edit**.

## Initial S2 document interactions

Project Settings descriptor fields retain up to 64 before/after snapshots. Consecutive edits in
the same field coalesce until focus changes or Save establishes a boundary.
Undo and Redo change the draft; they never write the descriptor. Dirty state
compares the draft's content with the last successful save, so undoing to that
content becomes clean. Save keeps history and acknowledges the captured snapshot
rather than any later edit. A new edit after Undo clears the redo branch.
Validation failures, external-file conflicts and failed file replacement
preserve the draft and its history. Accepted Open, Reload and Close reset this
document history; rejected loads preserve it.

Unrelated controller updates leave unchanged fields and argument rows intact,
preserving cursor, selection and Qt text undo. A pending argument-row edit is
committed before Save or an unsaved-project decision. Field changes reach the
current project synchronously, preventing queued edits from targeting a newly
opened project. Focused editable text owns Undo/Redo first; move focus to another
Project Settings control to use document history. Other work areas and live
inspection do not consume project history. The Rendering resolution section uses
the active render graph's history, including when a resolution spin box has focus;
its canvas, Properties and Project Settings views all reflect Undo/Redo together.

The shared Save action follows the active work area. Audio retains its existing
save policy. Configuration saves committed preference edits to its selected
file, or asks for a path on the first save; **Apply** still commits the entry
buffer and **Save Sparse** selects an export path. Configuration and project
dirty states remain independent. Audio/configuration document history and live
tuning history are separate follow-up concerns. In the browser, Save downloads
an export and retains the existing volatile-workspace durability limits.

The Qt-free document core validates version-1 and version-2 Project Settings using
FoundationParsing. Duplicate JSON fields are rejected at every level. Project Settings
and World use the same publication check. Under the document's lock, a first save
requires a missing destination, and a replacement requires the expected disk revision.
The native adapter owns the file lock and atomic replacement. Project Settings keeps its
canonical serializer. The browser adapter retains its own export and persistence rules.
Broader inspector/IME acceptance and configurable command mappings remain open.
Regression fixtures cover history
branching, save failures and conflicts, a later edit during Save, text focus,
pending argument buffers, command scope and cancelled Quit. The Linux and macOS optional
editor CI run the Qt fixtures offscreen and the sanitizer profile includes the
editor; offscreen checks do not establish native input or browser acceptance.

With the Qt prerequisites installed, include the editor in sanitizer validation:

```bash
./init.sh --cli linux-clang-asan-ubsan --preset-only --with-editor --with-tests --no-system-install
./scripts/build linux-clang-asan-ubsan
./scripts/test linux-clang-asan-ubsan
```

## Gameplay world authoring

The **World** tab owns scene placement and game-owned entity/component data in
one document, entity list, inspector and undo history. Imported geometry is an
entity: select it to edit its placement and attach gameplay components. The editor
never loads project code or guesses C++ component layouts. A project may supply
`authoring/world.schema.json` under its saved source directory; the inspector uses
that schema for gameplay fields. Without it, World supports scene import and
placement with an empty gameplay schema. The world-demo adapter uses this same
World workspace, document, hierarchy, inspector, Save, Undo and recovery path.
There are no separate Scene or 3D Levels authoring tabs.

### Start with an example

1. Use **File → Open Sample → live-edit-game** to obtain a writable sample copy.
   Opening world data does not require downloading tools or building the game.
2. Select **World → Open World…**, then `authoring/starter.world.json`.
3. Select **Starter Cube**. Edit its position or presentation fields. Units,
   project help, enum choices and logical asset names appear in the inspector.
   A number with a minimum and maximum has a slider beside its field, except
   angles (°) and distances (m), which you type or scrub. The slider fills the
   field column and the number keeps the width its value needs. Narrow ranges
   such as colour channels move evenly; wide ranges such as 0 to 1000000 cd use
   a logarithmic scale, so small values stay reachable. Type in the field for
   an exact value. The slider edits the same draft as typing, so
   **Apply Changes** and **Reset Fields** treat both alike. Position, rotation,
   scale and colour channels keep their compact rows: drag an axis letter to
   change one of those. Hold Shift for fine steps or Control (Command on macOS)
   for coarse steps. You can switch sensitivity during the drag and the current
   value stays put until you move the pointer. The default World's Transform
   reads as one Position, Rotation and Scale row each.
   Click a colour swatch to open the picker. When the pointer rests, the World
   viewport shows the colour with the picker still open. **OK** keeps it as an
   unapplied edit. **Cancel** restores the previous values exactly.
4. Use **Apply Changes** to validate all fields as one edit. Invalid text stays
   visible and the applied document stays intact. **Reset Fields** restores the
   last applied values. Selection and structural commands wait for Apply/Reset.
5. Use **Add Entity**, **Duplicate**, or **+ Add Component**. Required components
   arrive with defaults and show a lock; optional components have **Remove
   Component** in their **⋯** menu. Tags
   with no properties are supported. Entity names can repeat; stable IDs differ.
6. **File → Save World** (the normal Save shortcut while World is selected)
   applies valid pending fields and writes only the world document. Undo/Redo
   operates on whole applied edits; a focused text field retains its own text
   history. New World creates its file on the first successful Save.

The starter includes designer placement, artist presentation, sound asset,
localization-key, behavior-target and rendering-experiment fields. These are
**authoring examples**, not a runtime integration for `live-edit-game`: its
shipped gameplay remains driven by its existing tuning adapter. World previews applied authoring data but does not send edits to Live Inspector.
A game adapter must explicitly
read world data and map it to its typed component pools before it can affect
play. Do not assume Build and Run consumes a World document automatically.

### Create a project tag and inspect matches

Choose **Project → Components → New Tag Component**. Enter a unique ID such
as `Stage.Marker` and choose **Create Tag**. Use 1–64 ASCII letters, digits,
underscores or hyphens, with optional dots between groups. The project saves
the definition immediately in `authoring/world.tags.json`. Commit that file
alongside the World. For example, a project with one tag stores
`{"version":1,"tags":["Stage.Marker"]}`.

The Editor adds each ID to the effective schema as an optional component with
zero properties. The base schema, including bundled extensions, stays intact.
The combined schema accepts up to 32 components. No project binary runs.
To attach the tag, select one or more entities and choose **Add Component →
Stage → Marker**. To detach it, use **⋯ → Remove Component** on the tag.
Undo and Redo change membership. **Save World** persists each attachment as
`"Stage.Marker": {}` in that entity's components.

To find the tagged entities or select them as a group, enter the tag in
[Search entities](#selection-and-keyboard-shortcuts). Removing a tag works on
one selected entity at a time.

Open **Project → Components → World Query** alongside the World. Pick a
component, optionally require a second tag and filter by **State** or **Kind
or shape** when the component declares those fields. Select **Current
selection** to bind specific entities. To keep inspecting them as you work,
enter a collection name and choose **Capture selection**. Captured keys
last until you close the query window or switch Worlds. If a member is
deleted, undo the deletion or capture a new collection. Reusing its display
name creates no binding.

**Array limit** permits zero matches. **Exactly one** requires one match.
An incompatible explicit target or overflow reports an error. The table
shows the parent path, stable key and a short field revision per member.
Move a parent and watch the child's revision change while **Membership**
stays fixed. Duplicate a tagged entity to see a second key. See the
[installed query contract](../architecture/render-graph-authoring.md#resolve-a-world-query)
for SDK inputs and revision semantics.

![Two World entities with the Stage.Marker tag and distinct stable keys](images/world-query.png)

### Use cases and review criteria

Experience and discipline are independent: an experienced artist should not
need C++ knowledge to edit a component, and an engine engineer should not have
to implement a widget for each new numeric field.

| Consumer/task | Interaction and acceptance criterion |
| --- | --- |
| Introductory developer creates a pickup | Start from a named entity and project defaults; add Presentation, choose a mesh and sound, save and reopen without editing JSON. An incomplete number remains visible with an actionable message. |
| Developer moving from Unity, Unreal or Godot changes composition | Use entity list plus component inspector, add/remove optional components, duplicate and Undo. Required components explain why removal is unavailable. |
| Professional designer or artist makes a precise batch of inspector edits | Apply the name and component values atomically. A failed property prevents partial publication; Undo restores the entire edit. File conflicts preserve the draft and history. |
| Audio or localization contributor assigns content | Use labeled logical asset choices filtered by declared kind and a localization-key string. No machine asset paths are stored. This is key assignment, not translation management or audio preview. |
| Engine engineer defines custom component data | Own stable component/property IDs, explicit bounds/defaults/help and the runtime adapter. Unknown fields/schema mismatch fail closed, preserving the current document. No reflection plug-in or project binary is executed. |
| Rendering researcher adds an experiment parameter | Declare units, finite bounds, numeric/enum fields and optional components. The existing inspector renders them. This slice has float32 numeric text input; float64 precision, material graphs and experiment execution remain future work. |
| QA validates a broken or interrupted authoring session | Invalid/duplicate-key JSON, missing references, locks and stale schemas produce explicit failure. Restore Recovery is opt-in, bound to the saved world and schema, validated before use, and undoable. |

These are designed task scenarios exercised by automated regressions and visual
review, **not evidence of a user study**. Validate with representatives of each
experience level and discipline before calling the interaction broadly usable.

### Project-owned file contract

Both schema and world are strict UTF-8 JSON with `version: 1`. See the editable
sample's `authoring/world.schema.json` and `authoring/starter.world.json` for
complete examples. Stable identifiers use 1–64 ASCII letters, digits, `_`, `-`,
`.` or `:`; they are not runtime generational `EntityId` values. Unknown members outside the scene extension described below,
duplicate object keys, duplicate definition/asset/entity IDs and missing
properties are rejected. Different entities may have the same display name.

The schema root has `id`, `label`, `components` and `assets`, and may declare the
`scene_transform` binding described below. Each component has
`id`, `label`, `help`, `required` and a `properties` array. Every property has
`id`, `label`, `help`, `unit`, `type` and `default`:

| Type | Additional schema / authoring behavior |
| --- | --- |
| `boolean` | Checkbox and boolean default |
| `number` | Finite ordered `min`/`max` within ±1e30; complete numeric input parsed by Ludus's float32 converter; untouched loaded numeric values retain their JSON value |
| `number_list` | Ordered array of up to 32 entries such as `[{"key":"near","value":2}]`. Keys are unique stable IDs within the list. Values use the same bounds, units and numeric input as `number`. Properties can edit values and reorder the authored keys. |
| `integer` | Finite ordered `min`/`max` within ±2147483647; integral values only |
| `string` | UTF-8 text of at most 512 bytes |
| `enum` | `choices`: 1–64 unique strings, each at most 128 UTF-8 bytes; default is one of them |
| `entity` | Empty-string default. Picker uses an entity's key in the current world (its version-2 UUID or version-1 ID) or empty for None |
| `asset` | Empty-string default and `asset_kind`. Picker uses a declared logical asset ID of that kind or empty for None |
| `coverage` | Default is a valid coverage object, usually `{"mode": "opaque"}`. Optional: an entity may omit it, and Add Component leaves it absent. The inspector shows a Coverage choice and the authored values; see [Masked coverage and per-draw values](#masked-coverage-and-per-draw-values) |

A property may also declare two optional display hints. Both name one sibling
`enum` property of the same component:

- `when` lists the choices for which the row shows. For example,
  `"when": {"kind": ["point", "spot"]}`.
- `unit_for` maps choices to the unit shown in the label. For example,
  `"unit_for": {"kind": {"point": "cd", "directional": "lx"}}`.

A hidden row keeps its field. **Apply Changes** writes its authored value back
unchanged, so switching a light from spot to directional and back loses nothing.
The default World adds these hints in memory, leaving its schema bytes unchanged:

- Range shows for point and spot lights only.
- The cone angles show for spot lights only.
- Intensity reads in cd for point and spot lights, and in lx for directional ones.

The inspector shows numbers at the precision they were stored with. A value that
is exactly a float32, as Ludus's float32 converter stores it, shows its shortest
float32 text: 43.46527099609375 reads "43.46527". The field's tooltip keeps
every stored digit. An untouched field writes its JSON value back exactly.
Entity and asset choices show their names. The key stays in the item's tooltip.
When two entries share a name, as two lights added from the same preset do, each
adds its ID in parentheses. An entity in a version-2 World adds its readable
label instead, as in **Point Light (point-light-2)**. **Link Existing Lights**,
the **Player Spawn** choices and the terrain lists name entities the same way, so
an entity found in one list can be recognized in the next.

Select multiple entities in the World hierarchy to edit shared numeric fields
with matching units. Properties lists the affected objects and marks a field
**Mixed values** when their accepted numbers differ. Enter a replacement to
set that field on the full selection. Number-list rows name their owner and key
and can join the same draft as shared scalar fields. **Review Changes** stages
the values. **Apply Changes** publishes the batch as one Undo step.

List move buttons apply their own undoable reorder. If a list moves after
review, the original prepared batch is rejected and Properties retains the
draft. Review or apply again to target the same key at its current position.

Each declared asset has `id`, `label` and `kind`. The list is supplied by the
project schema; it is not automatically populated from Content Browser and does
not prove that an asset exists or is loadable at runtime. A game's importer/binder
must verify that separately. Asset kinds prevent choosing a sound for a mesh field.

The world root has `schema` (the schema's stable ID) and `entities`. A default
World may also have `mapAreas`, the named areas of
[the World Map](#plan-a-world-on-the-map), `environment_comparison`, the states
and route of [the Compare tab](../modules/gameplay/weather.md#compare-seasons-and-weather),
and `weather_start`, the
[starting weather](../modules/gameplay/weather.md#choose-the-starting-weather).
An entity has
`id`, `name` and `components`, an object keyed by component ID; each value is an
object keyed by property ID. Every attached component supplies every declared
property. Required components are present on every entity. An imported mesh may
also carry `"visible": false` ([Hide and show entities](#hide-and-show-entities)).
Deleting an entity
referenced by another entity is rejected with the referring property; clear or
reassign that reference first. Duplicate creates a new stable ID, remaps its
self-references, and preserves references to other entities. New entity IDs are
FoundationIdentity UUIDv4 text from the operating system's entropy source; if it
is unavailable, Add and Duplicate change nothing and report that in the status
line (see [the UUID architecture](../architecture/object-handles-uuid.md#implementation-sequence)).

The Editor opens, edits and saves both World versions, and each document keeps
the version it was opened with. A version-1 World is never converted implicitly;
convert one with `ludus-cook identity` (see
[UUID authoring records](../architecture/object-handles-uuid.md#stage-3-uuid-authoring-records)).
A version-2 record adds a root `document` UUID. Each entity has `uuid`, `label`,
`name` and `components` instead of `id`:

- `uuid` is the entity's identity. Entity-typed properties store target UUIDs.
- `label` is a unique, readable scoped ID, shown in the inspector and pickers.
- Add and Duplicate mint a UUIDv4 that is unique in the World. They derive the
  label from the name: its lowercase ASCII letters and digits, separated by `-`,
  at most 31 characters, with `-2`, `-3`, ... added for uniqueness.
- Renaming changes only `name`. The label and UUID stay the same.
- A version-2 World cannot use the scene extension yet. Import Scene refuses it
  and changes nothing.
- **New World** still creates a version-1 World.

Runtime integration stays game-owned: parse/validate into temporary owned data;
create registry entities; map persisted IDs to new runtime handles; populate
`ComponentPool<T>` with the game's chosen types; resolve references only after
all identities exist. Publish the new world only after all phases succeed. Save
persistent IDs, never pool indices or runtime handles. The editor document is a
private Qt presentation model, not an installed engine API or serialization ABI.

### Save, recovery and scope

Schema loading and opening are read-only, except that opening a World whose
[save with a voxel grid](#place-a-voxel-grid) was interrupted first asks how to
settle its `.ludus-save` record. World files must be regular files in
the source folder; symlinks and symlinked ancestors are refused. The schema is
frozen while a world is open. Save refuses a missing/changed schema, a changed
world source or a cooperative editor lock, keeping edits and history available.
See [Outside changes to the open World](#outside-changes-to-the-open-world) for
what happens when another program writes the World file.
Writes use an atomic replacement with direct-write fallback disabled. The lock
and baseline comparison coordinate cooperating editors, not arbitrary writers
racing the final filesystem rename. New World refuses existing destinations.

Applied edits to an existing saved world produce a sibling `.ludus-recovery`
snapshot with schema/base and payload digests. Opening never applies it. Restore
Recovery appears beside the World's file commands on a clean document with such a
snapshot, and validates the current disk source,
schema and entire recovery payload before creating one Undo item. Save removes
recovery. Undo back to the saved baseline removes matching recovery. Unapplied
text and never-saved new worlds do not have crash recovery; Save is required to
preserve them. Each world path has one recovery slot, so concurrent authoring of
the same document should use version control and separate working copies.

Limits: schema 64 KiB, 16 component definitions,
32 properties per component, 4096 declared assets and 32 applied history entries.
A World admits every object of one imported scene (the cooked import profile's
1024 objects; Bistro cooks 136) plus 128 authored entities, with 4 KiB of
compact JSON reserved per entity (4.5 MiB).
These bounds keep this first slice predictable; large production-world UX,
general-purpose parenting, prefab/archetype workflows, schema migrations,
automatic runtime binding and browser import/export are still
unsupported. The browser World workspace explains its native-editor requirement and
disables its file actions. Both 2D and 3D authoring use the native World workspace.

### Outside changes to the open World

The Editor watches the open World file and the voxel grids it uses, so a branch
switch, a script or an AI assistant can write them while the World is open. It
follows the [code editor's rules](code-editor.md#external-changes), and waits
until the files have been quiet for 250 ms, so several quick writes count as one.

**Without unsaved edits**, a valid new version replaces the open World as one
edit. Selection stays on the entities that still exist, the Editor camera stays
where it is, and the last view stays until the new one is ready. Undo returns to
the version before it, which is then an unsaved edit.

**With unsaved edits**, including unapplied Properties fields and unsaved voxel
cells, nothing changes. A bar above the viewport offers:

![World editor with a renamed cube: a bar under the World's name says that room.world.json changed on disk and that the unsaved edits are kept, with the Keep Mine and Reload from Disk buttons](../assets/editor/world-external-change.png)

- **Keep Mine** keeps your draft and its undo history. The next Save replaces
  the file. If the file changes again before that, Save refuses and the bar
  returns.
- **Reload from Disk…** takes the file. It first names what is replaced and what
  is discarded: applied World edits stay reachable with Undo; unapplied fields
  and unsaved voxel cells do not. Cancel is the default.

Save still compares the file with the revision you opened, last saved or chose
to keep, and refuses an undecided change.

| File on disk | What the bar says | Your choices |
| --- | --- | --- |
| Partly written, or invalid under the open schema | The validation error | Correct the file, or **Keep Mine** to replace it at the next Save |
| Moved or deleted | That the file is gone | Put it back, or **Keep Mine** to write it again at the next Save |
| Unreadable, too large, or a symbolic link | The reason | Restore a readable file |
| A different World or World version | That the document differs | **Reopen World…**, or **Keep Mine** |
| Changed together with the project schema | That the open World keeps its schema | **Reopen World…** |
| Left by another Editor's unfinished World and grid save | That the save did not finish | **Reopen World…**, which asks how to settle that save |

In each case the accepted World stays open, and the Editor picks up a later valid
write without a restart. **Reopen World…** opens the file as **Open World** does,
with a new undo history.

The Editor applies nothing while it prepares a scene, while a game plays, or
during a save, an open dialog or a drag. It checks again when that ends.

A World and its [voxel grid](#place-a-voxel-grid) are refreshed as a pair. While
another Editor is writing both, neither is taken. An open voxel editor without
unsaved cells loads the grid's new revision with the World. If another program
writes only the grid, or writes it after the World, the viewport and the voxel
editor follow when the grid arrives. A program that is not a Ludus Editor should
therefore write the grid first. Unsaved cells are never replaced by a grid-only
change: Save offers a private copy.

The browser editor has no file watcher, so it checks when you return to its
window. The Editor does not merge two edited versions of a World.

## World renderer and camera preview

World now has a native 3D authoring adapter using the engine's mesh, unlit material,
reverse-Z view and C0 camera APIs. It extracts **applied** World data; it never loads
project code or changes simulation state. Camera/orbit/reference controls are
preview settings and do not enter Save, Undo or recovery. The engine's current
lighting implementation supplies Lit materials, authored lights and shadows;
Solid and Albedo remain inspection modes. See the owning
[renderer contract](../architecture/renderer-systems.md) and
[camera contract](../architecture/camera-systems.md).

### Explore from a First Person Player

Choose **Add World Preset → First Person Player** to add a reusable spawn to a
default World. The new entity starts at eye height above the origin, or at the
imported scene's saved start view when that position fits the Transform range.
In Properties, set Transform X/Y/Z to the eye position in metres, set Rotation X
and Y for pitch and yaw, and adjust **Move speed**. Apply the changes and use
**Save World** to keep the spawn. Duplicate the entity to keep multiple starting
points.

Select a player to see its upright collision box in the World viewport. Press
**F** with the viewport focused or double-click the player in the hierarchy to
frame the box. The box measures 0.48 × 1.75 × 0.48 m, and its base sits 1.60 m
below the spawn eye. Rotation aims the view and scale leaves the box at its fixed
size.

To make a surface solid, select its Terrain, mesh preset, or imported mesh
entity. In **Properties**, click **+ Add Component** and choose **Static Collider**.
Select several meshes to attach the component to the eligible entities in one
undoable edit. Existing Worlds, new renderable entities and scene imports use
the same opt-in. Remove the component to let the player pass through the mesh.

**World ▾ → Cook World Cells…** divides the World into the cells that open-world
streaming will load. **Always Loaded** in the same component menu keeps an entity out of
the cells. See [Cook a World into cells](../architecture/world-partition.md#cook-a-world-into-cells).

Apply or cancel any open Terrain draft. Select a player in the hierarchy and
click **Explore as Player**. Hold the right
mouse button to look around, use **W/A/S/D** to walk, **Shift** to run, and
**Space** to jump. The wheel does not change the walking speed, which the player's
**Move speed** authors. Use **Escape** or leave the viewport to return to the previous
editor camera. Movement is temporary and applies gravity even while you stand
still. If you fall below the World, you return to the spawn.

The player uses an upright box and sweeps it against the visible triangles
of entities with **Static Collider**, using the
[physics collision module](../architecture/physics-collision.md#explore-as-player).
It can step up 0.35 m and walk on slopes up to 45°. Place the spawn eye about 1.6 m
above the floor and clear of walls and ceilings. Collision preparation can take
longer for large imports and admits up to eight million instanced collider
triangles within 100 km of the World origin; triangles without area are
ignored. Publishing changes to geometry or collider membership ends the
walk. Choose **Explore as Player** again to use the updated surfaces.

This editor preview only moves the player. Rigid bodies, thrown objects,
and gameplay collision assets follow the
[physics systems architecture](../architecture/physics-systems.md).

### Try a 3D authoring workflow

Build the native editor using [Enable the rendered authoring surface](#enable-the-rendered-authoring-surface); the same option cooks the trusted renderer stages.

1. Open a writable **live-edit-game** sample. World is already visible.
2. Open `authoring/rendering.world.json`. Its persistent 3D viewport starts inside
   the World workspace. Asset validation runs in an owned worker; the editor
   remains responsive during bounded file reads/decoding. Hold right mouse to look
   and fly with WASD/QE; Alt/Option-left-drag orbits and middle-drag pans. Scroll
   to dolly, press **F** with the viewport or the World hierarchy focused to frame the selection,
   or **Home** to frame all visible objects.
3. Select **Starter Cube** in World. Edit Position/rotation/scale or Renderable
   tint, visibility, mesh and color texture. Valid inspector buffers update the
   viewport after a short debounce, before **Apply Changes** commits the edit.
   Incomplete or invalid text retains the last valid image without changing the
   document or moving keyboard focus. **Reset Fields** restores the applied view.
   **Viewport → Tint…** opens a display-sRGB picker over the linear RGB fields. When
   the pointer rests, the World shows the colour with the picker still open.
   **OK** keeps it as an unapplied edit; **Cancel** restores the previous values
   exactly. Apply/Reset still own the transaction, while numeric fields remain
   available.
   **Save World** persists the applied data. Invalid fields stay in the inspector.
4. Expand **Camera and diagnostics**. Use editor camera controls or select
   **Preview Camera** to see its authored pose and lens. **Frame all visible
   objects** explicitly recenters/rescales editor navigation without moving saved
   objects or cameras. Applied object transforms preserve the existing editor
   viewpoint so their movement/scale changes stay visible.
   The settings area scrolls at small window sizes.
5. Select the camera entity in World to edit projection, vertical FOV in degrees,
   orthographic span, near/far distances or XY-follow target. Camera scale must
   be one. Apply validates the World schema; preview validation additionally
   checks cross-field lens and C0 recipe constraints.
6. Use **Reload preview assets** after editing mesh/PNG/binding files outside the
   editor. An accepted preview is a frozen snapshot, not a file-watching promise.
   Invalid replacement files retain the prior preview with persistent stale-data
   feedback. **Pause viewport** cancels pending publication and releases its device;
   the viewport stays embedded. **Resume viewport** restarts rendering.

World-demo Worlds and schema-bound 3D Worlds render in this same embedded viewport
through one device admission boundary. Launching a game
also pauses World rendering and resumes it when the operation returns to Idle. Project/document replacement prevents late worker
results from reopening or publishing into another document. Failed GPU setup
stops the surface with feedback and preserves World edits; resuming retries.

Reopening a project restores its last World, selection, editor camera pose/lens
and orbit distance, authored camera selection, splitter sizes, active tab and dock
layout.
These preferences live beside the editor's local `workspace.json`, in `projects/`
files keyed by the canonical project root. They do not alter World camera entities
or project documents. Missing Worlds and incompatible or invalid preferences
fall back to the normal workspace; reopening never cooks or downloads assets
just to restore preferences. Viewport asset validation uses the existing local
project assets. Unsaved inspector buffers are not part of this preference file.
Browser builds and native builds without `LUDUS_EDITOR_RENDER_PREVIEW` explain
why rendering is unavailable. The game adapter chooses the trusted preview for
the open World; it does not introduce another authoring workspace.

### Pause the World graph and inspect a pixel

In a native World viewport, open **Rendering → World Graph**. The same
commands appear under **World Graph** when you right-click a Renderer canvas
node or the canvas background. They operate on the configuration drawing the
World, even with Properties hidden.

1. Choose **Pause**. A frame already submitted finishes first. The viewport
   keeps its image and opens the pixel inspector. **Inspect Pixel…** also
   pauses and reopens the inspector if you closed it.
2. Click inside the rendered image. The panel lists each output and named
   intermediate texture at that position. Coordinates start at the top left
   of each texture and account for different target sizes. **Copy all**
   includes the frame index, generation, World revision and sample count
   for a ray frame. You can also select individual lines.
3. Choose **Step** to draw once with the current World, camera, configuration
   and extent. A progressive graph advances one sample. After an edit that
   restarts live accumulation, the next step starts a new sequence. The
   previous image stays visible while the replacement prepares or if it
   fails. Fix any reported build problem, rebuild and step again.
4. Choose **Resume** to return to live rendering. Closing the panel alone
   leaves the graph paused.

For an explicit CPU step, choose **Step on CPU…** in the same menu or
inspector. Review the selected graph and its shader sources before choosing
**Run on CPU**. The Editor runs compiled native code with your permissions.
It builds a private snapshot of the selected World binding's saved graph or,
without a binding, the open graph draft. A successful GPU build is unnecessary.
No graph file or device preference changes. The ordinary **Step** and
**Resume** commands still use the viewport GPU.

Choose **World Graph → Execution** to pause and set session controls for
**Step on CPU…** and Reference CPU captures. Select single, explicit or
automatic placement and serial or concurrent scheduling. List `cpu`
first in **Allowed**. For a GPU export add a catalog entry such as
`gpu:0`, then enter `Main/output=gpu:0` in **Pins**. Separate multiple
pins with commas. Prefix a group name with `group:`. Host shaders need
`cpu`. These settings leave graph and project files unchanged.

**Validate only…** checks the current graph and drawable size without
advancing the displayed frame. Inspect the last accepted pass owners,
waits, copy routes and bytes. **Copy plan** exports the assignment and
target requirements as JSON. Use it as
[execution.json in the CLI](../architecture/render-graph-authoring.md#run-a-trusted-offscreen-capture)
or choose **Replay from clipboard** at the same resolution. Validation
checks the original devices again. Editing any field leaves replay mode.

The inspector shows compilation and pass progress. **Cancel CPU step** keeps
the prior frame and its raw values. Repeat **Step on CPU…** to advance the
same graph's history once. A change of graph, World, camera or drawable size
starts a fresh sequence. A rejected requirement names the pass and a repair.
For example, a hardware inline ray query needs a capable GPU. Select a portable
ComputeBvh or TriangleLoop configuration to run on CPU.

Values come from the graph attachments before the viewer applies exposure,
range mapping or overlays. RGBA8Unorm shows the stored bytes and normalized
channels. Depth32Float shows depth and its exact bits. A display-encoded
target already contains the graph's display transform. Inspect a linear
intermediate to see the values before that transform. Discarded or overwritten
attachments show a reason and a repair in their row. CPU steps also expose RGBA16Float and RGBA32Float values and their stored bits.
The GPU reader cannot copy RGBA16Float directly. For a probe, map the diagnostic range into
an RGBA8Unorm target in the graph and account for its eight-bit precision.
Buffers have no pixel coordinates. Pixel reads run only while paused.

### Why pixels turn magenta

When the World viewport draws a project render graph, magenta pixels are the
graph's failure colour: a sample failed one of its checks, and the pixel keeps the
colour until the camera or scene changes. The viewport's status line names the
check, how many pixels latched it and what to change, for example a shadow-ray
budget that the scene's emissive triangles exceed. Graphs cooked before failure
reasons name nothing; rebuild them. When the status says the reason is
unspecified, a shader set `queries.HasFailed` directly: build the graph, and the
Error List shows a warning at each such line. See
[Explain failed pixels](render-graph-authoring.md#explain-failed-pixels) for the
reasons and how a shader names its own.

### Select and transform objects in the World viewport

Click a visible object's triangles to select it. The hierarchy and Properties
follow the same stable entity ID. Click empty space or press **Escape** in the
idle viewport to clear the selection.
The selected object is marked by its silhouette: a two-pixel line in the selection
amber of the design tokens with a dark casing, drawn over the rendered image so it
stays legible against both bright and dark surfaces. The outline follows the object's
form, not its triangles; it traces the outer rim and the openings through the object,
and leaves out edges that lie inside its own projected area. Selection works with the
inspector hidden. Picking chooses the nearest geometric triangle, including back faces;
texture alpha masks and shader displacement do not alter this editor query.
A click tests triangles only for objects whose mesh bounds its ray enters before
the nearest hit found so far. Those bounds are computed once per published scene.

Choose **Select (Q)**, **Move (W)**, **Rotate (E)** or **Scale (R)** in the viewport
tool menu. With one entity selected, these keys also work while the entity list
has focus. Drag a red X, green Y or blue Z handle. Rotation uses rings. Move
changes the parent-local position, rotation changes the stored Euler degree
component, and scale changes one positive local scale component. Hold **Shift**
for 0.1 metre movement, 15 degree rotation or 0.1 scale-factor increments.
The handles stay 80 logical pixels long at any distance and take their colours
from the `axis.x`, `axis.y` and `axis.z` design tokens, with an X, Y or Z letter
at each tip so colour is never the only cue. Move ends each shaft in a solid
arrowhead and scale in a cube; a small square marks the pivot. Move also has
three small square handles beside the pivot, for the XY, YZ and XZ planes: dragging
one moves along both of its axes at once, following the pointer exactly on that plane,
and each takes the colour of the axis normal to its plane, a little quieter than the
arrows. A plane seen nearly edge-on has no square, so a plane handle is never shown
where a drag would run away. Scale replaces the pivot square with a larger centre
cube: dragging it up and to the right grows every axis by the same factor and down
and to the left shrinks them, never below 1% of the original. Both new handles have a
dark casing under them, thicken or brighten under the pointer like the axes, and win
the pointer over a shaft only where the shaft is not within 4 pixels of it; the centre
cube wins over everything near the pivot. While any handle is dragged a small label
beside the pointer reads the gesture: the distance moved in metres (`X +0.250 m`, or
`X +0.250  Z -0.120 m` on a plane), the angle turned in degrees (`Z +15.0°`) or the
scale factor (`X ×1.25`, or `×1.25` for the centre). **Shift** snaps the number as
well as the object. The label uses the viewport colours, the system fixed font at the
caption size of the design tokens, and is painted text in a label-sized texture, so
the handles remain one batch of triangles; it disappears with the gesture. With a tool
active, the handle under the pointer thickens and lightens and the cursor becomes
an open hand; while a handle is dragged the cursor is a closed hand, that handle
stays highlighted and the other axes fade towards the viewport colour. The half of
a rotation ring behind the pivot is dimmer, so the ring reads as a loop around the
object. A ring segment shorter than one logical pixel cannot start a rotation.
Start on another part of an edge-on ring or orbit the view. Hover is
tracked only while no mouse button is down, costs one handle
projection per mouse move, and is cleared when the pointer leaves the viewport. The
silhouette previews the candidate throughout a drag. The grabbed handle keeps
control when the pointer leaves the image, and the readout stays at the image
edge. Additional pointer buttons and the right-button fly chord are ignored
during the drag. Release the primary button to apply one validated World edit
and refresh the shaded scene. **Undo** restores the entire gesture.

**Escape**, a tool change, a drawable resize, hiding the view, losing focus
or losing mouse capture cancels the candidate and clears the readout. Releases
after cancellation leave the accepted placement and Undo history intact.
**Delete** and **Ctrl+D** use the hierarchy’s delete and duplicate commands
while the viewport has focus. **Save World** persists the accepted placement.

A placement-only edit, from the viewport or from Transform fields applied in the
inspector, does not wait for the level to be cooked again. The editor
derives the presented scene from the current one, replacing only object transforms,
and computes them with the scene cook's own composition, so they equal what the cook
writes bit for bit. Selection, handles and further moves are available at once.
The shaded image updates when the renderer has prepared the moved scene; until then
it keeps the previous frame. The authoritative cook then validates the placement in
the background. It parses the project scene catalog once and verifies the digest of
each artifact the level uses once before assembling the bundle:

- A newer move, **Undo** or **Redo** supersedes a running validation; only the
  latest placement is validated. Returning to the last validated placement shows
  that cook's scene again with nothing left to validate.
- When the cook confirms the placement, the derived scene stays presented. If the
  cooked scene differs (for example because project assets changed on disk), the
  cooked scene replaces it.
- When the cook fails, the last validated scene returns and the status line shows the
  error. The World keeps the edit, as after any failed assembly; **Undo** removes it.
- **Save World** during a validation waits for it, then verifies the scene assets
  and writes the World as it is at that point.
- Edits to a [standalone probe volume](#baking-probe-gi-for-moving-objects) can
  publish while a mesh placement is being validated. Edits that require assembly,
  such as adding, renaming or deleting an entity, stop the running validation
  and assemble the whole level. Selection, handles and World edits wait
  for that assembly, as for a reassembly without a pending placement.
- Opening, creating or importing into a World, a draft preview of inspector fields and
  restoring recovery wait until the validation has finished.

The gizmo composes a placement exactly as the World stores it for the cook, so an
object without a parent stays bit-identical when released. A parent's transform is
composed in double precision by the cook; the gizmo's single-precision composition
of a child can differ from it in the last bits.

Imported scene instances and project preview transform bindings expose these
handles. Other extractors can still select and highlight their objects; they need
an explicit authoring transform binding before the editor can manipulate them.
A multiple selection, unapplied inspector fields or a running scene operation
other than a background placement validation disables transform handles. Axis handles viewed directly end-on are hidden;
orbit to expose them.

As the selection crosses the near plane or a side of the viewport, its visible mesh edges
keep their projected positions. An object wholly behind the eye contributes no outline.
The GPU strokes the boundary of the clipped mask, including a cut through a triangle.
The CPU fallback clips the mesh’s original silhouette segments before projecting their
endpoints into pixels.

The captures below show the same tetrahedron in six positions at two viewport sizes.
The CPU overlay uses selection amber. The Metal test uses red for the stroke and blue
for its casing so the readback can distinguish them. Across both sizes, all 50 sampled
points on surviving mesh edges were within 0.65 pixels of a stroke pixel shared by
both paths. Both behind-eye frames were empty at each size.

![CPU and Metal outline captures at 232×160 and 256×160 for fully visible, near-plane, eye-plane, behind-eye, near-and-right, and right-plane placements](images/selection-outline-clipping.png)

**GPU outline.** While the native shared-device viewport shows a GPU frame of the project
render graph, the selected mesh is rasterized into a mask and a screen-space pass strokes
the mask's boundary into the shown image, so nothing is built from the mesh on the CPU
and selecting a mesh costs one upload of its positions and indices. The mask has no depth
test, so another object in front of the selection does not hide any of the outline. The
two-pixel amber stroke and its four-pixel casing keep their logical width, scaled to the
image's pixels. The snapshot of each graph frame stays clean, and the shown image is a second
display slot with the outline drawn over it; a camera change composes the new frame
the same way, and moving the selection or previewing a drag recomposes the shown frame from
the clean snapshot without waiting for the graph. The outline therefore sits under the
Qt overlay: transform handles, including their casings, draw over it.
If the GPU rejects the mesh or an outline draw fails, the viewport falls back to the
CPU outline until the device restarts. The renderer part is
`SelectionOutlineRenderer` in the renderer module, described in
[Renderer systems](../architecture/renderer-systems.md#selection-outline-on-the-gpu).

**CPU outline.** The software readback, built-in preview and browser views, and any frame whose
camera is unknown, build the outline on the CPU from a cached edge adjacency of the selected mesh,
built once per scene and mesh, with vertices at one position welded. Each update
transforms the vertices, keeps the edges between a front-facing and a back-facing
triangle plus open edges, and drops those with the object on both sides in a
half-resolution coverage mask of its front-facing triangles. Meshes above 200,000
triangles are marked by their bounding box instead. Triangle winding must be
consistent, and another object in front of the selection does not hide any of the
outline.
The native shared-device viewport and native readback fallback show the same
selection overlay. The shared-device presentation uploads batched stroke geometry
directly to the Qt scene graph; highlighting does not rasterize or upload a
viewport-sized overlay texture. Camera and gesture changes are projected once
per Qt frame, and the readback presentation draws the same strokes in one batch.
CPU profiling includes `EditorObjectOverlayBuild`, `EditorObjectOverlayUpload`
and `EditorObjectOverlayPaint` to distinguish these costs, and `EditorSilhouetteBuild`,
`EditorSilhouetteExtract` and `EditorSilhouetteCoverage` for the CPU outline.

The browser editor shows the same overlay, with the same picking, transform handles
and drag readout. Its engine canvas, WebGPU or WebGL 2, covers Qt's own canvas, so a
second transparent 2D canvas sits above it on the same rectangle and lets pointer
input through to Qt. The browser paints the overlay with the readback
presentation's painter at the screen's pixel ratio, but only over the rectangle
the outline, handles and readout cover. It copies that rectangle into the canvas
after clearing the one painted before. The browser repaints only when the overlay
changes, a new frame arrives or the viewport is resized. It uses the CPU outline;
the GPU outline needs the project render graph's display frames, which the
browser editor does not use.

To compare the old painted texture with the batched geometry, build the optional
`ludus_viewport_overlay_benchmark` target in a native editor build with tests enabled.
Run `apps/editor/ludus_viewport_overlay_benchmark` from that build directory on a
desktop display. It renders the same 36,000 strokes at 1280 × 720 logical pixels
through both paths, checks for highlighted pixels, and prints JSON with the median
and maximum presentation intervals over 30 frames after warm-up. Vsync, window
visibility and device pixel ratio affect this comparison; it is an overlay fixture,
not a measurement of an entire project's frame time.

Alt/Option-drag orbit, middle-drag pan, right-drag navigation and Play input keep
their existing behavior. Q/W/E/R choose tools only while the editor camera is not
flying; the fly movement keys keep working while the right button is held.

### Hide and show entities

Click the eye at the right of an entity row to hide that mesh, and click it again
to show it. The click changes only that row; it does not select the row or frame
the entity. To hide or show several entities, select them and choose **Hide** or
**Show** from the entity list or viewport context menu. **Show** appears when any
selected entity is hidden, so one command brings back everything it hid. An
imported mesh also has a **Visible** checkbox at the top of its Renderable section
in Properties. Every change is one undo step ("Hide Entities" or "Show Entities")
and is saved with the World.

Visibility is authored content, not an editor view setting. A hidden mesh is left
out of the cooked level, so it is not drawn in the viewport, in Explore as Player,
in Play or in an exported scene. Rows of hidden entities keep their place in the
list with quieter text and a crossed-out eye.

- **Children.** Hiding an imported mesh also hides every mesh parented to it. Their
  own settings are kept, so showing the parent shows them again. A row hidden by its
  parent shows a crossed-out eye whose tooltip names that parent; clicking it names
  the parent in the status line instead of changing anything.
- **Collision.** A hidden mesh does not collide. Its Static Collider stays attached
  and works again when the mesh is shown.
- **Fixture lights.** A point or spot light attached to a hidden fixture mesh is
  hidden with it, because the light is placed in the fixture's frame.
- **What can be hidden.** Imported meshes and entities with a Renderable mesh. Switch
  lights with the [Lights list](#switching-lights); a light, player, terrain or
  empty entity has no eye.

A Renderable entity stores its visibility in the Renderable component's own
`visible` property, the one a project's preview binding maps (see
[Project-owned preview bindings and assets](#project-owned-preview-bindings-and-assets)).
An imported mesh in a default World uses the same property of its
[canonical Renderable record](#imported-mesh-records). An imported mesh saved in
an entity-level `scene` member (a custom-schema World, or a World saved by an
earlier Editor) stores `"visible": false` on its entity record instead, beside
`id`, `name`, `components` and `scene`. There a visible mesh has no member, so
a World that hides nothing keeps its earlier bytes.

### World viewport navigation

The World hierarchy scrolls when the available dock height cannot fit its entity
list and commands. **Import report**, beside the World path, opens the full stored
report in the scrollable inspector; opening it does not reduce viewport height.
The import confirmation preview remains visible before an import is accepted.
**Choose environment…** selects a latitude/longitude lighting image inside the
scene's source folder and reruns that preview. **Use source lighting** clears the
selection. The accepted cooked World retains the selected lighting. For Intel
Sponza, select its bundled `textures/kloppenheim_05_4k.hdr`; its glTF's punctual
lights have zero intensity. See [companion lighting environments](best-effort-scene-import.md#selecting-a-companion-lighting-environment)
for orientation, provenance, reimport and raster visibility limits.

Before a scene is created or imported, the viewport shows a navigable coordinate
grid using the editor camera, without starting a GPU session or adding World
objects. Perspective views show the XZ ground plane and red X, green Y and blue Z
axes. Orthographic views use the closest XY, XZ or YZ plane and scale the grid
with the visible span. Perspective grid spacing follows the camera height and
viewing angle above or below the ground. Changing selection alone keeps the grid
and axes steady. The caption reports the spacing in world units. The
empty view supports the same orbit, pan, look, fly and dolly gestures below.
The grid stays visible after a scene is loaded. It draws in the same raster pass,
tests against scene depth, and leaves the depth buffer unchanged. Geometry in
front hides grid lines; geometry behind remains visible between them. The guide
is excluded from saved Worlds, scene bounds and shadow-caster geometry. The empty
view and rendered view share one grid layout. Render-graph attachment views show
the grid only where their raster pass draws it; offline reference captures omit it.

The viewport toolbar’s size menu, beside the shading selector, sets the shape and
resolution of the rendered image without resizing the panel:

- **Fill** (default) uses the whole viewport at its physical pixel density.
- **Logical** (desktop) fills the panel with one scene pixel per logical pixel.
  On a 2× display a 960 × 540 panel requests 960 × 540 instead of 1920 × 1080.
  This can make navigation smoother at the cost of fine detail. The toolbar and
  orientation widget keep their display density. Return to **Fill** to inspect
  fine edges, or choose a fixed size for an exact screenshot with the default
  graph. See [World viewport density](runtime-profiling.md#world-viewport-density).
- **16:9**, **16:10**, **21:9**, **4:3**, **1:1** and **9:16** (portrait) show the
  largest centred frame of that shape at the viewport's own pixel density.
- **720p**, **1080p**, **1440p** and **2160p** render exactly 1280 × 720,
  1920 × 1080, 2560 × 1440 and 3840 × 2160 pixels and scale the image to fit the
  panel, so resizing the panel or moving between displays does not change the
  rendered resolution. Hover a menu item for its exact size.

Dark bars with a thin outline fill the area outside the frame; navigation gestures
work over the bars as well. The chosen size is the drawable the viewport requests, so
a project graph whose **OutputSize** follows **Viewport pixels** receives it, and Play
in the viewport sends it to the game as its window size. The
[earlier built-in viewport profile](#earlier-built-in-viewport-profile) still caps
its own image at 1024 pixels on the longest edge. The Stats
overlay's resolution line shows what was rendered. The size is saved with viewport
navigation; older preferences, and unknown saved values, open in **Fill**.

The toolbar's **View** menu switches the editor camera between **Perspective** and
**Orthographic**, or snaps it to an orthographic **Top**, **Bottom**, **Front**,
**Back**, **Right** or **Left** view along a world axis (the world is Y-up; Front
looks along −Z). Axis views keep the pivot and the visible size there, and move the
eye outside the scene bounds so no geometry is clipped. The button names the current
view; after orbiting away from an axis it reads **Orthographic**. Top and Bottom
stop 0.1° short of vertical so orbiting continues smoothly from them. Panning in an
axis view (middle drag, or Shift+Alt/Option+left drag) moves the camera only in the
plane across the viewed axis: XZ in Top and Bottom, XY in Front and Back, YZ in Right
and Left. The camera and its orbit pivot keep their coordinate along that axis. Choosing
**Perspective** again restores the field of view and the same framing at the pivot.
**FOV**, near the bottom of the same menu, sets the perspective vertical field of view
from 1° to 120°; it is disabled in orthographic views. Like other navigation, these detach an authored camera,
never edit it, and are saved with viewport navigation.

The **Look** multiplier, below **FOV** in the **View** menu, controls mouse sensitivity for right-drag
look and Alt/Option orbit, from **0.1×** to **4×** (default **1×**). Lower it for
finer aiming. It is saved with viewport navigation; changing it preserves the
current camera pose and does not change pan, dolly or keyboard movement speed.

The **Fly** multiplier, below **Look**, ranges from **0.01×** to **100×**.
At the default **1×**, keyboard flight moves at **3 m/s**. Selecting or framing
an entity leaves this speed unchanged.
While the right mouse button is held, each wheel notch forward multiplies it by
1.25 and each notch back divides it by 1.25, so a notch back undoes a notch
forward exactly; a high-resolution trackpad scrolls through the same scale in
finer steps. The viewport shows the new value, such as **Fly speed 2.44×**, over
the frame for a moment, and **Shift** still quadruples the speed while held. The
multiplier is saved with viewport navigation and can be typed exactly in the menu.
On macOS, right-drag uses relative mouse/trackpad motion without repeatedly
recentering the cursor. Releasing the button, pressing Escape, losing focus or
hiding the viewport releases capture. If native capture is unavailable, dragging
continues within the pointer's available screen area.

**View → Antialiasing** controls the [built-in raster preview](#earlier-built-in-viewport-profile).
**Off** shows the unfiltered raster image, **Fast** uses a short FXAA edge
search, and **Balanced** searches farther along visible edges. The choice is
saved with viewport navigation and defaults to **Fast**. To compare the modes
on a native World, choose a [built-in debug view such as Debug:
Albedo](render-graph-authoring.md#world-viewport-output-selector). **Final
output** and **Play This World** follow the active render graph's
[Antialias node](render-graph-authoring.md#antialias-raster-output) instead,
which the engine default sets to **Fast**. To change it, customize the default
graph and edit the node's **Mode** on the graph canvas.

The editor owns a separate camera controller and publishes a validated C0
pose/lens sample to the renderer. Navigation never changes an authored camera,
World Save/Undo history, or simulation state. Starting navigation from an
**authored camera** adopts its currently visible pose and lens, including roll;
it does not jump back to an old editor orbit. The first nonzero gesture detaches
that preview. Zero-motion input leaves the selected camera unchanged.

| Input, with the viewport focused | Action |
| --- | --- |
| Right-drag | Look around from the current eye: horizontal motion yaws about world up; vertical motion pitches about camera right |
| Hold right mouse + WASD | Fly forward/backward and sideways |
| Q / E while flying | Move down/up along world Y |
| Shift while flying | Four-times movement speed |
| Wheel while holding right mouse | Speed flight up by 1.25× per notch forward, or slow it down by the same factor per notch back, without dollying; the new multiplier shows over the frame |
| Alt/Option + left-drag | Orbit around the current focus pivot |
| Middle-drag or Shift + Alt/Option + left-drag | Pan in the camera plane |
| Wheel / high-resolution trackpad scroll | Proportional dolly; orthographic views change visible span |
| F, with the viewport or the World hierarchy focused | Frame the selected rendered World entity |
| Double-click a rendered entity in the native viewport or its row in the World hierarchy | Move the editor camera to frame that entity |
| Numpad 7 / 1 / 3 | Orthographic Top / Front / Right view; add Ctrl (Command on macOS) for Bottom / Back / Left |
| Numpad 5 | Switch between perspective and orthographic projection |
| Home / **Frame all visible objects** | Fit all extracted visible geometry |
| Shift+Home / **View → Go to start view** | Return to an imported scene's [start view](#scene-start-view) |
| Escape, right-button release, focus loss or hiding the viewport | Stop fly movement and release mouse capture |

Plain left-drag is reserved for selection/tools. Selection, gizmo drags and
terrain brushes work from distant cameras too; tests cover up to 5 km from the World
origin. If the viewport cannot turn a click into a ray from the current camera, it says
**Cannot pick from this camera position. Press Home to frame all.** at the pointer and
keeps the selection.

![The label at the pointer when a click cannot become a ray: Cannot pick from this camera position. Press Home to frame all.](../assets/editor/pick-ray-unavailable.png)

Double-clicking empty space leaves the camera in place. An absent, hidden or non-renderable selection makes
**F** a no-op. Framing uses transformed mesh bounds, fits both viewport axes, and
preserves orientation. Pan uses the current lens, orbit distance and drawable
height, so resizing and display scaling do not change the intended displacement.
Fractional pointer/scroll input is retained rather than rounded to mouse notches.
The controls hint stays visible above the image. On a Mac trackpad, hold Option
while clicking and dragging to orbit, add Shift to pan, and use two-finger scroll
to dolly. These gestures do not require a secondary or middle button. **Frame all**
beside the shading selector fits the scene without a Home key. Fly/look still
uses a held secondary click (including macOS Control-click) and WASD/QE.
On Cocoa and X11, fly look recenters the captured pointer and restores its starting
position on release. Wayland forbids pointer warping through this Qt API, so it
uses the delivered drag motion; continuous look at the screen edge still needs a
compositor-supported relative-pointer integration.

Orbit distance, from the camera to the point it turns around, is independent of the
scene radius. The numerical safety range
is `0.000001`–`10000000` world units, with origin-zero camera coordinates bounded
to `10000000` units per component; rejected updates preserve the accepted camera.
Framing/dollying adapts the perspective near plane for close inspection. The
**Camera and diagnostics** controls expose it as **Orbit distance**. It does not focus
the lens; that is the [World camera's focus distance](#edit-the-worlds-camera). Project
preferences retain the owning camera pose/lens and pivot distance. Existing
orbit-only preferences are migrated on load.

This is editor navigation using C0 fixed publications, not an implementation of
the proposed C1 director, transitions, damping, or C2 collision. Mouse displacement
is applied once per event; fly movement integrates presentation elapsed time and
caps a single update at 100 ms rather than integrating the entire duration of a UI
stall. Navigation
continues to use the current project's extracted World and existing GPU frame
ownership; pending or failed scene preparation retains the last drawable view.

The control vocabulary is adapted from Epic Games' [Viewport Controls](https://dev.epicgames.com/documentation/en-us/unreal-engine/viewport-controls-in-unreal-engine).

#### Orbit and fly journey qualification

This record qualifies one combined journey with the controls above: inspect a
closed object, travel through a doorway and inspect a second object. Colin Ware
and Steven Osborne compared object inspection and interior travel as distinct
camera tasks in [*Exploration and Virtual Camera Control in Virtual Three
Dimensional Environments*](https://scholars.unh.edu/ccom/915/) (I3D ’90,
pp. 175–183). Their apparatus used a six-degree-of-freedom controller; this
record uses Ludus's mouse, keyboard and trackpad controls.

**Fixture.** Open a writable **live-edit-game** sample and open
`authoring/navigation-room.world.json`. It uses only the sample's cube mesh and
flat tints, so it is redistributable with the sample:

| Entity | Purpose |
| --- | --- |
| Floor, four walls, **Divider west/east**, **Doorway lintel** | A 12 × 16 m room split at z = 0. The doorway is 2 m wide and 2.5 m high (x −1…1, y 0…2.5). |
| **Crate** and red **Crate mark** | A closed 1 m box in the outer room at (0, 0.5, 4). The mark is on the face toward the doorway, hidden from the authored camera. |
| **Plinth** and blue **Plinth mark** | A 0.8 × 1.2 × 0.8 m plinth in the inner room at (2.5, 0.6, −4.5). The mark is on the face away from the doorway. |
| **Inspection camera** | A perspective authored camera at (0.8, 1.7, 7.4), pitched down 12° and rolled 18°. |

**Journey.** Use **Viewport → Camera and diagnostics → View through** to look
through **Inspection camera**, with the Properties window hidden. Then:

1. Select **Crate** in the World hierarchy and frame it (**F**). Scroll in once,
   then orbit until the red mark is in view.
2. Hold the right button, aim at the doorway, scroll once to raise the fly speed,
   and fly through with Shift+W.
3. Select **Plinth**, frame it and orbit until the blue mark is in view.
4. Fly back through the doorway, stop with Escape, and frame **Crate** again by
   double-clicking its row.

The editor test *Orbit and fly journey inspects two marked objects through a
doorway without editing the World* (`[journey]`, in `ludus_editor_tests`)
replays this journey with Properties hidden, once with mouse input (wheel
notches) and once with trackpad input (pixel scrolling; Option-drag and a
secondary click arrive as the same Alt-drag and right button). It replays the
journey closed-loop, as an author would: it drags until the mark passes a
visibility test (on the mark's side of its object, inside the frame, with no
other object on the line of sight) and aims until the doorway centre is within
1°. It skips on Windows and X11, where the shown viewport warps the native
cursor during look and flight and the native moves would mix with its injected
input. It also checks:

- A zero-motion Alt press keeps the authored camera attached. The first orbit
  drag detaches it about the camera's own focus point, without a jump, and keeps
  its roll.
- Framing places the orbit pivot at the object's centre and fits every corner.
  Dolly and orbit keep that pivot.
- Losing focus during a right-drag cancels the look; pressing the button again
  recovers focus and control. Escape stops flight with W still held and keeps
  the selection. The wheel changes fly speed without dollying while the right
  button is held.
- The flight crosses the doorway plane inside the opening and never enters a
  divider or lintel.
- The World draft, its undo history and the saved file stay unchanged. Viewing
  through the authored camera again, and reloading the saved file, give the same
  authored pose and lens.

Set `LUDUS_EDITOR_NAVIGATION_RECORD` to a folder to write each device's
measurements (`orbit-fly-mouse.json`, `orbit-fly-trackpad.json`): input events,
reframes, turnarounds, recovery gestures, unintended mode switches, the doorway
crossing point, roll and orbit distance for each leg.

**Observations (2026-12-06, macOS, synthesized input).**

Mouse and trackpad replays gave the same counts, because both paths reach the
viewport as the same Qt drag events and differ only in wheel units.

| Leg | Events | Reframes | Turnarounds | Recovery gestures | Unintended mode switches | Result |
| --- | --- | --- | --- | --- | --- | --- |
| First orbit drag from the authored camera | 5 | 0 | 0 | 0 | 0 | Detached about its 10 m focus; eye moved 0.17 m; roll kept |
| Inspect **Crate** (F, one scroll, orbit) | 16 | 1 | 0 | 0 | 0 | Mark identified after 110° (11 drags) |
| Fly into the inner room | 21 | 0 | 2 | 1 (after focus loss) | 0 | Aimed in 10 drags; crossed at (0, 1.25, 0); no wall entered |
| Inspect **Plinth** (F, orbit) | 13 | 1 | 0 | 0 | 0 | Mark identified after 90° (9 drags) |
| Fly back, stop with Escape | 16 | 0 | 0 | 0 | 0 | Aimed in 8 drags; crossed at (0, 1.25, 0) |
| Inspect **Crate** again (double-click row) | 5 | 1 | 0 | 0 | 0 | Mark in view after one 10° drag |

- **Focus defect, fixed.** After clicking an entity's row, keyboard focus stays in
  the World hierarchy. **F** then ran the list's type-ahead search: with **Crate**
  selected it selected **Floor** and did not frame anything. Deterministic
  sequence: open the fixture, click **Crate** in the hierarchy, press **F**. The
  hierarchy now handles **F** like the viewport, as it already handled the
  Q/W/E/R tool keys. The journey test fails without this change.
- **Roll persists.** The authored camera's 18° bank stays through framing, orbit,
  look and flight, because framing keeps the orientation and look and orbit turn
  about world up and the camera's own right axis. This follows the documented
  contract that detaching keeps roll. It makes vertical look slant: aiming at the
  doorway took two direction reversals that a level camera did not need on the
  return. No control levels the horizon except the axis views. Whether authors
  need one is a question for the human trials; it is not changed here.
- **Hint coverage.** **Navigation help** names orbit, pan, scroll, right-mouse
  look, WASD/QE flight, flight speed, F and Home. It does not mention Shift to
  fly faster, Escape, or that navigating detaches a **View through** camera.
- **Cancellation.** Focus loss during a right-drag stops look until the button is
  pressed again; that press also returns keyboard focus to the viewport. Escape
  stops flight with W still held and keeps the selection.
- **The saved camera is unchanged.** No player app reads World camera entities
  today: the first-person player starts from its spawn and the World demo
  computes its own camera. The check therefore reloads the saved file through
  the native editor's World loader and compares the camera with the one first
  loaded.

**Change warranted.** The hierarchy **F** fix only. The replay showed no
recurring failure that would justify an explicit mode or pivot cue.

**Human trials.** The replay does not substitute for authors using physical
devices. Run the journey above with a wired mouse and with a macOS trackpad, in
both directions, and record for each run: task completion, turnarounds,
reframing actions, unintended mode switches, and which controls the author
found from the **Navigation help** hint. Test an explicit mode or pivot cue only
if those runs show a recurring failure. These runs have not yet been recorded.

### Plan a World on the map

**Map**, in the World header beside the viewport menu, shows a scaled top-down
plan of the open World beside the 3D viewport. The map is another view of the
same World document, not a copy:

- Selection is shared. Click a feature on the map to select it in the hierarchy,
  the 3D viewport and Properties. Selecting in either of those highlights it on
  the map.
- Edits go through the World's one history. Undo and Redo work from either view.
  **Save** writes map edits with the rest of the World.
- The map keeps its own extent. Walking, framing in 3D and returning do not
  change the map's centre, scale or selection.

The plan is drawn with north (−Z) up and east (+X) to the right, in metres.
World X and Z are used without a flip, so negative coordinates lie left of and
above the origin. A compass, a scale bar of a round metric length, and a legend
of layers and ground heights stay in the corners. The caption names the centre,
the metres per pixel and the state of the ground summary.

Each layer has its own marker shape as well as its own colour, and the legend shows
it: a cross for Terrain, a square for Objects, a circle for Lights, an arrowhead for
Players and a diamond for Other. A player's arrowhead points the way Play starts
looking, from the First Person Player's Transform. The map shows that direction only;
turn the player in Properties or with the 3D viewport's Rotate tool.

![World Map markers before and after: two player starts now point west and south-east, and each layer has its own shape](../assets/editor/world-map-markers.png)

| Gesture | Action |
| --- | --- |
| Click | Select the feature or area under the pointer. When more than one lies there, a menu lists each by layer and name; choose one. Clicking empty ground clears the selection. |
| Drag the selected feature | Move it across the plan as one **Move Entity on Map** edit. Its height and rotation stay unchanged. |
| Drag elsewhere, or middle drag | Pan. |
| Wheel, `+` / `-` | Zoom around the pointer or the centre, from 1 cm to 1 km per pixel. |
| Arrow keys | Pan by a quarter of the view. |
| `Home`, **Frame All** | Fit every feature and area. |
| `F` | Fit the selection. |
| `Escape` | Cancel a drag, then leave **Outline Area**, then clear the selection. |
| Right-click | **Walk Here**, **Show in 3D**, **Frame All**, and **Rename Area…** or **Delete Area** on an area. |

**Layers** turns the Ground, Terrain, Objects, Lights, Players, Other and Areas
layers on and off. Hidden layers are skipped by picking as well as drawing.
The Areas layer also hides area outlines in the 3D viewport. The other layers
change only the map: the 3D viewport keeps drawing what Hide and Show leave in
the World. Entities hidden with **Hide** stay on the map, dashed and translucent,
so they can still be picked.

**Outline Area** drags a named rectangle on the plan. Each area is an undoable
**Add Map Area** edit with a stable UUID, saved in the World's root `mapAreas`
array as `{"id", "name", "minimumX", "minimumZ", "maximumX", "maximumZ"}` in
metres. A World
holds at most 256 areas, each name 1–128 UTF-8 bytes, each edge finite within
±1,000 km and each side at least 10 cm. Opening a World with an invalid area
names the record and what to change. Rename and Delete are their own undoable
edits. Areas need a default World; a project-schema World refuses them and
explains why. Areas are outlined in the 3D viewport too. **Show in 3D** on the
map toolbar frames the visible plan extent in the 3D viewport; on an area's
right-click menu it frames that area. The scene's height range sets the vertical
framing.

The Ground layer samples built-in Terrain heights over the visible extent only,
on a worker thread, at most 256 × 256 samples, one per 3 map pixels. Its work
therefore follows the map's size, not the World's extent or resolution. A pan,
zoom, resize or edit cancels a running summary. A result that finishes after a
newer request is discarded. The last summary stays drawn at its own extent until
its replacement is ready:

- Places without terrain are hatched and listed as **No terrain** in the legend.
  A surface at height 0 is coloured as a height, not hatched.
- A summary made before the latest edit has a dashed warning border and the
  caption reads stale until the new one arrives.
- The browser editor has no worker threads and computes the summary on the GUI
  thread, with the same bounds.

The summary shows terrain heights only; it does not certify that a place is
walkable.

**Walk Here** starts **Explore as Player** at the chosen plan point with the
World's First Person Player's camera and speed. The player stands on the highest
Static Collider surface below the point, found by dropping the player's collision
box from above the scene. If the point is blocked, the walk starts at the nearest
clear standing place within a few metres. The spawn is not edited: Play still
starts at the authored First Person Player. **Escape** returns the 3D viewport to
its editor camera. Walk Here explains each refusal in the map's status line and
names the repair:

- the World has no First Person Player;
- the viewport is paused or has not yet published Static Collider changes;
- nothing has Static Collider;
- nothing walkable lies below the point;
- no clear standing place lies nearby.

Map actions that are refused report the reason in the map's status line, as
well as in the editor status bar. Refusals include applying or resetting pending
Properties edits, waiting for preparation, or selecting a single object. The
map needs Properties for none of its operations.

Limits of this version:

- Imported meshes and World primitives in a parent's frame move only with the 3D viewport's
  Move tool, which applies the parent's rotation. The map names that tool when
  it refuses.
- Footprints of imported meshes come from the presented viewport scene, so they
  follow an edit once the viewport publishes it.
- Streaming cells and their residency are not shown. The cell inspector
  ([#3457](https://github.com/The-Ludus-Project/Ludus/issues/3457)) owns them.
  Per-mode editing tools belong to
  [#3473](https://github.com/The-Ludus-Project/Ludus/issues/3473).

The design is [Map and landforms](../architecture/world-building.md#map-and-landforms).

### Audience tasks and acceptance cases

| Consumer/task | Supported path and observable acceptance |
| --- | --- |
| Beginner follows a starter | Open the shipped textured cube, preview, edit a named position field, Apply, Save and Undo. Navigation never dirties the document; required transforms already exist. |
| Unity/Unreal/Godot user blocks out a scene | Add Renderable to an entity, assign declared mesh/texture, adjust XYZ rotation and positive scale, then frame all or select a camera. Asset IDs and camera selection survive unrelated edits. |
| Artist/designer/audio/localization contributor reviews content | Mesh/color-texture choices use the existing typed inspector; non-rendering entities remain part of World. Edit visible/tint or camera framing without a compiler/toolchain command. Pending inspector text is never silently treated as applied geometry. |
| Professional integrates a bounded project scene | Bind existing project component/property IDs, use indexed XYZ/UV meshes and sRGB PNG color textures, and check lens/capacity errors before publication. No glTF/FBX importer or production-scale scene claim is implied. |
| Engine engineer owns a custom world | Supply the explicit semantic mapping below. No C++ component layout is guessed, no ECS storage is borrowed and no project library is loaded. Runtime extraction remains game-owned. |
| Rendering researcher compares visibility | Use the copied submitted/visible/culled/draw counts, authored-camera trace and reference mode. Reference disables CPU culling/sorting/instancing, while normal GPU clipping still applies. This is inspection, not a profiler or lighting/shadow workbench. |
| QA tests broken inputs and lifecycle | Corrupt JSON/PNG/indices, retarget a path, change lens ordering, close during a load, switch documents, resize and reopen. Failures preserve authoring data; stale workers cannot publish and stale preview feedback stays visible. |

These are designed acceptance scenarios and automated/native checks, not
representative-user interview evidence. Native frame acceptance and existing
renderer pixel tests serve different purposes; offscreen widget tests do not
prove displayed GPU pixels, pointer interactions, IME or screen-reader behavior.

### Project-owned preview bindings and assets

The source root supplies `authoring/render.preview.json`, a strict version-1
object containing `schema` equal to the World schema ID, `transform`, `renderable`,
`camera`, `meshes` and `textures`. Each semantic role is an object with a
`component` ID and `properties` map. Component and property IDs may be renamed:
the map keys below are semantic names; the map values are project property IDs.
The `camera` role may be `null` when the project uses editor orbit only.
An optional `light` role maps an authored photometric component, and an optional
`luminaire` role maps a panel luminaire; absent or null keeps older descriptors
valid. An optional `analyticSurface` role maps an [analytic surface](#place-analytic-surfaces).
The Editor adds that component to its built-in schema only, so a project that supplies
its own schema, including a copy of the built-in one, either declares the component or
leaves the role out.
Unknown fields, duplicate keys, missing/duplicate mappings and wrong property
types reject. The shipped descriptor is a complete example.

| Role | Required semantic map keys and property types |
| --- | --- |
| transform | `x`, `y`, `z`, `rx`, `ry`, `rz`, `sx`, `sy`, `sz`: number. Translation uses world units; rotations use degrees, applying X then Y then Z; scales are positive. |
| renderable | `mesh`, `texture`: asset; `visible`: boolean; `r`, `g`, `b`: number in [0,1], interpreted as linear tint. Empty texture selects flat color; visible renderables require a mapped mesh. Optionally `coverage`: coverage, which opts the project in to [masked coverage and per-draw values](#masked-coverage-and-per-draw-values). |
| camera | `projection`: enum with supported values `perspective`, `orthographic`, `infinite`; `fov`, `span`, `near`, `far`: number; `follow`: entity. Empty follow is fixed; nonempty follow resolves a transformed target through C0's immediate orthographic XY recipe with zero offset. |
| light | `kind`: enum (`point`, `spot`, `directional`); `enabled`: boolean; `r`, `g`, `b`: number in [0,1] linear hue; `intensity`: number in [0,1000000], candela for point/spot or lux for directional; `range`: number in [0.01,1000000] metres; `innerAngle`, `outerAngle`: number in degrees, 0 ≤ inner < outer < 90. |
| luminaire | `enabled`: boolean; `halfExtent`: number in [0.001,1000] metres; `radianceScale`: number in [0,1000000]; `beamWidth`: number in [0.001,1]; `beamSteering`, `beamSpread`, `beamTwist`: number in [0,2]. See the [slice-sampling-luminaire template](render-graph-authoring.md#sample-a-directional-luminaire-with-slice-sampling) for their meaning. |
| analyticSurface | `shape`: enum (`sphere`, `plane`, `halfPlane`); `enabled`: boolean; `r`, `g`, `b`: number in [0,1] linear base color; `metallic`: number in [0,1]; `roughness`: number in [0.045,1]. |

Renderable/camera/light/luminaire entities must also have the mapped transform
component. A luminaire, like a light, requires unit scale and emits along -Z; its
tile columns run along +X. At most 8 enabled luminaires are admitted.
Lights require unit scale and use -Z forward; position and rigid rotation update
authored lighting, with persistent World entity IDs identifying the source. Disabled
lights are omitted without removing their authored component; the World's
[Lights list](#switching-lights) switches them as well. The shipped schema
includes an optional Light component, which users attach explicitly. Camera
rotation is rigid, +Y up and -Z forward; XY follow requires identity rotation.
Other entity components remain untouched. Camera selection uses the persistent
World ID and falls back visibly to editor orbit when the selected camera is removed.

A renderable may also map `metallic` (0 to 1) and `roughness` (0.045 to 1) to number
properties of its component. Each is optional: an unmapped property draws as metallic
0 and roughness 0.5.

#### Masked coverage and per-draw values

A renderable may carry an optional `coverage` object. It tells the viewport's
render graph how to cover the object, and gives the per-draw uniform values the
graph's techniques read. A World that uses the built-in schema has the field
already. A project schema opts in by declaring a `coverage`-type property on its
renderable component and mapping it as `coverage` in the descriptor's
`renderable` role:

```json
{"id": "coverage", "label": "Coverage", "help": "", "unit": "",
 "type": "coverage", "default": {"mode": "opaque"}}
```

A World saved under a project schema without that property still rejects the
field. In either case the value looks like this:

```json
"renderable": {
  "mesh": "cube", "texture": "", "visible": true, "r": 1, "g": 1, "b": 1,
  "coverage": {"mode": "masked", "values": {"Threshold": 0.25}}
}
```

- `mode` is `opaque` (the default without the field) or `masked`. A masked
  object is drawn only by the graph's authored `DefaultStaticMasked`
  techniques, as described in [Masked coverage](render-graph-authoring.md#masked-coverage).
  A graph without one shows the object in the diagnostic colour.
- `values` maps uniform field names to a number, or to an array of one to four
  numbers for a `Float2` to `Float4` field. A name is a field ID, such as
  `Threshold`, when only one of the graph's uniform schemas declares it.
  Otherwise use `Schema.Field`, such as `Mask.Threshold`. Values the graph does
  not read are ignored, so one World can serve several graphs. At most 16
  values are admitted.

The viewport matches the names against each generation's resource names file,
`<package>.lurgrt.resources.json`, which lists its uniform fields. Every object
a graph draws needs a value for every field the graph reads, opaque objects
included. When some are missing, the viewport keeps the shown frame and names
the objects and fields. To fix it:

1. Choose **Add values…** beside the viewport, or activate the error in the
   **Error List**.
2. The confirmation names the fields and objects. Choose **Add values** to give
   each object the missing fields, set to 0, as one undoable World edit. An
   object without `coverage` gets an opaque one. A value with the wrong number of
   components is replaced, and the confirmation says how many.
3. If the graph failed as a replacement for the shown one, the viewport stages
   it again.

Then set the real values in the inspector. The **Renderable** section shows a
**Coverage** choice (Opaque or Masked) and one field per component of each
authored value. Save the World to keep the edit. An old cook whose names file
lists no uniform fields asks you to recook the graph instead. The renderer side
of this lookup is
[`RenderGraphActivation::AdmitNamedUniforms`](render-graph-authoring.md#runtime-generations-and-activation).

Each of the graph's techniques draws at most 16 distinct combinations of
per-draw values; objects with equal values share one. When a World uses more,
the viewport keeps the shown frame and names the technique, the limit, how many
objects use further combinations and the first of them. Give those objects the
same values as other objects until at most 16 combinations remain.

`meshes` and `textures` are arrays of `{ "id": "...", "path": "..." }` entries.
IDs must already be declared in World schema assets with kind `mesh` or `texture`.
Paths are normalized project-relative regular files; traversal, absolute paths,
symlinks and unreadable files reject. Mesh files are strict JSON objects with
`version: 1`, `positions` (XYZ arrays), matching `uvs` (top-left XY arrays) and
triangle-list `indices`. Each index must be a nonnegative integer JSON token within the vertex array
(decimal/exponent indices are not accepted). An optional `normals` array gives each
position one XYZ direction for smooth shading; the Editor normalizes it. Without
`normals`, Lit viewports shade each triangle flat.
Meshes have at most 4096 vertices/12288 indices and a 1 MiB file limit. PNG color
textures have a 4 MiB file limit, at most 2048 pixels per axis, one initialized
mip and nearest/clamp sampling; bytes are interpreted as sRGB with opaque output.
PNG profiles do not select another render color space in this adapter.

The adapter validates at most six declared meshes/eight textures and eight
distinct combinations of texture, tint, metallic and roughness (identical surfaces are shared), within the renderer's fixed material-version budget.
World retains its 128-entity bound. Positions, transformed vertices and numeric
extraction are bounded to ±1,000,000. Resource admission can fail earlier on a
particular device; file/schema validation does not promise GPU availability.
It validates every declared preview asset, including unused entries.

The sample cube mesh, texture and rendering World are editor authoring examples;
they do not drive live-edit-game's runtime. High-resolution bake authoring,
masked/painter surfaces, UV/sampler/mip editing, mesh importers, viewport picking,
transform gizmos, hierarchy/prefabs and browser rendering remain later slices.

## Project-owned 3D levels and reference import

Use **World** for scene placement and gameplay authoring. There is no separate
**3D Levels** tab. The cooked-scene importer and renderer are services beneath
World; they do not expose another object hierarchy or authoring document.

1. Create a project or open an existing project. Missing/stale SDK setup is
   reported by the normal project checks; explicit **Repair** owns setup changes.
2. In **World**, choose **World ▾ → New World…** or **Open World…**, using a
   project-contained `.world.json` path, for example `scenes/main.world.json`.
3. Choose **World ▾ → Import scene…** and select `scene-v4.pbrt` from the supplied
   staircase2 reference directory. Import cooks assets into the project. The
   admitted instances join the current World's entity list in one undoable edit,
   and the viewport shows the scene from its own camera (its
   [start view](#scene-start-view)).
4. Select an imported entity. In a built-in World, its **Renderable** section
   shows the mesh and material binding and edits local position in metres,
   rotation in degrees, and positive scale. World-created meshes use the same
   section for their project mesh, optional texture, linear tint and visibility.
   Gameplay fields and **Add Component** are in the same inspector. **Apply Changes** validates
   placement, name and component values together. Valid draft fields update the
   embedded viewport before Apply; invalid buffers retain its last valid image.
   Camera and material data retain the imported scene profile. The
   **Material** group lists the decoded material the viewport renders: its
   source name, scattering model, linear reflectance, metallic and perceptual
   roughness, the conductor IOR/extinction or coating IOR/thickness and GGX
   alpha of those models, texture maps, alpha mask and emission. Values appear
   once the viewport has loaded the scene. The available edits depend on the
   material model, as described below.
5. Duplicate/Delete and World Undo/Redo act on the complete entity, including its
   scene binding and gameplay components. Parent removal is refused while its
   children remain. Invalid fields preserve the previous applied document.
6. **Save World** verifies the cooked-scene assets before the atomic document
   write, independently of viewport availability. During imports and asset/save
   operations, editing and Save wait for completion; draft preview assembly keeps
   text fields available and coalesces continued typing.
   **Cancel scene operation** retains the previous document. Reopen reads the
   project's cooked assets without needing the original source directory.
   A project render-graph build or activation failure ends pending scene preparation
   with its diagnostic instead of waiting indefinitely for a first frame. The last
   presented viewport image is retained. Repair the graph and reopen the World to retry;
   ordinary raster navigation requires a valid raster output, not a ray tracing pass.

**Open World…** also accepts an existing `.lulevel` file. Successful conversion
creates an unsaved sibling `<level-name>.world.json`; it preserves the original
level and refuses an existing conversion destination. Failed conversion preserves
the active World. Save publishes only the converted World document. Existing
`.world.json` documents without scene data remain readable.

Worlds saved before the cloud layer was added open with clouds off and use the
current defaults for missing layer settings. Opening a World leaves its file on
disk as it was.

If a World cannot open, the **World** tab keeps the current document and shows the
reason and a recovery step. Use **Retry open** after restoring the file or fixing
the project setup described in the message. Use **Choose another World…** to open
a working backup in the project. The **Error List** also records the failure.
Activate its World row to return to the recovery controls. A successful open
clears the message and its row.

### Browse a World's material resources

Open **Materials** beside **Lights** in the **World Lists** tool window to see the imported
material resources used by the current World. Expand a material to see its
renderables. Double-click a renderable or press Enter on its row to select it in
the entity hierarchy and viewport. Select a material or one of its renderables
and choose **Copy Resource ID** to copy the full catalog ID.

A material the source scene names is listed by that name. One it does not name is
listed as **Material N**, counting from one in scene order, which is also what its
**Name** row in Properties says. A resource the scene no longer describes is listed
by the part of its ID after the last slash. Two materials with the same name read
as `name · last four characters of the ID`. A name or ID wider than the list loses
its middle, so its start and end stay visible, and the row's tooltip holds the
whole name and resource ID. The identifier rows in **Properties** (**Stable ID**,
**Mesh**, **Material resource**) hold the whole ID and show as much of it as the
dock is wide, eliding the middle of the rest. Their tooltip and **Copy** button
give the full ID.

From an imported entity, choose the material icon (**Show in Materials**) beside
**Material resource** in **Renderable** to
find its material and the other renderables using it. The list follows material
mappings and explicit Project BRDF assignments. Renderables that override
coating or roughness still appear under the same resource. Inspect an individual
renderable to see its effective values.

On a slot with a cooked **Surface map**, inspect **Roughness map** and
**Metallic map** as separate grayscale previews of the stored multipliers. The
blue channel multiplies the scalar roughness and the alpha channel multiplies the
scalar metallic factor. Hover over **Surface map** to see how its red and green
channels encode the tangent-space normal. To change the maps, correct the source
textures and reimport.

### Author a World's regional climate

Open **Environment** in the **World Lists** tool window to author the World's climate presets,
schedules and feathered regions, preview them at a time and position, and apply
them as one undoable edit. See
[Edit a climate in the Environment tool](../modules/gameplay/weather.md#edit-a-climate-in-the-environment-tool).

### Check an imported diffuse material against a swatch

For a glTF dielectric (`metallicFactor` set to zero and no metallic map),
compare the reference swatch's **linear RGB** with the material's base color.
For example, a neutral `#767676` decodes to about `0.181` in each linear channel.
Use linear values for `baseColorFactor` and sRGB values for base-color image RGB.

Select the imported surface in World and inspect **Material → Reflectance** and
**Base colour** together. With a base-color image, shading multiplies the decoded
texture by the linear factor. A constant material can cook to a colored swatch
with a white multiplier, so inspect the map even for a solid color. Switch the
viewport to **Albedo — unlit surface colours** to find mismatched colors or
detail baked into the map. For a numeric comparison, decode the corresponding
image patch to linear RGB and apply the factor before comparing it with the
reference. To fix a mismatch, correct the source factor or image and re-import
it. [How scene import cooks the material](best-effort-scene-import.md#budget-planner)

Benoît Mayaux's *Passmw’Albedo* v0.5 illustrates the two encodings for diffuse
swatches. Use its values as visual references. For quantitative comparisons,
especially with very dark materials, use an independently calibrated swatch.
[Passmw’Albedo v0.5](https://www.patapom.com/topics/WebGL/passmwalbedo/) ·
[Mayaux's note on dark swatches](https://patapom.com/topics/WebGL/)

### Check base colour against PBR authoring ranges

Select a surface whose **Model** is **Metallic-roughness** or **Diffuse**, and
read **Material → Colour range**, which checks the base colour. World samples the cooked base colour (the
**Reflectance** factor times the decoded base colour map) and metallic (the factor
times the **Metallic map**) on a grid of at most 128 × 128 texels. It compares
each sample's brightest channel, as an 8-bit sRGB code, with these ranges:

| Sample | Metallic | Base colour range |
| --- | --- | --- |
| Non-metal | rounds to map code 0 | 30 (tolerant) or 50 (strict) to 240 |
| Raw metal | map code 235 or more | 180 to 255 |
| Transition, such as dirt over metal | between | not checked |

The row reports the share of non-metal samples that are too dark or too bright,
and the share of raw metal that is too dim. **Within the tolerant range** means
some non-metal samples fall between 30 and 50. Samples that an alpha mask cuts
out are skipped. Hover over the row for the sample counts. To fix a reported
sample, correct the source base colour texture or factor, or the metallic map,
and re-import it. Use **Albedo — unlit surface colours** in the viewport to find
the regions. Rendering does not clamp authored colours, and other material
models have no range row. These ranges are authoring guidelines from measured
data, not physical limits: fresh snow and coal sit near their ends, and
measured dark materials can fall below them.

Wes McDermott's *The PBR Guide – Part 2* (Allegorithmic, 2018 edition),
**Metal/Roughness Workflow**, gives the base colour, metallic and raw-metal
ranges. The guide states single sRGB values; World applies them to a colour's
brightest channel.
[The PBR Guide – Part 2](https://academy.substance3d.com/courses/the-pbr-guide-part-2) ·
[Allegorithmic's announcement of the revised edition](http://web.archive.org/web/20180320130812/https://www.allegorithmic.com/blog/pbr-guide-revised-and-expanded)

### Material presets in the Material group

The **Material** group offers its presets (**Make Diffuse…**, **Make Coated
Diffuse…**, **Make Coated Conductor…**, **Make Hair Card**, **Make Skin** and
**Make Eye**) from one **Convert to** control. Choose **Choose preset** to open
its menu, which names the slot's current model above the presets that slot can
take. A preset ending in **…** opens a dialog first. Each preset keeps its own
conditions, tooltip and behaviour; only the presets the slot can take are
listed. Where a section below says to choose a preset in **Material**, open
this menu and choose it there.

### Edit a coated-diffuse material from World

Author a coated-diffuse material on an ordinary slot with **Make Coated
Diffuse…** in the **Material** group. It opens the create dialog on the
**Coated diffuse (varnish over substrate)** model, with the slot's base colour
as the diffuse substrate and the coat GGX alpha, coating index of refraction
(IOR), and optical thickness starting from the shared coating defaults. The
created material is an ordered dielectric coat over a diffuse substrate: the
coat sits over the wood and attenuates it. Applying it creates and assigns the
material for every slot that shares the source material, in one undoable edit,
and the slot's Material model becomes **Coated diffuse**. The action is offered
on a resolved reflection slot that is not already coated-diffuse and carries no
override; a project BRDF, hair card, or skin slot returns to its material first.

Select an object whose Material model is **Coated diffuse** (imported, or made
with **Make Coated Diffuse…**) and choose **Edit Material…** in its inspector.
You can also select a renderable in the **Materials** list and choose
**Edit Material…** with Properties hidden. The document names the ordered
layers, a dielectric coat over a diffuse substrate.

The Material document shows the resource ID, the inherited source (**Shared
World coating** or **Imported material defaults**), all slots using it, and
whether each slot inherits or has its own override. Each field shows its
inherited value beside the input and marks slot overrides. With Properties, the
graph canvas and Code hidden (for example in **View → Rendering Layout →
Material Authoring**), edit the isotropic GGX alpha, coating index of refraction
(IOR), and optical thickness, then choose:

- **Apply to Slot** to give only this slot its own coating override.
- **Apply to Shared Coating…** (on an inheriting slot) to review every
  inheriting slot that will change — and how many slots with overrides keep
  their own values — before updating the shared World instance. Cancelling
  leaves your edit buffer and World history unchanged.
- **Use Inherited Coating** to remove an existing slot override after
  confirmation.

The document stays on its original slot as you select other objects in World,
and refuses to open another slot while unapplied edits remain. Cancelling the
discard prompt keeps the target and draft intact, so another object's slot
cannot be edited by mistake. Use **Undo World Edit**, **Redo World Edit**, or
**Save World** to work with the same history and file as World. If viewport
preparation fails, the document reports the error and World keeps the last
drawable view.

The **Isolated comparison preview** renders the inherited coating beside your
current or unapplied draft on a **Sphere**, **Plane**, or the **Selected mesh**
(falling back to a sphere with the reason when the mesh is unavailable or above
the preview triangle limit). Choose **World lighting** to read the World's
authored lights and environment without changing them, or **Neutral preview
rig** when you need a fixed key and fill rig; a preview rig never adds lights
to the World. Switch between **Raster: Clear coat (experimental)** and **Raster:
Lit** to compare profiles, or use **Show Clear Coat in World** / **Show Lit in
World** to toggle the World viewport's built-in raster comparison while
preserving the World camera and authored lights. The preview labels the shape,
lighting, environment, exposure, active World output and profile limitations.
An invalid draft keeps showing the last applied appearance until corrected.
For a **Coated conductor** slot, the isolated preview uses the conductor
metallic approximation and notes that fixed-dimension reference profiles cannot
capture the coat's internal walk.

You can also edit the coating fields directly in the inspector:

- **Apply Changes** gives the selected slot its own coating when the values
  change. **Use Inherited Coating** rejoins the shared instance or imported
  defaults.
- **Apply to Shared Coating** edits the World instance for every slot inheriting
  that imported material. Review the affected slots before confirming. Slots
  with their own coating keep their values. Apply or reset other inspector
  edits before changing the shared coating.

Both actions are undoable. **Save World** preserves the shared and slot
coatings across reopening. Reimport resolves newly placed slots through the
same source material identity, so they inherit its shared World coating.

The viewport retains the previous drawable scene while the next version
prepares. Invalid fields keep their edit buffers available for correction.
If assembly fails, use the reported repair or undo the edit. Matching coatings
for the same source material share one cooked record, including values that
match the imported defaults. The built-in viewport reuses draw materials for
matching nonemissive surfaces with the same tint.

In the World viewport's output selector, choose **Raster: Clear coat
(experimental)** to see the authored alpha, IOR and optical thickness on opaque
coated-diffuse slots. **Raster: Lit** uses the same built-in camera, lights and
environment with the roughness-only approximation. **Final output** returns to
the project's selected render graph. Give the World an authored light or an
environment and frame the coated surface before comparing. After **Apply to
Slot**, wait for the viewport to publish the edit. The previous drawable frame
stays visible while it prepares.

The experiment runs in the built-in forward raster viewport. It uses GGX
reflection on the coat and attenuates the diffuse substrate for both trips
through the absorbing medium. The existing reference profile evaluates the
internal walk. Use a capture profile that supports coated diffuse to compare
against it.
[Raster clear-coat experiment](../architecture/renderer-systems.md#opaque-clear-coat-raster-trial)
[Coated-diffuse reference profile](../architecture/renderer-systems.md#non-scattering-coated-diffuse-reference)

### Make metallic paint from World

Make an ordinary slot metallic paint with **Make Coated Conductor…** in the
**Material** group, beside **Make Coated Diffuse…**. It opens the create dialog
on the **Coated conductor (metallic paint)** model: an ordered dielectric coat
over a rough conductor, the
[coated conductor layer](../architecture/renderer-systems.md#coated-conductor-layer).
The coat fields start like a coated diffuse's. The conductor fields start from
the slot: a conductor keeps its complex index and GGX alpha, and any other
slot becomes a conductor of its base colour, with index 1 and pbrt-v4's
extinction for that reflectance. Its roughness squared is the conductor alpha.

| Field | Range |
| --- | --- |
| **Coating GGX alpha** | [0.001, 1] |
| **Coating IOR** | [1, 10000] |
| **Coating optical thickness** | [0, 10000] |
| **Conductor GGX alpha** | [0.0001, 1] |
| **Conductor IOR η** red, green, blue | [0.001, 10000], relative to the outside |
| **Conductor extinction k** red, green, blue | [0, 10000] |

The base colour is the raster approximation's metal colour. Applying creates
and assigns the material for every slot that shares the source material, in
one undoable edit, and the slot's Material model becomes **Coated conductor**.
The action has the same conditions as **Make Coated Diffuse…**: a project BRDF,
hair card or skin slot returns to its material first.

To try it on engine content, import
`tests/scenes/materials/metallic-paint-panel.luscene.json`. Its paint panel and
its bare-gold control share a gold conductor; the control's index-matched coat
(IOR 1, thickness 0) leaves the bare conductor.

Select a **Coated conductor** slot and choose **Edit Material…**, or select it
in the **Materials** list with Properties hidden. The document names the layers,
a dielectric coat over a rough conductor, and lists the coat and conductor
fields above. It works like the
[coated-diffuse document](#edit-a-coated-diffuse-material-from-world): **Apply to
Slot** gives the slot its own coating instance, **Use Inherited Coating**
removes it, and the inspector's **Apply to Shared Coating** edits the instance
that every inheriting slot shares. A coated conductor's instance holds both
layers. Undo, redo and **Save World** use World's history and file.

A rejected value, such as an IOR of 0, names its field and range in the
document. The document keeps your text, and the viewport keeps the last drawable
World until a valid edit prepares. Raster profiles draw the paint as its
conductor's metallic approximation, and the roughness follows the conductor
alpha. Compatible reference captures use every coat and conductor value. The
coat runs an internal walk, so the document names the fixed-dimension profiles
that cannot capture it. It asks you to choose a compatible reference profile
or keep the raster approximation. The raster base colour does not follow later
edits to the conductor index; choose **Edit created material…** to change it.

### Assign and edit a project BRDF

Import a [Ludus scene source with a project BRDF](../architecture/scene-source-format.md#project-brdf-program)
on one of its objects. To use that BRDF elsewhere, select another World slot,
choose the material by its project name in the **Material** group, then click
**Assign Project BRDF**. The assignment uses the imported roughness and keeps
the slot's inherited binding available through **Use Inherited Material**.

To vary the selected slot, edit **Project BRDF roughness** and click
**Apply Changes**. Equal values on the same material share storage. The
assignment and roughness edit each support undo and redo, and **Save World**
keeps both across reopening.

The raster viewport approximates the surface using base color and roughness.
The reference paths and Wave Tracing evaluate the authored terms. Metropolis
also requires the program's fixed-dimension reflection declaration.

The **Project BRDF** list also offers imported
[closure programs](../architecture/scene-source-format.md#closure-program), so
a project can provide its own reflection model as material data. For example,
import `tests/scenes/materials/oren-nayar-provider.luscene.json`, then assign
`project/oren-nayar`, a rough Oren–Nayar lobe, to a slot of
`tests/scenes/materials/oren-nayar-two-light-boards.luscene.json`. The other
board keeps the built-in Diffuse material for comparison. **Project BRDF
roughness** applies only to version-1 project BRDFs; a program's roughness
comes from its own parameters. See the
[provider boundary](../architecture/renderer-systems.md#project-oren-nayar-lobe-under-renderer-owned-lights).

If an assigned project material is no longer in the project catalog, the
World status names it by its project name and resource ID, along with the
slot. Import its provider scene again to restore it under the same resource
ID, or select the slot and choose **Use Inherited Material**. Until a World
prepares, the viewport keeps the last drawable view.

### Check scattering on two boards

Start with a new World in a clean project. Import the provider and the two-light
boards from [Assign and edit a project BRDF](#assign-and-edit-a-project-brdf).
In **World Lists → Materials**, expand **Control board**, select its renderable
and choose **Check Scattering…**. Tab to the button and press Space to run it
from the keyboard. Keep that Lambertian report open.

Select the **Project board** renderable and press Enter to open its Properties.
Choose **project/oren-nayar**. Review the existing users below the choice,
then **Assign Project BRDF**. Only the selected slot changes. Expand
**project/oren-nayar** in Materials and check **Project board**. The report
identifies the slot, provider, shared users and overrides. It shows the cooked
parameters, evaluation and sampling functions and the matching probability
density. The raster preview approximates this response. Its pixels do not
enter the check.

Compare the normal and grazing rows on the two boards. For the same linear
base colour the Lambertian value stays constant. The rough board uses a
facet slope deviation of 0.5 radians and brightens toward aligned grazing
directions. Both sample the cosine hemisphere. **Undo** restores the
inherited response. **Redo**, **Save World**, reopen and rerun the check.
Use **Copy Report** to keep the World, scene and slot IDs, response revision,
backend, assumptions and numerical results together. Each window keeps its
original snapshot. Rerun after an edit or reimport.

The CPU check accepts untextured, opaque Diffuse and version-1 project BRDFs
and a single Oren–Nayar program lobe with direct base colour or constant
weight and constant sigma. Computed parameters, other mixtures and surfaces
that need texture coordinates are unavailable. In a version-1 project BRDF,
a roughness override changes the effective powers on that slot. A rejected
roughness leaves the applied response intact. Correct the value in Properties
or reset the fields before checking again.

The direction sweep uses view and light cosines 1, 0.5 and 0.1 at equal
azimuth. Compare linear RGB reflection and solid-angle density in inverse
steradians to independent double-precision values. Reciprocity swaps view
and light for the reflection value. For unit incident radiance the control
integrates the cosine powers directly, or integrates the rough diffuse
azimuth term and splits the polar integral at the view angle. A 256 × 32
midpoint grid in cosine and azimuth estimates the cosine-weighted reflected
RGB and the unweighted probability mass. Compare each channel with the
energy bound of one and the mass with one. Another 8,192 stratified draws
check the sampler's mean cosine and both returned densities against evaluation.
Absolute tolerances are 0.00001 for point values and 0.004 for integrals
and mean cosine, using Euclidean distance for RGB differences. These tests
cover the listed directions. They do not certify arbitrary materials, the
full lighting environment or a GPU backend.

### Make a slot a hair card

Import a hair card mesh. The engine's
[character bust](../architecture/scene-source-format.md#character-bust)
(`tests/scenes/characters/infinite-head/infinite-head-hair.gltf`) has a
separate **Hair** slot with an opacity texture and two lights. Select the slot
and choose **Make Hair Card** in the
**Material** group. The slot keeps its base colour, roughness, textures and
mask, and the viewport shades it two-sided with highlights that follow the
strand direction. If the slot has its own coating instance, a confirmation
names it and **Replace Coating** removes it in the same edit. Cancel is the
default.

Edit the hair-card fields and choose **Apply Changes**:

- **Strand direction (°)**: the direction in the card's plane, from the surface
  tangent (increasing texture U) toward the bitangent, in [−180, 180].
- **Primary highlight shift (°)** and **Secondary highlight shift (°)**: the
  tilt of each highlight toward the card normal, in [−30, 30].
- **Primary highlight weight** and **Tinted secondary highlight weight**, in
  [0, 1].
- **Mask cutoff**: shown only for a masked material, in [0, 1]. It overrides the
  imported cutoff for this slot.

A value outside its range is rejected beside the hair-card fields, with the
field's name and accepted range. The field keeps your text so you can correct
it, and the viewport keeps the last applied card. The message clears after a
valid **Apply Changes**. **Use Inherited Material** restores the imported
material. The assignment, each edit and the restore are undoable, and **Save
World** keeps them across reopening and reimport. Slots with equal values share
one cooked material.

Use the [Forward lit template](render-graph-authoring.md#use-the-forward-lit-template)
in the project's World viewport to see the strand highlights. On the bust,
set **Strand direction (°)** to 90 to follow the ribbons from root to tip.
Clustered deferred, ray previews and reference captures use the card's
metallic/roughness surface lobes. See
[raster hair cards](../architecture/renderer-systems.md#raster-hair-cards).

### Make a slot skin

Import a character mesh at real scale, for example the engine's
[character bust](../architecture/scene-source-format.md#character-bust)
(`tests/scenes/characters/infinite-head/infinite-head.gltf`). Select its slot and
choose **Make Skin** in the **Material** group. The slot keeps its base colour,
roughness, emission and textures, and the default render graph's viewport spreads
its diffuse light under the surface. Skin is a dielectric, so the slot shows no
metallic; the imported material keeps it for **Use Inherited Material**. If the slot has its own coating instance, a confirmation
names it and **Replace Coating** removes it in the same edit. Cancel is the
default. A hair-card or project BRDF slot first returns to its inherited material.

Edit the skin fields and choose **Apply Changes**:

- **Scattering red (mm)**, **Scattering green (mm)** and **Scattering blue (mm)**:
  how far each colour spreads under the surface, in [0, 100] mm. **Make Skin**
  starts from human skin's scattering distance, (1.50, 0.94, 0.57) mm, derived from
  measured skin coefficients
  ([derivation](../architecture/renderer-systems.md#raster-skin-diffusion)); a
  material that is already skin keeps its own distances. Zero shades the slot like
  its metallic-roughness surface.
- **Base colour red**, **Base colour green** and **Base colour blue**: the linear
  base colour in [0, 1], which scales the base colour map.
- **Roughness**: the specular roughness, in [0.045, 1].

The base colour and roughness fields start from the imported material's values.
The slot inherits them until you change one; editing a base colour channel stores
all three.

**Reference…** captures skin with **CPU oracle** or **GPU compute**, which carry
its light under the surface to nearby points of the same mesh
([reference skin subsurface scattering](../architecture/renderer-systems.md#reference-skin-subsurface-scattering)).
A World with skin disables **Native ray queries**, whose tooltip names the skin
material, and moves a native selection to GPU compute, or to the CPU oracle
without compute. A World with both skin and an Absorbing Medium cannot be
captured; the message asks you to set the skin's scattering distances to zero or
delete the medium. Reference images converge more slowly with skin: use a few
hundred samples per pixel or more before judging its spread.

A value outside its range is rejected beside the skin fields, with the field's
name and accepted range. The field keeps your text so you can correct it, and the
viewport keeps the last applied skin. The message clears after a valid **Apply
Changes**. **Use Inherited Material** restores the imported material. The
assignment, each edit and the restore are undoable, and **Save World** keeps them
across reopening and reimport. Slots with equal skin values share one cooked
material.

The clustered deferred viewport shades the spread; other raster profiles, ray
previews and reference captures use the skin's metallic/roughness surface. See
[raster skin diffusion](../architecture/renderer-systems.md#raster-skin-diffusion).

### Make a slot an eye

Use **World ▾ → Import scene…** with `tests/scenes/characters/open-eye-bust/open-eye-bust.gltf`
to import the lit [Open Eye Bust](../architecture/scene-source-format.md#character-bust).
Use the **Front** view to frame the face. Select either **Eye left** or
**Eye right** and choose **Make Eye** in **Material**. Repeat for the other
eye and choose **Make Skin** on the skin slot to see both material models in the
default clustered deferred viewport.

Edit the cornea index, iris radius, outer limbus, iris depth or wetness and
choose **Apply Changes**. A cornea index of 1 preserves the original iris
projection. The outer limbus must extend at least 0.01 globe radii beyond the
iris. A rejected value leaves the viewport at its last accepted material and
shows the repair next to the eye controls. A valid edit clears that message.
Assignment, editing and **Use Inherited Material** each support undo and redo.
**Save World** retains the override on the original slot when reopening or
reimporting. Reimport refreshes the original slot's resources and keeps the
slot's overrides. See
[Precedence of World edits](best-effort-scene-import.md#precedence-of-world-edits).

Use an opaque spherical eyeball with the [front-projected UV layout](../architecture/renderer-systems.md#raster-eye).
The eye keeps its imported texture and normal map. The separately rendered lids
can cast a shadow across the eye as the light moves.

### Inspect a closure program

Import a Ludus scene source whose material is a
[closure program](../architecture/scene-source-format.md#closure-program). For an
example, use `tests/scenes/materials/closure-program-block.luscene.json`. Select
the program's object. The **Material** group shows **Closure program** as its
model, then one row per lobe with its operation and parameters, the size of
the weight and roughness program, and the capabilities that pass requirements
test. **Metallic** and **Roughness** are the values the program reads; their
tooltips say so. The raster viewport draws them as a
metallic-roughness approximation. The reference paths, Wave Tracing and
Metropolis evaluate the program itself.

Three rows compare the two at the untextured inputs. **Raster approximation**
shows the diffuse albedo, specular reflectance at normal incidence and
roughness that the raster draws. **Lobes as one slab** shows the program's lobes
blended into the same three values
([how the lobes blend](../architecture/renderer-systems.md#compare-the-raster-approximation-with-the-program)).
**Raster difference** is the largest difference between them. A large
difference means the raster viewport departs from the reference paths. To
reduce it, change the reflectance, metallic and roughness inputs in the scene
source and import it again; the program reads them too. For the closure-program
block the difference is 0.485, nearly all of it in the gold's specular
reflectance.

A closure program authors an opaque layered material as a parameter blend.
Import `tests/scenes/materials/varnished-wood-panel.luscene.json`, the
[first opaque layered material](../architecture/renderer-systems.md#the-first-opaque-layered-material):
an ordered dielectric varnish coat over a diffuse wood substrate, beside a black
companion patch under the same coat. The panel's two lobes read as the layer
order, the diffuse substrate first and the coat's cosine-power reflection over
it. The viewport draws the metallic-roughness approximation; the reference paths
evaluate the blended program. Change the coat reflectance constant or the
substrate colour in the scene source and reimport to deepen or lighten the
varnish; the black patch isolates the coat response. An invalid parameter or a
reordered lobe that breaks the program fails the import with a message that
names the fix, and World keeps the last drawable scene.

A closure program can also replace an unsupported imported material: choose it
under **Replacement**, as the next section describes. **Save World** and
reimport keep the program. To change a program, edit its scene source and
import it again.

### Repair an unsupported imported material

When a PBRT scene assigns an unsupported named material, World keeps the geometry
and marks those surfaces purple in its built-in viewport. Select one of the surfaces to see its imported
name and the unsupported material diagnostic in **Material**. Then either map
the material to an existing one or create a material from the import.

To map it, choose a replacement already used on a supported imported slot in
this World, then select **Map to existing material**. Review the affected slots
and choose **Map and apply**.

To create one, select **Create material from import…**. The dialog names the
imported material and its resource ID, lists the affected slots, and names the
imported maps, emission and alpha mask the new material keeps. Its fields start from the
imported `reflectance` and roughness, when the PBRT material declares them:

- **Model**: **Metallic-roughness**, or **Diffuse** for a Lambertian surface
  that has no metallic or roughness.
- **Base colour red**, **Base colour green** and **Base colour blue**: the
  linear base colour in [0, 1], which scales an imported base colour map.
- **Metallic**, in [0, 1], and **Roughness**, in [0.045, 1].

Choose **Create and apply**. Cancel is the default. A value outside its range
is reported in the dialog with the field's name and range; the dialog keeps
your text so you can correct it. The other inputs of the unsupported PBRT model
stay in the source file. A created slot shows **Edit created material…** in
**Material**, which opens the same dialog with **Apply changes**.

Either repair is one World edit for all slots that share the imported material
identity. It leaves the project catalog unchanged. The previous view stays
visible while the repaired scene prepares, and also if preparation fails; the
failure appears in the World status. Undo restores the diagnostic and redo
reapplies the repair. **Save World** keeps the repair on reopen. Importing the
same source again adds its geometry with the repair already applied. The PBRT
file and original slot assignments are preserved. See
[created materials](../architecture/content-resources.md#typed-source-materials-luscn-v7) for the stored form.

A reference capture requires resolved materials. The purple color is a viewport
diagnostic, separate from the World's lighting.

### Display-only emission

Select an emissive mesh slot in World, then choose **Display-only** under
**Material → Emission mode** and apply the edit. **Inherited** uses the
imported mode for that slot. **Physical** restores physical emission. The slot
edit supports Undo and is stored when you save the World. Other instances with
the same source material can choose their own mode.

Display-only keeps the material's authored linear RGB, emission map and sidedness
in direct Raster views and native Raster packages. The lens stays bright when
its analytic spotlight is off. Use the spotlight for the beam and its effect
on nearby surfaces. The Lights panel shows the analytic lights and omits the
display-only material. Its glow produces no mesh lights or light-selection
records, contributes zero baked and indirect radiance, and is absent from
reference views and specular camera paths. The surface still reflects other
lights and can occlude them. For a power-authored material, display-only uses
the authored RGB as a luminance factor and leaves per-instance lumen
normalization to physical mode.

### Approximate an emissive mesh with a light

Select an imported emissive mesh and open **Material**.

- Choose **Add Substitute Light → Spotlight** for a handlight or **Point Light**
  for a torch or chandelier. Repeat to add a wide beam and a hotspot, or several
  point sources for a larger fixture.
- Choose **Link Existing Lights…**, select one or more editable Point Lights or
  Spotlights, then choose **Link Selected Lights**. Use **Select All** to link
  every light in the list. A light already attached to a different fixture is
  marked with that fixture's name. Linking preserves each light's world position
  and aim.

Adding or linking lights sets the mesh slot to **Display-only** in the same
undoable edit. The Material inspector lists the linked lights. Select one and
use **Fixture-local Transform** to edit its position and rotation relative to
the mesh. Use the Light fields to tune intensity, range, colour and cone. Moving or rotating the mesh also moves or rotates the
light in the viewport and at native Raster export.

The light's **Fixture mesh** field shows its parent. Use that field to reassign
the light to a Display-only mesh or choose **None** to detach it. Changing the
parent preserves the light's world position and aim.

The initial point uses an area-weighted centre and an isotropic estimate of the
mesh's luminous flux. The initial spot uses the largest triangle's centre and
normal, an estimated on-axis intensity, and the default Light cone. For a mesh with
an emission map, both use the average of the image parts that the mesh shows. Tune these
starting values in the viewport for the desired beam, coverage and shadows.
Keep movement and aim in the fixture's transform. To delete the mesh or restore
its physical emission, clear the light's **Fixture mesh** assignment first.

### Scene start view

A World with an imported scene has a **start view**: the level `camera` (`eye`,
`target`, `up` and a vertical `fov` in radians). Import sets it from the source
scene's camera. For pbrt that is the `LookAt`/`Transform` before `Camera`, with
`fov` converted to the vertical angle; a scene without a usable camera gets a
view framing its bounds. Importing another scene into the level replaces the start
view with that scene's camera.

- When a World opens without saved viewport navigation for it, the viewport starts
  at the start view instead of framing the bounds. Saved navigation, which the
  editor keeps per World on this machine, still takes precedence on later opens.
- **View → Go to start view** (Shift+Home with the viewport focused) moves the free
  editor camera there at any time. The target becomes the orbit pivot and its
  distance the orbit distance; the field of view is clamped to the editor's
  1°–120° range. It detaches a selected authored camera like other navigation.
- **View → Set start view from this view** stores the current perspective view as
  the level `camera`: the eye, a target at the orbit distance, the camera's up
  direction and its field of view. It is one World edit: Undo restores the previous
  start view and **Save World** keeps it. Orthographic views have no field of view
  and are refused.

The viewport keeps its own aspect ratio, so a start view can show more or less of
the scene than the source renderer's film. A pbrt camera's thin lens is not
imported. A Ludus scene source's
[`physical` block](../architecture/scene-source-format.md#physical-camera) is.

#### Edit the World's camera

The **Camera** tab beside **Lights** and **Materials** edits the lens, sensor, shutter,
exposure, white balance and effect settings of that same camera. A World without an
imported scene has no such camera, and the tab says how to add one.

![World workspace with the Camera tab in Simple mode after a focus pick. The tab reports the new focus distance and lists the derived values above the lens fields](../assets/editor/world-camera-tab.png)

- **Mode** chooses the authored value of the view. **Simple** sets the vertical field of
  view and derives the focal length. **Physical** sets the focal length and derives the
  field of view. Switching keeps the image.
- **Preset** copies a built-in set of settings, such as **Game default**. The focus
  distance and world scale stay. So does the field of view, unless the preset has its own
  focal length.
- **Derived values** shows the field of view, focal length, aperture diameter, EV100,
  shutter time and angle, hyperfocal distance and the range in acceptable focus. They are
  read-only.
- Times accept a fraction such as `1/60`. A value outside its range stays in its field,
  and the tab names the setting and the range it accepts.
- **Pick focus in viewport**, or **View → Focus camera on a surface…**, waits for a click
  on a surface and sets the focus distance to its depth from the current view. Esc cancels.
  The view and its orbit point stay where they are.

![Every group of the Camera tab in Physical mode: derived values, lens, sensor, shutter, exposure, white balance and effects](../assets/editor/world-camera-physical.png)

Every edit is one World edit: Undo restores the previous settings and **Save World** keeps
them. A new focal length or field of view also changes the viewport's, so you see it, and so
does its Undo. When a resize changes the part of the sensor that **Gate fit** images, the
viewport keeps the focal length, including that of a view you zoomed. The first edit adds
the `physical` block to the level `camera`. **Set start view from this view** keeps the
settings and changes the focal length only if you zoomed the viewport.

Reference captures trace the aperture and focus. The viewport does not draw depth of
field, motion blur, camera exposure or white balance yet. See the
[physical camera model](../architecture/camera-systems.md#physical-camera-model).

The optional World root `scene` contains the level's `version`, persistent `id`,
`name`, `profile`, `camera` and `imports`, with no second object list. A root
`disabled_lights` list beside it records [switched-off lights](#switching-lights). Each
imported mesh is one entity whose slot stores `mesh`, `material`, `parent`, the nine-number
imported affine `basis`, and, without a schema binding, three-number `position`, `rotation` and `scale`.
[Imported mesh records](#imported-mesh-records) says where an entity saves its slot.
The entity ID and name are the only authoritative object identity and label.
Rotation applies X, then Y, then Z relative to the imported basis; unit scale and
zero rotation preserve source shear and orientation. Position is local to the
parent. Placement values are finite and bounded to ±1,000,000; rotations are
bounded to ±360 degrees and scales must be positive. A schema can explicitly bind a required numeric component with
`scene_transform`, for example:

```json
"scene_transform": {
  "component": "transform",
  "position": ["x", "y", "z"],
  "rotation": ["rx", "ry", "rz"],
  "scale": ["sx", "sy", "sz"]
}
```

Each array names three distinct `number` properties; all nine must exist on the
required component. This binding makes component values the placement source for
imported instances. Their `scene` then stores only mesh, material, parent and
basis, and the inspector displays the component's transform fields once.
The live-edit-game sample declares this binding. The editor does not infer it
from component names. Without a binding, the imported placement fields own the
transform. A custom schema keeps the **Scene instance** section and its explicit
bindings. Scene metadata and components are saved and recovered together, with
one history.

When `authoring/render.preview.json` is present, schema-bound visible meshes and
imported geometry compose into the same embedded viewport. Both saved layouts
resolve one Renderable per mesh entity. Imported placements use their cooked
bindings and draw IDs. If an older entity contains both forms, its imported slot
supplies the draw and the saved component values are preserved. Opening a World
retains its saved layout (see [Imported mesh records](#imported-mesh-records)). The combined World is a LUSCN version 6 bundle, so the import profile
permits 256 meshes, materials and textures and 1,024 visible instances (see
[the import profile](../architecture/content-resources.md#import-profile-and-alpha-masks-luscn-v5));
overflow retains the previous viewport and reports the capacity. Alpha-masked
imported materials are cut out in Lit, Albedo and the debug views; Solid shading
draws them covered. Imported surface maps (normal, roughness, metallic), emission
maps and tangents shade Lit and the Normal, Roughness and Metallic debug views
([LUSCN v6](../architecture/content-resources.md#surface-maps-emission-maps-and-tangents-luscn-v6));
Albedo and Solid ignore them. Schema meshes receive generated shading normals and
matte materials in this combined lit profile; their linear tints are baked into
transient sRGB texture copies. Original assets are preserved. Worlds without
imported scene data retain their existing unlit preview adapter.

### Imported mesh records

A default World saves each imported mesh as the canonical built-in Renderable
component, the record World-created meshes use. Its `mesh` names an imported
mesh resource (`mesh/<uuid>`) instead of a World asset such as `mesh.cube`.
World asset IDs cannot contain a slash, so the mesh source tells the two kinds of
Renderable apart. An imported Renderable stores:

| Field | Meaning |
| --- | --- |
| `mesh` | Imported mesh resource ID: the mesh source. |
| `material` | Imported material resource ID: the inherited material source. The World root's `scene.material_mappings` and `scene.material_definitions` still replace it for every slot that inherits it. |
| `visible` | Whether the mesh and the meshes parented to it draw and collide. |
| `parent` | Entity ID of the parent imported mesh, or empty for the World root. |
| `basis` | Nine numbers: the imported affine basis, column by column. |
| `position`, `rotation`, `scale` | Parent-local placement: metres, X-then-Y-then-Z degrees relative to the basis, and positive scale. |
| `coating`, `project_brdf`, `hair_card`, `skin`, `eye`, `emission_mode` | Optional per-slot overrides of the inherited material. |

For example:

```json
{
  "id": "chair",
  "name": "Chair",
  "components": {
    "renderable": {
      "mesh": "mesh/3f1c0e9a-7a51-4f2b-9d7e-1b2c3d4e5f60",
      "material": "material/8b0d6e2c-1f3a-4c5d-9e7f-a0b1c2d3e4f5",
      "visible": true,
      "parent": "",
      "basis": [1, 0, 0, 0, 1, 0, 0, 0, 1],
      "position": [0, 0, 0],
      "rotation": [0, 0, 0],
      "scale": [1, 1, 1]
    }
  }
}
```

The entity's `id` is the cooked object's ID, so its draw ID and its GI probe
receiver and Static Collider bindings follow the entity whichever record holds
the slot. Import history, the start view and material mappings stay in the World
root's `scene` object. This record is written only by default Worlds: a World
whose project supplies its own schema refuses a Renderable with an imported mesh,
and its imports keep the entity-level `scene` member, the schema's component and
property bindings and its explicit `scene_transform`.

Worlds saved by earlier Editors store the same slot in an entity-level `scene`
member, with `"visible": false` beside it when hidden. Some of those entities
also carry a World asset Renderable that never drew. The Editor reads both
records and does not rewrite them: opening such a World leaves its bytes
unchanged, and an edit, Hide, Show or Undo of that entity writes its `scene`
member and keeps the inactive Renderable values. A new import or an additive
reimport adds canonical entities beside the existing ones, so one World can hold
both records. Delete an imported entity to remove its mesh; **Remove Component**
does not remove an imported Renderable.

### Lighting a World that renders black

An imported scene can arrive without usable lighting. The Intel Sponza glTF
declares 24 punctual lights, its sun among them, all with zero intensity; the
importer keeps them disabled and reports `LIGHT_DISABLED` in the import report
(see [Selecting a companion lighting environment](best-effort-scene-import.md#selecting-a-companion-lighting-environment)).
Its only emitters are small light bulbs of radiance one.

The editor checks the World it renders. When the World presents no enabled
analytic light, environment or luminaire, and its emitters' luminous flux spread
over the surface of the World's bounds gives under 0.01 lux, it warns that the
World renders almost black. At exposure one, a surface of albedo 0.5 under
0.01 lux encodes below 2% of sRGB white; Sponza's bulbs give about 0.001 lux.
The estimate counts an emission map at its mean and ignores occlusion, so treat
it as a guide. The warning names the disabled imported lights and the emitters'
estimated illuminance. It appears in the viewport status and as a **Renderer
preview** row in the Error List; render graphs that read only luminaires keep
their own luminaire warning instead. An unlit viewport never shows it.

In a default World, choose **Add World Preset → Sun**, or double-click the
warning: a confirmation box then offers **Add sun**, with **Cancel** as the
default. Both create the same directional light entity named *Sun* of 10 lux,
aimed like the first disabled imported directional light that shines down, or
from 60 degrees above the horizon when there is none. It is placed above the
center of the World's bounds, where its gizmo is visible.
Sponza's sun comes from 56 degrees above the horizon, along the nave. 10 lux is
a display choice for exposure one, not daylight: a surface of albedo 0.5 facing
the sun has a radiance of about 1.6 nits. Adding the sun is one undoable edit
that selects it; set its intensity, colour and Transform rotation in
**Properties**, and save the World to keep it. The viewport's raster lighting
has no indirect bounce, so areas the sun cannot reach stay dark. Reimporting with
the scene's bundled sky through **Choose environment…** lights them too. A
project-owned schema gets the instruction without the repair.

### Per-light raster shadows

In a built-in World, select a light and clear **Light → Raster Shadows** in
**Properties** to keep its direct light without allocating a raster shadow map.
Apply the edit and save the World to keep the setting. The checkbox is on by
default, including for older Worlds.

The [default Raster graph](render-graph-authoring.md#directional-shadows) assigns
maps to the two brightest eligible directional lights, such as an Atmosphere's
Sun and Moon, and cube-map faces to eligible point and spot lights. Moving a light
updates its shadows. The native Lit preview also supports point and spot shadows.
Reference path tracing and baked lighting compute visibility from scene geometry
independently of this setting. Recook older Raster graph packages to use punctual
shadows in Final output and Raster Play.

### Inspect lighting terms

To find where light at a pixel comes from, choose a **Lighting:** entry in the World
viewport's output menu, below the debug views. The default Raster graph then draws
one term of its lighting with the final output's camera, shadows and exposure:

- **Light: *name*** shows one light alone, and **Lighting: Direct lights** every
  Sun, Moon, point and spot light together. Light that appears where its source
  cannot reach, such as Sun inside a roofed corridor, is a leak in that light.
- **Shadow coverage: *name*** shows that light's shadow map at each surface: white
  lit, black shadowed. Magenta marks surfaces outside every map of the light, which
  it lights unshadowed. Cyan means the light has no map. Check **Raster Shadows**
  and the atlas capacity. Directional maps go to at most two lights.
- **Lighting: Sky diffuse** and **Sky specular** show environment and Atmosphere sky
  light, and **Lighting: Sky visibility** how much of the sky each surface sees
  past the World's geometry. Sky light enters interiors only through openings
  ([Sky visibility](render-graph-authoring.md#sky-visibility)).
- **Lighting: Area lights** shows emissive meshes, and **Lighting: Aerial
  perspective** the light an Atmosphere scatters toward the camera.
- **Lighting: Dominant light** colours each pixel by its largest contributor. The
  legend above the status line names the colours: the sky, the area lights, and each
  light.

Lights are named as in the World's **Lights** list; an imported light shows its kind
and source identity. The choice belongs to the viewport session and is not saved.
Choose **Final output** to return. Graphs that do not resolve through the clustered
deferred pass do not offer these entries.

### Celestial directional lights

Select a directional light and set **Light → Celestial Role** in **Properties**.
**Static Sun** and **Static Moon** keep the direction set by **Transform**
rotation. **None** is the default for ordinary directional lights and older
Worlds. The **Sun** creation and lighting repair actions assign **Static Sun**.

Set **Dynamic Celestial → Celestial Preset** to **Transform** to use the entity's
rotation, including rotation supplied by a game. Choose **Earth Sun** or
**Earth Moon** to sample direction, colour, illuminance and apparent disk size
from **Date & Time** and the observer's coordinates. Earth Moon also
samples lunar phase using the Sun at that time. Open the calendar to pick a date or type into
the date and time field. **Use Now** copies the current instant into the draft.
The supported dates span approximately 1950–2050.

**Date & Time** shows the clock of the World's **Time Zone**, and its caption
names the zone and its UTC offset at that instant, such as
`Asia/Seoul, UTC+09:00`. A World that names no zone shows UTC. Choosing a
different zone keeps the clock reading: 12:00 in Seoul becomes 12:00 in
Toronto, so the chosen time of day stays put at the new place. The World still
stores the instant in UTC. Zone names come from the IANA time zone database
bundled with the editor; Qt converts them with the operating system's zone
rules. A build without zone rules, such as a browser without time zone data,
shows UTC and says that the zone's data is unavailable.

A World has one Earth date, time, time zone and location. Every Earth Sun and Earth Moon
light shows the same values, and the note above **Date & Time** names the
other lights that share them. Editing them on any Earth light changes them for
all Earth lights and the Atmosphere night sky in one undoable change. The first
Earth preset in a World starts at the current UTC time; later Earth lights
start at the World's existing values. The World root stores them once as
`earth_observer`, in fractional UTC days since January 1, 2000 at 12:00 UTC,
so existing Earth Time values open at the same instant. Its optional
`celestialTimeZone` holds the IANA zone identifier; an omitted zone means UTC. In a World saved
before `earth_observer` existed, each Earth light keeps its saved values until
an Earth light is next edited; the values that light showed then become the
World's.

Use **Choose Earth Location…** to search for a city, landmark, or address.
Clicking **Search** sends the query to Photon, which uses OpenStreetMap data.
Select a result to review its latitude, longitude and time zone. **Use my location**
requests the device's position once with permission. On desktop this action
requires Qt Positioning and a system location provider. On the web it requires
a secure browser context and location access. Choose **Use Coordinates** to
copy the selected result into the inspector and select its **Time Zone**,
keeping the clock reading as described above, then **Apply Changes** to apply
the draft. The editor finds the zone offline: it picks the zone whose principal
city in the time zone database is nearest the place, among the zones of the
place's country when the search result names one. Near a zone border inside
one country, such as between US Mountain and Pacific time, check the zone and
choose another from **Time Zone** if needed. Typing coordinates does not change
the zone.

The zone list is `zone.tab` from the [IANA time zone database](https://www.iana.org/time-zones)
release 2026f, copied unchanged to `apps/editor/resources/time_zones/zone.tab`.
Thanks to the time zone database contributors; the file is in the public
domain. Replace it with a newer release's `zone.tab` to update the list. Saved Worlds store the coordinates. Manual entry works offline and
when device location is unavailable. North latitude and east longitude are
positive. A **Custom Orbit** light keeps its own observer coordinates. The
World frame is +X east, +Y up, and −Z north.

Properties shows the calculated sea-level direct illuminance in lux, linear RGB
colour and apparent diameter. The same apparent diameter softens the light's
direct shadows into a penumbra in raster shadow maps and in reference captures.
Its illuminance is unchanged. The override below replaces only colour and
intensity, so the disk size still follows the preset. See
[Directional light angular size](../architecture/renderer-systems.md#directional-light-angular-size). The clear-sky model dims and warms direct light
near the horizon, and a body at or below the geometric horizon contributes zero
direct light. Enable **Override Earth Colour and Intensity** to use the light's
authored values with the same celestial motion and disk geometry. Previously
saved colour and intensity remain available through this override. Static lights,
**Transform** and **Custom Orbit** use authored colour and intensity. The
Earth model approximates clear skies without weather, refraction, earthshine or
eclipses. Games can pass their own simulation time to the
[GameplayWorld celestial sampler](../architecture/game-world.md#earth-celestial-transforms).

During a supported hosted Play session, choose **Fast-forward (4×)** in the
**Play** menu or Live Play Session toolbar to advance the game by four fixed ticks per
rendered frame. **Normal speed (1×)** restores the usual rate. **Pause** still
freezes simulation and **Step** advances one tick. Game code that samples
celestial motion from the host's simulation clock sees the same speed change
as gameplay. The World viewport uses its authored preview time.

Choose **Custom Orbit** for a different observer world, star, or moon. Set
**Orbit Time** in simulation hours from your chosen epoch. For lights viewed
from the same world, use the same time, observer coordinates, and **World
Spin**. Both spin and **Body Orbit Rate** use degrees per simulation hour.
For example, enter `30` for a 12-hour world rotation and `7.5` for a moon on a
48-hour orbit. Negative rates reverse motion, and zero holds that angle fixed.

Set each light's **Body Phase** for its starting point, **Orbit Inclination**
for the tilt from the world's equator, and **Ascending Node** for the orbit's
orientation around the spin axis. Use **World Radius / Orbit Radius** to
account for the shift in a nearby moon's apparent position. A value of zero
treats the source as distant. The rule follows a prescribed circular orbit and
uses the same horizon cutoff as the Earth templates.

### Render a celestial time-lapse

In the native World viewport, save the composition with **View → Set start view
from this view**. Set at least one enabled directional light to **Dynamic
Celestial → Earth Sun** or **Earth Moon**. Set the World's date and observer
location, and link those lights to the Atmosphere to show their disks and
changes in the sky. Older Worlds with static lights keep their authored lighting
until you choose an Earth preset.

1. Open **Reference…**. Choose **RT1 reference** and its traversal and sample
   count, or **Render graph** and a capturable graph output. Set the image size,
   then choose **Time-lapse…**. To use a different source or quality, close
   Time-lapse, change the selection in Reference and reopen it.
2. Set **Start** and **End** on the World's clock, plus **Video length** and
   **Frame rate**. Drag the frame slider to preview a time from the saved
   camera. Scrubbing renders a lower-cost still with the selected source and
   leaves the World and its live viewport available for editing. The last
   complete preview stays visible while a new frame renders.
3. Choose **Export MP4…** and enter a new filename. Export uses the quality
   selected in Reference. It renders every frame in order, including both
   selected instants, and completes each frame before advancing celestial time.
   **Stop** cancels the job. The MP4 appears at its destination after encoding.

MP4 export uses a local [FFmpeg](https://ffmpeg.org/download.html) build with
the `libx264` encoder. The editor finds it on PATH or prompts for the executable.
The destination needs space for the video and the staged PNGs. The World camera,
observer and graph are frozen when Time-lapse opens. With automatic viewport
exposure selected, the capture meters each sampled sky. A graph must support
Reference capture of the selected output, using its authored capture profile.

### Add a clear-sky atmosphere

In a default World, open **Add World Preset → Atmosphere** from the entity
menu. Select the new entity and choose an existing directional light in
**Properties → Atmosphere → Sun**, then apply the edit. The entity's position
places a point on the ground and its local +Y points up from that surface.
The Earth preset sets the physical radii. Use the Sun's Transform or celestial
driver to move from daylight through sunset into early twilight.

The default clustered deferred raster graph shows the sky and solar disk behind
World geometry. It attenuates the linked Sun at opaque surfaces, lights them
with the clear sky, and adds haze along the camera-to-surface path. Other
authored lights still contribute. If the Sun reference is empty or missing,
pick a directional light in Properties.

Clustered deferred raster configurations draw the whole Atmosphere. A
ray-traced configuration draws the parts its ray kernels call
[scene functions](render-graph-authoring.md#world-features) for. Most ray
templates show the sky, without the night sky, and light the scene with it and
the dimmed Sun, but add no haze. A forward configuration still draws the rest
of the World. Its background is the World environment, and the linked Sun is
an ordinary directional light that the air does not dim. When the World uses a
feature the configuration does not draw, the Error List shows a **World
features not rendered** warning (code `RenderGraphFeatureNotRendered`). It names
the configuration, each missing feature and the function to call. The viewport
shows one short line instead, such as "Aerial perspective not rendered by this
graph · Details"; click it to open the Error List at that warning. Activate the
warning row to open **Render Preview** at its **World features** list. It is a
compact two-column list of each feature and its support; select a feature to
read its scene function and where to call it below the list. Render Preview
shows a one-line "No preview frame yet" note instead of an empty image until a
frame arrives. Turn on **Rendering → Force raster** in the viewport toolbar to see the full
Atmosphere with the engine's default raster graph, or disable the Atmosphere
entity to clear the warning.

RT1 reference captures from inside the atmosphere also show the Sun and Moon
disks, stars, and planets behind World geometry in both the CPU oracle and GPU
compute modes. Surface lighting continues to use the sky environment and
linked lights.

**Night sky** shows stars beyond the atmosphere. Set the linked Sun to
**Dynamic Celestial → Celestial Preset → Earth Sun** to also show the Milky
Way and Mercury, Venus, Mars, Jupiter, and Saturn. The World's shared Earth
date, time and location place the planets and rotate the star field and Milky
Way, and the Atmosphere's Properties show them. They apply when the linked Sun
or Moon uses an Earth preset. Look along the ecliptic after
dark for planets above the horizon. Their apparent brightness and color
vary, and they appear as points at ordinary viewport fields of view.

To show the Moon, choose a different directional light in **Atmosphere → Moon**.
Set that light's role to **Static Moon** for an authored direction or use the **Earth Moon**
celestial preset. Earth Moon uses its sampled disk size and lunar lighting
direction, and its brightness follows the same phase model as the direct beam.
For an authored Moon, colour and intensity set the full-phase brightness, and
the linked Sun direction determines which part of the disk is lit. Atmospheric
extinction dims the celestial background toward the horizon. Turning the linked Moon
off in the light controls hides the disk. The presets' angular sizes drive the
sky disks. **Sun Disk Radius** sets the disk for a linked Sun with an authored
direction; its default matches the real Sun. Properties hide it while the
linked Sun uses an Earth preset, which sets its own size. Direct lights use the renderer's existing directional shadow path.

For weather-driven clouds, give the World a climate in the **Environment**
tab ([Edit a climate in the Environment tool](../modules/gameplay/weather.md#edit-a-climate-in-the-environment-tool)).
Its presets' cloud coverage, type, density and wind then shape the clouds over
the Atmosphere. Temperature and humidity place the cloud base above the World
origin. The climate's clouds replace the manual layer below, and Play moves
them with the cloud wind.

To place a single manual cloud slab in a World without a climate, select the
Atmosphere and tick **Properties → Atmosphere → Cloud layer**, then apply the
edit. Properties then shows the layer's fields.
The layer is one flat, horizontal slab centred on the Atmosphere entity and
turned with its rotation: **Cloud base** and **Cloud thickness** set its
height range above the entity's ground plane, **Cloud size X** and **Cloud
size Z** its footprint along the entity's local axes, and **Cloud edge fade**
how gradually it thins out at the sides. **Cloud extinction** is the
fraction of light removed per metre at **Cloud density** one; a density of
zero draws the clear sky. **Cloud albedo** is the scattered fraction of that
light, and **Cloud forward scattering** brightens the cloud around the Sun.
The linked Sun lights the cloud through the air, so a sunset reddens it.
Distant clouds take on the same haze as distant ground. Look up from below
the base or toward the slab from outside its footprint.

The cloud layer is a controlled prototype in the default clustered deferred
raster graph, drawn for perspective cameras inside the atmosphere. Its shadow
dims the linked Sun's direct light on the ground and moves with the wind. The
sky's soft light on surfaces and in reflections also comes from the cloud
where the cloud hides the sky, so an overcast lights the ground a soft grey,
and the haze over distant ground and the horizon dims and greys under it.
Light
scattered many times inside the cloud keeps a thick deck grey rather than
black; it is estimated for an even deck, so the sides of small clouds get the
same light as a wide deck of their density. Orthographic
views, ray-traced configurations and RT1 reference captures leave it out.
[Cloud transport contract](../architecture/world-environment.md#controlled-cloud-layer)

To add northern lights, select the Atmosphere, tick **Northern lights** in
Properties, and apply. Look low toward the Atmosphere entity's local +Z at
night. Rotate the entity around its up axis to move the curtains around the
horizon. **Aurora emission** controls their brightness. **Aurora time** selects
a frame in the 120-second loop. The viewport shows that fixed time for authoring
and Play advances from it. Use a perspective camera inside the atmosphere and
**Force raster** if the active graph omits the effect.
[Aurora transport contract](../architecture/world-environment.md#auroral-curtains)

A perspective camera above the atmosphere can see the illuminated limb and
the celestial background. The ground uses a dark boundary. Below ground or
outside the supported sky range, the graph uses its ordinary background.
Delete the Atmosphere to restore the graph's background at every altitude.
Save and Undo work through the normal World commands. A World can have one
Atmosphere.
[Renderer contract](../architecture/renderer-systems.md#clear-sky-atmosphere-design)

### Realtime light flicker

Select an authored **Point Light**, **Spot Light**, or **Directional Light** and
open **Properties → Light → Flicker**. Turn on **Enable flicker** and
**Random intensity** to control brightness by probability. Set **Brightness**
to 0% and **Chance** to 5% for a 5% chance of cutting out on each draw.
Add other brightness levels and chances in the remaining rows. The chances
can total up to 100%. Any remaining chance uses full brightness. Ludus draws
one brightness every 100 ms and holds it until the next draw. **Seed** changes
the sequence, and **Play preview** shows it without advancing the World.

The inspector cautions when the first minute of a random pattern has more than
three flashes in any second, the [WCAG 2.2 limit](https://www.w3.org/TR/WCAG22/#three-flashes-or-below-threshold)
for flashing that can trigger seizures. Lower the chances or raise the lower
brightness levels. The check covers this light's own brightness. It does not
measure the lit area on screen or several lights flickering together, so look
at the finished scene too. You can still apply the pattern.

With **Random intensity** off, use **Apply Faulty Fixture Preset** to restore
the intermittent dip controls.
Set minimum intensity as a percentage of the light's intensity, choose dips per
minute, then set fade-down, hold and recovery in milliseconds. Irregularity
moves the dip within each window without letting envelopes overlap. At 0% the
dip is centred in each window. Change **Seed** to choose a different pattern for
the same light. **Play preview** moves a marker over the calculated
intensity without advancing the World.

Turn on **Weighted dips** to give the light three independently editable
variants. Set the relative weight, minimum intensity, fade-down, hold and
recovery in each dip tab. The tab shows its chance as a percentage of the total
weight. A weight of zero excludes that variant. A positive-weight variant with
all three timings set to zero leaves the light steady when drawn. At least one
weight must be positive. Each selectable dip must fit within one window at the
chosen **Dips per minute** rate. The seed chooses the sequence of variants and
their timing. Use **Play preview** to see how they combine.

Use **Apply**, **Undo** and **Save World** as with other Light edits. A light with
**Bake always-on lighting** enabled asks for confirmation before converting to
realtime. **Convert and enable** clears the bake flag and enables flicker in one
undoable edit. A disabled light stays off.

The built-in native Raster player applies the effect during Play and in native
exports. Restarting Play restarts the pattern. A World saved before Flicker was
added keeps its steady lights.

### Baking always-on lights

In the default World, select an authored **Point Light**, **Spot Light**, or
**Directional Light**. In **Properties → Light**, mark **Static Transform** to
declare that the light stays in place during play. The inspector offers **Bake
always-on lighting** and the light stays realtime until you select the option
and click **Apply**. **Save World** keeps the choice. Clear the bake option
before switching the light off. Clear **Static Transform** to return the light
to realtime in the same inspector edit. **Dynamic Celestial** lights use
realtime lighting.

The native built-in **Lit** viewport computes a shared diffuse bake for the
selected lights. By default, it stores coarse per-triangle irradiance for the current
placed geometry, including their bounced light. Each triangle receives one
irradiance value, evaluated at its centre, so a large surface made of few
triangles shows flat facets instead of a smooth falloff. For example, a
two-triangle floor quad bakes as two flat halves split along its diagonal.
Clear the bake option for a light if the coarse charts visibly change its falloff or shadows.
Environment lighting, other lights, and specular highlights stay live. Edits that change bake inputs
prepare a fresh result. The viewport keeps the last presented view until the
current World can render in realtime, then swaps in the baked lighting when it
is ready. If chart preparation fails, realtime lighting stays active and the
viewport status shows the reason.

The World saves the opt-in. After the bake is ready, **Save World** also writes
a `.ludus-lighting` file beside the World. Keep the two files together. Reopening
uses the saved charts and any saved probe atlas when the bake inputs match.
Edits to the geometry, placements, materials, lights or probe settings return
affected draws to realtime while the new bake prepares.

The native [Forward lit template](render-graph-authoring.md#use-the-forward-lit-template)
can use these charts through its **Baked Lighting** connection. Its preview
status reports when surface charts are ready and how many draws use them.
GI Probe Receivers use realtime lighting in this graph. The built-in Lit
viewport samples the probe volume for those receivers. So does the engine's
default raster graph, which **Force raster** and the **Raster** starter use.
That graph also draws static surfaces with their surface charts, so Force raster
shows the bake as the Lit viewport does. Its status reports how many draws use
surface charts and how many receiver draws use the probe volume
([Baked lighting: probe GI and surface charts](render-graph-authoring.md#deferred-baked-probe-gi)).
Browser and packaged game hosts continue to use their existing inputs.

#### Compare realtime and baked lighting

Keep the camera, render extent and display settings fixed between captures. In
the default Raster graph, select **Graph exposure** and keep the tone curve,
multiplier and compensation the same. With the light still enabled, capture
the scene once with **Bake always-on lighting** cleared and again with it
enabled, clicking **Apply** after each edit. Wait for the viewport to report
that the current charts are in use before saving the baked
[screenshot](#save-a-screenshot-of-the-viewport).

Use a neutral matte receiver to inspect bounced light and a rough dielectric
patch to check that the highlight still changes with the viewing angle. The
[Lighting Room checks](#qualifying-baked-lighting-in-lighting-room) isolate
these contributions and use a blocker to cut the bounce path as a control.
Use screenshots to compare appearance and scene-linear readings for
numerical checks. Repeat the relevant views in Play and the packaged app to
verify which lighting inputs the game uses.

Jerome Platteaux demonstrates fixed display settings and reference materials
at 10:00 in [*Lighting with Unreal Engine Masterclass*](https://www.youtube.com/watch?v=ihg4uirMcec&t=600s).
[Tom Looman’s notes](https://tomlooman.com/unreal-engine-lighting-guide/) record
the UE4 setup. Lighting Room uses its own authored light units and reference
readings.

#### Compare centroid and corner charts

Use the same native World and camera for both captures. Open the World in Lit
and let the usual always-on bake finish. For the comparison run, launch the
native Editor with `LUDUS_EXPERIMENTAL_CORNER_BAKE=1` in its environment and
open the same World. The corner bake follows the same workflow and **Save
World** writes a separate `.ludus-lighting-corners` sidecar. Reopening in the
same mode can reuse that bake when the lighting inputs match. The standard
centroid bake uses `.ludus-lighting`.

To compare live direct lighting with baked bounce, launch the native Editor
with `LUDUS_EXPERIMENTAL_BOUNCE_ONLY_BAKE=1`. This mode uses signed corner
charts for bounced irradiance and keeps direct diffuse, direct specular and
raster shadows live for the selected lights. **Save World** writes
`.ludus-lighting-bounce`. The bounce estimate still has only three sample
sites per triangle, so compare any interior variation against a reference
before using the result. This setting takes precedence when both experimental
variables are set. Restart without it to return to the previous chart mode.

The native regression named `Native World Lit presents signed charts` runs
the comparison in one World session with a fixed camera. It measures the two
sides of a visible floor diagonal, reports chart bytes and GPU timestamps
when available, checks save and reopen, and exercises a rejected replacement.
Set `LUDUS_CORNER_BAKE_CAPTURE_DIR` to retain the two presented images from
the test. See the [renderer measurements and limitations](../architecture/renderer-systems.md#mesh-color-textures-for-static-irradiance).

#### Replay fixed-mip lightmap minification

The native Lit replay uses the same authored Surface Chart Room for both the
centroid and signed corner bakes. It aims at the floor diagonal and samples
24 positions along the same near-to-far camera ray, starting five metres from
the target and increasing the distance by a factor of 1.25 per position. Each
run waits for the selected bake, saves its sidecar, and reads the saved lighting
key and texels back before moving the camera.

On macOS run the test with the native Cocoa shared-device viewport. The test saves
the World JSON and presented
PNGs, and reports the raw floor seam, atlas bytes, bake time, and median
scene GPU timestamp where supported.

```sh
cmake --build --preset macos-clang-development --target ludus_editor_tests ludus_renderer_tests
QT_QPA_PLATFORM=cocoa LUDUS_LIGHTMAP_MIP_CAPTURE_DIR="$PWD/out/lightmap-minification" \
  out/build/macos-clang-development/apps/editor/ludus_editor_tests '[lightmap-minification]'
out/build/macos-clang-development/modules/graphics/renderer/ludus_renderer_tests '[lightmap-minification]'
```

In the Apple M5 Metal centroid comparison, the first frames show a staircase
along the lit floor diagonal. As the room recedes, individual pixels on the
diagonal and silhouette change coverage. An isolated Editor trial uploaded
both levels and used a linear mip sampler on the same chart UVs. All 24 paired
PNGs were byte-identical. The chart payload grew from 256 to 320 bytes,
including the level-zero gutters. Median viewport GPU timestamps at the
fixed start view were 2.26 ms for mip zero and 2.09 ms for the two-level trial
in one pair of runs. The timing is a measurement for that replay.

The [offline comparison](../architecture/renderer-systems.md#minification-of-the-world-triangle-charts)
also measures the new seam that the extra level introduces in a continuous
signed corner chart. The engine keeps mip zero for both tested chart types.

#### Measure edit-to-bake latency

Build the native editor tests with renderer preview enabled and run only the
lighting replay. Use an idle reference machine, with the same adapter, driver,
build profile and power settings for each run.

```sh
cmake --build --preset linux-clang-development --target ludus_editor_tests
QT_QPA_PLATFORM=offscreen LUDUS_EDITOR_VIEWPORT=offscreen \
  out/build/linux-clang-development/apps/editor/ludus_editor_tests '[.world-bake-latency]'
```

On macOS, use the native Cocoa window with the shared Metal device. On Linux,
the command above uses the Vulkan readback canvas. Use an exposed Qt window
with the normal viewport mode to measure shared-device presentation. Report
which path the run used. Each run uses the built-in **Lit** viewport, a fixed
camera and a 320 × 240 widget. Its timestamp comes from the point where Qt
takes the image for presentation.

The interior is [Lighting Room](#qualifying-baked-lighting-in-lighting-room).
The larger fixture repeats its static surfaces in a 4 × 4 layout at
four-metre intervals, retains the room's authored lights and moving receiver,
and uses a 12 × 6 × 12 probe lattice at 1.2 m spacing. The replay commits an
intensity change from 2 to 3 lux in a new viewport three times and in a
warmed viewport five times, undoing the edit between warm repetitions. It then
makes the blocker visible, changes the panel's red tint from 0.8 to 0.55 and
changes probe spacing to 1.1 m through the standalone volume edit path. The
larger World repeats the spacing change five times and replays three
superseding light edits after the corresponding replacement workers start.
The timing begins at the
accepted World document edit and includes extraction. Every bake uses the
normal worker route with three workers, 64 chart paths per triangle, depth 4
and seed 0. Each probe traces 256 radiance paths and 1,536 visibility rays.

A record joins queue time, worker start and exit, and the first realtime and
baked images by World revision. The baked image also carries the exact bake
key. A value of `-1` means the stage was unobserved, for example when the
bake was ready before the first matching realtime image. A retained image
belongs to its original revision. The rapid edit records cancellation-to-exit
time and checks that the retained drawable is available during the wait and
that superseded lighting never reaches a new presentation. The larger replay
also measures the same orbit input during the replacement and after the
matching bake, using a camera revision to identify its first image.

For this benchmark the provisional targets are 150 ms to a current realtime
image, 1,500 ms to useful diffuse feedback and 3,000 ms to the final
baked image. Useful diffuse feedback meets an absolute error of 0.03
irradiance units plus 15% of the reference in every RGB channel at the
bounce-only chart and three probes. These limits are decision criteria for
this workload. Timing misses are reported without failing the correctness
checks. Establish or revise the targets before collecting a new comparison.

The room's directional light grazes the vertical bounce chart. The probes
integrate scattered radiance. The pending realtime route therefore
contributes zero indirect irradiance at these signals. The reference averages
eight independent worker seeds, using 4,096 samples per triangle at the
production depth and eight sets of the fixed per-probe radiance budget. Check
agreement between the independent halves before using the mean. Report
per-location scene-linear signed RGB error at the bounce chart, near the
light, near the doorway and outside the edited room.

Colin Barré-Brisebois describes the authoring cost of repeated lighting
precompute in [*A Certain Slant of Light*, SIGGRAPH 2017, slide 25](https://colinbarrebrisebois.com/wp-content/uploads/2022/06/siggraph2017-acertainslantoflight.pdf#page=25).
The useful-preview comparison takes its reference-error criterion from
[Cohen, Chen, Wallace and Greenberg, *A Progressive Refinement Approach to Fast Radiosity Image Generation*, SIGGRAPH ’88, §§3 and 5](https://www.cs.cmu.edu/afs/cs/academic/class/15462-s13/www/lec_slides/p75-cohen.pdf).

**Full-bake baseline.** The readback canvas was measured on Ubuntu 26.04.1
with an Intel Core i5-8265U, Intel UHD Graphics 620, Mesa 26.0.8, Qt 6.10.2
and Clang 23.1.4 in a Development build. The driver shader cache was enabled
and other development work shared the host. Cold means a newly started
viewport. It includes device startup and may reuse the driver cache.
Lighting Room had six placed surfaces and 12 probes. The larger World had
81 surfaces and 864 probes before inserting the blocker.

Each entry gives the median and range in milliseconds from the commit, or a
single measurement for one replay. An em dash means the first matching
image was already baked.

| World and edit | Replays | Worker exit | First realtime image | Baked image |
| --- | ---: | ---: | ---: | ---: |
| Lighting Room, cold light | 3 | 99 (91–102) | — | 415 (386–1,387) |
| Lighting Room, warm light | 5 | 29 (23–35) | — | 333 (285–340) |
| Lighting Room, geometry | 1 | 39 | — | 294 |
| Lighting Room, material | 1 | 32 | — | 289 |
| Lighting Room, probe grid | 1 | 21 | 34 | 102 |
| Larger World, cold light | 3 | 828 (703–838) | — | 1,489 (1,332–1,536) |
| Larger World, warm light | 5 | 768 (700–935) | — | 2,111 (1,762–2,338) |
| Larger World, geometry | 1 | 769 | — | 1,930 |
| Larger World, material | 1 | 751 | — | 1,735 |
| Larger World, probe grid | 5 | 829 (719–849) | 289 (256–430) | 1,488 (1,395–1,786) |
| Larger World, superseding light | 1 | 913 | — | 2,926 |

All 27 replacements in this capture, which used one superseding replay, met
the 3,000 ms final-image target. Five of the six observed realtime images
missed 150 ms. During each larger
probe edit the current World drew before its worker exited. The rapid
light edit retained a drawable image, cancelled one request, and the worker
exited 8.3 ms after cancellation. The final accepted revision was the only
replacement whose baked lighting reached presentation. Warm light edits
spent a median 266 ms (Lighting Room) and 1,303 ms (larger World) between
worker exit and baked submission. Those intervals include viewport
preparation, uploads and submission scheduling.

The five paired orbit samples had a median and nearest-rank p95 of
269/422 ms during a probe replacement and 71/92 ms after the bake. The
median sampled Editor CPU frame was 11.6 ms during the replacement and
8.6 ms after it. The first set includes preparing the replacement view,
which prevents attributing the timing difference to worker CPU contention.

A second capture ran alongside native Editor compilation. Fifteen of 29
replacements exceeded 3,000 ms. The larger World's five warm light edits
reached the baked image in 3,839–4,453 ms, with medians of 1,502 ms from the
edit to worker exit and 2,531 ms from worker exit to baked submission.
The three superseding edits reached the baked image in 4,013–5,677 ms.
Each cancelled one worker and retained the old drawable until the current
replacement was ready. The cancelled workers exited in 1.5–10.2 ms.
These measurements describe sensitivity to competing work on the host.

**Diffuse-preview comparison.** The two independent halves of the
reference passed the declared tolerance. These are scene-linear irradiance
RGB values at the four locations after the 3-lux edit. Errors are measured
minus reference.

| Location | Reference RGB | Realtime error | Production bake error | 16-path draft error |
| --- | --- | --- | --- | --- |
| Bounce-only chart | .620, .076, .045 | −.620, −.076, −.045 | +.116, +.014, +.008 | +.409, +.047, +.027 |
| Near-light probe | .167, .023, .015 | −.167, −.023, −.015 | +.170, +.024, +.011 | +.170, +.024, +.011 |
| Doorway probe | .179, .024, .015 | −.179, −.024, −.015 | +.063, +.008, +.006 | +.063, +.008, +.006 |
| Outside probe | .023, .003, .001 | −.023, −.003, −.001 | −.023, −.003, −.001 | −.023, −.003, −.001 |

All eight cold and warm interior light replays lacked an image that met
the useful-diffuse criterion. The full bake exceeded the tolerance at the
near-light and doorway probes. Reducing the chart sample count from 64 to
16 with the same seed, depth and fixed probe budget also failed at the
bounce chart. Across five offline pairs, the full worker took 9.2–10.4 ms
and the draft worker took 8.6–9.5 ms. Each produced 78,592 encoded bytes.
The draft stayed offline with zero GPU uploads. In separate fresh processes
under Valgrind 3.26, both runs peaked at 1,111,611 live heap bytes. This is the
process-wide requested heap, including the fixture, Qt and the bake.

```sh
for quality in full draft; do
  QT_QPA_PLATFORM=offscreen valgrind --tool=massif --time-unit=B \
    --peak-inaccuracy=0.0 --massif-out-file="out/world-bake-$quality.massif" \
    out/build/linux-clang-development/apps/editor/ludus_editor_tests \
    '[.world-bake-footprint]' --section "$quality"
done
```

Take the largest `mem_heap_B` entry from each profile. Use the uninstrumented
replay for latency measurements.

These results support keeping whole-World rebakes for the measured fixtures.
The blocking image delay includes substantial work after CPU transport, and
the useful-preview miss is a quality gap at the current probe budget. A
regional rebake would need separate evidence that it addresses a repeatable
transport delay and conservatively covers remote receivers.

For the author walkthrough, start on the matching baked frame. Ask the
author to apply a light edit, then make a second edit while the replacement
is pending. Record whether they proceed, wait or repeat the first action.
After the second edit ask which revision they thought they were viewing,
which replacement they thought was pending, and what action they thought
they could take. Compare their answers with the presented revision and worker
trace. If repeated confusion warrants a cue trial, replay the same edit and
worker timing with one short message near **Lit** giving the pending revision
and saying editing can continue. Record repeated actions and revision errors
in each condition.

### Ship a saved Lighting Room bake through Engine Raster

Engine Raster can load an optional centroid bake from the same prepared
`.luplay` file it uses for native Play and Release. Set
`"shipBakedLighting": true` at the top level of a built-in World. Open the
World in native **Lit**, wait for the current bake, and save again. The
preparation step checks the saved `.ludus-lighting` data against the composed
World, including resource revisions, selected lights and receiver identities.
If the cache is missing or stale, preparation reports how to refresh it and
produces a loadable realtime World. Keep the authoring sidecar beside the
World when preparing. Use the built-in [macos-world-release profile](../architecture/playable-world-workflow.md)
to package the same saved start. The package carries the lighting in
`world.luplay` and needs no authoring sidecar after relocation.

The selected always-on lights still contribute live specular. A static chart
replaces their live diffuse contribution at that receiver. A GI Probe
Receiver samples the atlas for indirect diffuse and keeps its live direct
lighting. The atlas applies only within the baked grid. Unselected live
lights retain both contributions. Cooked lighting stays opt-in while issue
[#1363](https://github.com/The-Ludus-Project/Ludus/issues/1363) qualifies the
centroid representation's visible triangle seams and interior error.

The existing custom Lighting Room Forward Lit executable below measures the
realtime fallback established in issue
[#1391](https://github.com/The-Ludus-Project/Ludus/issues/1391).
Use the built-in Engine Raster player to exercise the new load path.

The built-in player was qualified through native Play and a relocated signed
Release on a physical Apple M5. The baked World matched the viewport at
11 fixed-exposure patches. The saved bake cache can be absent or stale and
both cases cook a realtime World. The qualification records the package sizes,
startup observations and GPU frame timings.
[Built-in Engine Raster qualification](https://github.com/The-Ludus-Project/Ludus/issues/2851#issuecomment-7599891978)

### Qualifying baked lighting in Lighting Room

Open the `examples/lighting-room` project, then open
`authoring/lighting.world.json` and choose the native **Lit** viewport. The
white directional light delivers 2 lux to the horizontal red panel and grazes
the vertical grey receiver. A separate blue point light can be switched during
play. The black divider has a 20 cm opening. A 6 cm moving plane carries
**GI Probe Receiver**. In the game press **Space** to visit the observation
cameras, **L** to switch the blue light, and **Left** or **Right** to move
the receiver along the path.

The native editor computes selected-light diffuse irradiance into per-triangle
charts and a 3 × 2 × 2 probe grid. The sample game's installed-SDK **Forward
Lit** graph takes the geometry, materials and live lights compiled from the
same World. Hosted Play and Release both run that game renderer. The game has
a black environment, supplies no chart or probe atlas, and spends zero bytes on
those two lighting payloads. The game's World digest also identifies the exact
authoring input after relocation. An editor `.ludus-lighting` file belongs
beside the saved World. Copying it into the game directory does not bind it.

The measurements below use the Apple M5 GPU on macOS/Metal. Game values are
read from the centre of the graph's linear RGBA8 export immediately after the
measured submission. Divide each channel by 255 for scene-linear RGB. The
native viewport measurements undo its sRGB transfer and PBR Neutral display
transform.

**Static receiver.** The selected light is tangent to the receiver. At the
centroid of its first triangle, a 128 × 128 midpoint integration over the panel
multiplies the incident 2 lux by the panel's decoded linear albedo, both surface
cosines, cell area and inverse squared distance, divided by π. The blocker
clips the panel-to-receiver segment. A separate depth-two bake uses 4,096
samples per triangle and isolates the panel's matte lobe. The estimator checks
each channel within 0.01 irradiance units plus 8% for sampling error. The
native viewport uses its regular production bake and the authored dielectric. Subtracting
blue from the other channels isolates the panel's colour response.

| Panel variant | Independent diffuse irradiance | Depth-two chart irradiance | Native Lit scene-linear RGB | Hosted Play / Release RGB8 |
| --- | --- | --- | --- | --- |
| Saturated | .42253, .04242, .02091 | .44286, .04446, .02192 | .10425, .01227, .00697 | 0, 0, 0 |
| Neutral | .42253, .42253, .42253 | .44286, .44286, .44286 | .10480, .10480, .10480 | 0, 0, 0 |
| Blocker | 0, 0, 0 | 0, 0, 0 | 0, 0, 0 | 0, 0, 0 |
| Saturated, blue light on | — | — | .13084, .09286, .27074 | 7, 20, 67 |

The original 8 × 8 nearest-depth qualification of this scene held 768 bytes
of RGBA8 surface-chart texels and 19,456 bytes of RGBA8 probe-atlas texels. Those are encoded payload sizes before GPU
allocation padding. In hosted Play and Release the player supplied no baked
texture bytes and reported zero chart draws and zero probe draws at every
sample. The light switch still affected both profiles. The filtered 16 × 16 bake
uses 77,824 bytes for the same probe grid and retains the 768 chart bytes.

**Moving receiver.** The sample follows the 1 m grid, 20 cm doorway, marked
receiver path and visibility criteria from the native probe qualification. All
positions below have z = 0 m. Irradiance is the red channel recovered from the
head-on grey receiver by undoing its albedo and Fresnel transmission. The CPU
atlas lookup and the viewport must agree within 0.02 + 3%. The independent
panel transfer provides a separate one-bounce geometric reference.
[Native Lit probe visibility qualification](../architecture/renderer-systems.md#native-lit-probe-visibility-qualification)

| Position (x, y), metres | Native irradiance | One-bounce reference | Hosted Play / Release RGB8, selected light only |
| --- | ---: | ---: | --- |
| (.25, 1), lit side | .15452 | .19771 | 0, 0, 0 |
| (.45, 1), near opening | .08635 | .16650 | 0, 0, 0 |
| (.55, 1), past opening | .07099 | .09346 | 0, 0, 0 |
| (.75, 1), dark side | 0 | 0 | 0, 0, 0 |
| (.55, .75), behind closed divider | .01716 | 0 | 0, 0, 0 |
| (1.25, 1), outside grid | 0 | 0 | 0, 0, 0 |

The first point past the opening retains 76% of the reference, above the 50%
criterion. The closed-side point exceeds the 0.01 leak threshold. The test
reports the miss and checks the independent lookup against the sampled atlas.
Outside the volume the native point-light shadow also blocks the blue light.
The game's Forward Lit pass supplies no shadow maps and reads (1, 3, 11) when
that light is switched on. The world has no environment contribution.

**Rough dielectric.** Both cameras aim at the same patch between construction-grid
lines. The selected directional light contributes 2.000 units of irradiance to
the chart. Multiplying that value by decoded albedo, Schlick transmission and
1/π gives .30734 diffuse radiance near the specular peak and .29148 from the
oblique view. The measured residuals are .10390 and .00671. Counting the
selected light's diffuse term a second time would add about .3 at both angles.

| Light configuration and view | Native Lit scene-linear RGB | Hosted Play / Release RGB8 |
| --- | --- | --- |
| Selected only, near peak | .41124, .41124, .41124 | 104, 104, 104 |
| Selected only, oblique | .29818, .29818, .29818 | 80, 80, 80 |
| Both, near peak | .41626, .43157, .47966 | 106, 109, 123 |
| Switchable only, near peak | .00697, .02187, .07329 | 2, 6, 19 |
| Both off | 0, 0, 0 | 0, 0, 0 |

The test reopens the saved native cache, checks its exact lighting key and
rejects it after changing the panel. At each rough-patch view it also adds a
missing source ID to the selected lights. With the previous chart stale and
the replacement unable to bake, the editor reports realtime lighting and
draws the same patch at .41124 and .31468 respectively. The .025 absolute
per-channel tolerance covers the view-dependent Fresnel weighting and display
quantization. The unselected blue light remains additive within two RGBA8
codes in the game.

**Release size and timings.** The verified archive was 3,992,471 bytes. Its
14 entries expanded to 6,439,539 bytes, including the signed app, build
manifest and notices. The app's World SHA-256 was
`20f8c23b0dab68eb6fdca80f8435851e04296ef32386974fbe4c2d8a82a2ac02`
in both game routes. The archive SHA-256 was
`d1d0e0f4633e31d158b4bc9b0a3a004cc678985d830e16a6b95f01947f9fe498`.
The package manifest records a clean source tree and matching SDK revision
`67bc2cd07776359a400c80be3c1b08b36bd0fc42`.

| macOS 26.6, Apple M5 | Game drawable | Entry to first submitted frame | Median GPU frame | GPU range across 17 observations |
| --- | --- | ---: | ---: | ---: |
| Hosted Play | 1280 × 872 | 398.5 ms | 1.422 ms | 0.395–4.696 ms |
| First relocated launch | 1280 × 960 | 1,840.4 ms | 0.847 ms | 0.286–27.849 ms |
| Second relocated launch | 1280 × 960 | 815.9 ms | 1.477 ms | 0.414–3.185 ms |

Metal frame timestamps include the graph and presentation composite. They
exclude CPU readback and display latency. The native editor took 1,802 ms
from fixture start to sampling its first baked overview, with a 7.437 ms GPU
frame at that observation. The native interval also includes the World bake
and waiting for presentation. These measurements describe individual runs on
this Mac.

#### Reproduce the three routes

From the engine root with the macOS toolchain and a matching installed SDK,
build the Editor test target and prepare the sample with the SDK appropriate
to each profile. Set `LUDUS_SDK_PREFIX` to the installed Release prefix for
the commands below.

```sh
./scripts/ludus project repair examples/lighting-room --tools "$PWD" --sdk "$LUDUS_SDK_PREFIX" --profile macos-clang-release --no-web
./scripts/ludus project package examples/lighting-room --profile macos-release --version 0.1.0 --sdk "$LUDUS_SDK_PREFIX"
./scripts/ludus project package verify "$package_directory"
ditto -x -k "$package_directory/game.zip" "$relocated_directory"
player="$relocated_directory/lighting_room.app/Contents/MacOS/lighting_room"
python3 examples/lighting-room/qualify.py "$player"
python3 examples/lighting-room/qualify.py "$player"
QT_QPA_PLATFORM=cocoa LUDUS_LIGHTING_ROOM_PLAYER="$player" \
  out/build/macos-clang-development/apps/editor/ludus_editor_tests '[lighting-room],[.lighting-room-hosted]'
```

Use the package directory printed by the package command and an empty relocation
directory. Each qualification launch uses a fresh working directory and clears
SDK, loader and build hints. The hosted test connects the game to the editor's
Play viewport and checks that the editor takes a GPU frame. Both the normal
game controls and qualification mode update and present the same graph.


### Benchmarking screen-space diffuse in Lighting Room

Run the native editor test suite from the engine checkout with the
`[.screen-space-gi]` filter to load the checked-in Lighting Room World through
the editor's graph extraction and draw it headlessly with the engine's default
clustered deferred package. The benchmark supplies the live authored lights
and omits the baked payload. It compares the off, full-resolution, and filtered
half-resolution paths from the same cameras, including a blocker edit and a close
view with the reflector outside the image.

The overview timing uses six warm-up frames and 60 whole-frame GPU samples per
mode and extent. The timing includes the extra HDR resolve, trace and composite.
The test reports median and p95, the additional logical attachment bytes, and
whole-image RGB RMS after reversing the display transform on the 8-bit color
output. That image comparison includes display quantization. The separate
`[screen-space-gi]` reconstruction test checks the exact scanline controls at a
depth edge, an in-plane light edge, and even- and odd-aligned one-pixel strips.

Four Apple M5 Metal sweeps before the ray-rotation and reconstruction update recorded these ranges. Timings are whole-frame
GPU milliseconds. Attachment sizes are the additional logical memory for
a newly prepared mode at that extent.

| Extent | Mode | Median range (ms) | p95 range (ms) | GI attachments (MiB) |
| --- | --- | ---: | ---: | ---: |
| 640 × 480 | Off | 0.47–0.77 | 1.37–5.92 | 0 |
| 640 × 480 | Full | 2.01–4.10 | 3.18–11.02 | 10.55 |
| 640 × 480 | Half | 1.01–2.40 | 1.87–5.54 | 7.91 |
| 1280 × 960 | Off | 1.69–3.14 | 2.44–6.28 | 0 |
| 1280 × 960 | Full | 3.16–6.86 | 4.52–12.73 | 42.19 |
| 1280 × 960 | Half | 2.51–4.97 | 3.42–10.27 | 31.64 |

Half resolution reduced median time in each paired comparison and p95 in seven
of eight. At 640 × 480 in the fourth sweep, p95 was 5.54 ms at half resolution
and 5.07 ms at full resolution. Overview RMS between the two variants was 0.00137 at 640 × 480
and 0.00135 at 1280 × 960. Both returned zero extra red radiance at the
receiver's centre in the offscreen pose, where the panel quadrature predicts
0.09052 for the matte bounce. The paired RT1 comparison, raw hit and edge
measurements, and packaged replay remain open in [issue #2295](https://github.com/The-Ludus-Project/Ludus/issues/2295).


### Baking probe GI for moving objects

Create a **GI Probe Volume** from **Add World Preset** in a default World.
Its Transform position is the box's minimum corner and its Transform scale is
the box's size in metres; a new volume is a 3 m cube. Select it to see the
wire box before baking. Double-click its name in the entity list or press **F**
in the viewport to frame the box.

By default the **Probe layout** is `volume`: probes start at the minimum
corner and fill the box at **Probe spacing**, with the last probe plane
nearest the far face, so a 10 m edge at 1 m spacing holds 11 probes, a
10.4 m edge still holds 11 and a 10.6 m edge holds 12. Resize the box and the
counts follow. With **Move** selected, drag the arrows or plane handles to
position it, or drag a coloured square on a face to move that face; the
opposite face stays fixed and the readout shows the new length and count.
Switch to **Scale (R)** to use the ordinary scale handles at the minimum
corner: the axis handles stretch one edge and the white centre square scales
all three. Hold **Shift** to snap. Releasing the pointer applies one undoable
edit; press **Escape** during a drag to discard it. The Properties panel
reports the probes the box holds. When the box is not a whole number of
spacings, or the per-axis limit of 12 probes is reached, a second outline
shows where the probes stop, and the panel offers **Use N m
spacing**, which asks before raising the spacing so 12 probes reach every
edge.

Choose the `counts` layout to set **Probes along X**, **Y** and **Z**
yourself: the box is then `(count - 1) × spacing` on each edge and the
Transform scale is not used. In this layout the face handles add or remove
whole probe intervals and the Scale tool's centre square changes the spacing
while keeping the minimum corner and counts fixed. Dragging a face of a
standalone probe volume past the 12-probe limit offers to switch to `volume`
and apply the new size in one undoable edit. Probe spacing stays the same.
You can also choose `volume` in Properties, enter the desired Transform
scale, and click **Apply Changes**. Any scale axes you leave untouched keep
their previous probe extent. Switching to `counts` writes the derived
counts. Worlds saved before the layout existed load as `counts`.

The box follows the World axes. The native Lit viewport supports one volume,
with 2 to 12 points on each axis and spacing from 0.1 to 100 metres.

Opt one or more static lights into [always-on baking](#baking-always-on-lights),
then select the volume, check **Enable baked GI**, and choose **Apply Changes**.
**Bake status** shows whether the applied setting is disabled, waiting for a
prerequisite, queued, baking, ready for the current World, or failed. If the
bake fails, read the cause in Properties and choose **Retry bake** to rerun it
with the same applied inputs.

When the bake is ready, **Bake status** reports how many probes were too close
to geometry, including when you reopen a saved bake. If it rejects every probe,
receivers get no baked bounce. Move the volume or change **Probe spacing** to
clear the surfaces, then check the next bake. A dark probe can still be valid.
The count describes the whole grid. Check individual receivers in the viewport.

Attach **GI Probe Receiver** to each moving mesh that should use the volume.
Both imported and World-created meshes can receive bounced light. Receiver
geometry is excluded from the bake. Receivers keep realtime direct
lighting and sample bounced diffuse at their current position. Static surfaces
use their own charts. After the bake is ready, **Viewport use** shows how many
receiver draws in the shown **Final output** or built-in **Lit** view bind the
current atlas. Zero can mean the World has no assigned receivers or the active
renderer has no eligible draws using the atlas. A bound draw can still receive
only realtime lighting where the probes have no usable coverage. The count
is available with **Stats** closed.

Moving or resizing a standalone probe volume updates its placement immediately.
Edits in Properties update the volume when you apply them. When baked GI is
enabled, the viewport uses realtime lighting while the bake for the latest edit
runs. You can keep editing or undo the move during the bake.
Outside the volume, or where no nearby probe has recorded visibility, receivers use
realtime lighting and the authored environment. Save the World to keep the
volume and receiver settings. Save again after the bake is ready to retain the
atlas alongside the charts. If an older cache contains only charts, the native
editor prepares the missing atlas in the background. A cache saved with the
earlier 4 × 4 or 8 × 8 nearest-depth faces is also rebaked in the background.
Save again to keep the new 16 × 16 atlas.

Probe visibility is directional and coarse. Keep the volume's probe planes
more than 1.6 % of the spacing from floors, ceilings and walls: a probe that
touches geometry is ignored, and a receiver whose eight neighbours are all
ignored gets no baked bounce. The filtered depth test reduces leaks along
thin walls and doorways, and sub-texel openings can lose some bounce. Move
a GI Probe Receiver along both sides of a wall and through any doorway
while checking the Lit viewport. Each move rebakes the volume. If bounce crosses a
closed wall or disappears in the opening, adjust the volume's position or
spacing, let it rebake, and repeat the same movement. Use the result that
preserves bounce through the opening while keeping the closed wall dark where
the neighbouring room is the only source of bounced light.
[Probe visibility limits and measurements](../architecture/renderer-systems.md#native-lit-probe-visibility-qualification)

#### Measuring probe placement and spacing

Use the Lighting Room World to compare an open interior bay with the same bay
divided by the 20 cm opening.
In the open control, move both divider planes from X = 0.5 m to X = 2 m. Turn
off the switchable blue light, keep the baked directional light, and keep the
existing **GI Probe Receiver** assignment. Start with a disabled default
volume. Time placement and applying **Enable baked GI**, then record each
subsequent applied change and wait for its bake. Record time spent choosing and entering values
separately from bake wait. Use a fresh World copy for each trial to avoid
reusing a saved atlas.
[Lighting Room fixture](#qualifying-baked-lighting-in-lighting-room)

Use the same five receiver positions in both variants. At Z = 0 m, sample
X = 0.25, 0.45, 0.55 and 0.75 m at Y = 1 m, and sample (X, Y) = (0.55, 0.75)
behind the closed portion of the original divider. The (1.25, 1) point is
the outside-volume control. Count a receiver as uncovered when its lookup
has zero admitted probe weight. Check coverage independently of irradiance
so an in-bounds dark receiver can still be covered. Compare each red
irradiance sample with the independent panel integration used by Lighting
Room. For the doorway, require at least half of the reference bounce at
(0.55, 1) and at most 0.01 excess irradiance behind the closed divider. Log
atlas bytes and derived counts for each accepted edit.

The macOS Editor test replays the Properties fields and applies placement
and **Enable baked GI** as two edits, then reads the matching World bake. Run it from a
native build with the following filter.

```sh
QT_QPA_PLATFORM=offscreen out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.probe-authoring]'
```

The replay starts at the 3 m default and enters a minimum corner of
(−1, 0.5, −0.5) m and a size of (2, 1, 1) m at the default 1 m spacing.
Applying placement records one history entry. Applying **Enable baked GI**
records a second. Three replays per variant on an Apple M5 with the macOS Clang
Development build gave the following results. Times are medians with ranges
in milliseconds. The machine was also running builds. Edit time covers
entering and committing the known values. Bake wait starts from the extracted
World and ends when the matching atlas is ready.

| Fixture | Edits | Edit time, ms | Bake wait, ms | Uncovered | Probes | Atlas bytes | Peak absolute irradiance error |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Open bay | 2 | 100 (11–560) | 26 (24–100) | 0 of 5 | 12 | 77,824 | 0.0731 |
| Narrow doorway | 2 | 60 (18–146) | 20 (7–25) | 0 of 5 | 12 | 77,824 | 0.0726 |

The doorway retains 82% of the one-bounce reference at its first receiver
beyond the opening, with zero excess at the sampled closed-divider centre.
The native Lighting Room check recovered 76% through the opening and zero at
the closed-divider pixel. The separate visibility qualification still shows
excess bounce along the edge of the opening, so check that edge when authoring
other grids.
[Native Lit probe visibility qualification](../architecture/renderer-systems.md#native-lit-probe-visibility-qualification)

The first placement met the receiver checks in both fixtures, so this replay
did not establish a need for a suggestion. Unaided author trials would measure
the time to choose a grid and the frequency of corrections across unfamiliar
Worlds. A coarse pilot can miss
the narrow lighting change across the doorway. Any future spacing trial
should verify the opening and closed divider at receiver locations outside
the pilot samples.

### Switching lights

The **Lights** list, in the **World Lists** tool window under Properties, switches individual lights off
and on without editing or re-importing the source scene. Authored lights that
opt into [always-on baking](#baking-always-on-lights) stay enabled. Use the list to compare a
render against another renderer's image of the same scene when the source file
adds lights the other scene never had, or to see what one light contributes.

The **Kind** column labels imported emitters as **Area light** and labels both
imported and authored analytic lights as **Directional light**, **Point light**
or **Spot light**. An imported area light can cover several shapes that the
importer merged because they share radiance, sidedness, power and material.
The row tooltip shows its radiance or luminous power and object count.
See the [import budget planner](best-effort-scene-import.md#budget-planner).

Use a switchable light row's checkbox to turn it on or off. **Solo** keeps the
selected light and any always-on baked lights enabled. **Enable All**
switches every light back on. Each action is one World edit. Undo and Redo
restore the previous state, and **Save World** keeps it.

Under the list, one wrapped line says why the frame may be dark. With no lights it
says that a scene with none renders dark unless the sky or an emissive surface
lights it. When every light is switched off it says so and points to **Enable All**.
The **Environment** tab says the same of a World with no climate: the sky stays
clear, which does not by itself darken a frame, so look at **Lights**.

Selecting a light row shows its properties in **Properties**. An imported area
light selects its first emissive object. Its **Material** group shows the
emission. An authored light selects its entity and shows its light component.
An imported analytic light has no World entity, so **Properties** shows a
read-only **Light** group instead. The group lists its kind, intensity,
position or direction, range and source ID. Change those values in the source
scene and re-import. Selecting an entity in the entity list or the viewport also
highlights the light it emits.

A switched-off light keeps its identity and authored values. The viewport,
reference path tracer, render graphs and the Light Transformer see no emission
and no light from it, and no light sampler picks it. Toggling an imported light
re-presents the already decoded scene without a re-cook, and accumulation
restarts. A running reference capture keeps the scene it started with; start a
new capture after switching. The switches belong to the editor's World preview.
They do not change cooked assets or a packaged game's lighting.

The World root stores the switched-off imported sources as `disabled_lights`, a
list of `{ "kind": "emitter" | "light", "source": "<16 lowercase hex digits>" }`
entries naming an emitter group's `AreaSourceId` or a light's `SourceId`. Only
switched-off sources are recorded, and the list is removed when every light is
on, so a World without switches keeps its earlier bytes. It is admitted only beside
a root `scene`, with unique entries and at most one per import-profile material
plus one per cooked light. A re-import can regroup emitters. Switches the new
scene does not contain appear as **Missing emitter** or **Missing light** rows.
**Remove Missing** forgets those switches.

### Earlier built-in viewport profile

The following records the built-in preview implementation and its platform qualification.
Native World documents now delegate to the [project graph workflow](render-graph-authoring.md#start-customizing-the-renderer),
which states its static input profile and asynchronous readback limits. They do not expose
the separate engine shading and reload controls below. Instead, the graph's output selector
offers this producer's Albedo and debug views (including Opaque Wireframe) after the graph's
own outputs; see
[the World viewport output selector](render-graph-authoring.md#world-viewport-output-selector).
Browser preview and standalone renderer tests retain that built-in producer.

Build the native Editor with
[the rendered authoring option](#enable-the-rendered-authoring-surface).
This first host profile requires macOS or Linux. Its source importer supports
Modern Hall/staircase2's bounded PBRT/PLY/TGA
subset, with grouped static room surfaces and emissive geometry. It is not a
universal PBRT/glTF/OBJ importer. Unsupported features preserve the active scene.
The embedded native viewport renders the selected World's current snapshot and
camera through the GPU raster renderer, bounded to 1024 pixels on its longest
edge. Valid field drafts, orbit, pan, zoom and resize update the GPU view. Both
project binding previews and imported lit scenes share their original GPU display
textures with Qt; presentation performs no CPU pixel readback or image upload.
The renderer tone-maps and encodes its RGBA8 display image once. Unlit textured
bindings use a linear RGBA8 intermediate; imported scenes in Lit mode prefer HDR
when available.

The shading selector above each viewport defaults to **Solid — neutral preview
shading**. It gives surfaces a neutral material and imported geometry an editor-only
directional fill and ambient contribution, so imported rooms remain visible for
inspection and editing. **Albedo — unlit surface colours** displays base-color textures and material tints; emitting meshes
with black authored albedo remain black in this view.
**Lit — scene lighting** displays authored analytic lights, emitting surfaces,
shadowed area-light proxies and authored environment lighting. During resource preparation, the viewport retains its last drawable GPU
image until Qt presents the replacement. A failed replacement reports its error
without clearing that image; a later scene or shading change can retry preparation.
When no image remains to retain, the viewport itself shows the failure reason,
including the preparation stage's specific error, instead of its empty-viewport hint.
Switching modes keeps the World, camera and layout; the shading choice
is restored with the project's viewport preferences. Older preferences without a
shading choice open in Solid mode. These visualization overrides do not change
authored materials or add lights to the World. Solid lighting is a navigation
aid, not the imported scene lighting.

Debug views follow Lit in the selector. Each replaces shading with one quantity
per pixel so you can inspect it directly:

- **Normal — world-space normals as colour**: +X red, +Y green, +Z blue.
- **Depth — distance from camera, near purple to far yellow**: linear distance
  between the camera's near plane and far plane, tightened to the scene's
  bounds so visible geometry spans the full range. Depth and Light count use
  the perceptually uniform viridis ramp, and a key in the viewport's bottom
  left names both ends.
- **Roughness — smooth black to rough white**.
- **Metallic — dielectric black to metal white**.
- **UV — texture coordinates as red/green**: the first UV set.
- **Light count — lights reaching each pixel as a ramp**: counts lights
  whose shadowed contribution is nonzero: dark purple for none, then through
  teal and green to yellow (16 or more).
- **Wireframe — triangle edges only**: every triangle's three edges as
  one-pixel lines in light grey, dimmer where a surface turns edge-on to the
  camera. Edges are depth-tested only against other edges, so hidden ones show
  through as in other engines' wireframe views. The GPU draws them with line
  rasterization (`rhi::RasterFillMode::Lines`), which Metal and Direct3D 12
  always provide and Vulkan provides with the `fillModeNonSolid` feature.
  WebGPU has none, so the browser editor's GPU viewport reports that Wireframe
  is unavailable; its software viewport draws the same edges on the CPU.
- **Opaque Wireframe — visible triangle edges only** draws light edges on black
  faces. A nearer face hides the edges behind it, including edges of the same
  mesh. Use this to inspect the visible triangulation of overlapping meshes.
  The GPU uses filled triangles and a separate vertex per triangle corner, so
  this view can use more memory than Wireframe on meshes with shared vertices.

Scenes with authored lights use the same surface maps as Lit. Light count also
uses Lit's clusters and shadows, so it is bounded by the same budget: 128 lights,
counting one area proxy per planar emissive patch, and 80 shadow faces. The other
debug views read no lighting, so they build no lights, area proxies or shadows and
draw any World, however many emissive patches it has. Authored Worlds without lights get editor-derived vertex normals when the
mesh has none. Light count is the ramp's dark purple end there because no lights exist. Overdraw is
not offered, because the world pass has no additive blend state to count
overlapping fragments. The debug view is saved like the other modes. Older
preferences open in Solid.

The **Stats** toolbar toggle overlays averaged frame statistics in the
viewport's top-left corner. It starts as a one-line chip ("Stats · CPU 2.1 ms") so the
picture stays clear; click the chip to open the grid below, and click its header to
close it again. The choice is remembered. Each row is a quiet label and a right-aligned value in
body type with tabular figures (`viewport_hud_text`), so numbers line up without a
monospace font:

- **GPU**: device timestamp time for the frame.
- **Editor CPU per frame**: time the editor spends preparing and submitting the frame.
- **Image**: resolution and draw count.
- **Passes**: the total GPU time of the named render scopes, then the six slowest
  scopes ("Viewport/Scene", the render-graph passes, and so on) with their rolling
  average in milliseconds. A bar behind each row shows its share of the slowest
  pass. The slowest bar is drawn in the warning colour only when that pass takes
  more than half of the passes' time (`ViewportPassBars::IsSlowestWarning`);
  otherwise every bar uses the accent. Any further scopes collapse into one
  `+N more` row. The same rows appear in the graph viewer's overlay. A
  render-graph pass that records renderer sub-passes is listed by sub-pass, so
  the clustered deferred draw of the default graph shows `Deferred/Material`,
  `Deferred/SkyVisibility`, `Deferred/Lighting` and `Deferred/Overlays` rather
  than one `Main/raster/draw` row that hides which of them is slow.

Shader and render messages appear bottom-centre, above the legend, so they never
cover the statistics. An error message carries a danger-coloured edge on its left.

Per-pass timing uses the RHI's timestamp queries (`ArmGpuPassTimings`), which
Vulkan and Metal implement. The queries are armed only while **Stats** is on (or
a profiling recording runs), so the overlay costs nothing when it is hidden: no
timestamp is written and nothing is polled. Where the backend has no per-pass
queries (Direct3D 12, WebGPU, WebGL and the browser canvas) the line reads
`Passes: n/a` while frame GPU time, if the backend provides it, keeps working.
Passes are summed per scope (per sub-pass within a graph pass), so a scope that
issues several encoders shows one row. The overlay lists scopes from the latest
completed timing batch and retains their rolling history for up to 30 batches
after they stop appearing.

CPU and GPU times are the mean over the last 30 accepted samples
(`VIEWPORT_STATISTICS_AVERAGE_FRAMES`); the full statistics text also carries the
nearest-rank p95 and maximum, which a low mean with a large maximum uses to
identify intermittent stalls. The overlay's tooltip is only its click hint
("Click to collapse" or "Click to expand"), not a second copy of the statistics,
so hovering never covers the frame. The CPU and GPU values are separate series,
not synchronized frame pairs. The overlay refreshes four times a second.
GPU timestamps are read back with latency and
the editor never waits for them, so the GPU line shows `…` until the first
sample arrives. It shows `GPU: n/a` when the device or browser provides no
timestamp queries.

For repeatable editor CPU/GPU workloads and nightly history, see
[Runtime profiling](runtime-profiling.md#editor-workloads).

On macOS and Linux the overlay is an item in the viewport's own Qt Quick scene,
so it is drawn above the frame. A sibling widget would be hidden under the
embedded native window. The Linux readback canvas paints the overlay over its
frame. In the browser, the engine canvas covers Qt widgets, so the statistics
appear as a line under the viewport toolbar. The toggle is saved with the
viewport preferences.

The **Live shaders** toolbar toggle reloads the viewport's renderer shaders while
you edit them. It watches the engine checkout the editor was built from: the
recipes in `modules/graphics/renderer/shaders/recipes.json`, their sources and
their include roots, as returned by `ludus_get_renderer_shader_roots`. Saving a
file starts a background build after 250 ms without further changes. The build
runs `ludus-shader-worker` for each recipe stage whose files changed; other
stages reuse their last output. Each build sends the worker only the recipe
sources and the files their quoted `#include` directives reach, in any
preprocessor branch. A LUSL recipe compiles with its manifest `defines`. Other helpers under the roots are watched but not sent, so
they don't count against the compiler's snapshot limit (`MAX_SOURCE_FILES` and
`MAX_SOURCE_BYTES` in `ludus/tooling/shader_compiler/compiler.hpp`). The UI
thread never compiles. Once every stage
succeeds, validates with `spirv-val` and keeps its interface, the preview
prepares a new resource generation. It swaps at a frame boundary, after the old
generation's GPU work has retired. Every shading mode, debug views included,
uses the new code. The overlay below the statistics then shows
`Shader reloaded (N ms)` for three seconds. N is the time from the start of the
build to the first frame drawn with the new shaders.

When a stage does not compile, the viewport keeps drawing with its last good
shaders. A red overlay names the file and line, the compiler's message and the
first lines of its output. Long lines are shortened to the viewport; the
toggle's tooltip holds the whole text. The next successful build clears the
error. Running pipelines keep the built-in binding layout, uniform layout and
vertex inputs. A stage may stop using a resource. Adding a resource, moving a
binding, resizing or reordering a uniform buffer, or changing vertex inputs needs
new pipeline layouts. These edits show `Shader interface changed · restart
required` and keep the last good shaders. Rebuild and restart the editor to draw
them. Turning the toggle off stops watching and returns to the shaders the
editor was built with. The toggle is not saved, so the editor never starts a
worker unasked.

The editor starts its own worker from the build tree, with a private socket that
it removes on exit. Native editor builds with 3D preview include this worker
automatically, including direct CMake builds and reconfiguration of older build
caches where `LUDUS_BUILD_SHADER_WORKER` was off; see
[Native shader worker](render-graph-authoring.md#native-shader-worker-and-live-development-builds).
On macOS this needs macOS 15. To use a worker you started yourself, set
`LUDUS_SHADER_WORKER_SOCKET`, or set **Native shader worker** in **Tools → Options...
→ Render Graph**. Without a worker the overlay explains how to get one. Live shaders
are available in the native editor on macOS (Metal) and Linux (Vulkan). The
browser editor has neither the worker nor a source tree, so it has no toggle.
Saved project render-graph shaders reload through the Render Graph's **Live Preview**
instead.

Lit uses raster direct lighting and real-time shadows. HDR or constant authored
environments supply irradiance and specular reflection. No editor fill is added
to Lit. The viewport prepares a bake only for lights that opt in. Camera
navigation and resize reuse a valid bake. The status shows light, planar proxy and shadow counts. Saved World assets
preserve authored lighting through reopen and relocation; legacy v1/v2 imports
retain historical two-sided emission.

This bounded quality profile uses one centroid quadrature proxy per connected
planar emitter patch and hard cube-map shadows. It supports up to 128 admitted
lights and 80 shadow regions: point/area lights consume six faces, while
spot/directional lights consume one. The 2048-pixel atlas packs guttered cells;
capacity, malformed or unsupported source topology rejects rather than dropping
illumination. Zero-area triangles, common in imported meshes, never reject a scene:
they carry no power and form no area proxy, an authored World mesh gives them an
inert placeholder normal (for example the staircase2 reference scene). Curved or
concave sources can exceed this proxy profile. The viewport does not calculate
static indirect transport, soft area shadows or spectral PBRT parity. See the
owning [renderer contract](../architecture/renderer-systems.md) for the separate
static-lighting transport API.
Optional GPU path tracing remains a separate renderer API. For a path-traced ground
truth of the current view, use [reference capture](#reference-capture-of-the-viewport).

Qt Quick's native surface is embedded in the World splitter and uses the basic
owner-thread render loop. The adapter admits the device and queue Qt Quick renders with, imports
its RGBA8 texture, and retires replaced reads only after Qt submits the consumer
frame. The scene graph samples only the active image, whose read stays open until
a synchronized replacement takes its place; the replaced read is released at
`afterFrameEnd` or on the next service tick, after Qt's submission either way.
`QQuickWindow::grabWindow` synchronizes and renders without the frame signals and
may itself promote the pending image; the same rule covers it. RHI and Qt submit
on one serialized queue, so a lease error would show a newer frame, never torn
pixels. Resize, scene replacement, Stop and source invalidation release texture
leases before renderer/device cleanup. Camera and splitter restoration keep the
existing project-local preferences. The native child surface follows Qt window
container stacking rules; widgets cannot overlay it arbitrarily.

Metal sharing requires Qt 6.4+ with Qt Quick and the Cocoa display plugin. On
Linux (X11 or Wayland) the editor creates the Vulkan device itself, on Qt's
`QVulkanInstance`, choosing a graphics queue that can present to the viewport
window and enabling `VK_KHR_swapchain`. Where the adapter supports
`VK_KHR_external_memory_fd`, the editor enables it too (with
`VK_KHR_external_memory` where still listed), so Play in the viewport can import
the game's images onto this device. Qt Quick adopts that device through
`QQuickGraphicsDevice::fromDeviceObjects`, available in every Qt 6 release, and
the RHI admits the same device and queue. Qt before 6.6 cannot report the queue of
a device it created itself; with this ownership it never has to, so Ubuntu 24.04's
Qt 6.4 shares GPU textures without CPU readback. Hardware adapters are preferred
over software rasterizers. The editor destroys the device only after Qt Quick and
the RHI have released it.

The viewport keeps presenting on Wayland after it is hidden and shown again, for
example by switching work tabs or hiding the editor window. QtWayland before 6.5.1
has two bugs on that path. It keeps the Vulkan surface of the unmapped
`wl_surface`, so the next present targets a recycled protocol object and the
compositor disconnects the editor. It also creates no subsurface for a viewport
shown before its parent window, so that viewport is never exposed again. On those
releases the editor destroys the viewport's native window when it is hidden, which
releases Qt Quick's swapchain and Vulkan surface. It recreates the window once the
parent window is visible, and Qt Quick builds a new swapchain. The shared device,
scene graph and frame leases persist, so presentation resumes from the same GPU
textures without readback. Releasing a swapchain makes Qt wait for the device to
go idle, as it already does on resize. Newer Qt releases and X11 keep Qt's own
hide/show handling.

Qt 6.4's `grabWindow` interprets every non-BGRA8 swapchain readback as 8-bit RGBA.
On GNOME Wayland, Mesa offers Intel GPUs an RGBA16F swapchain first, so grabs there
look striped although the screen is correct. On X11, grabs match `xwd` captures of
the window exactly; use X11 for pixel evidence.

If no adapter can present to the window with a shareable device, the viewport
falls back to an offscreen path. The engine creates its own headless Vulkan device,
renders the same raster viewport into its two display images, and copies the
latest completed image back to the CPU in bands that each fit one RHI transfer
slice. A plain widget paints that `QImage`. The renderer keeps drawing into the
other image while one is being copied, and the GUI thread only polls, so no call
waits for the GPU. [World navigation controls](#world-viewport-navigation) work as
in the shared path; resizing recreates the offscreen targets. The headless device
admits the same storage budgets and raster profile as the shared device, so Lit
shadow atlases fit on both paths. The copy costs some latency and bandwidth, and the
frame is capped at 1024 pixels on its long side, the same as the shared path. Set
`LUDUS_EDITOR_VIEWPORT=offscreen` to force this path for testing.
Set `LUDUS_EDITOR_VIEWPORT=disabled` to exercise native widget layout and
document logic without starting GPU presentation. The Windows CI editor
journeys that exercise presentation run with the native D3D12 path enabled.

Offscreen Qt plugins without readback enabled, or machines with no Vulkan driver,
keep document editing and asset validation available, and the viewport explains
why it cannot show a frame. Lightweight builds can still disable native preview
explicitly. Browser scene import and a game's
automatic Play/load integration are outside this initial profile.

Keep `assets/` and `.world.json` documents with the project. Retain legacy
`.lulevel` files when using the scene CLI. They contain the catalog,
immutable cooked files, exact dependencies and retained licenses. Scene documents
contain stable logical UUIDs; artifact revisions and hashes live in the catalog.
Importing the same source again creates independent instances while reusing its
logical assets. An explicit import of changed source data updates those assets
only after complete validation and renderer admission. A failed/cancelled import
or save preserves the previous saved data; the last-good viewport remains visible
while a candidate is prepared.

The `ludus-cook` scene CLI (built with `modules/content/scene_cook`) retains the
`.lulevel` interchange workflow and uses the same native asset/import library as the
Editor. It does not consume World gameplay components:

```bash
ludus-cook scene new /path/to/project scenes/main.lulevel --name Main
ludus-cook scene import /path/to/project scenes/main.lulevel /path/to/staircase2
ludus-cook scene import /path/to/project scenes/main.lulevel /path/to/sponza --entry scene.gltf
ludus-cook scene dump /path/to/project scenes/main.lulevel --json
ludus-cook scene open /path/to/moved-project scenes/main.lulevel
ludus-cook scene publish /path/to/project scenes/main.lulevel /path/to/new-release
```

`--entry` names a pbrt-v4, glTF/GLB, OBJ or Ludus scene source file inside the source
folder. A reimport starts from the options the earlier import stored; see
[reimport with stored options](best-effort-scene-import.md#reimport-with-stored-options).
`scene publish` writes only the selected required closure and its licenses,
`scenes/main.lulevel`, `scene-release.json` and a runtime `scene.luscn` packet.
It refuses an existing destination. `scene assemble PROJECT LEVEL OUTPUT` produces
an interchange packet without calling the source importer. The owning
[resource-manager architecture](../architecture/resource-management.md#initial-stage-5-storage-and-renderer-profile)
documents schemas, identities, capacities and ownership; the
[staircase2 prototype guide](../examples/reference-scene.md) retains its original
conversion/visual limitations and higher-quality offline capture evidence.

### Save a screenshot of the viewport

**View → Save screenshot…** in a World viewport's toolbar saves the rendered
image the viewport currently shows as a PNG file. It holds the frame as the
current renderer produced it: the built-in preview, the project's render graph
output (including a progressive graph's accumulation so far), a ray path
inspection or a game playing in the viewport. It is written at the resolution
the frame was rendered at, not the size it is drawn at: a project graph at a
fixed **Viewport size** such as 1080p gives a 1920 × 1080 file however small the
viewport is, while the built-in preview renders at most 1024 pixels on its long
side. Editor overlays (statistics,
debug-view legend, axis widget and object handles) and letterbox bars are left
out, and the file is opaque: a translucent frame is composited over the viewport
background, as it appears on screen.

A save dialog proposes a name such as `Ludus 2026-11-02 at 14.03.07.png` in the
folder used last (your Pictures folder the first time). If the file cannot be
written, the message offers **Choose another location…**. Saving needs a
rendered frame: an empty viewport, or one that only shows a message, explains
that there is nothing to save yet.

In the shared-device viewport the frame is read back from Qt Quick when the
viewport next draws, so the viewport must be visible. The readback canvas
(`LUDUS_EDITOR_VIEWPORT=offscreen` on Linux) saves its last copied frame at
once. The browser editor cannot read its WebGPU canvas back and does not offer
screenshots yet. For a converged, linear-radiance image of the same camera, use
the [reference capture](#reference-capture-of-the-viewport) instead.

### Reference capture of the viewport

**Reference…** in a World viewport's toolbar opens the Reference capture window.
Use **Capture images** in the native editor to render the viewport's current
camera. Its **Source** is **RT1 reference** by default, which
path-traces the camera with the renderer's RT1 progressive reference integrator.
Before using it to judge a raster image, check the [RT1 model limits and
sampling uncertainty](../architecture/reference-renderer.md#choose-a-comparator).
Set the image's long side
(the short side follows the viewport's aspect), the maximum scattering depth and
the traversal. Choose a **Sample preset** and select **Capture** to render one
image. Select **Render graph** as the source to capture one graph output. Use
**Compare with…** to add a comparison to the same capture.

- **Quick inspection** is the default at 16 samples per pixel. Use it to check
  broad lighting and material changes with a shorter wait.
- **Detailed comparison** traces 128 samples per pixel to reduce noise when
  comparing subtle lighting changes, including small regions lit indirectly.
- **Custom** keeps the displayed sample count and lets you enter your own. Editing
  **Samples** also selects **Custom**.

**Samples** shows the target in samples per pixel before capture. A preset changes
only the next RT1 sample target. The **Render graph** source has its own sample
control. See [Capture the render graph](#capture-the-render-graph).

The settings, progress and status sit in one column at the window's leading
edge. The image preview takes the rest. A short window scrolls the settings and
keeps **Capture**, **Stop** and **Save…** visible underneath. The graph summary
under **Graph** is one
line, and its tooltip has the full text. The progress bar stays hidden until a
capture runs. It moves without showing a fraction while the scene is prepared,
then fills as samples per pixel arrive.

The capture uses the scene and camera as they were when you clicked. Later
navigation or edits do not change it; capture again to include them. A World's
[absorbing medium](#absorbing-media) is transported only by the **CPU oracle** and
**GPU compute** traversals. The window
shows the image as it fills in, the minimum samples reached per pixel, the number
of analytic lights and the elapsed time. **Stop** discards the capture. **Save…**
writes the linear `LUHDR01` capture and, beside it, a PNG with the same base name.
To keep an in-progress result, choose **Save…** while the capture is still
running, before choosing **Stop**. The HDR records the requested target and marks
the file partial with the exact per-pixel sample counts in the saved image.
Convert the HDR file with
[`scripts/reference-hdr`](../architecture/renderer-systems.md#reference-workflow-and-frozen-profile).

##### Capture through the World's camera

When the World's [camera has physical settings](#edit-the-worlds-camera), an RT1 capture
looks through its lens. Set **Depth of field** to **Physical** or **Override** to trace the
aperture; **Off** keeps a pinhole. The status line names the aperture and focus distance.
**Save…** then also writes `<base>.camera.json` with the settings (`physical`, including
`metres_per_world_unit`), the values resolved from them (`resolved`) and `lens_applied`.
If you zoomed the viewport away from the camera's field of view, the focal length follows
the view and the f-number stays, as on a zoom lens.

An orthographic view or an authored camera entity has no physical settings, so its capture
is a pinhole. So are render graph captures, rendering experiments and time lapses.

##### Display of the capture

The PNG and the window show the reference the way the viewport displays its
output when the capture starts. When a ToneMap draws that output, they use its
curve and the viewport's **Exposure** choice: **Automatic**, **Physical camera**
or graph exposure, plus the compensation in stops (see
[render-graph authoring](render-graph-authoring.md)). Otherwise they use exposure
one and Khronos PBR Neutral. sRGB follows in both cases. The status line names the
exposure, and the comparison JSON records it as `displayExposure` and
`displayCurve`. The linear `LUHDR01` file is never scaled.

Right-click any image in the window for **Copy image** or **Save image as…**.
Both use the displayed image at full capture resolution, not the scaled preview,
including a capture that is still filling in. **Save image as…** writes a PNG
only; use **Save…** for the linear capture.

The capture builds its own renderer on the viewport's GPU device. It loads the
same meshes, textures and Lit materials as the viewport, but no shadow atlas. The
64-bit editor allows up to 5 GiB of RT1 CPU data and setup scratch and up to
3 GiB of RT1 GPU-compute buffers. These are admission ceilings. Available
device memory and storage-buffer limits still apply. Lowering the sample count
shortens tracing time but does not reduce the memory needed to prepare the scene.
If RT1 fails, the editor cancels any unfinished comparison and re-enables capture
settings. Any reference samples already taken remain available.

A thin pane, such as flat window glass, lets the Sun, point, spot and analytic
area lights pass straight through, dimmed by the pane. Solid glass and water still
block those lights. When that happens the status says **Light is missing behind
solid glass** and gives the share of samples it affected, and the comparison JSON
records the count as `glassBlockedLightSamples`. For a flat pane, use a thin
dielectric material (pbrt `thindielectric`) instead of a closed glass box. See
[Delta lights through clear panes](../architecture/renderer-systems.md#delta-lights-through-clear-panes).

The scene's authored analytic lights and its environment (map or constant) are
supplied to the integrator. Emissive surfaces light the scene as true area
emitters. The raster viewport's area-light proxies are not built or passed, which would
count that light twice, so their 128-light limit does not apply: curved emitters such
as the bathroom reference scene's bulbs, which exceed the raster proxy profile, do not
stop a capture. Indirect light, soft shadows and inter-reflection
therefore appear here, where a raster profile approximates or omits them; see
[comparison](#compare-with-the-viewports-render-graph). Zero-area triangles are left out of the reference
geometry. They have no area to hit or emit from.

When the World has an [Atmosphere](../architecture/renderer-systems.md#reference-capture-of-an-atmosphere)
that lights the viewport, the capture uses its sky as the environment in place of
the scene's own, as the raster does. Its linked Sun arrives dimmed and reddened
by the air between the Sun and the camera. The progress line then names
**Atmosphere sky**. The sky is evaluated once at the camera's altitude, so a low
Sun that the buildings block leaves an interior lit by skylight and
inter-reflection alone. Primary camera rays can see the Sun and Moon disks and
the enabled night sky. For aerial perspective along the camera-to-surface path,
use the clustered deferred raster view. Move the Sun with its celestial time or
rotation for a brighter scene.

| Traversal | Use |
| --- | --- |
| CPU oracle | Default when GPU compute is unavailable. Traces a CPU BVH on every platform and admits masked materials. |
| GPU compute | Default when supported by the editor build and device. Runs the same path tracer in compute shaders: BVH traversal, intersection, light and BSDF sampling, shading and accumulation. Needs only GPU compute support, not ray tracing hardware, and admits masked materials. Its image matches the CPU oracle's sample for sample within float32 rounding. |
| Native ray queries | Uses the GPU's ray tracing hardware when the device and build support it, otherwise the option is disabled. Masked materials are rejected, and a World with an Absorbing Medium or a [skin](#make-a-slot-skin) slot disables it. Dense scenes have an open precision qualification item. |

CPU oracle and GPU compute automatically give enabled directional lights such
as a Sun or Moon a separate direct-light sample. A lone directional light gets
a shadow ray from each surface hit that can receive its light. Bulbs and the
environment keep their own proposal. The capture records the
[`SeparateDirectional` sampler](../architecture/renderer-systems.md#light-sampling-modes).

**Trace pixel centres** sends every camera ray through its pixel's centre instead
of a random point in the pixel. A render graph's camera rays do the same, so turn
it on when you compare a graph with the reference: edges then alias in both
images, and the difference shows shading rather than antialiasing. The image
estimates centre rays, not pixel footprints, so leave it off for ground truth. The
choice applies to every traversal and is recorded in the `LUHDR01` flags, as
`center_rays` in the `scripts/reference-hdr` manifest and as `centerRays` in a
saved comparison.

No traversal falls back to another. Work runs on the editor's GUI thread
in short slices, so large images at high sample counts take minutes with the CPU
oracle. GPU compute splits large samples into [row bands](../architecture/renderer-systems.md#gpu-compute-reference).
Progress advances after the last band. The displayed image updates at powers
of two, every 16th sample and at completion. A capture needs an authored
light, an emissive surface or a [static groom with a backlight](#capture-a-static-groom). Content outside the reference
profile fails with an explanation and keeps any samples already taken. Examples
are a non-finite or zero-length vertex normal, or a texture format the
profile does not retain. The integrator's declared limits apply: RGB only, no
transmission or volumes, a fixed texture mip and a truncated depth. See the
[reference workflow and frozen profile](../architecture/renderer-systems.md#reference-workflow-and-frozen-profile).
Stopping the viewport's device cancels a running capture.

#### Capture a static groom

Use a separate default World for a static strand reference. Copy
[lock.world.json](https://github.com/The-Ludus-Project/Ludus/blob/develop/tests/sdk_consumer/static_groom/lock.world.json)
into your project and put the [Hair Curls black lock](benchmark-scenes.md#check-the-hair-curls-strand-proxy-budget)
at `black_hair.pbrt` under the project root. The optional top-level
`staticGroom` object is edited in JSON. Keep the geometry include with
the World when moving the project.

- `source` names a regular project-relative PBRT file. Use only cylindrical
  uniform cubic B-splines with `point3 P` in world metres and a single
  positive `float width` diameter per shape, in the order used by Hair Curls.
  The limits are 32 MiB of source, 10,000 strands, 4–128 controls per strand,
  640,000 total spans and 1 GiB of combined geometry. Trim the include
  before reloading if it exceeds a limit.
- `absorption` is a nonnegative linear RGB triple per fiber radius.
  `backlight` is nonnegative peak RGB radiance with at least one positive
  component. The light peaks along −Z and falls off as the squared cosine.
- `camera.eye` is a world position. The orthographic camera looks down −Z
  with +Y up. Give its vertical `span` and positive `near` and `far`
  distances in metres, with `near` less than `far`.

Open the World and select **Static groom** as the viewport camera.
Choose **Reference…**, **RT1 reference** and **CPU oracle** or **GPU compute**.
Set **Custom** to 64 samples and depth to 8 for a study pass. The viewport
grid and ordinary raster views do not display strands. Omit other geometry,
lights, Atmosphere and media. See the [capture profile](../architecture/renderer-systems.md#static-strands-in-reference-captures)
for output channels and [paired reproduction](benchmark-scenes.md#reproduce-the-saved-groom-comparison)
for the exact dimensions and seeds.

#### Capture the render graph

For one CPU frame, open **Capture images**, choose **Render graph · CPU** as the source, set **Long side** and choose **Capture**.
Confirm only reviewed native shaders. This freezes the current World and
camera, uses the same configuration and output as [Step on CPU](#pause-the-world-graph-and-inspect-a-pixel)
and leaves the live viewport alone. **Stop** cancels the run. **Save…** writes
the displayed frame as a PNG. Use the paused inspector to read raw pixels
or advance an accumulation.

The native preview build uses the project's selected SDK, Slang compiler
and a host C++ compiler. Start with **Visibility + secondary rays — barebones**
and offscreen exports. The [CPU executor limits](../modules/graphics/render-graph-cpu.md#baseline-gaps)
apply, including opaque static raster geometry. CPU graph execution runs
the authored shaders. Use **RT1 reference** for the independent path tracer.

In the native editor, the **Render graph** source runs the World viewport's
render graph, with its package and output, to the requested samples per pixel at
the frozen camera, and saves the linear mean as a `.lurgcap` file with a PNG
beside it. The preview and PNG use the captured ray pass's ToneMap curve and
exposure multiplier when it has a ToneMap. It needs a project graph in the
viewport. Maximum depth, traversal and comparison describe RT1 and are disabled.
To check a number instead of an image, [save a baseline](render-graph-authoring.md#save-and-compare-a-baseline);
it can link this capture's `comparison.json`.

The **Graph** list chooses what the capture renders. **Viewport output**, the
default, is what the viewport currently draws, and the line below names it, for
example `Project graph main.lurender.json · configuration raytracing · Final output`,
or **Engine default renderer** when the project has no render graph. It also shows
**Force raster** when that is on. That line follows the viewport toolbar while the
window is open, so choose a different configuration or output there. The
comparison uses the same choice.

The list also offers every colour output of every library configuration in the
graph package, written `PointLineMis.lurender.json#PointLineMis.lineSampling`.
Choose one to capture a slow reference template offline, such as
[Salesin & Jarosz](render-graph-authoring.md), without making it the viewport's
graph: the viewport keeps drawing its fast output. The window builds a separate
capture package for that output from the viewport's current generation, the same
saved sources the viewport draws, with a generated root that feeds the library its
scene, camera and colour target and routes the chosen output through Accumulate
and ToneMap. **Capture** waits while it builds, and the status line says
so. The first build of a generation compiles the package's shaders; later captures
of that generation reuse it. The package lives under
`out/render-graph/<graph>/library-captures/`, and the viewport's own package is
never written. The library must be imported by the root graph, as templates applied
from the root canvas are; otherwise the status line asks you to insert it on the
root canvas and build again. Library outputs list the saved graphs, so save new
libraries first.

The capture runs a private copy of the graph on the viewport's device. The
viewport keeps drawing, and its image and accumulation are unchanged. The image
fills in after the first sample and every 16 samples. The saved values are the
Accumulate's own 32-bit mean and per-pixel sample counts, not the displayed or
16-bit output. Only a ray-traced output with an **Accumulate** can be captured:
- a raster output stores display colour, not linear radiance;
- a ray output without an Accumulate shows individual samples;
- **Force raster** draws the engine's default raster graph.

The window explains which applies before you capture. Under **Graph** it says
why the selected output cannot be captured, and **Capture** stays
disabled for the **Render graph** source until you change the configuration or
output in the viewport toolbar, or turn **Force raster** off. The check uses the
graph the viewport has finished loading, so it says nothing while a configuration
is still preparing. Capture then reports any problem itself. Pixels that show the graph's failure colour,
for example where a shader exceeded its query budget, fail the capture and are
counted.

When the graph declares a larger
[capture budget](render-graph-authoring.md#author-pipeline-nodes)
(`capture_visibility_queries`), the capture uses the graph's capture profile. The
window builds it while it is open with **Render graph** or a comparison selected,
from the drawing generation's saved sources, and reuses it until the graph is
rebuilt. **Capture** waits while it builds, and the status line says
which package the capture uses. Without saved sources, as for the engine's
prebuilt default, the capture uses the viewport's runtime package.

A sample is split into bands, each submitted to the GPU on its own. The capture
shares the viewport's GPU queue, so the Editor waits for the band in flight before it
draws its next frame. The capture times every band and aims for about 33 ms each: it
splits a costly row of the image into column tiles and merges cheap rows. After the
first sample the status line reads **Rendering in N bands**. The image and its sample
counts are the same as an unbanded capture's. A graph package cooked before banded
capture fails with a request to rebuild the graph when its capture needs bands. The
[frame interval measurements](../architecture/render-graph-frame-capture.md#editor-frame-interval-during-captures)
give the numbers. `scripts/reference-hdr` converts the file to PFM with a JSON manifest,
as it does reference captures. See the
[frame capture design](../architecture/render-graph-frame-capture.md).

#### Compare surface light { #inspect-a-diffraction-power-budget }

In the native **Reference capture** window, open **Surface light comparison**.
Choose **Pick mesh** beside **Mesh to omit** and select the mesh whose effect
you want to measure. Choose **Pick in viewport** beside **Receiving surface**
and click the flat receiving face. Set **World Z (m)** under **Optional settings**
to enter the measurement plane directly. Escape cancels a pick.

**Compare light** renders with and without the selected mesh using one
frozen camera, render source and World snapshot. The result shows the light
that reaches the receiver in frame with the mesh as a percentage of the light
without it. The live World stays intact. Open **Load existing captures** and
use **Load file…** on each row to compare existing linear `.luhdr` or `.lurgcap`
captures. Keep the same lights, camera, resolution and uniform Lambertian
receiver when preparing files separately. The receiver must have a constant
world Z and fill the image.

The default measurement sums the three linear RGB channels. The **Guide** link
opens the bundled [Compare surface light](../examples/diffraction-power.md)
tutorial.

Open **Optional settings** to measure a single colour, compare with an independent
prediction, or configure a Gaussian beam model. For **Enter a prediction**,
**Allowed difference** is in percentage points relative to the light without
the mesh. A 50% prediction with a 1% allowance passes from 49% to 51%. Select
**Check prediction** to run the comparison.

For a comparison, add a **Reference pattern (optional)** to see where light
lands differently. Use a matching linear capture from an independent
diffraction render. Ludus scales the reference pattern to the predicted
transmission, then shows differences in the spatial distribution. Right-click
the heatmap to copy or save it. See the [power budget setup](render-graph-authoring.md#check-a-diffraction-renders-power-budget).

To audit a single absorbing diffraction mask, choose **Gaussian knife edge**,
**Gaussian single slit** or **Gaussian double slit** under **Optional settings → Comparison**.
These models use a circular, centred, forward-propagating Gaussian beam and an
ideal thin screen that absorbs everywhere outside the openings. The knife
edge opens one half-plane through the centre. Single-slit openings are
centred rectangles. Double-slit openings are identical rectangles placed
symmetrically along world X. Use a face-on camera aligned with world X and
Y and a uniform XY receiver that fills the frame. Keep the background black
and include only direct illumination on the receiver.

Load matched **With mesh** and **Without mesh** captures. Enter the open beam's
irradiance radius at the receiver and, for slits, the beam radius and opening
dimensions at the mask. The irradiance radius is where the beam falls to
1/e² of its central value. Leave **Emitted power** at **Relative power** for
fractions of the source or enter independently calibrated watts. The **Allowed
difference** is a percentage of total beam power in these models.

The report derives **Absorbed by mask** from the beam and openings, calibrates
the open control's integrated radiance using the predicted Gaussian power in
its frame, and measures **Escaped in frame** from the masked capture. It
reports the signed remainder and the power in the outer band. Repeat with a
wider frame and finer sampling before attributing a deficit to the renderer.
The audit covers the declared forward fixture. A scene with reflections, other
absorbers or illumination from the environment needs a budget that measures
those paths as well.

#### Measure the World power budget

In the native World viewport, open **Reference… → World power**, choose a
**Bounce depth**, and select **Measure World power**. The CPU oracle and
GPU-compute reference tracers run the same fixed radiance probes on the loaded
World. The table shows each backend's emitted, absorbed and escaped
scene-linear flux and percentages of emission. If a backend is unavailable,
its column gives the reason. World changes clear the measurement.

Use up to 256 nondegenerate triangles with opaque **Diffuse** materials of
constant base colour, one- or two-sided emissive meshes and a black environment.
Uniform base-colour textures, including the white swatches created by scene
import, are measured automatically. An [Aperture](#apertures) uses its
component's opaque Diffuse screen material automatically. If validation stops on a material,
**Open Material** selects the affected object and opens its Material properties.
For eligible metallic-roughness materials, **Make Diffuse…** previews the
base colour and affected World slots before applying an undoable change.
For a varying base-colour map, change the source material and reimport it.

Disable analytic lights, panel luminaires, atmosphere and absorbing media. Emission
integrates the resolved source radiance over each emitting side, using
\(\pi A L_e\). For absorption, probes integrate incident radiance over
each side of each triangle and weight by the material's RGB absorptance.
For escape, probes integrate outward flux over a sphere enclosing the World.
Both sets of probes call the production reference transport, shading and
accumulation paths.

The signed residual is emitted minus absorbed minus escaped. A positive
residual can include power from paths beyond the bounce limit. The finite
direction and area samples introduce additional uncertainty in either
direction. At 1× density the audit uses 8,192 boundary probes, 128 probes per
absorbing triangle side, and eight transport samples per probe. Increase
**Probe density** to refine the surface and boundary estimates. The flux uses
the scene's linear scale and the displayed total uses Rec. 709 weighting.

When either completed estimate has a residual larger than 10% of emitted
power in either direction, the editor automatically samples 4,096 rays
from the emissive meshes. It estimates the share of emitted power absorbed
on first contact, escaping directly or continuing after reflection, and
names the largest first-contact absorber. The check compares those direct
absorption and escape estimates with the probe totals using a
three-percentage-point margin for sampling uncertainty. Eventual absorption
and escape can only increase as reflected light continues through the World.

The editor reports a **Measurement discrepancy** when a probe estimate falls
below either bound or the probes account for more than 110% of emitted power.
CPU and GPU probes can agree and still miss power from a small emitter.
If the direct check cannot explain the residual, the result is inconclusive.
Increase **Bounce depth** to investigate later reflections or **Probe density**
to investigate sampling error. **Scene setup** messages identify a property or
input that must change for this measurement to run.

#### Measure a field on a virtual detector

Measure the light behind a knife edge, on a window that stays put while you move the
viewport camera.

1. In a default World, choose **Add World Preset → Analytic Half-Plane**, then
   **Directional Light** or **Point Light**, then **Virtual Detector**. The half-plane
   stands at the origin, the light is in front of it and the detector is one metre
   behind. Remove other lights. For a slit or double slit, use **Analytic Planar Mask**
   [with its openings](#place-a-planar-mask) instead of the half-plane.
2. Open **Reference… → Detector** and choose **Measure**. Each table row is a cell,
   with its position, complex field, phase, relative power and status. The power
   ripples on the lit side, passes one quarter at X = 0 and falls off in the shadow.
3. To compare with the GPU, create the **Virtual detector — field behind half-planes**
   graph, build it and show it in the viewport. The picture draws the detector's power
   as a grey scale, where white is 1.5, and unresolved cells in magenta. Choose
   **Measure** again to list the largest difference from the CPU.
4. Move the viewport camera and measure again. Positions and values stay the same.

![Detector tab after a point light measurement: relative power falls through one quarter between X = -0.005 m and X = 0.005 m, and the CPU and graph power columns agree](../assets/editor/virtual-detector-tab.png)

Edit the detector in **Properties**, then **Apply Changes**:

| Field | Meaning |
| --- | --- |
| **Transform** | Position is the window's centre. Local X runs along columns and local Y along rows. Scale multiplies the size |
| **Width**, **Height** | Window size in metres |
| **Columns**, **Rows** | Cells: at most 16,384 together |
| **Footprint samples** | 1 measures the power at each cell's centre. 2 to 4 average the power over the cell's area |
| **Power response** | `uniformV1` weights points equally. `linearXV1` increases sensitivity along local X from zero to twice the mean |
| **Wavelength** | Wavelength in metres; 5 mm by default |
| **Other geometry** | **Reject** leaves a cell unresolved when a mesh, sphere or plane meets one of its paths. **Block Only** blocks that path and marks the cell |

A World has one enabled detector. Its frame is passive and never blocks a ray.
The rectangle bounds the sample grid on the plane. Its centre line follows rows,
the short in-plane stroke points along increasing columns and the other stroke
shows the front normal. The settings are saved with the World.

Select **Analytic Half-Plane** in the World tree. The long line marks the unbounded
edge. The arrow and hatch marks show which side blocks light. Enable **Flip
Covered Side** in **Properties** to swap sides while preserving the front and
edge direction. In a view showing analytic surfaces you can pick the line even
edge-on. You can also pick the detector border or centre line. Use **Move** and
**Rotate** in the viewport or enter the Transform values in **Properties**.
Parent the knife, window and a point light without a fixture mesh to a **Hinge**
to move them together. Keep the hinge and knife at unit scale for World optical
queries.

![Viewport selections of a tilted knife before and after Flip Covered Side, then a passive detector window](../assets/editor/world-optics.png)

The three views show the Editor's selection overlays in isolation. Set the light's
**Source wavelength** to the detector's **Wavelength** in metres, or leave it at
zero to inherit the detector setting. If they differ, correct the values and
measure again. A rejected measurement keeps the previous result.

The report names the light, the sampling and every reason for unresolved cells with
its repair. **Save…** writes a `.ludetector` file: JSON with the quantity, units,
phase convention, boundary condition, light and coherence group, detector frame,
footprint, response and every cell. Version 1 files reopen with uniform sensitivity. Version 2 records the response explicitly. **Open…** reads such a file and compares it with the current
measurement of the same detector. An edited World makes the shown measurement stale.

For the [tagged knife example](../architecture/rendering-workflows.md#send-tagged-knife-edges-to-lusl),
the graph can intentionally omit diffracted terms. Its report counts partial
cells. The saved cell flags keep bit 0 for direct visibility, bit 1 for blocked
geometry and bit 2 for omitted edges. The CPU control always includes every
screen edge. Compare full fields with all edges selected.

[What a cell holds](render-graph-authoring.md#what-a-cell-holds) defines the values,
and [Virtual detector limits](render-graph-authoring.md#virtual-detector-limits) lists what is not measured.

**Replay an extended-source proposal.** Open the knife-edge World below and
choose **Measure**. The report adds a separate **Optical slice** experiment
at the detector centre. It treats the light as the centre of a uniform
rectangle. The table still shows the coherent point-light measurement.
Copy the source and detector IDs, shared World revision, random key and draw
index from the report. Repeating **Measure** with this World repeats the
roots, branch probabilities, selected offset, Jacobian and density per square
metre. **Save…** includes that report in the optional `sliceReplay` field.

Compare the first successful draw with the first null and the deliberately
short one-step solve. A null counts as zero. An exhausted solve invalidates
the estimate. Opening the slit instead reports a missing geometry mapping.
See [the integral and limits](render-graph-authoring.md#qualify-an-incoherent-source-at-a-knife-edge)
before interpreting the draw.

#### Inspect a detector row and sweep the opening

In the native Editor, measure the [shipped single slit](#measure-the-shipped-knife-edge-and-slit).
Select a cell in **Reference… → Detector** and press Enter or choose **Inspect row & sweep…**.
Without a selection the inspector starts at the middle column and row. The inspector
keeps a snapshot. Use **Column** and **Row** to move the marker with the arrow keys.
Columns increase along the displayed world X axis of the detector, rows along its Y
axis. The selected coordinate is in world metres.

![Single-slit inspector showing the centre of row 60 at the 50 mm opening, with the left edge selected and both legs clear](../assets/editor/detector-slit-sweep.png)

Read the plots from top to bottom as real field, imaginary field, wrapped phase in
degrees and relative power. The first three describe the centre. Power uses the
reported footprint. Each plot has its own vertical scale. A zero complex field has
**undefined** phase even when area power is positive. Gaps mark missing values or
a phase wrap. An unresolved cell shows the cause instead of a measurement.

Use the path selector below the plots to inspect the direct term or either leg
through an edge. Each candidate shows its screen ID, diffraction point in
metres and complex amplitude before blocking. Edges of a planar mask share a
screen ID. Use their diffraction points to tell them apart. An earlier rejection
can leave a later leg untested. The centre records do not describe every area sample.
New CPU `.ludetector` files keep these records. Older measurements still open.

To isolate a blocker, select column 60, row 60 in the supplied slit. Set **Other
geometry** to **Block Only**. Add a cube with scale 0.004 on each axis and position
(1, 0, −0.5) m. Measure, then move the cube to (−0.0125, 0, −0.5) m and measure
again. The path from the left edge to the detector is blocked. The direct and
right-edge terms survive. At z = 0.25 m the cube instead blocks the incident leg.
Orbit the viewport and measure again to compare the same coordinate. Remove the
cube before sweeping.

1. Return to the clean slit and measure. Inspect its middle cell. Keep the default
   alternate grid of 61 × 61. **Save recipe…** writes a detector-specific
   `.luexperiment.json` with the scene revision, wavelength, position, grids,
   widths, measurement space and sample count. Use the Detector inspector to
   replay this recipe. Camera captures have different units.
2. Choose **Run sweep**. The CPU reference moves the two screens symmetrically
   in a copy of the World. It measures a 25, 50 and 100 mm opening on both grids
   at 5 mm wavelength. The slit has finite width and unbounded edges parallel to
   world Y. Use two outward-facing half-planes along world X at the same Z with
   one coherent light and no other geometry.
3. Switch trials at the top to compare power and the full row. Column and row
   60 on the original grid correspond to 30 on the alternate grid. Off-centre
   selections must also land exactly on both grids. Each normalized centre
   fraction `(index + 0.5) / count` must match. The inspector refuses a mismatch.
4. The last two trials remove the screens on the alternate grid. A point at
   the centre and the mean of four midpoint powers over the area both give 1
   under this uniform relative field. The area mean is neither the integral
   over the cell nor the squared magnitude of a mean amplitude.
5. **Save results…** writes the recipe and every raw measurement to a new JSON
   file. **Open / replay…** opens those results without a World or GPU. Opening
   a recipe runs it against the matching World snapshot. Reopen the original
   World if its revision changed. Relative power has unit 1. Comparing it with
   camera radiance requires a sensor response and conversion, which this
   inspector does not supply.

#### Measure the shipped diffraction Worlds { #measure-the-shipped-knife-edge-and-slit }

`tests/scenes/diffraction/virtual-detector` holds three Worlds that are ready to measure.
Each has one point source at (0, 0, 0.5) m, a screen at z = 0 and a 0.8 m square
detector at z = −1 m with 121 × 121 cells and a 5 mm wavelength. Nothing else is in
them, so they need no wall, mesh or import.

| World | Screen entities | Opening |
| --- | --- | --- |
| `authoring/knife-edge.world.json` | **Knife** covers x < 0 | x > 0 |
| `authoring/single-slit.world.json` | **Left screen** covers x < −0.025 m, **Right screen** covers x > 0.025 m | 50 mm, centred |
| `authoring/double-slit.world.json` | **Double-slit screen**, one [planar mask](#place-a-planar-mask) | Two of 40 mm, centred at x = ±0.10 m, with 160 mm of screen between them |

1. Choose **File → Open Project** and select that folder. To use the
   Worlds in your own project, copy the files into its `authoring` folder instead.
2. Choose **World → Open World…**, then `authoring/knife-edge.world.json`.
3. Open **Reference… → Detector** and choose **Measure**. At x = 0 the relative power is
   one quarter. In the lit half it ripples around 1, and in the shadow it falls towards 0.
4. Open `authoring/single-slit.world.json` and measure again. The power is symmetric
   about x = 0 and peaks at about 1.32 there. To move a boundary, select a screen and
   change **Position X** in **Properties**. The edge is at the entity's origin. Clear
   **Enabled** on **Right screen** to go from two boundaries to one. Choose **Apply
   Changes**, then measure.
5. Open `authoring/double-slit.world.json` and measure. Its source and detector are those
   of the single slit; only the screen differs. The source is directly visible for
   0.24 m < |x| < 0.36 m, and the shaded centre holds weak fringes.
6. Select **Double-slit screen** and change the gap or a width in **Analytic Surface**:
   **Opening 1 end** and **Opening 2 begin** bound the gap. **Position X** and **Scale X**
   move and stretch the whole screen. Choose **Apply Changes**, then measure. Properties
   refuses openings that touch, overlap or are inverted, names the repair and keeps the
   World and its measurement as they were.
7. To move the window, change the detector's **Position**. The boundaries stay in place.
8. **Undo** restores each edit. **Save** writes both the screen and the detector to the
   World, and a reopened World measures the same values.
9. To compare with the GPU, follow step 3 of
   [Measure a field on a virtual detector](#measure-a-field-on-a-virtual-detector).

![Relative power of the three Worlds along y = 0, and the phase of the double slit's field. Behind the knife edge the power rises through 0.25 at x = 0 to 1.37 and then oscillates around 1. The slit peaks at 1.32. The double slit has two fringed bands where the source is directly visible, and weak fringes between them](../assets/editor/virtual-detector-diffraction-worlds.png)

The curves are the graph's measurements of the saved Worlds. The points are the exact
solution, which shares no code with the measurement. The dashed line is a deliberately
wrong double slit without interference.

To build the knife edge from an empty project:

1. Choose **World → New World…** and remove any light that it contains.
2. Choose **Add World Preset → Analytic Half-Plane** and set **Rotation Z** to 180. The
   screen now covers x < 0.
3. Choose **Add World Preset → Point Light** and set **Position** to 0, 0, 0.5.
4. Choose **Add World Preset → Virtual Detector**. Set **Width** and **Height** to 0.8,
   and **Columns** and **Rows** to 121. Apply the changes, save and measure.
5. For the slit, set **Position X** of the half-plane to −0.025. Add a second **Analytic
   Half-Plane** and set its **Position X** to 0.025.
6. For the double slit, delete both half-planes and choose **Add World Preset → Analytic
   Planar Mask**. Set **Mask openings** to 2, **Opening 1 begin** to −0.12 and **Opening 1
   end** to −0.08. The second opening starts at 0.08 to 0.12.

A detector takes at most 65,536 samples, so 121 × 121 cells allow only one footprint
sample. To average each cell over 4 × 4 points, set **Columns** and **Rows** to 61 first.

To [compare detector responses](render-graph-authoring.md#calibrate-a-planar-detector)
in the saved single slit, set **Columns** and **Rows** to 5 and **Footprint
samples** to 4. Measure with `uniformV1`, save the result, then change only
**Power response** to `linearXV1`. Apply, save and reopen the World and measure
again. Open the saved uniform measurement in the Detector tab to compare the
two responses. The 25 centres and complex fields stay fixed. Compare the
relative power on opposite sides of the central peak. The Detector report separates
weighted mean from integrated relative power over measured cells. For a
one-point footprint the cell powers stay equal and the window weights change.

Orbit and resize with the graph active. Every raw cell should stay fixed.
Move the detector alone to X = 0.1 m and measure again. The weights stay
with the detector while it samples a new part of the field. Undo to recover
the first position.

The detector is an Editor and SDK measurement: Play and cooked games do not run it. The
[control scenes](../architecture/scene-source-format.md#analytic-diffraction-controls)
list the tested values and tolerances.

#### Measure wave power around a PEC screen

Open **Reference… → Wave power** in a native World viewport. For a first
measurement, import `tests/scenes/diffraction/single-slit.luscene.json`, keep
the 5 mm wavelength and 0.15 m box clearance, and choose **Measure PEC screen**.
The calculation runs independently of the active graph and camera. It uses
Ludus's CPU UTD edge evaluator with the soft (Dirichlet) polarization and
its reflection taper. **Load complex probes…** measures another solver's
actual fields, including fields exported from a custom graph.

Use a point light above a finite, thin XY screen with a parallel, passive
sensor below it along world Z. Use one mesh per sheet, each with at most
128 triangles. The screen may have up to 64 axis-aligned boundary segments,
including the outer perimeter. A finite blade, one opening and two openings
all use the same test. Remove overlapping triangles, other emitters, media,
atmosphere and environment lighting. The calculation treats the screen as
a perfect electric conductor (PEC) regardless of its RGB material and
ignores scattering from the sensor. Source intensity cancels in the
normalization. Set the wavelength explicitly to match the graph.

The six faces enclose the entire screen, excluding the light and sensor.
Expand the screen's bounding box by the clearance in every direction.
Leave room for both normal derivative samples between the box and the
source, sensor and screen. For this lossless, source-free volume the
time-averaged net outward power should be zero. Positive residual means
apparent generation and negative means apparent loss. The sensor-side
face alone measures only part of the outgoing power. Inward and outward
totals split **net local** flux by sign, so they do not separate incident
and reflected waves in a standing wave.

The World calculation sums the visible direct wave, a negative image
source wherever the specular point hits metal, and first-order contributions
from the boundary segments. For the time convention `exp(+i ω t)`, the
free field is `exp(-ikr)/r` with `k = 2π/λ`. The outward scalar flux density
is `-Im(conj(u) ∂n u)/(4πk)`. This makes the integral on a sphere around
the free point source one. Form the product **after** adding the fields
so interference contributes. The built-in model omits corner diffraction,
multiple edge interactions and vector polarization coupling. The result
tests that approximation on this geometry. It cannot certify a GPU graph
from a radiance capture.

- Read each signed face integral and the signed net residual as a fraction
  of free-space source power. The tolerance is in percent of reference power.
  Choose it for your application before testing.
- The tool compares the chosen grid to half as many cells per side and
  the central difference step λ/256 to λ/128. It sums absolute face changes
  in percentage points for each comparison. A residual within tolerance
  after adding both changes is preliminary evidence. A residual outside
  tolerance even after subtracting them warrants investigation. Otherwise
  the result is inconclusive. These changes are estimates, without a
  rigorous error bound.
- Double the grid and vary clearance, for example to 0.10 m and 0.20 m.
  Check that the face integrals stabilize at fixed clearance and that the
  net stays small as clearance changes. Unresolved fringes can alias even
  on two successive grids. For the single slit, enable **Omit the specular
  field** as a negative control. Expect a large deficit. Clear it before
  measuring the full field.

##### Export fields from a wave solver

Use `scripts/python/wave_power.py` from the checkout. Run
`python3 scripts/python/wave_power.py plane.luwave` with a fresh file name
and load the file. The plane wave should give −1 W on −Z, +1 W on +Z and
zero net. For a scalar solver, run the following with `scripts/python` on
the Python import path. Replace `evaluate` with the solver's total complex
field at a world point, including absolute propagation phase. The example
box fits the supplied single slit.

```python
from wave_power import scalar_probes, write_probes

def export_slit(evaluate, path):
    wavelength = 0.005
    with open(path, "xb") as output:
        write_probes(output, scalar_probes(evaluate, wavelength / 256),
                     center=(0, 0, 0), extent=(3.3, 3.3, 0.3),
                     grid=128, wavelength=wavelength)
```

For electromagnetic data, set `electromagnetic=True` and supply a callback
`sample(position, normal)` returning complex peak `(E.xyz, H.xyz)` in V/m
and A/m. Set `reference` in watts. The reducer uses the normal component of
`0.5 Re(E × conj(H))` in W/m². See [Staelin, Electromagnetics and Applications,
section 2.7](https://ocw.mit.edu/courses/6-013-electromagnetics-and-applications-spring-2009/MIT6_013S09_chap02.pdf).
A graph can batch the world queries in `box_probes` order and return the
records from a readback buffer. Capture phase before intensity conversion.
For Monte Carlo estimates pass another independently averaged callback as
`independent`. The reducer averages both cross-stream products to avoid
self-products of noisy estimates. Repeat with independent seeds and report
uncertainty. A single file reports a residual only, without a convergence test.

The `.luwave` header is little-endian Python struct `<8siii5d` containing
`LUWAVE01`, component count (1 or 3), stream count (1 or 2), grid size
(8–1024), wavelength (0.000001–1 m), positive reference power and full XYZ
box lengths in metres. Faces are −X, +X, −Y, +Y, −Z, +Z. For normal axis
`a` numbered from zero, the fast coordinate is `(a+1)%3` and the slow one
is `(a+2)%3`, both increasing. Sample the midpoint of each equal-area cell.
Store adjacent streams per cell, each with `u, ∂n u` (outward derivative)
or `Ex, Ey, Ez, Hx, Hy, Hz` in world coordinates. Each complex value is a
binary64 real part followed by a binary64 imaginary part.

#### Compare with the viewport's render graph

In the native editor, select **Compare with…** to expand **Baseline** and
**Graph outputs** in Capture images. The comparison starts with an RT1 baseline
and one graph output. If you selected a graph output for a single capture, it
becomes the first output. Remove the last output to return to single capture.

With an RT1 baseline, the viewport output and automatic graph settings, select
**Capture** to render the reference and compare it with the World viewport's
current graph. This uses the viewport's package, raster fallback, output target
and **Force raster** choice. It uses a private producer on the same device, with
the same frozen camera. When the output can be
[captured](#capture-the-render-graph), the graph side runs to the same samples per
pixel as the reference and is compared in linear space, and **Save…** also writes
`<base>.graph.lurgcap`. The graph side shares the device's readback slots with
the reference and waits while they are busy instead of failing. Otherwise one raster frame is compared, waiting up to 64
frames for an accumulating graph, and the summary says why. The reference covers exactly the graph's output pixels.
A graph that renders at a scaled resolution sets the extent, which can differ
from **Long side**. The comparison measures the scheme the viewport actually
uses. It is not the built-in Lit renderer. The editor's default graph shades the
World's lights, environment and emissive meshes, with
[live diffuse bounce off](render-graph-authoring.md#default-clustered-deferred-lighting),
so indirect light is a difference to expect. The browser editor
has no project graph viewport and offers only the reference.

The preview shows the baseline and graph output in **Side by side**, and
**Difference** shows the signed error. The summary updates as samples
accumulate. The graph image is the
viewport's graph output at the reference camera, whichever graph that is: a
converged capture of an accumulating graph, or one frame of a raster graph. The
summary says which. The render graph side uses the viewport's exposure, but not
the World grid, which the reference never draws. The difference image is orange where
the render graph is brighter than the reference and blue where it is darker. Errors of
the same size look equally strong in either colour. Runs saved by earlier Editors use red
instead of orange. The image is
black where they agree, saturates at 0.25 display units, and is grey where no
reference sample exists yet. The statistics cover pixels with at least one
reference sample. The summary labels an unfinished capture **INCOMPLETE** and a
failed capture **FAILED / INCOMPLETE**. It reports sampled pixels out of the full
image, percentage coverage, and the minimum achieved samples across the whole
image against the requested count. A full first pass is still incomplete until
every pixel reaches the requested count. Metrics from either incomplete state
are explicitly **partial diagnostic metrics**, not a completed reference
comparison. A failure preserves previously committed samples for inspection;
unsampled pixels do not enter the statistics.

| Statistic | Meaning |
| --- | --- |
| MAE, RMSE, max | Mean absolute, root mean squared and largest channel error, render graph minus reference |
| Luminance bias | Mean signed Rec. 709 luminance error; negative means the render graph is darker, for example where it omits indirect light |
| Visibly different | Pixels whose largest display-space channel error exceeds 0.05 (about 13 of 255 levels) |
| PSNR | Display space only, for a peak of one; capped at 100 dB for identical images |
| relMSE | Linear space only: squared error over squared reference plus 0.01, per channel |

The space follows the graph's output format. An `RGBA8Unorm` output is the
displayed image. Its values are compared with the reference after the same
display transform, so a graph that skips tone mapping shows that difference. An
`RGBA16F` output is scene-linear radiance and is compared with the raw reference
means. To compare radiometrically, select an HDR target as the viewport output.
The reference's own Monte Carlo noise is part of every statistic. Read errors
against its sample count, and use more samples before you trust small
differences. A graph that keeps accumulating, such as a progressive ray-traced
graph, is captured after 64 frames, and the summary says so.

**Save…** also writes `<name>.raster.png` (the graph output as displayed),
`<name>.difference.png`, and `<name>.comparison.json`. The JSON records the
metrics, the reference settings, the graph package, output and encoding, and
the frames rendered. Both the summary and JSON preserve reference completion,
failure, coverage and sample-count information; a failed export also records the
capture error. Completion describes reaching the requested sample count, not a
claim that Monte Carlo noise has converged.

#### Compare several render graphs

In **Capture images**, expand **Compare with…** and choose **Add graph output**
for every additional output. To measure a lighting edit, save the original and
edited graphs in separate project folders, such as `graphs/Main` and
`graphs/MyLighting`. Choose each folder's **Default · Final output** on its own
row and leave **RT1 reference** selected. The Editor builds saved configurations
and colour exports separately without switching the viewport. Save edits before
starting. If a source changes before its build, restart the comparison.

The viewport row uses its current output and renderer choice. Library outputs
use the viewport's published generation, so build and preview that graph first.
**Automatic** uses a display frame for raster outputs. Open **Graph settings**
to choose **Display frame** or **Accumulate** explicitly. **Accumulate** records the
linear mean and exact counts. Set graph defaults and use a row override where
needed. The capture applies
the sample target to each accumulating graph and records any graph-authored
warm-up separately. Expected bounces are recorded for matching authored variants.
The shader controls the actual bounce limit, which is reported as unknown.
RT1 uses the sample, depth, traversal and pixel-sampling settings in Capture
images. The default traversal is **GPU compute** when available and **CPU
oracle** otherwise. The results manifest records these settings.

**Capture** freezes the current World and camera for the whole run, renders the
baseline and then runs each output with a private producer. A graph whose output
extent differs from the frozen extent fails its row. Choose an export with view
scale one to compare it at the same resolution.

Choose what every output is measured against under **Baseline**:

| Baseline | What renders | What the metrics measure |
| --- | --- | --- |
| **RT1 reference** | RT1 with the Capture images settings, then each output | Each output against the reference, in its output's space |
| **Graph output *N*** | Row *N* first, then the other outputs; no RT1 | Each other output against row *N*: linear when both rows accumulate, otherwise sRGB display values |
| **None** | Only the outputs; no RT1 | Nothing: the outputs are shown and saved without differences or metrics |
| **Choose display image…** | Only the outputs, at the image's dimensions | Each output against the image, in sRGB display values |

Use a graph output baseline to compare render graphs with each other, for
example an RGB and a wave-optics variant, without waiting for RT1 or measuring
both against a reference neither is meant to match. Its row keeps its place in
the list and renders first. Removing that row returns the baseline to RT1.
Without an RT1 baseline, **Samples** sets each accumulating output's sample
target unless **Graph settings** overrides it. For a saved linear baseline, use
the offline command below.

A run with several outputs opens on **Grid**, which shows the baseline and
every output at once, each with its state and summary. Choose **Side by side**
under an output, or pick it from **Graph output** above the preview, to see it
beside the baseline. **Difference** shows its signed error and the summary
reports its metrics. Right-click any image to copy or save it.

After the run finishes or stops, select **Save…** and choose a location. The new
results folder contains the baseline, individual PNGs and linear captures when
available, and `comparison.json` with the frozen scene and camera,
graph routes, actual sample evidence and metrics. Its `baseline.kind` is `rt1`,
`graph`, `none` or `image`. Each render, difference and linear capture shares a
filename stem with the run position, graph, configuration and output; a graph
output baseline is always run position 1. For example, row 1 of SliceSampling's Default configuration can
produce `01-SliceSampling--Default--color.png` and
`01-SliceSampling--Default--color.difference.png`. The manifest keeps the full
graph label and exact filenames. For older runs, open the manifest in the saved
comparison viewer to see which graph produced each numbered candidate.
A failed row leaves earlier results available. Incomplete results with available pixels are labelled as
diagnostic. **Stop** keeps completed rows and the last readable partial capture.

#### Save and replay bounded rendering experiments

In **Capture images → Compare with…**, expand **Experiment recipe & sweep** to
configure a reusable rendering experiment separately from its immutable result
sets.

1. **Author traversal configurations on the canvas.** In a project render graph,
   you can configure `TriangleLoop` and `ComputeBvh` directly on the graph
   canvas with **Properties** hidden: open a compute ray node's modal Details
   from its canvas context menu, change **Ray traversal**, repair any invalid
   selection locally in the dialog, use Undo/Redo, and save and build the graph.
2. **Preview planned rows, controls, budgets and metrics before launch.** Add
   camera poses with **Add camera** or **Add 3 World poses**, or choose
   **TriangleLoop vs ComputeBvh (3 poses)** to populate the six-row sweep
   (`TriangleLoop` baseline and `ComputeBvh` candidate across three camera poses
   on the saved World). Open the **Planned rows** tab in the preview area to
   verify every planned row, role, pose, repetition, seed, sample count,
   measurement space and estimated storage before clicking **Capture**.
3. **Configure measurement space, seed policy, tolerances and budgets.**
   - **Space / units:** choose **Scene-linear radiance** (`W/(sr·m²)`) for
     accumulating linear captures or **Display sRGB** (`[0, 1]`) for display
     comparisons. Selecting incompatible units (such as **Relative power**,
     mixing a display-frame output or display-image baseline into linear
     radiance, or selecting PSNR in linear space / Relative MSE in display
     space), a missing baseline, or a request exceeding **Max rows**,
     **Max total spp**, or **Max storage** is rejected before GPU dispatch with
     a repair message.
   - **Seed policy and repetitions:** **Matched samples (fixed per pose)**
     assigns the exact same deterministic seed to baseline and candidates at
     each camera pose so pixel differences isolate algorithmic or traversal
     changes rather than Monte Carlo noise. **Independent stochastic repeats**
     assigns distinct deterministic seeds per repeat and variant and reports
     repeat mean, sample standard deviation and standard error separately from
     matched-sample comparisons.
   - **Tolerances and timing:** optional **Max RMSE** and **Max error** bounds
     produce explicit `PASS`, `FAIL` or `DIAGNOSTIC` verdicts per candidate row.
     End-to-end timing ratios against the baseline are reported only when the
     candidate row passes equivalence tolerances.
   - **Save and load recipes:** **Save recipe…** writes an editable
     `.luexperiment.json` file; **Load recipe…** reloads it into the panel
     without touching earlier result folders.
4. **Freeze inputs and preserve every row state.** Clicking **Capture** freezes
   the current World extraction, World file SHA-256, all camera poses and the
   published graph generation before dispatching isolated capture producers.
   Editing the live World or navigating the viewport during a run does not
   mutate the frozen trial. Each result folder writes `recipe.luexperiment.json`,
   per-row `.png`, `.lurgcap`/`.luhdr`, `.difference.png`, and `comparison.json`
   (schema version 2) containing input revisions, cooked package SHA-256,
   compiled pass/traversal bindings, device/driver/tool versions, sample and
   warm-up counts, raw linear pixel observations, prepare/render/total timings,
   tolerance verdicts and repeat summaries. **Stop** cancels the active row
   (preserving any partial readback), marks every unstarted row `skipped` and
   keeps all completed rows intact.
5. **Reopen and repeat a single row without rebuilding.** Use **Tools → Open
   saved comparison…** (or **Open saved…** in the experiment panel) to inspect
   either legacy v1 or v2 experiment manifests without rebuilding or requiring a
   GPU. From a saved experiment, choose **Repeat row** on any completed,
   cancelled, skipped or failed row to rerun just that row into a new immutable
   results folder. The original results folder stays untouched, the new manifest
   links back to its parent and explicitly lists every changed World, scene,
   graph, package, device or tool revision, and unavailable devices are flagged
   explicitly.

#### Replay one raw input through two reconstruction routes

Open **Capture images** and select the **Reconstruction comparison** tab to
replay a single immutable raw input through two reconstruction routes without
re-tracing the scene or changing random samples.

1. **Freeze one raw input buffer.** Click **Freeze current capture** after
   completing or stopping a linear **Render graph** or **RT1 reference** capture,
   or click **Load raw capture…** to load a saved `.lurgcap`, `.luhdr` or
   display `.png` file. The frozen summary exposes the cryptographic input
   SHA-256 identity, resolution, sample count (min, max and target samples per
   pixel), color space (**Scene-linear radiance** vs **Display sRGB**), display
   conversion order (`Scene-linear float32 RGB → Exposure → ToneCurve → Clamp →
   sRGB`), raw buffer size and freeze time.
2. **Choose two reconstruction routes and verify admission.** Select **Route A**
   and **Route B** from **Raw accumulation (unfiltered)**, admitted **OIDN RT
   HDR** quality modes (**Fast**, **Balanced** or **High**), or **Temporal
   history (EMA)**.
   - **Immutability and validation:** the runner hashes the frozen source bytes
     before and after each route to verify the raw buffer stays unchanged.
     Mismatched extents, mismatched spaces (for example passing a tone-mapped
     display `.png` to a linear HDR filter) and unavailable filters (such as
     OIDN on non-OIDN builds or unsupported devices) are rejected or reported
     explicitly with next-step guidance.
   - **Failure isolation and evidence boundary:** when a filter fails or is
     unavailable, the frozen raw input and raw passthrough comparison remain
     available. Every filtered output is explicitly marked as a reconstruction
     result and is never reported as reference transport evidence.
3. **Inspect the same pixel across input, outputs and residuals.** Click or drag
   in any tile, use the **Selected pixel X** and **Y** controls, or focus any
   image tile and use the arrow keys (`Shift` + arrow for 10-pixel steps). A
   synchronized crosshair marks the same `(x, y)` coordinate across the frozen
   input, Route A output and residual (`A − Input`), Route B output and residual
   (`B − Input`), and cross-route difference (`B − A`), with linear RGB,
   luminance, sRGB and sample-count readouts.
4. **Measure processing cost separately and exercise temporal history resets.**
   Each route reports preparation time, execution time and total processing time
   separately from scene capture, alongside host working bytes, device buffer
   bytes, OIDN's external 256 MiB scratch target and temporal history bytes. For
   **Temporal history (EMA)**, declared history inputs (`previous_color`,
   `motion_vectors`, `depth` and `camera_cut_flag`) are validated before
   execution; missing or extent-mismatched inputs are rejected. Use **Mark next
   step as camera cut**, **Reset history now**, or load a resized frozen buffer
   to verify that prior history resets cleanly with zero ghosting.
5. **Save and reopen the processing chain.** Click **Save processing chain…** to
   write `reconstruction_chain.lurecon.json` alongside immutable frozen raw,
   reconstructed linear, display PNG and residual PNG artifacts. Click **Reopen
   processing chain…** to reload and inspect a saved chain without a live GPU or
   OIDN runtime; reopening verifies the frozen raw SHA-256 before restoring the
   outputs, separate cost measurements and selected pixel.
6. **Author Denoise nodes on the canvas.** In a project render graph, edit a
   **Denoise** node's quality, disable/enable state, local validation/repair,
   undo and save directly from the graph canvas context menu and modal Details
   with **Properties** hidden. The cubic upscale benchmark in
   [#1436](https://github.com/The-Ludus-Project/Ludus/issues/1436) remains
   separate.

#### Compare an edited graph with the original

Save the original and edited graphs in separate folders, such as
`graphs/Main` and `graphs/MyLighting`.

1. Open the World and set the camera. Choose **Reference… → Compare with…**
   in the viewport toolbar and keep **RT1 reference** as the baseline.
2. Select the saved output from `graphs/Main` in the first row. Choose
   **Add graph output** and select the matching output from `graphs/MyLighting`.
   Check the folder, configuration and colour export on each row.
3. Choose **Capture** once. Both rows use the same World, camera, image size
   and reference. For raster outputs, leave **Graph settings** on **Automatic**
   to measure the display frames.
4. Choose **Save…** and [reopen the comparison](#reopen-a-saved-graph-comparison).
   Check that both rows completed in the same measurement space. Lower RMSE
   means closer agreement with the reference across the whole image.
   Inspect **Difference** to see where the lighting changed.

If the values are close, repeat a capture to check how much they vary.

#### Reopen a saved graph comparison

Choose **Tools → Open saved comparison…**. For one output compared with RT1,
select `<name>.comparison.json`. Keep `<name>.png`, `<name>.raster.png` and
`<name>.difference.png` beside it with their original names. For several outputs,
select `comparison.json` in the saved results folder and keep its PNGs there.
The viewer keeps the shared baseline beside the scrollable series, with every
candidate's render, saved difference, error metrics and status in run order. A
graph output baseline is the first row of the series, and a run without a
baseline shows only the renders.
Failed and skipped rows remain visible. Choose **Open full image** to inspect an
original PNG at full resolution.

The viewer uses the metrics and difference images saved by the run. It can open
results from earlier versions of Compare graphs and needs no live render graph
or GPU device.

#### Compare saved captures or image files

Use `scripts/compare-render` to reopen a comparison or measure two images
outside the editor. To compare the viewport output against RT1, choose
**Compare with…** in **Reference…**, then select **Capture** and **Save…**. A graph with linear accumulation saves both
`<base>.luhdr` and `<base>.graph.lurgcap` from the same frozen camera.
For display-only output, compare the saved reference PNG and
`<base>.raster.png`, or use any two supported image files.

Install NumPy and Pillow in a Python 3.10 or newer environment, then run from
the Ludus checkout with the expected image first.

```bash
python -m pip install numpy Pillow
python scripts/compare-render scene.luhdr graph-a.lurgcap graph-b.lurgcap -o linear-report.html
python scripts/compare-render expected.png actual.png -o display-report.html
```

Open the HTML report in a browser for side-by-side, wipe and error heatmap
views. Use the candidate menu to switch between several inputs against the same
baseline. The file embeds its images and data for offline use. The command also
writes JSON to standard output with the full metrics and input metadata. The
heatmap shows the largest absolute RGB channel error per pixel. Black marks an
exact match. A nonzero error starts at dark red and gets brighter through orange
to pale yellow at `--diff-scale` (0.25 by default) or more. Its CIELAB lightness
rises linearly from 20 to 95, so a brighter pixel always has a larger error, in
greyscale and under common colour-vision deficiencies. Even the smallest
nonzero error stands clear of black. Diagonal grey stripes mark pixels missing a
sample on either side, so they cannot be mistaken for any error value. The
legend labels the scale in the compared encoding: normalized sRGB from 0 to 1,
or scene-linear RGB. All candidates in one report share the scale. Changing it
leaves the metrics and exit status unchanged.

Both inputs need the same pixel dimensions and comparison space. HDR captures
use their raw scene-linear RGB values. Preview images compress each channel with
`x / (1 + x)` before sRGB encoding. For display comparisons the tool reads still
8-bit PNG, JPEG and WebP, applies EXIF orientation, converts embedded ICC profiles
to sRGB, assumes sRGB for untagged images and composites alpha over black.

The report includes MAE, RMSE, largest channel error and its pixel coordinates,
and signed Rec. 709 luminance bias. Linear comparisons also report relative MSE
with the baseline in the denominator (`error² / (baseline² + 0.01)`).
Display comparisons report PSNR with peak one and a cap of 100 dB.
For HDR captures, metrics cover only pixels with a committed sample on both sides.
The report flags partial or failed captures and differences in recorded cameras.
For comparisons across capture formats, verify that both captures used the same
World. The formats record different kinds of scene identity.
For two reference captures, the report names each setting that changes the
image and differs between them, such as the optical connection, and
polarimetric settings that [the files do not record](../architecture/renderer-systems.md#raw-capture-and-installed-sdk).

For a regression check, add `--max-rmse` with a finite, nonnegative tolerance
chosen for the fixture. RMSE is measured in raw scene-linear RGB for captures
and in normalized sRGB (0 to 1) for display images. Use `--max-rmse 0` for an
exact comparison of the decoded RGB values. Keep the World, camera, output
route, sampling budget and display transform matched as applicable. Metadata
differences appear as diagnostic warnings.

```bash
python scripts/compare-render expected.png actual.png --max-rmse 0.002 -o regression.html
```

The command exits with 0 when every candidate meets the bound, and with 1 if
any exceeds it, an HDR capture is partial or failed, or reference captures differ
in or omit a setting that changes the image. Both outcomes write JSON
and an HTML report with each candidate's verdict. Input and usage errors, including
a pair with no jointly sampled pixels, exit with 2.

### Independent Linux Vulkan raster baseline

The Linux Editor CI job captures the authored `Main/output` export of the
`Default` configuration from the saved cube World. The native Editor capture
uses the World's `preview.camera` and the viewport raster capture path. A
standalone installed-SDK app reopens the same World, mesh and cooked graph
after relocation. The app reads its inputs from its package directory.

At 96 × 64 pixels an orthographic camera with an eight-metre vertical span
covers eight pixels per metre. Relative to the camera, the cube extends from
−2 to 0 metres horizontally and from 0 to 2 metres vertically. On the
top-left-origin image its red face therefore covers columns 32–47 and rows
16–31, inclusive. Every other pixel has the black clear colour. Pixel centres
fall strictly inside or outside the silhouette. The graph writes flat colour
at the exact RGBA8 endpoints with one sample per pixel.

The full Linux Editor batch runs this check. To run it on a branch, dispatch
the `ci` workflow with `validation_tier=full` and `evidence_job=editor`. Open the resulting
`raster-baseline-vulkan` artifact. The `baseline.html` heatmaps
and `baseline.json` metrics compare two fresh captures per host with the
independent rectangle. The zero RMSE threshold requires exact decoded RGB
repeatability. The negative control changes the saved tint from red to green
and captures both hosts again. Its `deliberate-failure.html` heatmaps should
highlight exactly the 256 cube pixels. Two channels change by one on each,
giving a normalized RGB RMSE of 1/6. The artifact includes the PNGs, driver
version, graph digest, export names and per-run adapter logs.

#### Locating raster errors with FLIP

Try the [shuffled maps](images/raster-baseline-trials.png) before reading the
key. Mark the location and shape of each change, or leave the frame blank.
Each tile shows the full frame at 3× with nearest-neighbour enlargement.

**Keep the existing absolute-error heatmap.** In a visual inspection by the
coding agent with case and host labels hidden, both maps located all three
changes on both hosts and left the repeats blank. FLIP made the single column
look several pixels wide and rounded the patch. It found no extra change and
gave less precise boundaries. This checks localization on a flat cube.
It gives no human detection threshold or result for textured scenes.

![The two hosts agree. Absolute error outlines the exact green face, narrow edge and smaller interior square. FLIP spreads the response beyond each outline.](images/raster-baseline-flip.png)

The [validated Linux Vulkan batch](https://github.com/The-Ludus-Project/Ludus/actions/runs/47503377465)
used Mesa llvmpipe 25.2.8. The offline comparison read the root PNGs of
[raster-baseline-vulkan](https://github.com/The-Ludus-Project/Ludus/actions/runs/47503377465/artifacts/15927624550)
separately for `editor` and `sdk`. Both `first` and `repeat` matched `expected.png`
pixel for pixel on each host. The saved `green` captures changed just the
projected face. Both hosts produced identical decoded RGB and difference
maps, so the figure shows the common result at 2×. The key lists **absolute
error / FLIP** for each host. Scores and pixel counts are per host.

| Pair | Editor | Relocated SDK | RGB RMSE | Mean FLIP | Peak FLIP | Changed pixels | Extra pixels at half peak, absolute / FLIP |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: |
| First vs repeat | J / B | D / M | 0 | 0 | 0 | 0 | 0 / 0 |
| Expected vs green | F / O | N / I | 0.166667 | 0.076037 | 0.992021 | 256 | 0 / 164 |
| First vs edge | G / H | C / A | 0.005546 | 0.005010 | 0.335794 | 16 | 0 / 52 |
| First vs interior | E / L | K / P | 0.005546 | 0.006869 | 0.392901 | 64 | 0 / 14 |

**Reproduce the pairs.** Use the 96 × 64 grid above, with inclusive bounds
from the top left. The masks were fixed before evaluation. Green covers
x = 32–47, y = 16–31. For the two smaller changes, start each with a fresh
copy of that host's red `first` capture. These edits simulate faults offline.

- Darken the left edge at x = 32, y = 16–31 by changing red from 255 to 207.
- Darken the interior at x = 39–46, y = 22–29 by changing red from 255 to 231.

Leave every other channel and pixel unchanged. Both edits give the same
squared error in code values because 16 × 48² = 64 × 24². Divide by
96 × 64 × 3 × 255² and take the square root for normalized RGB RMSE.

**Viewing and scoring.** Use the opaque PNG values as sRGB at 0 EV, with
no tone mapping, alignment shift or resizing. Assume one display pixel
per sample at 67 pixels per degree. The enlargements only aid inspection.
The existing `scripts/compare-render` map uses maximum absolute channel
error with full scale 0.25. For [NVIDIA's flip-evaluator 1.7](https://pypi.org/project/flip-evaluator/1.7/),
pass height × width × RGB float32 arrays divided by 255 to
`evaluate(reference, candidate, "LDR", inputsRGB=True, applyMagma=False, parameters={"ppd": 67.0})`.
Take the mean over all 6,144 scalar scores. Use `applyMagma=True` only for
the fixed 0–1 colour display.

For each scalar map, count positive values at least half its own peak.
Both measures included every pixel in each declared mask. The final column
counts responses outside it. This tests how tightly the response follows
the edit, without treating the cutoff as a visibility threshold. FLIP
gave the interior a higher mean than the edge despite equal RMSE.
That distinction did not improve localization, so neither the Editor nor
the SDK needs a FLIP dependency. The existing RMSE gate stays unchanged.

Thanks to Holly Rushmeier et al., [*Comparing Real and Synthetic Images:
Some Ideas About Metrics*](https://eta-publications.lbl.gov/sites/default/files/37859.pdf)
(Rendering Techniques ’95, §§2–3), for separating appearance from numerical
accuracy and highlighting registration, and Pontus Andersson et al.,
[*FLIP: A Difference Evaluator for Alternating Images*](https://research.nvidia.com/publication/flip)
(HPG 2020), for the perceptual map. The [viewing conditions experiment](https://github.com/The-Ludus-Project/Ludus/issues/2567)
can reuse the edge pair. For direct HDR comparisons use
[HDR-FLIP](https://research.nvidia.com/labs/rtr/publication/andersson2021visualizinga/)
and keep scene-linear RMSE for acceptance.

#### Label export baseline

The same job checks a categorical export. The saved `labels.world.json` places a
red foreground cube and a blue rear cube three metres behind it, offset by one
metre right and down. The cooked graph in `tests/sdk_consumer/raster_baseline/labels`
has two static raster passes from the same camera and extent. `Main/labels`
writes the visibility-buffer identity. Alpha is the object's position among the
World's renderables plus one, RGB is its mesh-local triangle, and the cleared
background is zero in every channel. The [visibility codec](render-graph-authoring.md#raster-first-hits-and-secondary-rays)
reserves alpha 255 for invalid data. Above 254 renderables the graph rejects
the extraction before either export and the preview keeps the previous view.
Reduce the renderables in the view or switch to a configuration without visibility.
`Main/color` writes the matching flat
tints. Neither export is tone mapped, blended, filtered or display-converted.
The Editor saves each export's raw RGBA8 bytes, so the alpha identity survives.
The installed-SDK app captures both from the same package with
`raster_capture labels.world.json labels.lurgrt Main/labels labels.png Main/color color.png`.
The overflow check puts the foreground cube after 254 rear cubes. It requires
the SDK app to report both counts and write neither PNG.

`labels.py` predicts the label grid without the renderer. It projects the cube
mesh through the saved orthographic camera at every pixel centre and keeps the
nearest face. The foreground covers columns 32–47 and rows 16–31. The rear cube
shows 192 pixels in columns 40–55 and rows 24–39, with the 8 × 8 overlap hidden
behind the foreground. Silhouettes fall on pixel boundaries, and the prediction
rejects a pixel centre on any silhouette. A centre on the diagonal shared by a
face's two triangles may carry either triangle; the check accepts exactly those
two. Every other pixel must match its label and triangle exactly.

Both hosts run each phase. Two fresh runs must match the prediction. An
appearance-only edit changes both tints; the label bytes must not change, and
the colour export must show the new tints. A geometry edit moves the foreground
half a metre right. Exactly 128 labels change, and the captures must follow the
new prediction. The negative control reorders the two renderables, which swaps
their labels. Its captures must match the swapped prediction and fail the saved
one on all 448 labelled pixels. The `labels/` folder of the
`raster-baseline-vulkan` artifact holds the raw label PNGs and per-capture
JSON. It also has label views that draw labels 1 and 2 in orange and cyan,
plus HTML heatmaps for each phase, with the swap's failing `swap-label.html`.

#### Masked producer baseline

The job also runs a split raster calculation from a saved World: a masked
visibility producer, its resolve, and a forward control without the split. The
setup:

- `masked.world.json` places the label baseline's two cubes. The near cube's
  renderable `coverage` is `masked` with `Threshold` 0.5. The rear cube is
  `opaque`; its `Threshold` is 0, because the graph reads the value for every
  drawn item.
- The job opts the copied starter schema and descriptor in to `coverage`, as a
  project does ([masked coverage](#masked-coverage-and-per-draw-values)).
- The graph in `tests/sdk_consumer/raster_baseline/masked` draws an opaque
  producer, then a masked producer that discards fragments left of the
  threshold in mesh space. `Main/labels` exports the visibility buffer they
  leave. `Main/resolved` exports a resolve that colours each pixel by its
  visible renderable: the first red, the second green, black for none.
- `Main/forward` is the control. Two GraphicsPipeline passes draw the same
  opaque and masked items with the same coverage, and each fragment writes its
  renderable's colour itself. Nothing is stored at a pixel for a later pass to
  read, so where the split and the control differ, the resolve read a value
  that does not belong to the visible fragment. Both share
  `instance_colors.slang`.
- Both hosts fill `Mask.Threshold` by name from the package's names file. The
  installed-SDK app captures the exports with
  `raster_capture masked.world.json masked.lurgrt Main/labels labels.png Main/resolved resolved.png Main/forward forward.png`.

`labels.py` predicts the masked coverage too: a masked cube covers a pixel only
where its mesh-space X is at least its threshold, and the boundary falls between
pixel centres. The near cube keeps its right quarter, 64 pixels. In its discarded
part the rear cube shows through, 224 rear pixels in all. In every phase below,
the labels, the resolve and the forward control must match the prediction exactly
unless the phase says otherwise. The phases:

- **First and repeat:** two fresh runs.
- **Threshold edit:** the threshold rises to 0.75, so the near cube gives up two
  more columns. Exactly 32 labels change.
- **Opaque control:** the near cube becomes opaque. Its captures must match the
  opaque prediction, and `opaque-against-masked-resolved.html` must fail the
  saved one.
- **Reversed submission:** the two renderables swap places in the World, so they
  swap instances and draw order. The near cube's threshold travels with it, and
  the depth test keeps the same visible surfaces: the prediction only exchanges
  the two identities.
- **Far masked:** the near cube is opaque and the rear cube is masked from 0.5 m
  left of its centre. The masked surface is now the far one and draws after the
  near cube; four of its kept columns lie behind the near cube, where only the
  depth test hides them.
- **Mismatched producer:** the job swaps in `editor_masked_mismatched_baseline`,
  the same graph with `masked_mismatched/main_shaders/masked.slang` in place of
  the producer's fragments. That producer keeps fragments only from 0.25 m right
  of the authored boundary, while the forward control keeps the authored one.
  Its labels and resolve must match the prediction for the shifted boundary, and
  its forward control the saved prediction. `mismatched-against-masked-resolved.html`
  must fail the saved prediction, and the split and forward exports must differ in
  exactly the 32 pixels between the two boundaries.

The `masked/` folder of the artifact holds the World of each phase, the
coverage-enabled schema, both packages' names files, the PNGs, the per-capture
label JSON and the heatmaps.

The phases follow Mark and Proudfoot's distinction between the intermediate
results of a raster fragment and the values stored at its screen address
([*The F-Buffer*, GH '01, sections 1 and 3](https://graphics.stanford.edu/projects/shading/pubs/hwws2001-fbuffer/fbuffer.pdf)).

### Import frame evidence

An import publishes its catalog only after the viewport completes a frame of the
imported scene. [Which completion may accept an import](../architecture/editor-gui-systems.md#which-completion-may-accept-an-import)
owns that rule. The images come from the regression that finishes a frame of the
first scene after the second import was requested, on Linux with lavapipe Vulkan.

![One square: the first scene, held while the second import waits](../assets/editor/import-held-first.png)

*Held image. The first scene has one square. Its late frame has completed, and
the document, catalog and image are unchanged.*

![Two squares: the second scene, after its own frame completed](../assets/editor/import-committed-second.png)

*Committed image. The second scene has two squares. Its own first frame published
the catalog once.*

| Producer | Evidence |
| --- | --- |
| Built-in raster view, native | lavapipe Vulkan: `preview_generation_tests.cpp` and `level_workspace_tests.cpp` cover a late frame with and without a resource restart, reopening the first scene, and release of the shown image's lease |
| Project graph, native | lavapipe Vulkan: `render_graph_preview_tests.cpp` covers a late frame, reopening, an empty World and a late extraction failure |
| Import transaction | `level_workspace_tests.cpp` drives cancel, failure, retry, identical content and a viewport that cannot present |
| Built-in raster view, browser | SwiftShader WebGPU in Chromium: [`editor_viewport.mjs --import-frames`](tools/web-browser-tests.md#browser-editor-viewport) holds a frame of the first scene, starts a second import and releases only that frame |
| Project graph, browser | SwiftShader WebGPU and WebGL 2: the authored-graph journey opens and edits a World through this producer; no run has held its frame past a later request |

The browser draws straight to the page canvas, so the second scene can appear there
before its frame completes. The World and its catalog still wait for that frame.

Lavapipe and SwiftShader are software adapters. Physical Vulkan, Metal, D3D12 and
WebGPU adapters have not run these cases; [#4414](https://github.com/The-Ludus-Project/Ludus/issues/4414)
owns those runs and the browser project graph's late frame. To write the images again, set `LUDUS_EDITOR_IMPORT_FRAME_CAPTURE`
to a directory and run `ludus_editor_tests "Import holds*"`.

## S4 scene authoring

World owns the world-demo adapter as well as 3D scene placement. Its sample
[World files](../examples/world-demo.md#edit-levels-and-gameplay) declare
`ludus.world-demo.v1`; the shipped `apps/world_demo/authoring/world.schema.json`
defines Transform, Player, Enemy, Exit, Collision box and Level settings.
Actors, static boxes and settings all appear in the same World entity list and
component inspector. The runtime projects settings and boxes into level data;
they do not become gameplay registry entities merely because they are editable.

1. Open the engine project with `ludus_world_demo` selected, then **World → Open
   World… → apps/world_demo/levels/first-room.world.json** (inside its saved source root).
   A standalone copy can place the supplied schema at `authoring/world.schema.json`;
   when no project schema exists, the known sample schema is available in the editor.
2. Select `player-start` or `guard-a`. Edit Transform position in metres, rotation
   in radians, positive scale or the role's gameplay fields. **Apply Changes**,
   **Reset Fields**, **Save World** and Undo/Redo have the same behavior as other Worlds.
3. Select `floor` to edit collision center/extents, or **Level settings** to edit
   bounds, camera and seed. The seed is decimal text so all unsigned 64-bit values
   survive the JSON/inspector boundary exactly.
4. Duplicate an enemy/exit with **Duplicate**. Its new ID, or its version-2 label,
   fits the game's 31-byte identity limit. Add Entity and Add Component can assemble new recipes; unfinished
   recipes remain editable, while Save/preview reject incompatible role combinations,
   broken player targets, invalid bounds, excess capacity or missing settings.

The player accepts at most 64 KiB, 32 actors and 16 collision boxes, one settings
entity and exactly one player. Runtime-only handles never enter the file.
Old v1 world-demo `.json` levels open through this same command: they become
unsaved sibling `.world.json` documents, and Save writes the sibling. The original
file remains intact; conversion refuses an existing destination. This is an import
compatibility path, not a second editor or save workflow.

### Render a World-demo World in the World viewport

A World-demo World renders in the same embedded World viewport as every other
World without an imported scene, through the engine Renderer. The editor builds
the game's own World from the applied document without ticking it. It then
converts the game's first extracted frame with the player's `render_items`
builders: one unit quad per collision box, scatter placement and actor, with
the player's colours and draw order. Edit and Play therefore draw the same
geometry. The viewport opens through **Game camera**, the level's authored camera.
It starts in **Albedo** shading, because these flat-colour boxes have no surface
detail for Solid's neutral material. **View through** and the shading menu still
offer the editor camera and the other modes. Applying a valid field, Undo/Redo and
Discard re-extract the frame. Pending or invalid fields keep the last drawable
image. The Render Preview tool window's render-graph preview attaches to this viewport as it
does for any World.

The viewport and the standalone player both present through the Renderer's
`RasterViewport`, so they show the same pixels: the level's linear material
colours, tone-mapped and sRGB-encoded once, with the room floor as the first draw
and the Renderer's black clear outside the level bounds.

There is no separate authoring window and no keyboard transform gesture. Edit
transforms in the World inspector, as for every other World. Viewport picking and
gizmos are later work for all Worlds; see
[Play in the editor viewport](../architecture/editor-gui-systems.md#play-in-the-editor-viewport).

### Repair a stale scatter candidate

A World-demo World shows a **Scatter** tab beside Lights, Materials and
Environment. It stages the rooms' scatter through the
[staged generation executor](../architecture/procedural-content-generation.md#p1-staged-scatter-generation)
and keeps an accepted set of placements that changes only when you publish.
The tab generates the open World's room from its applied draft, together with
every other World-demo room saved beside it (for example `first-room.world.json`
and `second-room.world.json` in `apps/world_demo/levels`). A sibling World in the
same catalog room as the open one is left out, because the draft is that room's
input.

1. Select **Stage Candidate**, then **Publish**. The placement list shows each
   accepted placement by room, layer, cell and candidate index, with its
   position in lattice units, variant, rotation (in 1/65536 turns and degrees)
   and scale.
2. Select a placement of the open World's room and edit its values under
   **Override**. The fields stay inside the placement's cell and the layer's
   variant and scale ranges. **Apply Override** locks the placement at those
   values; **Remove Override** lets generation choose them again. To override a
   placement of another room, open that room's World: each World saves only its
   own room's overrides.
3. **Stage Candidate** generates the override. Only the overridden layer runs
   again; the evaluation list names each layer **Executed** or **Cache hit**.
4. If you edit an override while the candidate is pending, **Publish** refuses
   it, and the accepted placements and revision stay unchanged. The conflict
   list names each disagreement by placement and property (**Position**,
   **Variant**, **Rotation**, **Scale**, **Presence** for a placement the
   candidate lacks, or **Override removed**), with the authored and the
   candidate value side by side.
5. **Keep Authored Values and Retry** stages the current overrides and publishes
   them. Only the edited room's layer runs again, and every other room's layers
   are cache hits. **Reject Proposal** discards the candidate instead; the
   accepted placements and your overrides stay, and the next candidate you stage
   and publish carries the authored values.

An override that generation cannot honour, such as a position inside the
keep-out around a spawn point, exit or collision box, makes the candidate
unpublishable. The conflict list then names the placement and the reason.
Selecting a conflict selects its placement, so you can edit or remove its
override there and stage again.

An override belongs to its placement's identity (room, layer, cell and
candidate), not to its row number. When an edit to another layer moves the
placement in the list, the override follows it. When an edit removes the
identity itself, the override is orphaned. This happens when a keep-out now
covers the placement, when the layer has fewer candidates per cell, or when the
layer was deleted. The conflict names the missing placement and why it is no
longer generated. A deleted layer appears by its number, such as **layer 2
(removed)**. The override is never moved to a similar placement nearby, and the
accepted placements stay until you publish. Only **Remove Override** is
available for an orphan whose layer was deleted.

While a candidate is pending, the layer quality list sets each layer's
accepted counts beside the candidate's. Each layer shows how many candidates it
accepted, and how many it locked, and how many the keep-outs, thinning, the
region and out-of-range overrides excluded. Two candidates with the same number
of placements can differ here. For example, a keep-out over a placement can let
the placement it outranked survive. Each count names the staging run that
recorded it, such as **ran in candidate 3** or **reused from candidate 1**. A
layer read from a cache entry that no stage of this session ran shows **Not
recorded**. Edit and stage that layer to count it. Expand a layer to see its
changed placements; the list shows up to eight and counts the rest. Selecting
one shows the stage and rule that removed, added or changed it, such as
**Removed at the eligibility stage: inside keep-out 2**. It also selects the
placement in the placement list. **Reject** keeps the accepted placements, and
the game still places those.

Applying or removing an override and publishing are World edits: **Undo**
reverts them, and **Save World** writes the room's overrides and accepted
placements into the World's `scatter_generation` member. Play and the World
demo then place exactly the saved accepted placements instead of generating
the room. A room without saved accepted placements is still generated from its
recipe. When you reopen the World, the tab accepts the saved placements again
if they regenerate from the room's recipe and overrides. The line under the
status names what the game places for each room:

- **the game generates its scatter**: nothing is published yet. Publish and
  save to keep the placements.
- **the game places the saved accepted placements**: the saved placements are
  current.
- **the recipe or overrides changed since publication**: stage and publish
  again to update what the game places.
- **the saved accepted placements no longer regenerate**: the room's recipe
  changed outside this tab, or you undid a publication. The game still places
  the saved placements; stage and publish to replace them.
- **the game cannot load the room**: a saved placement no longer fits the
  room's scatter layers, for example after removing a variant. Stage, publish
  and save to replace them.

The offscreen regression cases cover the stale refusal, the conflict list,
retry, rejection, an unhonourable override, saving, undoing and reopening the
accepted placements that the World demo then places, an override that
follows its placement through an edit to another layer and is then orphaned and
removed, and the layer quality list after a guard is moved onto a placement:

```bash
QT_QPA_PLATFORM=offscreen out/build/macos-clang-debug/apps/editor/ludus_editor_tests '[scatter]'
```

### Enable the rendered authoring surface

Native editor builds enable `LUDUS_EDITOR_RENDER_PREVIEW` by default. Normal
`init.sh` editor setup prepares the pinned tools and builds preview automatically:

```bash
./init.sh --cli linux-clang-development --preset-only --with-editor
```

For a lightweight document-only build, use `--with-editor --no-editor-preview`
or clear the preview checkbox in **Advanced setup**. Manual CMake builds can use
`-DLUDUS_EDITOR_RENDER_PREVIEW=OFF`; browser editor builds keep preview off by
default. Existing manual CMake caches retain their explicit option value.

To prepare tools and select additional rendered sample targets manually on Linux:

```bash
./init.sh --cli linux-clang-development --preset-only --with-editor --with-tests
./scripts/shader-probe bootstrap
out/host-tools/venv/bin/cmake --preset linux-clang-development \
  -DLUDUS_EDITOR_RENDER_PREVIEW=ON -DLUDUS_BUILD_WORLD_DEMO=ON \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val"
out/host-tools/venv/bin/cmake --build --preset linux-clang-development \
  --target ludus_editor ludus_editor_tests ludus_world_demo
```

For macOS use `macos-clang-development` and omit `LUDUS_SPIRV_VALIDATOR`; its
pinned Slang path emits Metal. Rendering failure leaves the document editable
and saveable; **Resume viewport** retries.

### Build without the World Demo sample

The World Demo sample's legacy level import, World-demo viewport scene, World
validation and **Scatter** tab live in the sample's own editor library under
`apps/world_demo/editor`. The Editor reaches it only through the
`WorldDemoSupport` registration in
[world_demo_support.h](../../apps/editor/src/internal/world_demo_support.h).
`LUDUS_EDITOR_WORLD_DEMO` (default ON) links the library into `ludus_editor` and
`ludus_editor_tests` and registers it at startup. Configure with
`-DLUDUS_EDITOR_WORLD_DEMO=OFF` for an Editor and supervised Play that compile
and link nothing from `apps/world_demo`. Such an Editor refuses a World-demo
World and names the option that adds the sample. Ordinary Worlds, the built-in
Starting World and supervised Play are unchanged.

`tools/check_world_demo_closure.py <build-tree>` verifies the boundary. It
follows each production root's targets through the CMake File API codemodel and
`compile_commands.json`, and reads Ninja's manifest inputs and depfiles. It
fails on any target, source, include directory or input under `apps/world_demo`
and names the root chain, the target or translation unit and the input. With the
option ON it leaves out `ludus_editor` and `ludus_editor_tests`, because they
link the sample by request. Pass `--configure` when the tree has no File API
reply yet, and `--require-depfiles` after a build to require dependency
information for every object.

To check that the gate still catches a leak, configure a separate tree with
`-DCMAKE_PROJECT_Ludus_INCLUDE=<checkout>/tests/build_contract/world_demo_closure_control/control.cmake`.
It links GameHost to the sample's model and adds a Renderer translation unit
that includes a sample-private header. The check must fail and name both. See
[ADR 0028](../decisions/0028-hosted-world-presentation.md#world-demo-and-the-build-boundary).

### Save, recovery and Play

A project without a custom game plays its saved Starting World from the toolbar
**Play** action; see [Set up Play for a project](../architecture/playable-world-workflow.md#set-up-play-for-a-project).

When parent changes conflict on imported scene placements, Save World shows each
affected entity ID and its saved, disk and draft parent. For changes on distinct
entities the editor checks the proposed parent edges together against the disk
World using the ordinary World validator. A cycle appears in the dialog. Cancel
keeps the draft and history. Reload validates the current World before replacing
the draft, so you can reapply a compatible parent edit and save it explicitly.

**Save World** uses the same cooperative lock, baseline conflict checks, atomic
replacement and explicit recovery described in [Gameplay world authoring](#gameplay-world-authoring).
The sample player reads that exact World file. The World viewport renders a
transient extraction of the applied World; it never saves a second scene
document. Pending text never enters Save or recovery.

For this adapter's **Play This World**, configure Project settings to build
`ludus_world_demo` with `LUDUS_BUILD_WORLD_DEMO=ON`, and set run arguments to
`--level` followed by the `.world.json` path (relative to the configured run working
directory, or absolute). Save Project settings. The action saves the World, then
uses the existing supervised Build/Run workflow.

A built-in-schema World can also use a configured game target on macOS. Set
**Run Arguments** to `--level` followed by the saved World path, and choose
**Separate window** if the game does its own offscreen rendering or presentation.
**Play This World** saves the World and launches that target when the path
matches the open document. The game owns the adapter that consumes the saved data.
The [cooked glTF qualification](game-packaging-publishing.md#qualify-delivery-of-an-imported-gltf-scene)
exercises this path with a game that renders through Metal.

**Play in the viewport (macOS, Linux and Windows).** The game opens in the World viewport, which
becomes its window; the World stays as edited until the game's first frame
arrives. Click the viewport to give the game the keyboard. Keys go to the game by
physical key, and editor shortcuts do not take them. **Shift+F1** gives the
keyboard back to the editor while the game keeps running. **Shift+F6** (Stop)
closes the game's window, as its own close button would; the game's process is
stopped if it has not exited after three seconds. A Play you start within those
three seconds keeps running. Resizing or hiding the
viewport resizes or hides the game's window. When the game exits, crashes or is
stopped, the viewport edits the World again. The game receives no mouse input
yet, because Platform has none. On Linux the viewport needs an X11 or Wayland
display and a Vulkan adapter with `VK_KHR_external_memory_fd`, and the game must
render on the same adapter and driver as the editor. On Windows it needs the
Qt Windows display plugin, Direct3D 12 and the same adapter as the editor.

**Play mode.** The **Play mode** box next to **Play This World** chooses **In
viewport** (the default) or **In separate window**. The choice is an editor
preference, saved for later sessions and never written to the project, and it
applies to the next Play; a running game does not move. The box is shown only
with **Play This World**, for Worlds the World demo adapter can play. In
separate-window mode the game is launched without the hosted-window variable
and owns its window. The World viewport reports that its preview is paused
during the game session. Where the viewport cannot
host the game (on a Vulkan adapter without `VK_KHR_external_memory_fd`, in the
offscreen readback viewport, under offscreen Qt, while the viewport is paused,
or without a GPU device), Play starts nothing: the World view states why and
offers **Play in a separate window** for this one run, leaving the preference
unchanged. Play never switches modes silently. See
[Play in the editor viewport](../architecture/editor-gui-systems.md#play-in-the-editor-viewport).

The child independently reads and validates that saved file before activation;
simulation never writes authored transforms back to the Editor. The action does
not rewrite project settings or execute a different target implicitly. This
sample Build/Run and [native gameplay live editing](project-live-reload.md) use
separate editor actions. `--headless --level <file>` and `--frames 3 --level <file>`
provide bounded player acceptance paths.

World widget/persistence tests cover invalid buffers, save/reopen, runtime
projection, source conflicts, shared recovery, actor duplication,
collision/settings edits and legacy import preservation. They also cover the
World viewport's extraction: entity keys, game camera, Albedo default and
re-extraction after an edit. The opt-in Cocoa case renders an actual Metal frame in
the shared viewport, then moves the player by an applied edit:

```bash
QT_QPA_PLATFORM=cocoa out/build/macos-clang-development/apps/editor/ludus_editor_tests 'Native World-demo World*'
```

The opt-in Play journey plays the built `ludus_world_demo` in the World viewport.
It moves the player with a native key, resizes, stops the game through its window
and recovers from a killed game:

```bash
QT_QPA_PLATFORM=cocoa out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.play-native]'
```

Linux compilation and portable/offscreen checks do not qualify native Wayland
input or compositor behavior. Windows embedding, pointer gizmos, general project
schemas, large-scene measurements and browser authoring remain explicit gates.
See [rendering/platform obligations](../architecture/editor-gui-systems.md#rendering-and-platform-hosts).

#### Author a fluid surface

In a built-in World, add a **Plane** or select an imported flat rectangular
surface in the XZ plane. In **Properties**, choose **Add Component → Fluid
Surface**. Leave the surface visible and remove **Static Collider** if present.
Set **Resting depth**, **Initial ripple** and **Damping**, then choose **Play
saved World** with **Engine Raster**. The initial ripple can be at most one
quarter of the resting depth. Enable **Procedural Water** to preview the
built-in material on the mesh at rest in the editing viewport. The material
uses the current scene color and depth for reflection, refraction and depth
tint. Leaving the option clear uses the entity's assigned material.

Save before starting Play. The player subdivides the surface over its local XZ
bounds and updates the heights and normals at its fixed tick rate. The basin
has closed boundaries. A centered disturbance reflects off its walls, and
damping gradually settles the surface. A zero initial ripple starts at rest.

Procedural Water uses the native clustered deferred Final view on HDR-capable
Metal or Vulkan devices. When the edit viewport cannot use the water pass,
it displays the assigned material and reports the fallback. Atmosphere and
skin diffusion cannot share the transmission pass.

If both **Procedural Water** and **Atmosphere** are enabled, **Play** and
**Release** stop during preparation and keep the previous snapshot. To keep
the sky and the simulated waves, clear **Procedural Water** on the named
**Fluid Surface**, save the World and retry. The player will animate the mesh
with its assigned material.

Start with an unrotated horizontal rectangle and size the source mesh in metres
for physically meaningful wave speed. Scaling the entity stretches the result.
Splash audio and ending logic belong to the gameplay event that handles
entering the pool. [Shallow-water field contract](../architecture/fluid-field.md)

## S3 content browser

The **Content** work area projects the saved audio `content/catalog.json` and
the cooked scene asset catalog `assets/catalog.json` into one table of names,
types, operation status and paths. Textures, materials, meshes, scenes,
lighting and licences appear beside audio sources, sounds, music and cooked
geometry. A material shows its source material name. The native Editor polls
the cooked catalog and registered cooked textures, so a command-line recook
appears without pressing **Refresh**. Audio catalog notifications keep their
quarter-second debounce.

If cooked change hints overflow, Content rescans its registrations before
validating the published catalog. An observation error keeps recovery pending
and names the affected path. Restore a readable cooked file there to let the
next scan finish. The catalog worker checks preview artifact sizes and digests,
texture records, and material dependency keys. On failure, the browser keeps
the last valid list and previews and tells you which artifact to recook or
restore. The browser watches up to 1,023 cooked texture paths per project.
Catalog changes still trigger validation when that registration budget is full,
and **Refresh** rechecks the current catalog and its preview artifacts.

Search is live and case-insensitive. Every space-separated word must appear in
the name, resource ID, type name or path, so `brick wall` finds the material
named "Red brick wall" and `.wav` finds audio sources. To find the direct users
of a cooked asset, select its row and choose **Find direct users**. This clears
the type chips and fills the search box with `uses:` and the exact, case-sensitive
resource ID. You can also type the query yourself. For example,
`uses:texture/6e1a2d3c-82e5-4fb3-9bb9-8d52abc2da01` finds materials whose
saved scene catalog records list that texture. You can combine this query with
name terms and type chips. An empty result describes only direct references
in the current cooked scene catalog. To list the Worlds that use a selected
mesh, material or scene, choose **Find World users**; see
[Worlds that use an asset](code-editor.md#worlds-that-use-an-asset). The type chips under the
search box (**Textures**, **Materials**, **Meshes**, **Scenes**, **Audio**,
**Other**) narrow the list: none checked shows every type, and each checked chip
adds its category. Each chip shows how many rows match the current search, and
a chip with nothing to add is disabled. When nothing matches, the list says so
instead of going blank. Selected rows retain their resource IDs, so filtering,
sorting and refreshing cannot reinterpret a row number as another resource. Hidden selections
are restored when their ID becomes visible again. Unchanged refreshes preserve
the model and focused search buffer; changed paths update their roles. Structural
changes restore selection by ID. Activate a Sound or Music row to open the
existing Audio workspace, which retains its unsaved-change policy.

**Import audio** asks for a stable resource ID. The native editor accepts
WAV and FLAC and can [convert a stereo Ogg Vorbis bed](../architecture/audio-authoring.md#import-an-ogg-vorbis-bed)
with FFmpeg. **Reimport selected** retains
the current audio-source ID and asks for its new export. It acts on the current row,
including when several rows are selected. Both entry points,
including the existing Audio import button (which opens Content), share the bounded decoder,
dependency checks and publication implementation. Import validates saved loops
and matching sample rates, captures catalog/dependency digests, and rechecks
consulted inputs before publication. It never rewrites authored Sound or Music
settings. Errors name the failing stage or dependency and retain the last valid
catalog/list. When a replacement is shorter than a saved loop, the failure names
the source ID, the candidate's frame count and sample rate, and the loop's required
end frame. Use **Choose corrected file** from the problem panel or failed row to
pick another export for the same ID. Cancelling the picker keeps the failure
available and the old source active. When keyboard focus is in Content, the Editor
requests a screen-reader announcement of the rejection and repair guidance on
Qt 6.8 or later.

The runtime source is published to an immutable `sources/<key>.wav` or `.flac`
file. The SHA-256 key includes the runtime bytes, format, importer version and
native copy profile. For Vorbis the key uses the converted WAV. The editor
rechecks the original Ogg bytes before publication. Only a successful compare-and-swap catalog replacement makes that
version active. Failed catalog publication retains the previous source and
reports the unreferenced candidate path. Old versions and candidates are retained;
this slice does not automatically delete them. There is no multi-file filesystem
transaction. Uncooperative writers can still race native save checks; the
[Content save contract](../architecture/content-resources.md#native-saves) owns
those limitations. Dependency checks are snapshot validation, not locks over an
entire authoring project.

Native catalog reads, decoding, validation and writes run on a worker with owned
input/result data. The GUI applies completed snapshots. One request is admitted
per browser; a completion must match its operation ID, project epoch and root.
Changing identity invalidates old results and requests cancellation. While an
import is active, finish or cancel it before using the shell's project-switch,
Reload or Close Project actions or saving a changed source root. Other project
field editing and the search buffer remain available. Read-only catalog refreshes
do not block project changes; their cancelled/stale results are discarded.

**Cancel operation** reports cancellation requested until a terminal outcome is
acknowledged. Cancellation wins before publication begins; a late request cannot
undo a catalog commit. The UI then waits for the actual success or failure.
Quit cancels and asynchronously drains owned work without blocking the GUI.
Job completion polling exists only during an active job. Workers never call model/widget APIs
or capture a window pointer. Browser controls explain their desktop requirement.
Native support follows the [host prerequisites](#prerequisites-optional-editor-setup).
Browser import and persistence still need acceptance.

The table uses a Qt model/view projection with no widget per asset row. Actual
audio catalog admission remains **4096 resources / 1 MiB JSON**. The separate
scene asset catalog admits **4096 resources / 64 MiB JSON**; see
[limit ownership](../architecture/content-resources.md#limit-ownership).
The `[content][scale]` fixture separately measures a synthetic **100,000-row**
view: population, 20 searches (p50/p95), and stable-ID lookup. The optional-editor
CI records host/OS/architecture, Qt version and the Development profile in its
`editor-content-scale` artifact. This is a reproducible model baseline, not a
claim that larger catalogs are admitted or that native scrolling/accessibility
has been qualified. Native input/scroll measurements and non-audio importers in
the browser remain follow-up work. The `[content][thumbnail][scale]` fixture
checks that a 5,000-row list generates thumbnails only for the rows it paints.

Rows draw a thumbnail where one is cheap to make from the cooked bytes alone:
textures show a reduced copy of their RGBA8 texels over a checkerboard where
they are translucent. Each thumbnail pixel averages its source columns across
at most two rows, sampled symmetrically within the row range. Fine patterns can
still alias. Materials show a sphere lit by one key light with their
base colour texture, roughness, metalness and emission. Every other type shows
its typed icon. Thumbnails are requested only by rows the view actually paints,
generated on a private pool of two worker threads (one request per event loop
turn on the browser), and kept in a 16 MiB cache keyed by resource ID and
artifact key. A recook changes the keys of the affected materials. The list
keeps their last drawable thumbnails while replacements are prepared and
reuses the cached thumbnail for each unchanged asset. The waiting queue holds
at most 256 requests and drops the oldest first, because those rows have
scrolled away. Failures are cached per key. A row without a previous thumbnail
shows its type icon. Thumbnail rendering reads only the texel rows it samples
and admits SceneFormat's 4096 texel limit.

Imports queue: **Import** while another import runs adds the file to the queue,
and its row appears at once as *Queued*. The running import reports its stage
(waiting, reading source, validating dependencies, checking for changes,
publishing) and a fraction from the worker's import gate. The row's status
column shows the stage and percentage over a thin progress bar, and the strip
under the list shows
"Importing 2 of 3", the resource ID, the stage and the overall fraction across
the batch. A failed import keeps its row with *Failed:* and the worker's reason.
In a dock too narrow for the Status column, an error icon replaces the row's own
icon and its tooltip carries the reason. The problem panel names the resource and offers a repair. **Retry import** repeats
the same file and ID after an in-place fix. **Choose corrected file** opens another
export when dependency validation found a saved loop that the candidate cannot
cover. The row's context menu also offers the repair and can dismiss the failure.
Cancel stops the running
import and drops the queue. Cooking scene assets stays in the C++ engine; the
browser only reads its published catalog and artifacts.

Regressions exercise immutable reimport, malformed source rejection, saved-loop
constraints, dependency/catalog conflicts, cancellation before publication,
late-cancel semantics, ID selection across filtering, unchanged-role updates,
stale operation/project results, GUI-owned completion and shutdown, search
terms and type chips, texture and material thumbnails, thumbnail cache keys,
failures and queue limits, scene catalog listing, queued import progress, and
failure and retry. See the
[S3 acceptance evidence](editor-workspace-evidence.md#s3-content-lifecycle-acceptance)
for the MainWindow and native accessibility journeys.

The native `ludus_editor_cooked_content_recovery_tests` test forces lost hints
and a full failed rescan in one cooked project. It compares the settled material
thumbnails to a fresh validated catalog read and checks the unrelated preview
identity and a held file reader across repair.

## The project descriptor (version 1)

One UTF-8 JSON file, conventionally `ludus.project.json`
(`examples/editor-workspace/ludus.project.json`):

```json
{
  "version": 1,
  "name": "Ludus smoke workspace",
  "provider": "ludus",
  "source_dir": "../..",
  "preset": "linux-clang-debug",
  "target": "ludus_smoke",
  "run": { "cwd": ".", "args": [] }
}
```

- `version` must be the number 1. `provider` is exactly `ludus` or `cmake`.
- `source_dir` and `run.cwd` are **relative** paths (intentional `..` allowed);
  they resolve against the descriptor directory / resolved source, never the
  editor launch directory. `source_dir` must contain `CMakeLists.txt` and
  `CMakePresets.json`.
- `preset` is `linux-clang-debug` or `linux-clang-development` in E0.
- `target` matches `[A-Za-z0-9_][A-Za-z0-9_.+-]*` and must resolve to a unique
  executable after Configure.
- `run.args` is an exact argument list (one string per entry). Empty, quoted,
  Unicode, whitespace and shell-looking entries are preserved verbatim; there is
  **no** shell, globbing, variable expansion, or RAD-style argument restriction.

Size limits: file ≤ 64 KiB, name ≤ 128 bytes, paths ≤ 4096 bytes, target ≤ 256
bytes, ≤ 64 args each ≤ 4096 bytes and ≤ 32 KiB total.

## Source draft recovery

Render Graph keeps a local recovery checkpoint for its whole accepted draft: graph
JSON, shader manifests, shader text, and added/removed source files. The first
checkpoint is scheduled within three seconds of editing; continued typing does
not restart that timer. Replacing a graph/project or destroying the workspace
flushes pending accepted edits. Closing a tab only hides its existing draft.
Checkpoints never Save project files, repair setup, compile, or publish a preview.
Incomplete JSON and shaders are recovered as bytes, so finishing an edit does not
require successful validation first. Uncommitted IME composition and text still
inside a property delegate are outside the checkpoint until accepted by its owner.

The recovery row distinguishes pending edits, a completed local checkpoint, and
write/cleanup failures. **Save** remains the way to publish project sources.
**Review Recovery…** opens earlier checkpoints with recovered and current text
side by side. It also offers **Current draft (copy only)**, even if checkpoint
storage failed, so you can Save Copy while a disk conflict blocks ordinary Save.
Changed, added and removed files are identified. **Restore Draft**
requires a clean current draft and the exact saved baseline (including current disk
bytes); it applies the entire checkpoint as one Undo step. Save or Undo back to the
saved baseline clears that restored checkpoint. If files changed externally or the
engine default changed after an update, recovery is retained for review. **Save
Copy…** preserves selected recovered bytes in a new file without overwriting an
existing file. **Discard Checkpoint** removes only the version actually reviewed;
a concurrent replacement is retained and reported in the dialog.

Native checkpoints use the application's local data directory under
`source-recovery`; the recovery status tooltip shows the exact path. Optional
`LUDUS_EDITOR_RECOVERY_DIRECTORY` selects another local directory. Every editor
session/binding has its own atomic checkpoint slot, so editors do not overwrite
one another's unsaved work. While a draft remains dirty, the timer also checks
that its own checkpoint still exists and replaces a removed one; unchanged
checkpoints are not rewritten. Earlier sessions are retained until explicitly
reviewed/discarded; the chooser displays up to 64 per package, newest first.
Checkpoints are checksummed, bounded by package byte/file limits plus a separate
encoded-envelope budget, and reject links, traversal and foreign package identities.
A failed write retains the previous completed checkpoint and reports that Save is
required. Recovery covers the last completed checkpoint, rather than every
keystroke or a filesystem durability guarantee. An explicit draft Discard clears
its owned recovery; if another document cancels the close, the still-live draft
resumes checkpointing.

The browser editor's filesystem is session-only: its recovery row explicitly asks
you to download/export before closing or reloading. Saving to that virtual filesystem
alone does not survive reload. Native crash recovery is not a claim of durable browser storage. **Save Copy** downloads recovered bytes there.
World recovery remains with the existing [World recovery owner](#save-recovery-and-scope).

## Save, conflict and recovery

Save validates the whole draft, takes a short cooperative lock in an ignored
`.ludus/` directory beside the descriptor, checks the on-disk bytes still match
the digest recorded at Open or the last Save, then writes atomically with
`QSaveFile`. A failed save leaves the dirty draft and undo history available.

When the descriptor changes on disk, Project Settings opens a read-only
comparison. Select a changed field with the arrow keys, then Tab to its
read-only values. Each value names the field and the revision it came from.
If the disk changes again, the dialog keeps the selected field and reports that
the comparison has expired. Cancel and Save again to inspect the new revision. The comparison marks fields that
changed on both sides and explains when the disk values cannot be read or
validated. **Cancel (Keep Draft)** keeps the draft and undo history. **Reload from Disk** reads and
validates the latest disk revision before replacing the draft. If validation
fails, the editor explains the failure and keeps the draft and undo history.
Both choices leave the descriptor bytes on disk as they are.

Opening or closing a dirty project offers Save, Discard, and Cancel. A failed
Save aborts the action. Reload from the menu asks before discarding a dirty
draft.

## Build / run semantics

Build and Build-and-Run require a clean saved document, snapshot it, verify its
digest, Configure, resolve the executable through the CMake File API codemodel
(never a guessed path), build only that target, re-resolve the artifact after
build (CMake may regenerate), and validate it. **A failed or cancelled build
never launches any artifact, including a previously successful one.** Run uses
the resolved absolute artifact, the explicit `run.cwd`, the inherited session
environment, and the exact argument list — no shell, no detached launch.

On macOS, **Launch** waits up to 30 seconds for the selected executable to open
a visible window. If the window never opens, the Editor stops the process and
names the executable in the launch failure. Choose the playable executable in
**Project Settings**, or choose **Build → Build and Run Without a Window** for
a target that is meant to run without one. Launch checks window ownership by
the game's process group using macOS window metadata.

On other desktop platforms and for an explicit windowless run, **Process
running** confirms that the project executable started. **View → Output** shows
runtime messages and **Copy Job Details** gives the executable, working directory
and arguments.

### External installed-SDK projects (provider `cmake`)

Choose **File → Open Sample → editor-sdk-project** for a writable copy of a
version-2 external CMake project. **Project → Repair Project Setup** selects an
installed SDK or prepares an engine, then configures, builds and tests the
sample. Its Linux and macOS presets use Ninja. The sample links FoundationBase
from the SDK and compiles no engine sources.

For an older external project, [update the project](project-sdk-workflow.md#migrate-a-version-1-project)
when the desktop Editor offers, then run repair. The engine workspace example
above uses the checkout and needs no update.

## Operations, cancellation and close

Exactly one operation is owned at a time. Configure/Build/Run never block the
GUI. Stop is idempotent, uses deadlines, terminates ordinary descendants (owned
process group), drains output, and confirms cleanup. A Stop accepted before the
runtime spawns prevents the launch. Normal Close while busy offers "Stop and
Close" (asynchronous; closes only after cleanup is confirmed) or "Keep Open"; a
close request is cancellable. If the supervisor is lost or cleanup cannot be
confirmed, the editor enters **CleanupUnknown**: no new operation and no
automatic close until explicit operator recovery (restart), with the known
job/PID details available through Copy Job Details.

An operation holds a cooperative, nonblocking lock on its build tree for the
whole configure/build/run (including runtime ownership). A second editor
instance targeting the same build tree gets a `Busy` result rather than racing
it. The installed Ludus CLI shares this cooperative lock. Direct CMake or unrelated
build tools bypass it; avoid modifying the same build tree concurrently.

## Copy Job Details

Produces a bounded, telemetry-free text record: descriptor digest,
provider/preset/target, absolute argv/cwd per executed stage, job id, stage
transitions, last exit/signal/result, cleanup status and dropped-output counts.
It contains **no** environment dump, credentials, or automatic upload, and makes
no deterministic-replay claim. Its argv/cwd can reproduce a tool invocation
manually.

## Known limitations (first acceptance baseline)

This first milestone does **not** promise:

- containment of a project that deliberately daemonizes or escapes its process
  group (no cgroup/service-manager/containment framework);
- recovery from a `SIGKILL` of the supervisor itself or machine loss;
- power-loss durability on every filesystem (atomic replacement is not a
  durability guarantee);
- coordination with direct CMake or unrelated build tools that bypass the shared
  Editor/Ludus CLI cooperative lock;
- that "Running" proves the game rendered a frame; it means the process started.

The [browser editor](../wiki/guides/browser-editor.md) imports complete project
folders and plays shipped web sample builds through separate browser adapters.


## Debug a native game

The toolbar's **Build Game** arrow and the Build menu offer **Build & Debug in RAD** (F5 in the Editor)
for a clean, saved Debug or Development project. It builds the selected target
and verifies native symbols before opening RAD. RAD stays optional for all other
project operations. If it is missing, choose **Set Up RAD**, **Choose Existing
Installation**, or **Cancel**. Setup downloads/builds the pinned local revision;
missing system prerequisites are reported in Output.

The status says **RAD session open**. Run, breakpoints and stepping happen in RAD;
Stop closes the owned session and game. Local debugger preferences and existing
breakpoints survive repeated launches. The pinned Linux argument limitations apply
only to this debugging action. See [Native debugging](debugging.md#from-the-ludus-editor)
for setup, session files and compatibility acceptance.


## Workspace layout (S1)

![Historical S1 workspace captured from Qt at 1100×760](images/editor-workspace-default.png)

![Current default layout at 1280×800](images/editor-workspace-vs-1280.png)

The first, historical S1 offscreen capture predates the Welcome/recent-project
changes and the document well. It records presentation at that stage; the second
capture shows the current default layout at 1280×800. Use the work-area tables
above for current layout roles. It does not establish native interaction or game-frame acceptance.

The current [workspace layout](#workspace-layout) puts documents in a central
tabbed well with tool windows around it. Recents appear on the Start Page and in
the File menu. The Play and Build toolbar exposes the existing build/debug and Play
controls; toolbar and menu actions share controller capability gating.

Use the **Window** menu or **View** to recover a hidden tool window, and **View →
Toolbars** for a toolbar. **Window → Reset Window Layout** restores the default
arrangement without changing project drafts or Play.
A normally accepted close writes local layout preferences to
`$XDG_CONFIG_HOME/Ludus/Editor/workspace.json` (Qt platform config location when
that environment variable is absent). Preferences are independent of projects
and recent-project history. Missing, invalid, oversized, or incompatible app/Qt
versions fall back to defaults. Only this editor's locally generated layout is
supported; do not distribute layout blobs with projects.

See [architecture](../architecture/editor-architecture.md),
[interaction design](../architecture/editor-interaction-design.md), and
[post-design reference review](../architecture/editor-design-review.md).

## Truncation

Text that does not fit is cut where it costs the least, and never silently:

- **Paths** (Graph Sources, the Error List's File column, the render-graph
  document header and the source file selector) keep the file name whole. The
  folder is dimmed and elided from the middle first; only a file name wider than
  the field is elided itself, also from the middle. Text with no folder part
  elides from the middle.
- **Document names** (Project Explorer) leave out the suffix their group already
  names: a world is "sponza", not "sponza.world.json", and the same goes for
  `.lurender.json` and `.lushader.json`. Slang sources and scripts keep their
  extensions. Rows are sorted by that name. When two rows in a group share it, each is followed by a dimmed
  folder ("sponza · assets"): the folder's own name when that tells them apart,
  else its path. The folder is cut first, at its end ("main · Hybrid…"); a name
  that is still too wide is elided at its end too, so it reads from its start
  like the sorted list ("SliceSamplingCo…"). Group rows and the project row
  follow the same rule. The tooltip and the search use the whole relative path;
  a row that is cut starts its tooltip with the whole name.
  The Project Explorer opens in the bottom panel under the documents, so it gets
  their width.
- **Filter chips** (Content) keep their order; the chips the dock's width cannot
  hold move into a **More** menu at the end of the row, which reads as on while a
  filter it holds is on. The row of actions under the list stays one line so the
  list keeps its height in a short dock: actions that do not fit the width move
  into a **More** menu, and a label is never clipped. When the search and filters
  hide every asset, **Show all assets** clears them together, including a filter
  inside **More**. The search field's
  placeholder is a short "Search by name or type"; the `uses:` hint stays in
  its tooltip.
- **Recent projects** (Start Page) that share a name are each followed by a
  dimmed qualifier: the one folder, walking up from the project folder, that
  tells them apart ("Dolomites Survival · milestone-2" for worktrees of one
  repository), or the fewest trailing folders that do when no single folder
  does. The qualifier is cut at its end; the row's second line and its tooltip
  have the whole path.
- **Combo boxes** draw their current text with the same elision, never a cut
  mid-word, and ask for a width that holds their longest item.
  The Code tab's Shader context field reads from the start of the name and ends
  in an ellipsis while it is not in use, whatever the name's length; focusing it
  shows the text itself, from its start, to select and copy. Its tooltip holds
  the whole name.
- **Help captions** under a Properties section header (the Aperture's "Opaque
  flat screen with a centred slit…") are cut after a whole word, never inside
  one; **More** opens the whole text in place and **Less** folds it back.
- **Focus on a Project Explorer row** (and the other rows drawn by
  `PathItemDelegate`) is one ring around the whole row, icon and text inside it,
  not around the text alone, which put the ring on the first letter.
- **Tool window tab bars** show each window's icon and title while they fit. When
  the dock is too narrow for every title, the tab bar switches to icons only; every
  tab keeps its full title as its tooltip. Each tool window has an icon no other
  tool window uses, so the tabs stay distinguishable without their titles.
- Anything that is cut shows its full text as a tooltip.

`PathItemDelegate`, `PathLabel` and `ElidePathText` in `apps/editor/src/path_text.cpp`
implement the path rules.

## Editor icons

The outline icons for the toolbars, Project Explorer, Error List, content types and tool
window tabs are taken unchanged from [Lucide](https://lucide.dev) 1.62.0, commit
`2ca268e74888d3506b3319fb8f94aaaaf70ceca9` of
[lucide-icons/lucide](https://github.com/lucide-icons/lucide).
Thanks to the Lucide authors for these drawings. Lucide is ISC licensed; some
of its drawings derive from Feather (MIT). The licence file at
`apps/editor/icons/LICENSE` carries both notices and must ship with the icons.

The SVG files live in `apps/editor/icons` and are Qt resources under `:/icons`.
`apps/editor/src/editor_icons.cpp` parses each one once, on first use, into a
`QPainterPath` on a 24 unit grid and draws it with a 1.5 unit round stroke in the
palette's button text colour. Disabled icons use disabled button text; Play and
Stop are filled to identify live-state actions. No SVG is parsed while painting,
and no Qt SVG module is needed. One bounded pixmap cache keys entries by icon,
size, device pixel ratio, mode and colour. The parser supports `path`, `circle`
and `rect` elements and the M, L, H, V, C, S, Q, T, A and Z path commands, all drawn
with the one round stroke set on the root element. A new icon that needs anything
else fails the icon tests: another element or command, a filled root, or a
`transform`, `stroke-dasharray`, `style` or stroke of its own on a shape. The one drawing that used
`line` elements (`timer`) has them written as equivalent two-point paths.

To add an icon:

1. Copy its SVG from the pinned Lucide commit into `apps/editor/icons`.
2. Add it to `EditorIcon` in `apps/editor/src/internal/editor_icons.h` and to
   `ICON_DESCRIPTORS` in `apps/editor/src/editor_icons.cpp`, and keep
   `EDITOR_ICON_COUNT` in step.
3. Run the editor tests tagged `[icons]`. The resource helper in
   `apps/editor/CMakeLists.txt` discovers SVG files in that directory automatically.
4. Look at the icon at 14, 16 and 20 pixels without display scaling, beside the
   icons it appears with. Where two share an outline and differ only inside it, as
   the error and information circles do, pick another drawing or add a second cue.

Error List rows show severity as an icon alone, so errors and warnings also use
their status colour (`GetEditorTintedIcon`). The colour follows the theme and stays
on a selected row.

![Error List rows before and after errors and warnings took their status colours, in the dark and light appearances](../assets/editor/error-list-severity.png)

*The same seven rows before, on the left, and after. The icons are 16 pixels, without
display scaling.*

Thanks to Yannis Abelas and Ioanna Aravani for
[City icons of the world](https://www.behance.net/gallery/58083769/City-icons-of-the-world)
(Behance, 2017). It gives the smallest size its icons are designed for, 90 by 90
pixels, and lets each landmark break the shared circle. The size check adapts the
first idea to the Editor's sizes. The status colour is a Ludus choice.

### Which commands get a label

One set serves every toolbar, so a command looks the same wherever it appears.
Commands that start something or choose a destination (Open, Save, Build, Run,
Debug, Play, Stop, Reload Code) draw their icon beside the label. Peers in a
run of symmetric commands (Undo, Redo, Pause, Step, Resume) are icon-only and
carry a tooltip that names the command and its shortcut. The window's one primary
command, Play, draws its icon in the accent (`GetEditorAccentIcon`) instead of the
button text colour; disabled, it greys out like any icon. A toolbar command
never appears as bare text, and `[style][spacing]` tests fail when a layout
margin or spacing is typed as a pixel number instead of a `design::SPACING_*`
token.

Engine concepts that Lucide has no drawing for (entity, probe, cook) will be
drawn in house on the same grid and stroke. List their attribution here when
added.

Export the centre lines of an in-house icon with their strokes live. Do not outline
the strokes: the Editor sets the stroke width and would draw a contour around each
outlined shape. Dashes and repeated transforms are quick ways to divide a circle or
build a symmetric shape while drawing; expand them into plain paths before export.
Where one line passes behind another, end its path short of the crossing instead of
subtracting shapes. Thanks to Marc Edwards for the constructions in
[Vector icon speedruns](https://bjango.com/articles/iconspeedruns/) (Bjango, 2017;
Linked rings, Radioactive and Snowflake). The article finishes some icons as
outlined shapes; Ludus keeps strokes because one drawing serves every size and theme.

## macOS validation

The macOS CI job builds the Editor with pinned Clang 23 and warnings as errors,
runs offscreen widget/document tests and real process-adapter regressions, and
runs those widgets under ASan/UBSan. A separate explicit Cocoa test exercises a
real native window, creation against an installed SDK, build/run, Stop of a
long-lived runtime, read-only diagnosis of missing local presets, and repeated
repair. Run it only after preparing the SDK and Editor tests:

```bash
QT_QPA_PLATFORM=cocoa LUDUS_SETUP_TEST_SDK="$PWD/out/install/macos-clang-development" \
  out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.macos-journey]'
```

The adapter binds Darwin `waitid(WNOWAIT)` through libc because Python does not
expose it on macOS. Bounded libproc group snapshots replace `/proc`. The leader
stays unreaped until descendant cleanup is confirmed, preserving the existing
ownership/Stop contract; missing or truncated process information yields
**CleanupUnknown**, never successful cleanup. Settings in tests are isolated
using the same absolute `XDG_CONFIG_HOME` override as local development.

## Script assets and behavior debugging

The Scripts tab reads project-owned text and bounded structured-sequence assets
from `ludus.scripts.json`. Choose a script to reveal the editing tools.
Expand **Debugger and Play Capture** for breakpoints, stepping, inspection
and replay. It opens automatically when Play starts with a script selected
or a script pauses. Save, Cook and Build/Reload are explicit operations.
Inspect, source/node breakpoints and step controls use the existing out-of-process
GameHost channel; partial script ticks block native reload. See the
[S5 workflow and acceptance](../architecture/behavior-s5.md) for the SDK-only sample,
draft conflict handling, source-map identity checks and supported limits.

## Opening complete projects and samples

**File → Open Project** selects the folder containing `ludus.project.json`.
Native editing uses that folder directly; browser editing copies its sources and
assets into session storage. **File → Open Sample** creates a separate writable
copy of a bundled example. Copies live under the editor's application data
folder on desktop and in session storage in the browser. The existing sample
never changes when you edit a copy. The [browser guide](../wiki/guides/browser-editor.md)
describes export and session limits.

In the browser, **Play → Play Web Sample** runs the precompiled Cornell Box,
Live Edit Game or Scripted Game player without engine selection or setup.
The player uses the shipped build; source/data changes in the workspace require
a desktop rebuild. The console-only SDK example has no web game player.

**Project → Repair Project Setup → Automatic** reuses the selected engine.
For an unresolved version-2 CMake project without a local selection, it discovers
or prepares the editor's engine automatically, then validates and builds the
project and runs tests. This happens only after explicit repair; opening a
project remains read-only. The prepared engine is published into the shared SDK
store and the project records the store entry, not the checkout's `out/install`.
A selection whose folder no longer exists is replaced with this editor's engine.
A corrupt or incompatible explicit selection still reports its error so you can
choose a replacement. Advanced engine
selection remains available for deliberate overrides.
