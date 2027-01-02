# Ludus editor interaction design

Status: target updated 2026-10-06; delivery checked 2026-12-30. This document says
how the Editor should behave. The [workspace guide](../development/editor-workspace.md)
says what it does today, and is right where the two differ.

| Behavior described here | State |
| --- | --- |
| Command search, shared by menus, toolbars and shortcuts | Shipped as the [Command Palette](../development/editor-workspace.md#closing-and-shortcuts) |
| Undo and Save that follow the active document | Shipped, with a [History window](../development/editor-workspace.md#undo-history) |
| Selecting, moving and importing objects in a World | [Shipped](../development/editor-workspace.md#select-and-transform-objects-in-the-world-viewport) |
| One portable validation and save core for every document | Pending in [#1269](https://github.com/The-Ludus-Project/Ludus/issues/1269) |

The [initial S2 interactions](../development/editor-workspace.md#initial-s2-document-interactions)
implement bounded project history, focus preservation and scoped Save/Undo.
[GUI systems](editor-gui-systems.md) owns the engineering contracts; this document
owns their user interaction.

## Default workspace

```text
Native: OS decoration + platform menu conventions
Browser: app container, without simulated OS title bar

Project / document / save state       Same command groups on every tab   Search
+--------------------------------------------------+-------------------+
| Active document tabs                             | Inspector         |
|                                                  | when applicable   |
| Project settings / Configuration / Audio / World  |                   |
|                                                  | Document or       |
| Current authoring work has first claim on space   | session scope     |
+--------------------------------------------------+-------------------+
| Optional Output / Jobs: opened for useful details, otherwise collapsed|
+----------------------------------------------------------------------+
| Draft / operation / capability status                                |
```

The drawing describes roles, not fixed sizes or a promise of a particular viewport layout.
Menus retain common commands, View tool windows and Window → Reset Window Layout. The main toolbar row keeps
the same commands in the same places on every document tab, so switching tabs
never moves a button. Commands that apply to one document sit in that document's
own row or on its canvas. A group that applies only sometimes, such as the Live
Play session's, appears after every other group. Native-only actions do not
consume a permanently disabled browser row. Advanced commands remain discoverable
through stable menus and command search. Context menus and shortcuts provide
faster access without being the only way to find an action. The
[workspace guide](../development/editor-workspace.md#workspace-layout) lists the
current groups.

An earlier version swapped in a Render Graph strip with the active tab. It was
replaced because the row moved on each switch, while graph commands also apply
from the World that previews the graph. Thanks to Jorge Arango,
[Thoughts on the Office 12 UI](https://www.jarango.com/2005/09/14/thoughts-on-the-office-12-ui/)
(2005), for describing both the appeal of a ribbon filtered by task and the
learning cost when tabs and menus behave differently within one product. Ludus
keeps the menus and puts context beside the document instead of adopting a ribbon.

Native windows retain OS decoration and macOS menu conventions. Browser windows
use the website/application container without a second imitation title bar.
Qt fonts, logical pixels and layout managers govern control sizing. A narrow
container switches secondary panels to tabs/drawers, preserving the complete
form through scrolling instead of clipping it. Show an Inspector only for an
applicable selection; collapse empty diagnostics initially. A job/error indicator
can reveal details without taking keyboard focus away from an edit.

Desktop panels may move, float and hide. View restores each named panel; Reset
Layout restores access without discarding drafts, stopping Play or changing
project data. Local preferences are versioned and bounded; corrupt/incompatible
layout recovers to defaults. Exact app/Qt compatibility is checked before opaque
Qt layout restoration. Do not load layout blobs from project files. A preferences
write failure leaves document saves independent. Browser multiwindow behavior
requires its own acceptance; floating native docks are not assumed there.

## Rendering workspace

**Proposed interaction.** An artist tuning one coat, a developer repairing a
shared shader and an engineer adding a pass should be able to start from the
thing they want to change. Keep the image they are evaluating in sight as they
work. Layouts change the space given to each view. They confer no permissions
and do not change the renderer, World, camera, configuration or build settings.

The [Material document](../development/editor-workspace.md#edit-a-coated-diffuse-material-from-world),
[canvas and shader navigation](../development/render-graph-authoring.md#author-pipeline-nodes),
[Code](../development/code-editor.md) and
[resource inspection](../development/render-graph-authoring.md#inspect-a-resource-from-the-canvas)
are existing entry points. The arrangements and interactions below are targets.
[GUI systems](editor-gui-systems.md#rendering-workspace-composition) owns their
implementation boundaries and delivery order.

### Start from the work

| Entry or intent | Suggested layout | Keep visible | Reveal on demand |
| --- | --- | --- | --- |
| Edit Material on a mesh slot | Material Authoring | Material controls, affected slots and World | Isolated preview, textures and supported definition editing |
| Open a package shader, include or diagnostic | Shader Development | Source and World or chosen output | Shader Explorer, Used By, Shader API and graph location |
| Open a graph for development or add a stage | Pipeline Development | Canvas, source and World together | Bindings, node Details, diagnostics and intermediates |
| Assemble existing passes and subgraphs | Graph Composition | Large canvas and World | Quick Add, exposed settings, plan and resource inspector |
| Investigate an unexpected image | Graphics Debugging | Passes, reference and selected output | Probe, channels, producer, consumers, source and capture |
| Drive an input or reuse a computed result | Pipeline Development | Logic, Code and World | Variables, Events, history and dependency inspection |
| Explain a frame cost | Performance Analysis | Recording, timings and corresponding plan | Qualified graph locations, shaders and capture tools |

Use the suggestion on first explicit entry into Rendering. Remember the user's
last choice per project. Opening a file, following a diagnostic or changing
selection inside an arrangement never forces a preset switch. A direct file open
outside Rendering still works in Code. Offer **Show in Rendering** there.
The layout menu also offers **Save Layout As**, **Restore Preset** and a way
back to the previous arrangement. Distinguish resetting a layout from discarding
an edit. No onboarding question about profession is needed.

**Status (RW4).** The native and browser editors offer the six layouts with
today's tools: the suggestion, per-project memory, Save Layout As, Restore Preset,
Previous Layout, Focus Pane, floating documents and the host-size and display
rules below. Each layout uses the views that exist; Material controls, plan,
probe and recording views join as their owning features land. **Show in
Rendering** from a direct file open is not offered yet. Reader steps are in
[Rendering layouts](../development/editor-workspace.md#rendering-layouts).

### Pipeline Development at a glance

```text
Rendering / Pipeline Development     Main / Default     Live   Build & Preview
+-----------------------------------------+--------------------------------+
| Graph    transport > trace              | World             Final output v |
|                                         |                                  |
|  raster ----> trace ----> outputs       |       Current project camera     |
|    |            |                       |                                  |
|    +-- depth ---+                       |                                  |
+-----------------------------------------+                                  |
| Generate*    Miss    Closest     Pin    |                                  |
| generate.lusl > GenerateRay             +----------------------------------+
|                                         | Showing last good frame          |
|         Editable shader source          | Draft failed    Go to error      |
|                                         +----------------------------------+
|                                         | Inputs / Outputs     Shader API  |
+-----------------------------------------+----------------------------------+
  Problems (1)     Used By     Resources     Plan     Timing           Unsaved
```

Give the canvas and Code a resizable vertical split beside the World. The image
takes the full right column when detail is collapsed. Render Preview's feature
matrix, program inventory, backend details, generation numbers and advice belong
behind **Preview details**. Surface a relevant limitation beside the image with
a link to its explanation. Keep a single row of build actions. Show source text
and stage names before file paths, layout coordinates or query budgets.

On a laptop, collapse the outline, inspector and lower tools first. Keep the
three working surfaces whenever their usable minima fit. Then stack Graph and
Code as tabs beside the image, or above it in a narrow window. Preserve both
visits. **Focus** temporarily enlarges any pane and restores the split, focus
and scroll positions. Provide menu and keyboard access to every pane, including
a floated one. Restore off-screen panes to the primary display on disconnect.

### Author render logic in the editor

**Implemented first steps.** The
[Scripts view](../development/render-graph-authoring.md#author-render-scripts-in-the-rendering-workspace)
adds, edits, runs and repairs render scripts from the canvas, node Details and
its own list. **View > Logic** implements steps 1, 3 and 5 for
[C++ callbacks](../development/render-graph-authoring.md#write-a-render-callback-in-c),
including build, retention and repair. The
[Variables view](../development/render-graph-authoring.md#author-variables-and-events)
implements steps 1 to 5 for Luau and ready-made operations: fields and ports
become variables, dragging connects them, and drafts, reasons, reuse and replay
are shown. It differs from the proposal below in four ways. The view is a tab of
Rendering named **Variables**, and code opens in **Scripts**. A scope conflict
offers to match the scopes; **Select view** and **Reduce** remain proposed. C++
callbacks stay in **View > Logic**.
[**Save as Baseline**](../development/render-graph-authoring.md#save-and-compare-a-baseline)
keeps an accepted value.

**Proposed workflow.** Open **Rendering → Logic** beside Graph and Code.
The live World stays in place. The Logic view shows the
[project's variables and lifecycle](render-graph-authoring.md#user-defined-render-variables)
for the selected target, configuration and view. It edits the same project
documents as the canvas. It requires no second graph or runtime just to
inspect a field.

```text
Slit World  /  Waves  /  PEC  /  Camera A          [Run once] [Apply]
Variables                         Events                     Live view
Name              Scope           When inputs change         Capture 17
AperturePower     World           → Integrate opening        256 spp
SensorPower       Capture         After accumulation         Previous
Balance           Capture         → Sum → Compare → Watch
[+ Variable]      [Used by]       [+ Event]                  [Results]

AperturePower   Float64   W    Current · v8     [Pin] [Go to writer]
Last run        Slit.Opening changed     0.05 m → 0.04 m
Skipped         Camera moved             no dependency
Inputs          Point light · Position, Intensity       [Pick field]
                Slit · Opening, Length, Transform        [Show all]
```

The example shows a new World value while the image still identifies
the previous capture. Keep the compact list to **Name**, **Scope**,
**Value** and **State** when width permits. Reveal timing, transfer size,
revisions and the dependency chain on request. On narrow displays use
tabs for Variables, Events and Code. Preserve the selected object, view,
scroll and keyboard focus. Use text labels alongside color for state.

1. **Declare.** Choose **+ Variable**, right-click an input or drag a field
   from World and select **Create variable**. Infer type and units where
   possible. Ask for a name and scope. Preview the number of instances,
   reset event and estimated storage in plain language, for example
   “One value per camera. Cleared when the view closes.” Computed values
   begin unset. Make typed defaults and bounds editable for inputs.
2. **Choose a producer.** Drag a variable to an event to read it or
   assign its writer. Choose **When inputs change** and pick the slit
   opening, light and other solver inputs in World. Preview the exact
   fields and inherited transforms. Broad choices such as **Any geometry**
   show their wider cost. Drag an output to a graph input to supply it.
   Offer only valid phases and show why an incompatible target is disabled.
3. **Choose how to implement it.** Use catalog operations such as **Sum**,
   **Compare**, **Watch** and **Log** without typing code. A custom
   integral needs an implementation. Choose **New C++ callback** or
   **New Luau callback** to open a typed stub next to the view. An author
   starting in Code can insert a declaration and jump to its binding.
   Keep generated accessors read-only with a link to the source owner.
4. **Try the result.** Use **Run once** for a private frozen run. Inspect
   one invocation's inputs, writer, consumers and source serial. **Why
   did this run?** identifies the change and the last committed version.
   Use **Pin** for a live watch and **Log** for one completion message.
   **Replay last inputs** re-evaluates a compatible comparison without
   dispatching GPU work. Label the record **Replay**. **Return to live**
   restores the current view. **Save as baseline** records a named result
   only on explicit action.
5. **Repair in place.** If a view value feeds a shared frame value, show
   “Two views write Gain. Pick one view or combine both.” Offer **Select
   view** and **Reduce** at the wire and in Details. Show the affected
   readers before a scope change. Preserve the accepted result and draft
   on rejection. Share validation, confirmation, undo, redo and save across
   the canvas, modal Details and keyboard actions with Properties hidden.

**C++ iteration.** On a trusted desktop project, **Build & Apply** invokes
the installed SDK and project build preset through the editor's cancellable
build service. Show missing tools and offer **Setup** or **Repair** in
place. Compile only affected project targets. Run preview callbacks in
an isolated project worker with a versioned, bounded interface for typed
snapshots and staged results. Never load the project binary into the Editor.
Prepare the replacement before switching generations. Drop late replies,
retain the previous accepted state on a crash or compile error, and open
the offending source line with **Retry**. No terminal, Luau, editor rebuild
or shader compilation is needed for a C++ body-only change. Display cold
build, incremental build and first-result times separately. Unsupported
hosts allow inspection and explain which build profile can run the code.

**Acceptance journey.** Starting with the installed desktop SDK, drive
exposure from a selected light and reuse it in two views. Then use a
project callback for the opening integral, reduce the sensor output on
completion, save an exhaustive reference and reopen it for a slice run.
Change only a label, camera, light and slit in turn. Verify which operations
ran, their output versions and the visible reason. Repeat with Properties
hidden, keyboard navigation, controller navigation where supported and host
IME. Include a failed build, a missing producer, a pending World switch,
undo, save and reopen. Fail if a stale result appears current, a required
step leaves the editor or a simple edit silently rebuilds unrelated shaders.

### Work across views

**Tune a material.** Open a coated slot from World. Start with the actual object
and its lighting. Name the slot, inherited value, overrides and affected users.
Make **Apply to Slot** distinct from a reviewed shared edit. Keep the target
fixed while inspecting another object. Compare against the inherited appearance,
undo, then save World. Where supported, offer an isolated sphere, plane or mesh
with labelled light, environment, exposure and preview profile. Return to the
same World camera. A preview rig never adds lights to the World. Indicate where
raster approximates a layer. Keep graph, shader and manifest concepts optional.
A future material composition graph edits material definitions and has different
semantics from the pass scheduling canvas.

**Repair an existing shader.** Open a file directly or browse the Shader Explorer
by configuration, instance, pass and stage. Search entry functions, programs,
files and includes. Distinguish authored, generated read-only and engine sources.
A shared include may have several compile contexts. Show the current one and
**Used By** before a shared change. Let the user choose a context without
reassigning the pass. Mark inactive uses and explain when a file has no preview
route. Edit, scrub a literal, inspect an error inline, repair and save without
opening the graph. Offer pinned experimental controls with reset and explicit
promotion to an authored option only where its type and range are supported.

**Change a pipeline and its shaders together.** In the visibility and secondary
rays template, enter the transport subgraph and select `trace`. Show **Generate**,
**Miss** and **Closest** as direct stage actions. **Generate** opens
`generate.lusl` at `GenerateRay` beside the canvas. Keep double-click on the node
body for Details and on a subgraph for entry. At low zoom use the same stage
actions in the context menu. With Properties closed, add a compute pass, connect
its input and writable target, then create a shader or assign a compatible one.
Reveal the generated entry and available resources. Move from a binding to the
corresponding port and back. Preview the combined draft, correct a mismatch
where reported, undo across source and graph, and save the package once.

**Compose and investigate.** Connect two existing passes without opening Code.
Inspect a wire and follow its producer through a nested instance. Pin the
downstream source and final output, then select an upstream pass. Only following
panes move. Show what each pin holds and offer **Unpin**. Explicit navigation
may reveal another tab without replacing the pinned source. Back restores the
caller, canvas framing and caret. A missing binding offers **Choose resource**.
Never substitute an identically named resource from a different instance.

**Compare and profile.** Freeze a labelled reference without stopping the live
view. Compare input and output side by side with linked zoom and pixel position
when extents match. Show raw values, channels, exposure and non-finite values.
Offer a wipe or linear difference only for comparable images. Explain mismatched
spaces, cameras, extents or sample histories. From a recorded scope reveal its
plan operation and all contributing passes. Keep the recording fixed during
navigation. Offer external capture when the question needs execution history.
A list of configured programs cannot establish which shader ran at a pixel.

### Evaluate the journeys

Run the above tasks against the existing layout and the proposed arrangement
with an artist and a rendering engineer. Alternate equivalent tasks. Record
completion, time to first meaningful image, forced view changes, wrong-target
edits and loss of context. Include keyboard navigation and host IME composition.
Exercise a laptop, a wide display and removal of a second display. A required
trip through Properties, lost draft, silent retarget or stale image labelled
current fails the relevant task regardless of speed. Record preview latency
separately from navigation time. Keep measured results in the
[workspace evidence](../development/editor-workspace-evidence.md).

## Existing project workflow

Creation asks for Name and a parent Location with Browse, previews the new folder,
and uses Create Project. The native shared backend selects/prepares the associated
engine and verifies staged configure/build/tests. An explicit Advanced override
never falls back silently on failure. Opening checks setup without building or
repairing it. Browser import/download is a separate capability; it does not
create a working native project or run the compiler.

Native Close Project uses the existing settings/audio Save/Discard/Cancel and
quiescence policy; owned work stops before close. Configuration has an independent
offline draft that survives a project change. Quit considers its unsaved state.
The current F1 shortcut list and shared action objects remain useful. Current
Ctrl+S now follows the active Project Settings, Audio or Configuration work area.
The shared portable transaction model below remains pending.

## Command and edit behavior

- One command catalogue supplies menu, strip, shortcut, search and automation
  intent. Validate current capability/target at dispatch. Unavailable commands
  explain a useful reason; hiding a strip item does not invent support.
- Focus routes text editing first, then committed document operations, then
  workspace commands. Platform Save/Open/Undo conventions use Ctrl or Command
  as appropriate. Viewport manipulation shortcuts never capture typing or IME.
- A field may contain an incomplete/invalid buffer. Show validation near it and
  preserve it while jobs or session snapshots arrive. Save validates pending
  buffers in scope; failure keeps them available. No heartbeat rebuilds a focused
  form or changes selection/scroll. Close counts pending edits as unsaved work.
- Drag/scrub begins a transient edit, previews it, and commits one Undo item on
  acceptance. Escape or lost capture cancels it. Multi-selection displays mixed
  values; focus alone changes nothing. Failed batch preparation changes nothing.
- Undo restores committed document content; text Undo first edits the focused
  temporary buffer. Undo back to saved content can be clean at a newer revision.
  Saving during another edit acknowledges only the captured snapshot.
- Labels name data, tooltips explain consequences, and status reports state.
  A chooser shows an entity by its name and adds the entity's label (its ID in a
  version-1 World) in parentheses only when the list holds another entity of that name.
  Document draft, live session and imported artifact scopes remain visible.
  Applying live values and copying them to a draft are distinct operations.
- Keep common actions visibly available; reduce cursor travel with tools beside
  the document or selection, and keep their order stable. Allow user customization without dynamically moving
  commands based on usage. Advanced options may be disclosed without hiding the
  next step of the main task.
- Ordinary validation and progress remain in the workspace. Use Save/Discard/
  Cancel for loss of work and explicit confirmations for irreversible actions;
  frequent reversible edits rely on Undo. Cancellation says requested until the
  operation acknowledges or otherwise finishes.
- Form labels, panels and custom canvases expose names/roles and keyboard paths.
  Focus indication, errors, mixed state and dirty state use more than color.
  Shared semantic controls support light/dark, density, scale and contrast;
  a decorative theme cannot replace text and accessibility behavior.

## Representative tasks and failure behavior

| Task | Expected interaction | Failure behavior |
| --- | --- | --- |
| Open native recent project | Select/open, or double-click | Existing path/setup diagnostics; no automatic repair/download |
| Edit project/document | Active task, edit, Save | Invalid buffer or save conflict preserves the draft; Build uses documented saved state |
| Browser round trip | Import, edit, download, reopen | Malformed/oversized admission retains current content; volatile storage/export limits stay explicit |
| Tune Play | Start, pause, inspect, apply to session | Stale revisions rejected; failed game process cannot overwrite source |
| Author audio | Select/create, edit, save, preview | Existing discard policy; native preview stops before game launch |
| Recover workspace | Window tool-window toggle or Reset Window Layout | Corrupt/incompatible preferences use useful defaults |
| [Import a scene](../development/editor-workspace.md#project-owned-3d-levels-and-reference-import) | Source, progress/result, optional cancellation | Last valid artifact retained; stale job cannot publish; actionable retry |
| [Transform an object](../development/editor-workspace.md#select-and-transform-objects-in-the-world-viewport) | Select, preview, accept, Undo | Cancel/invalid target safely drops preview; resized-scene picking cannot select obsolete data |
| [Author on macOS](../development/editor-workspace.md#macos-validation) | Same operations with native menu/Command/text behavior | Host-specific capabilities and errors; engine Metal support alone does not qualify the editor |

## Evaluation

Use sketches to assess hierarchy and discoverability. Use runnable prototypes
for efficiency, large models, text/IME, screen readers, renderer composition and
failure recovery. Observe role-appropriate users doing the same realistic tasks
without coaching; record completion, wrong turns, recovery and repeated-task
cost. Preference is useful feedback but not a performance benchmark.

### Response-time feedback

Judge waiting by how long the author waits:

- Under about 0.1 s the result itself is the feedback; add no indicator.
- From about one second the author notices the delay. Show that the operation
  is running where they acted, or in the status-bar activity chip, without
  taking focus or blocking other edits.
- Past about ten seconds the author's attention moves elsewhere. Name the
  phase, show determinate progress when the job can count its work, and let the
  author cancel or keep working. Show a time estimate only when it is measured,
  not guessed.

Keep slow work off the GUI thread, so a wait cursor never replaces any of these.
Routine status that never needs a decision, such as validation and frame
statistics, stays out of the way: frequent announcements teach authors to ignore
all of them. The [workspace layout](../development/editor-workspace.md#workspace-layout)
owns the activity chip, its update rate and what it announces.

### Button labels and empty searches

The button that confirms an action names that action: **Delete**, **Package**,
**Save and Open**. An author who reads only the buttons still knows what happens.
Do not label a confirmation **Yes**, **No** or **OK**, and use **Save** only when
the button saves. Keep **OK** and **Cancel** for a dialog that only edits
properties, such as Options, where the platform convention is clear.

A search or filter that hides every row says so beside the list, quotes the
search text and names the way back. An empty list otherwise reads as missing
project data. Keep any other notice about the list, such as a truncated scan,
visible at the same time.
`EmptySearchNotice` in `apps/editor/src/internal/empty_search_notice.h` shows
this line for a searchable list, and hides it when the list has no rows to
search. Return on an unmatched search leaves the list open with the focus in the
search field.

![Five unmatched searches, each with the notice between the search field and the list: a navigation picker, the Document Outline, the Add Component menu, the Shader Explorer with its package summary still shown, and the Algorithm Library](../assets/editor/unmatched-searches.png)

### Heuristic pass before an author session

When no author is available, step through the affected task script and check each
step against the questions below. Record each finding in the pull request with the
step, a capture where useful, and a severity. **High** means the author cannot
finish, loses work or is misled about saved or live state. **Medium** means an
unaided wrong turn that the author recovers from. **Low** means a slower or
inconsistent step. A heuristic pass finds candidate problems before users do; it
does not show that a design works, so follow it by observing an author.

| Question | Ludus contract to check |
| --- | --- |
| Does the editor show what it is doing? | Response-time feedback above; activity chip and viewport status |
| Do the labels use the author's words rather than internal structure? | Labels name data; tooltips explain consequences |
| Can the author back out? | [Undo history](../development/editor-workspace.md#undo-history), Cancel and Escape behavior |
| Do equivalent controls behave the same way? | One command catalogue; [shared canvas and Properties operations](../../AGENTS.md#review-feedback-and-viewport-acceptance) |
| Are mistakes prevented before they happen? | Constrained controls, validated gestures, previews before commit |
| Can the author choose rather than remember? | Lists, search and previews instead of typed names or syntax; a preview names problems in the [variants and languages it is not showing](ui.md#preview-a-revision) |
| Can frequent work go faster? | Shortcuts, context menus and stable command order |
| Does the screen show only what the current task needs? | Progressive disclosure; panels shown when applicable |
| Do errors lead to a fix? | [Errors offer solutions](../../AGENTS.md#errors-offer-solutions), failure reported where the author acted |
| Is help reachable from the task? | Shortcut help, tooltips and links to the guide under `docs/` |

### Measure and compare iterations

Before changing a workflow, choose what the change should improve. For a task
that experienced authors repeat, measure **efficiency**: the time to complete
it with a fixed project, assets and values. For a task done rarely or by new
authors, measure **learnability**: whether an author new to it succeeds on the
first attempt, and how long it takes. Record the baseline with the commit, host,
build profile, project and task, then repeat the same task after the change and
compare. Keep negative results. Counters and logs show what happened; observing
an author explains why. An expert's opinion that a change helped is a hypothesis
to measure, not the result.

Some tasks fit neither case. The same author repeats them days apart, between
other work. Time the attempt after a break, not one sitting that repeats the task
back to back. Measure the whole workflow, from the first edit to the result the
author wanted, including steps in other panels or tools. Count the steps that
depend on memory: a typed name the editor could list, a manual refresh before
another action, or intermediate work the tool did not keep. A single sitting hides
these costs, and they add up across the tools of one workflow.

To compare candidate improvements, estimate the authors affected, how often
they repeat the task and the seconds each repetition saves. Use observed counts
rather than guesses, and state them in the card's priority rationale. A small
saving on a frequent task usually outweighs a large saving on a rare one.

Current S1 tests cover action identity, panel recovery and preferences. They do
not prove the new interactions. Verify keyboard-only, real text input, high DPI,
light/dark, narrow browser container and actual native window-manager tasks.
Offscreen images do not establish screen-reader behavior, Wayland/macOS/Windows
input or rendered frames. Add focused-buffer, transaction, stale job and
savepoint acceptance with the corresponding implementation slice.

The [October 6 review](editor-gui-reference-review.md) records the actual
Lightbown/Wihlidal/Nystrom excerpts and their effect. The historical
[October 4 task script](editor-design-review.md) remains useful for current native
workflows; the GUI systems delivery gates qualify the new target.

Thanks to **David Lightbown**, *Designing the User Experience of Game Development
Tools* (CRC Press, 2015), for the response-time feedback guidance (ch. 5,
"Feedback", pp. 91–95, which cites Jakob Nielsen's
[response-time limits](https://www.nngroup.com/articles/response-times-3-important-limits/)
from *Usability Engineering*, 1993), the heuristic evaluation procedure (ch. 6,
pp. 121–126, using Nielsen's ten heuristics) and measured iteration (ch. 4,
"Establish Measurements", pp. 65–67; ch. 7, pp. 132–133; ch. 8, pp. 144–145).
Ludus departs from the book by requiring slow work off the GUI thread instead of
a wait cursor, by restating the heuristics as questions about Ludus contracts,
and by comparing time saved per task rather than the cost of staff time.

Thanks to the **Zendesk Garden** team for the button-label guidance, from the
Garden design system's *Buttons* pattern
([Content guidelines](https://garden.zendesk.com/patterns/buttons), read
2026-12-29), and for its advice in *Filters*
([Surfacing filters and results](https://garden.zendesk.com/patterns/filters)) to
keep the effect of a filter visible. Ludus keeps **OK** in property dialogs, where
Garden asks for a specific verb, and states the empty result in words instead of a
result count.

Thanks to **Laura Teeples** (343 Industries) for the guidance on tasks repeated
days apart, from *The System of Tools: Reducing Frustration in a Daily Workflow*
([GDC 2019 Tools Tutorial Day](https://www.gdcvault.com/play/1026441/Tools-Tutorial-Day-The-System)).
In slides 22–37, a copy-and-paste tool passed its single-sitting test, but authors
used it over several days and had to relearn its interface and rebuild their work
each time. Slides 60–70 judge a tool by its function, duration and frequency
together with the other tools in the same workflow. Ludus applies this to its
own measurements and does not adopt the talk's group workshops.

Thanks to **Gustavs Cirulis** (Intercom) for the advice to present the same object
in a familiar way everywhere, from
[*Building a foundation of excellence: Intercom's 9 fundamentals of great interaction design*](https://www.intercom.com/blog/fundamentals-good-interaction-design)
(2021), section 1. Ludus applies it to how choosers tell entities with the same
name apart.
