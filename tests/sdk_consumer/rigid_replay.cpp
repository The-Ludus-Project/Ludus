// One authored rigid-body scene and recorded input sequence, stepped headlessly through the installed SDK by both
// the native consumer and the Wasm consumer (tests/sdk_consumer/rigid_web), so that their results can be compared
// at matching ticks (physics gate P2.7).
//
// Every run checks the scene against independent answers and prints lines a comparison script reads:
//
//   rigid-replay sample tick=<t> body=<name> px= py= pz= vx= vy= vz=
//   rigid-replay impulse target=<tick> first-sideways-export=<index> vx= expected-vx= vy-error=
//   rigid-replay rejected table=<table> required=<count>
//   rigid-replay summary ... result=pass|FAIL [FAILED:<check> ...]
//
// scripts/python/rigid_replay_compare.py compares two runs' samples with the tolerances documented in
// docs/architecture/physics-rigid.md ("Native and browser replay").

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/commands.h>
#include <ludus/physics/rigid/contacts.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/solver.h>
#include <ludus/physics/rigid/status.h>

#include <iomanip>
#include <iostream>

namespace
{
namespace collision = ludus::physics::collision;
namespace rigid = ludus::physics::rigid;
namespace math = ludus::foundation::math;
using ludus::foundation::BorrowedView;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;
using math::Vector3d;

constexpr float64 GRAVITY = rigid::STANDARD_GRAVITY_METERS_PER_SECOND_SQUARED;
constexpr float64 TICK = rigid::DEFAULT_TICK_SECONDS;
constexpr uint32 CAPACITY = 16;
constexpr uint32 POINT_CAPACITY = 64;
constexpr uint32 RUN_TICKS = 180;
constexpr uint32 SAMPLE_SPACING = 15;
constexpr uint32 STACK_HEIGHT = 3;
constexpr float64 CUBE_HALF_METERS = 0.5;
constexpr float64 BALL_RADIUS_METERS = 0.25;
constexpr float64 BALL_DROP_METERS = 2.0;
constexpr float64 RESTITUTION = 0.5;
constexpr uint32 BOUNCY = 1;
/// The recorded input: a sideways impulse on the high sphere at tick 0, and a push on the stack's top cube.
constexpr float64 SIDEWAYS_IMPULSE_NEWTON_SECONDS = 10.0;
constexpr uint32 PUSH_TICK = 100;
constexpr float64 PUSH_NEWTON_SECONDS = 300.0;
/// The stack is at rest within these bounds by tick 90, before the push.
constexpr uint32 SETTLED_TICK = 90;
constexpr float64 SETTLED_SPEED = 1.0e-2;
constexpr float64 SETTLED_HEIGHT_METERS = 5.0e-3;
/// Semi-implicit Euler gives v = -g t exactly at tick boundaries; float64 rounding only.
constexpr float64 FREE_FALL_TOLERANCE = 1.0e-9;
constexpr uint32 PRINT_PRECISION = 17;

/// Bodies the recorded run samples, in print order.
enum class Sampled : uint32
{
    StackBottom,
    StackMiddle,
    StackTop,
    Ball,
    High,
    Count,
};
constexpr usize SAMPLED_COUNT = static_cast<usize>(Sampled::Count);
constexpr StaticArray<const char*, SAMPLED_COUNT> SAMPLED_NAMES{"stack-bottom",
                                                                "stack-middle",
                                                                "stack-top",
                                                                "ball",
                                                                "high"};

class Report final
{
public:
    Report& Require(const char* check, bool isMet) noexcept
    {
        if (isMet == false)
        {
            mIsPassing = false;
            mFailures[mFailureCount < mFailures.GetSize() ? mFailureCount++ : mFailureCount - 1] = check;
        }
        return *this;
    }

    [[nodiscard]] bool IsPassing() const noexcept
    {
        return mIsPassing;
    }

    void PrintFailures() const noexcept
    {
        for (usize index = 0; index < mFailureCount; ++index)
        {
            std::cout << " FAILED:" << mFailures[index];
        }
    }

private:
    static constexpr usize MAX_FAILURES = 16;
    StaticArray<const char*, MAX_FAILURES> mFailures{};
    usize mFailureCount = 0;
    bool mIsPassing = true;
};

struct ReplayScene final
{
    collision::GeometryStore Store;
    rigid::RigidWorld World;
    StaticArray<rigid::BodyHandle, SAMPLED_COUNT> Bodies{};

