#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/contacts.h>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/commands.h>
#include <ludus/physics/rigid/contacts.h>
#include <ludus/physics/rigid/continuous.h>
#include <ludus/physics/rigid/joints.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/sensors.h>
#include <ludus/physics/rigid/solver.h>
#include <ludus/physics/rigid/status.h>

namespace
{
/// Solve and export contacts headlessly: a cube dropped a centimeter onto a floor comes to rest on a four-point
/// patch whose points persist from tick to tick, and the floor's net normal impulse over a tick is the cube's weight
/// times the tick.
bool ExerciseInstalledContacts() noexcept
{
    using namespace ludus::physics;
    using ludus::foundation::BorrowedView;
    using ludus::foundation::StaticArray;
    constexpr ludus::foundation::uint32 CAPACITY = 4;
    constexpr ludus::foundation::uint32 POINT_CAPACITY = 16;
    constexpr ludus::foundation::uint32 SETTLE_TICKS = 60;
    /// A 1 m cube of water.
    constexpr ludus::foundation::float64 CUBE_MASS_KILOGRAMS = 1000.0;
    constexpr ludus::foundation::float64 LOAD_TOLERANCE = 1.0e-3;
    collision::GeometryStore store;
    collision::ShapeHandle cube;
    collision::ShapeHandle floor;
    if (store.TryInitialize({ .MaxShapes = CAPACITY }) != collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeBoxShape({0.5, 0.5, 0.5}), cube) != collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeBoxShape({4.0, 0.5, 4.0}), floor) != collision::Status::Success)
    {
        return false;
    }
    rigid::RigidWorld world;
    if (world.TryInitialize(store,
                            {
                                .MaxBodies = CAPACITY,
                                .MaxColliders = CAPACITY,
                                .MaxPendingCommands = CAPACITY,
                                .MaxContactPairs = CAPACITY,
                                .MaxContactPoints = POINT_CAPACITY,
                                .MaxSolverRows = POINT_CAPACITY * rigid::CONTACT_POINT_ROW_COUNT,
                                .MaxIslands = CAPACITY,
                                .MaxJoints = 1,
                            }) != rigid::Status::Success)
    {
        return false;
    }
    const rigid::BodyColliderDescription floorCollider{ .Shape = floor };
    const rigid::BodyColliderDescription cubeCollider{ .Shape = cube };
    rigid::BodyHandle floorBody;
    rigid::BodyHandle cubeBody;
    if (world.TryCreateBody(
            {
                .Motion = rigid::MotionType::Static,
                .Pose = { .PositionWorld = {0.0, -0.5, 0.0} },
                .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&floorCollider, 1),
            },
            floorBody) != rigid::Status::Success ||
        world.TryCreateBody(
            {
                .Pose = { .PositionWorld = {0.0, 0.51, 0.0} },
                .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&cubeCollider, 1),
            },
            cubeBody) != rigid::Status::Success)
    {
        return false;
    }
    for (ludus::foundation::uint32 tick = 0; tick < SETTLE_TICKS; ++tick)
    {
        if (world.Step().Result != rigid::Status::Success)
        {
            return false;
        }
    }
    StaticArray<rigid::ContactPointState, POINT_CAPACITY> points{};
    rigid::ContactExportResult exported;
    if (world.TryExportContacts(BorrowedView<rigid::ContactPointState>(points.GetData(), points.GetSize()), exported) !=
        rigid::Status::Success)
    {
        return false;
    }
    bool isEveryPointResting =
        exported.IsComplete == true && exported.PointCount == collision::MAX_CONTACT_PATCH_POINTS;
    ludus::foundation::float64 normalImpulse = 0.0;
    for (ludus::foundation::usize index = 0; index < exported.WrittenCount; ++index)
    {
        // The soft contact rests a fraction of a millimeter deep.
        isEveryPointResting = isEveryPointResting == true && points[index].SeparationMeters < 0.0 &&
                              points[index].SeparationMeters > -0.001 && points[index].PersistedTickCount > 0;
        normalImpulse += points[index].NormalImpulse;
    }
    const ludus::foundation::float64 weightImpulse =
        CUBE_MASS_KILOGRAMS * rigid::STANDARD_GRAVITY_METERS_PER_SECOND_SQUARED * exported.TickSeconds;
    const ludus::foundation::float64 loadError =
        normalImpulse > weightImpulse ? normalImpulse - weightImpulse : weightImpulse - normalImpulse;
    const rigid::ContactDiagnostics& diagnostics = world.GetContactDiagnostics();
    const bool isLoadCorrect = loadError < LOAD_TOLERANCE * weightImpulse;
    if (isEveryPointResting == false || isLoadCorrect == false || diagnostics.PairCount != 1 ||
        diagnostics.PersistedPointCount != collision::MAX_CONTACT_PATCH_POINTS || diagnostics.NewPointCount != 0 ||
        world.GetSolverDiagnostics().IslandCount != 1)
    {
        return false;
    }

    // Attach the resting cube to the floor at the center of its bottom face.
    rigid::JointHandle joint;
    return world.TryEnqueueCreateJoint(
               {
                   .Key = { .TargetTick = world.GetNextTick() },
                   .Description =
                   {
                       .Kind = rigid::JointKind::Ball,
                       .FirstBody = cubeBody,
                       .SecondBody = floorBody,
                       .FirstFrame = { .PositionBody = {0, -0.5, 0} },
                       .SecondFrame = { .PositionBody = {0, 0.5, 0} },
                       .ShouldCollideConnected = false,
                   },
               },
               joint) == rigid::Status::Success &&
           world.Step().Result == rigid::Status::Success && diagnostics.JointSuppressedPairCount == 1 &&
           diagnostics.TestedPairCount == 0 && diagnostics.PointCount == 0 &&
           diagnostics.GetRetiredPointCount(rigid::ContactRetirement::Separated) == collision::MAX_CONTACT_PATCH_POINTS;
}

