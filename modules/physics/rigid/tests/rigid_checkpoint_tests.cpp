// Checkpoints, same-build replay and capacity contracts of a RigidWorld (physics gate P2.6): continuation from a
// checkpoint matches an uninterrupted run tick for tick, a known divergence is located and reduced, generated
// command sequences meet an independent admission model, both capacity failure classes keep their contracts, and a
// dense pile reports quadratic candidate work within its admitted limits.

#include "../src/internal/rigid_world_solver.h"
#include "rigid_test_support.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/physics/collision/collision_checkpoint.h>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/checkpoint.h>
#include <ludus/physics/rigid/commands.h>
#include <ludus/physics/rigid/contacts.h>
#include <ludus/physics/rigid/continuous.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/solver.h>
#include <ludus/physics/rigid/status.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <limits>

using namespace ludus::physics::rigid;
using namespace ludus::physics::rigid::test;
namespace collision = ludus::physics::collision;
using ludus::foundation::Array;
using ludus::foundation::StaticArray;

namespace
{
constexpr uint32 SHAPE_CAPACITY = 16;
constexpr uint32 BODY_CAPACITY = 32;
constexpr uint32 COMMAND_CAPACITY = 64;
constexpr uint32 PAIR_CAPACITY = 256;
constexpr uint32 POINT_CAPACITY = 1024;
constexpr uint32 MATERIAL_CAPACITY = 4;
constexpr uint32 BOUNCY = 1;
constexpr uint32 GRIPPY = 2;
constexpr float64 CUBE_HALF = 0.5;

/// Bodies of the replay scene a scripted command may target.
enum class Target : uint8
{
    StackTop,
    Slab,
    Ball,
    Platform,
};

/// One command of a script, applied for its tick.
struct ScriptedCommand final
{
    uint64 Tick = 0;
    Target Body = Target::StackTop;
    CommandKind Kind = CommandKind::Impulse;
    Vector3d Value{};
    uint32 Sequence = 0;
};

/// A floor, a three-cube stack, a slab pushed along the floor, a bouncing ball, a kinematic platform, and a fast
/// continuous bullet aimed at a thin wall: every slice's path in one tick.
struct ReplayScene final
{
    collision::GeometryStore Store;
    RigidWorld World;
    StaticArray<BodyHandle, 4> Targets{};
    BodyHandle Bullet{};

    explicit ReplayScene(uint32 maxContactPairs = PAIR_CAPACITY)
    {
        REQUIRE(Store.TryInitialize({ .MaxShapes = SHAPE_CAPACITY }) == collision::Status::Success);
        REQUIRE(World.TryInitialize(Store,
                                    {
                                        .MaxBodies = BODY_CAPACITY,
                                        .MaxColliders = BODY_CAPACITY,
                                        .MaxPendingCommands = COMMAND_CAPACITY,
                                        .MaxContactPairs = maxContactPairs,
                                        .MaxContactPoints = POINT_CAPACITY,
                                        .MaxSolverRows = POINT_CAPACITY * CONTACT_POINT_ROW_COUNT,
                                        .MaxIslands = BODY_CAPACITY,
                                        .MaxSurfaceMaterials = MATERIAL_CAPACITY,
                                        .MaxContinuousBodies = 2,
                                    }) == Status::Success);
        REQUIRE(World.TrySetSurfaceMaterial(BOUNCY, { .Friction = 0.2, .Restitution = 0.6 }) == Status::Success);
        REQUIRE(World.TrySetSurfaceMaterial(GRIPPY, { .Friction = 0.5 }) == Status::Success);
        const collision::ShapeHandle floor = AddShape(collision::MakeBoxShape({20.0, 0.5, 20.0}));
        const collision::ShapeHandle cube = AddShape(collision::MakeBoxShape({CUBE_HALF, CUBE_HALF, CUBE_HALF}));
        const collision::ShapeHandle slab = AddShape(collision::MakeBoxShape({1.0, 0.1, 1.0}));
        const collision::ShapeHandle ball = AddShape(collision::MakeSphereShape(0.3));
        const collision::ShapeHandle wall = AddShape(collision::MakeBoxShape({0.01, 2.0, 2.0}));
        const collision::ShapeHandle bullet = AddShape(collision::MakeSphereShape(0.05));
        Add({ .Motion = MotionType::Static, .Pose = { .PositionWorld = {0.0, -0.5, 0.0} } }, floor, GRIPPY);
        Add({ .Pose = { .PositionWorld = {-4.0, CUBE_HALF, 0.0} } }, cube, 0);
        Add({ .Pose = { .PositionWorld = {-4.0, 3.0 * CUBE_HALF + 0.001, 0.0} } }, cube, 0);
        Targets[static_cast<usize>(Target::StackTop)] =
            Add({ .Pose = { .PositionWorld = {-4.0, 5.0 * CUBE_HALF + 0.002, 0.0} } }, cube, 0);
        Targets[static_cast<usize>(Target::Slab)] = Add({ .Pose = { .PositionWorld = {0.0, 0.1, 4.0} } }, slab, GRIPPY);
        Targets[static_cast<usize>(Target::Ball)] = Add({ .Pose = { .PositionWorld = {3.0, 2.0, 0.0} } }, ball, BOUNCY);
        Targets[static_cast<usize>(Target::Platform)] =
            Add({ .Motion = MotionType::Kinematic, .Pose = { .PositionWorld = {0.0, 0.5, -4.0} } }, cube, 0);
        Add({ .Motion = MotionType::Static, .Pose = { .PositionWorld = {8.0, 1.0, 6.0} } }, wall, 0);
        Bullet = Add(
            {
                .Pose = { .PositionWorld = {5.0, 1.0, 6.0} },
                .LinearVelocityWorld = {120.0, 0.0, 0.0},
                .GravityScale = 0.0,
                .Continuous = ContinuousMode::AgainstStatic,
            },
            bullet,
            BOUNCY);
    }

    collision::ShapeHandle AddShape(const collision::ConvexShape& shape)
    {
        collision::ShapeHandle handle;
        REQUIRE(Store.TryAddPrimitive(shape, handle) == collision::Status::Success);
        return handle;
    }

    BodyHandle Add(BodyDescription description, collision::ShapeHandle shape, uint32 material)
    {
        const BodyColliderDescription collider{ .Shape = shape, .Material = material };
        description.Colliders = BorrowedView<const BodyColliderDescription>(&collider, 1);
        BodyHandle body;
        REQUIRE(World.TryCreateBody(description, body) == Status::Success);
        return body;
    }

