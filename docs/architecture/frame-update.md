# Frame and tick updates

Status: Baseline implemented. Part of the [game world architecture](game-world.md).
The [GameplayWorld SDK](../modules/gameplay/world.md#fixed-tick-driving) supplies
the driver and input bridge. The [reference guide](../examples/world-demo.md)
covers the sample's rules and session policies. Conditional extensions remain proposed.

A presentation frame services the platform and draws current state. A simulation
tick advances gameplay by a fixed duration. The game specifies the phase sequence
as ordinary function calls; jobs may later change execution without changing the
defined visibility of effects.

## Time and frame ownership

The world reference policy is 60 simulation ticks per second, a maximum accepted
frame delta of 250 ms, and at most four catch-up ticks per presentation callback.
These are configurable application policies and must be recorded with replay
metadata. They are not engine performance guarantees. See the
[hosted GameHost exception](#hosted-gamehost-time-model) for modules using the
game API.

Read the FoundationTime monotonic clock once per presentation callback and
sample one [FrameClock](high-resolution-time.md#elapsed-time-state-and-failure-behavior)
with the 250 ms cap; it is the only clamp. Accumulate accepted elapsed time as a
[rational integer phase](high-resolution-time.md#frame-and-simulation-integration):
each frame adds `elapsed_ns * rate` checked `uint64` units and one tick consumes
exactly `1e9`, so tick counts never depend on how time was split into frames.
While at least one tick remains and the catch-up budget allows it, execute one
tick and subtract its phase. Increment a `uint64` tick index only after a
successful tick; exhaustion stops the session rather than wrapping.

After the budget is exhausted, discard remaining whole ticks and retain only the
fractional remainder. Report the discarded whole ticks and the initial frame-delta
clamp separately. This policy deliberately slows simulation under sustained
overload; it does not skip tick numbers or run physics with an enormous delta.
Render alpha is the remainder over one tick's phase, kept in [0, 1).
For example, 100 ms of debt at 60 Hz is exactly six ticks: four run and two are
discarded. Configuration rejects a zero rate or catch-up budget and any rate/clamp
pair whose largest frame contribution plus remainder could overflow. The [fixed-timestep reference](https://gafferongames.com/post/fix_your_timestep/)
explains why catch-up needs a bound and how interpolation decouples rendering.

```mermaid
flowchart TD
    Pump[Pump platform and input] --> Session[Poll loading and session transitions]
    Session --> Publish[Publish ready level at frame boundary]
    Publish --> Debt[Accumulate accepted elapsed time]
    Debt --> Tick{Tick due and budget available}
    Tick -->|Yes| Sim[Run one fixed simulation tick]
    Sim --> Status{Tick succeeded}
    Status -->|Yes| Tick
    Status -->|No| Fault[Keep inspectable state and draw fault UI]
    Tick -->|No| Trim[Discard excess whole tick debt]
    Trim --> Present[Update presentation and extract RenderFrame]
    Present --> Draw[Render and present or skip frame]
```

Session transitions reset clock debt and the frame baseline. Pause and browser
suspension also reset both; resuming never catches up the time spent paused or
hidden. A hidden browser page stops callbacks, so the input reset it queues
performs the reset. A first callback starts the clock baseline without simulating elapsed
startup time. Accepted, clamped and lifecycle-excluded time remain visible to
diagnostics. Do not busy-wait for
the next tick, a GPU fence, browser readiness, or a worker result in a browser
callback.

Pacing is presentation policy and never changes tick accounting. A browser frame
runs in its presentation callback and never waits. The native outer loop calls a
Platform [frame pacer](high-resolution-time.md#native-frame-pacing) after each
frame, before the next frame reads its timestamp. The pacer waits for an absolute
target with an operating-system wait and resets missed schedules beyond a bounded
lateness. In the reference game, the FIFO swapchain paces presented frames;
frames that present nothing (startup, loading) wait at an idle rate, and an
optional frame-rate cap paces every frame. While the window is minimized or
occluded, every frame waits at a low hidden rate and the simulation drops time,
as for a hidden browser page. Session activation and each visibility change reset
the pacer. Pause stops ticks but keeps presentation on its schedule.

The session selects an explicit simulation mode. Menus and overlays route input
before the gameplay bridge; an overlay cannot accidentally resume simulation.
Loading is an independent transition state and may progress in any mode.

| Mode | Tick policy | Presentation/input policy |
| --- | --- | --- |
| Playing | Accumulate bounded time and run normal ticks. | Gameplay input after UI consumption; render the latest completed world. |
| Paused | No time accumulation; an explicit debug step runs one tick. | UI input only; show exact current transforms. |
| Faulted | No further ticks until restart/replacement. | Responsive fault UI with an optional retained valid background. |

Publishing a level selects its documented entry mode and resets input/time.
Changing mode never executes arbitrary entity callbacks or resumes a worker wait.

## Hosted GameHost time model

Native GameHost at ordinary speed advances one 1/60-second tick per running
loop iteration for both hosted Play and static dispatch. Keep that frame-coupled behavior as the hosted ABI 1 exception
because existing modules use each advancing `Update` for simulation and produce
one render result from the same callback. A slow frame advances one tick with no
catch-up. A minimized or occluded window keeps advancing at the host's 10 Hz
target. The running iterations that observe hide and restore also tick.
Visibility resets pacing for the next iteration, with no catch-up. Editor Pause
freezes simulation. A successful Step advances one tick and leaves the session
paused. Existing admitted modules continue to use the same ABI. A module can
derive a press from the held mask on an advancing update. A Platform focus
reset suppresses a key held through the reset until release.
The [callback contract](../development/project-live-reload.md#hosted-update-timing)
and [comparison below](#hosted-timing-trace) give the observable behavior.

Browser sample players share that per-callback timestep and simulation
accounting. Browser animation callbacks supply the cadence and the sample
suspends updates while the page is hidden or paused. Presentation may skip a
frame independently of whether an update completed.

### Hosted timing trace

Run `python3 scripts/python/hosted_time_model_trace.py` from the repository root.
The model uses the [host loop and callback](../../modules/runtime/game_host/src/host_session.cpp)
and the [reference driver's phase and lifecycle rules](high-resolution-time.md#frame-and-simulation-integration)
at source revision `a6f5a593c`. It feeds both policies identical integer nanosecond
timestamps. The existing GameHost startup and Pause/Step session cases also
passed (45 assertions). This is a deterministic callback model and direct
fixture callback replay. The timestamps are scripted inputs to the model.

The GameHost lane counts `Update` calls, including the initial update and paused
render updates. The bounded lane counts simulation callbacks and has a separate
display pass for each outer sample. Fast-forward is outside the trace. Tick
numbers below are one-based and simulation time is cumulative after each phase.
The fixture model moves one unit each tick at 60 units per second and records
one discrete event on the Space press. The GameHost API supplies a held mask, so
that lane derives the press from its sampled transition. The bounded lane
retains a sampled edge until its first advancing tick. The binary compatibility
probe below uses the SDK fixture's own motion and ignores the held mask.

| Phase and timestamps (ms) | GameHost callbacks / advancing ticks / total simulation ms | Bounded callbacks / advancing ticks / total simulation ms | Discard and input |
| --- | --- | --- | --- |
| Visible start and cadence at 0, 16.666667, 33.333334, 50 | 4 / 4 / 66.667 | 3 / 3 / 50 | The bounded lane establishes a baseline at 0. No edge. |
| Delayed frame at 350, Space newly held after a press at 100 | 1 / 1 / 83.333 | 4 / 4 / 116.667 | GameHost consumes the derived press on tick 5. The bounded lane consumes it on tick 4, clamps 50 ms and discards 11 whole ticks (183.333 ms). |
| Hide at 375, then sample at 475 and 575 | 3 / 3 / 133.333 | 0 / 0 / 116.667 | The bounded lane excludes 225 ms. Space stays physically held through the focus reset and neither lane sees another press. |
| Restore at 675, then sample at 675.000001 and 691.666668 | 3 / 3 / 183.333 | 1 / 1 / 133.333 | The bounded lane excludes the last 100 ms of hidden time and uses 675 as its new baseline. Space remains suppressed. |
| Pause at 700 | 1 / 0 / 183.333 | 0 / 0 / 133.333 | The bounded lane excludes 8.333332 ms and clears 80 phase units (about 1.333 ns) of carried debt. No edge. |
| Paused Step at 716.666667 | 2 / 1 / 200 | 1 / 1 / 150 | One successful advancing callback. GameHost also runs the regular paused render callback in the same iteration. The bounded lane excludes 16.666667 ms of wall time. No edge. |
| Still paused at 733.333334 | 1 / 0 / 200 | 0 / 0 / 150 | The bounded lane excludes 16.666667 ms. No edge. |

GameHost has no simulation debt to discard. Its telemetry clamps 50 ms on the
delayed row, independently of simulation. A visibility change by itself resets
the pacer. The trace also supplies a Platform focus reset on hide and restore
with Space held, so the input snapshot suppresses Space until release. The
single press stays consumed across those resets. A visibility change alone
does not synthesize a fresh press.

An independent reader of the summary predicted one advancing update and a
possible derived press on the delayed sample, and continuing hidden ticks with
no fresh press while Space remained suppressed. Both predictions matched the
trace. The reader flagged when the hide/restore iteration advances and which
input snapshot Step sees. The summary and callback contract now specify both.

#### Display cadence comparison

Both visible schedules span the inclusive interval from 0 to 100 ms. The 60 Hz
schedule uses the even-numbered rows below. The faster schedule is a
counterfactual input to the frame-coupled policy, whose native pacer normally
targets 60 Hz. The press occurs at 25 ms and Space stays held. The discrete
event is presented once at the sample that consumes the press. Position is
continuous, so the bounded display interpolates previous-to-current position.
The pair stays the same when a display sample runs zero ticks. Alpha values
are rounded here, since the model rounds sampled timestamps upward to whole
nanoseconds. The GameHost display takes the completed state directly and has
no interpolation fraction.

| Sample at 120 Hz | Time (ms) | GameHost tick at 60 Hz | GameHost tick at 120 Hz | Bounded display pair and alpha at either cadence where sampled |
| --- | --- | --- | --- | --- |
| 0 | 0 | 1 | 1 | (0, 0) at 0 |
| 1 | 8.333334 | — | 2 | (0, 0) at 0.5 |
| 2 | 16.666667 | 2 | 3 | (0, 1) at 0 |
| 3 | 25 | — | 4, press | (0, 1) at 0.5 |
| 4 | 33.333334 | 3, press | 5 | (1, 2) at 0, press on tick 2 |
| 5 | 41.666667 | — | 6 | (1, 2) at 0.5 |
| 6 | 50 | 4 | 7 | (2, 3) at 0 |
| 7 | 58.333334 | — | 8 | (2, 3) at 0.5 |
| 8 | 66.666667 | 5 | 9 | (3, 4) at 0 |
| 9 | 75 | — | 10 | (3, 4) at 0.5 |
| 10 | 83.333334 | 6 | 11 | (4, 5) at 0 |
| 11 | 91.666667 | — | 12 | (4, 5) at 0.5 |
| 12 | 100 | 7 | 13 | (5, 6) at 0 |

GameHost completes seven ticks at 60 Hz and thirteen at 120 Hz, ending at
positions 7 and 13. Both runs deliver one event. The bounded lane completes six
ticks at either cadence, ends at simulation position 6 and displays position 5
at 100 ms with one event delivered. At 120 Hz it has seven samples without a
tick, including the baseline. The first extra sample repeats position 0.
Later extra samples interpolate between the same completed tick pairs.
This applies Shaw, Liang, Green and Sun's distinction between simulation and
display rates to the trace.
[*The Decoupled Simulation Model for Virtual Reality Systems*](https://www.sfu.ca/~shaw/papers/chi92-MRToolkit-Shaw.pdf)

### Existing SDK module and follow-up

The binary probe used the already-built macOS arm64 Development
`game_fixture_A.so` from SDK revision
`01f5ecf23676b8f202a258af7fcc5459e49b34ab`, built with Clang 18.1.8 and libc++,
ABI 1.1. SHA-256 was
`afc0ad282a53749ae6c8d2708ab82d2093a559954cabba06a731e706b60fdbfc`.
The probe queried its exported table, created a fresh instance for each lane
and replayed the model's `--callbacks` output through `Update`. All callbacks
returned `Ok`. It read position from `RenderParams::Uniform0` and the module's
recorded time from checkpoint field 6. The module adds
`velocity * speed * DeltaSeconds` on each advancing update, copies
`ElapsedSeconds` as that tick's starting time and ignores `FrameIndex`. The
host's callback ordinal still changes for any module that reads it.

| Stress phase end | GameHost position / last recorded tick start (ms) | Bounded position / last recorded tick start (ms) |
| --- | --- | --- |
| Delayed frame | 0.05 / 66.667 | 0.07 / 100 |
| Hidden | 0.08 / 116.667 | 0.07 / 100 |
| Restored | 0.11 / 166.667 | 0.08 / 116.667 |
| Paused after Step | 0.12 / 183.333 | 0.09 / 133.333 |

**Timing compatibility.** The fixture advances whenever `Paused` is zero.
Changing when it receives those callbacks changes its position and recorded
time even when each callback retains the same delta. The experiment's 60 Hz
and 120 Hz runs end at 0.07 and 0.13 for the frame-coupled lane, and at 0.06 for
both bounded runs. The bounded replay measures the consequence of changing
callback scheduling. The standalone probe calls the table directly. It does
not exercise window events or the ordinary loader and presenter for this trace.

**ABI compatibility.** `GameApiTable::StructSize` negotiates the function table.
The 40-byte ABI 1 `FrameInput` has no size field and that negotiation cannot
authorize an appended payload. Under this decision, an admitted older module
and a newly built ABI 1 module use the same callback, layout and timing.
Existing [loader version and SDK identity checks](../../modules/runtime/game_host/src/module_loader.cpp)
still apply before `Create` or `Update`. A future incompatible timing or
payload contract needs its own explicitly versioned callback and payload or a
new ABI major with explicit rejection before Update.

[#1787](https://github.com/The-Ludus-Project/Ludus/issues/1787) owns the shared
player implementation. The [native hosted replay](../../modules/runtime/game_host/tests/hosted_timing_replay_tests.cpp)
loads an ABI 1.0 module and an ABI 1.1 control through the ordinary loader and
runs the same `HostSession::RunLoop` used by Editor Play. It drives the native
keyboard sink with normalized key and focus events, reports visibility from a
scripted window, and sends Pause and Step over the real control stream. The
headless presenter validates the callback's render result. The replay measures
the native pacer's response to a 300 ms stall and checks each callback's
ordinal, delta, starting simulation time, held actions, pause flag and position.

| Phase end | Completed callbacks | Advancing ticks | Position |
| --- | ---: | ---: | ---: |
| Delayed frame | 5 | 5 | 0.05 |
| Hidden at 10 Hz | 8 | 8 | 0.08 |
| Restored at 60 Hz | 11 | 11 | 0.11 |
| Paused | 12 | 11 | 0.11 |
| Step and the regular paused render | 14 | 12 | 0.12 |
| Still paused | 15 | 12 | 0.12 |

Space produces one derived press on tick 5. The restore baseline carries Space
as physically held and suppresses it until release. Both visibility transitions
re-anchor the next pace. The stalled sample advances one tick.

To replay against an archived `BLegacy` fixture, set
`LUDUS_HOSTED_TIMING_ARCHIVE` to its absolute path and run
`ludus_game_host_session_tests '[timing][abi]'` from a configured native build.
The session loader requires the archive to carry that build's exact test SDK
identity. Linux x86-64 qualification used Clang 23.1.4 and an ABI 1.0 fixture
built from the source and ABI headers at pre-consolidation revision `2d8c07b7a`
with the validation host's `9bdcad3d1` SDK identity. The archived binary stayed at SHA-256
`367a7cfcca91360178d6c04df63ec6560572e316da4aa6efd60d7893cad8a628`
through the replay. The [loader controls](../../modules/runtime/game_host/tests/loader_tests.cpp)
verify that an invalid table header or mismatched SDK identity is rejected
before any player update.

If the product requires simulation to track wall time at both display cadences,
the cadence trace invalidates frame coupling for that requirement and should
drive a new versioned contract.

## Input across frames and ticks

The input module's step and a gameplay tick are not automatically the same unit.
The driver's `InputBridge` samples normalized input after event pumping and
retains pending gameplay edges until a tick consumes them. Preserve the existing
[action semantics](../../modules/input/include/ludus/input/actions.h), especially
`Cancelled`, which does not fabricate `Released`.

The bridge keeps the final held and axis values and coalesces press and release
edges for one action. A quick press and release can carry both edges with a final
unheld value. Cancellation clears earlier input and queues one cancellation edge.
One tick consumes the pending edges, and additional catch-up ticks reuse the
held and axis values. When a frame runs zero ticks, its edges remain pending.
Several presses before a tick coalesce into one. Rhythm and text-sensitive
gameplay use a separate ordered queue with its own bounds and overflow policy.

Input sampled now applies to the first following tick, including the oldest
catch-up tick. Timestamp-based historical assignment is outside the jam baseline.
Replay records the resulting `TickInput`, not raw event timing. UI handles its
own frame input, and consumed actions do not enter the gameplay bridge.

On focus loss, suspension, binding replacement, pause, or level activation, clear
pending presses and cancel held gameplay actions. On resume, require previously
held controls to be released before accepting them again. This prevents a key
held through a menu or transition from triggering an unintended attack. The bridge
must handle loss/reset signals before ticking even if no normal key release arrives.

## Simulation phase contract

The sequence below is a concrete baseline for a movement-and-interaction game.
Systems may be omitted or renamed, but changes to effect timing must update this
contract and its tests.

| Phase | Reads | Writes and outputs |
| --- | --- | --- |
| BeginTick | Accepted completion batch, previous spawn outcomes, `TickInput`, due timers if used | Clear tick-local queues, apply valid owned results, consume outcomes, snapshot due timer records, capture previous transforms. |
| Intent | Active player/AI state, input, current positions | Movement/attack intent, timers, AI state. |
| Motion and collision | Intents, motion, transforms, level geometry | Current transforms/velocities and typed collision/trigger events. |
| Player pose (World Demo) | Active player, prepared clip, fixed step | Advance playback and evaluate the component pose. Stage the weapon tip and its radial reach through the [native modifier pipeline](skeletal-animation.md#a4-native-modifiers). |
| Player pose (Character demo) | Accepted input, fixed step | Advance the motor, gait, upper-body layer and recoil, solve feet and the support hand, and publish the skinning palettes. Presentation uploads them after the tick. See [A5](skeletal-animation.md#a5-skinned-character-and-demo). |
| Gameplay consequences | Collision/attack events, required joints, health, objectives | Damage, rewards, outcomes, pending-destroy flags, spawn/destroy commands, presentation requests. |
| Commit | Recorded structural commands | Preflight then publish complete spawns/removals, invalidate destroyed handles, produce next-tick spawn outcomes. |
| EndTick | Updated world and staged presentation requests | Validate optional debug invariants, publish completed tick number, tick trace, and this tick's presentation requests. |

Completion application may write existing values and queue structural commands;
it cannot directly change pool membership. Clear queues from the previous tick
before applying new results, and preserve the separate spawn-outcome queue until
its consumers have read it. BeginTick captures previous transforms after applying
any accepted teleports or other background state changes. A teleport sets previous
and current transforms equal to avoid interpolation across the jump. New entities
get equal history at commit. Ordinary motion then updates only current transforms.

`RunTick` is a normal call chain with explicit world/input/context parameters and
a returned status. It does not discover methods through reflection or invoke a
per-entity virtual callback. Call sites are the authoritative order. Each system
declares reads, writes, events produced/consumed, and structural commands in its
nearby documentation. The world is mutated only by its owning main thread.

If a phase reports a simulation fault, stop the chain and future ticks. An
incomplete tick is not published as successful or replayable. Keep the inspected
world for diagnosis; render the fault UI and restart from the level definition.
There is no hidden tick rollback. Presentation clocks and platform pumping
continue so the application remains responsive. Do not extract gameplay draws
from the partial tick. A retained last valid render frame may serve as the fault
screen background while its asset references remain valid.

## Events and same tick consequences

Events describe facts that happened; commands request a future structural change.
`CollisionEntered`, `DamageApplied`, and `SpawnCommitted` are typed value records,
not callbacks. They include the tick and relevant handles/values. Queues belong
to the game world and are reset after their declared consumers have finished.

Collision events generated during Motion are consumed in Gameplay in the same
tick. Damage/reward resolution occurs there through explicit functions. Visual
and sound requests are staged for the presentation outbox. Consumers do not
recursively republish into a queue currently being traversed; use a separate later
queue or a direct named function when a consequence has another consequence.
Avoid an unbounded drain-until-empty event loop.

Stage each tick's presentation requests locally, including any spawn effect
produced after commit. Publish that batch to the persistent outbox only when
EndTick succeeds; a fault discards the incomplete tick's requests. Preflight
required outbox capacity before structural playback. Audio/renderer services are
never called from the simulation phases, so an abandoned tick cannot already
have played a sound. Requests from earlier completed ticks remain deliverable.

Collision state distinguishes enter, stay, and exit; a trigger reward uses enter
or a one-shot state so it is not awarded every tick. Handle pairs are canonicalized
and ties have a documented stable ordering. Destroying an entity removes its
contact-cache membership at commit. If a game needs exit-on-destroy behavior,
emit a separately specified removal event with copied data; never dereference a
destroyed component to fabricate a late exit.

The outbox persists across all ticks in a frame and across skipped render frames.
Audio/presentation delivery consumes each request once, independently of whether
image acquisition succeeds. Persistent UI such as score reads the latest state;
critical transitions live in session state. Optional particles and duplicate
cosmetic sounds can be dropped under a documented bound with a counter. Required
gameplay events fail explicitly on overflow.

Discrete effect records include world identity, originating tick, an event
sequence, and copied anchor/appearance data. An effect never looks up a destroyed
entity to find where it happened. The first implementation delivers effects after
successful ticks without adding another wait for interpolated rendering. Birth,
removal, and impact effects therefore use the explicit discontinuity/anchor policy;
ordinary transform interpolation cannot undo their logical occurrence. If future
buffered render snapshots add latency, pair visual records with their presentation
timeline and use a delivery cursor. Dropping a snapshot must not lose or duplicate
its discrete effects. Level activation clears old-world cosmetic records through
the presentation owner and releases their leases safely.

## Timers and decision cadence

Gameplay waits use simulation tick numbers. Store simple cooldowns or delayed
transitions directly in the owning component as a `uint64` deadline. For example,
an attack in tick N with a 30-tick cooldown becomes eligible at N+30. An unused
deadline has an explicit inactive flag. Checked addition reports exhaustion;
deadlines never wrap. Pause does not advance them, and single step advances normal
gameplay time. UI/loading timeouts use their own clock and cannot expire gameplay
cooldowns while paused.

Add a bounded, typed `TimerQueue` only when the game needs events addressed to
other entities or timers without a natural component owner. Its records own a
typed payload, due tick, insertion sequence, and full target handle where needed.
At BeginTick, snapshot the due set in `(DueTick, Sequence)` order for consumers in
the declared Intent/Gameplay phase. Check target activity again at delivery.
Scheduling during a tick has a minimum delay of one tick, including a requested
zero delay; due-set traversal cannot recursively grow. Recurring periods are
positive and compute the next deadline from the previous due tick. Cancellation
uses a generation-checked timer ID if IDs escape; world replacement clears timers.
Cancellation suppresses an already-snapshotted record if it has not been delivered;
consumers validate its current cancellation state before producing an effect.
Authoritative timer overflow faults explicitly. A small linear scan is sufficient
initially; a heap or timing wheel needs measured queue size/cost.

Motion and collision run every tick. Expensive AI decisions may run every N
ticks, with a positive period declared by the game and an initial phase derived
from creation sequence to spread work. The last valid intent is retained between
decisions; target validity and urgent interruption checks still run every tick.
This cadence is simulation policy recorded with content/replay metadata. It must
not adapt silently to frame rate or a wall-clock CPU budget. Deterministic
incremental work uses a fixed number of work units per tick. These choices adapt
the [scheduling chapters](game-world-gems-review.md#waiting-and-update-cadence)
without introducing an OS-style scheduler into gameplay.

## Presentation and rendering

Presentation runs once per callback after successful ticks, using the latest
completed world. Camera smoothing, UI animation, and cosmetic animation may use a
bounded frame delta; gameplay collision or attack timing remains in fixed ticks.
At pause, render current transforms without interpolation so the visible world
matches the inspected tick exactly.

The World demo's sprite clips are such an animation. After extraction, the
application gives `SpriteAnimator` the time since the last presented frame, or
zero while it is paused or hidden. The animator reads the `RenderFrame` and never
writes to the World. See [Actor sprites](../examples/world-demo.md#actor-sprites).

For normal interpolation, alpha is accumulator / tick duration. Interpolate
previous-to-current transforms into `RenderFrame` without writing the result back
to gameplay. This introduces roughly one simulation tick of visual delay, a
chosen smoothness tradeoff. Teleports, newly spawned entities, and explicit
discontinuities use equal previous/current values. UI and cosmetic effects may
use separate presentation state.

[World Data extraction](../development/render-graph-world-data.md#refresh-world-data-after-world-transforms)
runs here, after interpolation and before view admission, so records use the
same poses as visibility. It reads no clock. The host reports each presented
pose that changed, and a paused frame reports none.
[World Data publication](../development/render-graph-world-data.md#publish-world-data-across-frames-in-flight)
follows between frames. It polls earlier uploads, starts new ones and selects the
snapshot that every view of the frame draws. It also runs while paused, so
pending uploads finish. It reads the monotonic clock only to measure latency.

For the GameHost boundary, see the proposed
[hosted World presentation contract](../decisions/0028-hosted-world-presentation.md).

`RenderFrame` owns reusable arrays of camera data and draw values plus logical
asset references. No draw contains a component pointer, JSON view, or callback
into gameplay. Sort draws with an explicit layer/depth/tie key. Initial extraction
is single-threaded, and the renderer consumes the frame before its storage is
reused. Reserve normal scene capacity during loading; required draw overflow is
reported rather than quietly making entities disappear.

The [sprite adapter](renderer-systems.md#atlas-backed-sprites) owns its atlas
textures and their readiness. Required textures or
meshes need loading readiness before level activation, or an explicit placeholder
policy for optional visuals.

All current RHI calls remain on the main thread. A skipped/minimized frame does
not undo simulation or repeat sound requests. Device loss follows the graphics
session's existing failure/restart contract. Frame CPU storage may be reused only
after consumption/copy; GPU resources and upload storage follow actual completion
and retirement requirements. Logical asset references are resolved by the
renderer, whose leases must outlive submitted work.

## Background work and eventual jobs

Timers and small state machines handle waiting gameplay. A coroutine can later
express a scripted sequence, but it cannot retain borrowed component references
across suspension. Fibers are not a requirement for these behaviors.

Cooperative AI sequencing answers when an action resumes. A CPU job answers where
independent computation executes. Keep those concerns separate: no worker waits
for an entity's cooldown, next animation frame, or user input.

Background requests contain owned immutable inputs, a world identity, full target
entity ID when applicable, a request ID, and a revision of the requested state.
For example, a path result identifies both the entity and its current destination
revision. Completion produces owned result data with an explicit status. It never
mutates a live world or calls the RHI.

At BeginTick, take a bounded snapshot of available completions and apply that
batch in request-ID order. Results arriving after that snapshot wait until the
next tick. Validate world identity, entity activity, revision, and request state;
discard stale results with counters. Request-ID ordering only orders the available
batch; it does not make arrival timing deterministic. Replay records accepted
results and their actual application tick. Gameplay needing deterministic
readiness must use a deterministic in-tick algorithm or an explicit simulation
barrier/loading state.

Cancellation prevents application, not necessarily execution. Task input/result
storage stays owned until the worker or callback acknowledges completion. World
replacement revokes application through identity checks without freeing storage
a task still uses. Bound outstanding requests and drain/reclaim their storage
during shutdown through the owning service; never retain a pointer to a destroyed
session in a delayed callback.

For the first native workers, transfer completions through a bounded queue with
a short standard mutex-protected ownership move. Reserve one completion slot per
admitted request, counting queued and executing requests together. Keep storage
reserved until the result is consumed/reclaimed; reject new admission explicitly
when full. Workers never append directly to the session's completion array.
Main-thread polling does not wait for jobs to finish. Debug builds assert queue
ownership/thread roles; traces report occupancy and rejected admission.

Dedicated single-producer/single-consumer queues are a later measured alternative,
with explicit producer/consumer roles and backpressure. Historical samples using
plain `volatile` indices are not valid portable C++ synchronization. Publish and
consume through standard locks or a reviewed atomic protocol with the necessary
happens-before relation, including result lifetime. See the
[C++ data-race rules](https://eel.is/c++draft/intro.races) and
[atomic ordering](https://eel.is/c++draft/atomics.order). A queue only transfers
ownership; it does not make concurrent reads of a mutable world safe.

Start with serial or incremental implementations. Add a worker pool only when a
profile identifies work worth the dispatch and synchronization cost. Initial
parallel candidates include independent path queries, visibility tests, or pure
animation evaluation over a snapshot. Workers write separate output ranges or
per-job buffers. Merge with explicit stable keys. Do not concurrently append to
one unsynchronized `Array` or let a worker hold an unconstrained mutable world.

If dependencies grow, represent ready tasks and completion edges without blocking
workers on unfinished jobs. Fibers are a later option when measured nested waits
and suspended call stacks justify their portability/debugging cost. A dedicated
render thread requires a revised RHI owner contract, bounded snapshots, backpressure,
and resource retirement rules before implementation.

A later job is bounded run-to-completion work over owned inputs or a protected
immutable snapshot. Split `A -> wait for B -> C` into dependent jobs; only ready
jobs enter execution. Prepare/freeze declared edges before submission, reject
cycles or missing prerequisites, and use generation-checked handles for recycled
job records. Completion has explicit success, failure, and cancellation outcomes;
an absent/recycled prerequisite must not be mistaken for successful completion.
Dependent work runs only under its declared outcome policy, and inputs remain
alive until every reader completes. Keep a serial executor of the same functions
to compare correctness and dispatch cost. These are future acceptance conditions
from the [parallelism review](game-world-gems-review.md#parallel-execution-and-communication),
not a requirement to build a scheduler for the jam game.

Browser pthread builds require COOP/COEP deployment support and cannot simply use
blocking main-thread waits. Maintain a serial browser target and check the pinned
toolchain when adding threading. These restrictions are documented by
[Emscripten](https://emscripten.org/docs/porting/pthreads.html); the main-thread
baseline also follows Ludus's current graphics contract.

## Pause stepping and replay

Pause stops gameplay ticks, resets clock debt, and clears/cancels gameplay input.
UI and loading continue. Single step executes exactly one normal fixed tick with
an explicit supplied input record, defaulting to neutral. It consumes a captured
completion batch like a normal tick; the debugger can instead hold completions
to isolate a scenario. Step does not manufacture elapsed wall time. Restart
constructs a new world and resets gameplay/presentation history.

A replay mode feeds recorded `TickInput` and accepted completion records into the
same tick function. Hash selected canonical gameplay values at EndTick to identify
the first divergence. Record entity references using authored IDs or per-world
creation sequences and rebind them to this replay's runtime handles. Never persist
raw process world IDs or assume that a recorded handle belongs to a new session.
Normalize request identities similarly when replaying accepted completion records.
Exclude pointers, padding, process world IDs, pool order, GPU handles, and
presentation interpolation from state hashes. Save random stream states or the
initial seed plus defined call ordering. Fixed ticks and stable queues help
reproducibility; they do not establish cross-platform floating-point determinism.

## Required verification

Verify zero-tick frames retain input edges; catch-up consumes edges once; held
values persist; press/release coalescing and cancellation match policy; and UI
consumption does not leak into gameplay. Check clamp/catch-up discard accounting,
pause/resume, suspension, and single-step behavior.

The World Demo and independent [installed SDK fixture](../modules/gameplay/world.md#fixed-tick-driving)
exercise the same frame trace. At 0 ms the driver establishes a baseline.
At 5 ms it queues a press and runs no ticks. At 105 ms a release arrives and
the driver runs ticks 1–4. Only tick 1 receives the press and release, with the
action unheld. The frame discards two whole ticks and retains 300,000,000 phase
units. A second SDK case supplies enough time for multiple ticks and fails the
second callback. The first commit survives, the caller receives the exact
error, and the faulted driver makes no further calls.

Use a headless scenario to prove event consumption, one-shot trigger rewards,
pending-destroy filtering, end-tick spawn visibility, fault behavior, and teleport
interpolation. Test multiple ticks per frame and skipped render frames for
exactly-once presentation requests. Apply a completion after entity destruction,
after destination revision changes, after level replacement, and after shutdown.
Replay the same recorded scenario and compare canonical state per tick on the
same build. Profile representative entity counts before changing scheduling.

Verify equal-deadline ordering, cancellation/stale timer targets, zero-delay
deferral, paused deadlines, and fixed AI cadence across different frame rates.
Fault after staging a sound and prove it is not delivered; preserve earlier
successful-tick requests. Saturate completion admission, cancel outstanding work,
and prove every reserved slot/result is eventually reclaimed. Any future parallel
path also requires a race/lifetime check and equivalent serial/parallel outcomes
for a fixed set of accepted results.
