# Control rendering from scripts and C++

Change graph values, schedule passes and read results from a render script or a C++ callback.
See [Save, validate and build render graphs](render-graph-authoring.md) for other render graph tasks.

## Declare and check render script access

RS1 checks metadata. It never opens the script source, evaluates Luau, loads a
provider, submits GPU work or changes graph eligibility. See [Run a scalar callback](#run-a-scalar-callback-in-a-source-build) for the opt-in host.
[Read GPU results](#read-gpu-results-with-a-render-script) covers the source-build readback service.
To do all of this from the canvas instead, follow [Author render scripts in the Rendering workspace](#author-render-scripts-in-the-rendering-workspace).
Uploads from scripts remain [planned work](../architecture/render-graph-authoring.md#project-render-scripts-and-debug-text).
An absent `ludus.render-scripts.json` grants nothing. Ordinary `resolve` still
works independently of this sidecar.

For the [Menu example](render-graph-authoring.md#resolve-a-world-or-scene-graph), suppose the selected `Flat` configuration has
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
The command accepts the same switches as [resolve](render-graph-authoring.md#resolve-a-world-or-scene-graph).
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
| Metadata | 256 KiB sidecar, up to 64 attachments. Each declaration or request lists 1–64 ports. Use the [binding path and identifier rules](render-graph-authoring.md#resolve-a-world-or-scene-graph), with distinct IDs even across case variants. Both schemas reject unknown fields, duplicate keys and unsupported versions. The existing graph file budget still applies. |
| Transfers | Up to 64 MiB in total for the selected invocations, counting each requested range, scalar and image. This is an admission bound. No transfer is performed. |

## Author render scripts in the Rendering workspace

RS5 adds, runs and repairs the attachments above without leaving the live
view. It edits the graph's `script_endpoints`, `ludus.render-scripts.json` and
the callback together. One action is one Undo step, and one Save writes all
three. Everything here works with **Properties** hidden.

**Add a script**

1. Open a project graph and a World that [can select it](render-graph-authoring.md#bind-a-graph-to-worlds-and-scenes).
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

## Author variables and events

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

## Save and compare a baseline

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

## Run a scalar callback in a source build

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

### Drive the host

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

## Read GPU results with a render script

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

## Declare project render variables

Use version 2 of `ludus.render-scripts.json` for host values. Version 1 and the
graph endpoint schema stay unchanged. To extend the
[Menu example](render-graph-authoring.md#resolve-a-world-or-scene-graph), save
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

## Schedule operations from changes and render events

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

## Write a render callback in C++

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

## Compare PEC aperture and sensor power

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

## Stage script writes and optional GPU work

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

## Run render scripts in a player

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