    [[nodiscard]] BodyState GetStateOrFail(BodyHandle body) const
    {
        BodyState state;
        REQUIRE(World.TryGetBodyState(body, state) == Status::Success);
        return state;
    }

    /// Admit a script's commands for the next tick, in script order.
    void Admit(const Array<ScriptedCommand>& script)
    {
        const uint64 tick = World.GetNextTick();
        for (const ScriptedCommand& command : script)
        {
            if (command.Tick != tick)
            {
                continue;
            }
            const BodyHandle body = Targets[static_cast<usize>(command.Body)];
            const CommandKey key{ .TargetTick = tick, .Sequence = command.Sequence };
            switch (command.Kind)
            {
                case CommandKind::CreateJoint:
                case CommandKind::DestroyJoint:
                    FAIL("The legacy replay fixture admits only body commands");
                    break;
                case CommandKind::Force:
                    REQUIRE(World.TryEnqueueForce({ .Key = key, .Body = body, .ForceInFrame = command.Value }) ==
                            Status::Success);
                    break;
                case CommandKind::Impulse:
                    REQUIRE(World.TryEnqueueImpulse(
                    {
                        .Key = key,
                        .Body = body,
                        .LinearImpulseInFrame = command.Value,
                    }) == Status::Success);
                    break;
                case CommandKind::KinematicTarget:
                    REQUIRE(World.TrySetKinematicTarget(
                                { .Key = key, .Body = body, .TargetPose = { .PositionWorld = command.Value } }) ==
                            Status::Success);
                    break;
            }
        }
    }

    /// Step to `endTick`, admitting the script and recording each tick's state hash.
    void Run(const Array<ScriptedCommand>& script, uint64 endTick, Array<uint64>& outHashes)
    {
        outHashes.Clear();
        while (World.GetNextTick() < endTick)
        {
            Admit(script);
            REQUIRE(World.Step().Result == Status::Success);
            outHashes.Add(World.ComputeStateHash());
        }
    }
};

/// A script that pushes the slab every tick, kicks the stack and the ball now and then, and walks the platform.
Array<ScriptedCommand> MakeScript(uint64 tickCount)
{
    Array<ScriptedCommand> script;
    for (uint64 tick = 0; tick < tickCount; ++tick)
    {
        script.Add({ .Tick = tick, .Body = Target::Slab, .Kind = CommandKind::Force, .Value = {900.0, 0.0, 0.0} });
        const float64 phase = static_cast<float64>(tick) * 0.05;
        script.Add(
        {
            .Tick = tick,
            .Body = Target::Platform,
            .Kind = CommandKind::KinematicTarget,
            .Value = {math::Sin(phase), 0.5, -4.0},
            .Sequence = 1,
        });
        if (tick % 25 == 10)
        {
            script.Add(
            {
                .Tick = tick,
                .Body = Target::StackTop,
                .Kind = CommandKind::Impulse,
                .Value = {200.0, 0.0, 50.0},
                .Sequence = 2,
            });
        }
        if (tick % 40 == 5)
        {
            script.Add(
            {
                .Tick = tick,
                .Body = Target::Ball,
                .Kind = CommandKind::Impulse,
                .Value = {0.0, 300.0, 40.0},
                .Sequence = 3,
            });
        }
    }
    return script;
}

/// The first index at which two hash records differ, or their common length.
usize FindFirstDivergence(const Array<uint64>& first, const Array<uint64>& second)
{
    const usize length = math::Min(first.GetSize(), second.GetSize());
    for (usize index = 0; index < length; ++index)
    {
        if (first[index] != second[index])
        {
            return index;
        }
    }
    return length;
}
} // namespace

TEST_CASE("Checkpoint continuation matches an uninterrupted run tick for tick", "[rigid][checkpoint][replay]")
{
    constexpr uint64 CHECKPOINT_TICK = 40;
    constexpr uint64 END_TICK = 150;
    ReplayScene scene;
    const Array<ScriptedCommand> script = MakeScript(END_TICK);
    RigidWorldCheckpoint checkpoint;
    REQUIRE(checkpoint.TryReserve(scene.World) == Status::Success);
    Array<uint64> prefix;
    scene.Run(script, CHECKPOINT_TICK, prefix);
    REQUIRE(checkpoint.TryCapture(scene.World) == Status::Success);
    CHECK(checkpoint.GetTick() == CHECKPOINT_TICK);
    CHECK(checkpoint.GetSolverRevision() == RIGID_SOLVER_REVISION);
    CHECK(checkpoint.GetStateHash() == scene.World.ComputeStateHash());
    CHECK(checkpoint.GetCapturedBytes() > 0);
    Array<uint64> uninterrupted;
    scene.Run(script, END_TICK, uninterrupted);
    // The run exercised contacts, the solver and the continuous bullet.
    CHECK(scene.World.GetContactDiagnostics().PersistedPointCount > 0);
    CHECK(scene.World.GetContinuousDiagnostics().HasSwept == true);

    SECTION("restoring and replaying the same commands reproduces every hash")
    {
        REQUIRE(checkpoint.TryRestore(scene.World) == Status::Success);
        CHECK(scene.World.GetNextTick() == CHECKPOINT_TICK);
        CHECK(scene.World.ComputeStateHash() == checkpoint.GetStateHash());
        Array<uint64> continued;
        scene.Run(script, END_TICK, continued);
        REQUIRE(continued.GetSize() == uninterrupted.GetSize());
        CHECK(FindFirstDivergence(continued, uninterrupted) == uninterrupted.GetSize());
    }
    SECTION("a faulted world restored from its last checkpoint continues exactly")
    {
        RigidWorldSolver::InjectCachedNormalImpulse(scene.World, std::numeric_limits<float64>::infinity());
        REQUIRE(scene.World.Step().Result == Status::Faulted);
        REQUIRE(scene.World.GetPhase() == WorldPhase::Faulted);
        REQUIRE(checkpoint.TryRestore(scene.World) == Status::Success);
        CHECK(scene.World.GetPhase() == WorldPhase::Idle);
        CHECK(scene.World.GetDiagnostics().Fault == FaultReason::None);
        Array<uint64> continued;
        scene.Run(script, END_TICK, continued);
        CHECK(FindFirstDivergence(continued, uninterrupted) == uninterrupted.GetSize());
    }
    SECTION("a second capture replaces the first, and the epoch only moves forward")
    {
        const uint64 epochBefore = scene.World.GetDiagnostics().Epoch;
        REQUIRE(checkpoint.TryCapture(scene.World) == Status::Success);
        CHECK(checkpoint.GetTick() == END_TICK);
        REQUIRE(checkpoint.TryRestore(scene.World) == Status::Success);
        CHECK(scene.World.GetDiagnostics().Epoch > epochBefore);
        CHECK(scene.World.GetNextTick() == END_TICK);
    }
}