    [[nodiscard]] bool TryBuild(uint32 maxContactPairs, uint32 maxContactPoints = POINT_CAPACITY) noexcept
    {
        collision::ShapeHandle floor;
        collision::ShapeHandle cube;
        collision::ShapeHandle ball;
        if (Store.TryInitialize({ .MaxShapes = CAPACITY }) != collision::Status::Success ||
            Store.TryAddPrimitive(collision::MakeBoxShape({10.0, 0.5, 10.0}), floor) != collision::Status::Success ||
            Store.TryAddPrimitive(collision::MakeBoxShape({CUBE_HALF_METERS, CUBE_HALF_METERS, CUBE_HALF_METERS}),
                                  cube) != collision::Status::Success ||
            Store.TryAddPrimitive(collision::MakeSphereShape(BALL_RADIUS_METERS), ball) != collision::Status::Success)
        {
            return false;
        }
        if (World.TryInitialize(Store,
                                {
                                    .MaxBodies = CAPACITY,
                                    .MaxColliders = CAPACITY,
                                    .MaxPendingCommands = CAPACITY,
                                    .MaxContactPairs = maxContactPairs,
                                    .MaxContactPoints = maxContactPoints,
                                    .MaxSolverRows = maxContactPoints * rigid::CONTACT_POINT_ROW_COUNT,
                                    .MaxIslands = CAPACITY,
                                    .MaxSurfaceMaterials = 1,
                                }) != rigid::Status::Success ||
            World.TrySetSurfaceMaterial(BOUNCY, { .Friction = 0.3, .Restitution = RESTITUTION }) !=
                rigid::Status::Success)
        {
            return false;
        }
        rigid::BodyHandle ground;
        bool isBuilt = add(
            {
                .Motion = rigid::MotionType::Static,
                .Pose =
                {
                    .PositionWorld = {0.0, -0.5, 0.0},
                },
            },
            floor,
            0,
            ground);
        for (uint32 level = 0; level < STACK_HEIGHT; ++level)
        {
            const float64 height = CUBE_HALF_METERS * static_cast<float64>(2 * level + 1);
            isBuilt = isBuilt == true && add(
                                             {
                                                 .Pose =
                                                 {
                                                     .PositionWorld = {-3.0, height, 0.0},
                                                 },
                                             },
                                             cube,
                                             0,
                                             Bodies[level]);
        }
        isBuilt = isBuilt == true && add({ .Pose = { .PositionWorld = {3.0, BALL_DROP_METERS, 0.0} } },
                                         ball,
                                         BOUNCY,
                                         Bodies[static_cast<usize>(Sampled::Ball)]);
        return isBuilt == true && add(
                                      {
                                          .Pose =
                                          {
                                              .PositionWorld = {0.0, 20.0, 5.0},
                                          },
                                      },
                                      ball,
                                      0,
                                      Bodies[static_cast<usize>(Sampled::High)]);
    }