/// Sweep a fast ball against a thin static wall headlessly: discrete collision would carry it through in one tick;
/// the continuous sweep stops it before the wall and exports the hit.
bool ExerciseInstalledContinuous() noexcept
{
    using namespace ludus::physics;
    using ludus::foundation::BorrowedView;
    constexpr ludus::foundation::uint32 CAPACITY = 4;
    constexpr ludus::foundation::float64 BALL_RADIUS = 0.1;
    constexpr ludus::foundation::float64 WALL_HALF_THICKNESS = 0.01;
    constexpr ludus::foundation::float64 WALL_X = 1.0;
    collision::GeometryStore store;
    collision::ShapeHandle ball;
    collision::ShapeHandle wall;
    if (store.TryInitialize({ .MaxShapes = CAPACITY }) != collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeSphereShape(BALL_RADIUS), ball) != collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeBoxShape({WALL_HALF_THICKNESS, 2.0, 2.0}), wall) !=
            collision::Status::Success)
    {
        return false;
    }
    rigid::RigidWorld world;
    if (world.TryInitialize(store,
                            {
                                .MaxBodies = CAPACITY,
                                .MaxColliders = CAPACITY,
                                .MaxPendingCommands = CAPACITY,
                                .GravityWorld = {},
                                .MaxContinuousBodies = 1,
                            }) != rigid::Status::Success)
    {
        return false;
    }
    const rigid::BodyColliderDescription wallCollider{ .Shape = wall };
    const rigid::BodyColliderDescription ballCollider{ .Shape = ball };
    rigid::BodyHandle wallBody;
    rigid::BodyHandle ballBody;
    if (world.TryCreateBody(
            {
                .Motion = rigid::MotionType::Static,
                .Pose = { .PositionWorld = {WALL_X, 0.0, 0.0} },
                .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&wallCollider, 1),
            },
            wallBody) != rigid::Status::Success ||
        world.TryCreateBody(
            {
                .LinearVelocityWorld = {80.0, 0.0, 0.0},
                .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&ballCollider, 1),
                .Continuous = rigid::ContinuousMode::AgainstStatic,
            },
            ballBody) != rigid::Status::Success ||
        world.Step().Result != rigid::Status::Success)
    {
        return false;
    }
    rigid::SweepState sweep;
    rigid::SweepExportResult exported;
    rigid::BodyState state;
    if (world.TryExportSweeps(BorrowedView<rigid::SweepState>(&sweep, 1), exported) != rigid::Status::Success ||
        world.TryGetBodyState(ballBody, state) != rigid::Status::Success)
    {
        return false;
    }
    return exported.IsComplete == true && exported.SweepCount == 1 && sweep.Body == ballBody &&
           sweep.Outcome == rigid::SweepOutcome::Hit && sweep.TickFraction < 1.0 &&
           state.Pose.PositionWorld.X < WALL_X - WALL_HALF_THICKNESS - BALL_RADIUS &&
           world.GetContinuousDiagnostics().HitCount == 1;
}
constexpr ludus::foundation::usize SENSOR_ROUTE_TICKS = 3;

