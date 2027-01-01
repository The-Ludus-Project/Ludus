# From an authored World to a playable app

**Status** Proposed. This design covers editor setup, playtesting, authoring one
interaction, and handing the same app to a tester. It uses Sponza in an existing
Minimal project as the first walkthrough and a small redistributable World for
automated tests.

## Product decision

Make **Play** the next action after building an environment. An author can
choose where a player starts, press Play, change what happens, and export an app
without editing build files. Start with a built-in first-person player because
walking an authored scene tests the renderer, input, and collision together.
It also lets a level artist deliver a walkthrough before game rules exist. The
same project can then add interactions and, eventually, project-owned code.

The project has one **Starting World**. A World owns the objects, spawn markers,
lighting and attached behaviors. The project chooses the starting World, player
controller, default spawn and renderer. The proposed
[World and scene graph bindings](render-graph-authoring.md#world-and-scene-graph-bindings)
let the project choose a different default graph and set of allowed graphs
for each World. Play resolves the World it launches, independently of the
graph open for editing. The macOS first-person player draws each World with
its [bound graph](#play-a-world-with-its-bound-render-graph) when that graph
shares Engine Raster's interface, and with Engine Raster otherwise.
Platform, package and developer
launch options belong in their existing project or Release surfaces. An author
can learn the common path from one button and still find the individual choices
where they belong.

Today, Explore as Player is an editor navigation tool. The existing **Play saved
World** adapter runs a specific World Demo, and the native live-reload sample uses
a frame-clear presenter. Both establish useful hosting and isolation contracts.
The missing product capability is an editor-managed player for an ordinary
authored World, with the same World and behaviors available in an exported app.
[Existing edit and Play transitions](editor-gui-systems.md#edit-and-play-transitions) ·
[World authoring and runtime integration](../development/editor-workspace.md#gameplay-world-authoring) ·
[Native gameplay live editing](../development/project-live-reload.md)

## Personas and workflows

These are design hypotheses. Observe real creators doing their work before
treating the labels or task order as settled. One person may occupy several roles
in a small team.

On 2026-12-30 the maintainer chose people who develop and test rendering methods
as the first audience for Ludus. When two rows need different things, start with
the renderer developer. The choice sets an order. It is not evidence that they
want Ludus; the trial in
[#4743](https://github.com/The-Ludus-Project/Ludus/issues/4743) asks them.

| Persona | What they are trying to finish | Workflow |
| --- | --- | --- |
| Scene artist or renderer developer | Feel scale and shadow motion, then share a walkthrough for feedback | Open or import Sponza → Play → confirm the spawn → walk → test a 60-second day → use the same named lighting setup in a standalone build. |
| Solo game or interactive-app creator | Make an environment respond to the player and hand someone a playable version | From New Project choose **First Person** when a starter template ships, or open an existing World → Play → add an **Interact** rule at a switch → test it → export. A gallery or product demo can use this same path. |
| Level or gameplay designer | Iterate on a room and understand why an action did or did not fire | Pick a spawn near the room → **Play From Selected Spawn** → reproduce the event → inspect the affected object and its last result → edit the rule and replay. A test spawn never changes the shipping start. |
| Gameplay or engine programmer | Supply a reusable controller, mechanic, or renderer configuration and debug it with authored content | Register a typed gameplay action or configure an explicit custom launch target → expose a few meaningful parameters to Properties → reproduce with a saved World and input trace → use the SDK and existing build/debug workflow. |
| Tester or reviewer | Reproduce a problem on the same app revision without installing editor tooling | Open the exported build → follow its controls → report the build identifier, scene and observed behavior. In the editor, select a Play diagnostic or authored entity to follow the same evidence. |

The first usability task starts with an existing scene.
A **First Person** template can make new projects playable on creation. It
supplies a simple room, valid spawn and defaults through the same project setup.
Offer it on each target as its editor-to-export workflow qualifies.

For an outdoor starter, the proposed
[landscape creation flow](open-world.md#creation-and-content) supplies
the World and checks a safe spawn before handing control to this same
player. It reuses the project's Starting World, controller and export
settings.

## Editor interaction design

### First Play from an existing project

In an unconfigured project, the toolbar **Play** action opens **Set Up Play**
beside the viewport. An open World stays visible. An existing custom project
keeps its configured game launch action. Normal Play uses the project’s
Starting World regardless of the active World tab.

```text
Set Up Play

Starting World          Sponza                      [Choose World…]
How the player moves    First Person
Player Spawn            First Person Player        [Show in World]

                                    [Cancel]    [Set Up & Play]
```

Select the current World on first use, or offer **Open World…** and **New World…** if none exists. Prefill a sole valid spawn. For multiple spawns, show
names and their location in the viewport and ask the user to select one. If
there is no spawn, offer **Place Player Spawn**. Preview the eye and collision
volume before committing the placement as a normal undoable World edit. If the
spawn is in a wall, show the box and offer **Move Spawn**. If it has no floor,
show the problem and offer **Select Floor** or **Move Spawn**. **Make Solid**
targets the chosen mesh through the existing Static Collider edit. It never
changes every imported mesh as a side effect.

**Set Up & Play** saves portable launch choices and starts preparation. The
editor quietly reuses matching cooked assets and prepares stale ones. Show named
stages such as **Preparing Sponza** and **Starting first-person game** while
waiting. **Cancel** is available until startup finishes. If the selected
renderer cannot present a requested feature, describe the consequence and offer
a concrete choice. For Sponza, **Use Raster for Play** can select the supported
engine Raster configuration without replacing a project's authored graph. A
user can also keep a compatible project configuration. If the local player is
missing, offer **Repair Project Setup** with an explanation of what it installs.

After setup, **Play** starts the saved entry. Use the Play menu for **Play From
Selected Spawn** and **Play Settings…**. Expose the same start choices under
**Project Settings → Play**, so authors can review and change startup intent
without running the game. The menu, toolbar and shortcut share one capability
and command path.

### Iteration in the viewport

- **Edit** keeps the normal editor camera, selection, undo and lighting
  preview. **Explore as Player** remains a quick navigation and collision
  check. **Play** shows the actual game, including its input mappings and rules.
- The viewport retains the last editor frame until the game presents its first
  accepted frame. Display the World and spawn name near **Pause**, **Restart**
  and **Stop**. Click the game viewport to capture input. Use the existing
  **Shift+F1** convention to return focus and release the pointer, with the hint
  visible when capture begins. Focus loss and Stop both release capture and
  clear held inputs.
- Play starts from the latest applied World snapshot, including applied edits
  that are still unsaved, and shows **Playing unsaved edits** beside the
  session status while that session runs. An incomplete inspector edit must be
  applied or corrected before launch. If the World has never been saved, prompt
  for its path before persisting it as the project start. Export uses the saved
  project and Worlds and offers **Save and Continue** for valid unsaved
  documents.
- **Restart** starts from the same accepted launch snapshot. An explicit
  **Play With Latest Edits** prepares a replacement. If preparation fails, show
  the failure and keep the accepted session available. **Stop** returns to the
  editor camera and prior selection. Runtime moves, switches and experiments
  never create World undo entries.
- Once small live edits are supported, distinguish **Try in Play** from
  **Apply to World**. Only explicitly exposed fields enter the latter operation.
  It revalidates the original authoring revision and uses ordinary undo. If the
  World has since changed, show both values and let the user choose.

### First interactive features

Select an **Earth Sun** or **Earth Moon** light in the World and open its
shared Earth settings. **Earth Time** is the starting date and time. Turn on
**Day–night cycle**, then set **Day length** to the gameplay seconds per Earth
day. A 60-second day is the default when you enable the cycle. Older Worlds
keep their fixed sky until you enable it. Link the Earth lights from the
Atmosphere component to show their disks as well as their direct lighting.

The Play bar shows the UTC date and time of the last accepted sky frame.
Drag **Time of day** to scrub that UTC date, or edit the date and time directly.
**Sky speed** multiplies the authored rate. At **0×**, the sky stays fixed
while gameplay can continue. **Pause** freezes the whole session and **Step**
runs one 1/60-second gameplay update with neutral input while staying paused.
Scrubbing while paused updates the sky, lighting and shadows with the player
and gameplay tick frozen. **Reset to World** restores **1×** and evaluates
the authored starting time at the current elapsed gameplay time. It keeps the
current pause state.

Worlds with a [climate](../modules/gameplay/weather.md#author-a-world-climate)
also show **Weather tick**, **Pause** and **Step** with a fixed sky. Sky edits
keep the current weather tick and any active override.

The native first-person loop samples the clock after gameplay and before
building render inputs. The same UTC instant drives Earth lights, the
Atmosphere disks and the night sky. The clock stops at the final supported
Earth date. Play updates frame data and retains the prepared geometry,
collision and shaders. Saving the World stores the authored Earth settings.
The Play controls apply to the active session. A packaged Raster World runs
the saved cycle at its authored rate.

For a first mechanic, select a switch in the viewport and choose
**Add Behavior → On Interact**. Pick the light from the viewport using
**Choose Target**, and select **Toggle Light**. The Properties row reads
**When interacted with → Toggle Hall Light**. The game shows its interact
prompt while the switch is reachable. Pressing the bound **Interact** action
once toggles the target once. In Play, selecting the switch exposes the last
activation or the reason an attempt was rejected, linked to the owning rule.
Scope viewport highlights to the selected object. Use the existing sequence
editor for rules that need conditions or multiple steps. The simple row and
sequence view use the same typed operations and stable targets.

### Hand the app to someone

In **Release**, select a target and choose **Package**. Show the starting World
and approximate scope before the build. The result offers **Open Package** and
**Show in Finder** or the platform equivalent. A tester launches the extracted
app from its own window. A fixed camera and additional control schemes can join
the same start, session, behavior and package contracts as they qualify.

For a built-in Raster World on macOS, use a saved version-2 project and choose
**Release → Package Release → macos-world-release**. The package needs a macOS
Release SDK with `PlayableWorldRaster`. **New Project** selects a Development SDK
only. Leave **SDK** empty, and the first package finds the Release one:

- If this editor's Release engine is already prepared, the project selects it
  and packaging continues.
- Otherwise the Editor asks before it builds one. **Prepare and Package** builds
  the engine and then the package. The first build can take half an hour or
  more. **Output** shows the progress, and **Stop** cancels it. **Cancel** is the
  default and changes nothing.

The project keeps its Development SDK, and later packages reuse the Release one.
A stopped or failed build leaves both selections and earlier packages unchanged.
Enter a folder in **SDK** to use another Release SDK. An SDK that you selected
for the project yourself is never replaced.

To prepare the engine from the command line instead:

```sh
ludus project repair /path/to/MyRoom --tools /path/to/Ludus --profile macos-clang-release
```

This also configures, builds and tests the project with that engine. If `ludus`
is not installed, see
[Equivalent CLI creation](../wiki/getting-started/first-project.md#equivalent-cli-creation).

A World with Interact Behavior also needs the SDK's
optional Behavior provider. The dialog shows the saved Starting World and
spawn from Play Settings. **Save and Continue** writes pending edits for that
World and the open script before preparing the package. **Cancel** keeps the
previous saved inputs and package.

Release runs the same World preparation and paired script cook as Play. It
packages the SDK's native player, the prepared snapshot with its runtime
dependencies, and the saved starting spawn. It signs the app ad hoc and verifies
the ZIP from a clean extraction. A project with `ludus.rendering.json` also
packages the Starting World's [bound graph](#play-a-world-with-its-bound-render-graph).
Extract `game.zip` and open **Ludus World.app**
from any folder. The app starts in the saved World without an Editor, SDK or
project source tree. Its application menu shows the project's name. From the
first controllable frame, its window title names the movement, jump and mouse
look keys. The player also logs them, but Release SDKs compile those Info lines
out by default. macOS keeps an app's preferences under its bundle identifier,
which Release derives from the project's name (`org.ludus.game.courtyard` for a
project named `courtyard`), so two games stay separate. Renaming the project
makes the next package a new app to macOS. `build-info.json` records the SDK
and target identities, World and start digests, and the exact runtime snapshot
digest.

**Tell the recipient how to open it.** The app is not notarized by Apple, so
macOS blocks a downloaded copy the first time it is opened. The archive is
not damaged. Send these steps with it, for someone who knows and trusts you:

1. Extract `game.zip`, open **Ludus World.app** once and dismiss the warning.
2. Open **System Settings → Privacy & Security**, scroll to **Security** and
   click **Open Anyway**. The button stays for about an hour after the attempt.
3. Confirm with the Mac's login password. Later launches open normally.

From macOS 15, Control-clicking the app no longer skips this check. A Mac managed
by a company or school may not offer the button. Apple describes the steps in
[Open a Mac app from an unknown developer](https://support.apple.com/guide/mac-help/open-a-mac-app-from-an-unknown-developer-mh40616/mac)
and the change in
[Updates to runtime protection in macOS Sequoia](https://developer.apple.com/news/?id=saqachfa).
[#4685](https://github.com/The-Ludus-Project/Ludus/issues/4685) tracks signed
and notarized packages, which open without this.

**Review gap for bound graphs.** The player can come from an explicit
Release SDK while graph helpers are resolved again from the project default.
For [#4257](https://github.com/The-Ludus-Project/Ludus/issues/4257), verify the [SDK inputs used during the cook](project-sdk-workflow.md#match-configured-built-and-packaged-sdk-inputs)
with different Development and Release revisions, then repeat with only
the selected Release installation available. The final package digest
alone cannot identify which helper generated a shader.

For a repeatable local check, build the Behavior-enabled Release SDK with
`-DLUDUS_COMPILED_LOG_LEVEL=2` so the fixture can confirm the player's rendered
samples and script results. The fixture packages two saved bindings through
the Editor Release adapter and checks that a missing World preserves the prior
archive. `--offline` also denies network access during one relocated run.

The fixture also packages an Earth day–night World four times. The first two
packages have no switch and differ only in a movable blocker with a collider.
It first stands in the forward walk and is then saved on the strafe path. Each
relocated walk starts at the saved spawn. It must stop one player clearance
from the blocker's authored face, or at the gate once the blocker has moved.
It then strafes clear, or stops at the moved blocker. The same inputs run
through Editor Play's preparation and the SDK player must reach the same poses.
The Sun sets during each walk: the Sun and Moon cast shadows at the first
sample and only the Moon at the last. The other two saved revisions
bind an **On Interact** switch to **Lamp A** and then **Lamp B**. Each relocated
app must report the blocked, out-of-reach and toggled outcomes for its own
target and leave the other lamp unchanged. The Lamp A app also pauses, scrubs,
steps and resets its running sky. `--cycle-only` runs just these packages.

```sh
python3 apps/first_person_player/tests/release_fixture.py \
  --editor /absolute/path/to/ludus_editor --sdk /absolute/path/to/release-sdk \
  --workspace /absolute/path/to/new-fixture-directory --offline
```

The Cocoa Editor journey uses the actual **Package Release** dialog. It first
uses **Play From Selected Spawn** on a second First Person Player, Lookout,
and checks that the launched session starts there while `ludus.start.json`
keeps Entrance. Every package then starts at Entrance. The journey packages
Lamp A, applies an unsaved retarget to Lamp B and starts **Play**: the session
shows **Playing unsaved edits** and toggles Lamp B once while Lamp A stays in
its initial state, leaving revision A on disk and the World dirty. It then
cancels the **Release** save prompt so the A archive keeps its digest and no
package appears. **Save and Continue** then writes revision B and packages it
beside the unchanged A package. Each package is replayed from a moved
extraction.

```sh
QT_QPA_PLATFORM=cocoa LUDUS_RELEASE_TEST_SDK=/absolute/path/to/release-sdk \
  out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.macos-world-release-journey]'
```

## Play on Device

**Partly implemented.** The [preparation job](#prepare-a-device-demo-package),
the players for [iPad](#run-a-demo-on-an-ipad) and
[Android](#run-a-demo-on-an-android-device), the
[deployment job](../development/mobile-support-plan.md#deploy-to-a-selected-device)
and the Editor's **Play → Play on Device...** / **Deploy Current View to Device**
actions ([#3613](https://github.com/The-Ludus-Project/Ludus/issues/3613),
[#3615](https://github.com/The-Ludus-Project/Ludus/issues/3615)) are
implemented. The offline journey is not yet verified on a physical iPad, and
nothing has run on a physical Android device yet.

A rendering developer has a World framed in the Mac Editor and
wants to walk into a meeting with just an iPad. In the Play menu, choose
**Play on Device...**, select the connected iPad, choose the built
`ludus_device_player.app` and local `.mobileprovision` development profile, and
check the World, camera, graph, mode, parameters and revision shown in the
summary. After setup, **Play → Deploy Current View to Device** repeats the
deployment in one action. Wait for **Ready to unplug**. The app opens at
that view, accepts touch navigation and offers **Reset View**. Disconnect
the cable, close the Editor and reopen the app from the Home Screen offline.
The iPad renders each frame with its own GPU. For an Android device, choose
the device and the built player APK. There is no profile to choose.

This action takes the **current viewport** as its starting point. Ordinary
[project Play](#set-up-play-for-a-project) uses the Starting World, a player
spawn and Engine Raster. [Release](#hand-the-app-to-someone) packages a saved
start for distribution. A device demo needs neither a spawn nor a change to
either workflow. Leave `ludus.start.json`, authored files and undo history
alone. Keep device selection and signing choices local to the developer.

The proposed [Virtual Camera](virtual-camera.md#device-rendering) uses this
snapshot for offline tracked navigation. Its host-rendered viewfinder can
show live edits without deploying a package.

### What travels with the demo

Freeze one immutable revision when the author starts the job. Show its identity
throughout preparation, installation and launch. Later edits belong to the
next run. The Editor and CLI share one job. For reproducibility the CLI takes
an explicit snapshot and target, with no dependency on open Editor windows.

| Owner | Contract |
| --- | --- |
| World viewport | Capture the applied World, including unsaved applied edits, resolved asset revisions, lights, environment and initial time. Record the camera pose, lens, projection and aspect policy. Preserve framing at launch by fitting the captured aspect inside the drawable. Map touch through that same rectangle. Exclude editor overlays. |
| Render graph authoring | Identify the graph generation actually presented with that World, its mode or configuration, exposed settings, shader sources and transitive imports by revision. Retain those inputs for the cook. A draft or a newer file on disk cannot stand in for a running program. |
| Preparation | Reuse [World preparation](#prepare-a-first-person-world-snapshot) for extraction and dependency checks. Give the demo its own camera start and graph binding. The current first-person preparation path requires a spawn and Engine Raster. Keep its existing readers compatible. |
| Offline tools | Use the [graph and shader build](render-graph-authoring.md#deterministic-shader-and-graph-build) for the target GPU profile. Stage the lowered graph, pipeline recipes, target shader artifacts and reachable cooked assets with the player. Compile for iPadOS even when the host also uses Metal. |
| Mobile player | Validate the package, load the World and instantiate the graph through Renderer and RHI. Allocate fresh device resources and temporal history. Own the camera, frame loop, touch and presentation through the [mobile lifecycle](mobile-application-lifecycle.md) and [touch contract](touch-input.md). |

In a project with [World graph bindings](render-graph-authoring.md#world-and-scene-graph-bindings),
the demo's root and configuration must be allowed for the World. The demo
records the binding revision. A binding saved during preparation makes it stale.

If a World edit is still preparing or a graph build failed while the viewport
retained its previous image, show the mismatch in the device panel. Wait for
a matching ready frame or offer **Build & Preview** and **Cancel**. Require
the author to resolve unapplied edits before starting. Never combine new
source with old shader artifacts. Keep the last drawable desktop view during
preparation and on failure.

A versioned manifest binds the World and camera, graph inputs, selected
output, settings, target profile, required capabilities, player and tool
versions, and sizes and digests of every payload. Derive the demo identity
from that manifest. Check schema versions, bounded sizes, dependencies and
hashes before publishing the staged package and again on device before use.
The player needs no project directory, compiler, desktop cache or network.
Use a signed development app containing the full package for the first
delivery. Rebuild and redeploy to change the algorithm.

Start with one project-owned raster graph whose shader visibly differs from
the engine default. Check the requested passes, formats, resource limits and
features against the target before install and the actual adapter at launch.
If a pass cannot run, identify the pass and missing capability and link to
its source. Offer a compatible mode for explicit selection or a different
device. Never silently change modes, substitute a renderer, drop a required
World component or display a saved image. Ray tracing and other techniques
need their own evidence before admission.

### From connected launch to offline use

1. **Select and check.** List reachable devices and their readiness using
   the mobile probes. Recheck the chosen identity before install. Never pick
   a different connected device on disconnect. Check the SDK, shader tools,
   pairing and development signing without mutating the project. Link failed
   checks to setup or the specific action needed on the device.
2. **Prepare and install.** Run the cook off the UI thread. Use a dedicated
   demo bundle ID and sign a staged app for development. Keep signing
   material out of the package inputs and logs. The Apple adapter uses
   Xcode device tools. The Android adapter uses a development APK and ADB.
   Keep the last verified build available for reinstall.
3. **Launch and verify.** Report install, process launch and first presentation
   separately. Correlate the player's first presented frame with this launch
   and manifest identity. A stale log, successful install or running process
   cannot establish readiness. Surface the failing stage and repair in the
   device panel. Show a local diagnostic if the player cannot start offline.
4. **Disconnect.** After verification, the player has no dependency on a
   debugger or host session. Closing the Editor leaves the app installed.
   Restart restores the captured view. Rotation and resume recreate the
   drawable as needed. Show development signing validity and when the author
   must reconnect to sign and install again.

Cancellation before install discards staging. After installation starts,
a lost connection or timeout can leave the installed revision unknown.
Report that uncertainty, recheck on reconnect and offer **Retry** or
**Reinstall Previous Demo** with valid signing. Never uninstall automatically
or promise rollback after the operating system has replaced the app.

Both transports are implemented by the shared
[deployment job](../development/mobile-support-plan.md#deploy-to-a-selected-device):
explicit selection, development signing, install, launch and first-frame
correlation, with **Reinstall Previous Demo** as `mobile-deploy reinstall`.
The selected device decides the platform: its player, its package target and its
signing. The window keeps the player chosen for each platform.
The Editor's non-modal **Play on Device** window (`Play → Play on Device...`,
and one-action repeat via `Play → Deploy Current View to Device`) runs these
same jobs off the GUI thread, keeps device and signing settings in local
`QSettings` (`playOnDevice/`), shows **Build & Preview** when the viewport
holds a stale or failed graph frame, cancels cleanly via `SIGTERM`, and offers
**Reinstall Previous Demo** after a failed or uncertain install. Development
signing expires on Apple's schedule; reconnect the iPad to re-sign and update.
The desktop viewport, `ludus.start.json`, authored files and undo history are
left untouched on every outcome.

### Prepare a device demo package

The shared preparation job from
[#3610](https://github.com/The-Ludus-Project/Ludus/issues/3610) cooks the
demo without a device. The Editor freezes its inputs into a request
directory and builds the same command line as the CLI. The Editor action in
[#3613](https://github.com/The-Ludus-Project/Ludus/issues/3613) runs it.
From a checkout with prepared tools, on a Mac with Xcode and its iOS
platform (an [Android demo](#run-a-demo-on-an-android-device) needs neither):

```sh
./scripts/ludus device prepare /path/to/project /path/to/demo \
    --world authoring/room.world.json --camera camera.json \
    --graph renderer/main.lushader.json --configuration Default \
    --target ipados-metal --editor /path/to/ludus_editor
./scripts/ludus device verify /path/to/demo
```

`camera.json` holds the view as `{"eye": [x, y, z], "target": [x, y, z],
"up": [x, y, z], "fov": radians, "width": pixels, "height": pixels}`. The
width and height are the captured drawable. The device fits that aspect
inside its own drawable. Without `--helper` and `--compiler`, the job uses
the shader tools of the project's selected SDK, as **Build & Preview**
does. The Editor adds two inputs. `--applied-world` is the frozen World
document with its applied but unsaved edits. `--presented-generation` is
the graph generation in the viewport.

The job runs these steps and changes no project file. It leaves the Starting
World, `ludus.start.json` and Release settings alone.

1. `ludus_editor --capture-device-world` extracts the applied World and runs
   SceneCook, as the cooked scene export does, with the captured camera as its
   start view. It needs no First Person Player and selects no renderer. A World
   of authored entities alone is accepted.
2. The RG1 build compiles the saved graph sources for the `metal` profile, or
   for `spirv` with `--target android-vulkan`.
   The RG3 cook lowers the selected configuration. Graph settings are
   manifest values, so a changed setting rebuilds the affected stages.
3. The job admits only operations the target can run. Each Metal stage is
   compiled with `xcrun -sdk iphoneos metal -std=ios-metal2.3
   -mios-version-min=17.0` and `metallib`. The flags match the language
   version of the Metal RHI. An Android stage is the SPIR-V that `spirv-val`
   accepted for Vulkan 1.1.
4. The job verifies the staged package, publishes it and updates the pointer.

| Package file | Contents |
| --- | --- |
| `demo.json` | Format `LudusDeviceDemo` version 1: target, World path and document digests (applied and saved), camera, graph manifest, root graph, configuration, generation, settings, passes, source digests, shader entries with MSL and library digests, tool identities and every payload with its size and SHA-256 |
| `world/scene.luscn` | The cooked World seen from the captured camera |
| `graph/runtime.lurgrt` | The RG3 runtime generation of the configuration |
| `shaders/<key>.metallib` | iPadOS Metal library of each distinct stage (`ipados-metal`) |
| `shaders/<key>.spv` | SPIR-V module of each distinct stage (`android-vulkan`) |

The demo identity is the SHA-256 of `demo.json`. The output directory holds
`generations/<identity>/` and `current.json`, which is written last. It names
the current generation and the previous good one. Older generations are
removed after publication. The job reuses the graph build cache in
`graph-build/`. A copied or renamed generation stays valid on its own:
`device verify` checks the manifest, the full file inventory and every
digest without project files, caches or tools.

The job rejects these inputs and keeps the published generation:

- An unsupported operation is rejected with its node and repair. Both
  targets admit raster vertex and fragment stages only. Ray tracing, compute
  and Upscale passes need their own device evidence. A manifest without the
  target's profile (`metal` or `spirv`) is also rejected, and the message names
  the profile to add. The job never substitutes Engine Raster or
  another graph.
- A configuration must export a color texture, as the World viewport also
  requires. One that ends in a Present node is rejected.
- Saved graph sources that differ from `--presented-generation` are stale.
  So are sources that change during the build, and a saved World that changes
  during preparation without `--applied-world`.
- A missing World, manifest, include or asset, or a corrupt camera, manifest or
  capture, fails with the source to repair.
- Cancellation discards the staging directory. A directory left by a killed
  job is removed on the next run.

The package does not yet record pixel formats, resource budgets or device
features beyond the stage kinds. The [player](#run-a-demo-on-an-ipad) finds
out from the adapter at launch. A demo's graph package may hold at most 256
source files, the limit of the player's manifest reader. `scripts/python/test_render_graph_device_package.py`
covers these rules. With `LUDUS_DEVICE_EDITOR`, `LUDUS_RG1_HELPER` and
`LUDUS_RG1_SLANG` set, it also prepares the First-Play fixture World with real
tools: for iPadOS on a Mac, and for Android on Linux, where it also needs
`LUDUS_RG1_SPIRV_VAL`.

### Run a demo on an iPad

`apps/device_player` is a UIKit app that draws one package with the package's
own graph, the [Renderer](renderer-systems.md) and the Metal RHI. It contains
no Editor code, compiler or project path and uses no network. It shares the
[lifecycle session](mobile-application-lifecycle.md) and
[touch contract](touch-input.md) with the mobile fixture.

Build the player once per engine version, then deploy each prepared demo:

```sh
./scripts/bootstrap-luslc
cmake --preset ios-device-player-development
cmake --build --preset ios-device-player-development --target ludus_device_player
./scripts/mobile-deploy deploy \
    out/build/ios-device-player-development/apps/device_player/ludus_device_player.app \
    --demo /path/to/demo --device ipad-80703dd4 --profile "$profile"
```

`--demo` takes the output directory of `ludus device prepare`, or one of its
generations. The job verifies the package, copies it into a staged app, stamps
the demo identity into `Info.plist` and signs the copy. It passes only after
the iPad reports the first frame of this launch with this demo identity.

**What the player checks.** Before it creates a GPU device, the player reads the
package on a worker thread. It checks in this order: the format version; the
demo identity stamped into the app; the target, iPadOS version and pass kinds;
the complete file list; the camera; the size and digest of every file; that the
graph has the generation and interface that the manifest names; and that every
Metal stage has the library compiled from that stage's source. It then
prepares the graph for the actual adapter. The graph must use the default World
interface, because the player supplies the same World inputs as Engine Raster.
A graph with its own per-object values or World inputs is refused.

Any failure appears on the iPad as a sentence with the step that repairs it.
The player draws nothing in that case. It never selects another graph or
mode. `mobile-deploy` prints the same sentence.

| Reported status | Meaning |
| --- | --- |
| `missing` | The app holds no demo, or its manifest cannot be read. |
| `malformed` | The manifest, World or graph breaks its format. |
| `unsupported-version` | The demo and the player come from different Ludus versions. |
| `unsupported-target` | The demo was prepared for another platform or a newer iPadOS. |
| `unsupported-operation` | A pass is not a raster pass. The message names its node. |
| `damaged` | A file is missing, added, altered or a link. |
| `mismatched` | The app, manifest, World, graph or shaders belong to different demos. |
| `capacity-exceeded`, `out-of-memory` | The demo exceeds the player's limits or this iPad's memory. |
| `graphics-failed` | The adapter refused the graph, or its GPU work failed. **Try Again** opens the demo again. |

**View and navigation.** The demo opens at the captured view. The captured
aspect fits inside the screen with black bars, in every orientation.

| Gesture | Effect |
| --- | --- |
| One finger | Orbits the captured target. The view stops short of straight up and down. |
| Two fingers | Moves the view with the fingers. |
| Pinch | Moves toward or away from the target. |
| **Reset View** | Returns to the captured view exactly. The button appears once the view moves. |

A touch that starts in a black bar does nothing. Adding or lifting a finger
continues from the current view without a jump.

**Rotation, background and recovery.** A new drawable size keeps the view and
draws the graph again at the new size. When the app leaves the foreground, the
player stops input, waits for its last frame and submits nothing until it is
active again. If the adapter stops, **Try Again** creates a new device from the
package already in memory. Closing and opening the app restores the captured
view.

**Current limits.** The player draws raster graphs of a still World: no
animation, physics, time of day or gameplay. The package carries the cooked
geometry, materials and lights. It does not carry a resolved Atmosphere,
fluid surfaces, weather or baked lighting, so a demo of a World that uses them
looks different from the viewport.

To check the app's layout, touch and lifecycle without an iPad, build the
`ios-simulator-device-player-development` preset, copy one package generation
into the app as `demo/` and install it in the iOS Simulator. The Simulator
cannot load iPadOS shader libraries, so that build compiles the package's
shader source instead. It is no evidence of a physical iPad.

### Run a demo on an Android device

The same player runs on a 64-bit Arm device with Android 10 or later. It draws
with the Vulkan RHI in a GameActivity app. The package checks, statuses,
gestures, **Reset View**, **Try Again** and [limits](#run-a-demo-on-an-ipad) are
those of the iPad player.

**Prepare once.** Turn on **USB debugging** in the device's Developer options,
connect it and allow this computer. On a Galaxy, turn off **Auto Blocker** first,
which blocks USB debugging. Install the pinned Android tools with
`./init.sh --cli --android-only` on macOS or Linux
([details](../development/mobile-support-plan.md#prepare-the-android-tools)), then
build the player with the pinned Gradle and JDK:

```sh
./scripts/shader-probe bootstrap
./scripts/bootstrap-luslc
./scripts/bootstrap-vulkan-headers
cmake --preset android-device-player-development
cmake --build --preset android-device-player-development --target ludus_device_player
gradle -p apps/device_player/android assembleDebug
```

**Prepare and deploy a demo.** The graph's build manifest must list `spirv` in
its `profiles`. Keep `metal` beside it to use the same graph on both platforms.

```sh
./scripts/ludus device prepare /path/to/project /path/to/demo \
    --world authoring/room.world.json --camera camera.json \
    --graph renderer/main.lushader.json --target android-vulkan \
    --editor /path/to/ludus_editor
./scripts/mobile-deploy devices
./scripts/mobile-deploy deploy \
    apps/device_player/android/build/outputs/apk/debug/ludus-device-player-debug.apk \
    --demo /path/to/demo --device android-3f9a01c7
```

Preparation validates every stage with `spirv-val`. On Linux, shader setup
prepares it. On a Mac, the job uses the one in the Android NDK. Pass
`--validator` for another copy.

The deployment job adds the demo to a copy of the APK, aligns it for 16 KiB
pages and signs it with your Android debug key. Gradle created that key in
`~/.android/debug.keystore`, or under `$XDG_CONFIG_HOME/.android` when that is
set. The built APK stays as it was. To use another key, pass `--keystore` and
`--key-alias` and set `LUDUS_ANDROID_KEYSTORE_PASSWORD`.

**What the device needs.** The job reads the device before it signs anything and
names what is missing. Updating the system software is the usual repair, because
it carries the graphics driver.

| Requirement | Reason |
| --- | --- |
| Android 10, arm64-v8a | The player's minimum system and its only processor type |
| Vulkan 1.1 | The Vulkan RHI's minimum |
| `VK_EXT_swapchain_maintenance1` | The RHI uses it to release presentation resources safely |

**Problems and repairs.** The job never uninstalls an app and never picks a
device, even when only one is connected.

| Problem | Report and repair |
| --- | --- |
| Device not authorized | It is listed as not ready. Unlock it and allow USB debugging. |
| Several devices | The job names their handles. Pass one with `--device`. |
| A pass the target cannot run | `device prepare` names the node. The last demo stays current. |
| Cable removed during install | The installed app is reported as unknown. Reconnect, then deploy again or `reinstall`. |
| The installed app has another signature | The device refuses the update and keeps that app. Sign with its key, or build the player with another ID: `gradle -p apps/device_player/android assembleDebug -PplayerApplicationId=org.example.player`. Both apps then stay installed. |

**Rotation and Activity recreation.** The demo stays fitted and the view is kept
when the device turns. Touches are mapped through the same fitted rectangle. If
Android recreates the Activity while the process lives, the player continues at
the same view with a new surface. After Android ends the process, the demo opens
at the captured view. The player does not pre-rotate its frames, so the system
compositor turns them on a rotated display. That costs some power and is no error.

A report names the model, system build, GPU and Vulkan driver of the device.
Use them for the [GPU coverage ledger](../development/gpu-coverage-ledger.md).

**What is verified.** The `ludus_device_demo_package` test prepares the Android
package of the First-Play World on Linux and draws it with lavapipe through the
player's own code. CI builds the APK,
checks its libraries and runs the real `aapt2`, `zipalign` and `apksigner` steps.
Scripted devices cover selection, authorization, disconnects and signing
mismatches (`scripts/python/test_play_device_deploy_android.py`). No
physical Android device has run a demo yet. Frames, touch across rotation,
Activity recreation and the offline restart await the
[Galaxy run](../development/mobile-support-plan.md#take-the-demo-offline).

### Compare a demo's images

Two checks show that the device runs the author's algorithm and no other. Both
use images saved at the captured view, before any navigation. The computer draws
its reference with the player's own code and the package's shaders. The
commands show an iPad and a Mac. For Android, build
`ludus_device_frame_capture` on Linux, where it draws with Vulkan.

```sh
mkdir -p frames/ipad frames/mac
./scripts/mobile-deploy deploy "$player_app" --demo /path/to/demo \
    --device ipad-80703dd4 --profile "$profile" --save-frame frames/ipad
out/build/macos-clang-development/apps/device_player/ludus_device_frame_capture \
    /path/to/demo/generations/<identity> frames/mac 2420 1668
python3 scripts/python/device_frame_compare.py same frames/ipad frames/mac
```

Pass the drawable size that the iPad reports. Each saved image records its demo
and graph identities, so the tool refuses images of unrelated demos. It
compares the 8-bit sRGB red, green and blue channels.

| Check | Inputs | Passes when |
| --- | --- | --- |
| `same` | One demo on the iPad and on the Mac | The mean channel difference is at most 1, and at most 1% of pixels have a channel that differs by more than 8. |
| `different` | Two demos on one device, with one World, camera, size and settings and different shader code | At least 5% of pixels have a channel that differs by more than 32. |

The `same` limits allow for the rounding, interpolation and filtering of two
GPU generations. Larger differences are expected only along edges. The
`different` limit is far above that noise, so it needs a visible change of the
image. `ludus_device_frame_capture --check <package> <identity>` runs the
device's package check on the computer without a GPU.

The [mobile delivery plan](../development/mobile-support-plan.md#play-on-device-backlog)
tracks physical acceptance. Live viewport streaming, remote debugger control,
incremental updates and store publication are separate work.

## Architecture and ownership

```mermaid
flowchart LR
    Project["Project Play settings"] --> Prepare["Validate and prepare"]
    World["World and behavior revisions"] --> Prepare
    Assets["Asset catalog and renderer recipe"] --> Prepare
    Prepare --> Package["Versioned runtime content"]
    Package --> Player["Built-in player"]
    Player --> Hosted["Editor-hosted viewport"]
    Player --> Standalone["Native app window"]
    Package --> Release["Release package"]
    Release --> Standalone
    Player --> Diagnostics["Play results and source links"]
```

| Owner | Implementation contract |
| --- | --- |
| Project and World documents | Add a versioned project launch selection that identifies the World, controller, spawn and renderer by durable reference. Reuse the project descriptor's versioning and World entity keys. Update references through supported rename/move commands. Keep references repairable if a World or spawn is later removed. Store scene-specific time and behavior in the World or its referenced data. Retain current project and World formats through compatible readers or explicit migrations. |
| Preparation and content | Editor and CLI both invoke shared project tooling. Freeze the selected authoring revision and validate typed component bindings, asset and behavior closure, spawn/collision admission and renderer capability. Reuse SceneCook and the asset catalog for mesh, texture and material content. Lower supported World components to a small versioned runtime representation with source identities for diagnostics. Bind stable source IDs to newly instantiated runtime handles. Cache by exact inputs, target profile and tool identity. Prepare outputs off the UI thread and publish a complete generation only after successful validation. |
| Player and simulation | Build a Qt-free player into qualified SDK/Editor distributions, with a standalone entry point that opens the same runtime content as editor-hosted Play. Compose the existing Camera, Input, PhysicsCollision, GameplayWorld, Resources and Renderer facilities. Extract reusable movement policy where the current Explore path couples it to Qt. Keep concrete game rules in the player and its providers. Prepare collision before activation, run movement and gameplay on fixed ticks, and publish completed state for rendering. |
| Renderer and time | The player selects a qualified realtime Renderer configuration and uses the normal renderer graph inputs. Each advancing tick computes one celestial instant from the authored epoch and elapsed simulation time, plus an optional session override. Sample both bodies and the night sky from that instant, then publish matching scene lights, shadows, disks and Atmosphere data. Preserve the current distinction between direct illumination and above-atmosphere illumination. Update frame data without recooking geometry, reallocating collision or rebuilding shaders. A scrub while paused requests a new render without stepping movement or gameplay. |
| Behavior | Use the existing behavior schemas and sequence/provider boundary. Implement **Interact** as a named input action with focus and edge semantics. Resolve the reachable target to a checked entity, dispatch only to that target at a defined tick phase, queue the typed light command and commit it before publishing the tick. Validate targets during preparation and resolve current generations at runtime. A bounded copied trace records source rule, target, tick and outcome. User-written behavior and native extensions use the same command and source-mapping boundaries. |
| Hosting and editor | Use the supervised child and hosted window contracts. The player owns its device and frame producer. The editor owns presentation, forwarding and source-linked diagnostics. Prefer a native window for the first platform/input spike. Qualify pointer motion and capture on the native and hosted paths before shipping an in-viewport first-person option. A session ID, content generation and accepted frame identify callbacks. Stop waits for process and GPU lease retirement before restoring edit input. Existing GameHost code reload remains available to explicitly configured custom projects. |
| Release | Package the same player and content schema from saved project intent with the existing Release operation. Record build identity, SDK/profile, root World and dependency closure. A clean extraction runs without editor data, authoring files or development caches. Keep published platform claims limited to tested targets. |

A preparation result links a reason to the World, entity, component or asset
that can fix it. Required invalid data blocks Start. Other capabilities can be
omitted with a visible explanation and a documented fallback. A missing spawn,
a stale async completion, a failed candidate, and a process crash all preserve
the editor document. A first-launch compatibility failure leaves the chosen
setup available for correction. Reopening a project performs no build or launch.

The operator-facing lifecycle is **Edit → Preparing → Starting → Playing**,
with **Paused** and **Stopping** as explicit session states. A failed first
frame returns to Edit with the failure and the last editor image. Prepare
replacement content while the accepted session continues. For live replacement,
stage the candidate frame source separately. Send input to one
session at a time and switch only when the candidate first frame is accepted.
Qualify that transition before offering live replacement. Early slices can
apply edits on the next start after Stop. Use existing controller supervision
and generation contracts where possible.
See [GUI systems](editor-gui-systems.md#play-in-the-editor-viewport),
[transactional level loading](level-data.md#candidate-world-loading),
[gameplay tick ownership](gameplay-foundations.md#simulation-and-publication),
[celestial sampling](game-world.md#earth-celestial-transforms), and
[package verification](game-packaging-publishing.md#package-identity-and-verification).
The proposed [hosted World presentation decision](../decisions/0028-hosted-world-presentation.md)
defines how a built-in GameApi provider can draw a prepared World through
supervised Play.

## Capture the mouse on macOS

A standalone player can explicitly [capture relative pointer input](macos-platform.md#relative-pointer-input)
through its Cocoa window. An [opted-in hosted player](editor-gui-systems.md#input-focus-and-capture)
captures on a left click in the Play viewport. Shift+F1 returns focus and the
pointer to the editor. Losing focus and stopping both release capture and clear
held keys. Relative capture is currently available on macOS.

## Add looping ambience to native Play

1. In [Audio content](../examples/audio-content.md#composer-workflow), import a stereo WAV or FLAC
   up to 32 MiB. Save a version-one music definition with looping enabled and loop points inside
   the recording. Use the music, master or sfx bus.
2. In the built-in World's **Environment** tab, choose **World Ambience…**. Enter the music ID,
   set the gain multiplier from 0 to 1 and choose a fade-in from 0 to 60,000 milliseconds.
   Under **Playback scope**, leave **This World** selected to stop the cue when you leave,
   or choose **Play session** to keep it playing through [doorways](#connect-prepared-worlds-through-a-doorway).
   Clear the ID to remove the binding. Confirm the edit and save the World. Undo restores the previous binding.
3. Start **Play**. The macOS Raster player starts one stream after the first presented frame.
   In the viewport it also waits for the Editor to show that frame. The audio device clock drives
   the fade and loop independently of the sky clock. Stop closes the session, including a pending
   load. Restart opens a new stream from the beginning. A silent World opens no audio device.

![World Ambience with music/room at half gain, a 120 ms fade and Play session selected](../assets/editor/session-ambience.png)

A session loop keeps its playback position and gain through a round trip. The first session
loop takes precedence over later Worlds’ loop settings, including silence. Its fade runs once,
even when a destination opens during loading. Spatial zones still change with the World.
A destination zone using the session cue stays silent to avoid doubling the sound.
A refused doorway leaves the current World and its audio playing. Stop retires the loop.
To hear the destination’s own loop on arrival, choose **This World** for the outgoing loop.

The World stores one optional top-level member, for example
`"ambience": {"cue":"music/room","gain":0.5,"fadeMilliseconds":250,"scope":"session"}`.
Omitting `scope` keeps the original per-World behavior.
The music definition owns the source, loop region and base gain. Preparation reports missing
or incompatible content before replacing the snapshot. Restore the named source or change the
music ID and retry. If the device fails, the World remains playable. Check **Output**, select
a working stereo device and restart Play.

Version 12 snapshots carry the binding and an audio revision. The preparation command writes
an adjacent `ambience-<revision>` directory with a two-entry catalog, music definition and encoded
source. Keep that directory beside the snapshot when copying it to the standalone player.
World Release includes it under app resources. The player streams from that copy, so it can
run without the original project. Older snapshots and Worlds without a binding stay silent.
Version 14 snapshots add [ambience zones](world-building.md#spatial-ambience-zones-wb10-implemented),
which play different cues in different places beside this loop.
Version 15 records session scope and allows `ambienceZones` to be null. Use a matching
player for these snapshots. Existing World loops retain their earlier snapshot versions.

To check playback on a Mac, use a disposable project with an empty content directory.
Generate the original two-second stereo tone with
`python3 examples/audio-content/generate_fixtures.py /path/to/project-copy/content`.
Copy `tests/fixtures/first_play/first-play.world.json` into that project, set **World Ambience**
to `music/theme`, gain 0.25 and fade 200 ms, save and reopen it. Run the
[Play start-up test](#measure-play-start-up) with the World path, spawn `entrance`,
`LUDUS_PLAY_TIMING_RUNS=2` and `LUDUS_PLAY_AMBIENCE_CUE=music/theme`. The test checks for
one start after readiness in each Play and the standalone player. Listen for the tone to
continue past two seconds and stop between runs. The player test executable
`ludus_player_ambience_tests '[.device]'` checks both output meters on a real device.

For the two-World case, run `ludus_editor_tests '[.session-ambience-route]'` on a Mac
with a Metal desktop and stereo output. It saves and reopens the dialog selection, prepares
both rooms and runs the same route in the Editor Play viewport and standalone. It checks
the device cursor, one start and fade, both channels and a missing destination.
`ludus_player_ambience_tests '[ambience]'` also compares offline samples against an
uninterrupted loop through both handoffs and a new session.

## Prepare a first-person World snapshot

The native Editor can prepare a saved built-in World without opening a window or creating
a GPU device. From the directory containing the Editor executable, run the following command.
Use a trusted local project and an existing output directory.

```sh
./ludus_editor --prepare-world /path/to/project assets/sponza.world.json raster /path/to/output/walk.luplay
```

The World needs a First Person Player with a Transform. Each player entity contributes a
spawn. Static Collider opts a visible mesh instance into collision. Preparation resolves
the applied scene placement, authored lights and Atmosphere through the same extraction
as the viewport. An invalid Atmosphere link or unresolved material blocks publication.
The runtime profile selects engine Raster. The command prints component limitations and
import approximations and records them under `warnings` in the manifest. A project-owned game schema requires its own adapter.

The authoring entry point `PreparePlayableWorld` also accepts a frozen copy of an applied
`WorldDocument`, including unsaved edits. SceneCook resolves the selected catalog revision,
checks the cooked dependency closure and verifies the recorded local source inputs before
publication. Restore or reimport an input if it moved or changed. Preparation consumes
existing artifacts. A failed or cancelled candidate leaves the previous output usable.

A version-2 `.luplay` file starts with a compact UTF-8 JSON manifest terminated by LF.
The remaining bytes are the composed LUSCN payload, identified by `sceneSha256`.
Version 9 sets `sceneBytes` to delimit that payload and appends the optional
cooked lighting section. Its manifest hash covers the saved World hash,
cooked scene hash, resolved resource revisions and runtime bindings. Its
section hash covers the pixels and source IDs. The player verifies the scene
independently and falls back to realtime lighting when the optional section
is absent, damaged, belongs to another revision, or conflicts with animated
bake participants. Versions 2 through 8 continue to load with realtime
lighting. Version 10 adds the Earth observer and animated light bindings for
the day–night cycle. It uses the version 9 payload boundary when cooked lighting
is present. Version 11 adds World switch bindings and can carry the day–night
cycle and cooked lighting in the same snapshot. Earth lights that animate in
Play and lights targeted by a switch cannot participate in that bake.
The manifest carries the applied World's digest, stable entity keys, spawn eye positions
in metres, orientation quaternions (x, y, z, w), speeds in metres per second, light and
Atmosphere inputs, the World's [cooked climate](../modules/gameplay/weather.md#author-a-world-climate)
(`climate`: `null`, or LUWTH `bytes` as lowercase hex with their `sha256`), and the logical
asset IDs with their exact artifact keys. World identity
uses the v2 document UUID, the v1 imported level UUID, or the project-relative path for a
v1 World without a level. Object bindings follow the decoded LUSCN object order.
`DecodePlayableSnapshot` reads the file in memory without Qt, an asset catalog, or raw sources.
It belongs to the `Ludus::GameplayPlayableWorld` engine module
(`<ludus/gameplay/playable_world/playable_snapshot.h>`), which the first-person player, the
Editor's preparation tests and hosted Play share.
It replaces a previous runtime snapshot only after validating the new candidate. It separates an
unsupported renderer from an unreadable file: when the manifest is well-formed but its `renderer`
is a renderer the player cannot draw (the player draws only `raster`), the decoder reports the
rejected renderer by name so the player can tell the author to select Raster in the Editor and
prepare the World again, rather than emitting the generic "Cannot read the cooked World" message.

### Voxel grids

A World with a colliding [Voxel Grid](voxel-worlds.md#collide-in-play) is written as
version 16. It has every member of version 15, with `null` for those the World does
not use, and adds `voxelGrids`. `sceneBytes` always gives the size of the LUSCN
payload. The cooked LUVOX assets follow it, one after another, up to the end of the
file. Each record names one grid:

| Member | Value |
| --- | --- |
| `entity` | Stable key of the Voxel Grid entity |
| `objectToWorld` | Twelve numbers: the three basis columns, then the translation in metres |
| `bytes`, `sha256` | Size and digest of the grid's LUVOX asset |
| `palette` | The palette index drawn by each of the entity's scene objects, in object order |

The entity's scene objects have `staticCollider: false`, because the cells collide
instead. A snapshot holds at most 16 grids and 128 MiB of cells, and no cooked
lighting. Without a colliding grid, the snapshot keeps its earlier version.

The redistributable acceptance fixture uses SceneCook's CC0 `gltf/maps` source. It checks a
moved instance, mapped material textures, lighting, spawn identity and collider membership
through the runtime decoder. The installed-SDK game and relocated Release qualification
use the separate [cooked glTF acceptance issue](https://github.com/The-Ludus-Project/Ludus/issues/1399).

## Play a prepared World through GameHost

GameHost can draw a prepared World itself, without the first-person player, under
[ADR 0028](../decisions/0028-hosted-world-presentation.md). Pass the snapshot with
`--prepared-world` and load the built-in provider module as the gameplay module:

```sh
./ludus_game_host --module /path/to/ludus_world_provider.dylib \
    --prepared-world /path/to/output/walk.luplay --authored-document /path/to/provider.json
```

The provider document names the snapshot and the spawn entity:
`{"preparedWorld": "/path/to/output/walk.luplay", "spawn": "<spawn entity>"}`. Left and Right
turn and Space walks forward at the spawn's speed. The provider is Qt-free and links no Editor
code.

GameHost decodes the snapshot before the module's `Create`. It rejects an unreadable file or one
prepared for another renderer with `BadArguments`. Each frame, the provider extracts a RenderFrame
snapshot through GameApi 1.2's `ExtractRenderFrame`. It names the prepared scene, meshes and
materials by the logical keys of `<ludus/gameplay/playable_world/playable_resource_keys.h>`.
GameHost admits the snapshot and resolves those keys against the same file. It leases that
content generation until the snapshot's slot is reclaimed, then draws through Engine Raster on
the presenter's explicit device. A rejection names its reason and, for a resource, its key and
kind. The previous image stays visible.

The first path draws on macOS Metal. Other builds return `RenderingUnavailable` for a windowed
World session. A headless session admits each snapshot and then discards it without acquiring
graphics resources. The Editor's in-viewport Play still launches the first-person player. Hosted
frame identity and presentation acknowledgement are tracked in the
[ADR's implementation status](../decisions/0028-hosted-world-presentation.md#implementation-status).
`ludus_game_host_world_tests` checks the catalog, admission, the provider, a headless session,
and the drawn wall colour of two fixture Worlds.

## Start a first-person project

Choose **New Project**, enter a name and location, and set **Template** to
**First Person**. The project opens with its room in World. Choose **Play**. The
player starts at **Player Spawn** with these controls:

| Input | Action |
| --- | --- |
| Click the view, or Enter | Capture the pointer |
| Mouse | Look |
| W, A, S, D | Walk |
| Space | Jump |
| E | Use the yellow switch within reach |
| Escape, or Shift+F1 | Release the pointer |

The project's `FIRST_PERSON.md` repeats this table. The green marker at the far
end is the destination and is visible from the spawn. An orange block beside the
route is a practice jump. It is optional, and a missed jump leaves the player on
the same floor. An orange barrier then crosses the whole room, so the route needs
the same jump once. The yellow switch on the marker turns the lamp on.

A Sun and a clear **Atmosphere** light the room, so surfaces in shadow stay
readable. The **Sky** entity sits one metre below the floor because its height is
the sky's ground: a surface below that ground receives no Sun. Keep it below your
lowest floor when you extend the room.

Move or turn **Player Spawn** in World to change where Play and an exported game
start. Each project owns its copy of the World, so an edit never reaches another
project made from the template. The room uses the native **On Interact** rule and
built-in meshes. It needs no script, imported asset or Behavior provider, and it
packages with **macos-world-release** on macOS.

The same template is available from the command line:

```sh
ludus project create ./MyRoom --name "My Room" --template first-person --engine 0.1.0
```

## Set up Play for a project

In a project without a custom Live Play game (no `ludus.play.json`), the toolbar
**Play** action (**Play → Play**, **F6**) plays the project's **Starting World**
with the built-in first-person player on macOS. A project with a custom game
keeps **Live Play** on the same action.

The first Play opens **Set Up Play**. It reads saved Worlds and never edits one.

- **Starting World** starts as the open World. **Choose World...** picks another
  saved `.world.json` file inside the project.
- **How the player moves** is **First Person**, the only controller so far.
- **Player Spawn** lists the World's First Person Players. A sole spawn is
  chosen for you; the saved spawn or the selected entity comes first when the
  World has several. **Show in World** opens the World and selects the spawn
  while the dialog stays open.
- **Renderer** is **Engine Raster** unless the project has `ludus.rendering.json`.
  Then each World plays with its
  [bound graph](#play-a-world-with-its-bound-render-graph). The graph open
  for editing is unchanged.
  When the World has components the built-in Raster player does not draw or
  use, a note under the Renderer names them, such as **Engine Raster plays
  sponza without GI Probe Volume on GI Probe Volume**. The game leaves them out;
  the World keeps them. The note does not block the setup. Preparation lists
  every such component in **Output**.

When the choices cannot start the game, the dialog says why and how to fix it.
A World without a First Person Player offers **Place Player Spawn**. It opens the
World and adds a player at the World's start view as an undoable edit. Move it
where the game should start, save the World and choose **Play** again. A World
with a project schema, a file outside the project or a missing file is refused
with the reason.

**Set Up & Play** writes the choices to `ludus.start.json` beside
`ludus.project.json`. Commit this file with the project. Later, **Play** opens the
Starting World if another World is open, asking about that World's unsaved
changes first. If the Starting World has unsaved changes, **Save and Play** saves
it first; **Cancel** starts nothing. An imported World can still be checking its
scene assets after an edit; **Save and Play** waits for that check and the save,
then starts the game. If the World cannot be saved, Play does not start and the
status bar says so. The game then starts from the saved spawn
in the place the **Play mode** box chooses. If the saved World or spawn no longer
exists, **Set Up Play** opens again with the reason above the choices.

If `ludus.start.json` asks for a renderer the built-in player cannot draw,
**Set Up Play** keeps the saved World and spawn and names that renderer in the
Renderer row. The row offers **Use Raster for Play**, and the choices cannot be
saved until you choose it. **Set Up & Play** then saves the same start with
`raster`. The project's render graph and Worlds are not changed.

Before preparing the World, Play checks that the player can stand at the spawn.
It uses the player's own collision box and walkable-slope rule against the
**Static Collider** surfaces the World viewport shows. The check runs in the
background while the Play notice reads **Play: checking that the player can stand
at** the spawn; a large World such as Sponza takes a few seconds to prepare its
colliders. Choosing Play again, **Cancel** or editing the World meanwhile
discards the result.
When the player would start
inside a surface or has nothing to stand on, **Player Spawn Needs a Repair** says
why and offers the repairs it found:

- **Move Spawn** moves the First Person Player to the nearest clear place standing
  on a floor, up to 3 m away and 2 m higher. The message names the distance and
  the new position.
- **Make Solid** adds **Static Collider** to the visible surface straight below
  the spawn, when that surface has none. No other mesh changes.
- **Show in World** selects the spawn so you can move it yourself.

Each repair is one World edit that **Undo** reverts. Play starts nothing and
writes no file until you save the World and choose **Play** again. The check
runs when the World viewport is running and shows the saved colliders; otherwise
preparation still refuses a blocked spawn and **Output** names the repair.

**Play → Play Settings...** changes the saved start without playing. **Play →
Play From Selected Spawn** plays the open saved World from its selected First
Person Player once and leaves the saved start unchanged.

```json
{
  "version": 1,
  "world": "assets/sponza.world.json",
  "controller": "firstPerson",
  "spawn": "2911fff3-b0ce-4bc9-8198-7ad63787bb9a",
  "renderer": "raster"
}
```

`world` is a project-relative path with `/` separators that ends in
`.world.json` and has no `.` or `..` segment. `spawn` is the First Person
Player's entity key, up to 128 bytes. `controller` and `renderer` accept only
the values shown; another renderer name of up to 128 bytes opens Set Up Play
with **Use Raster for Play**. The file is at most 16 KiB. The editor rejects unknown fields
and other versions and names the field to repair. A separate file keeps the
`ludus.project.json` contract unchanged for tools that reject unknown descriptor
fields.

Current limits: the spawn check does not yet preview the player's collision box
in the viewport. Play starts saved Worlds only, and the setup choices
are not yet on a **Project Settings → Play** page.

## Play a World with its bound render graph

A project with `ludus.rendering.json` plays each World with the graph its
[binding](render-graph-authoring.md#world-and-scene-graph-bindings) selects.
Play, **Play This World**, doorway transitions and World Release use the
saved bindings, never the graph open for editing or the `renderer` field of
`ludus.start.json`. A project without `ludus.rendering.json` plays every World
with Engine Raster, as before.

**Supported profile.** The macOS first-person player draws with Metal. It
admits a cooked graph whose CPU interface is Engine Raster's: one `RendererStatic`
scene draw, its camera and an exported color target, as in the engine's
[default graph](../development/render-graph-authoring.md#start-customizing-the-renderer)
and its edited copies. A graph with another interface, a graph without the
`metal` profile and every other platform are reported before launch as
unavailable. Nothing substitutes Engine Raster for them.

1. Bind graphs to Worlds in **World → Render Graphs** or **Project Settings →
   Render graph bindings**, and save Project Settings.
2. Choose **Play** or **Play This World**. **Output** names the World's choice,
   for example `title.world.json plays with menu#Night (target binding)`.
   Engine Raster needs no shader tools. Another choice is cooked alone into
   `out/play/bound-graphs` with the project's shader tools, reusing each root's
   graph build. The player then admits the choice against the cooked table
   without opening a window.
3. When the choice cannot play, **Render Graph Unavailable** names the World,
   the graph and the reason. **Open Render Graph Bindings** opens the World's
   binding for repair. **Play Once with Engine Raster** appears only when the
   World allows Engine Raster; it plays this run only and leaves the binding
   unchanged. **Cancel** is the default.

While the game runs, each doorway admits the destination World's default
from the same table. The destination's renderer, extraction, camera and
history are prepared together and presented at a frame boundary only after
their first frame succeeds. A destination that fails, including a graph that
belongs to another World, keeps the current World, its image and its input,
and logs the reason. Its GPU resources are retired after their work completes.
Every entry into a World starts fresh history, even when both Worlds share a
root.

A graph with render scripts also starts its scripts at each entry. See
[Run render scripts in a player](../development/render-graph-authoring.md#run-render-scripts-in-a-player)
for what ships, the `[render-logic:Status]` messages and the limits.

**Release.** For `macos-world-release`, the selected macOS Release SDK must list
`PlayableWorldBoundGraphs` when the Starting World's default is not Engine
Raster. Release cooks that one choice for `metal` into
`Ludus World.app/Contents/Resources/bound-graphs`. `build-info.json` records
the graph, configuration, binding revision and table identity, and package
verification admits exactly that choice from the moved archive. A Starting
World that defaults to Engine Raster ships no table. A graph with required
Luau scripts also needs an SDK that lists `PlayableWorldRenderLogic`.
Development scripts are removed.

The Release SDK supplies the player, Luau tools, graph helpers and renderer
recipes even when the project opens with Development. For a bound graph,
prepare the host shader tools for `macos-clang-release` with
`ludus project repair . --profile macos-clang-release --sdk /path/to/release-sdk --tools /path/to/Ludus --no-web`.
Release reads the compiler and any required translator or validator from that
profile's local preset. Packaging never needs to resolve the Development SDK.

Compare the Release SDK identity in `build-info.json` with the SHA-256
digests under `world.graph.tools`. These identify the SDK input stamp,
original player executable, installed helper set,
graph stage helper, renderer recipe manifest when installed, Slang compiler
and complete toolchain. Optional entries identify SPIRV-Cross, the SPIR-V
validator and LUSL compiler. No host paths are needed to compare two builds.
If a selected input changes during packaging, wait for the edit or SDK
installation to finish and package again. The previous archive remains available.

**Run the player directly.** The player accepts a cooked generation from
[`cook-bindings`](../development/render-graph-authoring.md#cook-bound-graph-choices):

```sh
./ludus_first_person_player walk.luplay SPAWN_ENTITY_KEY \
  --bound-graphs out/play/bound-graphs/generations/IDENTITY \
  [--graph KEY] [--configuration ID] [--binding-revision SHA256|legacy] [--check-bound-graph]
```

The player reads the World's project path from the snapshot manifest. Without
`--graph` the World's default plays; `--graph` and `--configuration` apply to
the starting World only, and doorway destinations play their defaults.
`--binding-revision` rejects a table cooked from other saved bindings.
`--check-bound-graph` admits the starting World's choice and exits. Each
rejection starts with `[bound-graph:Status]`:

| Status | Meaning and repair |
| --- | --- |
| `Unreadable`, `Malformed`, `UnsupportedVersion`, `CapacityExceeded` | The table is missing, damaged, from another version or larger than the player reads (256 artifacts or sources per graph). Cook it again. |
| `OutOfScope` | The World is not in the table. Cook it with this World. |
| `Denied` | The graph is not allowed for this World, even if another World ships its bytes. Choose an allowed graph or bind it. |
| `Stale` | The table was cooked from other saved bindings. Play again. |
| `Damaged` | A runtime does not match its recorded size or SHA-256. Cook it again. |
| `Unavailable` | The choice has no `metal` runtime or another CPU interface. Choose another graph. |

The two-World fixture binds blue to Engine Raster and green to a quarter-exposure
copy of the default graph. It cooks the copy with the real graph build and
compares the default and explicit choices with Engine Raster. It checks the
denied, stale and corrupt requests, keeps blue when green's runtime is damaged
and recovers after repair. It runs the player from a relocated app and from a
moved World Release app.

```sh
ctest --test-dir out/build/macos-clang-debug -R ludus_first_person_world_bound_graphs --output-on-failure
```

The Metal result is recorded in the
[GPU coverage ledger](../development/gpu-coverage-ledger.md). Other backends
have no first-person player yet.

## Follow Play as it starts

From the moment you choose **Play** until the game takes input, the Play notice
under the toolbars names the stage Play has reached and offers **Cancel**. A
Play skips the stages it does not need.

| Stage | The notice reads | When |
| --- | --- | --- |
| Save | **Play: saving** the World, **then starting the saved World...** | **Save and Play** waits for an imported World's scene check and for the save. |
| Viewport | **Play: starting the** World **viewport so the game can play in it...** | Play opened the Starting World to play the game in its viewport. |
| Spawn check | **Play: checking that the player can stand at** the spawn **in** the World... | The World viewport shows the World's Static Collider surfaces. |
| Snapshot | **Play: preparing a snapshot of** the World **for the player...** | The Play job writes the private World snapshot the player reads. |
| Player | **Play: starting the first-person player...** | The Play job starts the player process. |
| First frame | **Play: waiting for the game's first frame...** | The player runs but has not shown a frame yet. |

When Engine Raster leaves components of the Starting World out of the game, a
second line on the notice names them, as Set Up Play does, until the game ends.

**Cancel** on the notice, **Play → Stop** and **Shift+F6** stop Play at every
stage. Before the Play job starts, Cancel ends the wait and launches nothing.
During the job it stops the job and its player, as **Stop** stops a running
game. Cancel writes nothing: the saved World and project files, the editor
camera and the selection stay as they were, and a World viewport that Play
paused shows the editor view again. A World save that **Save and Play** has
already begun still finishes. **Output** keeps the job's commands and the
player's messages.

When the game shows its first frame, the notice says how to control it and its
**Cancel** becomes **Stop**:

- In the viewport, click the viewport, then **WASD** moves, **Space** jumps and
  the mouse looks around. **Shift+F1** gives the pointer and keyboard back to
  the Editor.
- In its own window, click the game window, then **WASD** moves, **Space**
  jumps and **Enter** turns on mouse look. **Escape** gives the pointer back.
  The window title names these keys until an action such as **E: Pick up** is in
  reach.

**Stop** on the notice or **Shift+F6** in the Editor ends the game. For a game
in the viewport, the Editor sees the first frame arrive itself. A game in its own
window logs `World ready.` when it presents its first frame; the Play job
forwards that line to Output and reports it to the Editor as `runtime_ready`.

## Play a saved World on macOS

Add a **First Person Player** and mark the floor and walls that should block
movement with **Static Collider**. Choose **Play This World** to play from the
selected First Person Player or the World's sole spawn. With several spawns and
none selected, choose one in **Choose a Player Spawn** and click **Play**. The
choice applies to this run. If the World has unsaved edits, confirm **Save and
Play** to use them.

The Editor prepares a private runtime snapshot and starts its bundled first-person
player through the supervised launch path. The game opens in the chosen viewport
or in its own window. Both use the same Qt-free player with the engine Raster
graph, including supported material maps, analytic lights, shadows and static
Atmosphere. A project using this built-in path can launch with the Editor and
its tools alone.

The player applies its normal look limits to the starting pitch. When the
authored view points straight up or down, the spawn's right axis sets the initial
walking heading.

Use **WASD** to walk and **Space** to jump. In a separate window, **Enter**
captures the mouse and **Escape** releases it. In an editor-hosted viewport,
click to capture the pointer and use **Shift+F1** to return it to the Editor.
**Stop** releases input and closes the game. If viewport hosting is unavailable,
the Editor offers **Play in a separate window**. If preparation or launch
fails, **Output** names the content or spawn to repair.

When the game exits, whether through **Stop** or a player failure, the World
viewport shows the edit view again with the same editor camera and selection.
A game in its own window pauses the viewport while it runs. The viewport
resumes afterwards, even when Play started again before it finished resuming
from the previous session. Each Play starts the saved Play start and its
spawn, including after the project is reopened.

To run a previously prepared snapshot directly, use the spawn entity key from
its manifest.

```sh
./ludus_first_person_player /path/to/walk.luplay SPAWN_ENTITY_KEY
```

If the snapshot was prepared for a renderer the player cannot draw, the player names that
renderer and asks the author to select Raster in the Editor and prepare the World again; an
otherwise unreadable snapshot asks for a fresh preparation instead.

The macOS desktop fixture exercises the native player with an authored textured
wall, a floor collider, directional shadows and static Atmosphere. It verifies
presented frames, a blocked walk, an unobstructed strafe, jump and look. It also
checks initial aim and continued input from straight-up and straight-down spawns.

```sh
python3 apps/first_person_player/tests/native_fixture.py /path/to/ludus_first_person_player
```

### Measure first-person input response

Use a macOS Metal Development player with Info logging. Run from the source
checkout with a new output directory. Keep the window visible on one display.
The scripted series opens and closes native windows. It uses the same player
and cooked snapshot directly and through the Editor Play supervisor's
already-prepared native-window stage. This excludes Editor preparation,
viewport hosting and forwarding.

```sh
tests=apps/first_person_player/tests
player=out/build/macos-clang-development/apps/first_person_player/ludus_first_person_player
python3 "$tests/test_input_response.py"
python3 "$tests/input_qualification.py" "$player" out/response --setup setup.json
python3 "$tests/input_response.py" out/response/native/walk0
```

The launcher creates the neutral `response-doorway` World. Only the explicit
`--input-trial` launch on that fixture accepts a delay. Both conditions use a 320 × 240 point
window (640 × 480 backing pixels at 2×). The player runs one
1/60 s gameplay step per frame with a 60 Hz cap, the normal camera mapping
(0.0025 rad per unit), 4 m/s walking and the same standing collision shape.
The trial disables jumping. After 30 warm-up frames the player samples
movement and relative look together, then consumes that sample either
immediately or after the chosen whole ticks. The queue never sleeps to add
latency. It records at most 1,800 frames in memory and publishes on exit.
Repeat a lost-focus, resized or interrupted run in a fresh directory.

`frames.json` uses the [runtime monotonic clock](high-resolution-time.md#runtime-timing-telemetry).
The input sample ID is its one-based source frame. A consuming row's `input`
points back to it, with zero for the empty queue. The native frame pacer
records `target_ns` and `wake_ns` before pumping events. A late wake
restarts the interval so the next queued sample gets a full tick. The
`timing` distributions separate wake lateness, wake to receipt and pose to
Present return. The last interval includes polling for Metal completion.
Both normal Play and the fixture request a 250 µs sleep between pending
polls. The actual wait can be longer. `received_ns` is game
receipt after event pumping and pointer aggregation. USB reports and the OS
callback occur earlier. `consumed_ns` precedes camera and walking integration,
`pose_ns` follows it and `present_return_ns` records successful CPU return from
the player's Present call. The first horizontal movement or aim change driven
by input lights the marker in that frame. Keep `identity.json`, the snapshot,
log and frames together. The report checks the World and trace hashes and
retains the executable hash, launch path and drawable size.

**Qualify delivery first.** The local script preloads two +100-unit horizontal
samples and a zero release at 250, 450 and 650 ms from one start. The launcher
pauses its own output handling for 800 ms after the start message in the pause
control. Its clock is separate. Compare relative intervals in the child.
Reject missing, reordered or over 25 ms late samples, or spacing off by over
25 ms. Compare frame intervals after warm-up. Require median difference at
most 2 ms, p95 difference at most 5 ms and both p95s at most 25 ms.
Inspect rejected runs in `qualification.json`. The separate
[uneven pacing investigation](https://github.com/The-Ludus-Project/Ludus/issues/1511)
covers stale samples and hitches. The walk adds one second of forward input.
It must reach the stripe without a jamb contact. Script timing and the
provisional app-side delay establish neither physical latency nor player cost.

**Check automated steering without a participant.** Use the same player
and the successful scripted series above. Include `display` and
`display_mode` in its setup. Preserve unobserved fields as such.

```sh
python3 "$tests/input_controller.py" "$player" out/response out/controller
```

The runner skips a path whose scripted timing failed and records the
reason in `controller.json`. The controller reads the previous frame's
internal pose after Present returns. Starting 250 ms into the sequence,
each tick corrects one third
of the yaw error toward zero, capped at 40 pointer units, with a 0.005 rad
deadband. In `agent-route` it also holds forward while within ±0.05 rad
and short of the near edge of the stripe at 3.9 m. It has no knowledge of
the queued inputs or trial condition. Input ends at three seconds, followed
by a half-second drain.

`controller.json` keeps the three `agent-aim` pairs and the left and right
route pairs per launch path, with alternating delay order. It scores both
tolerances on each fixed-turn trace. Inspect exclusions, corrections,
checkpoint times and missed stops. These differences describe one feedback
rule acting on internal pose. They cannot measure device delivery, displayed
latency or perceived responsiveness. Participant reports reject agent traces.

**Calibrate before collecting player outcomes.** Record a private `setup.json`
with the wired USB `device`, `connection` including any hub, observed
`report_hz`, `display`, `display_mode` including refresh, `instrument` and
`precision_ns`. Hold these fixed across paths. Use the same setup file for the scripted series so its display and mode
can be checked. The local source bypasses the device. Use a separate
manifest per path. Replace `native` with `supervised` for the other path.

```sh
python3 "$tests/input_fixture.py" "$player" out/study/b1 turn --path native --setup setup.json
python3 "$tests/input_pairs.py" out/study/study.json
```

For live trials, click the game window if it opens in the background. The
first frame stays visible for up to 30 seconds while the window acquires
keyboard focus. Once focused, keep the window active through the trial.
Allow half a second for warm-up, then press Enter to capture the pointer.
Turn from +0.5 rad to center the vertical mark at yaw zero, then hold.
Close the window after settling and allowing the queue to drain. Use three or more fresh upper-marker runs at baseline. Start
the manifest with `{"calibration":[{"run":"b1"},{"run":"b2"},{"run":"b3"}]}`.
Names are relative to the manifest. For each externally measured turn add
`optical` beside `run` with the matching `input`, `tick`, `frame`,
`actuation_ns` and `light_ns`. Set `aligned` true only after independently
mapping both observations to the player's clock. The 24-pixel square begins
48 backing pixels from the left and top. Repeat at least three baseline turns
with `--location lower` (48 pixels from the bottom). Keep the location effect
separate. Use upper for every comparison.

Choose the first whole tick count exceeding both the upper baseline range
plus two precision bins and the script delivery tolerance. Repeat at least
three turns with `--delay N` using the reported count and append those runs.
Require the delayed range to clear baseline by more than instrument precision,
with increased queue time. Examine the individual samples, including tails and
peaks, for both delivery intervals. Investigate changed earlier delivery before
attributing a difference. Without aligned clocks leave the split unmeasured.
Without optics leave display time unmeasured and label the comparison app-only.

**Collect a session.** In the calibration manifest add
`"qualification": "../response"` alongside `calibration` to identify the
scripted series relative to the manifest. Before comparing participants the
report rereads all ten traces for the selected path. It checks their hashes,
cadence, pause, release, delay and walk against the original limits and
matches the build, fixed-turn World, display, mode, drawable and tick rate
to calibration. Keep the directory with the study.

After calibration, use a fresh session filename beside the manifest.
Keep the order file, raw traces and answers private. Give the participant
only the prompts and the player window.

```sh
python3 "$tests/input_session.py" "$player" out/study/study.json out/study/session-a.json
python3 "$tests/input_pairs.py" out/study/session-a.json
```

The session asks permission before recording. It saves the schedule before
launching, uses neutral run names, and saves the manifest after each pair.
It runs two route pairs, a concealed turn pair and two pairs per aiming
tolerance. Alternate the `--reverse` flag between participants to vary order.
It measures seconds from launcher return to the neutral cue, including the
initial answer. An interruption leaves the completed pairs and raw runs
available for inspection. Use a fresh session name to repeat. For independent
clip review or manual collection follow the same manifest format below.

**Predeclared route decision.** Test whether delayed feedback increases time
from first entry within ±0.05 rad of the doorway heading to confirmation of
200 ms continuously inside it. A median increase of at least 100 ms (six
nominal ticks) over at least two complete pairs per player merits inspection
if repeated across players with finer instrumentation. This is a fixture
decision rule. Retain first entry, signed excursion beyond zero and reversals
of look deltas exceeding two units separately. A player who never settles has
no settling difference. Missing input, pose or frame identity excludes the
comparison. Keep incomplete and missed checkpoints visible and omit their
times. Never replace a missing time with zero.

Use `route` instead of `turn`. Alternate `--side left` and `--side right`
between pairs and reverse baseline/delay order on successive pairs. Start
timing at first game receipt. Turn toward the mark and walk through the gap.
Each crossing belongs only to the segment it ends. Turn ends at 0.5 m forward
within 1 m of center. Doorway ends at 2.5 m within 0.7 m. Count separate
episodes of horizontal motion constrained by more than 1 mm within 0.26 m
of the jamb plane. Stop on the stripe at 4 m within 0.1 m longitudinally and
1 m laterally for 200 ms without movement. Report crossing excess and maximum
travel beyond the stripe in metres.

Add a `players` list to the manifest. Each record has an anonymous `id`,
first-person `familiarity` and `pairs`. Each pair names its `task` and two
`runs` in presentation order. For each `route` pair include two `accounts`
in that order. Capture `initial` responsiveness before cues or condition
labels. With permission use the same `format` for both, a `clip` from turn
exit to doorway exit or a neutral `description` of that interval. Record
`elapsed_s` since the run and the separate `prompted` account of what they
corrected and why. Check recall against the retained trace without revising
the measure.

After the route, run a concealed `blind` pair of fixed turns. Vary order and
record `slower` as `first`, `second` or `unsure`. Also alternate matched
fixed turns under `wide` (±0.05 rad) and `narrow` (±0.025 rad) instructions.
Keep the same start and target. Compare sustained acquisition, failures and
corrections at each tolerance. Report individual delayed-minus-baseline
differences, medians, counts, exclusions and sample limits alongside the
independent calibration. Use repeatable segment cost and participant
observations to decide where to investigate before changing the mapping or
setting any budget. The [measurement issue](https://github.com/The-Ludus-Project/Ludus/issues/1838)
records the research rationale for these controls.

### Add a switch that toggles a light

In the World viewport or Hierarchy, select the switch entity. In **Properties**,
choose **Add Component → On Interact**, keep **Toggle Light** as the action, and
choose an enabled light with positive intensity. **Pick Light in Viewport**
binds the clicked light, and **Select Target Light** locates the saved target.
Apply the rule and save the World. Use **Start off in Play** on the target light
to start dark while retaining its authored brightness when it turns on. The
same action can bind a different light on a second switch.

Start **Play** and press **E** near the switch. Each fresh press turns its light
on or off once. When the nearest switch within reach is behind a Static
Collider, move to a clear spot and press E again. Place the switch Transform at
the point the player can reach and see. After leaving Play focus while holding
E, release the key before pressing again.

Select the switch in the Hierarchy to read its last attempt in **On Interact**.
The attempt shows the input tick and the light resolved by the rule. A blocked
or out-of-reach attempt shows the targeting decision. The input row reports
when E is held and no new attempt occurred. Restart starts a new trace and
restores the saved light state. If a target is removed, select the switch and
choose a replacement. A failed preparation preserves the previously cooked
snapshot. Editor Play and the standalone Raster player use the same cooked
rule and input update, after movement and before Raster publishes the light.

For the first-use session coordinated with
[#1218](https://github.com/The-Ludus-Project/Ludus/issues/1218), ask the author
to make one press alternate the entrance light and predict the two toggle ticks
before the held-input trial. Use two same-named switches with distinct targets
and opposite starting states. Alternate isolated and grouped fixtures, record
wrong bindings and missed changes, and ask the author to explain an out-of-reach
or blocked attempt from its tick and targeting evidence before revealing the
cause. Repeat the resolved binding in the standalone player.

### Attach a Luau interaction to a World entity

Use a macOS Editor and matching SDK built with the optional Behavior provider.
Set up the project Scripts workspace with `ludus.scripts.json` and the
World Interact contract from `apps/first_person_player/behaviors/contract.json`.
The neighboring script and package are a starting point. Open the project in
the Editor and select the script from the **Scripts** workspace to edit it.

Select an entity with a Transform and choose **Add Component → Interact
Behavior**. Enter the entrypoint's asset ID and revision from the script
package, choose an enabled **Light** as its target, and set its **Reach**.
**Open Behavior Script** opens the bound asset in Scripts. Save the World
and script, then start **Play**. Play cooks the project script, prepares the
saved World, and opens it with the built-in Raster player. Press **E** within
reach to invoke the nearest binding. **Show Last Play Result** selects the
entity's most recent invocation in **Output**, including its asset and the
accepted result or reported error.

The World Interact contract delivers the bound `Event.Light` reference and
admits `ToggleLight` for that light. Each binding owns its declared state for
the Play session. The first-person player dispatches at the input update after
movement, then publishes the staged light and script state after Raster accepts
the change. For a standalone run, prepare the World with the paired cook's
`behavior.lupack` as the final argument to `--prepare-world`. The resulting
`.luplay` carries the package. Pass `--project-behavior` to the
Behavior-enabled native first-person player when launching a snapshot you
prepared with the paired project cooker.

### Collect and carry a flashlight

Use the [World Interact Luau setup](#attach-a-luau-interaction-to-a-world-entity).
The supplied `toggle_light.luau` entrypoint (asset `0000000000000001`, revision
`1`) works unchanged. A game can edit this script to decide whether to call
`api.ToggleLight(event.Light)`. Each call toggles the same bound spotlight.
Two calls in one invocation cancel each other.

1. Add a visible prop without a Static Collider or Interact Sequence. Place its
   Transform where the player can reach it. Create a separate **Spot Light**.
   Keep it enabled, with positive intensity, no fixture mesh, flicker or
   always-on bake. Set its **Intensity** in candela, **Range** in metres and
   inner and outer half angles in degrees. The inner angle must be smaller.
2. Select the First Person Player and choose **Add Component → Flashlight**.
   Choose that player as **Player view**, the prop as **Pickup** and the Spot
   Light as **Spotlight**. Leave **Carry in only** off. Set **Reach** in metres.
   Give the spotlight to this rule alone. Use separate entities for an
   Interact Behavior and a Flashlight.
3. Choose **Camera** or **Right shoulder**. The shoulder mount starts 20 cm
   right and 20 cm below the camera. **Local X**, **Y** and **Z** move the
   mount right, up and backward in metres. The beam points along the view.
   Choose **Flashlight (F)** or **Lantern (L)** and set **On when collected**.
   This setting controls the initial switch state. The beam stays dark until
   collection.
4. Apply, save and reopen the World. Start Raster Play from the bound player.
   Move within reach with a clear line of sight, then press **E**. The prop
   disappears. Press the chosen action to run the script once. Holding the
   key through collection or a doorway gives no extra press. Interact takes
   priority on simultaneous presses. Turn and walk to check the beam.
5. Use **Show Last Play Result** on Flashlight to inspect **available**,
   **carried and off** or **carried and on** in Output. If Play selects a
   broken field, pick a replacement, apply and save. A rejected Raster update
   preserves the previous ownership and switch state.

![Flashlight Properties after reopening the World, with the Cube pickup, right shoulder mount, Lantern action and On when collected selected](../assets/editor/flashlight.png)

The built-in player has one flashlight slot per session. For a
[World route](#connect-prepared-worlds-through-a-doorway), bind the destination
player and its own spotlight in each World. In a World without the prop, check
**Carry in only** and clear **Pickup**. Keep the same action and script. Omit
the flashlight from the route's separate `pickups` list. Each destination uses
its own mount and Light settings. The session carries ownership and switch
state, while World-local script variables restart. A new Play session starts
without the item. The player samples the action after movement on the input
step and updates the mount from each presented camera pose.

The hall below uses the camera mount and a 180 cd spotlight with a 9 m
range and 5° and 9° half angles. These Linux Vulkan player captures show
the same spot in the hall before and after collection. In the last frame
the camera turns by 0.25 radians. The wall moves across the view while
the beam stays near the centre.

| Before collection | Carried and off |
| --- | --- |
| ![The pickup blocks the centre of the wall](../assets/editor/flashlight-available.png) | ![The prop has disappeared and the beam is off](../assets/editor/flashlight-off.png) |
| **Carried and on** | **After turning** |
| ![A bright spot appears near the centre](../assets/editor/flashlight-on.png) | ![The spot stays centred as the wall moves](../assets/editor/flashlight-turn.png) |

On macOS with Behavior and Editor tests enabled, run
`ctest -R ludus_first_person_flashlight --output-on-failure` in the build
directory. The fixture prepares two Worlds and runs a relocated Raster player
twice. It checks the centre pixel before and after collection, after a camera
turn and after returning through a doorway. At the same return pose, the
fixture changes the offset, mount, intensity, range and each cone angle in
separate comparisons. The wall must change brightness as the beam moves or
its falloff changes.

With Editor render preview enabled, the same test opens a copy of the hall
without the Flashlight component. It attaches the component in Properties,
sets the bindings and spotlight fields, saves and reopens the World and
runs the player inside the World viewport. It sends **F** before pickup,
**E** to collect and **F** to toggle. It measures the displayed wall for
the baseline and each of the six edits.

For a clean export, use a [macOS Release SDK](#hand-the-app-to-someone)
with the Behavior provider, built with `-DLUDUS_COMPILED_LOG_LEVEL=2` so the
test can read the rendered samples. From the repository root, run

```sh
python3 apps/first_person_player/tests/flashlight_fixture.py \
  /absolute/path/to/ludus_editor --release-sdk /absolute/path/to/release-sdk
```

World Release packages one Starting World at a time. This check exports the
hall and gallery separately through the Editor Release adapter, moves both
extracted apps and removes the source project. It launches each app at its
saved spawn. For the round trip it runs the extracted hall player with a
test route that points to copies of both shipped snapshots. The route stays
outside the signed apps.

### Open a locked door with a project script

`examples/locked-door-room` is a complete project whose script counts presses and
opens a door. Open it in an Editor built with the Behavior provider and choose
**Play**. Press **E** at the yellow panel. The first press switches the lamp. The
second opens the red door. Walk through it to the green marker.

To need three presses, open **Scripts → open_door.luau**, change
`INTERACTIONS_TO_OPEN` to 3, save and choose **Play** again. Package with
**macos-world-release** to hand the same rule to someone else.

To add a door to your own project:

1. Copy `contract.json`, `package.json` and `open_door.luau` from
   `examples/locked-door-room/scripts`, and point `ludus.scripts.json` at them.
2. Select the entity the player uses, add **Interact Behavior** and choose its
   **Light**, script asset and **Reach**.
3. Set **Door** to a visible entity with a **Static Collider**. Preparation names
   the repair when the chosen entity has no visible geometry or collider, or has
   an **Interact Sequence**.

The door contract adds two things to the World Interact contract: an
`Interactions` count beside `IsOpen` in the binding's state, and `OpenDoor`.
`OpenDoor` applies to the binding's own Door and returns `MissingCapability` when
the binding has none. An accepted call removes the door from the picture and
from the player's collision in the same update. If Raster rejects the change, the
door, light and script state all keep their previous values. **Restart** closes
the door again. The door does not animate, and it cannot close during a session.

Projects cooked against the earlier light-only contract keep working. A World
that sets a Door with such a package stops before the first frame and says which
binding needs the door contract.

### Show project debug text in Play

Use the [World interaction setup](#attach-a-luau-interaction-to-a-world-entity)
above. Choose **Play in viewport** and leave **Stats** off. To try a text-only
interaction, replace the handler in the example script with this one, save it
and press **E** twice within reach. The binding still needs a target Light.
This handler leaves the Light unchanged.

```lua
--!strict
return function(_config: Config, state: State, _event: Event, _api: Api)
    state.HasInteracted = not state.HasInteracted
    Debug.Print("Door switch pressed")
    Debug.Watch("door.open", "Open", state.HasInteracted)
    if state.HasInteracted then
        Debug.Watch("door.travel", "Travel", 2.5, "m")
    else
        Debug.Clear("door.travel")
    end
end
```

**Print** shows the two latest events above the legend for three seconds of
host time, even when gameplay pauses. Repeats show a count. An engine message
takes precedence. **Watch** accepts a number, boolean or string and optional
units. A key replaces one row for that binding. A second binding can use the
same key independently. **Clear** removes one key.

Click **Project** or open **Rendering → Debug text → Inspect debug text**.
Use **Shift+F1** to release Play input first. Select a watch or recent event
with the arrow keys and Tab to the actions. **Copy value** includes the units.
**Open source** opens the project asset at the emitting line for Luau source.
**Pin / unpin** moves priority rows into the four visible slots. **Freeze**
holds the display while gameplay continues. **Resume** shows the latest
values. **Clear** empties this display until producers send more.
Turn off **Show debug text** to hide it in this viewport. The compact group
can shrink to a chip or disappear when space runs out. The inspector remains
available from the menu.

The paired provider stages up to eight distinct changes per invocation.
Keys and labels accept 32 UTF-8 bytes each, units 12, and events and string
values 80. Use single-line text. Shorten invalid or oversized fields and
reduce the number of distinct updates if the display reports drops. Each
viewport tracks up to 64 owner identities, 32 watches and 16 recent events,
with eight watches and eight events per owner. Watch updates coalesce over
100 ms. Stop clears the session, including a frozen display. Start Play again
to load edited scripts. Text is Editor chrome and stays out of the game's
images, exports and viewport screenshots. Separate-window Play has no Editor
overlay.

### Connect prepared Worlds through a doorway

On macOS Metal, a native game can launch the player installed with the Release SDK
at `share/Ludus/players/ludus_first_person_player` with a project-owned route
file. Prepare both Worlds with the Editor's Raster profile and place the resulting
snapshots beside the route file. Each `id` must match the snapshot's `world`
identity. A copied or renamed snapshot keeps that identity. Use the saved First
Person Player entity keys for the initial and destination spawns.

```json
{
  "version": 1,
  "start": {"world": "blue-room", "spawn": "entrance"},
  "worlds": [
    {"id": "blue-room", "snapshot": "blue.luplay"},
    {"id": "green-room", "snapshot": "green.luplay"}
  ],
  "doorways": [
    {"from": "blue-room", "to": "green-room", "spawn": "from-blue", "position": [0, 1.6, -2], "reach": 1},
    {"from": "green-room", "to": "blue-room", "spawn": "from-green", "position": [1, 1.6, 2], "reach": 1}
  ]
}
```

```sh
"$LUDUS_SDK_PREFIX/share/Ludus/players/ludus_first_person_player" --world-route /absolute/path/to/route.json
```

The position is the doorway's interaction centre in World metres. Reach is
measured from the player's eye and accepts 0.1 to 10 metres. The nearest
reachable doorway gets the fresh **E** press before an entity behavior.
Doorways at equal distance use declaration order. A held press cannot trigger
the return door. Pass `--project-behavior` after the route path when the snapshots
include behavior packages prepared with the matching SDK.

The player keeps its window, keyboard sink and accepted scene while it prepares
the destination. The destination becomes active after its first frame presents.
The transition uses separate scene resource leases during preparation, so
both Worlds must fit the player's memory budget for that frame. If preparation
fails, the title offers a retry and the player log names the failing snapshot,
spawn or Raster stage. Repair or replace that snapshot, then press **E** again.
The route file is read at launch. Relaunch to apply changes to the route itself.

#### Collect a prop in Play

Add an optional `pickups` array beside `doorways` in the game’s route file.
Use the saved World and entity IDs. Prepare the prop with visible geometry
and **Static Collider** off. One entity can own several mesh parts.

```json
"pickups": [
  {"world": "blue-room", "entity": "amber-shard", "position": [0, 1.6, -1],
   "reach": 0.68, "retention": "session"}
]
```

Place the interaction centre on the prop in World metres. After movement,
Play checks the distance from the eye to that centre and the line of sight
through static collision. Use a reach from 0.1 to 10 metres. The closest
uncollected pickup in range wins, with ties in route order. A blocked
centre cannot redirect a press to a farther pickup. Doorways take priority
over pickups, followed by the existing entity actions.

The window title shows **E: Pick up** while the pickup is reachable.
Leave reach to clear the prompt. Press **E** to collect once. Holding
**E** while approaching requires a release and a fresh press. When Raster
accepts removal, Play hides every part of that entity and clears the
prompt. The game chooses how long the grant lasts with `retention`.

- `session` keeps the item collected across World changes. Play resolves
  the same ID before the first frame on return. Relaunch to start fresh.
- `visit` restores the prop each time the World is entered.

Declare each World and entity pair once. The route admits up to 128
pickups within its 64 KiB limit. A diagnostic such as `pickups[0]`
identifies the first row. Fix the region or entity there and relaunch,
or prepare the missing geometry again. Collection leaves the snapshot
unchanged.

To check the installed macOS player with Info logging enabled, run
`python3 apps/first_person_player/tests/route_fixture.py "$LUDUS_SDK_PREFIX/share/Ludus/players/ludus_first_person_player" --pickup`.
The fixture launches a relocated app, checks the prompt and rendered
shard, travels to a second World and back, then starts a new session.

#### Fade a doorway to black

Add a `fade` object to an individual doorway in the route file. The game
chooses the opacity for each presented frame and how long to wait before
changing Worlds. For example, this doorway spends two frames at full black
before starting the load.

```json
{
  "from": "blue", "to": "green", "spawn": "from-blue",
  "position": [0, 1.6, -1.1], "reach": 0.5,
  "fade": { "out": [0.25, 0.5, 0.75, 1, 1], "in": [0.75, 0.5, 0.25, 0] }
}
```

Both arrays take 1 to 128 finite numbers in [0, 1]. End `out` at 1 and
`in` at 0. A fresh press selects the destination once. Skipped presentations
consume no samples. The last black frame stays on screen during synchronous
preparation. The player presents the destination spawn under full black
before consuming `in`. If preparation fails, the same reveal shows the
retained World. Wait for the reveal to finish before pressing **E** again.
Durations depend on presentation rate.

The macOS Raster player blends one solid black overlay over the composed
drawable at its current backing-pixel extent. Tone mapping and graph exports
are unchanged. Zero opacity skips the overlay. Omit `fade` for an immediate
doorway with no overlay setup. To verify drawable pixels, resize and resource
retirement, run the route fixture below with `--fade` against a player built
with tests and Info logs enabled.

The project's authored
geometry supplies the closed door. To replay the original validation fixture
against an installed player built with Info logs, pass its path to
`apps/first_person_player/tests/route_fixture.py`. The script copies the
executable and two fixture Worlds to a separate app directory and runs from
an unrelated working directory.

### First-Play fixture World

`tests/fixtures/first_play/first-play.world.json` is a small redistributable
default World for first Play:

- A floor and two walls with a 2 m opening.
- A red **Gate** with Static Collider that stands in front of the opening.
- A **Sun** directional light.
- Two First Person Players. **Entrance** stands clear. **Doorway** looks like a
  reasonable choice but starts inside the left wall, so the spawn check offers
  its repair.

Copy it into a project and open it in World to try Play, the spawn check or a
recovery walkthrough.

The macOS editor case `[first-play-fixture]` qualifies a World edit with it. It
prepares the saved World as Play does and runs the player with its fixed
verification inputs: walk forward, jump, then strafe right. In the first
revision the walk stops at the gate, and the strafe ends facing a grey wall. The
case then moves the gate behind the opening with the inspector's Transform
fields and **Apply**, saves, and plays again. The walk now passes the old place
and the wall line and stops at the moved gate. The strafe ends facing the gate,
so the player draws it at its new place. The test log records each revision's
World SHA-256, where the walk stopped, where the strafe ended and the sampled
centre pixels. The case is hidden because it needs a desktop session; the macOS
batch **Verify Play in the World viewport** check runs it with the other
`[.play-native]` cases:

```sh
out/build/macos-clang-development/apps/editor/ludus_editor_tests '[first-play-fixture]'
```

### Run a first-Play study

Use the [first-Play study](https://github.com/The-Ludus-Project/Ludus/issues/2784)
to check whether an author can recover, take control and get back to editing.
Build both `ludus_editor` and `ludus_editor_tests` on macOS with native Metal
preview. Run from the checkout in a desktop session.

```sh
export QT_QPA_PLATFORM=cocoa
tests=out/build/macos-clang-development/apps/editor/ludus_editor_tests
"$tests" '[first-play-retry]'
LUDUS_FIRST_PLAY_STUDY=recovery "$tests" '[.first-play-author]'
```

The `[first-play-retry]` case runs the automated comparison. It opens
two fresh copies of the fixture, checks the saved files around a blocked Play,
recovers through the saved and one-time choices, and compares the saved edit
and first displayed player poses with and without a cancellation. It also
checks a forward press against the red gate in viewport screenshots, the warm
start, Cancel, a forced preparation error and the editor view after Stop.

The `[.first-play-author]` case opens a disposable project in the real editor. Close the window to
finish a session. Copy any observations you need before closing it. The harness
discards the project and prints notice stages and Controls clicks with elapsed
milliseconds. It records no participant answers. Choose the variant before
starting each new session.

| `LUDUS_FIRST_PLAY_STUDY` | Starting state |
| --- | --- |
| `recovery` | No saved start. Play opens Set Up Play. |
| `baseline` | Entrance saved. The snapshot step waits eight extra seconds. |
| `controls` | Same as baseline, with an optional Controls button during startup. |
| `warm` | Entrance saved, Controls available, no extra wait. Repeat Play after Stop. |
| `failure` | Same as controls, with a forced preparation failure. |

Only the test harness adds the reference. Both the reference and the usual
handoff read the built-in player's physical bindings. The delay runs in the
preparation child so the editor still accepts Cancel.

![The optional Controls reference open beside Cancel while Play prepares the first-play snapshot](../assets/editor/first-play-controls.png)

The Linux Qt notice test above shows the viewport bindings. To capture the
same strip, set `LUDUS_EDITOR_LAYOUT_CAPTURE` to an output file prefix and
run `[first-play-study]`. Use the Metal session for movement and Stop.

![Set Up Play with Doorway selected, Show in World, Set Up and Play and Cancel](../assets/editor/first-play-doorway.png)

In this fixture, **Show in World** previews Doorway without saving a start.
The selector lists both spawns. The collision check runs after setup.

#### Facilitator's run sheet

Keep the prompts separate from the expected outcomes below. Use a fresh
first-time author for each slow-start comparison so practice with the keys
cannot explain the second result. Give both groups the same goal, “Start
playing, walk up to the red gate and stop playing.” Record whether the author
opened Controls, needed a hint, or lost time between the controllable frame
and first movement. Record the first key and visible movement separately.
Check the warm start, early Cancel, failure and handoff with Controls open.
Keep the reference only if it improves the slow handoff without hiding Cancel
or the repair, intercepting input or requiring another action.

For recovery, include a clear **Entrance** run. Then start at **Doorway** and
ask the author to play without moving anything in the World. Walk the steps
in order once, then explore the controls on a fresh copy. At selection,
rejection and recovery, record the goal, the first visible cue, which action
the author recognized, and how they explained its result. Ask what will
persist before they continue.

- **Set Up & Play** saves the choice before the collision check. For the
  rejected-launch comparison, save **Doorway** in **Play Settings** first.
  Compare the World, `ludus.project.json` and `ludus.start.json` immediately
  before Play and after dismissing the repair.
- **Cancel** leaves the saved start alone. **Show in World** selects Doorway.
  Neither changes geometry. Changing the start to Entrance in **Play Settings**
  persists. Selecting Entrance and using **Play From Selected Spawn** leaves
  Doorway as the project start. Check the launched spawn and the camera and
  selection after Stop.
- For retry, use two fresh `baseline` sessions. Move Entrance to eye position
  (2, 1.6, 1) metres and use **Save and Play**. Finish one normally. In the
  other, cancel during **preparing a snapshot** after the save. Ask the author
  to reach the same view without giving a hint. Record the first action,
  repeated edits or saves, and the cue they used to judge what was on disk.
  Check that no player started on Cancel, the moved spawn remains saved and
  Output's starting eye, yaw and pitch match the uninterrupted run.

After **each** run ask separately, “Which moment caused the most friction?”
and “What, if anything, made you want to keep editing this World?” Record
each answer or “no answer” alongside the observed failure, help, recovery,
first movement, Stop and any specific edit proposed. If useful, move the Gate
and replay. Keep participant notes private and report anonymized observations.

If authors repeatedly misunderstand a repair, capture that editor state and
one proposed wording change. Have a peer choose actions and predict what
will persist. Advance the captures only on their choices, including Cancel,
while a second observer notes the first action, surprises and help. Replay the
chosen revision on Metal against the same file, spawn and Stop checks before
submitting the wording separately.

## Walk a route without a participant

The macOS player can walk an authored route through its own controls and report
whether it arrives. Use it after a layout edit to check that collision, the input
map and the route still agree. It does not show whether a person understands the
route.

Write the route as steps, in World metres:

```json
{"version": 1, "steps": [
  {"walkTo": [0, -3.6], "within": 0.3},
  {"interact": 2},
  {"walkTo": [0, -9], "within": 0.5}
]}
```

`walkTo` is an X and Z destination with an arrival distance. `interact` presses E
that many times, released between presses. `waitTicks` stands still for that many
60 Hz ticks. A plan holds up to 128 steps in at most 16 KiB. Add the plan and an existing empty
directory to a prepared World or to a packaged app:

```sh
ludus_first_person_player world.luplay player.spawn --verify-walk plan.json result
"Ludus World.app/Contents/MacOS/ludus_first_person_player" --verify-walk plan.json result
```

Each tick, the walk reads the last presented pose, turns toward the destination,
holds W and presses the player's own keys. It jumps when its progress slows. The
player exits with 0 on arrival and saves `result/walk.json` with the outcome, step,
final eye position and sampled path:

| Outcome | Meaning |
| --- | --- |
| `reached` | Every step finished. |
| `stalled` | Over 1.5 seconds, the average displacement stayed under a quarter of the requested speed. |
| `timed-out` | One step kept moving for 30 seconds without arriving. |
| `missed` | A fixed input timeline ended away from its destination. |

In a World with ambience zones, the walk also saves `result/ambience.json` with the cues,
events, gains and voice counts it accepted. See
[Compare Play with an exported app](world-building.md#compare-play-with-an-exported-app).

In a World with a [colliding Voxel Grid](voxel-worlds.md#collide-in-play), a plan can
also change its cells and drop boxes onto them. `grid` counts the colliding grids in
World order, `minimum` and `maximum` are inclusive cells, and lengths are in metres:

```json
{"version": 1, "steps": [
  {"dropBox": [4, 1.2, 1], "grid": 0, "halfExtents": [0.2, 0.2, 0.2]},
  {"waitTicks": 60},
  {"editVoxels": "remove", "grid": 0, "minimum": [14, 0, 2], "maximum": [17, 1, 5]},
  {"editVoxels": "add", "grid": 0, "minimum": [30, 2, 7], "maximum": [30, 2, 7], "material": 3},
  {"waitTicks": 30}
]}
```

A box starts at rest unless the step adds a `velocity` in metres per second.
`editVoxels` is `remove`, `add` or `paint`. The walk then saves `result/voxels.json`
with each edit's status, revision, rebuilt chunks and times, and the final position
of every box. `rendererMilliseconds` is the renderer's scene update after the edit. A refused edit, such as one that would fill the player's cells, is
recorded there and does not end the walk.

Add `--raster-trial <empty directory>` after the walk arguments to time the view where
the walk ends and save it as `frame.rgba`.

A stall is reported and never worked around, because a blocked route is the
result the check looks for. The rule is the one in
[agent simulation](gameplay-foundations.md#real-time-agent-simulation).

For comparison, `{"walkTo": [0, -11], "within": 0.5, "holdForwardTicks": 168,
"jumpAtTicks": [90]}` holds W for a fixed number of 60 Hz ticks and jumps at the
listed ones. It breaks when an obstacle moves, which the steered walk does not.

Steering from the presented pose generalizes the `agent-route`
[input trial](#measure-first-person-input-response). Thanks to Jonas Gillberg (EA),
[*AI for Testing at EA: From 'Star Wars' to 'Apex' and Beyond*](https://gdcvault.com/play/1028718/AI-Summit-AI-for-Testing),
GDC 2023 AI Summit, slides 57 and 126–140, for test bots that drive the player's
controls toward each next objective and are compared with other playthroughs.
Ludus reports a stall where that talk's bots fall back to input spam.

## Measure Play start-up

The hidden macOS editor case `[.play-start-timing]` measures the time from
**Play** to the first frame the author controls. It goes through the real Play
path:

- the editor's waits and spawn check
- the `editor_tool.py` Play job
- the editor's `--prepare-world`
- the first-person player

It plays the Starting World several times in one editor session. The first Play
is **cold** for that session: it opens the World, starts its viewport and starts
a new player. The later Plays are **warm**. The case leaves the macOS shared
Metal shader cache and the file cache as they are, so the first Play after a
build or a restart takes longer than a cold Play in a session.

For each Play it records:

- the time to the controllable frame
- when each Play notice stage began
- the longest time the editor's event loop went without running, which the
  author sees as a frozen editor

Run it on a copy of a project, because it writes the copy's `ludus.start.json`:

```sh
cd out/build/macos-clang-development
QT_QPA_PLATFORM=cocoa LUDUS_LUSLC=$PWD/tools/luslc/luslc \
LUDUS_PLAY_TIMING_PROJECT=/path/to/project-copy \
LUDUS_PLAY_TIMING_WORLD=assets/sponza.world.json \
LUDUS_PLAY_TIMING_SPAWN=<First Person Player key> \
./apps/editor/ludus_editor_tests '[.play-start-timing]'
```

`LUDUS_PLAY_TIMING_MODE=window` plays in a separate window instead of the
viewport. `LUDUS_PLAY_TIMING_RUNS` sets the number of Plays (default 3).
`LUDUS_PLAY_TIMING_OUTPUT` writes the records as JSON.

These measurements come from a macOS Development build on an Apple M5 Mac with
16 GB of memory and macOS 26.6, on 2 December 2026. The Worlds were the
first-Play fixture and the Sample project's Sponza with its spawn moved clear of
the colliders. Each Sponza row covers ten editor sessions, each with one cold
and one warm Play (`LUDUS_PLAY_TIMING_RUNS=2`). Other work kept the Mac busy:
load averages of 3 to 26, and swap almost full.

| World | Play | Cold Play | Warm Play | Longest editor stall |
| --- | --- | --- | --- | --- |
| First-Play fixture | In the viewport | 0.44–0.91 s (6.0 s for the first Play after the build) | 0.31–0.36 s | 134 ms |
| First-Play fixture | Separate window | 1.17 s | 1.30–1.38 s | — |
| Sponza | In the viewport | 7.0–14.7 s, ten of ten; the viewport starts in about 0.1 s and the snapshot takes 2.3–3.9 s | 5.1–10.7 s | 178–400 ms cold, 20–1,098 ms warm |
| Sponza | Separate window | 5.4–7.3 s, ten of ten (28.2 s once, under a load spike) | 6.1–6.6 s | 263–406 ms cold, 36–59 ms warm |

The fixture rows come from the first measurement, before the Sponza fixes
below; those fixes do not change the fixture's path.

The fixture's cold and warm Plays differ mainly in the World viewport start and
the first preparation. Opening the window accounts for most of the separate-window
time.

Before these fixes, only one of seven cold Sponza Plays in the viewport reached
the game, and the longest stall was 9.7 s. Profiling found the editor's GUI
thread rebuilding Sponza's ray scene and BVH, 6 to 12 s each time. The Sample's
Main graph could not fit Sponza: its ray scene needed 2.26 GB of CPU scratch with
1.77 GB left under the former 4 GiB `RENDER_GRAPH_RAY_CPU_BYTES` (it now fits;
see the capacity section linked below). The waiting replacement graph
asked for the World again on every tick, and each request rebuilt the scene
before refusing it again. The 5 s limits of the Play job and the hosted window
then expired. Now:

- A render graph refuses a scene it could not fit again at once, without
  rebuilding it
  ([Render-graph ray scene capacity](renderer-systems.md#render-graph-ray-scene-capacity)).
- While the game plays, in the viewport or in its own window, the World's graph
  prepares no new scene for a view nobody sees.
- The Play job reads the adapter's pending output before its ready check fails.
  The adapter waits up to 60 s for the Play request, and the game waits up to
  60 s for the editor's Welcome. An editor that stops or exits still ends both
  waits at once.
- A separate-window Play pauses the World viewport instead of stopping it. The
  scene that Play just opened keeps waiting for the viewport's first frame, and
  the viewport resumes when the game ends, also when the scene was busy then.

The Main graph still refuses Sponza, so the Sponza World viewport shows no
graph frame. Its ray scene now prepares on the renderer's worker
([Render-graph ray scene capacity](renderer-systems.md#render-graph-ray-scene-capacity)),
so the first refusal at each viewport size no longer stalls the editor.

## Measure a World open

The hidden macOS editor case `[.world-open-timing]` opens a World as the
Project Explorer does and watches the editor for a minute while the World's
viewport prepares. It reports when `Open` returned, when the viewport presented
its first frame and when it had no pending work, the longest time the event
loop went without running, and the graph's status, such as a refusal:

```sh
cd out/build/macos-clang-development
QT_QPA_PLATFORM=cocoa LUDUS_LUSLC=$PWD/tools/luslc/luslc \
LUDUS_WORLD_OPEN_TIMING_PROJECT=/path/to/project-copy \
LUDUS_WORLD_OPEN_TIMING_WORLD=assets/sponza.world.json \
./apps/editor/ludus_editor_tests '[.world-open-timing]'
```

`LUDUS_WORLD_OPEN_TIMING_SECONDS` sets how long it watches (default 60).
Without saved editor state the viewport draws with the built-in renderer. To
measure the project's own viewport graph and World camera, point
`LUDUS_WORLD_OPEN_TIMING_EDITOR_STATE` at the project's saved editor state, the
file under `~/Library/Preferences/Ludus/Editor/projects/` whose `root` names the
project. The case restores its `renderer` graph and World cameras for the copy
and, for a project graph, runs **Build & Preview** before it opens the World, so
the timing covers only the World's preparation.

On 2 December 2026, a macOS Development build on the same Mac opened the
Sample project's Sponza (`assets/sponza.world.json`) cold in the viewport, with
other work keeping load averages between 5 and 60. Its ray scene prepared on
the renderer's worker from 8.6 s to 24.5 s after the open: about 4 s to copy
the inputs, 9.5 s for the BVH and 1.4 s for the fingerprint. The event loop had
no gap over 250 ms in that time, and none of that work ran on the GUI thread.
The Main graph then reported its refusal. With only the BVH and packing on the
worker, copying the inputs had still stalled the editor for 5 to 8 s; before
either change, the whole preparation took 6 to 12 s of GUI time. The longest
remaining gap, 6 s right after the open, is the Renderer workspace reading
render-graph packages (`RendererWorkspace::refreshWatchedSources`), not the ray
scene.

## Crouch and assisted step-up in a game

Link the installed `Ludus::GameplayTraversal` target and include
`<ludus/gameplay/traversal/walking_controller.h>`.
`ludus::gameplay::traversal::WalkingController` takes borrowed static mesh
instances when cooking and owns its cooked collision.
`Start` and `Place` take a standing eye position in world metres. Configure
each stance's height, eye offset and half-width through `WalkingDimensions`.
Crouching keeps the feet in place. A stand request that intersects the ceiling
reports `InsufficientClearance` and preserves the crouched pose. Submit a new
stand request after walking clear.

Author an assisted landing point on its support surface. A request can reach
up to 1.25 m horizontally and rise more than the ordinary 0.35 m stair limit,
up to 1.1 m. The controller sweeps the current body up and across, then checks
support and clearance at the named landing. It reports `PathObstructed` for
blocked travel, `LandingObstructed` for blocked or missing support at the
authored height, and `Ineligible` when the game denies the step. The caller
supplies the current target and eligibility on every input sample while a
press may be pending. Removing or moving the landing point cancels that press. Consume
`Completed` once to commit a gameplay consequence. The input must be released
before another request can fire. Keep look, helper availability, hand
availability, and cues in the game. Explore as Player and the built-in walking
controls continue to use ordinary walk, automatic stairs and jump.

To open a door without cooking collision again, give its instances one nonzero
`StaticColliderInstance::Group`. `SetGroupEnabled(group, false)` removes them
from walking and line-of-sight queries while the body keeps its pose and
velocity. Enabling the group again returns false, with collision unchanged, while
the body stands in the way.

### Installed SDK traversal fixture

Configure the sample against a macOS Development SDK with the same compiler
and SDK flags used to build that SDK. The source directory can be copied out
of the checkout. The replay CTest uses public targets and also runs on Linux.

```sh
cmake -S tests/sdk_consumer/traversal -B out/sdk-traversal -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_PREFIX_PATH=/path/to/installed-sdk \
  -DCMAKE_CXX_COMPILER=/path/to/sdk-clang++ -DCMAKE_OBJCXX_COMPILER=/path/to/sdk-clang++
cmake --build out/sdk-traversal
ctest --test-dir out/sdk-traversal --output-on-failure
./out/sdk-traversal/ludus_sdk_traversal
```

On macOS, move the mouse over the window to look before, during and after
requests. Press **4** to start before the low ceiling. Press **C**, walk under
it, and try **V**. Walk clear and stand again, then walk up the ordinary stair.
Use **2** and **3** to start at the same lip with taller and shorter bodies.
In both cases the landing probe is visible. Press **E** to see the taller
body refused and the shorter body land. **5** starts at the same ledge with
an obstruction on the landing. Use **A** or **D** to go around the ledge.
The deterministic replay and native window smoke tests exercise the same
geometry and public controller as the interactive sample.

### Compare the ledge cues

In the sample, **1** starts at the clear ledge. The ordinary prompt asks the
player to request a step. **P** adds a preview that marks the intended
landing and explains the current availability. **H** toggles the helper.
**G** takes back or hands off the bag. **B** switches the landing obstruction
while the standing player stays at the approach. The cue refreshes from the
current state, clears when the player moves out of range or dismisses it with
**Esc**, and commits nothing. **E** always runs a fresh eligibility and
collision check.

Compare equivalent first encounters with the ordinary prompt and preview.
Before the request, ask where the player expects to land and whether it is
available. Include a missing helper, the reversible bag handoff, and a
blocked landing with a free hand. Record the cue variant, predicted landing
and denial reason, unnecessary presses, stale cues, typed result, final pose
and side-route choice. Use the same free-hand and outcome rules when running
the trial in Dolomites. If repeat attempts have an unclear cause, keep one
cue variant and compare neutral think-aloud with quiet play followed by
immediate review. Align explanations with the displayed cue and request
timing, distinguishing missed cues from misunderstood eligibility and
correct collision predictions. Record moderator help and compare behavior
between protocols. Change wording or placement only when the same error
recurs for a clear reason, then retest with a fresh player.

The preview adopts the action-and-outcome cue described by Muresan, McIntosh
and Hornbæk. The lip fixture applies Kingsley's separate visibility and fit
checks. The trial protocol follows the issue's bag-handoff and observation
comparisons. [Feedforward study](https://doi.org/10.1145/3603623) ·
[SAMMIE](https://doi.org/10.2312/eg.19821027) ·
[Traversal issue and playtest references](https://github.com/The-Ludus-Project/Ludus/issues/1622)

## Tune jumps and ledge grace in a game

Pass a `WalkingJumpSettings` to `WalkingController::Start` or `Cook` to give
one character its own jump. Both fields use SI units:

| Setting | Unit | Default | Accepted range | Meaning |
| --- | --- | --- | --- | --- |
| `TakeoffSpeedMetresPerSecond` | m/s | 4.5 | 0 to 20 | Upward speed at takeoff. Zero disables jumping. |
| `LedgeGraceSeconds` | s | 0 | 0 to 0.5 | How long after leaving walkable support a press can still take off. |

Gravity is a constant 9.81 m/s² (`WalkingJumpSettings::GRAVITY_METRES_PER_SECOND_SQUARED`),
so a jump rises close to speed² ÷ (2 × 9.81) above its takeoff point: about
1.0 m at the default speed. The controller integrates at 120 fixed ticks per
second and rounds the grace interval down to whole ticks. Grace is counted from
the end of the last tick that ended on walkable support. With 0.05 s (six
ticks) of grace, a press that resolves on the sixth tick after the body leaves
a ledge still takes off; one on the seventh is discarded. Taking off spends the grace until the body lands, so it
never allows a second jump in the air. Out-of-range or nonfinite values return
`InvalidJumpSettings` and keep the current walk.

The defaults reproduce the built-in grounded jump, so Explore as Player, the
editor's walking controls and existing callers behave as before. Report a held
key through `WalkingInput::IsJumpHeld` and the controller queues one press on
each rising edge. Holding the key never repeats the jump after landing. Callers
that detect the press themselves can keep setting `ShouldJump`. A press resolves
on the next fixed tick, so a short presentation frame never loses it.
`WalkingUpdate::Jump` reports `TookOff` once, in the call whose tick takes off,
and `Unavailable` when the press finds no support or grace.
`WalkingUpdate::IsGrounded` reports whether the last tick ended on walkable
support.

The game owns the values chosen for each character, its input mapping,
animation, audio and camera. Start a takeoff animation or sound on `TookOff`
and a landing cue when `IsGrounded` returns. A third-person game places its
character at `FeetWorld` and frames it with its own camera. The controller owns
the fixed-tick simulation, collision and the documented ranges.

### Installed SDK jump fixture

The traversal consumer in `tests/sdk_consumer/traversal` adds an original jump
course with one lane for each case: level ground, a 1 m ledge, a ceiling 0.25 m
above a standing body, a shelf only 0.12 m deeper than the body, and a platform
whose overhang leaves less room than the body's height. Its character uses a
5 m/s takeoff and six ticks (0.05 s) of ledge grace. `ludus_sdk_traversal_jump_replay`
checks that:

- the default and tuned jumps from level ground follow the documented
  integration, take off once per press and never repeat from a held key;
- a press on the last grace tick after leaving the ledge takes off, the next
  tick is too late, the default settings still need current support, and a
  second press in the air is refused;
- jumps under the low ceiling stop below it at the tuned and the largest
  takeoff speed, without a second jump in the air;
- the narrow shelf landing holds its pose, with identical poses at matched tick
  counts under 60 Hz and 40 Hz presentation;
- the blocked landing falls back to the floor in front of the platform;
- ordinary walking on the level lane stays on the floor at the requested
  speed.

`ludus_sdk_traversal_package` packages both replays with CPack, extracts the
archive into an empty directory and runs them from there. The packaged programs
link the SDK statically and need only system libraries, so the jump replay and
the ordinary walking, stair and assisted-step replay run without the SDK prefix. Configure the consumer as shown in
[Installed SDK traversal fixture](#installed-sdk-traversal-fixture) and run its
CTests. The macOS batch runs them against the installed Development SDK.

## Delivery and acceptance

| Slice | Independent result and evidence |
| --- | --- |
| 1. Start and walk | A clean macOS Development editor on Metal opens the existing Minimal/Sponza setup and launches an interactive first-person player using editor controls. It uses the selected spawn, renders saved scene materials and blocks movement at authored colliders. Move the spawn in the editor and rerun to prove the launch follows the World. Repeat against a small redistributable test fixture with known collision hit/miss and movement inputs. Capture cold and warm times from Play to the first controllable frame. Prove cancellation, missing-spawn repair and intentional child-process failure. |
| 2. Animate and inspect lighting | Enable an authored 60-second Earth day. Capture matched observations while stationary and while walking. Verify both light directions, sky disks and direct shadows change, and verify Pause, Step, scrub and reset with known timestamps. Compare editor-hosted and standalone observations at matched times and camera, within renderer tolerances. Confirm no World write, shader rebuild or collision rebuild during the cycle. Keep the chosen renderer/profile visible when the sky is unsupported. |
| 3. Author and test one mechanic | Place a switch and author **On Interact → Toggle Light** in editor controls. Test one edge, held input, reach and line-of-sight cases, stale/deleted targets, Restart and focus loss. Verify that a failed edit links back to the rule and keeps the last accepted play result available. Observe whether designers can diagnose a wrong target using the trace. |
| 4. Export and hand off | Export the walkthrough and switch fixture through Release, launch it from a moved clean extraction without editor tooling, and exercise start, movement, sky and the switch. Record platform, content and package identities. Use a small redistributable fixture for public evidence. Run the Sponza journey locally when the project assets are available. |
| 5. Extend with a second app | Use a named second app to qualify an additional controller or behavior provider and decide how to expose reusable recipes. Extend platform support only after the same editor-to-export path passes on that target. The [First Person starter](#start-a-first-person-project) and the [Locked Door Room](#second-app-locked-door-room) deliver this slice on macOS. |

Start with macOS Metal because it is the observed workflow. Run the prototype
with first-time and repeat users. Give them the outcome “walk through this
Sponza World while a day passes” and later “make that switch control the hall
light.” Avoid steering them to the expected buttons. Record unassisted
completion, mistaken clicks, work-area switches, time to first controllable
frame and time from an edit to observable feedback. A proposed formative gate
is four of five first-time users completing setup and taking control within five
minutes on a prepared machine. Record first-use preparation separately from
warm iteration and choose a performance budget from the baseline.

Track the complete workflow as a milestone. The live board checked for this
design had no editor-managed World-to-app card. Reuse
[#1192](https://github.com/The-Ludus-Project/Ludus/issues/1192) for the collision
foundation and coordinate the cooked-scene qualification with
[#1399](https://github.com/The-Ludus-Project/Ludus/issues/1399). Link the Earth
observer work in [#1588](https://github.com/The-Ludus-Project/Ludus/issues/1588)
and the authored-rule qualification in
[#1218](https://github.com/The-Ludus-Project/Ludus/issues/1218). General World
streaming, advanced behavior qualification and baked GI shipping can be
qualified against later apps. Use real implementation dependencies when
sequencing the milestone.

### Check a saved interaction through Play and a clean export

Use this recipe after changing an interaction, for any app that plays with the
built-in player.

1. Save the World and any script. Note the World's SHA-256.
2. Choose **Play**. Make the presses the rule needs, and one fewer as a control.
   The control must leave the result unchanged.
3. Package with **macos-world-release**, then move the extracted folder away from
   the project before opening the app.
4. Repeat both cases in the moved app. The result must match Play.
5. Record the World digest from `build-info.json` and the archive's SHA-256.

One step depends on the app. When the World has an **Interact Behavior**, also
record the cooked `behavior.lupack` digest, and select a Release SDK that includes
the Behavior provider. An app that uses only **On Interact** skips this step and
packages with any `PlayableWorldRaster` SDK.

To repeat the presses without a person, write them as a
[route walk](#walk-a-route-without-a-participant) and pass the same plan to Play
and to the moved app.

### Second app: Locked Door Room

The second app is the [Locked Door Room](#open-a-locked-door-with-a-project-script)
in `examples/locked-door-room`. It was chosen because it uses a different behavior
provider from the starter. The starter's switch is a native **On Interact** rule.
The door is a project script with its own counter, cooked by the paired Behavior
tools and carried in the packaged World. The test edit is one an author would
make: change the required presses from two to three.

The prototype first ran on the player as it was before this work (commit
`5351caa78`), in two steps:

1. **The count, kept in the app.** The script held its presses in a local
   variable and used the existing contract. This worked. The first press left the
   light unchanged and the second one switched it, so choosing two or three needs
   no engine change.
2. **The door.** The same project then asked to open a door. Its script cooked
   against a contract with an `OpenDoor` operation, and the player refused the
   package: "Cook the project scripts against the World Interact contract and
   prepare Play again."

Opening the door is therefore the first missing handoff. The earlier contract
admitted only `ToggleLight`, the World had nowhere to name the door, and the
player could not take an object out of its collision.

| Need | Shown by | Decision |
| --- | --- | --- |
| Choose the number of presses | Locked Door Room | **App.** The script owns it. Neither the player nor the World format knows it. |
| Keep the count between presses | Locked Door Room | **App, with a declared field.** A script local works, but every binding of that script shares it, and it keeps counting when Raster rejects a change. The second contract declares `Interactions`, which belongs to one binding and publishes with the accepted result. |
| Open the door from the script | Locked Door Room | **Player contract and World schema.** `OpenDoor` and an optional **Door** on **Interact Behavior**. |
| Stop colliding with an open door | Locked Door Room | **Shared.** `WalkingController::SetGroupEnabled`. A project cannot reach the player's cooked collision. |
| Check a route after a layout edit | Both apps | **Player.** `--verify-walk` uses the same plan format in Play and in an export. |
| Package a World whose script changed | Both paths already worked | **No change.** The Release job cooks the saved script as Play does. |
| Start a room without a script | Starter | **Template.** The starter stays native, so the provider remains optional. |

General script-defined contracts, animated doors and doors that close are not
part of this decision. Scope them from an app that needs them.

### Starter and second-app evidence

`apps/first_person_player/tests/starter_fixture.py` creates the starter projects,
edits them, and compares Play with a packaged app that it extracts and moves away
from the project. It takes the Editor and two installed Release SDKs: one built
with the Behavior provider and one without it.

```sh
out/host-tools/venv/bin/python apps/first_person_player/tests/starter_fixture.py \
  --editor <ludus_editor> --sdk <SDK with Behavior> \
  --native-sdk <SDK without Behavior> --workspace <new directory>
```

To run just the [repeat edit from #1609](https://github.com/The-Ludus-Project/Ludus/issues/1609),
build the macOS Development Editor and Release SDK with
`-DLUDUS_BUILD_BEHAVIOR=ON -DLUDUS_BUILD_SHADER_WORKER=ON` so both include
the script-capable player. Also set `-DLUDUS_COMPILED_LOG_LEVEL=2` on Release
to retain door events.

```sh
out/host-tools/venv/bin/python apps/first_person_player/tests/starter_fixture.py \
  --only door --editor <ludus_editor> --sdk <SDK with Behavior> --workspace <new directory>
```

The fixture keeps the original two-press control, then saves three and four
presses in the same project. For each edit it starts separate walks with one
press too few and with exactly the required count. The first must stop at the
door. The second must open it once and reach the marker. Play and the moved
app must agree on the tick count and final eye position within 1 mm.
Check `report.json` in the workspace for the walks and the World, script package
and archive hashes. Each edit must change the script package and archive.
The creator trial still measures whether someone can repeat the edit unaided.

These results are from 24 December 2026, on an Apple M5 Mac with macOS 26.6 and
Metal, at commit `bb2b03fcd`. Other builds kept the Mac busy, so the run does not
measure performance. In every pair, Play and the moved Release app gave the same
outcome, tick count and final position.

| Case | Provider | Play and Release |
| --- | --- | --- |
| Starter as created | Absent | Reached the marker and turned on the lamp in 197 ticks. A second Release run without network access gave the same result. |
| Starter, practice block moved onto the route | Absent | The same steps jumped over it and arrived in 215 ticks. The fixed timeline stopped at the barrier (checked in Play). |
| Starter, route closed | Absent | Stalled at the obstacle (checked in Play). |
| Two projects, one with **Player Spawn** moved and turned | Absent | Each started at its own saved pose. The other project's World did not change. |
| Locked Door Room, two presses required | Present | Two presses and three presses both opened the door. |
| Locked Door Room, script changed to three | Present | Two presses stalled at the closed door. Three opened it. |
| Locked Door Room, script package removed from the export | Present | Refused before the first frame, naming the missing script package. Restoring it opened the door again. |

| Identity | World SHA-256 | Archive SHA-256 | Script package SHA-256 |
| --- | --- | --- | --- |
| Starter | `93ebda70169c…` | `95744992e6ff…` | None |
| Door, two presses | `8443c69de7d5…` | `830150718494…` | `81bb77981f26…` |
| Door, three presses | `8443c69de7d5…` | `1cfc466f63ff…` | `39d471fdab8a…` |

The door's World digest stays the same because only the script changed.

Three automated checks keep these paths working:

- The hidden macOS editor case `[first-person-starter]` creates a project with
  the command **New Project** uses, opens it and chooses **Play** until the game
  takes input. The macOS batch runs it with the other `[.play-native]` cases.
- `ludus_first_person_world_door` checks the closed door, the opened door and
  both refused packages on Metal.
- `ludus_player_walk_trial_tests` checks the route walk's rules without a GPU.

**Trials with people have not been run.** The checks above show that the route,
collision, input map and packages agree. They do not show whether a person
understands the starter. These questions from
[issue 1609](https://github.com/The-Ludus-Project/Ludus/issues/1609) stay open:

- Does a first-time player find the first action without coaching, with the
  controls reference alone or with a cue at the obstacle?
- Do players use the practice block, and does that practice help at the barrier or
  at an unfamiliar obstacle? Do obstacle width, a landing cue, rehearsal or
  watching first change that?
- Does the green marker give a reason to jump, and is a refused action explained
  well enough to recover from?
- At the locked door, does a player notice that a press counted, find the
  multi-press rule and predict the next result? Does a hint or a progress cue
  help?
- Can another contributor follow the starter export and the interaction recipe,
  and can a creator hand over the door app, without help from a maintainer?

Until those trials exist, the starter adds no hint, landing cue or changed
obstacle. Do not change it on the evidence of the automated walk.

## Reference decisions

The local books and talk decks were read at the passages below. The design
decisions are applications to Ludus. Use the same task scripts and sampled
runtime states to evaluate whether they work here.

| Source and passage | Application to this workflow |
| --- | --- |
| David Lightbown, *Designing the User Experience of Game Development Tools*, local edition, ch. 4, “Understanding the Mental Model” and “Personas,” and ch. 6, “User Testing.” [Author’s book site](https://www.uxofgametools.com/) | Organize the personas by goal and prior knowledge. The first task is worded as a result to reach in Sponza. Observe where authors expect Play, how they repair it and whether they understand what Stop preserves. |
| Jeff Stewart, *Build Great Tools*, GDC 2018, slides 23–26 on cohesive workflows. Philip Bloom, *Analyzing for Workflow Reduction*, GDC 2019, slides 19–24 on meaningful decisions and automatic tasks. [Stewart session](https://gdcvault.com/play/1025475/Build-Great-Tools-Workflow-Guidelines) · [Bloom session](https://www.gdcvault.com/play/1025809/Tools-Tutorial-Day-Analyzing-for) | Put setup and the invalid-spawn repair at Play, where intent is known. Ask for choices that change the game. Resolve tool, target and asset preparation internally and surface details when work fails. |
| Rémi Arnaud, “The Game Asset Pipeline,” *Game Engine Gems 1*, §§2.1–2.3, especially printed pp. 19–21 and 29–30. [Ludus resource review](resource-management-reference-review.md#asset-pipeline) | Derive the dependency closure from the starting World and referenced content. Reuse prepared artifacts for Play, preserve source mappings, and exhaustively verify the saved closure for export. |
| Wessam Bahnassi, “Game Tuning Infrastructure,” *Game Engine Gems 2*, §§16.4–16.7, printed pp. 265–274. | Use explicit typed exposure for sky speed and later tunable values. Keep runtime experimentation and persistent authored edits as separately named operations. Reuse existing GameHost/inspector capability contracts. |
| Sam Sternklar, *God of War Ragnarök’s Visual Scripting Solution*, GDC 2023, “Events and Eventization” and the command deferral section. [Talk and slides](https://sms.playstation.com/stories/gdc-2023-presentations/media/999) | Make the first interaction an addressed event with a typed, deferred command. Give designers a readable authored rule and a trace of the effect at the tick boundary. Start with the existing provider/sequence design and qualify with a named mechanic. |
| Eva Krebs et al., *All in One: Rapid Game Prototyping in a Single View*, CHI 2025, §§6.2–6.4. [Paper](https://www.hpi.uni-potsdam.de/hirschfeld/publications/media/KrebsBeckmannGeierGrendaRamsonHirschfeld_AllInOneRapidGamePrototypingInASingleView_AcmDL.pdf) | Link the selected switch and its last outcome directly to its rule. Participants valued immediate access in the small prototype, and dense scenes made visible connections harder to read. Use scoped highlights and a separate sequence view for deeper inspection. The study provides qualitative guidance. |