TEST_CASE("Checkpoints refuse the wrong world, phase or state without changing anything", "[rigid][checkpoint]")
{
    ReplayScene scene;
    ReplayScene other;
    RigidWorldCheckpoint checkpoint;
    CHECK(checkpoint.TryCapture(scene.World) == Status::InvalidPhase);
    CHECK(checkpoint.TryRestore(scene.World) == Status::InvalidPhase);
    RigidWorld uninitialized;
    CHECK(checkpoint.TryReserve(uninitialized) == Status::InvalidPhase);
    REQUIRE(checkpoint.TryReserve(scene.World) == Status::Success);
    CHECK(checkpoint.TryReserve(scene.World) == Status::InvalidPhase);
    CHECK(checkpoint.TryRestore(scene.World) == Status::InvalidPhase);
    CHECK(checkpoint.TryCapture(other.World) == Status::InvalidPhase);
    {
        collision::CollisionReadView view;
        REQUIRE(scene.World.TryAcquireCollisionReadView(view) == Status::Success);
        CHECK(checkpoint.TryCapture(scene.World) == Status::InvalidPhase);
    }
    REQUIRE(checkpoint.TryCapture(scene.World) == Status::Success);
    const uint64 otherHash = other.World.ComputeStateHash();
    CHECK(checkpoint.TryRestore(other.World) == Status::InvalidPhase);
    CHECK(other.World.ComputeStateHash() == otherHash);
    {
        collision::CollisionReadView view;
        REQUIRE(scene.World.TryAcquireCollisionReadView(view) == Status::Success);
        CHECK(checkpoint.TryRestore(scene.World) == Status::InvalidPhase);
    }
    // Same scene, same commands: two worlds hash alike although their owner tokens differ.
    CHECK(scene.World.ComputeStateHash() == other.World.ComputeStateHash());
}

TEST_CASE("A checkpoint keeps its colliders' shapes alive and restores destroyed bodies", "[rigid][checkpoint]")
{
    ReplayScene scene;
    collision::ShapeHandle shape;
    REQUIRE(scene.Store.TryAddPrimitive(collision::MakeSphereShape(0.4), shape) == collision::Status::Success);
    const BodyHandle body = scene.Add({ .Pose = { .PositionWorld = {0.0, 3.0, 0.0} } }, shape, 0);
    RigidWorldCheckpoint checkpoint;
    REQUIRE(checkpoint.TryReserve(scene.World) == Status::Success);
    REQUIRE(checkpoint.TryCapture(scene.World) == Status::Success);
    const uint64 hash = scene.World.ComputeStateHash();
    REQUIRE(scene.World.TryDestroyBody(body) == Status::Success);
    // The caller drops its own lease too: only the checkpoint keeps the shape.
    REQUIRE(scene.Store.TryRelease(shape) == collision::Status::Success);
    CHECK(scene.Store.IsAlive(shape) == true);
    REQUIRE(checkpoint.TryRestore(scene.World) == Status::Success);
    CHECK(scene.World.IsAlive(body) == true);
    CHECK(scene.World.ComputeStateHash() == hash);
    uint32 leases = 0;
    REQUIRE(scene.Store.TryGetLeaseCount(shape, leases) == collision::Status::Success);
    // One for the restored collider, one for the checkpoint.
    CHECK(leases == 2);
    REQUIRE(scene.World.Step().Result == Status::Success);
}

