#include "rigid_test_support.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/physics/rigid/checkpoint.h>
#include <ludus/physics/rigid/joints.h>

using namespace ludus::physics::rigid;
using namespace ludus::physics::rigid::test;
using ludus::foundation::StaticArray;
namespace collision = ludus::physics::collision;

namespace
{
constexpr uint64 ROUTE_TICKS = 48;
constexpr uint64 ROUTE_RELEASE_TICK = 18;
constexpr uint64 ROUTE_REATTACH_TICK = 28;
constexpr float64 HANDLE_METERS_PER_TICK = 0.01;
constexpr float64 ANCHOR_ERROR_METERS = 0.035;
constexpr float64 VELOCITY_TOLERANCE = 1.0e-9;
using RouteHashes = StaticArray<uint64, ROUTE_TICKS>;

void StepSuccess(RigidWorld& inoutWorld)
{
    REQUIRE(inoutWorld.Step().Result == Status::Success);
}

JointState ReadJoint(const RigidWorld& world)
{
    JointState state;
    JointExportResult result;
    REQUIRE(world.TryExportJoints({&state, 1}, result) == Status::Success);
    REQUIRE(result.IsComplete);
    REQUIRE(result.JointCount == 1);
    return state;
}

void CheckNoJoints(const RigidWorld& world)
{
    JointExportResult result;
    REQUIRE(world.TryExportJoints({}, result) == Status::Success);
    CHECK(result.IsComplete);
    CHECK(result.JointCount == 0);
}

JointHandle QueueJoint(RigidWorld& inoutWorld, const JointDescription& description)
{
    JointHandle joint;
    REQUIRE(inoutWorld.TryEnqueueCreateJoint(
                {
                    .Key = { .TargetTick = inoutWorld.GetNextTick() },
                    .Description = description,
                },
                joint) == Status::Success);
    return joint;
}

void RecordAttachRelease(uint64 ticksPerPresentation, RouteHashes& outHashes)
{
    WorldFixture fixture({ .GravityWorld = {}, .MaxJoints = 1 });
    RigidWorld& world = fixture.World;
    const BodyHandle handle = fixture.CreateKinematic({});
    const BodyHandle follower = fixture.CreateDynamic(fixture.Sphere, {1, 0, 0});
    const JointDescription description
    {
        .Kind = JointKind::Distance,
        .FirstBody = handle,
        .SecondBody = follower,
        .DistanceMeters = 1,
    };
    JointHandle joint;
    JointHandle initial;
    math::Vector3d releasedVelocityWorld{};
    while (world.GetNextTick() < ROUTE_TICKS)
    {
        for (uint64 update = 0; update < ticksPerPresentation && world.GetNextTick() < ROUTE_TICKS; ++update)
        {
            const uint64 tick = world.GetNextTick();
            if (tick == 0 || tick == ROUTE_REATTACH_TICK)
            {
                joint = QueueJoint(world, description);
                if (tick == 0)
                {
                    initial = joint;
                    CheckNoJoints(world);
                }
                else
                {
                    CHECK(joint != initial);
                    CHECK(joint.Slot == initial.Slot);
                }
            }
            if (tick == ROUTE_RELEASE_TICK)
            {
                releasedVelocityWorld = fixture.GetState(follower).LinearVelocityWorld;
                REQUIRE(math::Length(releasedVelocityWorld) > 0.1);
                REQUIRE(world.TryEnqueueDestroyJoint(
                {
                    .Key =
                    {
                        .TargetTick = tick,
                    },
                    .Joint = joint,
                }) == Status::Success);
            }
            const float64 positionWorld = static_cast<float64>(tick + 1) * HANDLE_METERS_PER_TICK;
            REQUIRE(world.TrySetKinematicTarget(
            {
                .Key = { .TargetTick = tick, .Sequence = 1 },
                .Body = handle,
                .TargetPose = { .PositionWorld = {positionWorld, 0, 0} },
            }) == Status::Success);
            StepSuccess(world);
            outHashes[tick] = world.ComputeStateHash();
            if (tick >= ROUTE_RELEASE_TICK && tick < ROUTE_REATTACH_TICK)
            {
                CheckNoJoints(world);
                CHECK(math::Length(fixture.GetState(follower).LinearVelocityWorld - releasedVelocityWorld) <
                      VELOCITY_TOLERANCE);
                continue;
            }
            const JointState state = ReadJoint(world);
            CHECK(state.Joint == joint);
            const math::Vector3d separationWorld =
                fixture.GetState(handle).Pose.PositionWorld - fixture.GetState(follower).Pose.PositionWorld;
            CHECK(math::Abs(math::Length(separationWorld) - description.DistanceMeters) < ANCHOR_ERROR_METERS);
            CHECK(math::Abs(state.MaximumLinearErrorMeters -
                            math::Abs(math::Length(separationWorld) - description.DistanceMeters)) <
                  VELOCITY_TOLERANCE);
        }
        collision::RigidPose presentation;
        REQUIRE(world.TryGetInterpolatedPose(follower, 0.5, presentation) == Status::Success);
    }
}
} // namespace