    [[nodiscard]] rigid::BodyState GetState(Sampled body) const noexcept
    {
        rigid::BodyState state;
        (void)World.TryGetBodyState(Bodies[static_cast<usize>(body)], state);
        return state;
    }

private:
    bool add(rigid::BodyDescription description,
             collision::ShapeHandle shape,
             uint32 material,
             rigid::BodyHandle& outBody) noexcept
    {
        const rigid::BodyColliderDescription collider{ .Shape = shape, .Material = material };
        description.Colliders = BorrowedView<const rigid::BodyColliderDescription>(&collider, 1);
        return World.TryCreateBody(description, outBody) == rigid::Status::Success;
    }
};

/// Step the high sphere with a sideways impulse targeted at `targetTick`, and find the first exported state that
/// moves sideways. The impulse acts in the step that simulates its target tick, so the state exported after that
/// step (index `targetTick`, counting exports from zero) is the first that moves. Gravity is unaffected.
bool RunImpulseTiming(uint32 targetTick, Report& inoutReport) noexcept
{
    ReplayScene scene;
    if (scene.TryBuild(CAPACITY) == false)
    {
        return false;
    }
    const rigid::BodyHandle high = scene.Bodies[static_cast<usize>(Sampled::High)];
    rigid::BodyMassInfo mass;
    if (scene.World.TryGetBodyMass(high, mass) != rigid::Status::Success ||
        scene.World.TryEnqueueImpulse(
        {
            .Key = { .TargetTick = targetTick },
            .Body = high,
            .LinearImpulseInFrame = {SIDEWAYS_IMPULSE_NEWTON_SECONDS, 0.0, 0.0},
        }) != rigid::Status::Success)
    {
        return false;
    }
    constexpr uint32 OBSERVED_TICKS = 12;
    uint32 firstSideways = OBSERVED_TICKS;
    float64 sidewaysSpeed = 0.0;
    float64 fallError = 0.0;
    for (uint32 tick = 0; tick < OBSERVED_TICKS; ++tick)
    {
        if (scene.World.Step().Result != rigid::Status::Success)
        {
            return false;
        }
        const rigid::BodyState state = scene.GetState(Sampled::High);
        if (firstSideways == OBSERVED_TICKS && state.LinearVelocityWorld.X != 0.0)
        {
            firstSideways = tick;
            sidewaysSpeed = state.LinearVelocityWorld.X;
        }
        const float64 expectedFall = -GRAVITY * TICK * static_cast<float64>(tick + 1);
        fallError = math::Max(fallError, math::Abs(state.LinearVelocityWorld.Y - expectedFall));
    }
    const float64 expectedSpeed = SIDEWAYS_IMPULSE_NEWTON_SECONDS / mass.Frame.MassKilograms;
    std::cout << "rigid-replay impulse target=" << targetTick << " first-sideways-export=" << firstSideways
              << " vx=" << sidewaysSpeed << " expected-vx=" << expectedSpeed << " vy-error=" << fallError << '\n';
    inoutReport.Require("impulse-tick", firstSideways == targetTick)
        .Require("impulse-speed", math::Abs(sidewaysSpeed - expectedSpeed) <= FREE_FALL_TOLERANCE * expectedSpeed)
        .Require("impulse-fall", fallError <= FREE_FALL_TOLERANCE);
    return true;
}

/// Grow the stack's pair, point and row tables together and read the original handles after retrying.
bool RunRejectedScene(Report& inoutReport) noexcept
{
    ReplayScene scene;
    if (scene.TryBuild(1, 1) == false)
    {
        return false;
    }
    const uint64 tickBefore = scene.World.GetNextTick();
    const rigid::StepResult step = scene.World.Step();
    std::cout << "rigid-replay rejected table=" << rigid::GetContactTableName(step.ExhaustedTable)
              << " required=" << step.RequiredCount << '\n';
    inoutReport.Require("rejected-status", step.Result == rigid::Status::CapacityExceeded)
        .Require("rejected-table", step.ExhaustedTable == rigid::ContactTable::Pairs)
        .Require("rejected-count", step.RequiredCount > 1)
        .Require("rejected-tick", scene.World.GetNextTick() == tickBefore);
    const rigid::ContactDiagnostics& counts = scene.World.GetContactDiagnostics();
    if (counts.PointCount <= 1 || counts.PointCount > rigid::MAX_RIGID_WORLD_CONTACT_POINTS ||
        scene.World.TryGrowContactCapacity(
        {
            .Pairs = counts.PairCount,
            .Points = counts.PointCount,
            .Rows = counts.PointCount * rigid::CONTACT_POINT_ROW_COUNT,
        }) != rigid::Status::Success)
    {
        return false;
    }
    const rigid::StepResult retry = scene.World.Step();
    inoutReport.Require("retry-status", retry.Result == rigid::Status::Success)
        .Require("retry-tick", retry.Tick == tickBefore);
    for (const rigid::BodyHandle body : scene.Bodies)
    {
        rigid::BodyState state;
        inoutReport.Require("retry-handle", scene.World.TryGetBodyState(body, state) == rigid::Status::Success);
    }
    return true;
}
} // namespace