TEST_CASE("A known replay divergence is located and reduced to its cause", "[rigid][replay][reduction]")
{
    // Thanks to Andreas Zeller and Ralf Hildebrandt, "Simplifying and Isolating Failure-Inducing Input", IEEE TSE
    // 28(2), 2002, pages 183-200, for delta debugging: drop parts of the input while a repeatable failure check
    // still holds. The check here is the first divergent tick and the implicated body's state mismatch, replayed
    // from one checkpoint with the scene, build and earlier commands fixed.
    constexpr uint64 CHECKPOINT_TICK = 30;
    constexpr uint64 END_TICK = 90;
    constexpr uint64 CHANGED_TICK = 60;
    ReplayScene scene;
    const Array<ScriptedCommand> script = MakeScript(END_TICK);
    RigidWorldCheckpoint checkpoint;
    REQUIRE(checkpoint.TryReserve(scene.World) == Status::Success);
    Array<uint64> hashes;
    scene.Run(script, CHECKPOINT_TICK, hashes);
    REQUIRE(checkpoint.TryCapture(scene.World) == Status::Success);

    // The suffix after the checkpoint, and one admissible change to it: a stronger kick of the stack's top cube.
    Array<ScriptedCommand> suffix;
    for (const ScriptedCommand& command : script)
    {
        if (command.Tick >= CHECKPOINT_TICK)
        {
            suffix.Add(command);
        }
    }
    const ScriptedCommand changed
    {
        .Tick = CHANGED_TICK,
        .Body = Target::StackTop,
        .Kind = CommandKind::Impulse,
        .Value = {0.0, 0.0, 400.0},
        .Sequence = 9,
    };

    struct Divergence final
    {
        usize Tick = 0;
        Vector3d Mismatch{};
        bool HasDiverged = false;
    };
    usize replayCount = 0;
    // Replay `commands` from the checkpoint with and without the change and compare.
    const auto replay = [&](const Array<ScriptedCommand>& commands) {
        Array<ScriptedCommand> modified = commands;
        modified.Add(changed);
        Array<uint64> base;
        Array<uint64> diverged;
        REQUIRE(checkpoint.TryRestore(scene.World) == Status::Success);
        scene.Run(commands, CHANGED_TICK + 1, base);
        const Vector3d baseVelocity =
            scene.GetStateOrFail(scene.Targets[static_cast<usize>(Target::StackTop)]).LinearVelocityWorld;
        REQUIRE(checkpoint.TryRestore(scene.World) == Status::Success);
        scene.Run(modified, CHANGED_TICK + 1, diverged);
        const Vector3d divergedVelocity =
            scene.GetStateOrFail(scene.Targets[static_cast<usize>(Target::StackTop)]).LinearVelocityWorld;
        replayCount += 2;
        Divergence divergence;
        divergence.Tick = FindFirstDivergence(base, diverged);
        divergence.HasDiverged = divergence.Tick < base.GetSize();
        divergence.Mismatch = divergedVelocity - baseVelocity;
        return divergence;
    };
    const Divergence full = replay(suffix);
    REQUIRE(full.HasDiverged == true);
    CHECK(full.Tick + CHECKPOINT_TICK == CHANGED_TICK);
    // The unmodified continuation still agrees with the uninterrupted run.
    Array<uint64> uninterrupted;
    REQUIRE(checkpoint.TryRestore(scene.World) == Status::Success);
    scene.Run(script, END_TICK, uninterrupted);
    Array<uint64> again;
    REQUIRE(checkpoint.TryRestore(scene.World) == Status::Success);
    scene.Run(script, END_TICK, again);
    CHECK(FindFirstDivergence(uninterrupted, again) == uninterrupted.GetSize());

    // Reduce the shared suffix while the same tick and the same mismatch still reproduce.
    const auto isReproduced = [&](const Array<ScriptedCommand>& commands) {
        const Divergence divergence = replay(commands);
        return divergence.HasDiverged == true && divergence.Tick == full.Tick &&
               GetMaxDifference(divergence.Mismatch, full.Mismatch) <= 1.0e-9 * math::Length(full.Mismatch);
    };
    const auto join = [](const Array<ScriptedCommand>& kept, const Array<ScriptedCommand>& candidates) {
        Array<ScriptedCommand> joined = kept;
        for (const ScriptedCommand& command : candidates)
        {
            joined.Add(command);
        }
        return joined;
    };
    // Delta debugging over `candidates`, with `kept` always replayed alongside them.
    const auto reduce = [&](const Array<ScriptedCommand>& kept, Array<ScriptedCommand> candidates) {
        usize granularity = 2;
        while (candidates.GetSize() >= 1)
        {
            const usize chunk = (candidates.GetSize() + granularity - 1) / granularity;
            bool hasReduced = false;
            for (usize start = 0; start < candidates.GetSize() && hasReduced == false; start += chunk)
            {
                Array<ScriptedCommand> complement;
                for (usize index = 0; index < candidates.GetSize(); ++index)
                {
                    if (index < start || index >= start + chunk)
                    {
                        complement.Add(candidates[index]);
                    }
                }
                if (isReproduced(join(kept, complement)) == true)
                {
                    candidates = complement;
                    granularity = math::Max<usize>(granularity - 1, 2);
                    hasReduced = true;
                }
            }
            if (hasReduced == false)
            {
                if (granularity >= candidates.GetSize())
                {
                    break;
                }
                granularity = math::Min(granularity * 2, candidates.GetSize());
            }
        }
        return join(kept, candidates);
    };
    replayCount = 0;
    const Array<ScriptedCommand> reduced = reduce({}, suffix);
    const usize trialReplays = replayCount;
    // The reduced, ordered input: replay it from the checkpoint with `ludus_physics_rigid_tests "[reduction]" -s`.
    for (const ScriptedCommand& command : reduced)
    {
        UNSCOPED_INFO("reduced command: tick " << command.Tick << " body " << static_cast<uint32>(command.Body)
                                               << " kind " << static_cast<uint32>(command.Kind) << " sequence "
                                               << command.Sequence << " value " << command.Value.X << ", "
                                               << command.Value.Y << ", " << command.Value.Z);
    }
    CHECK(reduced.GetSize() < suffix.GetSize() / 4);
    CHECK(isReproduced(reduced) == true);

    // Thanks to Kyu Hyung Lee, Yunhui Zheng, Nick Sumner and Xiangyu Zhang, "Toward Generating Reducible Replay
    // Logs", PLDI 2011, pages 246-257, sections 6-7, for recording the dependences a reduction must keep so that
    // fewer trial replays are needed. The prerequisite group here comes from command semantics: every command on
    // the implicated body at or before the divergent tick. The rest of the suffix is reduced as before.
    const auto split = [&](Target body, Array<ScriptedCommand>& outGroup, Array<ScriptedCommand>& outRest) {
        for (const ScriptedCommand& command : suffix)
        {
            if (command.Body == body && command.Tick <= CHANGED_TICK)
            {
                outGroup.Add(command);
            }
            else
            {
                outRest.Add(command);
            }
        }
    };
    Array<ScriptedCommand> prerequisites;
    Array<ScriptedCommand> unrelated;
    split(Target::StackTop, prerequisites, unrelated);
    REQUIRE(prerequisites.IsEmpty() == false);
    replayCount = 0;
    const Array<ScriptedCommand> grouped =
        isReproduced(prerequisites) == true ? prerequisites : reduce(prerequisites, unrelated);
    const usize groupedReplays = replayCount;
    CHECK(isReproduced(grouped) == true);
    CHECK(groupedReplays < trialReplays);
    // Control: a wrong prerequisite group (the slab's pushes) alone must fail the oracle.
    Array<ScriptedCommand> wrongGroup;
    Array<ScriptedCommand> wrongRest;
    split(Target::Slab, wrongGroup, wrongRest);
    CHECK(isReproduced(wrongGroup) == false);
    UNSCOPED_INFO("suffix of " << suffix.GetSize() << " commands (" << suffix.GetSize() * sizeof(ScriptedCommand)
                               << " bytes): trial reduction kept " << reduced.GetSize() << " in " << trialReplays
                               << " replays; with the prerequisite group kept " << grouped.GetSize() << " in "
                               << groupedReplays << " replays");
    // Control: a reduction that drops the change itself must not pass the oracle.
    Array<uint64> base;
    REQUIRE(checkpoint.TryRestore(scene.World) == Status::Success);
    scene.Run(reduced, CHANGED_TICK + 1, base);
    Array<uint64> same;
    REQUIRE(checkpoint.TryRestore(scene.World) == Status::Success);
    scene.Run(reduced, CHANGED_TICK + 1, same);
    CHECK(FindFirstDivergence(base, same) == base.GetSize());
}

