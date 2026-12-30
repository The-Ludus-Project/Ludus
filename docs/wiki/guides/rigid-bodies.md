---
description: Build against the installed PhysicsRigid SDK, step a world headlessly, time commands, handle failures and replay a run, natively or in Wasm.
---

# Simulate rigid bodies

Use `Ludus::PhysicsRigid` to drop, stack, push and bounce rigid bodies in a
fixed-tick world, with no editor or renderer. The same code builds natively
and for Emscripten from the installed SDK. The rigid world reserves its
tables at initialization. You can grow contact and solver tables between ticks.
Stepping never allocates. This guide shows the usual steps. The
[rigid module page](../../architecture/physics-rigid.md) holds
the full contracts, solver model and evidence.

## Link the SDK

Find the component in your project's `CMakeLists.txt`. `PhysicsRigid` brings
`PhysicsCollision` and the foundation targets with it.

```cmake
find_package(Ludus CONFIG REQUIRED COMPONENTS PhysicsRigid)
add_executable(my_simulation main.cpp)
target_link_libraries(my_simulation PRIVATE Ludus::PhysicsRigid)
target_compile_options(my_simulation PRIVATE -fno-exceptions)
```

Configure with a `CMAKE_BUILD_TYPE` (for example `Debug` or `Release`) that
matches the installed SDK; the SDK's bundled dependency configurations require
it.

For the browser, build and install the web SDK from the
`web-emscripten-development` preset (`cmake --install
out/build/web-emscripten-development --prefix <web-sdk>`), then configure the
same project with Emscripten's toolchain file and `<web-sdk>` as
`CMAKE_PREFIX_PATH`. The physics calls, settings, units and status results are
the same as natively. Link flags:

| Flag | Needed |
| --- | --- |
| `-fno-exceptions` | Always, when compiling and linking, as natively |
| `-sENVIRONMENT=node` or `-sENVIRONMENT=web` | Where it runs: Node for headless programs, `web` for a page |
| `-sEXIT_RUNTIME=1` | For a headless program whose exit status reports success |
| `-sALLOW_MEMORY_GROWTH=1` | Unless `-sINITIAL_MEMORY` is large enough for every table you reserve: `TryInitialize` allocates them all at once |
| `-sASSERTIONS=1` | Optional; Emscripten's own runtime checks while debugging |

