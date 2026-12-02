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
