# Gameplay world storage

`Ludus::GameplayWorld` supplies entity identity, typed sparse pools and native
action primitives and a fixed-tick driver for a game-owned world. The installed
SDK exports the target with its foundation dependencies. The game owns
simulation phases, input mapping, serialization and presentation.

Initialize an `EntityRegistry` with a fixed entity capacity, then initialize each
`ComponentPool<T>` against it during construction. Both operations return explicit
allocation/configuration errors. Pool components must be trivially copyable and
trivially destructible plain state. Initialization reserves dense values, dense
owners and the sparse slot mapping for the whole registry limit. Insertion and
removal subsequently allocate nothing.

`TryCreate` changes its output only on success. `EntityId` contains a nonzero world
identity, slot and generation. `IsAlive` validates all three; `IsActive` also excludes
pending destruction. Release advances the generation and retires an exhausted
slot. World identities and creation sequences fail on exhaustion. Moves transfer
registry ownership and leave the source registry without a world identity.

The game's construction/commit facade owns mutable registry and pool access.
Systems receive a const registry, component values and command recording APIs.
`SetStructuralPhase(false)` prevents registry creation/release and pool membership
changes. These checks remain enabled in release builds. Remove an entity from
**every pool before releasing its registry slot**. Registry release cannot discover
a game's component roster.

`Find` validates pool ownership and the complete dense owner. Its pointer and the
matching owner/value spans are borrowed until structural mutation, pool move or
world replacement. Always check `IsActive` before updating an entity. Pending
entities deliberately retain their values until commit. Persist handles across
phases and asynchronous work. Dense order changes after swap removal; use creation
sequence or authored identity when gameplay priority depends on order.

## Fixed-tick driving

Link against `Ludus::GameplayWorld` and include
`<ludus/gameplay/world/tick_driver.h>`. Create one `TickDriver` per simulation
and pass `Advance` the presentation timestamp, latest gameplay input and a
`TickCallback` containing a `noexcept` function plus optional borrowed state.
The callback runs one fixed tick and returns `Status::Success` after commit.
It owns the completed tick index and returns an explicit failure before
publishing an incomplete tick. The driver returns that exact status, enters
`TickMode::Faulted` and clears its phase. Earlier commits stay visible.

`TickPolicy` defaults to 60 Hz, a 250 ms accepted frame interval and at most
four catch-up ticks per call. Configure the rate to match the callback's
fixed step. Use `Interrupt` when input or timing is interrupted, `Step` for
a single neutral-input tick while paused, and `Reset` when the application has
restored or replaced the simulation. The [frame contract](../../architecture/frame-update.md)
covers input coalescing, interpolation and diagnostics.

