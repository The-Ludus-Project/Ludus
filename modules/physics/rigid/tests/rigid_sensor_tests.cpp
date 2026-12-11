#include "rigid_test_support.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/physics/rigid/checkpoint.h>
#include <ludus/physics/rigid/sensors.h>

using namespace ludus::physics::rigid;
using namespace ludus::physics::rigid::test;
namespace collision = ludus::physics::collision;

namespace
{
constexpr uint64 SENSOR_BINDING = 39;
constexpr uint64 PLAYER_BINDING = 71;
constexpr usize RECORD_CAPACITY = 4;

[[nodiscard]] BodyHandle CreateSphere(WorldFixture& inoutFixture,
                                      MotionType motion,
                                      Vector3d positionWorld,
                                      uint64 binding,
                                      bool isSensor = false)
{
    const BodyColliderDescription collider
    {
        .Shape = inoutFixture.Sphere,
        .Participation = { .IsSolid = isSensor == false, .IsSensor = isSensor, .IsQueryable = false },
        .Binding = binding,
    };
    BodyHandle body;
    REQUIRE(inoutFixture.World.TryCreateBody(
                { .Motion = motion, .Pose = { .PositionWorld = positionWorld }, .Colliders = {&collider, 1} },
                body) == Status::Success);
    return body;
}

[[nodiscard]] collision::ColliderHandle GetCollider(const RigidWorld& world, BodyHandle body)
{
    collision::ColliderHandle collider;
    usize count = 0;
    REQUIRE(world.TryGetBodyColliders(body, {&collider, 1}, count) == Status::Success);
    REQUIRE(count == 1);
    return collider;
}

void MoveSphere(RigidWorld& inoutWorld, BodyHandle body, float64 x)
{
    REQUIRE(inoutWorld.TrySetKinematicTarget(
    {
        .Key = { .TargetTick = inoutWorld.GetNextTick() },
        .Body = body,
        .TargetPose = { .PositionWorld = {x, 0, 0} },
    }) == Status::Success);
}

void CheckEvent(const RigidWorld& world,
                collision::ColliderHandle sensor,
                collision::ColliderHandle other,
                uint64 tick,
                SensorEventKind kind,
                SensorExitReason reason = SensorExitReason::None)
{
    ludus::foundation::StaticArray<SensorEvent, RECORD_CAPACITY> events{};
    SensorReadResult result;
    REQUIRE(world.GetSensorEvents({events.GetData(), events.GetSize()}, result) == Status::Success);
    REQUIRE(result.HasCompletedTick);
    REQUIRE(result.Tick == tick);
    REQUIRE(result.RequiredCount == 1);
    CHECK(events[0].Pair.Sensor == sensor);
    CHECK(events[0].Pair.Other == other);
    CHECK(events[0].Pair.SensorBinding == SENSOR_BINDING);
    CHECK(events[0].Pair.OtherBinding == PLAYER_BINDING);
    CHECK(events[0].Kind == kind);
    CHECK(events[0].ExitReason == reason);
}
} // namespace