TEST_CASE("Generated command sequences meet an independent admission model", "[rigid][replay][generated]")
{
    // Thanks to Casey Klein, Matthew Flatt and Robert Bruce Findler, "Random Testing for Higher-Order, Stateful
    // Programs", OOPSLA 2010, sections 1-2, for generating stateful call sequences that reuse earlier values: here,
    // earlier admitted keys and the world's open tick.
    constexpr uint32 QUEUE = 4;
    constexpr uint32 OPERATIONS = 400;
    constexpr uint32 EARLIEST_CHECKPOINT = 200;
    const uint64 seed = GENERATE(2031U, 7U, 1193U);
    INFO("seed " << seed);
    collision::GeometryStore store;
    REQUIRE(store.TryInitialize({ .MaxShapes = SHAPE_CAPACITY }) == collision::Status::Success);
    collision::ShapeHandle cube;
    REQUIRE(store.TryAddPrimitive(collision::MakeBoxShape({CUBE_HALF, CUBE_HALF, CUBE_HALF}), cube) ==
            collision::Status::Success);
    RigidWorld world;
    REQUIRE(world.TryInitialize(store,
                                {
                                    .MaxBodies = 2,
                                    .MaxColliders = 2,
                                    .MaxPendingCommands = QUEUE,
                                    .GravityWorld = {},
                                }) == Status::Success);
    const BodyColliderDescription collider{ .Shape = cube };
    StaticArray<BodyHandle, 2> bodies{};
    for (usize index = 0; index < bodies.GetSize(); ++index)
    {
        REQUIRE(world.TryCreateBody(
                    {
                        .Pose = { .PositionWorld = {3.0 * static_cast<float64>(index), 0.0, 0.0} },
                        .Colliders = BorrowedView<const BodyColliderDescription>(&collider, 1),
                    },
                    bodies[index]) == Status::Success);
    }

    // The model: the open tick, and the admitted keys still pending.
    struct ModelCommand final
    {
        CommandKey Key{};
        usize Body = 0;
    };
    struct Model final
    {
        uint64 NextTick = 0;
        Array<ModelCommand> Pending;
    };
    struct Operation final
    {
        uint32 Kind = 0; ///< 0 admit, 1 duplicate, 2 past tick, 3 step.
        CommandKey Key{};
        usize Body = 0;
    };
    math::RandomStream random;
    REQUIRE(random.TryReseed(seed, 1) == true);
    Array<Operation> operations;
    uint32 sequence = 0;
    for (uint32 index = 0; index < OPERATIONS; ++index)
    {
        operations.Add({ .Kind = random.NextUInt32() % 4U, .Body = random.NextUInt32() % 2U });
        operations[index].Key.Sequence = sequence++;
        operations[index].Key.ProducerId = random.NextUInt32() % 2U;
    }

    StaticArray<usize, 4> reached{};
    bool hasRecovered = false;
    bool wasFull = false;
    RigidWorldCheckpoint checkpoint;
    REQUIRE(checkpoint.TryReserve(world) == Status::Success);
    Model saved;
    uint32 checkpointOperation = OPERATIONS;
    Array<CommandResult> resultsAfterCheckpoint;
    Array<uint64> hashesAfterCheckpoint;
    const auto runFrom =
        [&](uint32 first, Model& inoutModel, Array<CommandResult>& outResults, Array<uint64>& outHashes) {
            outResults.Clear();
            outHashes.Clear();
            for (uint32 index = first; index < OPERATIONS; ++index)
            {
                Operation operation = operations[index];
                // Checkpoint the first time after EARLIEST_CHECKPOINT that admitted work is pending.
                if (first == 0 && checkpointOperation == OPERATIONS && index >= EARLIEST_CHECKPOINT &&
                    inoutModel.Pending.IsEmpty() == false)
                {
                    checkpointOperation = index;
                    REQUIRE(checkpoint.TryCapture(world) == Status::Success);
                    saved.NextTick = inoutModel.NextTick;
                    saved.Pending = inoutModel.Pending;
                }
                if (operation.Kind == 3)
                {
                    const StepResult step = world.Step();
                    REQUIRE(step.Result == Status::Success);
                    // Exactly the model's commands for the tick, in key order, each once.
                    Array<ModelCommand> due;
                    Array<ModelCommand> remaining;
                    for (const ModelCommand& command : inoutModel.Pending)
                    {
                        (command.Key.TargetTick == inoutModel.NextTick ? due : remaining).Add(command);
                    }
                    const ludus::foundation::BorrowedView<const CommandResult> results = world.GetCommandResults();
                    REQUIRE(results.GetSize() == due.GetSize());
                    for (usize result = 0; result < results.GetSize(); ++result)
                    {
                        CHECK(results[result].Key == due[result].Key);
                        CHECK(results[result].Outcome == CommandOutcome::Applied);
                        outResults.Add(results[result]);
                    }
                    inoutModel.Pending = remaining;
                    ++inoutModel.NextTick;
                    outHashes.Add(world.ComputeStateHash());
                    continue;
                }
                Status expected = Status::Success;
                CommandKey key = operation.Key;
                key.TargetTick = inoutModel.NextTick + (operation.Key.Sequence % 3U);
                if (operation.Kind == 1 && inoutModel.Pending.IsEmpty() == false)
                {
                    key = inoutModel.Pending[operation.Key.Sequence % inoutModel.Pending.GetSize()].Key;
                    expected = Status::DuplicateCommand;
                }
                else if (operation.Kind == 2 && inoutModel.NextTick > 0)
                {
                    key.TargetTick = inoutModel.NextTick - 1;
                    expected = Status::PastTick;
                }
                else if (inoutModel.Pending.GetSize() == QUEUE)
                {
                    expected = Status::CapacityExceeded;
                }
                const uint64 hashBefore = world.ComputeStateHash();
                const Status admitted = world.TryEnqueueImpulse(
                    { .Key = key, .Body = bodies[operation.Body], .LinearImpulseInFrame = {1.0, 0.0, 0.0} });
                REQUIRE(admitted == expected);
                if (admitted == Status::Success)
                {
                    hasRecovered = hasRecovered == true || wasFull == true;
                    wasFull = false;
                    // Kept sorted by key, as the world keeps them.
                    usize position = 0;
                    while (position < inoutModel.Pending.GetSize() &&
                           IsOrderedBefore(inoutModel.Pending[position].Key, key) == true)
                    {
                        ++position;
                    }
                    inoutModel.Pending.Add({});
                    for (usize move = inoutModel.Pending.GetSize() - 1; move > position; --move)
                    {
                        inoutModel.Pending[move] = inoutModel.Pending[move - 1];
                    }
                    inoutModel.Pending[position] = { .Key = key, .Body = operation.Body };
                    ++reached[0];
                }
                else
                {
                    // A rejection leaves the accepted state intact.
                    CHECK(world.ComputeStateHash() == hashBefore);
                    ++reached[admitted == Status::DuplicateCommand ? 1U : (admitted == Status::PastTick ? 2U : 3U)];
                    wasFull = wasFull == true || admitted == Status::CapacityExceeded;
                }
                CHECK(world.GetDiagnostics().PendingCommandCount == inoutModel.Pending.GetSize());
            }
        };
    Model model;
    runFrom(0, model, resultsAfterCheckpoint, hashesAfterCheckpoint);
    CHECK(reached[1] > 0);
    CHECK(reached[2] > 0);
    CHECK(reached[3] > 0);
    CHECK(hasRecovered == true);
    REQUIRE(checkpointOperation < OPERATIONS);

    // Restore with admitted work pending and replay the rest of the sequence: the same results and hashes.
    Array<CommandResult> firstResults;
    Array<uint64> firstHashes;
    // Rerun from the checkpoint operation: collect what the uninterrupted run produced from there on.
    REQUIRE(checkpoint.TryRestore(world) == Status::Success);
    Model restored;
    restored.NextTick = saved.NextTick;
    restored.Pending = saved.Pending;
    runFrom(checkpointOperation, restored, firstResults, firstHashes);
    REQUIRE(checkpoint.TryRestore(world) == Status::Success);
    Model again;
    again.NextTick = saved.NextTick;
    again.Pending = saved.Pending;
    Array<CommandResult> secondResults;
    Array<uint64> secondHashes;
    runFrom(checkpointOperation, again, secondResults, secondHashes);
    REQUIRE(firstHashes.GetSize() == secondHashes.GetSize());
    CHECK(FindFirstDivergence(firstHashes, secondHashes) == firstHashes.GetSize());
    REQUIRE(firstResults.GetSize() == secondResults.GetSize());
    for (usize index = 0; index < firstResults.GetSize(); ++index)
    {
        CHECK(firstResults[index].Key == secondResults[index].Key);
    }
    // And the uninterrupted run's tail matches the restored replay's.
    usize tail = 0;
    while (tail < hashesAfterCheckpoint.GetSize() &&
           hashesAfterCheckpoint[hashesAfterCheckpoint.GetSize() - 1 - tail] ==
               firstHashes[firstHashes.GetSize() - 1 - tail])
    {
        ++tail;
        if (tail == firstHashes.GetSize())
        {
            break;
        }
    }
    CHECK(tail == firstHashes.GetSize());
}