The headless SDK fixture in `tests/sdk_consumer/fixed_tick` links only
`Ludus::GameplayWorld` and uses its own simulation state. Configure a copy of
that directory with `-DCMAKE_PREFIX_PATH=<installed-sdk>`, build it, then run
`ctest --test-dir <build-dir> -R ludus_sdk_fixed_tick --no-tests=error`.
The fixture checks the [frame trace and partial-failure contract](../../architecture/frame-update.md#required-verification).

## Realtime light flicker

The [World inspector](../../development/editor-workspace.md#realtime-light-flicker)
authors intermittent dips as a light-relative intensity. The
`ludus/gameplay/world/light_flicker.h` evaluator addresses one dip per time
window using the light's persistent source ID, the window index and the authored
seed. It can sample a timestamp directly, including when replay seeks backward.
With weighted dips, FoundationMath draws one variant using the same address and
a separate random dimension from the start jitter. Each positive-weight outcome
has probability equal to its weight divided by the total. The selected envelope
reserves its full fade-down, hold and recovery before it is placed. A selected
zero-length envelope leaves the light steady for that window. The evaluator
allocates no storage.

Random intensity samples a brightness level directly at 10 Hz. Each level
has an authored whole-number probability, and any probability remaining after
the authored levels uses full brightness. The light holds the sampled value
until the next draw. The seed, persistent light ID and absolute sample index
make the sequence independent of render frame cadence. Native playable
manifests use version 6 for intensity distributions and accept the version 4
single-envelope and version 5 weighted-dip formats.

The built-in first-person native Raster player samples Flicker after
interactions and before [presentation extraction](../../architecture/frame-update.md).
Its clock is the monotonic World-session time since Play started. Fixture playback
supplies scripted session timestamps. The player sends the multiplier through
the raster light list and preserves the light's authored intensity for shadow
allocation and interaction. Reference capture and static lighting use authored
light values.

After every light change of a frame, the player samples each lamp whose
[glow follows its light](../../development/editor-workspace.md#make-a-lamps-glow-follow-its-light).
`PlayerScene::SampleFixtureGlow` divides the light's current intensity by its
authored intensity, applies the Flicker multiplier and clamps the result to
[0, 1]. It writes `RenderGraphItem::DisplayEmissionScale`, which belongs to the
renderer's `Lights` revision, so a dip replaces per-object material data and keeps
the geometry, shadow maps and mesh-light list. The value depends only on the
current light state, so the lamp matches its light at any frame cadence and when
playback seeks backward. `ludus_editor_tests` checks this through the native
player's renderer in `fixture_glow_play_tests.cpp`.

## Durable binding table

`WorldBindingTable` (header `ludus/gameplay/world/binding_table.h`) is the
World-boundary resolution layer for durable identity. It holds two derived
mappings, published and removed together with object activation and destruction:
a sorted contiguous `PersistentObjectKey -> EntityId` forward map, and a
slot-indexed reverse mapping validated by the handle's owner and generation so a
recycled slot never inherits a former object's UUID. The authored records and the
registry stay authoritative; the table is rebuilt, never a second source of truth.

Size the table once with `TryInitialize(registry.GetCapacity())`. Form each
`PersistentObjectKey` from the activating instance scope's `InstanceId` and an
authored `SourceObjectId`, then publish a batch with `TryActivate`: it validates
every candidate against the registry and the existing bindings, reserves forward
capacity through the allocation-failure seam, and publishes both mappings while
advancing the binding revision once. A failed batch publishes nothing and leaves
the active world unchanged. `DetachBinding` removes an entity's binding inside the
registry destruction order, before the slot is released.

`TryResolve(registry, key, outEntity)` performs no I/O and no implicit loading. It
returns a `ResolveStatus` (`Resolved`, `NotResident`, `Missing`, `TypeMismatch`,
`InvalidReference` or `Conflict`), validates the stored incarnation (owner and
generation) on a hit, and drops a stale binding reporting `Missing` when the
incarnation is gone — so unloading and recreating the same durable key yields a
fresh handle while the key stays resolvable. A cached negative result is
invalidated by comparing `GetBindingRevision()`, a monotonic counter advanced on
every publish or removal.

See [the architecture](../../architecture/game-world.md),
[object handles and persistent UUIDs](../../architecture/object-handles-uuid.md#resolution-and-streaming)
and [the reference game](../../examples/world-demo.md) for composition,
transactional candidate loading and phased tick examples.

## Native action wake index

`ActionWakeIndex` reserves a caller-selected number of stable action slots.
Schedule a deadline or an addressed wait with a timeout, then retain the issued
`ActionWaitTicket` in the game-owned action. Each fixed tick, deliver addressed
events with `Signal` before `Capture`. The event wins a deadline tie. Consume the
ticket immediately before stepping the action, since `Cancel` also revokes
tickets that were already captured. Schedule a fresh ticket when the action
waits again. Finish consuming or cancelling the captured tickets before
capturing the next tick.

Scheduled work lives in a deadline heap, with stable slots breaking ties.
Scheduling, event delivery and cancellation update the affected slot directly.
The index reserves memory at initialization and a tick without due waits checks
only the heap root. Call it from the simulation owner thread and keep action
payloads and reservation policy in the game. See the
[World demo replay](../../examples/world-demo.md#native-agent-replay) for a native
and installed-SDK example.

## Follow an authored waypoint route

Resolve the actor, immutable route revision, arrival role and ordered waypoint
keys through the game's World bindings. Pass their active `EntityId` values and
the resolved world-space positions to `FollowWaypointAction::Prepare` from
`ludus/gameplay/world/follow_waypoint_action.h`. Preparation copies up to
`MAX_FOLLOW_WAYPOINT_COUNT` points. An accepted route's points and positions are a
snapshot. Publish edits as a new route identity and prepare that revision at a
simulation boundary. Retiring an identity makes any run still using it stale.

Reserve a different stable `ActionWakeIndex` slot for each action and keep the
index alive for the actions' lifetimes. On each fixed tick, capture the due batch
and dispatch each wake to its slot's action. Dispatch checks the ticket and live
actor, route, arrival and current waypoint references before calling the
game's mover. Apply the intent synchronously for its addressed actor. The
mover chooses speed and sweeps against the game's collision world. Hold the pose
when it is already inside the arrival radius, and return the actual
collision-resolved pose and whether an obstruction prevented progress. The
action visits at most one point per tick. The last point inside the radius
produces `Arrived`. Consecutive obstructed ticks at one point produce `Blocked`
at the route's limit. Progress to another point or an unobstructed tick clears
that obstruction count.

Read the target and result with `GetProgress` and use `TakeCompletion` once to
apply a terminal outcome. For regroup or other destination effects, match the
result's actor, route, arrival role and run identity to the current request.
The game owns any group or volume checks. If an actor or target becomes stale,
inspect `Diagnostic` and `InvalidReference`, resolve the affected binding again
and prepare a new run. `Cancel` accepts the addressed run identity and publishes
`Cancelled`. Preparing a valid replacement revokes the old wake and retires any
undelivered outcome. A rejected replacement preserves the prior action.
`Reset` clears progress and undelivered outcomes, and the slot is ready to reuse.

The native installed-SDK replay at `tests/sdk_consumer/gameplay_agents/waypoints`
uses a compact fork based on the Dolomites Survival first-leg scenario. The two
followers have distinct standing points within a shared regroup volume. The
replay checks the short branch's safe passage beside the ledge, the long branch,
a blocked sweep, and cancellation, replacement, reset and route retirement
while the other follower moves. It compares completed-tick poses, waypoints and
outcomes with serial execution at 30, 60 and 144 Hz presentation. The native SDK
installation check runs this replay. To run it alone, configure that directory
against an installed `Ludus` package, build, then run
`ctest --test-dir <build-dir> -R ludus_gameplay_waypoint_replay -V --no-tests=error`
to inspect each follower’s waypoint transitions and terminal result.