TEST_CASE("Sensor occupancy reports tick-end events and survives rollback", "[rigid][sensors]")
{
    WorldFixture fixture({ .GravityWorld = {}, .MaxSensorPairs = 2, .ShouldEmitSensorStay = true });
    RigidWorld& world = fixture.World;
    const BodyHandle trigger = CreateSphere(fixture, MotionType::Static, {0, 0, 0}, SENSOR_BINDING, true);
    const BodyHandle player = CreateSphere(fixture, MotionType::Kinematic, {3, 0, 0}, PLAYER_BINDING);
    const collision::ColliderHandle sensor = GetCollider(world, trigger);
    const collision::ColliderHandle other = GetCollider(world, player);

    fixture.StepTicks(1);
    SensorReadResult result;
    REQUIRE(world.GetSensorEvents({}, result) == Status::Success);
    CHECK(result.RequiredCount == 0);

    MoveSphere(world, player, 0.25);
    fixture.StepTicks(1);
    CheckEvent(world, sensor, other, 1, SensorEventKind::Begin);
    REQUIRE(world.GetSensorEvents({}, result) == Status::CapacityExceeded);
    CHECK(result.RequiredCount == 1);
    REQUIRE(world.GetSensorOverlaps(sensor, {}, result) == Status::CapacityExceeded);
    CHECK(result.RequiredCount == 1);
    SensorOverlap overlap;
    REQUIRE(world.GetSensorOverlaps(sensor, {&overlap, 1}, result) == Status::Success);
    CHECK(overlap.Other == other);

    fixture.StepTicks(1);
    CheckEvent(world, sensor, other, 2, SensorEventKind::Stay);
    RigidWorldCheckpoint checkpoint;
    REQUIRE(checkpoint.TryReserve(world) == Status::Success);
    REQUIRE(checkpoint.TryCapture(world) == Status::Success);
    MoveSphere(world, player, 3);
    fixture.StepTicks(1);
    CheckEvent(world, sensor, other, 3, SensorEventKind::End, SensorExitReason::Separation);
    const uint64 separatedHash = world.ComputeStateHash();
    REQUIRE(checkpoint.TryRestore(world) == Status::Success);
    CheckEvent(world, sensor, other, 2, SensorEventKind::Stay);
    MoveSphere(world, player, 3);
    fixture.StepTicks(1);
    CHECK(world.ComputeStateHash() == separatedHash);

    MoveSphere(world, player, 0.25);
    fixture.StepTicks(1);
    REQUIRE(world.TrySetColliderFilter(other, { .CollisionMask = 0 }) == Status::Success);
    fixture.StepTicks(1);
    CheckEvent(world, sensor, other, 5, SensorEventKind::End, SensorExitReason::Filtered);
    REQUIRE(world.TrySetColliderFilter(other, {}) == Status::Success);
    fixture.StepTicks(1);
    CheckEvent(world, sensor, other, 6, SensorEventKind::Begin);
    REQUIRE(world.TrySetColliderEnabled(other, false) == Status::Success);
    fixture.StepTicks(1);
    CheckEvent(world, sensor, other, 7, SensorEventKind::End, SensorExitReason::Disabled);
    REQUIRE(world.TrySetColliderEnabled(other, true) == Status::Success);
    fixture.StepTicks(1);
    CheckEvent(world, sensor, other, 8, SensorEventKind::Begin);
    REQUIRE(world.TryDestroyBody(player) == Status::Success);
    fixture.StepTicks(1);
    CheckEvent(world, sensor, other, 9, SensorEventKind::End, SensorExitReason::Destroyed);
}

TEST_CASE("Sensor pair capacity faults an incomplete tick without publishing a partial event batch", "[rigid][sensors]")
{
    WorldFixture fixture({ .GravityWorld = {}, .MaxSensorPairs = 1 });
    RigidWorld& world = fixture.World;
    const BodyHandle trigger = CreateSphere(fixture, MotionType::Static, {0, 0, 0}, SENSOR_BINDING, true);
    const BodyHandle player = CreateSphere(fixture, MotionType::Static, {0.25, 0, 0}, PLAYER_BINDING);
    const BodyHandle second = CreateSphere(fixture, MotionType::Kinematic, {3, 0, 0}, 99);
    const collision::ColliderHandle sensor = GetCollider(world, trigger);
    const collision::ColliderHandle other = GetCollider(world, player);
    fixture.StepTicks(1);
    CheckEvent(world, sensor, other, 0, SensorEventKind::Begin);

    MoveSphere(world, second, -0.25);
    const StepResult failure = world.Step();
    CHECK(failure.Result == Status::Faulted);
    CHECK(failure.Phase == WorldPhase::Faulted);
    CHECK(failure.Fault == FaultReason::SensorCapacityExceeded);
    CHECK(failure.RequiredCount == 2);
    CHECK(world.GetNextTick() == 1);
    CheckEvent(world, sensor, other, 0, SensorEventKind::Begin);
    SensorOverlap overlap;
    SensorReadResult read;
    REQUIRE(world.GetSensorOverlaps(sensor, {&overlap, 1}, read) == Status::Success);
    CHECK(read.RequiredCount == 1);
    CHECK(overlap.Other == other);
}
