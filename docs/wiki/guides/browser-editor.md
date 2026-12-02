---
description: Open the existing Ludus editor workspace in your browser.
---

# Browser editor

[Launch Ludus Editor in your browser →](../editor/index.html)

The browser preview runs the existing Qt Widgets application as WebAssembly.
It opens a writable Cornell Box sample with its sources and shaders so you can
explore a complete project immediately. A desktop browser with WebAssembly and WebGL
is required. The first download includes Qt and the editor; it may take longer
than opening a guide.

## Supported workflows

- Edit the example project's name, provider, source directory, preset, target,
  working directory, and arguments.
- Use **File → New Project** (or **New Project…** on the Start page) to create
  the same minimal C++ project as the desktop editor in this browser session.
  Enter a name and choose **Create Project**. Download the project folder to keep
  it; engine setup and building happen in the desktop editor. See
  [new projects](../../development/browser-editor.md#new-projects).
- Use **File → Open Project** and select the folder containing
  `ludus.project.json`. The editor works on that folder in place: nothing is
  uploaded, and each file is read from disk when the editor first needs it. In
  Chrome and Edge, allow the browser to edit the folder; saves then go straight
  to its files, and **File → Reopen Last Project Folder** opens it again in a
  later visit. Firefox and Safari open the folder read-only; keep edits with
  **Download Project Folder**. See
  [project folders on disk](../../development/browser-editor.md#project-folders-on-disk).
- Use **File → Open Sample** for writable copies of Cornell Box, Live Edit Game,
  Scripted Game or the installed SDK example. Each copy has its own folder;
  sample originals remain available for starting again.
- Select **Play → Play Web Sample** for Cornell Box, Live Edit Game or Scripted
  Game. Each has a shipped WebAssembly player inside the page: no SDK selection,
  setup or local compilation is required. Close it with **Stop and close** or
  Escape. Live Edit Game and Scripted Game support Pause/Resume and Restart;
  Scripted Game opens its encounter after two Space presses on the focused canvas.
- Use **Save and Download Project Folder** or **Download Project Folder** to
  export a `.tar` archive. When handing off a World with imported assets,
  [save it separately before downloading](#import-a-static-gltf-scene-and-hand-it-off).
  Extract the archive into a folder on your computer, then reopen that folder
  to continue. Save configuration preferences separately using their
  download action. Build outputs and `.ludus` machine settings are excluded.
- Open the **Configuration** tab, load a cooked project bundle or preference
  document, inspect inherited values, edit/reset preferences, and download sparse
  preference overrides.
- Import a scene into a World and navigate its GPU viewport with orbit, pan, zoom
  and focus. The viewport uses WebGPU over HTTPS or localhost, or WebGL 2 when
  WebGPU cannot start; the rest of the workspace requires WebGL. See the [viewport profile and limits](../../development/browser-editor.md#scene-import-and-viewport).
- Arrange the existing panels and inspect output and workflow status.
- Browse and filter `content/catalog.json` in **Content**, import or reimport
  WAV/FLAC sources with stable IDs, then create and edit sound/music definitions
  in **Audio**. Saves use the desktop format and expected-digest conflict checks.
  Browser audio playback remains unavailable; **Play draft** is disabled with an
  explanation. Download and open the project on desktop to audition it.

Project downloads attempt to save open Audio, World, Scripts and Renderer
drafts. Fix any refused save before downloading. Content imports yield before
beginning bounded validation, then run on the browser's single filesystem owner.
Input pauses during decoding. Cancellation can revoke a request before this
work begins.

Opened project folders may hold at most 4096 files, each of at most 512 MiB
(a quarter of the editor's memory); their total size is not limited. Individual
configuration documents remain limited to 1 MiB. Generated `out`, `build`,
`.git`, `.ludus` and `node_modules` trees are skipped when a folder is opened
and exported. Project exports are limited to 4096 regular files and 512 MiB.
Symbolic links and paths exceeding ustar limits cannot be exported. A refused
folder or file is reported with its size or count and what to do next, and
preserves the current document. Document formats and validation are the same as
in the desktop application.

## Import a static glTF scene and hand it off

1. Open or create a World and choose **Import scene…**. For a GLB, use
   **Scene files or .zip…** and select the single file. For a separate glTF,
   choose **Scene folder…** or make a standard ZIP and select it with
   **Scene files or .zip…**. Include one `.gltf` entry, its `.bin`, and the
   textures at the relative paths recorded in the entry. For example, keep
   `scene.gltf`, `scene.bin`, and `textures/enamel.png` together in the archive.
2. Read the preview for the source placement count and planned cooked counts.
   Choose **Import previewed scene** and wait for publication. Open **Import
   report** to check for texture fallbacks, then navigate the viewport to check
   the placement and appearance. See the
   [static Blender export guide](../../development/best-effort-scene-import.md#export-static-3d-art-for-ludus).
3. Choose **File → Save World**. Wait for **World saved** in the status bar
   and for the unsaved dot on the World tab to clear. If you start the download
   while World save validation is pending, the `.tar` can contain the cooked
   assets without the updated World file.
4. Choose **File → Download Project Folder…** and extract the downloaded `.tar`
   into its own folder. Check that it contains the `.world.json` file and
   `assets/`. In desktop Ludus Editor, open the extracted `ludus.project.json`,
   then open the saved World from **Worlds** in Project Explorer. Keep `assets/`
   with the World and project descriptor when handing it off.

## Session storage

In Chrome and Edge, saves to a project folder opened from disk are written to
that folder; the editor reports a save that could not reach it and keeps the
edit in the tab. Everything else (samples, new projects, imports, and folders
opened read-only in Firefox or Safari) lives in the current browser session.
Reloading or closing the page discards it; browser history and the desktop
filesystem do not recover those edits. Download your changes before leaving. After an edit, the page asks
for confirmation before reload/close. The browser manages download destinations,
so the application cannot confirm whether you accepted or cancelled a download.

## Desktop actions

Web Play runs the shipped sample build, including its compiled scripts and
assets. Workspace source/data edits do not modify that prebuilt player. Download
the project and rebuild on desktop to run those changes. Imported copies retain
Web Play when their `ludus.web.json` identifies a shipped sample. Other imported
projects need their own web build; the console-only SDK example has no game
player. The browser does not compile C++ or cook edited Luau scripts.

Project setup and engine selection, CMake builds, native Run/Play, code reload, RAD
debugging, release packaging, and audio playback require the desktop
editor in this increment. Their tool adapters cannot start native processes in
a browser. The browser preview does not include a remote build service.

See the [desktop editor guide](../../development/editor-workspace.md) for native
project setup and rebuilding downloaded changes.