/// Replay a sensor crossing while contact export is off, complete or undersized.
bool TryRecordSensorRoute(
    ludus::foundation::usize contactCapacity,
    ludus::foundation::StaticArray<ludus::foundation::uint64, SENSOR_ROUTE_TICKS>& outHashes) noexcept
{
    using namespace ludus::physics;
    using ludus::foundation::float64;
    using ludus::foundation::StaticArray;
    using ludus::foundation::uint32;
    using ludus::foundation::usize;
    constexpr uint32 CAPACITY = 8;
    constexpr uint32 CONTACT_POINTS = 16;
    constexpr float64 START_WORLD = 3;
    constexpr float64 CONTACT_WORLD = 10;
    constexpr float64 OPPOSING_CONTACT_WORLD = 10.75;
    constexpr float64 OVERLAP_WORLD = 0.25;

    collision::GeometryStore store;
    collision::ShapeHandle sphere;
    collision::ShapeHandle box;
    rigid::RigidWorld world;
    if (store.TryInitialize({ .MaxShapes = CAPACITY }) != collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeSphereShape(0.5), sphere) != collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeBoxShape({0.5, 0.5, 0.5}), box) != collision::Status::Success)
    {
        return false;
    }
    const rigid::RigidWorldSettings settings
    {
        .MaxBodies = CAPACITY,
        .MaxColliders = CAPACITY,
        .MaxPendingCommands = CAPACITY,
        .GravityWorld = {},
        .MaxContactPairs = CAPACITY,
        .MaxContactPoints = CONTACT_POINTS,
        .Solver = { .Response = rigid::ContactResponse::DetectOnly },
        .MaxSensorPairs = 1,
    };
    if (world.TryInitialize(store, settings) != rigid::Status::Success)
    {
        return false;
    }
    const rigid::BodyColliderDescription trigger
    {
        .Shape = sphere,
        .Participation = { .IsSolid = false, .IsSensor = true, .IsQueryable = false },
    };
    const rigid::BodyColliderDescription solid{ .Shape = sphere };
    const rigid::BodyColliderDescription contactBox{ .Shape = box };
    rigid::BodyHandle triggerBody;
    rigid::BodyHandle mover;
    rigid::BodyHandle contactBody;
    rigid::BodyHandle support;
    if (world.TryCreateBody({ .Motion = rigid::MotionType::Static, .Colliders = {&trigger, 1} }, triggerBody) !=
            rigid::Status::Success ||
        world.TryCreateBody(
            {
                .Motion = rigid::MotionType::Kinematic,
                .Pose = { .PositionWorld = {START_WORLD, 0, 0} },
                .Colliders = {&solid, 1},
            },
            mover) != rigid::Status::Success ||
        world.TryCreateBody(
            {
                .Pose =
                {
                    .PositionWorld = {CONTACT_WORLD, 0, 0},
                },
                .Colliders = {&contactBox, 1},
            },
            contactBody) != rigid::Status::Success ||
        world.TryCreateBody(
            {
                .Motion = rigid::MotionType::Static,
                .Pose = { .PositionWorld = {OPPOSING_CONTACT_WORLD, 0, 0} },
                .Colliders = {&contactBox, 1},
            },
            support) != rigid::Status::Success)
    {
        return false;
    }
    collision::ColliderHandle sensor;
    collision::ColliderHandle target;
    usize colliderCount = 0;
    if (world.TryGetBodyColliders(triggerBody, {&sensor, 1}, colliderCount) != rigid::Status::Success ||
        colliderCount != 1 || world.TryGetBodyColliders(mover, {&target, 1}, colliderCount) != rigid::Status::Success ||
        colliderCount != 1)
    {
        return false;
    }
    for (usize tick = 0; tick < SENSOR_ROUTE_TICKS; ++tick)
    {
        if (tick > 0)
        {
            const rigid::KinematicTargetCommand command
            {
                .Key = { .TargetTick = tick },
                .Body = mover,
                .TargetPose = { .PositionWorld = {tick == 1 ? OVERLAP_WORLD : START_WORLD, 0, 0} },
            };
            if (world.TrySetKinematicTarget(command) != rigid::Status::Success)
            {
                return false;
            }
        }
        if (world.Step().Result != rigid::Status::Success)
        {
            return false;
        }
        rigid::SensorEvent event;
        rigid::SensorReadResult events;
        if (world.GetSensorEvents({&event, 1}, events) != rigid::Status::Success || events.Tick != tick ||
            events.RequiredCount != (tick == 0 ? 0 : 1))
        {
            return false;
        }
        if (tick > 0 && (event.Pair.Sensor != sensor || event.Pair.Other != target ||
                         event.Kind != (tick == 1 ? rigid::SensorEventKind::Begin : rigid::SensorEventKind::End)))
        {
            return false;
        }
        rigid::SensorOverlap overlap;
        rigid::SensorReadResult occupancy;
        if (world.GetSensorOverlaps(sensor, {&overlap, 1}, occupancy) != rigid::Status::Success ||
            occupancy.RequiredCount != (tick == 1 ? 1 : 0) || (tick == 1 && overlap.Other != target))
        {
            return false;
        }
        if (contactCapacity <= CONTACT_POINTS)
        {
            StaticArray<rigid::ContactPointState, CONTACT_POINTS> points{};
            rigid::ContactExportResult detail;
            if (world.TryExportContacts({points.GetData(), contactCapacity}, detail) != rigid::Status::Success ||
                detail.PointCount <= 1 || detail.IsComplete != (contactCapacity >= detail.PointCount) ||
                detail.WrittenCount != (contactCapacity < detail.PointCount ? contactCapacity : detail.PointCount))
            {
                return false;
            }
        }
        outHashes[tick] = world.ComputeStateHash();
    }
    // Admit exactly one pair, then cross the required capacity without replacing the accepted snapshot.
    rigid::BodyHandle secondMover;
    if (world.TryCreateBody(
            {
                .Motion = rigid::MotionType::Kinematic,
                .Pose = { .PositionWorld = {-OVERLAP_WORLD, 0, 0} },
                .Colliders = {&solid, 1},
            },
            secondMover) != rigid::Status::Success ||
        world.Step().Result != rigid::Status::Success)
    {
        return false;
    }
    collision::ColliderHandle secondTarget;
    if (world.TryGetBodyColliders(secondMover, {&secondTarget, 1}, colliderCount) != rigid::Status::Success ||
        colliderCount != 1)
    {
        return false;
    }
    const ludus::foundation::uint64 overflowTick = world.GetNextTick();
    if (world.TrySetKinematicTarget(
    {
        .Key = { .TargetTick = overflowTick },
        .Body = mover,
        .TargetPose = { .PositionWorld = {OVERLAP_WORLD, 0, 0} },
    }) != rigid::Status::Success)
    {
        return false;
    }
    const rigid::StepResult failed = world.Step();
    rigid::SensorEvent retained;
    rigid::SensorOverlap overlap;
    rigid::SensorReadResult events;
    rigid::SensorReadResult occupancy;
    return failed.Result == rigid::Status::Faulted && failed.Fault == rigid::FaultReason::SensorCapacityExceeded &&
           failed.RequiredCount == 2 && world.GetNextTick() == overflowTick &&
           world.GetSensorEvents({&retained, 1}, events) == rigid::Status::Success && events.Tick == overflowTick - 1 &&
           events.RequiredCount == 1 && retained.Kind == rigid::SensorEventKind::Begin &&
           retained.Pair.Other == secondTarget &&
           world.GetSensorOverlaps(sensor, {&overlap, 1}, occupancy) == rigid::Status::Success &&
           occupancy.Tick == overflowTick - 1 && occupancy.RequiredCount == 1 && overlap.Other == secondTarget;
}