TEST_CASE("Both capacity failure classes keep their contracts at the same tick", "[rigid][replay][capacity]")
{
    // Thanks to George Fairbanks, "Better Code Reviews With Design by Contract", IEEE Software 36(6), 2019, and
    // Bertrand Meyer, "Applying Design by Contract", IEEE Computer 25(10), 1992, for separating what each routine
    // owns: a preflight refusal and an exhaustion after detection each promise that no work is dropped or repeated.
    // This world detects before it commits, so after either failure the tick's commands are still pending; the
    // architecture's "committed commands stay applied" holds because nothing was committed.
    constexpr uint32 TWO_PAIRS = 2;
    ReplayScene scene(TWO_PAIRS);
    // Settle the floor contacts of the slab and the stack's base until two pairs are in use, then overload.
    const BodyHandle platform = scene.Targets[static_cast<usize>(Target::Platform)];
    const BodyHandle slab = scene.Targets[static_cast<usize>(Target::Slab)];
    REQUIRE(scene.World.TryDestroyBody(scene.Targets[static_cast<usize>(Target::Ball)]) == Status::Success);
    REQUIRE(scene.World.TryDestroyBody(scene.Bullet) == Status::Success);
    // Keep one pair only: the slab on the floor.
    StaticArray<BodyState, BODY_CAPACITY> states{};
    BodyExportResult exported;
    REQUIRE(scene.World.TryExportBodyStates(BorrowedView<BodyState>(states.GetData(), states.GetSize()), exported) ==
            Status::Success);
    for (usize index = 0; index < exported.WrittenCount; ++index)
    {
        const BodyHandle body = states[index].Body;
        if (states[index].Motion == MotionType::Dynamic && body != slab)
        {
            REQUIRE(scene.World.TryDestroyBody(body) == Status::Success);
        }
    }
    REQUIRE(scene.World.Step().Result == Status::Success);
    const uint64 tick = scene.World.GetNextTick();
    const Vector3d target{1.5, 0.5, -4.0};
    REQUIRE(scene.World.TrySetKinematicTarget(
                { .Key = { .TargetTick = tick }, .Body = platform, .TargetPose = { .PositionWorld = target } }) ==
            Status::Success);
    REQUIRE(scene.World.TryEnqueueForce(
                { .Key = { .TargetTick = tick, .Sequence = 1 }, .Body = slab, .ForceInFrame = {9000.0, 0.0, 0.0} }) ==
            Status::Success);
    const uint64 hash = scene.World.ComputeStateHash();
    ContactExportResult contactsBefore;
    REQUIRE(scene.World.TryExportContacts({}, contactsBefore) == Status::Success);
    const auto requireUntouched = [&]() {
        CHECK(scene.World.GetNextTick() == tick);
        CHECK(scene.World.ComputeStateHash() == hash);
        CHECK(scene.World.GetDiagnostics().PendingCommandCount == 2);
        ContactExportResult contacts;
        REQUIRE(scene.World.TryExportContacts({}, contacts) == Status::Success);
        CHECK(contacts.Tick == contactsBefore.Tick);
        CHECK(contacts.PointCount == contactsBefore.PointCount);
    };

    // Preflight refusal: a read view is active.
    {
        collision::CollisionReadView view;
        REQUIRE(scene.World.TryAcquireCollisionReadView(view) == Status::Success);
        const StepResult refused = scene.World.Step();
        CHECK(refused.Result == Status::InvalidPhase);
        CHECK(refused.ExhaustedTable == ContactTable::None);
    }
    requireUntouched();

    // Exhaustion after detection: two more cubes on the floor need three pairs.
    collision::ShapeHandle cube;
    REQUIRE(scene.Store.TryAddPrimitive(collision::MakeBoxShape({CUBE_HALF, CUBE_HALF, CUBE_HALF}), cube) ==
            collision::Status::Success);
    const BodyHandle first = scene.Add({ .Pose = { .PositionWorld = {4.0, CUBE_HALF, 4.0} } }, cube, 0);
    const BodyHandle second = scene.Add({ .Pose = { .PositionWorld = {-4.0, CUBE_HALF, 4.0} } }, cube, 0);
    const uint64 overloadedHash = scene.World.ComputeStateHash();
    const usize bodiesBefore = scene.World.GetDiagnostics().BodyCount;
    const StepResult exhausted = scene.World.Step();
    CHECK(exhausted.Result == Status::CapacityExceeded);
    CHECK(exhausted.ExhaustedTable == ContactTable::Pairs);
    CHECK(exhausted.RequiredCount == 3);
    CHECK(exhausted.AppliedCommandCount == 0);
    CHECK(scene.World.GetContactDiagnostics().ExhaustedTable == ContactTable::Pairs);
    CHECK(scene.World.ComputeStateHash() == overloadedHash);
    CHECK(scene.World.GetDiagnostics().PendingCommandCount == 2);
    // The structural change made before the step stays applied: both cubes exist once.
    CHECK(scene.World.IsAlive(first) == true);
    CHECK(scene.World.IsAlive(second) == true);
    CHECK(scene.World.GetDiagnostics().BodyCount == bodiesBefore);

    // Recovery: remove the load and step: the target lands once and the force acts once.
    REQUIRE(scene.World.TryDestroyBody(first) == Status::Success);
    REQUIRE(scene.World.TryDestroyBody(second) == Status::Success);
    const float64 slabSpeedBefore = scene.GetStateOrFail(slab).LinearVelocityWorld.X;
    const StepResult recovered = scene.World.Step();
    REQUIRE(recovered.Result == Status::Success);
    CHECK(recovered.Tick == tick);
    CHECK(recovered.AppliedCommandCount == 2);
    CHECK(GetMaxDifference(scene.GetStateOrFail(platform).Pose.PositionWorld, target) <= 1.0e-9);
    CHECK(scene.GetStateOrFail(slab).LinearVelocityWorld.X > slabSpeedBefore);
    CHECK(scene.World.GetDiagnostics().PendingCommandCount == 0);
    // The following tick applies nothing again.
    const StepResult next = scene.World.Step();
    CHECK(next.AppliedCommandCount == 0);
}

