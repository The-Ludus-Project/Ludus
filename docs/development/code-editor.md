# Code editor

The editor opens every project text file as a **code tab** with a shared text
surface, atomic save, external-change handling, crash recovery and a code status
bar. Syntax highlighting and navigation are available from the same text
surface in Code tabs and the Scripts work area. Package shaders, Luau, and
project C and C++ files also have [language services](#language-services).

This page is a user guide for the code editor inside the native
[editor workspace](editor-workspace.md). The authoritative contract is the
specification package `.kiro/specs/code-editor/{requirements,design,tasks}.md`
and the [code editor architecture](../architecture/code-editor.md); milestone
decisions are recorded in the
[decision log](../architecture/code-editor-decision-log.md).

## Opening files

Open a file from Project Explorer, Quick Open, the Error List or any navigation
command. A single click opens a **preview tab**: it is reused for the next
single-click open in the same group, so browsing files does not fill the tab
bar. Editing the file, saving it, or double-clicking its tab makes the tab
**permanent**, and a permanent tab is never replaced by a preview.

A file can be open in two editor groups side by side. Both views share one
buffer and one undo history, so an edit in one group appears in the other at
once; each view keeps its own caret, selection, scroll position and wrap.

When two open files share a name, their tabs add the folder that tells them
apart: `shade.lusl · restir_di` and `shade.lusl · restir_gi`. The prompts about
unsaved changes use the same names. Hover a tab for its full path.

From a graph, choose **Open Source** to open its selected node's shader
or its graph JSON in **Code**. The package file picker also opens the shader
manifest and other files in the same draft. **Shader API** is available for
shader programs, and **Compile Shaders** uses the package shown in Code.
Choose **Return to Graph** to restore the canvas and node you came from.

**Edit Declaration** and cross-file shader definitions use the same tabs.
Generated definitions open as read-only previews. **Navigate Back** returns to
the call site. For native external editing, use **Source → Open in Code
Editor**.

### Files that open read-only

A file opens read-only, with a banner that explains why, when it is not
well-formed UTF-8 or when it is past a size threshold. A very large file opens
read-only. Large editable files use visible-line coloring and
indentation-based folds. A file too large to open at all is refused with a message pointing at Open
Externally. Only UTF-8 is editable; other encodings are an explicit non-goal.

## Syntax and navigation

The editor recognizes Slang, LUSL, Luau, C, C++, JSON, CMake and Markdown by
file name. The language item in the code status bar overrides detection for
the active view.

- **Outline** opens a searchable list of declarations, JSON keys or Markdown
  headings. Type to filter and press Enter to visit the selected entry.
- The breadcrumb above the text opens the scopes containing the caret. In a
  narrow pane it drops the outer scopes first; hover it for the whole path. When
  the first visible line is inside a scope that began above the viewport, the
  pinned scope header jumps to its start.
- **Expand Selection** and **Shrink Selection** are available from the source
  context menu. The defaults are Alt+Shift+Right and Alt+Shift+Left.
- The arrow in the line gutter collapses or expands a range. Click the
  placeholder to reveal the hidden lines. The source context menu also offers
  folding by level or kind, recursive folding, manual folds, and navigation
  between folds. The command palette lists the same actions while the editor
  has focus. Each split remembers its own folds. A restored tab reapplies
  folds whose opening line still matches.

Collapsed lines are part of the text, including when copied in a selection.
Going to a hidden line opens the folds that contain it. While the parser
processes an edit, the current line uses lexical coloring. The outline and
breadcrumbs become actionable when results for that revision are ready.

## Debugging Live Play

Set or clear a breakpoint with **F9** or the leftmost gutter lane in the
Scripts source editor or in a C/C++ tab. A filled marker shows the line the
adapter resolved. A hollow marker's tooltip gives its binding status and the
next step. Write breakpoints on executable statements, and use a saved source
revision paired with the running build.

- **Luau.** Open **Scripts**, select the asset, save it, cook it, and start Live
  Play with the cooked package. The GameHost inspector shows the invocation's
  current stop and copied values. **Continue**, **Into**, **Over**, **Out**,
  and **Run to Cursor** act on the paused invocation. Use **Restart behavior**
  to create a fresh execution. The game publishes the interrupted invocation's
  state and effects when it completes. The GameHost provider supports
  unconditional line and node breakpoints plus top-frame locals. Conditions,
  hit counts, logpoints, and caller-frame locals are unavailable for this
  provider. In a graph, **Step Over Node** advances to the next authored node
  reached by execution, a breakpoint, or the end of the invocation. **Over**
  takes a single compiled step. **Show Generated Luau** shows the exact cooked
  source and the selected frame's compiled line, including lines without an
  authored node. Save and cook the graph to refresh that preview.
- **Luau while Play is paused.** After **Play → Pause**, **Step** can stop at a
  script breakpoint partway through its tick. **Scripts** then offers the same
  inspect, step, node-step, and breakpoint controls as in a running session,
  except **Interact** and **Replay to Bookmark**. **Step** and **Resume** stay
  disabled, and their tooltips say why, until the script finishes or you stop
  Play. The interrupted tick then completes once and Play stays paused. If
  another script stops in that tick, the debugger shows it next. While Play is
  paused with no stopped script, the debugger controls are disabled. Installed
  breakpoints stay marked, and a breakpoint that you add or clear waits until a
  script stops or Play resumes.

  ![Scripts while Play is paused: a Step stopped at the breakpoint on line 11, the inspect and step buttons are enabled, and Interact, Replay to Bookmark, Step and Resume are disabled](../assets/editor/paused-script-debugger.png)

- **Play capture.** After a short Live Play run, select the rule node or
  source line to stop at, state the expected command count and tick, and choose
  **Capture Play**. The Editor saves the run's inputs, decisions, package and
  provider to `out/play-captures/play-capture.json`, with a bookmark before the
  last captured interaction. A capture without a stated expectation or
  bookmark, taken while stopped, or with more inputs than the game records is
  saved but marked incomplete, and the status names each missing input.
  **Replay to Bookmark** supports the unlocked first door. If a press selected
  the second door or held the lock, the Editor identifies that press and
  leaves Play running. For a debugger replay, capture a new run with Space
  alone or **Interact**. The saved inputs still work for frame replay.
  For supported presses, replay restarts behavior and stops at the bookmarked
  line. **Continue** then compares the resumed
  decisions with the capture. A capture of another package or provider is
  refused: capture Play again. **Summarize Rule Activity** counts the
  execution's fresh inputs, rule evaluations and admitted or rejected door
  commands, keeping earlier executions' counts beside their identity. See
  [Seed a replay from Play](../architecture/behavior-s7.md#seed-a-replay-from-play).
- **Native C/C++.** Install `lldb-dap` from the pinned LLVM toolchain and
  open **View → Native Debugger**. Choose **Attach to Live Play** or
  **Start Live Play and Attach**. The latter builds and starts the GameHost
  through the existing Play supervisor before attaching. Use a Debug or
  Development build with symbols. At a stop, the debugger reports the
  adapter's thread or process scope. **Breakpoint Details** edits the
  condition, hit count, and log message for the breakpoint on the caret line,
  subject to the adapter's advertised capabilities. Logpoint messages appear
  in **Output**. To restart, disconnect,
  stop Live Play, and start it again from the debugger. On Linux, use a
  current GameHost so it can authorize the local adapter PID for this process.

Press **Shift+F9** in paused source to focus Call Stack. Use the arrow keys
to select a frame and inspect its authored location. From Call Stack, press
**Ctrl+Shift+F9** to focus Variables. **Inline watches** takes up to four comma-separated
local names and shows their current values beside the statement. A missing
value is marked unavailable. The full Variables table remains available.
**Announce stops** enables a screen-reader alert with the reason and source
location. Source decorations clear on resume and follow the current stop and
matching source revision. These controls leave the source and undo history
intact.

The scripted-game fixture shows the current invocation's staged command count
beside the committed tick and door state. A false guard leaves the staged
count at zero. A paused invocation can report a staged command while the door
is still closed. Continue to completion to see the command applied and the
fixture's clear color change.

## Language services

Slang and LUSL sources in a render-graph package use a language server: the
pinned `slangd` for Slang and `luslc lsp` for LUSL. This covers package shaders
opened in **Code** and in the graph's Source pane. Ludus never runs a server
named by project settings. The Scripts work area supports Luau, and the Code
workspace supports C and C++ through clangd. Language servers require the
native editor, except for LUSL, whose service also runs
[inside the browser editor](browser-editor.md#lusl-assistance).

### Shader context

The **Shader context** row above a package shader chooses the shader program
whose compiler context the server analyzes. Opening a file starts nothing.
The context is prepared, and the server started, the first time you ask for
something: completion, a Go to command, Rename Symbol or Show Code Actions.
From then on, diagnostics, semantic colors, inlay hints and the light bulb
refresh by themselves about 100 ms after you stop typing.

A source that several programs compile, for example a fragment shader that two
programs share with different entry points, has one context per program. The
row lists them all; the analysis, completion and diagnostics follow the one you
choose. The status bar's **Context** item offers the same choice:

1. Click **Context: not prepared** and choose **Prepare Shader Contexts** to
   list the contexts without asking for completion first.
2. Click **Context: Color · fragment (2 contexts)** (your program names) and
   choose another context. A check mark shows the current one; each entry's
   tooltip names its programs, stage and manifest.

In a package `.luslh` header, press **F12** on a call or **Ctrl+click**
(**Cmd+click** on macOS) to jump to its definition. The Editor follows
includes from executable `.lusl` programs, including nested includes, using
the current drafts. If several programs include the header, the first in
program ID order is selected initially. Choose another in **Shader context**
when a declaration depends on which program includes the header.

Choosing another context cancels a preparation still running for the previous
one, so a late result is never shown for the new choice. The item reads the new
context only once its preparation is accepted. It also closes an open
completion list and discards a completion reply still on its way, so a
suggestion made for the previous context is never inserted into the new one.

Completion offers the names the selected context declares, such as that
program's resource bindings. At a call argument, the bindings whose type fits
the parameter come first:

1. Open a package shader and choose its context in the **Shader context** row.
2. Type a call up to its argument, for example `Shade(`, and press Ctrl+Space
   (Control on macOS too) or run **Complete Symbol**.
3. Each binding shows its type, for example
   `material — ConstantBuffer<Material> · fits Material parameters`. The
   bindings that fit come first, and the status line under the source says
   `Names that fit Material parameters come first.`
4. A binding of another type stays in the list, marked
   `parameter expects Material`. A read-only binding for an `out` or `inout`
   parameter is marked `read-only`. Other names, such as locals and functions,
   keep the server's order.

In a shared source, a name that only the selected context declares compiles
there but not in the other contexts: **Build & Preview** would report the
error at that line and name the program that failed. The list marks such a
binding `not declared in Highlight` (the other contexts' names) and keeps it.
Its tooltip gives the repair: add the binding to those programs, or use a name
that every context declares.

Ranking and marks cover the generated resource bindings of Raster programs.
Ray and forward programs reach their resources through context structures, and
LUSL sources have no generated bindings around them. Their suggestions keep the
server's order and carry no marks, so check the parameter's type in signature
help before accepting.

The same row shows the server's state and any failure, with its repair. Editing,
saving and undo keep working whatever the server does:

- **Retry assistance** rebuilds the draft's compiler context and restarts a
  failed server.
- **Show Log** shows what the server wrote to its standard error since it last
  started.

A server that exits unexpectedly restarts after 1 s, then 2 s. A third exit
within a minute stops it until you choose Retry assistance.

A command the running server does not support stays in the menu, disabled,
with the reason in its tooltip. Pressing its shortcut shows the same reason in
the status line under the source and changes nothing.

The pinned servers support only part of the command table:

| Feature | `slangd` | `luslc lsp` |
| --- | --- | --- |
| Completion, Show Hover, Go to Definition, Go to Symbol | Yes | Yes |
| Signature help | Yes | Yes |
| Semantic colors | Yes | Yes (parameters by direction) |
| Inlay hints | Yes | No |
| Go to Declaration, Go to Type Definition, Go to Implementation | No | No |
| Go to Symbol in Workspace, Find References | No | No |
| Code actions | No | Yes (quick fixes, argument migration) |
| Rename Symbol, server folding ranges | No | No |

The unsupported commands work with any server that offers them.

### LUSL parameters and arguments

Once the shader context is prepared, a LUSL source shows which way each
parameter's data flows, even when the signature is out of view. Input, output and
inout parameters have their own colors at the declaration and at every use. Show
Hover names the direction, so you do not have to rely on the color. A local
variable or field with the same name keeps its ordinary color.

To pass a variable that has the parameter's name:

1. Start an argument with the first letters of the name, for example `quer` in
   `RejectKnifeSample(quer, reason = 1)`, and press Ctrl+Space.
2. Choose the first suggestion, `queries <=> queries`. It replaces the letters you
   typed, and one Undo brings them back. Escape changes nothing.

The operator is the parameter's direction: `=` passes a value in, `=>` receives an
output and `<=>` updates a variable. If the binding is missing from the list, the
variable is out of scope, has another type, is not initialized or cannot be
written, or several overloads still fit. Signature help shows what the call needs.

Calls from an older project, such as `Load(inout queries, 1)`, are errors that
name these steps. To rewrite them:

1. Put the caret in the call and press Ctrl+.
2. Choose **Write this call's arguments with direction operators**, or **Write
   every call in this file with direction operators** to see all changes first
   and then apply or cancel them. Either is one undo step.

An action shown in gray names what prevents it in its tooltip, for example an
argument that a macro writes. Change that text yourself, then ask again. A file
that calls helpers from other files of the graph is easier to migrate with them:
to migrate a whole render graph, use
[`ludus render-graph migrate-arguments`](render-graph-authoring.md#migrate-calls-to-direction-operators).

### Luau in Scripts

Run `./init.sh --with-scripting` to install the pinned `luau-lsp` and StyLua
for the native Editor. Use **Luau tools** to choose local copies of the same
versions. Open a project with `ludus.scripts.json`, then select a Luau source
under **Scripts**. The first completion or semantic navigation request prepares
the current contract. The definitions use the same schema generator as behavior
cooking. Editing the package or contract invalidates the current analysis context.

Use **Completion** inside an `api.` call for generated operations. A literal
`require` offers identities declared in the current program's imports. The
cooker checks the import closure, and entity arguments use the project's
`EntityRef` type. Assets and World entities that a script names have their own
types; **Cook scripts** checks them. See
[Named references](../architecture/behavior-s4.md#named-references). In the hosted door sample, request completion for
`RequestDoorOpen`, put the caret on the binding, and choose **Binding example**
to read the [canonical SDK example](../architecture/behavior-s4.md#runtime-ownership-and-effects)
inside the Editor. It is also included in the offline Behavior SDK. The
example is offered for the hosted sample's matching contract.

Use **Format Document** to run StyLua on the draft. Undo reverts the formatting
as one edit. Save, then choose **Cook scripts** to run the SDK's paired analyzer
and compiler. Mapped cook errors appear in the Error List and as build markers in Scripts. Live
`luau-lsp` analysis is a separate layer. A successful cook is ready for
**Build / Reload** to activate during Play.

### C and C++ in Code

Select the native preset in **Project Settings**. The editor uses that preset's
`out/build/<preset>/compile_commands.json`. When the database is missing or
the build setup is stale, choose **Configure** in the code tab. A Ninja preset
with `CMAKE_EXPORT_COMPILE_COMMANDS=ON` generates the database. The editor
checks setup when the build files change or when you return to it.

The first completion or semantic navigation request starts the pinned LLVM
`clangd`. Use **Choose clangd…** in the source context menu to select a local
copy of that version. **Go to Definition** opens project sources in Code tabs
and opens headers from the selected Ludus SDK read-only. Save other affected
project buffers before asking clangd for cross-file locations or edits. The
open file's analysis includes its draft, and other files are read from disk.

**Format Document** uses the pinned `clang-format` and the nearest
`.clang-format` file. It updates the draft in one undo step. **Choose
Formatter…** selects a local copy of the LLVM formatter.

Review the proposed changes before applying a multi-file **Rename Symbol**.
An edit opens the affected files as dirty buffers. Use **File → Save All Code
Files** to write them. Undo and Redo move the edit together while each file
still has the matching history step.

LLVM 23.1.3 returned a cross-file rename that redirected a project function
call to a local callable with the proposed name. The preview warns when the
new name already appears in an affected file. Choose **Cancel** and try a
fresh name if you find a collision. To qualify your installed SDK and clangd,
run the native `ludus_code_editor_tests '[clangd]'` with
`LUDUS_CLANGD_TEST_SDK` set to the SDK install prefix. The fixture follows the
renamed call in the editor and evaluates the rebuilt program independently.

### Commands

In the table, Ctrl is Cmd on macOS. The source context menu lists every
command. Right-click a name or line to act on it: the caret moves there first,
so **Go to Definition**, **Rename Symbol** and **Toggle Breakpoint** apply to
the text under the pointer. Right-click inside a selection to act on the whole
selection. The keyboard's menu key acts at the caret.

| Command | Default | What it does |
| --- | --- | --- |
| Completion | Ctrl+Space, or a trigger character such as `.` | Suggestions from the server, built-in snippets and words in open editors of the same language |
| Signature help | Ctrl+Shift+Space, or `(` and `,` | The parameters of the call at the caret |
| Show Hover | none (or rest the pointer) | The symbol's description and the diagnostics at that position |
| Go to Definition | F12 | Jumps to the definition |
| Go to Declaration, Go to Type Definition | none | Jump to the declaration or the type |
| Go to Implementation | Ctrl+F12 | Jumps to the implementation |
| Find References | Shift+F12 | Lists every use in the References window |
| Go to Symbol | Ctrl+Shift+O | Declarations in the current file |
| Go to Symbol in Workspace | Ctrl+T | Matching declarations in the package's sources |
| Rename Symbol | F2 | Renames the symbol at the caret in every file |
| Show Code Actions | Ctrl+. | Opens the fixes and refactorings for the caret or selection |
| Show Inlay Hints | none (a toggle) | Shows or hides parameter names and deduced types |

### Hover and diagnostics

Rest the pointer on a name for 300 ms, or choose **Show Hover**, to see what
the server knows about it. The hover also lists the build and analysis messages
at that position. A hover never starts the server: before a context is prepared
it shows only the build's messages.

Diagnostics from the server are **Analysis** results, kept apart from the
build's. They are drawn with a dotted underline beneath the build's wave
squiggles. The Error List shows them as rows with the origin
`Analysis (<server>)`; activating a row selects the range in its file. The list
does not come forward when analysis changes, so typing never loses focus. F8
and the gutter markers still step through build results.

### Colors and inlay hints

Semantic colors from the server are drawn over the syntax colors, so a
parameter, a constant and a field can look different even when the grammar
cannot tell them apart. Between replies, colors move with your edits instead of
flickering.

Inlay hints show parameter names and deduced types as gray text inside the
line. They are never part of the file: copying, saving and undo ignore them, and
the caret moves over the real characters only. **Show Inlay Hints** turns them
on or off, and the choice is remembered. While they are off, hold Ctrl+Alt to
show them briefly.

### Completion and snippets

The completion list combines four sources. They are ranked with the same fuzzy
matching as the command palette:

- the server's suggestions;
- built-in snippets: `if`, `for`, `struct`, `func` and a compute entry point, in
  the language's own syntax;
- words from open editors of the same language;
- after `.`, only the server's suggestions, since only the server knows a
  type's members.

Highlighting a suggestion shows its documentation in a panel beside the list.
Enter accepts it as one undoable edit. A snippet then selects its first tab
stop: Tab and Shift+Tab move between stops, and a stop that repeats is edited
in every place at once. Escape, or moving the caret out of the inserted text,
ends the snippet.

### References

**Find References** opens the **References** window. It is tabbed with the
Error List and Search, and also listed under **View** and **Window**. Rows are
grouped by file: the current source, other package files and read-only shader
context. After you edit the text, a row no longer jumps to a position that may
have moved. Instead it offers **Find Again**, which searches again from the
original symbol.

### Used By

**Used By** lists where the open render graph compiles a package shader. Run
it from the **Used By** button above the shader, or from the command palette
while the shader has focus. The **Used By** window opens beside References and
groups its rows by graph file. Each row names the configuration and node, the
shader slot or Raster technique, and the program ID with its stage and entry
function. A program option's row also names the variant (`Look = ShadeB`) and
whether the node's current choice selects it.

Used By follows the draft package, including unsaved edits, and reads nothing
else:

- A program counts when its registered source is the shader or includes it
  through literal `#include` directives (and LUSL `extern slang` imports), so a
  shared header lists every program that compiles it. If an include cannot be
  followed, the window says that uses through it are missing.
- Pipeline shader slots, program option values and Raster nodes (through their
  material and mode's technique) are uses. Each configuration of every graph
  file is searched, including Subgraph libraries and inactive configurations.
- A program that a manifest registers but no node uses is listed under
  **Registered only**. Opening it shows its manifest record.

Activating a row selects that node on the graph canvas. **Return to Source**
goes back to the shader and the caret where Used By ran. Before it opens a row,
the window checks that the same node, slot, option and program still compile
the shader. If one was renamed or removed after the search, the row does not
open anything else; the window says so and offers **Find Again**.
Following a row also records the shader and caret you left, so **Back** in the
row above the shader returns there too (see
[Follow, pin and return to a shader stage](render-graph-authoring.md#follow-pin-and-return-to-a-shader-stage)).

### Shader Explorer

**Shader Explorer** lists every shader stage of the open render graph and every
source it compiles, so you can reach a shader without the canvas. Open it from
**View → Shader Tools → Shader Explorer**, or choose **Shader Explorer** above a package
shader (**Shader tools** in the Rendering Workspace) to reveal that source.

- **Passes** groups stages by the root graph's configuration, then by pass
  instance (for example `transport / trace`), then by stage. Each stage row
  shows the stage, source and entry function, and its full program ID. The
  configuration the World builds is marked.
- **Sources** lists each package shader with the programs that register it,
  the files that include it and the headers it includes.
- The **Marks** column flags rows that need attention. *Inactive*: the World
  does not build this configuration, or the pass is disabled or does not reach
  an output. *Generated*: the render-graph build provides the header for each
  program, so it has no package file. *Shared*: several programs or files use
  the source. *Unavailable*: the program is not registered, its source is
  missing, or an include cannot be found. Hover a row to see the reason and the
  program's manifest.

Type in the filter to find a pass, stage, entry function, program or include.
**Open** (or Return, or a double-click) opens a stage's source at its entry
function in that program's [shader context](#shader-context), and records the
location for the code row's
[Back](render-graph-authoring.md#follow-pin-and-return-to-a-shader-stage).
**Show Node** selects the stage's node on the canvas through its pass path.
**Copy Program ID** copies the full program ID. Program IDs belong to the
package manifest; graph node IDs do not scope them.

The window rebuilds after each draft edit while it is visible. A row checks the
draft again before it opens: if its pass, node or program changed, the window
says why and asks you to **Refresh** instead of opening something else.

Opening a build diagnostic that names a program also selects that program's
shader context in the source it opens.

### Shader sources of the preview

The **Shader sources** list in the **Render Preview** tool window (**View →
Render Preview**, below World features) starts from the image instead of the
text: it lists the package programs the presented preview runs, and opens each
one's source at its entry function.

1. Build & Preview the render graph. When its frame is presented, the list
   names the generation, the root graph and configuration, and the draft
   revision the build used.
2. Each row names the graph instance (node IDs from the previewed
   configuration through each Subgraph node, such as `lighting / shade`), the
   shader slot or Raster technique, the variant an option selects
   (`Look = ShadeB`), the program with its stage and entry function, and the
   source. Two programs that share one source file are two rows, each with its
   own entry function.
3. Double-click a row, press Return, or choose **Open Source** to open the
   source at the line that declares the entry function. **Show Node** selects
   the node on the graph canvas, in the Subgraph library that authors it for
   a nested row.

Only the program a slot runs today is listed: the option override, else the
option's default, else the authored program. Slots that run the engine's own
programs, such as the default Raster techniques, are counted in the summary
but have no package source. Nodes the compiler prunes as unconnected are
still listed, because the list describes the configuration, not the compiled
plan.

The links describe the presented preview only while it shows the current
draft:

- **Stale preview.** After an edit the preview has not been rebuilt with, it no
  longer shows the draft, so the list names the draft revision the preview was built
  from and links nothing. **Build & Preview** links the current draft.
- **Unverified preview.** A preview with no recorded build inputs, such as the
  engine's prebuilt default, links nothing until Build & Preview.
- **Changed preview.** Before it opens anything, the list checks that the same
  generation is still presented with the same inputs, and that the row still
  names the same node and program. When you switch configuration and the new
  generation presents first, a row from the old list opens nothing: the list
  says the preview changed and shows the new one's programs.

Opening a source or a node edits nothing. The browser editor does not render
graphs, so its list stays empty.

### Target code

**Target Code** shows the code that the real build stage compiler generates
for a package Slang or LUSL shader. The compiler’s line information links it to the source. Run it from the
**Target Code** button above the shader, or from the command palette while the
shader has focus. The **Target Code** window opens beside Used By. Its summary
names the source, the draft revision the code was compiled from (for example
`draft r10`, the revision the shader tab's header shows), the shader context,
the stage and entry function, and the target.

Choose the target in the window’s **Target** list.

- **Metal** shows the normal build’s Metal with shader debug off. For LUSL, the
  summary explains that optimization can combine or omit statements and their
  line mappings. A build with shader debug enabled can preserve more statements
  and change the generated Metal. See [Debug views](../modules/tooling/shader-language.md#debug-views).
- **WGSL** shows the WGSL the build compiles for WebGPU.
- **SPIR-V assembly** shows the build's SPIR-V as text, with an `OpLine`
  before the instructions of each source line. It is compiled with line
  information, and the window refuses it unless it has the same instructions
  as the build's SPIR-V. SPIR-V needs the project's pinned SPIR-V validator, as
  SPIR-V builds do. The SDK provides it on Linux.
- **GLSL ES** shows the GLSL ES 3.00 text the build ships for WebGL.
  It requires the pinned SPIR-V validator and SPIRV-Cross. Only lines that
  SPIRV-Cross explicitly associates with a source location are linked.
- **DXIL assembly** shows the Direct3D 12 build’s disassembly. It requires
  a Windows host with the pinned DXC libraries. Choose **Project > Repair
  Project Setup** if the selected project is missing them. The editor checks
  the shader hash and compares instructions before linking source lines.

The CLI accepts `--target glsl` and `--target dxil` on
`ludus render-graph shader-target`. With `--project`, it resolves tools for
the selected target. With explicit tools, supply `--validator` and
`--spirv-cross` for GLSL ES or `--dxc-path` for DXIL alongside `--helper`
and `--compiler`.

To compare a result with a teammate's build, save the JSON report. For
example, from a raster package with a Metal profile, run

```sh
ludus --json render-graph shader-target main.lushader.json ../target-work \
  --source main_shaders/color.slang --context Color --target metal \
  --project "$PROJECT" > ../color-target.json
```

Use your project's path and the source and program IDs in its manifest.
The report records the selected package-relative `source` and its
`source_sha256` even if no line from that file survives compilation.
Compare `artifact_sha256` with `sha256` in the matching build's `stage.json`.
For assembly views this identifies the binary. Check `compiler_options` for
the stage's optimization and debug settings. An older helper that omits
these settings produces `null`.

The source hash covers only the selected file. To repeat the compile, use
the same package revision, including any draft edits, and matching SDK and
shader tools. Review the generated text and file names before sharing the
report. The command does not upload them.

The package must build the chosen target. Otherwise the window names the
targets it builds and says which profile to add to the build manifest.

The window compiles the shader context selected in the Shader context row or
the status bar's picker, from the draft package with unsaved edits. Compiling
writes nothing to the package; the work files are removed afterwards. A shader
that several programs include shows different code for each context. A
context that never calls the shader's functions may show no lines from it.

To jump to a line in the generated text, focus **Target Code** and press
**Ctrl+G** (**Command+G** on macOS). Enter a line number starting at 1.
The dialog starts at the current line. Cancel keeps the caret in place.
The same shortcut in a source tab uses that tab's line numbers.

- **Source to generated.** The line under the shader's caret marks every
  generated line it produced, and the window scrolls to the first.
- **Generated to source.** Moving the caret in the generated code moves the
  shader's caret to that line's source. Double-click a line, or press Return,
  to open its source; a line from another package shader opens that shader.
  Lines the compiler attributes to the generated wrapper, lowered Slang module,
  generated schema or layout headers, or SDK files name their origin and open nothing.
- **Stale code.** Editing the draft, or choosing another context or target,
  turns the mapping off and says so, because the lines no longer match. After
  an edit the message names both revisions: the one the code came from and the
  current draft.
  Choosing a target compiles it; **Refresh** compiles the current draft. A
  failed compile keeps the last code and names the failure and its repair. A
  compile still running for the previous context, target or draft is
  cancelled, so it never replaces the code you asked for.

For a LUSL shader, the build first lowers it to a generated Slang module, and
the window shows the code compiled from that module. Its lines still link to
the `.lusl` source and to the authored `.luslh` headers it includes. When
several programs share a header, **Target Code** uses the same
[shader context](#shader-context) as Go to Definition. After choosing
another program, select **Refresh** to compile it.

Optimization can combine statements or attribute them to the generated
wrapper. A line without an authored source cannot open a shader. If adding
line information changes the code, choose another target. Ray programs and
separate line maps for shader-debug builds remain unsupported. Target Code
requires the native editor.

### Color swatches and scrubbing

In Slang and LUSL sources, a color constructor shows a small swatch before it.
Mark a value as a color with its type: the Slang aliases `ColorRgb` and
`ColorRgba` from `math.slang`, or the LUSL [`LinearRgb` space](../modules/tooling/shader-language.md#colors)
from `foundation_math.luslh`:

```slang
ColorRgb tint = float3(0.8, 0.1, 0.1);
return ColorRgba(0.2, 0.4, 0.9, 1.0);
```

```c
float32x3<LinearRgb> tint = float32x3(0.8, 0.1, 0.1);
```

A vector constructor assigned to a name ending in `Color` or `Colour` shows
one too (`material.SkyColour = float32x4(0.2, 0.4, 0.9, 1.0);`). An identical
vector with another type or name, such as `float4 offset = float4(...)`, does
not. The constructor can be `ColorRgb`, `ColorRgba`, `float3`, `float4`,
`half3`, `half4` or their LUSL spellings (`float32x3`, `float32x4`,
`float16x3`, `float16x4`), and each argument must be a number literal. The swatch treats the components as linear
RGB, as the renderer reads them, and shows them as display (sRGB) colors, like
the World inspector's tint swatches. The fourth component is the alpha.

- **Pick a color.** Click the swatch, or right-click the constructor and choose
  **Pick Color...**. The text changes as you move in the picker. **OK** keeps
  the color; **Cancel** puts the original text back. Components are written with up to three decimals, keeping their
  suffixes and the spacing between them. A color brighter than 1 keeps its
  intensity: the picker edits the color divided by its brightest component,
  and the result is multiplied back.
- **Scrub a number.** Hold Alt, press on a number literal in the shader and
  drag left or right. Every 4 pixels change the literal's last decimal by one
  step: `0.25` moves by `0.01` and `3` moves by `1`. Hold Shift for a step ten
  times finer, which adds a decimal, or Ctrl (Command on macOS) for a step ten
  times larger. Pressing or releasing these keys while dragging continues from
  the value shown. A number that follows a binary minus, or has an unsigned
  suffix, stops at zero; one that can take a sign crosses zero. Suffixes such
  as `f` and `h` and the floating-point form (`1.`) are kept. Hexadecimal
  numbers, exponents and numbers in comments or strings are not scrubbed.
- **One undo step.** A whole drag, or everything you do in one picker session,
  is a single undo step, however long you pause. With
  [Live Preview](#live-preview-of-shader-drafts) on, the preview follows the
  value while you drag or pick.

Alt+drag that starts on a shader number and moves up or down, and Alt+click
without a drag, still make a column selection, as they do elsewhere. If the
literal is changed by something else while the picker is open, the picker
closes, nothing more is written, and the status line asks you to start again.
Swatches and scrubbing are not offered in read-only views.

### References in graph and manifest JSON

A render graph (`.lurender.json`) or shader manifest (`.lushader.json`) opened
as text from the graph workspace knows which of its strings name something
else in the package:

| File | Value | Names |
| --- | --- | --- |
| `.lurender.json` | a Subgraph node's `asset` | a render graph of the package |
| `.lurender.json` | a Subgraph node's `configuration` | a configuration of that graph |
| `.lurender.json` | `default` | a configuration of this graph |
| `.lurender.json` | a shader slot's `program` | a program registered for the slot's stage |
| `.lushader.json` | a program's `source` | a `.slang` or `.lusl` file, relative to the manifest |
| `.lushader.json` | a technique's `vertex` or `fragment` | a program of that stage |

- **Complete.** With the caret inside the quotes, press Ctrl+Space (Control on
  macOS too) or run **Complete Symbol**. The list shows the values that start
  with the text before the caret, then those that contain it, each with a line
  describing it, such as a program's stage and entry function. Accepting one
  replaces the whole value, adds a missing closing quote, and is one undo step.
  If the text changed after the list opened, nothing is written and the bar
  above the editor asks you to complete again.
- **Check.** A value that names nothing is underlined. Its message says what is
  missing and how to repair it: for example, a fragment slot that names a
  vertex program, a Subgraph that runs its own graph, or a configuration the
  Subgraph's graph lacks, with the configurations it has. The checks follow the
  package's unsaved drafts and run again 100 ms after you stop typing and when
  the editor regains focus, after an edit in another file.
- **Hover.** Resting the pointer on a value describes what it names: a graph's
  configurations and default, a configuration's node count, a program's stage,
  entry function, source and manifest, or the programs that compile a source.
- **Open.** Ctrl+click a value (Command+click on macOS) to open what it names:
  a graph, a configuration at its `id`, a program at its entry function, or a
  source. An underlined value opens nothing; the bar repeats its message.

These references are written by hand and checked as you type, but the graph
build still validates the package.

### References in World JSON

To edit a World as JSON, right-click it in the Project Explorer and choose
**Open as Text** (opening it normally shows the World workspace). A World
reached from Quick Open or Find in Files opens as text too. The code tab knows
which of the World's strings name a project asset, an entity or a schema asset:

| Value | Names |
| --- | --- |
| an instance's `scene/mesh` | a mesh in the project's content catalog |
| an instance's `scene/material`, a project BRDF's `material`, a `scene/material_mappings` value | a material in the content catalog |
| a `scene/imports` entry | a scene in the content catalog |
| an instance's `scene/parent` | another entity of this World; empty places it at the World root |
| a component field of type `entity`, such as Interact Behavior's target light | an entity of this World; empty means none |
| a component field of type `asset`, such as Renderable's mesh | an asset the World schema declares, of the field's kind; empty means none |

Completion, underlines, hover and Ctrl+click work as for graph references
above:

- **Complete** lists the catalog's assets of the right kind with their names
  and paths, the World's entities by name, or the schema's declared assets.
- **Check** underlines an ID the catalog does not list, an asset of another
  kind (a material where a mesh belongs), a parent or linked entity the World
  does not have, an entity that is its own parent, or an asset the schema does
  not declare. An Atmosphere keeps its Sun and Moon links when the light is
  deleted, so those are not underlined. Catalog IDs are checked once the
  Content browser lists scene assets; until then only an empty value is.
  Component fields are checked while the World's `schema` names the schema in
  effect: the project's `authoring/world.schema.json`, or the built-in one.
- **Hover** names the asset, its catalog path and the textures it uses. A
  material shows its Content browser thumbnail, a sphere shaded with its base
  colour texture, which appears a moment later the first time. The catalog
  records no mesh bounds, so a mesh shows its name and path only.
- **Open** with Ctrl+click (Command+click on macOS): a catalog asset is selected
  in the **Content** tool window, which clears a search or type filter that
  hides it; an entity moves the caret to its `id`; a declared asset opens
  `authoring/world.schema.json` at its declaration. Built-in assets have no
  file to open.

The World workspace still validates the file when it loads. Asset and entity
references in Luau scripts are described below.

### References in Luau scripts

When a project has a `ludus.scripts.json` sidecar whose behavior contract
declares [`AssetRef` or `WorldEntityRef`](../architecture/behavior-s4.md#named-references)
arguments or configuration fields, **Scripts** provides reference assistance for
those string literals alongside `luau-lsp`:

- **Completion (`Ctrl+Space`)** inside a contract-typed string literal lists
  catalog assets matching the required kind (or all scene asset kinds for an
  unrestricted `AssetRef`), or entity IDs deduplicated across the project's
  Worlds. Accepting a suggestion replaces the literal as one undoable edit and
  closes an unterminated quote (`"` or `'`).
- **Live checks** underline empty or unknown asset IDs, assets of the wrong
  kind, and entity IDs missing from every project World, with the repair in the
  message. Reference diagnostics stay separate from `luau-lsp` diagnostics so
  neither clears the other. Checks wait while the catalog or project Worlds are
  empty.
- **Hover** describes the asset (with a material thumbnail when available) or
  the entity and the World files that define it. An unknown reference shows its
  diagnostic repair.
- **Ctrl+click** (`Command+click` on macOS) selects a catalog asset in the
  **Content** tool window or opens a World entity's `.world.json` as text at
  its ID.

The editor follows direct `api.<Operation>(...)` arguments, explicit contract
type annotations (`local finish: MaterialAssetRef = "..."`), locals, `if`
expressions and table fields without guessing at unrelated strings.

### Worlds that use an asset

To see which Worlds and Luau scripts use a mesh, material or scene, select it in
the **Content** tool window and choose **Find World users**. In a World code
tab, put the caret in a mesh, material, scene or entity reference (or an
entity's own `id` / `uuid`) and run **Used By** from the command palette. In a
Luau script in **Scripts**, put the caret in a contract-typed asset or World
entity literal and run **Used By**. The **Used By** window lists each World and
script that names the asset or entity, grouped by file, with the entity and
field of each World use or the operation and argument of each script use.

- Activate a World row to open the World as text at the value, or a script row
  to open the script in **Scripts** at the literal.
- **Show Asset** selects a catalog asset in the Content browser; **Show Entity**
  opens a World entity in its World.
- **Find Again** searches the current files again.

Used By searches the Worlds the Project Explorer lists and the Luau scripts
listed in `ludus.scripts.json` / `package.json`. It reads the text of a
World's open code tab or the active script's draft in **Scripts**, unsaved
edits included, and otherwise the saved file. Unsaved changes in the World
workspace are not searched until you save them. A file that cannot be read is
named in the window, and the others are still searched. A value counts as a use
even when it names the asset in the wrong kind of field, since renaming or
removing the asset affects it too.

Before it opens a row, the window checks that the same entity's field, the same
World-level value, or the same script operation argument occurrence still names
the asset or entity. If it changed, the row opens nothing else; the window says
so and offers **Find Again**. To find the catalog assets that use an asset, such
as the materials that use a texture, use **Find direct users** in the Content
browser instead.

### Rename and code actions

**Rename Symbol** opens a box over the symbol. Enter renames it. Shift+Enter,
or a rename that reaches other files, first shows a preview of every file and
change, with Apply and Cancel.

When fixes exist on the caret's line, a light bulb appears in the gutter. Click
it, or press Ctrl+., to list them; preferred fixes are shown first, in bold.
Actions that would need the server to run its own command are listed disabled,
with the reason. When the server marks an action's edits as needing confirmation,
the same preview opens first with the server's reason, and Cancel is the default.
If the source or its project files change while it is open, Apply changes nothing.

A rename or a code action is checked as a whole before anything changes. It is
refused, with nothing changed and its repair named, when it would:

- edit generated or read-only text;
- edit a file outside the package;
- apply to text that changed since the server answered;
- create, rename or delete files;
- contain overlapping edits.

An accepted change is a single undo step across every file it touches: one Undo
in any of those files reverts all of them. The files stay unsaved drafts until
you save.

## Editing and saving

The code surface records its own undo history for a bound file. Undo and Redo,
Save (**File > Save File**, Ctrl+S or Cmd+S), and the editing commands shared
with the rest of the editor all work on a code tab.

Save uses an atomic replace: the new bytes are written to a temporary file and
swapped in, so an interrupted save never leaves a half-written file. A save that
fails keeps the buffer dirty and explains the cause and the next step in the
tab's bar; your text is never lost. The
file's byte-order mark is re-emitted when the original had one, and a final
newline is added when the file's `.editorconfig` asks for it.

`.editorconfig` is resolved for each file on a background thread and sets the
indentation and line endings for new lines (`indent_style`, `indent_size`,
`tab_width`, `end_of_line`, `charset`, `insert_final_newline`,
`trim_trailing_whitespace`). Existing line endings are preserved byte for byte;
only newly typed lines follow the file's dominant ending.

### Find and replace in files

**View > Find in Files** (Ctrl+Shift+F, Cmd+Shift+F on macOS) opens the
**Search** window. It searches the project's text files, using the unsaved text
of files you have open. It skips `out/`, `.git`, binary files and very large
files. Double-click a match to open it.

**Replace in Files** becomes available when the search ends. It first lists every
change. Nothing is written until you choose **Replace and Save**, which saves all
the files at once. Before you confirm, check the notes under the list:

- A file without an open tab cannot be undone in the editor. Use version control,
  or open the file first if you want to keep Undo.
- Unsaved edits in an affected file are saved together with the replacement.
- A search that stopped at its limit leaves the later matches as they are.

![The Replace in Files preview: four changes listed by file, a note about one file without an open tab, and Cancel as the default button](../assets/editor/replace-in-files-preview.png)

If a file no longer holds the matches you were shown, nothing is replaced in any
file. The status line names the file and what to do. The replacement text is used
as written, also when **Regex** is on.

### External changes

The editor watches the files behind open tabs, and checks them again when you
switch tabs or return to the editor. Before declaring a change it compares the
file's size, modification time and a content hash, so the editor's own save
never counts as one. A **clean** buffer is reloaded from disk.

A **dirty** buffer is never overwritten. The tab's bar offers:

- **Compare** shows your unsaved text beside the file on disk, read-only.
- **Keep Mine** keeps your draft; the next Save writes it over the change.
- **Reload** discards your draft and loads the file.

Save refuses to write over an undecided change and shows the bar instead. If the
file was deleted, the buffer stays open and Save writes it back. The browser
editor has no file watcher, so it checks only on tab and window activation.

### Live Preview of shader drafts

With **Live Preview** on (the **Live Preview** toolbar toggle or Ctrl+Shift+F7),
the Render Preview follows your unsaved shader text:

1. Edit a package shader in its code tab or the Renderer source view.
2. Stop typing. After 500 ms the editor builds the current draft through the
   same render-graph build as **Build & Preview**. The status reads **Running
   render-graph build on draft revision N** with the revision being built.
3. The preview changes only when that build is Ready. Until then, and when the
   build fails, the last drawable image stays. A failure lists its diagnostic in
   the Error List at the draft line; fix the line and pause again.

Undo and Redo of shader text rebuild in the same way, including an Undo back to
the saved text after Live Preview showed a draft. Keystrokes during a build
wait for it to end, then the newest draft builds once. A
[scrub or color pick](#color-swatches-and-scrubbing) does not wait for a pause:
its first change builds after 100 ms, and while a build runs the newest value
builds as soon as it ends, so the preview follows the gesture. The draft build never
writes your shader files or the package; **Save** still publishes them, and saving
bytes that a draft build already covered starts no second build. Unsaved graph
edits on the canvas or in the inspector do not start a build by themselves; a
draft build includes them. With Live Preview off, only **Build & Preview** and
**Save** build.

### Live Preview timing

The hidden `ludus_editor_tests` case `[.live-preview-timing]` records how long
an unsaved shader edit takes to reach the screen. It needs native macOS/Metal
presentation and the pinned shader tools. It opens the engine default renderer
in a project, customizes it, and draws a fixed one-triangle World. Then it
replaces one line of `main_shaders/color.slang`, the emission, switching it
between green and blue. Each edit stays unsaved and is followed by a pause. The
edits go through the Renderer source view. Run it with the Cocoa platform
plugin (do not set `QT_QPA_PLATFORM=offscreen`). Keep the display awake and
the test window uncovered, because macOS does not draw a covered window:

```bash
LUDUS_LUSLC=out/build/macos-clang-debug/tools/luslc/luslc caffeinate -u -d -t 1800 out/build/macos-clang-debug/apps/editor/ludus_editor_tests "[.live-preview-timing]"
```

Each edit prints a row
`EDLIVEPREVIEW,<path>,<sample>,<idle_ns>,<build_ns>,<publish_ns>,<present_ns>,<total_ns>`.
The phases follow one another and add up to the total:

- `idle`: from the edit to the start of the build job. For `draft` it is the
  500 ms pause plus the time to capture the draft. For `saved` it is Save and
  **Build & Preview**.
- `build`: the render-graph build job, which cooks the whole package.
- `publish`: from the end of the job until the preview publishes the new
  generation.
- `present`: until the viewport first hands Qt Quick a frame of that
  generation. This is the `ImagePresented` point, before Qt draws and the
  display scans out.

Rows tagged `warmup` precede the measured edits. A grab of the window then
checks the expected color's pixels. The case also checks four things:

- An unsaved syntax error on the edited line produces a draft diagnostic at
  that line, and the last image stays presented.
- The saved shader and the last runtime package (`GetRuntimePackagePath`)
  stay byte-identical while the draft fails, and the repair clears the
  problem.
- With Live Preview off, the same unsaved edit starts no build.
- The same edits through Save and **Build & Preview** produce the `saved`
  rows.

Recorded on an Apple M5 under macOS 26.6 with the `macos-clang-debug` editor,
2026-12-07: two runs of 8 measured edits per path, while other work kept the
machine busy (load average about 4 to 5). Medians in milliseconds, with the
range in brackets:

| Path | Idle | Build | Publish | Present | Edit to first correct frame |
| --- | --- | --- | --- | --- | --- |
| Live Preview draft | 509 [493–546] | 673 [637–772] | 80 [75–83] | 3 [3–15] | 1282 [1226–1401] |
| Save, then Build & Preview | 16 [16–30] | 695 [626–789] | 80 [77–102] | 4 [2–14] | 807 [724–911] |

The two paths build in the same time; Live Preview adds the 500 ms idle delay.
The first two builds after customizing the default take 1.6 to 1.8 s each.
The build cooks the whole package, not only the edited program (see the
[M7 batch 3 decision-log entry](../architecture/code-editor-decision-log.md#m7-batch-3-live-preview-of-idle-shader-drafts-ce15-2026-12-05)).

## Crash recovery

Unsaved code buffers are journaled for crash recovery. The journal lives in this
computer's local application-data directory, scoped to the project, and is
written on an idle pause after you stop typing, on a background thread, so it
never blocks the editor. Each unsaved buffer records the file path, the hash of
the on-disk baseline it was edited over, and the draft bytes; the journal never
writes into the project tree.

When you reopen the project after a crash or forced quit, each unsaved buffer is
reopened and its draft is restored on top of the file's current saved baseline,
so the recovered tab is dirty and ready to save. The journal is rewritten right
after the restore, so a second crash still recovers the same drafts.

If the file changed on disk after the draft was journaled (for example a pull
before you reopened), the draft is still restored and the bar offers **Compare**,
**Keep Mine** and **Reload**, so you choose between your work and the file. A
buffer whose file was deleted is not reopened.

After a clean close there is nothing to recover: saving a buffer removes its
journal entry, and **Don't Save** discards the drafts in memory and in the
journal, so they never come back on the next open.

The browser editor cannot write a machine-local journal; download or export your
work before closing or reloading the tab.

## Closing a dirty tab

Closing a tab with unsaved changes asks **Save**, **Don't Save** or **Cancel**,
with **Cancel** as the default so a stray keypress keeps your draft. Save writes
the buffer and closes the tab; Don't Save closes it and discards the draft;
Cancel leaves the tab open. When the same file is also open in the other editor
group, closing one of its views does not ask: the other view keeps the draft.

Closing the project or quitting the editor lists every unsaved code buffer and
asks **Save All**, **Don't Save** or **Cancel**, again defaulting to Cancel. A
save that fails keeps those buffers open and reports which ones.

## Status bar

When a code view has focus the status bar shows, for the active view:

- the **cursor position** as line and column;
- the **selection** size when text is selected;
- the **indentation** (spaces or tab size);
- the **encoding** (UTF-8);
- the **line endings** (LF or CRLF);
- the **language** mode;
- for a package shader, the **Context** item: the compiler context the
  language server analyzes, with the number of contexts when the source has
  several;
- the **language-server state** item, which is still a placeholder. For a
  shader, the server's state, Retry assistance and Show Log are in the
  [Shader context](#shader-context) row.

Items you can change in this milestone are clickable: the position opens **Go to
Line**, the language opens a picker that sets the view's mode, the context opens the
[shader context](#shader-context) picker, and the line endings open an LF/CRLF
choice. The encoding and indentation are shown for
information.

## Scripts

The Scripts work area edits its project script and sequence drafts on the same
code surface, keeping its draft, Save, reload and source-stop behavior. Saving a
script re-baselines its draft and keeps the undo history, so Undo after Save
returns to the unsaved text; opening or reloading another script replaces the
draft and clears history, so Undo never reaches a different script's text.

## Change markers

When a project lives in a Git repository and `git` is on `PATH`, a normal-size
code tab compares its current draft with `HEAD` asynchronously and shows the
difference in both the gutter and the overview ruler. When Git is unavailable,
the file is outside a repository or untracked, or the file is in large-file
mode, change markers stay absent with no error.

Each change kind uses a distinct shape as well as a contrast-checked token so
it never relies on color alone:

- **Added** — solid bar (`diff.added`);
- **Modified** — outlined bar (`diff.modified`);
- **Deleted** — right-pointing triangle (`diff.deleted`) anchored on the
  adjacent surviving line (or after the final line for an end-of-file removal).

Markers reflect the live difference between the current buffer and `HEAD`.
Editing a line and restoring it to its `HEAD` text removes its marker. Clicking
a marker in the gutter opens a keyboard-accessible peek popup showing the
original lines from `HEAD` and a **Revert Change** button. Reverting applies
only that hunk as a single undoable edit without touching unrelated edits or
saved bytes on disk. Press Escape or choose **Close** to dismiss the popup and
return focus to the editor.

## Overview ruler

A slim vertical overview ruler sits along the right edge of every code editor,
independent of overlay scrollbars. It shows five marker lanes at their true
document line numbers, even when a line sits inside a collapsed fold:

- **Change markers** (left lane): added solid bar, modified outlined bar,
  deleted triangle;
- **Find matches and breakpoints** (center lane): accent tick marks for active
  in-document find matches and circular markers for breakpoints;
- **Diagnostics** (right lane): filled bar for errors, upward triangle for
  warnings (outlined when out of date or from live analysis);
- **Caret line and viewport band**: a full-width hairline at the caret and a
  subtle band showing the visible line span.

Click anywhere on the ruler to jump straight to that line (expanding any fold
containing it). Hovering displays a tooltip naming the markers at that band.
The ruler's accessible description summarizes total error, warning, change,
find-match and breakpoint counts.

## Themes and accessibility

All 20 syntax roles and the three change-marker tokens (`diff.added`,
`diff.modified`, `diff.deleted`) live in `config/design-tokens.json` with dark,
light and high-contrast palettes. Automated token tests enforce at least 4.5:1
contrast in normal mode and 7:1 in high-contrast mode against the editor panel
background.

Every code-editor overlay (find/replace, completion, signature help, rename,
code actions and the change-marker peek popup) works with the keyboard alone;
Escape closes the active overlay and returns focus to the text. Diagnostic
severity uses shape as well as color (circle for errors, upward triangle for
warnings, hollow when stale). Diagnostic navigation (`F8` / `Shift+F8`),
completion selection, fold changes, change-marker reverts and debugger stops
emit accessible announcements where the platform supports them. The editor
performs instant scrolling with no smooth-scroll animation, so reduced-motion
preferences are respected automatically.

## Browser limitations

The Qt/Wasm browser build reuses the code-editor view, controller, hosts,
language registry, tree-sitter syntax service, folding, overview ruler and
design-token themes. Because static browser hosts cannot spawn native
processes, `git` change markers, language servers, external formatters and
debug adapters report themselves as unavailable without blocking editing or
emitting errors.

## What arrives later

The language services above cover shaders, Luau scripts and C/C++. Used By
for shaders, the status bar's shader context picker, Live Preview of shader
drafts, Target Code, color swatches and scrubbing, the preview's Shader sources,
[references in graph and manifest JSON](#references-in-graph-and-manifest-json),
[references in World JSON](#references-in-world-json),
[references in Luau scripts](#references-in-luau-scripts),
[Used By for content assets and scripts](#worlds-that-use-an-asset), debugging (M8),
[change markers](#change-markers) and the [overview ruler](#overview-ruler) are
available.

The [architecture](../architecture/code-editor.md) and the
[task ledger](../../.kiro/specs/code-editor/tasks.md) track the full plan.
