---
description: Build against the installed PhysicsRigid SDK, step a world headlessly, time commands, handle failures and replay a run, natively or in Wasm.
---

# Simulate rigid bodies

Use `Ludus::PhysicsRigid` to drop, stack, push and bounce rigid bodies in a
fixed-tick world, with no editor or renderer. The same code builds natively
and for Emscripten from the installed SDK. Every call is `noexcept`, returns a
status, and allocates only while a world is initialized. This guide shows the
usual steps; the [rigid module page](../../architecture/physics-rigid.md) holds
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

For the browser, configure the same project with Emscripten's toolchain file
and the installed web SDK as `CMAKE_PREFIX_PATH`. A headless program links
with `-sENVIRONMENT=node -sEXIT_RUNTIME=1` and runs in Node;
`tests/sdk_consumer/rigid_web/CMakeLists.txt` is a complete example.

## Create a world and its bodies

A world owns one collision world. Shapes live in a `GeometryStore` that you
create first and keep alive for the world's lifetime. Size every table when
you initialize; nothing grows later.

| Setting | Set it to |
| --- | --- |
| `MaxBodies`, `MaxColliders` | The most bodies and colliders alive at once |
| `MaxPendingCommands` | The most forces, impulses and targets admitted before one step |
| `MaxContactPairs`, `MaxContactPoints` | Touching collider pairs and their points; zero disables contacts |
| `MaxSolverRows` | `MaxContactPoints * CONTACT_POINT_ROW_COUNT` |
| `MaxIslands` | Groups of dynamic bodies that touch; `MaxBodies` is always enough |
| `MaxSurfaceMaterials`, `MaxContinuousBodies` | Only if you use materials or continuous collision |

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
`SubstepCount` substeps. Read the result after the step.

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

## Time a command

Forces, impulses and kinematic targets are commands for a tick. A command for
tick `k` is applied at the start of the step that simulates tick `k`, so the
state you read after that step is the first that shows it.
`world.GetNextTick()` is the tick the next `Step` simulates: before the first
step it is 0, and after `n` steps it is `n`.

```cpp
const uint64 target = world.GetNextTick() + 5; // five steps from now
world.TryEnqueueImpulse({ .Key = { .TargetTick = target },
                          .Body = ball,
                          .LinearImpulseInFrame = {10.0, 0.0, 0.0} });
```

For the 65.45 kg ball above (a 0.25 m sphere of water):

| Impulse target | First state after a step with sideways velocity | Its `vx` | Vertical velocity |
| --- | --- | --- | --- |
| Tick 0 | After the first `Step` | 0.1528 m/s (10 N s / 65.45 kg) | Unchanged: `-g t`, with `t` the ticks stepped |
| Tick 5 | After the sixth `Step` | 0.1528 m/s | Unchanged |

A command for a tick that has already been simulated returns `PastTick`. Two
commands for the same tick apply in the order of their `Key` (producer, then
sequence), not their arrival order. A force acts for one tick; an impulse
changes velocity once. The installed replay sample
(`tests/sdk_consumer/rigid_replay.cpp`) checks both rows of this table in every
native and Wasm run.

## Check a prediction with the runnable example

The installed SDK samples include a runnable version of the falling sphere,
built natively and as Wasm from the same code
(`tests/sdk_consumer/rigid_example.cpp`). Its frozen fixture,
`tests/sdk_consumer/rigid_example.json`, drops two 0.25 m spheres from rest
at 1.5 m (`low`) and 2.0 m (`high`) above a floor, at 60 ticks per second
with four substeps.

**Predict first.** Which sphere's center first reaches 1.0 m, and at which
tick? Does the higher sphere fall faster once it has fallen as far?

**Then check.** The table below is computed from the fixture without the
engine, using the world's integration rule: each substep of
`h = (1/60) / 4` seconds first adds `-g h` to the velocity, then adds
`velocity * h` to the position. After `N` substeps from rest that gives
`v = -g h N` and `y = y0 - g h² N (N + 1) / 2`. Tick `t` is the state you read
after `t` calls to `Step` (tick 0 is the start):

<!-- rigid-example-expected:begin (generated by scripts/python/generate_rigid_example.py) -->

| Tick | `low` height (m) | `low` velocity (m/s) | `high` height (m) | `high` velocity (m/s) |
| --- | --- | --- | --- | --- |
| 0 | 1.500000 | 0.000000 | 2.000000 | 0.000000 |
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

Run the example and compare its output with the table. Every run prints one
line per sphere and tick, and checks each against the expected samples to
1e-9:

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

When the output does not match, the check names the first tick, the sphere
and both values, and recognizes a whole-run offset of one tick. This control releases the
spheres one tick late, so tick 1 still shows the start:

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

A step either completes or tells you why it did not. Nothing is applied in
part.

| `StepResult::Result` | What happened | What to do |
| --- | --- | --- |
| `InvalidPhase` | The world is uninitialized, or a collision read view is still alive | Destroy the view; step again |
| `CapacityExceeded` | A contact, row or island table is full; `ExhaustedTable` names it and `RequiredCount` gives what the tick needed | Remove load, or create the world with that maximum raised. The tick, poses and pending commands are unchanged |
| `Faulted` | A body's state became nonfinite or left the coordinate range; `Fault` and `FaultBody` say which | Restore a checkpoint taken earlier, or destroy and rebuild the world |

Admission calls fail the same way: a full body table or command queue
returns `CapacityExceeded` and creates or admits nothing.

## Checkpoint and replay a run

A `RigidWorldCheckpoint` restores a world exactly, so a run can continue,
retry or be compared from any tick in the same build.

```cpp
#include <ludus/physics/rigid/checkpoint.h>

rigid::RigidWorldCheckpoint checkpoint;
checkpoint.TryReserve(world);  // allocates once
checkpoint.TryCapture(world);  // between steps, no allocation
// ... step, or fault ...
checkpoint.TryRestore(world);  // back to checkpoint.GetTick(), Idle
```

`world.ComputeStateHash()` gives one number per tick to compare two runs. A
checkpoint is not a save file: it holds this process's handles. See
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

## Limits

There are no joints, sleeping, or continuous collision against moving bodies
yet, and the solver is serial. Tall stacks and large mass ratios need more
substeps or iterations. See
[limits of this slice](../../architecture/physics-rigid.md#limits-of-this-slice).
