#include "rigid_test_support.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/physics/rigid/checkpoint.h>
#include <ludus/physics/rigid/joints.h>
#include <ludus/physics/rigid/sleep.h>

using namespace ludus::physics::rigid;
using namespace ludus::physics::rigid::test;
using ludus::foundation::StaticArray;
namespace collision = ludus::physics::collision;

namespace
{
constexpr usize SLEEP_RECORD_CAPACITY = 2;
constexpr float64 SLEEP_DWELL_SECONDS = 0.05;
constexpr uint32 SETTLING_TICKS = 180;

SleepState ReadSleep(const RigidWorld& world, BodyHandle body)
{
    StaticArray<SleepState, SLEEP_RECORD_CAPACITY> records{};
    SleepExportResult result;
    REQUIRE(world.TryExportSleep({records.GetData(), records.GetSize()}, result) == Status::Success);
    REQUIRE(result.IsComplete);
    for (usize index = 0; index < result.WrittenCount; ++index)
    {
        if (records[index].Body == body)
        {
            return records[index];
        }
    }
    FAIL("No published sleep state for the dynamic body");
    return {};
}
} // namespace

TEST_CASE("An impulse wakes a whole sleeping joint component and replays exactly", "[rigid][sleep]")
{
    WorldFixture fixture(
    {
        .GravityWorld = {},
        .MaxJoints = 1,
        .Sleep = { .IsEnabled = true, .DwellSeconds = SLEEP_DWELL_SECONDS },
    });
    RigidWorld& world = fixture.World;
    const BodyHandle first = fixture.CreateDynamic(fixture.Sphere, {});
    const BodyHandle second = fixture.CreateDynamic(fixture.Sphere, {1, 0, 0});
    JointHandle joint;
    REQUIRE(world.TryEnqueueCreateJoint(
                {
                    .Description =
                    {
                        .Kind = JointKind::Distance,
                        .FirstBody = first,
                        .SecondBody = second,
                        .DistanceMeters = 1,
                    },
                },
                joint) == Status::Success);
    fixture.StepTicks(12);
    const SleepState firstSleep = ReadSleep(world, first);
    const SleepState secondSleep = ReadSleep(world, second);
    CHECK(firstSleep.IsSleeping);
    CHECK(secondSleep.IsSleeping);
    CHECK(firstSleep.Component == first);
    CHECK(secondSleep.Component == first);
    CHECK(fixture.GetState(second).IsSleeping);
    SleepExportResult truncated;
    REQUIRE(world.TryExportSleep({}, truncated) == Status::Success);
    CHECK(truncated.BodyCount == 2);
    CHECK(truncated.WrittenCount == 0);
    CHECK(truncated.IsComplete == false);

    RigidWorldCheckpoint checkpoint;
    REQUIRE(checkpoint.TryReserve(world) == Status::Success);
    REQUIRE(checkpoint.TryCapture(world) == Status::Success);
    const ImpulseCommand impulse
    {
        .Key = { .TargetTick = world.GetNextTick() },
        .Body = second,
        .LinearImpulseInFrame = {100, 0, 0},
    };
    REQUIRE(world.TryEnqueueImpulse(impulse) == Status::Success);
    fixture.StepTicks(1);
    CHECK(ReadSleep(world, first).WakeReason == SleepWakeReason::Force);
    CHECK(ReadSleep(world, second).WakeReason == SleepWakeReason::Force);
    CHECK(fixture.GetState(first).LinearVelocityWorld.X > 0);
    const uint64 acceptedHash = world.ComputeStateHash();
    REQUIRE(checkpoint.TryRestore(world) == Status::Success);
    CHECK(ReadSleep(world, second).IsSleeping);
    REQUIRE(world.TryEnqueueImpulse(impulse) == Status::Success);
    fixture.StepTicks(1);
    CHECK(world.ComputeStateHash() == acceptedHash);
}

TEST_CASE("Removing a static support wakes a body sleeping on solved contact", "[rigid][sleep]")
{
    WorldFixture fixture(
    {
        .MaxContactPairs = 8,
        .MaxContactPoints = 24,
        .MaxSolverRows = 72,
        .MaxIslands = 4,
        .Sleep = { .IsEnabled = true, .DwellSeconds = SLEEP_DWELL_SECONDS },
    });
    RigidWorld& world = fixture.World;
    const BodyColliderDescription supportCollider{ .Shape = fixture.Box };
    BodyHandle support;
    REQUIRE(world.TryCreateBody({ .Motion = MotionType::Static, .Colliders = {&supportCollider, 1} }, support) ==
            Status::Success);
    const BodyHandle body = fixture.CreateDynamic(fixture.Sphere, {0, 1.5, 0});
    fixture.StepTicks(SETTLING_TICKS);
    REQUIRE(ReadSleep(world, body).IsSleeping);
    const math::Vector3d positionWorld = fixture.GetState(body).Pose.PositionWorld;
    fixture.StepTicks(2);
    CHECK(fixture.GetState(body).Pose.PositionWorld == positionWorld);
    REQUIRE(world.TryDestroyBody(support) == Status::Success);
    fixture.StepTicks(1);
    const SleepState awake = ReadSleep(world, body);
    CHECK(awake.IsSleeping == false);
    CHECK(awake.WakeReason == SleepWakeReason::ContactChanged);
    CHECK(fixture.GetState(body).LinearVelocityWorld.Y < 0);
}

TEST_CASE("Rotation stays awake and a moving kinematic joint endpoint wakes a settled body", "[rigid][sleep]")
{
    constexpr uint32 REST_TICKS = 12;
    constexpr float64 TARGET_METERS = 0.1;
    WorldFixture fixture(
    {
        .GravityWorld = {},
        .MaxJoints = 1,
        .Sleep = { .IsEnabled = true, .DwellSeconds = SLEEP_DWELL_SECONDS },
    });
    RigidWorld& world = fixture.World;
    const BodyHandle guide = fixture.CreateKinematic({1, 0, 0});
    const BodyHandle body = fixture.CreateDynamic(fixture.Sphere, {});
    JointHandle hinge;
    REQUIRE(world.TryEnqueueCreateJoint(
                {
                    .Description =
                    {
                        .Kind = JointKind::Hinge,
                        .FirstBody = body,
                        .SecondBody = guide,
                        .SecondFrame = { .PositionBody = {-1, 0, 0} },
                    },
                },
                hinge) == Status::Success);
    const float64 turnPerSecond = 2 * math::kPi / DEFAULT_TICK_SECONDS;
    REQUIRE(world.TrySetBodyVelocity(body, {}, {turnPerSecond, 0, 0}) == Status::Success);
    fixture.StepTicks(REST_TICKS);
    CHECK(ReadSleep(world, body).IsSleeping == false);
    REQUIRE(world.TrySetBodyVelocity(body, {}, {}) == Status::Success);
    fixture.StepTicks(REST_TICKS);
    CHECK(ReadSleep(world, body).IsSleeping);
    REQUIRE(world.TrySetKinematicTarget(
    {
        .Key = { .TargetTick = world.GetNextTick() },
        .Body = guide,
        .TargetPose = { .PositionWorld = {1 + TARGET_METERS, 0, 0} },
    }) == Status::Success);
    fixture.StepTicks(1);
    CHECK(ReadSleep(world, body).WakeReason == SleepWakeReason::MovingKinematic);
    CHECK(fixture.GetState(body).Pose.PositionWorld.X > 0);
}