bool ExerciseInstalledRigidReplay() noexcept
{
    std::cout << std::setprecision(PRINT_PRECISION);
    Report report;
    ReplayScene scene;
    if (scene.TryBuild(CAPACITY) == false ||
        scene.World.TryEnqueueImpulse(
        {
            .Key = { .TargetTick = 0 },
            .Body = scene.Bodies[static_cast<usize>(Sampled::High)],
            .LinearImpulseInFrame = {SIDEWAYS_IMPULSE_NEWTON_SECONDS, 0.0, 0.0},
        }) != rigid::Status::Success ||
        scene.World.TryEnqueueImpulse(
        {
            .Key = { .TargetTick = PUSH_TICK },
            .Body = scene.Bodies[static_cast<usize>(Sampled::StackTop)],
            .LinearImpulseInFrame = {PUSH_NEWTON_SECONDS, 0.0, 0.0},
        }) != rigid::Status::Success)
    {
        std::cout << "rigid-replay summary result=FAIL FAILED:build\n";
        return false;
    }
    uint32 firstBallContact = RUN_TICKS;
    float64 reboundApex = 0.0;
    bool hasRebounded = false;
    float64 settledSpeed = 0.0;
    float64 settledHeightError = 0.0;
    uint64 stepNanoseconds = 0;
    for (uint32 tick = 0; tick < RUN_TICKS; ++tick)
    {
        const uint64 start = ludus::foundation::time::NowTicks();
        const rigid::StepResult step = scene.World.Step();
        stepNanoseconds += ludus::foundation::time::NowTicks() - start;
        if (step.Result != rigid::Status::Success)
        {
            std::cout << "rigid-replay summary tick=" << tick << " result=FAIL FAILED:step\n";
            return false;
        }
        const rigid::BodyState ball = scene.GetState(Sampled::Ball);
        if (firstBallContact == RUN_TICKS && ball.LinearVelocityWorld.Y > 0.0)
        {
            firstBallContact = tick;
            hasRebounded = true;
        }
        if (hasRebounded == true)
        {
            reboundApex = math::Max(reboundApex, ball.Pose.PositionWorld.Y - BALL_RADIUS_METERS);
        }
        if (tick + 1 == SETTLED_TICK)
        {
            for (uint32 level = 0; level < STACK_HEIGHT; ++level)
            {
                const rigid::BodyState cube = scene.GetState(static_cast<Sampled>(level));
                settledSpeed = math::Max(settledSpeed, math::Length(cube.LinearVelocityWorld));
                const float64 expected = CUBE_HALF_METERS * static_cast<float64>(2 * level + 1);
                settledHeightError = math::Max(settledHeightError, math::Abs(cube.Pose.PositionWorld.Y - expected));
            }
        }
        if ((tick + 1) % SAMPLE_SPACING == 0)
        {
            for (usize body = 0; body < SAMPLED_COUNT; ++body)
            {
                const rigid::BodyState state = scene.GetState(static_cast<Sampled>(body));
                std::cout << "rigid-replay sample tick=" << tick + 1 << " body=" << SAMPLED_NAMES[body]
                          << " px=" << state.Pose.PositionWorld.X << " py=" << state.Pose.PositionWorld.Y
                          << " pz=" << state.Pose.PositionWorld.Z << " vx=" << state.LinearVelocityWorld.X
                          << " vy=" << state.LinearVelocityWorld.Y << " vz=" << state.LinearVelocityWorld.Z << '\n';
            }
        }
    }
    // Free flight from the drop height: contact when the ball has fallen BALL_DROP - radius.
    const float64 fallSeconds = math::Sqrt(2.0 * (BALL_DROP_METERS - BALL_RADIUS_METERS) / GRAVITY);
    const uint32 expectedContact = static_cast<uint32>(fallSeconds / TICK);
    const float64 dropHeight = BALL_DROP_METERS - BALL_RADIUS_METERS;
    report.Require("ball-contact", firstBallContact + 2 >= expectedContact && firstBallContact <= expectedContact + 2)
        .Require("ball-apex", hasRebounded == true && reboundApex < RESTITUTION * dropHeight)
        .Require("stack-settled", settledSpeed <= SETTLED_SPEED)
        .Require("stack-height", settledHeightError <= SETTLED_HEIGHT_METERS);
    const bool hasRun =
        RunImpulseTiming(0, report) == true && RunImpulseTiming(5, report) == true && RunRejectedScene(report) == true;
    report.Require("auxiliary-scenes", hasRun);
    std::cout << "rigid-replay summary ticks=" << RUN_TICKS << " ball-contact-tick=" << firstBallContact
              << " expected-contact-tick=" << expectedContact << " ball-apex=" << reboundApex
              << " stack-speed=" << settledSpeed << " stack-height-error=" << settledHeightError
              << " state-hash=" << scene.World.ComputeStateHash()
              << " step-microseconds=" << static_cast<float64>(stepNanoseconds) / 1000.0 / RUN_TICKS
              << " result=" << (report.IsPassing() == true ? "pass" : "FAIL");
    report.PrintFailures();
    std::cout << '\n';
    return report.IsPassing();
}