TEST_CASE("A dense pile reports its quadratic candidate work within the admitted limits", "[rigid][stress]")
{
    constexpr uint32 PILE = 40;
    constexpr uint32 PILE_BODIES = PILE + 1;
    const bool isRoomy = GENERATE(true, false);
    INFO((isRoomy == true ? "enough capacity" : "too few pairs"));
    collision::GeometryStore store;
    REQUIRE(store.TryInitialize({ .MaxShapes = SHAPE_CAPACITY }) == collision::Status::Success);
    collision::ShapeHandle cube;
    collision::ShapeHandle floor;
    REQUIRE(store.TryAddPrimitive(collision::MakeBoxShape({0.4, 0.4, 0.4}), cube) == collision::Status::Success);
    REQUIRE(store.TryAddPrimitive(collision::MakeBoxShape({10.0, 0.5, 10.0}), floor) == collision::Status::Success);
    // Every cube overlaps most others: the worst case for candidate pairs.
    const uint32 pairs = isRoomy == true ? PILE * PILE : 16U;
    const uint32 points = isRoomy == true ? 16U * PILE * PILE : 512U;
    RigidWorld world;
    REQUIRE(world.TryInitialize(store,
                                {
                                    .MaxBodies = PILE_BODIES,
                                    .MaxColliders = PILE_BODIES,
                                    .MaxPendingCommands = 1,
                                    .MaxContactPairs = pairs,
                                    .MaxContactPoints = points,
                                    .MaxSolverRows = points * CONTACT_POINT_ROW_COUNT,
                                    .MaxIslands = PILE_BODIES,
                                }) == Status::Success);
    const BodyColliderDescription floorCollider{ .Shape = floor };
    BodyHandle floorBody;
    REQUIRE(world.TryCreateBody(
                {
                    .Motion = MotionType::Static,
                    .Pose = { .PositionWorld = {0.0, -0.5, 0.0} },
                    .Colliders = BorrowedView<const BodyColliderDescription>(&floorCollider, 1),
                },
                floorBody) == Status::Success);
    math::RandomStream random;
    REQUIRE(random.TryReseed(2031, 3) == true);
    const BodyColliderDescription collider{ .Shape = cube };
    for (uint32 index = 0; index < PILE; ++index)
    {
        BodyHandle body;
        REQUIRE(world.TryCreateBody(
                    {
                        .Pose =
                        {
                            .PositionWorld = {static_cast<float64>(random.NextFloat01()),
                                              0.4 + static_cast<float64>(random.NextFloat01()) * 1.2,
                                              static_cast<float64>(random.NextFloat01())},
                        },
                        .Colliders = BorrowedView<const BodyColliderDescription>(&collider, 1),
                    },
                    body) == Status::Success);
    }
    const uint64 hash = world.ComputeStateHash();
    const StepResult step = world.Step();
    const ContactDiagnostics& diagnostics = world.GetContactDiagnostics();
    UNSCOPED_INFO("dense pile of " << PILE << ": " << diagnostics.CandidatePairCount << " candidates, "
                                   << diagnostics.TestedPairCount << " tested, " << diagnostics.PairCount << " pairs, "
                                   << diagnostics.PointCount << " points");
    // Candidates are counted once per dynamic collider that finds them: at most every ordered pair plus the floor.
    CHECK(diagnostics.CandidatePairCount <= static_cast<usize>(PILE) * PILE);
    CHECK(diagnostics.TestedPairCount <= static_cast<usize>(PILE) * (PILE - 1) / 2 + PILE);
    CHECK(diagnostics.PairCount > static_cast<usize>(PILE));
    if (isRoomy == true)
    {
        REQUIRE(step.Result == Status::Success);
        CHECK(diagnostics.PairHighWater == diagnostics.PairCount);
        for (uint32 tick = 0; tick < 30; ++tick)
        {
            REQUIRE(world.Step().Result == Status::Success);
        }
        CHECK(world.GetSolverDiagnostics().RowHighWater <= static_cast<usize>(points) * CONTACT_POINT_ROW_COUNT);
    }
    else
    {
        CHECK(step.Result == Status::CapacityExceeded);
        CHECK(step.ExhaustedTable == ContactTable::Pairs);
        CHECK(step.RequiredCount == diagnostics.PairCount);
        CHECK(world.ComputeStateHash() == hash);
        CHECK(world.GetNextTick() == 0);
    }
}