TEST_CASE("Distance joint attachment and release are fixed tick commands", "[rigid][joints]")
{
    RouteHashes sixtyHertz{};
    RouteHashes thirtyHertz{};
    RecordAttachRelease(1, sixtyHertz);
    RecordAttachRelease(2, thirtyHertz);
    CHECK(sixtyHertz == thirtyHertz);
}

TEST_CASE("Joint reservations share queue ordering and preserve outputs at capacity", "[rigid][joints]")
{
    WorldFixture fixture({ .GravityWorld = {}, .MaxJoints = 1 });
    RigidWorld& world = fixture.World;
    const BodyHandle body = fixture.CreateDynamic(fixture.Sphere, {});
    JointDescription description
    {
        .Kind = JointKind::Distance,
        .FirstBody = body,
        .IsSecondWorld = true,
        .DistanceMeters = 1,
    };
    const JointCreateCommand command{ .Key = { .TargetTick = 1 }, .Description = description };
    JointHandle joint;
    REQUIRE(world.TryEnqueueCreateJoint(command, joint) == Status::Success);
    JointHandle sentinel = joint;
    CHECK(world.TryEnqueueCreateJoint({ .Description = description }, sentinel) == Status::CapacityExceeded);
    CHECK(sentinel == joint);
    CHECK(world.TryEnqueueDestroyJoint({ .Joint = joint }) == Status::InvalidArgument);
    CHECK(world.TrySetKinematicTarget({ .Key = command.Key, .Body = body }) == Status::InvalidArgument);
    CHECK(world.TryEnqueueImpulse({ .Key = command.Key, .Body = body }) == Status::DuplicateCommand);
    StepSuccess(world);
    CheckNoJoints(world);

    RigidWorldCheckpoint checkpoint;
    REQUIRE(checkpoint.TryReserve(world) == Status::Success);
    REQUIRE(checkpoint.TryCapture(world) == Status::Success);
    StepSuccess(world);
    const JointState singular = ReadJoint(world);
    CHECK(singular.HasSingularAxis);
    CHECK(math::IsFinite(singular.AnchorFirstWorld));
    REQUIRE(world.GetCommandResults().GetSize() == 1);
    CHECK(world.GetCommandResults()[0].Joint == joint);
    const uint64 acceptedHash = world.ComputeStateHash();
    REQUIRE(checkpoint.TryRestore(world) == Status::Success);
    StepSuccess(world);
    CHECK(world.ComputeStateHash() == acceptedHash);
    CHECK(ReadJoint(world).Joint == joint);

    REQUIRE(world.TryDestroyBody(body) == Status::Success);
    StepSuccess(world);
    CheckNoJoints(world);
    CHECK(world.TryEnqueueDestroyJoint({ .Key = { .TargetTick = world.GetNextTick() }, .Joint = joint }) ==
          Status::InvalidHandle);
}

TEST_CASE("Slider motors respect effort and publish one break before retirement", "[rigid][joints]")
{
    WorldFixture fixture({ .GravityWorld = {}, .MaxJoints = 1 });
    RigidWorld& world = fixture.World;
    const BodyHandle body = fixture.CreateDynamic(fixture.Sphere, {});
    const JointHandle joint = QueueJoint(world,
                                         {
                                             .Kind = JointKind::Slider,
                                             .FirstBody = body,
                                             .IsSecondWorld = true,
                                             .Motor = { .TargetSpeed = 2, .MaximumEffort = 100 },
                                             .BreakForceNewtons = 50,
                                         });
    StepSuccess(world);
    const JointState sample = ReadJoint(world);
    CHECK(sample.Joint == joint);
    CHECK(sample.IsMotorSaturated);
    CHECK(sample.HasBroken);
    CHECK(math::Abs(sample.PeakForceNewtons - 100) < 1.0e-8);
    const math::Vector3d velocityWorld = fixture.GetState(body).LinearVelocityWorld;
    CHECK(velocityWorld.X < 0);
    StepSuccess(world);
    CheckNoJoints(world);
    CHECK(fixture.GetState(body).LinearVelocityWorld == velocityWorld);
}