bool ExerciseInstalledSensors() noexcept
{
    using ludus::foundation::StaticArray;
    using ludus::foundation::uint64;
    constexpr ludus::foundation::usize COMPLETE_CONTACT_CAPACITY = 16;
    constexpr ludus::foundation::usize CONTACT_EXPORT_OFF = COMPLETE_CONTACT_CAPACITY + 1;
    StaticArray<uint64, SENSOR_ROUTE_TICKS> noDetail{};
    StaticArray<uint64, SENSOR_ROUTE_TICKS> fullDetail{};
    StaticArray<uint64, SENSOR_ROUTE_TICKS> truncatedDetail{};
    return TryRecordSensorRoute(CONTACT_EXPORT_OFF, noDetail) == true &&
           TryRecordSensorRoute(COMPLETE_CONTACT_CAPACITY, fullDetail) == true &&
           TryRecordSensorRoute(1, truncatedDetail) == true && noDetail == fullDetail && fullDetail == truncatedDetail;
}
} // namespace

/// Step a rigid world headlessly: a falling sphere and an impulse, exported as plain values every tick, a resting
/// cube's contacts, and a continuous sweep against a thin wall.
bool ExerciseInstalledRigid() noexcept
{
    using namespace ludus::physics;
    using ludus::foundation::BorrowedView;
    constexpr ludus::foundation::uint32 CAPACITY = 4;
    constexpr ludus::foundation::uint32 TICK_COUNT = 60;
    collision::GeometryStore store;
    collision::ShapeHandle sphere;
    if (store.TryInitialize({ .MaxShapes = CAPACITY }) != collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeSphereShape(0.5), sphere) != collision::Status::Success)
    {
        return false;
    }
    rigid::RigidWorld world;
    if (world.TryInitialize(store,
                            {
                                .MaxBodies = CAPACITY,
                                .MaxColliders = CAPACITY,
                                .MaxPendingCommands = CAPACITY,
                            }) != rigid::Status::Success)
    {
        return false;
    }
    const rigid::BodyColliderDescription collider{ .Shape = sphere };
    rigid::BodyHandle body;
    if (world.TryCreateBody(
            {
                .Pose = { .PositionWorld = {0.0, 10.0, 0.0} },
                .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&collider, 1),
            },
            body) != rigid::Status::Success ||
        world.TryEnqueueImpulse(
        {
            .Key =
            {
                .TargetTick = 0,
            },
            .Body = body,
            .LinearImpulseInFrame = {10.0, 0.0, 0.0},
        }) != rigid::Status::Success)
    {
        return false;
    }
    rigid::BodyState state;
    for (ludus::foundation::uint32 tick = 0; tick < TICK_COUNT; ++tick)
    {
        rigid::BodyExportResult exported;
        if (world.Step().Result != rigid::Status::Success ||
            world.TryExportBodyStates(BorrowedView<rigid::BodyState>(&state, 1), exported) != rigid::Status::Success ||
            exported.IsComplete == false)
        {
            return false;
        }
    }
    // One second of free fall from 10 m, with a sideways push.
    return state.Body == body && state.Pose.PositionWorld.Y < 5.2 && state.Pose.PositionWorld.Y > 5.0 &&
           state.LinearVelocityWorld.X > 0.0 && world.GetNextTick() == TICK_COUNT &&
           ExerciseInstalledContacts() == true && ExerciseInstalledContinuous() == true &&
           ExerciseInstalledSensors() == true;
}