TEST_CASE("Replay from the nearest checkpoint finds the same divergence for less work", "[rigid][replay][spacing]")
{
    // Thanks to Robert H. B. Netzer and Mark H. Weaver, "Optimal Tracing and Incremental Reexecution for Debugging
    // Long-Running Programs", PLDI 1994, pages 313-325, section 3, for trading checkpoint spacing against the time
    // to reconstruct a target state, and to Bob Boothe, "Efficient Algorithms for Bidirectional Debugging", PLDI
    // 2000, pages 299-310, section 5.1, for keeping recent checkpoints dense and older ones sparse under a fixed
    // budget. Both are compared here on Ludus's own checkpoints and ordered commands.
    constexpr uint64 RUN_TICKS = 240;
    constexpr uint64 DIVERGENT_TICK = 225;
    constexpr usize BUDGET = 4;
    ReplayScene scene;
    const Array<ScriptedCommand> script = MakeScript(RUN_TICKS);
    Array<ScriptedCommand> changed = script;
    changed.Add(
    {
        .Tick = DIVERGENT_TICK,
        .Body = Target::Ball,
        .Kind = CommandKind::Impulse,
        .Value = {50.0, 0.0, 0.0},
        .Sequence = 9,
    });

    // Record the uninterrupted run, capturing every 20 ticks into a pool; policies then keep a subset of them.
    constexpr uint64 RECORD_SPACING = 20;
    constexpr usize POOL = RUN_TICKS / RECORD_SPACING;
    StaticArray<RigidWorldCheckpoint, POOL> pool{};
    for (RigidWorldCheckpoint& checkpoint : pool)
    {
        REQUIRE(checkpoint.TryReserve(scene.World) == Status::Success);
    }
    Array<uint64> recorded;
    Array<uint64> chunk;
    uint64 captureNanoseconds = 0;
    for (usize index = 0; index < POOL; ++index)
    {
        const uint64 captureStart = ludus::foundation::time::NowTicks();
        REQUIRE(pool[index].TryCapture(scene.World) == Status::Success);
        captureNanoseconds += ludus::foundation::time::NowTicks() - captureStart;
        scene.Run(script, (index + 1) * RECORD_SPACING, chunk);
        for (const uint64 hash : chunk)
        {
            recorded.Add(hash);
        }
    }
    // Replay from a kept checkpoint with the changed commands, and find the first divergent tick.
    uint64 restoreNanoseconds = 0;
    uint64 replayNanoseconds = 0;
    const auto locate = [&](usize checkpointIndex, uint64& outReplayTicks) -> uint64 {
        const RigidWorldCheckpoint& start = pool[checkpointIndex];
        const uint64 restoreStart = ludus::foundation::time::NowTicks();
        REQUIRE(start.TryRestore(scene.World) == Status::Success);
        const uint64 replayStart = ludus::foundation::time::NowTicks();
        restoreNanoseconds = replayStart - restoreStart;
        // The restored tick's contacts, solver caches and bodies hash as they did when captured.
        REQUIRE(scene.World.ComputeStateHash() == start.GetStateHash());
        Array<uint64> replayed;
        scene.Run(changed, RUN_TICKS, replayed);
        replayNanoseconds = ludus::foundation::time::NowTicks() - replayStart;
        outReplayTicks = RUN_TICKS - start.GetTick();
        for (usize index = 0; index < replayed.GetSize(); ++index)
        {
            if (replayed[index] != recorded[start.GetTick() + index])
            {
                return start.GetTick() + index;
            }
        }
        return RUN_TICKS;
    };
    uint64 fromStart = 0;
    const uint64 fullDivergence = locate(0, fromStart);
    const uint64 fromStartNanoseconds = replayNanoseconds;
    CHECK(fullDivergence == DIVERGENT_TICK);
    // Even spacing keeps every POOL / BUDGET-th checkpoint; the recent-dense policy keeps the newest ones close.
    const StaticArray<usize, BUDGET> even{0, 3, 6, 9};
    const StaticArray<usize, BUDGET> recentDense{0, 8, 10, 11};
    const auto nearest = [](const StaticArray<usize, BUDGET>& kept, uint64 tick) {
        usize best = kept[0];
        for (const usize index : kept)
        {
            best = index * RECORD_SPACING <= tick && index > best ? index : best;
        }
        return best;
    };
    uint64 evenTicks = 0;
    uint64 recentTicks = 0;
    CHECK(locate(nearest(even, DIVERGENT_TICK), evenTicks) == DIVERGENT_TICK);
    const uint64 evenNanoseconds = replayNanoseconds;
    CHECK(locate(nearest(recentDense, DIVERGENT_TICK), recentTicks) == DIVERGENT_TICK);
    // A missing checkpoint falls back to an earlier complete one, at a longer distance.
    uint64 fallbackTicks = 0;
    CHECK(locate(nearest(even, DIVERGENT_TICK) - 3, fallbackTicks) == DIVERGENT_TICK);
    CHECK(fallbackTicks > evenTicks);
    // An older request: state at tick 130 from each policy.
    const uint64 older = 130;
    const uint64 evenOlder = older - nearest(even, older) * RECORD_SPACING;
    const uint64 recentOlder = older - nearest(recentDense, older) * RECORD_SPACING;
    UNSCOPED_INFO("capture " << captureNanoseconds / POOL << " ns, restore " << restoreNanoseconds
                             << " ns; replay to the divergence from start " << fromStartNanoseconds
                             << " ns, from the even policy's checkpoint " << evenNanoseconds << " ns");
    UNSCOPED_INFO("bytes per checkpoint " << pool[POOL - 1].GetCapturedBytes() << "; replay ticks to the divergence: "
                                          << "from start " << fromStart << ", even " << evenTicks << ", recent-dense "
                                          << recentTicks << ", fallback " << fallbackTicks << "; to tick 130: even "
                                          << evenOlder << ", recent-dense " << recentOlder);
    CHECK(recentTicks <= evenTicks);
    CHECK(evenTicks < fromStart);
}
