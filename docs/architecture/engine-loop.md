# Engine loop overview

This page maps the loop each executable runs, the order of one iteration
and the module that owns each step. The [assessment](#architecture-assessment)
keeps the findings from `46f03beb7` (2026-11-18) and distinguishes implemented
changes from proposals. The map follows `afaf9a20e` with updates through
`a9c9100de` for [World Demo sequencing](https://github.com/The-Ludus-Project/Ludus/pull/4248),
[level resources](https://github.com/The-Ludus-Project/Ludus/pull/4272)
and the [headless link session](https://github.com/The-Ludus-Project/Ludus/pull/4252).
The linked fixtures describe their coverage. This review did not run them.

The ordering and timing contracts live in [frame and tick updates](frame-update.md),
[high-resolution time](high-resolution-time.md#native-frame-pacing),
[module startup and shutdown](module-lifecycle.md),
[game host and live reload](project-live-reload.md) and
[renderer systems](renderer-systems.md).

## No single engine-owned loop

Each executable chooses its loop. Native game modules share GameHost's
schedule. World Demo, the first-person player and smoke compose engine
services directly. Under the [frame and tick contract](frame-update.md),
ordinary function calls define phase order.

| Step | Engine owner | Building block |
| --- | --- | --- |
| Wait for the next frame start | `Ludus::PlatformPacing` | `platform::LoopPacing`, `FramePacer`, `PacingClock` ([frame_pacing.h](../../modules/platform/include/ludus/platform/frame_pacing.h)) |
| Pump window and browser events | `Ludus::Platform` | `Window::HandleEvent`, `PollBrowserInput`, keyboard sinks |
| Close one input step | `Ludus::Input` | `InputSystem::ConsumeStep`, `GetAction` ([actions.h](../../modules/input/include/ludus/input/actions.h)) |
| Sample a timestamp and clamp elapsed time | `Ludus::FoundationTime` | `time::Now`, `FrameClock::Sample` ([timers.hpp](../../modules/foundation/time/include/ludus/foundation/time/timers.hpp)) |
| Distribute input and run bounded fixed ticks | `Ludus::GameplayWorld` | `InputBridge`, `TickDriver`, game-supplied `TickCallback` ([tick_driver.h](../../modules/gameplay/world/include/ludus/gameplay/world/tick_driver.h)) |
| Store entities and components | `Ludus::GameplayWorld` | `EntityRegistry`, `ComponentPool` |
| Open, record and present a frame | `Ludus::Rhi` | Global session (`rhi::Start`, `SetFrameTarget`, `BeginFrameStatus`, `EndFrameStatus`) or explicit device (`DeviceHandle`, `SurfaceHandle`) |
| Draw a world snapshot | `Ludus::Renderer` | Viewport raster and render-graph paths |

World Demo owns its level session and gameplay phases. The
[lifecycle runner](#9-the-lifecycle-runner-has-one-consumer) remains
private to smoke.

## One frame in the reference order

[World Demo](../examples/world-demo.md) is the reference for the
[bounded fixed-step policy](frame-update.md#time-and-frame-ownership).
Its native iteration is `Application::Frame` followed by `Application::Pace`
([application.cpp](../../apps/world_demo/application.cpp)).

```mermaid
flowchart TD
    Pump[Pump window events] --> Visible[Report window visibility to pacing]
    Visible --> Now[Read the simulation timestamp]
    Now --> Load[Service level resources and poll the candidate]
    Load --> Flow[Apply flow transitions]
    Flow --> Device{RHI device ready}
    Device -->|Pending| Done
    Device -->|Ready| Prepare[Prepare renderer and read window or canvas state]
    Prepare --> Ready{Renderer and World ready}
    Ready -->|No| Done
    Ready -->|Yes| Input[Close the input step and read actions]
    Input --> UI[Apply UI requests and any paused step]
    UI --> Advance[Advance up to four fixed ticks]
    Advance --> Extract[Extract presentation or retain the previous frame]
    Extract --> Outbox[Service optional cues and drain events]
    Outbox --> Render[Service live graph if enabled and prepare rendering]
    Render --> Submit[Present if the target is ready]
    Submit --> Done[End frame]
    Done --> Pace[Pace by swapchain, idle rate, cap or hidden rate]
    Pace --> Pump
```

1. **Pump and sample.** `Window::HandleEvent` sends keyboard records to the
   input sink. A close ends the loop. `runFrame` reports visibility to pacing
   and reads one monotonic timestamp for simulation and live graph reload.
2. **Service resources and apply transitions.** Once per interactive frame,
   [`Session::PollLoad`](../../apps/world_demo/world.cpp) services up to two
   [resource records](../../apps/world_demo/level_resources.cpp) before
   checking the candidate, even during pause. `processFlowBoundary` can
   activate a ready World before simulation. A failed replacement leaves
   the current room available. If the initial load fails, there is no room
   to retain and the application shuts down. Activation resets the driver
   and pacing schedule, so the new World starts with zero elapsed time.
3. **Check readiness.** A pending device ends the iteration early. With a
   ready device, `playFrame` prepares the renderer and reads window or canvas
   state. Input consumption and simulation require a ready renderer and a
   built World.
4. **Route input.** `ConsumeStep` publishes one snapshot. Pause, resume and
   restart requests reach a second flow boundary before the gameplay bridge
   sees the actions. This boundary does not service level resources again.
   An explicit paused Step runs one tick with neutral input.
5. **Run fixed ticks.** [`TickDriver::Advance`](../../modules/gameplay/world/src/tick_driver.cpp)
   samples one `FrameClock`, adds `elapsed_ns × rate` to the integer phase and
   calls the game's tick function up to four times. It counts and discards
   excess whole ticks. Hidden, paused and faulted frames drop debt.
   [`GameWorld::RunTick`](../../apps/world_demo/world.cpp) runs BeginTick →
   Intent → Motion and collision → PlayerPose for an active player → Gameplay
   → Commit. A successful tick publishes the staged pose, water state,
   events and command outcomes before returning to Idle.
6. **Extract and deliver.** A simulation fault skips extraction. With
   [the opening shot](../examples/world-demo.md#play-the-opening-shot) active,
   [`RoomShot::Extract`](../../apps/world_demo/room_shot.cpp) samples the
   player draw and camera at the same completed tick and fractional phase.
   `GameWorld::ExtractPresentation` interpolates ordinary transforms and
   updates the camera director. A failed sample or camera update keeps
   the previous camera and draws together. The application
   services optional room cues, drains copied events and command outcomes,
   then services optional live graph reload. A later skipped acquisition
   cannot replay those events.
7. **Draw and pace.** `FrameRenderer::Update` prepares the view. With a ready
   target, `Present` draws, tone-maps, encodes and presents. `Application::Pace`
   reports whether the frame presented. FIFO paces visible submissions and
   the clock paces idle frames, the optional cap and the hidden rate.

In the browser the same `Frame` runs from `emscripten_set_main_loop`
([main.cpp](../../apps/world_demo/main.cpp)), and the presentation callback
paces it. `Pace` returns without waiting.

## The loops that exist

| Executable | Loop owner | Time model | Rendering path |
| --- | --- | --- | --- |
| Custom Live Play | [`HostSession::RunLoop`](../../modules/runtime/game_host/src/host_session.cpp) | One 1/60 s tick per running iteration at ordinary speed, up to four in fast-forward | Explicit device and surface, clear colour or [prepared World](#3-the-engine-game-path-cannot-draw-a-world) |
| Native static game | [`RunStatic`](../../modules/runtime/game_host/src/static_session.cpp) enters the same loop | Same frame-coupled timestep | Same presenter |
| Browser game player | [`Frame`](../../apps/web_samples/game_player.cpp) from `emscripten_set_main_loop` | One 1/60 s tick per visible, running callback | Global RHI session, clear colour |
| Built-in Starting World Play on macOS | [First-person player](../../apps/first_person_player/main.cpp) | Bounded World ticks and a separate walking controller | Engine Raster or the project's bound render graph |
| World Demo (native, browser, editor-hosted window) | [`Application::Frame`](../../apps/world_demo/application.cpp) | Bounded fixed ticks with interpolation | Explicit device and engine Renderer |
| [Headless link session](networking.md#run-the-headless-link-session) | [`RunSession`](../../apps/link_session/session.cpp) | Two peers share one 60 Hz tick driver with synthetic frame timestamps | No window or renderer |
| Smoke (native, browser) | [`Application::Tick`](../../apps/smoke/application.cpp) | Variable step from the clamped `FrameClock` | Global RHI session through the smoke renderer |
| Editor | Qt event loop, timers and worker threads | Per-preview timers | [Editor viewports](editor-architecture.md) |

[Play setup](playable-world-workflow.md#set-up-play-for-a-project) selects
the game process. A custom game uses [the Live Play tool](../../scripts/python/play_tool.py)
and GameHost's control socket. Built-in Starting World Play launches the
first-person player. [Passing a prepared World to GameHost](playable-world-workflow.md#play-a-prepared-world-through-gamehost)
is a separate opt-in route. World Demo integration is optional through
`LUDUS_EDITOR_WORLD_DEMO`.

### First-person player

[`PlayerSimulation`](../../apps/first_person_player/player_simulation.h)
owns a GameplayWorld driver for real-time weather and fluid ticks. Scripted
ticks and paused steps are explicit. The [player loop](../../apps/first_person_player/main.cpp)
advances the control view before motion and supplies elapsed time separately
to [`WalkingController`](../../modules/gameplay/traversal/src/walking_controller.cpp).
Walking uses a 120 Hz floating-point accumulator with a 100 ms clamp.
Replaying the World tick count alone therefore does not specify movement.
The player samples interactive object sequences from elapsed World ticks.

### Game host

[FramePresenter](../../modules/runtime/game_host/src/frame_presenter.cpp)
owns input, the window and an explicit device with its primary surface.
Headless mode creates neither a window nor a device. Native dynamic and
static dispatch share [`HostSession::RunLoop`](../../modules/runtime/game_host/src/host_session.cpp).

1. `LoopPacing` waits for the next frame start. Its target is 60 Hz while
   visible and 10 Hz while hidden. `FrameClock::Sample` feeds telemetry.
2. `FramePresenter::Poll` pumps the window and closes the input step.
   `PumpControl` applies editor commands at the frame boundary. Visibility
   changes affect the next wait.
3. `stepFrame` requests the module's `Update` according to the
   [hosted time model](frame-update.md#hosted-gamehost-time-model). Editor
   Pause allows non-advancing render updates. Step advances one tick and
   leaves the session paused. Fast-forward shares one held input snapshot
   across its batch. A supported `ScriptPaused` result suspends a partial
   invocation. If that was a Step, the
   [script debugger finishes its tick](../development/project-live-reload.md#hosted-update-timing)
   under Editor Pause. Other update errors fail the session.
4. `presentFrame` selects the last completed `RenderParams` or the
   [World snapshot path](#3-the-engine-game-path-cannot-draw-a-world).
   A skipped acquisition counts as no submission. A
   [suspended script](#script-suspension-and-world-extraction) withholds
   extraction while earlier World frames keep presenting and returning.

The [reload transaction](../../modules/runtime/game_host/src/reload_transaction.cpp)
runs inside a dispatched command, serialized with stepping. See
[project live reload](project-live-reload.md) and
[ADR 0012](../decisions/0012-game-host-and-live-reload.md).

### Smoke application

The smoke loop proves startup, browser input and the RHI frame. Startup runs
through the private [lifecycle runner](../../apps/smoke/internal/lifecycle.h)
(window → RHI → renderer, reverse-order stop), polled from `Tick` while
`Loading`. Simulation is a variable step of the clamped frame interval.

## Rendering one frame

This trace covers the ordinary World Demo raster viewport on Vulkan.
Offscreen work can [skip surface acquisition](#7-frame-bookkeeping-is-repeated-above-the-rhi).
The [RHI](../../modules/graphics/rhi/src/rhi.cpp) owns device submission.

1. **Between frames.** `rhi::PollLifetime` collects completed work and
   transfers. [`FrameRenderer::Update`](../../apps/world_demo/frame_renderer.cpp)
   builds the view and items, creates or replaces the renderer snapshot and
   passes it to `RasterViewport::Update`.
2. **Target.** `rhi::SetFrameTarget(device, surface, …)` records the extent, and
   a resize, for the next frame.
3. **Open.** `RasterViewport::Render` opens the frame through its
   [frame producer](#7-frame-bookkeeping-is-repeated-above-the-rhi), which
   calls `rhi::BeginFrame(device, surface)`. The backend waits on the
   frame-in-flight fence (two frames), harvests timing, acquires the swapchain
   image and begins the surface pass.
4. **Record.** `Renderer::DrawView` draws into scene colour, followed by optional
   overlays, tone-map and encode, and the composite to the surface.
5. **Close.** `rhi::EndFrame(device, token)` reserves the submission, runs the
   end-of-pass barriers, submits, presents and stamps the retirement ordinal
   that `SubmissionToken` exposes.

**Single owners.** Frames in flight, presentation and the retirement ledger
(`Collect` in [raster.cpp](../../modules/graphics/rhi/src/raster.cpp), keyed by
submission ordinal) each have one owner inside the RHI. A zero-size target, an
out-of-date swapchain or an acquire timeout returns `Skipped`. Loops treat that
as success without counting a presented image.

**Device loss.** World Demo enters `Failed` and GameHost fails the play session.

**What the game hands over.** World Demo converts its extracted draw records
to renderer `SceneItem` values. GameApi modules return `RenderParams` from
`Update`. With the optional WorldFrame capability and prepared content,
GameHost also requests a [bounded snapshot](#3-the-engine-game-path-cannot-draw-a-world)
through a separate callback.

## What drives each subsystem

A call in a game loop establishes its timing. A test or offline tool exercises
the named API under its own schedule. The table lists representative callers.

| Subsystem | Per-frame or per-tick entry | Driven by |
| --- | --- | --- |
| Input | `InputSystem::ConsumeStep` | GameHost presenter, World Demo and input demo, once per presentation frame that reaches input, even if acquisition later skips |
| Gameplay world storage | None (`EntityRegistry`, `ComponentPool` are storage) | World reference `GameWorld::RunTick`, app code |
| Camera | `TryEvaluateCamera` (stateless) | World reference extraction, cornell-box, editor |
| [Camera rigs and director](camera-systems.md) | `TryAdvanceCameraRig`, `CameraDirector::TryUpdate`, `TryAdvanceControlView` | [World Demo extraction](../../apps/world_demo/world.cpp) updates the director. The first-person player advances the control view before motion. Module tests cover rigs. |
| Collision queries | `CollisionWorld` raycasts and casts | First-person player through `WalkingController::Advance` |
| [Fluid field](fluid-field.md) | `Field::TryAdvance` | [World reference](../examples/world-demo.md#room-water) `GameWorld::RunTick` in Motion and native Raster Play fluid surfaces at fixed World ticks. Module and SDK tests, Wasm probe. |
| [Animation](skeletal-animation.md) | `TryEvaluateComponentPose` | [World Demo player rig](../../apps/world_demo/player_rig.cpp) in PlayerPose before Gameplay. See [player melee pose](../examples/world-demo.md#player-melee-pose). |
| [Sequencer](sequencer-cinematics.md) | `TryEvaluateSequenceObject`, `TryEvaluateSequenceCamera` | [World Demo](sequencer-cinematics.md#world-demo-playback) samples the player and camera together after ticks and before draw extraction. [First-person player](../../apps/first_person_player/player_sequence.cpp) stages object poses from simulation time. Offline capture samples the camera at each scheduled output time. |
| [Network link simulator](networking.md) | `LinkSimulator::Send`, `Receive` | [Headless link session](networking.md#run-the-headless-link-session) drains both directions at BeginTick and sends after EndTick using tick-derived microseconds. |
| [Audio](audio-authoring.md) | `AudioSystem::Service`, `EventAdapter::Update`, content `Loader::Service` | [World Demo gameplay audio](../examples/world-demo.md#gameplay-audio) delivers impacts in tick order before image acquisition and services the loader once per callback. Other consumers include [World Demo room cues](../../apps/world_demo/room_cues.cpp), first-person ambience, `audio-content`, editor preview and startup sound. |
| [Resources](resource-management.md) | `resources::Manager::Service` | [World Demo](../examples/world-demo.md) before level polling, activation and fixed ticks, including held frames. Audio Content and Editor render preview also service their managers. |
| Behavior and Luau | `LuauProvider::Invoke`, `BeginDebug` (per event) | `scripted-game` module on a key press and `tools/script-session` |
| Live properties | `property_binding` codecs | `live-edit-game` callbacks, dispatched by `HostSession::PumpControl` |
| [Shader development](render-graph-authoring.md#persistent-native-compilation-boundary) | `ReloadSession::Service` | [World Demo with live graph reload](../examples/world-demo.md#live-graph-reload) after extraction, using the frame’s monotonic timestamp. Editor Live Preview has its own reload path. |

## Startup and shutdown around the loop

[Module lifecycle](module-lifecycle.md) describes an authored start plan,
polled startup, reverse attempted-start journal and cleanup quarantine.
Only [smoke](../../apps/smoke/internal/lifecycle.h) uses this runner.
[World Demo](../../apps/world_demo/application.cpp) and
[GameHost](../../modules/runtime/game_host/src/frame_presenter.cpp) order
their own startup and rollback. World Demo begins shutdown with
[`Session::Shutdown`](../../apps/world_demo/world.cpp), cancelling any
pending candidate and releasing level leases before renderer teardown.

GameHost starts the window and device first,
then starts World raster work on demand. On shutdown,
[`WorldPresentation::Stop`](../../modules/runtime/game_host/src/world_presentation.cpp)
closes admission and pumps notices for up to five seconds. A failed drain
reports failure and keeps the slot storage and leased content until process
exit. The presenter stops renderer state, destroys the device and releases
the window. See the [lifecycle comparison](#9-the-lifecycle-runner-has-one-consumer).

## Architecture assessment

The original review compared these loops with the
[responsibility boundaries](../../AGENTS.md#responsibility-boundaries-and-incremental-refactoring).
The issue numbers and section links below preserve that history. The
disposition describes the scope of each original finding. A recorded design
decision can leave implementation or qualification work in a follow-up.

### Keep these properties

- **Call sites define the schedule.** Keep input, simulation and presentation
  order visible at the composition root.
- **Account for time by policy.** In the World driver one clamp and rational
  phase preserve tick counts for the same accepted time within the catch-up
  budget. Track clamping, discarded ticks and lifecycle exclusions separately.
  GameHost's frame coupling is an explicit ABI decision.
- **Keep callbacks responsive.** Browser callbacks return while startup or
  rendering is pending. Native pacing uses an injectable clock. Surface
  acquisition and device waits have separate graphics contracts.
- **Preserve the last valid state.** Apply level and module replacement at
  boundaries. Distinguish a rejected replacement from a committed generation
  whose next drawable fails. Separate gameplay faults from presentation errors.

### Findings

| # | Finding | Disposition | Issue |
| --- | --- | --- | --- |
| 1 | [Fixed ticks and input](#1-the-fixed-tick-contract-has-no-engine-implementation) | Exported by GameplayWorld | [#1783](https://github.com/The-Ludus-Project/Ludus/issues/1783) |
| 2 | [Frame-coupled GameHost](#2-game-host-ticks-are-coupled-to-frames) | ABI 1 decision | [#1784](https://github.com/The-Ludus-Project/Ludus/issues/1784) |
| 3 | [Hosted World presentation](#3-the-engine-game-path-cannot-draw-a-world) | ADR proposed, first profile implemented. [Script suspension](#script-suspension-and-world-extraction) withholds extraction. | [#1785](https://github.com/The-Ludus-Project/Ludus/issues/1785) |
| 4 | [Subsystem consumers](#4-subsystems-are-built-ahead-of-any-loop) | Consumer policy adopted, separate integrations | [#1786](https://github.com/The-Ludus-Project/Ludus/issues/1786) |
| 5 | [GameApi players](#5-three-game-api-frame-loops) | Shared update sequence | [#1787](https://github.com/The-Ludus-Project/Ludus/issues/1787) |
| 6 | [GameHost responsibilities](#6-hostsession-concentrates-five-responsibilities) | Command, reload and reply handling split | [#1788](https://github.com/The-Ludus-Project/Ludus/issues/1788) |
| 7 | [Frame bookkeeping](#7-frame-bookkeeping-is-repeated-above-the-rhi) | Shared by the renderer and Editor producers | [#1789](https://github.com/The-Ludus-Project/Ludus/issues/1789) |
| 8 | [Pacing policies](#8-two-pacing-policies-over-one-pacer) | Shared Platform pacer | [#1790](https://github.com/The-Ludus-Project/Ludus/issues/1790) |
| 9 | [Lifecycle runner](#9-the-lifecycle-runner-has-one-consumer) | Open for comparison with GameHost | [#1791](https://github.com/The-Ludus-Project/Ludus/issues/1791) |
| 10 | [RHI entry points](#10-two-rhi-frame-entry-points-and-an-unused-synchronous-api) | Synchronous facade removed | [#1792](https://github.com/The-Ludus-Project/Ludus/issues/1792) |
| 11 | [Input step](#11-the-input-step-contract-names-the-wrong-unit) | Presentation frame documented | [#1793](https://github.com/The-Ludus-Project/Ludus/issues/1793) |
| 12 | [Shared helpers and constants](#12-repeated-helpers-and-constants-in-the-loop-path) | Owners established | [#1794](https://github.com/The-Ludus-Project/Ludus/issues/1794) |

#### 1. The fixed-tick driver lived in the sample {#1-the-fixed-tick-contract-has-no-engine-implementation}

[GameplayWorld](../modules/gameplay/world.md#fixed-tick-driving) exports the
driver and input bridge. The application supplies the tick function and owns
its rules. World Demo, the [first-person player](#first-person-player)
and the [headless link session](networking.md#run-the-headless-link-session)
use the driver. The [loop inventory](#the-loops-that-exist) describes the
other time models.

#### 2. Game host ticks are coupled to frames

The [hosted time model and trace](frame-update.md#hosted-gamehost-time-model)
record frame coupling as the ABI 1 policy. At ordinary speed 30 running
iterations advance half a second of simulation. A hidden native window
still advances at the 10 Hz target. A hidden browser game pauses updates.
`FrameInput` carries fixed delta and simulation time. Neither player passes
a catch-up budget or interpolation alpha to the module.

#### 3. Hosted World presentation {#3-the-engine-game-path-cannot-draw-a-world}

[ADR 0028](../decisions/0028-hosted-world-presentation.md#implementation-status)
is proposed. Its implementation table records the first delivered profile
([#2791](https://github.com/The-Ludus-Project/Ludus/issues/2791)).
[`HostSession::presentFrame`](../../modules/runtime/game_host/src/host_session.cpp)
selects the World path when the session has prepared content and the module
advertises GameApi 1.2 `Capability::WorldFrame`. Otherwise the compatibility
presenter validates `RenderParams` and clears the window.

1. **Extract.** [`WorldPresentation`](../../modules/runtime/game_host/src/world_presentation.cpp)
   borrows one of three [snapshot slots](../../modules/runtime/game_host/src/render_frame_pool.cpp).
   Capacity pressure defers extraction before the callback. A module such as
   the [built-in provider](../../apps/world_provider/world_provider.cpp) appends
   value records to the checked host writer during the call.
2. **Admit.** [`FrameAdmission`](../../modules/runtime/game_host/src/frame_admission.cpp)
   resolves logical keys against the prepared catalog and leases the content
   generation. The last accepted snapshot advances after the pool accepts
   ownership. Rejection keeps the previous image. Resource preparation is
   synchronous in this profile. The ADR's pending resource path is prospective.
3. **Submit.** [`FramePresenter::SubmitWorld`](../../modules/runtime/game_host/src/frame_presenter.cpp)
   draws through Engine Raster on macOS Metal. Other builds report
   `RenderingUnavailable` for windowed World sessions. A headless session
   admits and discards the snapshot without a graphics device.
4. **Acknowledge and release.** For a hosted World, the top-level
   `presented_frames` counter and first `FramePresented` event track host
   submission. The [status reply](../../modules/runtime/game_host/src/host_commands.cpp)
   carries a separate `world` record. Its last presented identity advances
   when the viewport acknowledges compositor submission. The
   [hosted frame tracker](../../modules/runtime/game_host/src/hosted_frame_tracker.cpp)
   supplies notices. Slot retirement requires both producer completion and
   consumer return. A window presented directly by GameHost acknowledges at
   its own submission.

For example, after a reload the active module can be B while the last
accepted snapshot belongs to A. After admission the accepted snapshot can
be B while the viewport still shows A. The
[hosted trace fixture](../../modules/runtime/game_host/tests/world_trace_tests.mm)
checks those identities, pixels, rejection, capacity and late returns.

##### Script suspension and World extraction

A module can advertise `ScriptDebug` and `WorldFrame` together. When its
`Update` returns `ScriptPaused`, the instance holds part of a tick, for
example a transform changed before the gameplay that depends on it.
[`presentFrame`](../../modules/runtime/game_host/src/host_session.cpp)
does not offer that instance for extraction, consistent with
[`ExtractRenderFrame`](../../modules/runtime/game_api/include/ludus/runtime/game_api/api.h)
and [hosted update timing](../development/project-live-reload.md#hosted-update-timing).
This holds from the interrupted iteration until a resumed `Update` completes.
If a fast-forward batch suspends partway, its earlier ticks are not extracted
either, because the instance already contains the partial one.

The loop keeps pumping control, submitting a snapshot that was already
admitted, processing frame notices and releasing leases. The last drawable
stays visible. Stop drains submitted frames while the script is suspended.
Editor Pause is different: its non-advancing updates complete, so their
World is still extracted. If a `Step` under Editor Pause stops at a script
breakpoint, extraction waits the same way until the debugger finishes that
tick; see [hosted update timing](../development/project-live-reload.md#hosted-update-timing)
and [#4395](https://github.com/The-Ludus-Project/Ludus/issues/4395).

The `[script-suspension]` [regressions](../../modules/runtime/game_host/tests/script_suspension_tests.cpp)
run the real loop headless with a provider that advertises both capabilities.
They cover suspension before any completed World, after two, inside a
fast-forward batch, and during an Editor-paused `Step`, then resume, a full
slot pool, Stop, Editor Pause and Step, and a session without a World. The pool
case injects the viewport's notices, so it does not show pixels or GPU
completion on a device. The
[SDK pause fixture](../../tests/sdk_consumer/game_frame/game.cpp) covers the
retained clear colour. See [#4262](https://github.com/The-Ludus-Project/Ludus/issues/4262).

#### 4. Subsystem consumers {#4-subsystems-are-built-ahead-of-any-loop}

The [contributor guide](../../AGENTS.md#build-and-test-conventions) requires a
consumer loop alongside subsystem tests for new per-tick features. The
[consumer inventory](#what-drives-each-subsystem) includes the World Demo
camera director and player pose. [#2808](https://github.com/The-Ludus-Project/Ludus/issues/2808)
added [opening shot playback](sequencer-cinematics.md#world-demo-playback).
It overrides the player's draw position while collision and gameplay keep
using the simulated position. The first-person player's interactive object
clips have a different scope.

[#2812](https://github.com/The-Ludus-Project/Ludus/issues/2812) added
[resource-backed level loading](../examples/world-demo.md#ownership-and-limits).
The session holds a lease on the exact level revision while building the
candidate. Activation checks command capacity and harvest state before
committing the revision. Cancellation or rejection releases only the
candidate. The [session flow tests](../../apps/world_demo/tests/session_flow_tests.cpp)
exercise replacement and retirement.

[#2810](https://github.com/The-Ludus-Project/Ludus/issues/2810) added a
[headless session](networking.md#run-the-headless-link-session) that uses
tick time for both simulated links. Even a message with zero delay must
wait until the next BeginTick because both peers drain their inboxes
before either sends.

#### 5. GameApi players share an update sequence {#5-three-game-api-frame-loops}

Both native paths use `HostSession::RunLoop`. The browser owns its callback,
visibility and presentation. All three use
[`GameFrameSequence`](../../modules/runtime/game_api/src/internal/game_frame.h).
Only a successful `Update` commits the returned `RenderParams` and increments
the frame index. Simulation time advances only for a successful advancing
update. A separate extraction callback reads the live instance, which is
why the [suspension check](#script-suspension-and-world-extraction) matters.

#### 6. GameHost serialization and implementation boundaries {#6-hostsession-concentrates-five-responsibilities}

[`HostSession`](../../modules/runtime/game_host/src/host_session.cpp) serializes
stepping, editing and reload. The [protocol codec](../../modules/runtime/game_host/src/protocol_codec.cpp)
decodes commands. [Command handlers](../../modules/runtime/game_host/src/host_commands.cpp)
dispatch by kind. The [reload transaction](../../modules/runtime/game_host/src/reload_transaction.cpp)
owns Validate → Quiesce → Snapshot → Stage → Commit → Retire.
[Control replies](../../modules/runtime/game_host/src/control_replies.cpp)
queue output and retain results for replay.

#### 7. Frame bookkeeping is repeated above the RHI

The original review found repeated output leasing, close retries and
status translation. The RHI permits one open frame per device. Offscreen and
presented work share its frame slots and retirement ledger.
[`frame_producer.h`](../../modules/graphics/rhi/include/ludus/graphics/rhi/frame_producer.h)
now provides three pieces of that contract.

- `ToRasterStatus` translates `DeviceStatus` for the renderer and RHI
  submission paths, including [lifetime services](../../modules/graphics/rhi/src/internal/lifetime_services.h)
  and [ordered graphs](../../modules/graphics/rhi/src/internal/ordered_graph.h).
- `FrameRecording` tracks the acquired surface, first recording failure and
  retry when a close cannot reserve its submission.
  [RenderGraph](../../modules/graphics/renderer/src/render_graph.cpp) and the
  [editor browser graph](../../apps/editor/src/internal/browser_render_graph.h)
  own recordings. So do the Editor's
  [graph display frames](../../apps/editor/src/internal/graph_display_frames.h),
  for the frame that composes the selection outline. They keep their own five
  image slots, because Qt can hold more images than `FrameProducer` has slots.
- `FrameProducer` adds two output slots, generation leases and a producer
  token for each slot. [RasterViewport](../../modules/graphics/renderer/src/viewport.cpp)
  uses it to publish an output only after a successful frame. The
  [GPU preview job](../../modules/graphics/renderer/src/internal/gpu_preview_services.h)
  submits through `ExecuteOrderedGraph`, which opens and closes the frame itself.
  It records the accepted submission for the slot it wrote, and `PollSubmission`
  publishes that image when the submission completes.

The Editor preview's
[standalone shadow frame](../../apps/editor/src/internal/preview_shadow_frame.h)
owns a `FrameRecording`. A refused submission leaves its frame open, so the
preview retries that close before any other device work and then prepares a new
atlas. A
[reference-backend test](../../apps/editor/tests/preview_shadow_frame_tests.cpp)
runs it beside `RasterViewport` on one device. While the shadow frame is open,
the viewport neither publishes, submits nor closes it.

[Editor render preview](../../apps/editor/src/render_preview.cpp) asks
`RasterViewport::HasOpenFrame` whether to re-enter `Render` for a retained
recording. After a refused frame closes, the preview keeps its last image and
draws the view again.

When adding a producer, force close reservation to fail. Verify that only the
owner retries, pending preparation preserves the last drawable and the lease
survives until its last consumer returns. Keep renderer
decomposition aligned with the [refactoring rules](../../AGENTS.md#responsibility-boundaries-and-incremental-refactoring)
and [renderer priorities](editor-gui-systems.md#implementation-boundaries-and-refactoring).

**Decision (2026-11-19).** Support `FrameTarget::ShouldPresentToSurface = false`
on Vulkan and Metal before adding another standalone submission. A standalone
job must progress while the window has no drawable, including during
minimization. Both modes must share the existing bounded frame slots and fence-based
retirement so offscreen work cannot outlive its resources or bypass the device's
in-flight limit. [#2138](https://github.com/The-Ludus-Project/Ludus/issues/2138)

The previous alternative was to submit through a small presenting target,
such as the Editor's 8×8 shared or 1×1 headless surface or the reference-scene
example's 8×8 target. Those targets kept image work small. A window's drawable
can become unavailable or have a zero extent when minimized, so using its
presenting target cannot guarantee progress for standalone work.

Vulkan, Metal, Direct3D 12, WebGPU and WebGL 2 all accept offscreen-only
targets. These frames skip surface image acquisition, clearing and presentation.
They use a nonzero logical extent and can record explicit texture passes,
compute and transfers. A later presented frame resumes drawable acquisition on
the same device. The Editor's native preview device sets this target once, when
it is admitted. Its viewport, shadow, graph and display frames all record
offscreen, and Qt presents the published images.
[FrameTarget contract](../../modules/graphics/rhi/include/ludus/graphics/rhi/rhi.h)

The Vulkan Wayland fixture uses a host-signaled Vulkan timeline semaphore to hold two offscreen
submissions in separate frame slots. It checks two pending tokens and zero
drawable acquisitions or presentations, then restores drawable availability.
The next presented frame must wait on the first slot's unsignaled fence before
acquiring a real swapchain image. Separate counters verify three completed
submissions and one accepted presentation. The unavailable drawable is simulated
at the Vulkan acquisition boundary, so the fixture does not depend on a particular
compositor's minimize behavior. The gate requires Vulkan 1.2 timeline semaphore
support.
[Vulkan fixture](../../modules/graphics/rhi/tests/rhi_tests.cpp) ·
[Direct3D 12 transfer reference](../../modules/graphics/rhi/tests/d3d12_transfer_tests.cpp)

The Metal Cocoa fixture hides a real window and gates two owned-texture passes
with a CPU-signaled `MTLSharedEvent`. It checks that both submissions stay
pending with zero drawable acquisition attempts and zero presentations. After
restoring the window, the fixture releases the first command buffer at the slot
wait and verifies that it completes before drawable acquisition while the second
submission and its texture retirement remain pending. It then checks three
completed submissions and one native present request for the acquired drawable.
The earlier macOS Cocoa validation instrumented the same fixture to check
`MTLDrawable.presentedTime` through `addPresentedHandler`. The first restored
drawable reported a nonzero display timestamp with Metal API Validation both
enabled and disabled. Some runs reported zero, which Metal also uses for a
dropped frame. The display observation was recorded separately from the native
present request and command-buffer completion. Portable transfer conformance
requires offscreen targets on both Vulkan and Metal.
[Metal fixture](../../modules/graphics/rhi/tests/metal_tests.mm) ·
[Validation record](https://github.com/The-Ludus-Project/Ludus/issues/2138) ·
[Metal presentation timestamp](https://developer.apple.com/documentation/metal/mtldrawable/presentedtime)

Thanks to Uwe Zdun and coauthors for recording design context, alternatives and
consequences together, and to Anton Jansen and Jan Bosch for treating explicit
decisions as part of the architecture.
[Sustainable Architectural Design Decisions, IEEE Software 30(6), pp. 46–53](https://doi.org/10.1109/MS.2013.97) ·
[Software Architecture as a Set of Architectural Design Decisions, WICSA 2005](https://doi.org/10.1109/WICSA.2005.61)

#### 8. Two pacing policies over one pacer

**Resolved.** GameHost and World Demo use [`platform::LoopPacing`](../../modules/platform/include/ludus/platform/frame_pacing.h).
GameHost waits before sampling the frame clock and polling the window. World
checks whether the frame presented before pacing at frame end. Each loop owns
its own schedule. Platform handles visibility changes, caps and phase resets
under the [native pacing contract](high-resolution-time.md#native-frame-pacing).

`ClassifyPaceOutcome` groups outcomes for both reports. GameHost counts
incomplete waits separately and retains the exact last outcome for the editor.
World counts those waits under `Other` and reports presentation-paced frames
separately. The shared [clock trace](../../tests/support/loop_pacing_trace.h)
checks both schedules through a duplicate hide, a reveal and a late wake.

#### 9. The lifecycle runner has one consumer

The [smoke runner](../../apps/smoke/internal/lifecycle.h) journals each
attempted start. [GameHost](../../modules/runtime/game_host/src/frame_presenter.cpp)
now has a renderer on the World path, so [#1791](https://github.com/The-Ludus-Project/Ludus/issues/1791)
can compare actual ownership before deciding whether to share the runner.

| Profile | Current startup dependencies | Cleanup to preserve |
| --- | --- | --- |
| Smoke | Window → RHI → renderer, polled by the authored plan | Clean attempted stages once in reverse order and retain the first failure. |
| Windowed GameHost with World | Window and keyboard sink → explicit device and primary surface → frame tracking → World renderer on first submission | Detach the sink, stop renderer state while the device is alive, reset tracking, destroy the device and release the window. |
| Headless GameHost | Input and optional prepared content, with no graphics acquisition | Discard admitted snapshots, release content and avoid graphics startup and teardown requirements. |

**Proposed comparison.** Inject a failure after device acquisition and before
renderer readiness. Record attempted starts, the first error, cleanup order
and release counts under the current paths and a candidate shared plan.
Check repeated Stop and the headless control. Use that evidence to decide
whether a shared runner preserves the [lifecycle contract](module-lifecycle.md)
without adding graphics dependencies to headless sessions.

#### 10. RHI entry points {#10-two-rhi-frame-entry-points-and-an-unused-synchronous-api}

GameHost and World Demo use explicit device and surface handles. Smoke and
the browser game player use the [global session facade](rhi-gdi.md#current-implementation-and-compatibility).
The [session API](../../modules/graphics/rhi/include/ludus/graphics/rhi/rhi.h)
retains `Start`, `GetStartup`, `SetFrameTarget`, `BeginFrameStatus` and
`EndFrameStatus`. The older synchronous session entry points have been removed.

#### 11. A presentation frame owns the input step {#11-the-input-step-contract-names-the-wrong-unit}

[Input](../../modules/input/include/ludus/input/keyboard.h) documents one
`ConsumeStep` per presentation frame. A frame can consume input and then
skip acquisition. In World Demo, [`InputBridge`](frame-update.md#input-across-frames-and-ticks)
retains edges across zero-tick frames and delivers them once during catch-up.
In GameHost, up to four fast-forward updates share the held mask.

#### 12. Shared helpers and constants {#12-repeated-helpers-and-constants-in-the-loop-path}

[GameApi](../../modules/runtime/game_api/include/ludus/runtime/game_api/checkpoint.h)
supplies `ComputeCheckpointDigest` for modules and host artifacts. The
[presenter](../../modules/runtime/game_host/src/frame_presenter.cpp) uses
FoundationMath's `IsFinite`. The shared
[frame sequence](../../modules/runtime/game_api/src/internal/game_frame.h)
defines the ABI players' 60 Hz rate, fixed delta and 800×600 default extent.
World driver policy remains independently configurable.

### Suggested order

1. Continue [frame producer adoption](#7-frame-bookkeeping-is-repeated-above-the-rhi)
   with a close-retry case for each producer. Compare the
   [lifecycle plans](#9-the-lifecycle-runner-has-one-consumer) independently.
2. Use the [existing consumers](#4-subsystems-are-built-ahead-of-any-loop)
   as regression cases when changing the loop. Check that a rejected level
   leaves the active room intact and a rejected shot keeps the previous
   camera and draws together.