TEST_CASE("Ball and fixed joints agree on the pivot and constrain different rotations", "[rigid][joints]")
{
    constexpr float64 INITIAL_ANGULAR_SPEED = 2.0;
    constexpr float64 ANCHOR_TOLERANCE_METERS = 0.001;
    constexpr float64 FIXED_ANGLE_TOLERANCE_RADIANS = 0.001;
    constexpr float64 BALL_MINIMUM_ANGLE_RADIANS = 0.2;
    constexpr uint32 MOTION_TICKS = 20;
    for (const JointKind kind : {JointKind::Ball, JointKind::Fixed})
    {
        CAPTURE(kind);
        WorldFixture fixture({ .GravityWorld = {}, .MaxJoints = 1 });
        RigidWorld& world = fixture.World;
        const BodyHandle body = fixture.CreateDynamic(fixture.Sphere, {});
        REQUIRE(world.TrySetBodyVelocity(body, {1, 0, 0}, {0, 0, INITIAL_ANGULAR_SPEED}) == Status::Success);
        const JointHandle joint = QueueJoint(world, { .Kind = kind, .FirstBody = body, .IsSecondWorld = true });
        fixture.StepTicks(MOTION_TICKS);
        const JointState last = ReadJoint(world);
        CHECK(last.Joint == joint);
        const BodyState final = fixture.GetState(body);
        CHECK(math::Length(final.Pose.PositionWorld) < ANCHOR_TOLERANCE_METERS);
        const float64 angle = GetAngleBetween({}, final.Pose.OrientationWorld);
        if (kind == JointKind::Fixed)
        {
            CHECK(angle < FIXED_ANGLE_TOLERANCE_RADIANS);
        }
        else
        {
            CHECK(angle > BALL_MINIMUM_ANGLE_RADIANS);
        }
    }
}

TEST_CASE("Hinge half-turn swing reports singular twist and a finite fallback", "[rigid][joints]")
{
    WorldFixture fixture({ .GravityWorld = {}, .MaxJoints = 1 });
    const BodyHandle body = fixture.CreateDynamic(fixture.Sphere, {}, {0, 1, 0, 0});
    const JointHandle joint = QueueJoint(fixture.World,
                                         {
                                             .Kind = JointKind::Hinge,
                                             .FirstBody = body,
                                             .IsSecondWorld = true,
                                             .Limit = { .IsEnabled = true, .Lower = -0.5, .Upper = 0.5 },
                                             .Motor = { .TargetSpeed = 1, .MaximumEffort = 5 },
                                         });
    fixture.StepTicks(1);
    const JointState state = ReadJoint(fixture.World);
    CHECK(state.Joint == joint);
    CHECK(state.HasSingularAxis);
    CHECK(math::IsFinite(state.AnchorFirstWorld));
    CHECK(math::IsFinite(state.MaximumAngularResidualRadiansPerSecond));
    CHECK(math::IsFinite(fixture.GetState(body).AngularVelocityWorld));
}

TEST_CASE("A slider limit stops an effort-bounded drive at the admitted range", "[rigid][joints]")
{
    constexpr float64 LOWER_LIMIT_METERS = -0.25;
    constexpr float64 MAXIMUM_TRAVEL_ERROR_METERS = 0.005;
    WorldFixture fixture({ .GravityWorld = {}, .MaxJoints = 1 });
    const BodyHandle body = fixture.CreateDynamic(fixture.Sphere, {});
    const JointHandle joint = QueueJoint(fixture.World,
                                         {
                                             .Kind = JointKind::Slider,
                                             .FirstBody = body,
                                             .IsSecondWorld = true,
                                             .Limit = { .IsEnabled = true, .Lower = LOWER_LIMIT_METERS, .Upper = 0 },
                                             .Motor = { .TargetSpeed = -1, .MaximumEffort = 500 },
                                         });
    fixture.StepTicks(90);
    const JointState state = ReadJoint(fixture.World);
    CHECK(state.Joint == joint);
    CHECK(state.IsMotorSaturated);
    CHECK(math::Abs(fixture.GetState(body).Pose.PositionWorld.X + LOWER_LIMIT_METERS) < MAXIMUM_TRAVEL_ERROR_METERS);
    CHECK(math::Abs(fixture.GetState(body).LinearVelocityWorld.X) < MAXIMUM_TRAVEL_ERROR_METERS / DEFAULT_TICK_SECONDS);
}