The [installed example](#check-a-prediction-with-the-runnable-example) includes a complete headless CMake project.
On wasm32, `usize` (counts in `StepResult` and the export results) is 32 bits
wide: write counts to logs or files with an explicit width.

## Create a world and its bodies

A world owns one collision world. Shapes live in a `GeometryStore` that you
create first and keep alive for the world's lifetime: declare the store
before the world (and before any checkpoint) so that it is destroyed last.
Each collider takes its own lease on its shape, so you may release your own
lease with `store.TryRelease` once the bodies exist. Choose initial capacities
when you initialize. Only the four [step limits](#handle-a-failed-step) can grow.

| Setting | Set it to |
| --- | --- |
| `MaxBodies`, `MaxColliders` | The most bodies and colliders alive at once |
| `MaxPendingCommands` | The most forces, impulses and targets admitted before one step |
| `MaxContactPairs`, `MaxContactPoints` | Touching collider pairs and their points; zero disables contacts. A pair of convex shapes makes at most `collision::MAX_CONTACT_PATCH_POINTS` (4) points, a pair with a mesh at most `collision::MAX_CONTACT_PAIR_POINTS` (32) |
| `MaxSolverRows` | `MaxContactPoints * CONTACT_POINT_ROW_COUNT` |
| `MaxIslands` | Groups of dynamic bodies that touch; `MaxBodies` is always enough |
| `MaxSurfaceMaterials`, `MaxContinuousBodies` | Only if you use materials or continuous collision |

To size the contact tables from a real scene, run it with generous maxima and
read the high-water marks: `GetContactDiagnostics().PairHighWater` and
`PointHighWater`, and `GetSolverDiagnostics().RowHighWater` and
`IslandHighWater`, which include ticks that failed.

```cpp
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/rigid/rigid_world.h>

using namespace ludus::physics;
using ludus::foundation::BorrowedView;

collision::GeometryStore store;
collision::ShapeHandle floorShape;
collision::ShapeHandle ballShape;
if (store.TryInitialize({ .MaxShapes = 16 }) != collision::Status::Success ||
    store.TryAddPrimitive(collision::MakeBoxShape({10.0, 0.5, 10.0}), floorShape) != collision::Status::Success ||
    store.TryAddPrimitive(collision::MakeSphereShape(0.25), ballShape) != collision::Status::Success)
{
    return false;
}

rigid::RigidWorld world;
if (world.TryInitialize(store,
                        {
                            .MaxBodies = 64,
                            .MaxColliders = 64,
                            .MaxPendingCommands = 256,
                            .MaxContactPairs = 128,
                            .MaxContactPoints = 512,
                            .MaxSolverRows = 512 * rigid::CONTACT_POINT_ROW_COUNT,
                            .MaxIslands = 64,
                        }) != rigid::Status::Success)
{
    return false;
}

const rigid::BodyColliderDescription floorCollider{ .Shape = floorShape };
const rigid::BodyColliderDescription ballCollider{ .Shape = ballShape };
rigid::BodyHandle floor;
rigid::BodyHandle ball;
if (world.TryCreateBody({ .Motion = rigid::MotionType::Static,
                          .Pose = { .PositionWorld = {0.0, -0.5, 0.0} },
                          .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&floorCollider, 1) },
                        floor) != rigid::Status::Success ||
    world.TryCreateBody({ .Pose = { .PositionWorld = {0.0, 20.0, 0.0} },
                          .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&ballCollider, 1) },
                        ball) != rigid::Status::Success)
{
    return false;
}
```

Units are meters, kilograms, seconds and radians, with Y up. A body's mass
comes from its colliders' volumes and densities (1000 kg/m³ unless you set
`DensityKilogramsPerCubicMeter`). Materials, collision filters, kinematic
bodies and continuous collision are described in the
[module page](../../architecture/physics-rigid.md#bodies).

## Step and read the state

Each `Step` simulates one tick of `TickSeconds` (1/60 s by default) in
`SubstepCount` substeps (4 by default), under `GravityWorld`, which defaults
to `(0, -9.80665, 0)` m/s². Read the result after the step. Ticks are numbered
from 0: `world.GetNextTick()` is the tick the next `Step` simulates, so it is
0 before the first step and `n` after `n` steps, and the `StepResult::Tick` of
that `n`-th step is `n - 1`. This guide labels a state by the number of steps
taken before you read it, which is also `GetNextTick()` at that moment.

```cpp
rigid::BodyState state;
for (int tick = 0; tick < 60; ++tick)
{
    const rigid::StepResult step = world.Step();
    if (step.Result != rigid::Status::Success)
    {
        return false; // See "Handle a failed step".
    }
    if (world.TryGetBodyState(ball, state) != rigid::Status::Success)
    {
        return false;
    }
    // state.Pose, state.LinearVelocityWorld, state.AngularVelocityWorld ...
}
```

`TryExportBodyStates` and `TryExportContacts` copy every body or contact point
into a buffer you provide, and say whether the buffer was large enough.
`PreviousPose` and `TryGetInterpolatedPose` serve rendering between ticks.
Positions and velocities are `float64`; the published orientation is a
`float32` quaternion, so compare orientations with a `float32` tolerance.

## Time a command

Forces, impulses and kinematic targets are commands for a tick. A command for
tick `k` is applied at the start of the step that simulates tick `k`, the
`k + 1`-th step, so the state you read after that step, when `GetNextTick()`
returns `k + 1`, is the first that shows it.

```cpp
// Applied during the sixth Step from now; the state read after it is the first to show it.
const ludus::foundation::uint64 target = world.GetNextTick() + 5;
if (world.TryEnqueueImpulse({ .Key = { .TargetTick = target },
                              .Body = ball,
                              .LinearImpulseInFrame = {10.0, 0.0, 0.0} }) != rigid::Status::Success)
{
    return false; // PastTick, DuplicateCommand, a full queue or an invalid body; see below.
}
```

For the 65.45 kg ball above (a 0.25 m sphere of water):

| Impulse target | First state after a step with sideways velocity | Its `vx` | Vertical velocity |
| --- | --- | --- | --- |
| Tick 0 | After `Step` 1 (`GetNextTick()` = 1) | 0.1528 m/s (10 N s / 65.45 kg) | Unchanged: `-g n TickSeconds` after `n` steps |
| Tick 5 | After `Step` 6 (`GetNextTick()` = 6) | 0.1528 m/s | Unchanged |

A command for a tick that has already been simulated returns `PastTick` and
admits nothing: drop it, or resubmit it for `world.GetNextTick()` if it must
still act. Two
commands for the same tick apply in the order of their `Key` (producer, then
sequence), not their arrival order. A force acts for one tick; an impulse
changes velocity once. The replay sample
(`tests/sdk_consumer/rigid_replay.cpp`, built against the installed SDK) checks both rows of this table in every
native and Wasm run.

## Check a prediction with the runnable example

The SDK installs a standalone project in `share/Ludus/examples/falling-sphere`.
It drops two spheres of radius 0.25 m from rest at 1.5 m (`low`, x = 0) and
2.0 m (`high`, x = 2). It checks every height and vertical velocity through
tick 28, before either sphere reaches the floor, so it needs no contact tables.
The world runs at 60 ticks per second with four substeps and `g = 9.80665` m/s².

**Predict first.** Which sphere's center first reaches 1.0 m, and at which
tick? Does the higher sphere fall faster once it has fallen as far?

**Then check.** The table below is computed from the fixture without the
engine, using the world's integration rule: each substep of
`h = (1/60) / 4` seconds first adds `-g h` to the velocity, then adds
`velocity * h` to the position. After `N` substeps from rest that gives
`v = -g h N` and `y = y0 - g h² N (N + 1) / 2`. Row `t` is the state you read
after `t` calls to `Step`, when `GetNextTick()` returns `t` (row 0 is the
start); the samples' `tick=` field counts the same way:

<!-- rigid-example-expected:begin (generated by scripts/python/generate_rigid_example.py) -->

| Tick | `low` height (m) | `low` velocity (m/s) | `high` height (m) | `high` velocity (m/s) |
| --- | --- | --- | --- | --- |
| 0 | 1.500000 | 0.000000 | 2.000000 | 0.000000 |
| 1 | 1.498297 | -0.163444 | 1.998297 | -0.163444 |
| 5 | 1.464247 | -0.817221 | 1.964247 | -0.817221 |
| 10 | 1.360391 | -1.634442 | 1.860391 | -1.634442 |
| 15 | 1.188435 | -2.451662 | 1.688435 | -2.451662 |
| 18 | 1.052572 | -2.941995 | 1.552572 | -2.941995 |
| 19 | 1.001836 | -3.105439 | 1.501836 | -3.105439 |
| 20 | 0.948376 | -3.268883 | 1.448376 | -3.268883 |
| 25 | 0.640216 | -4.086104 | 1.140216 | -4.086104 |
| 26 | 0.570411 | -4.249548 | 1.070411 | -4.249548 |
| 27 | 0.497883 | -4.412992 | 0.997883 | -4.412992 |
| 28 | 0.422631 | -4.576437 | 0.922631 | -4.576437 |

Fixture version 1. First at or below 1.0 m: `low` at tick 20, `high` at tick 27.

<!-- rigid-example-expected:end -->

Both spheres fall identically, the higher one 0.5 m behind: velocity depends
only on the time fallen, not on the starting height.

Set `SDK` to the absolute path of a native installation. These commands use a
Development SDK. Match the build type to your installation.

```bash
cmake -S "$SDK/share/Ludus/examples/falling-sphere" -B fall-native -G Ninja \
    -DCMAKE_PREFIX_PATH="$SDK" -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build fall-native
./fall-native/falling_sphere
```

For Wasm, activate Emscripten and set `WEB_SDK` to the installed web SDK.

```bash
emcmake cmake -S "$WEB_SDK/share/Ludus/examples/falling-sphere" -B fall-web -G Ninja \
    -DLudus_DIR="$WEB_SDK/lib/cmake/Ludus" -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build fall-web
node fall-web/falling_sphere.js
```

Both programs exit with zero when every prediction agrees within 1e-9 m
and 1e-9 m/s. The console log shows the height at each predicted crossing.
The expected samples ship beside `main.cpp` in `rigid_example_expected.h`.

### Compare detailed traces from a source checkout

The full SDK consumer (`tests/sdk_consumer/rigid_example.cpp`) adds a floor
and checks the same predictions from `tests/sdk_consumer/rigid_example.json`.
It prints one line per sphere and tick for replay comparisons.

```text
rigid-replay sample tick=19 body=example-low px=0 py=1.0018358003472225 pz=0 vx=0 vy=-3.1054391666666636 vz=0
rigid-replay sample tick=20 body=example-low px=0 py=0.94837593750000038 pz=0 vx=0 vy=-3.26888333333333 vz=0
rigid-example first-reach body=low tick=20 expected=20
rigid-example first-reach body=high tick=27 expected=27
rigid-example check fixture-version=1 result=match
```

The native run (`./scripts/install-sdk`) and the Wasm run
(`node rigid.js` from `tests/sdk_consumer/rigid_web`, or the same build loaded
in a browser page) print the same lines; on macOS arm64 the native, Node 22.16 and Chrome 156
runs print byte-identical samples. `scripts/python/rigid_replay_compare.py`
compares two runs tick by tick.

When the output does not match, the check names the first mismatched row
(`tick=`) and sphere (`body=`, the first in fixture order, `low` then `high`,
when both fail there), the measured and expected center height in meters
(`measured-y`, `expected-y`) and vertical velocity in meters per second
(`measured-vy`, `expected-vy`). `one-tick-offset` judges the named sphere over
all its rows: `late` when every row equals the expected row one tick earlier,
`early` when every row equals the expected row one tick later, and `none`
otherwise. This control releases the spheres one tick late,
so row 1 still shows the start:

```text
rigid-example check control=released-one-tick-late fixture-version=1 result=mismatch tick=1 body=low measured-y=1.5 expected-y=1.4982974565972222 measured-vy=0 expected-vy=-0.16344416666666667 one-tick-offset=late
```

Samples produced from a different fixture version fail before any value is
compared, so an outdated expected table cannot pass by accident:

```text
rigid-example check control=mismatched-fixture-version fixture-version=2 result=mismatch reason=fixture-version expected-version=1
```

Each run demonstrates both failures as controls. After editing the fixture,
raise its `version` and regenerate the table and the consumer's expected
samples with `python3 scripts/python/generate_rigid_example.py`.

## Handle a failed step

A capacity failure during detection leaves the world ready to retry. A fault
during simulation can leave partial state and requires recovery.

| `StepResult::Result` | What happened | What to do |
| --- | --- | --- |
| `InvalidPhase` | The world is uninitialized, or a collision read view is still alive | Destroy the view; step again |
| `CapacityExceeded` | A contact, row or island table is full; `ExhaustedTable` names the first full table found and `RequiredCount` what that table needed | Reduce the load or grow the tables and retry (below). The tick, poses and pending commands are unchanged |
| `Faulted` | Simulation failed after detection. Inspect `Fault` and `FaultBody` | Restore a checkpoint taken earlier, or destroy and rebuild the world |

Admission calls fail the same way: a full body table or command queue
returns `CapacityExceeded` and creates or admits nothing.

For logs, `rigid::GetStatusName(step.Result)`,
`rigid::GetContactTableName(step.ExhaustedTable)`,
`rigid::GetFaultReasonName(step.Fault)` and `rigid::GetSweepOutcomeName(sweep.Outcome)`
return the enumerator spelling or `"Unknown"` for an invalid value.

### Retry a tick without replacing handles

After a capacity failure, detection has counted **all** pairs and points,
even if the first table filled. For a solving world, reserve three rows per
point and one island per body as an upper bound. Check the point limit
before multiplying on wasm32. For `DetectOnly`, omit `Rows` and `Islands`.

```cpp
rigid::StepResult step = world.Step();
if (step.Result == rigid::Status::CapacityExceeded)
{
    const rigid::ContactDiagnostics& counts = world.GetContactDiagnostics();
    if (counts.PointCount > rigid::MAX_RIGID_WORLD_CONTACT_POINTS ||
        world.TryGrowContactCapacity(
        {
            .Pairs = counts.PairCount,
            .Points = counts.PointCount,
            .Rows = counts.PointCount * rigid::CONTACT_POINT_ROW_COUNT,
            .Islands = world.GetBodyCount(),
        }) != rigid::Status::Success)
    {
        return false; // Reduce the load or budget more memory before retrying.
    }
    step = world.Step();
}
return step.Result == rigid::Status::Success;
```

Call `TryGrowContactCapacity` between ticks on the owner thread after releasing
collision read views. Counts are minimum sizes. A smaller or omitted count
leaves that table alone. Growth can allocate. On failure the admitted sizes
and simulation state stay unchanged. On success the original handles, tick,
cached impulses and commands remain valid. Do not enqueue the commands again.
Body, collider and command capacities stay fixed.

## Checkpoint and replay a run

A `RigidWorldCheckpoint` restores a world exactly, so a run can continue,
retry or be compared from any tick in the same build.

```cpp
#include <ludus/physics/rigid/checkpoint.h>

rigid::RigidWorldCheckpoint checkpoint;      // declared after the store: destroyed before it
if (checkpoint.TryReserve(world) != rigid::Status::Success || // allocates once
    checkpoint.TryCapture(world) != rigid::Status::Success)   // between steps, no allocation
{
    return false;
}
// ... step, or fault ...
if (checkpoint.TryRestore(world) != rigid::Status::Success)   // back to checkpoint.GetTick(), Idle
{
    return false;
}
```

After growth, restoring an older checkpoint keeps the larger limits. If a new
capture would overflow that checkpoint, `TryCapture` returns `CapacityExceeded`
and preserves its previous capture. Reserve a fresh checkpoint on the grown world.

`world.ComputeStateHash()` gives one number per tick to compare two runs. A
checkpoint is not a save file: it holds this process's handles. Equal inputs
give equal hashes in the same build. Native and Wasm builds can round
differently because native code may fuse multiply-adds. The installed replay
compares positions and velocities across builds within 1e-9 m and 1e-9 m/s,
including for the resting stack. See
[checkpoints and replay](../../architecture/physics-rigid.md#checkpoints-and-replay).

## Run the samples

```bash
./scripts/install-sdk macos-clang-debug
```

This installs the SDK and runs `tests/sdk_consumer`, including the rigid-body
corpus, the analytic fixtures (`rigid-qualification` lines) and the replay
scene (`rigid-replay` lines). Build `tests/sdk_consumer/rigid_web` against an
installed web SDK to run the same three in Node. Compare a native and a Wasm
run, saved as text, with:

```bash
python3 scripts/python/rigid_replay_compare.py native.log wasm.log
```

The optional behavioral comparison with Box3D builds separately; see
[Comparison with Box3D](../../architecture/physics-rigid.md#comparison-with-box3d).

## Bind an entity to a terrain page

Use the installed `Ludus::GameplayPhysics` target and include
`<ludus/gameplay/physics/terrain_simulation.h>`. The first binding supports
one dynamic sphere on one solid page. Positions are metres from the page's
minimum X and Z sample, with absolute elevation. The actor uses discrete
contacts. Keep the sphere footprint inside the page and use low speeds.

1. Cook heights with `TryCookTerrainRevision`. Give the manifest and a
   physical page index to `TerrainStream::TryBegin`, supply the requested
   page-pack range, and commit the generation between ticks. See the
   [physical coverage contract](../../architecture/terrain.md#query-and-physics-contracts).
2. In the entity registry's structural phase call
   `TerrainSimulation::TryInstall(registry, entity, stream, page, motion)`.
   The adapter pins the committed page while copying its triangles, feature
   flags and hierarchy into an independent geometry store. Budget for both
   generations during replacement. Release the stream when no other user
   needs it. A missing physical page returns `NotResident`.
3. In the simulation phase of each default 60 Hz `TickDriver` callback,
   disable structural mutation, call `TryStep(registry)`, then restore the
   structural phase. Return the step status to the driver. Pending destruction
   or a reused entity slot rejects the tick. A page exit restores the
   pre-step checkpoint and returns `InvalidConfiguration`.
4. Copy `GetFrame()` after each success to record the entity, accepted
   revision, page, tick, motion, contact count and same-build solver hash.
   While a new revision loads, queries keep using the accepted world.
   Install the newer committed revision at a structural barrier with the last
   accepted motion. A failed installation preserves the old world.
5. For hot reload, save the motion values, terrain identity and authored
   entity key. Resolve a fresh entity and reinstall into a fresh simulation.
   Contacts and solver caches rebuild. For exact continuation within a
   generation use [rigid checkpoints](#checkpoint-and-replay-a-run).

The installed SDK check in `tests/sdk_consumer/terrain_physics.cpp` runs the
fixed-step loop, replays 120 ticks and reloads onto a lower page. A separate
particle integrator uses the pinned mesh directly and stops at first contact.

### Inspect a frozen sweep

In the Editor open **World → Add Terrain** or edit a terrain with square
cells. Select **Show cooked pages** and **Inspect frozen collision**. The
inspector pauses an independent copy of the central page at tick zero.
The sweep starts two local metres above its highest sample. The viewport
shows the start sphere, path, first contact and projected normal. Look from
the side to see a vertical normal. The panel identifies the accepted preview,
terrain revision and collision epoch even while another preview is pending.

Raise **End Y** to shorten the sweep. The readout gives distance to first
contact or total distance travelled on a miss. Hiding the probe clears
the overlay. Neither operation changes the authored World or advances Play.

The Editor and SDK tests share a flat four-metre square with one-metre cells,
zero elevation and a 0.25 m sphere at (2, 2, 2). Sweeping to Y = −1 m hits
after 1.750 m with an upward normal. Ending at Y = 1 m misses over 1.000 m.
A sweep outside the covered page returns `NotResident` before drawing.

## Limits

Continuous collision against moving bodies is unsupported and the solver is serial. Tall stacks and large mass ratios need more
substeps or iterations. Contacts are found from each tick's starting poses and
solved softly, so a fast body can sink a few centimeters into a surface on
impact. The overlap is then removed over the following ticks at up to
`MaxCorrectionSpeedMetersPerSecond`, and that push-out does not appear in the
reported velocity. Opt fast bodies in to continuous collision where this
matters. See
[limits of this slice](../../architecture/physics-rigid.md#limits-of-this-slice).
