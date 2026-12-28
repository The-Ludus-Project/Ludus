// Allocation injection for every RigidWorld creation path and checkpoint reservation, and proof that body
// creation, commands, an active tick, state export, checkpoint capture and restore, and state hashing never
// allocate. This executable replaces the global allocation functions, which
// FoundationMemory's container domain reaches through the aligned nothrow operator new; sanitizer builds use the
// ordinary suite because sanitizer runtimes replace the same functions.

#include "../src/internal/rigid_world_solver.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/checkpoint.h>
#include <ludus/physics/rigid/commands.h>
#include <ludus/physics/rigid/contacts.h>
#include <ludus/physics/rigid/continuous.h>
#include <ludus/physics/rigid/joints.h>
#include <ludus/physics/rigid/mass_properties.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/status.h>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdlib>
#include <new>

namespace
{
using ludus::foundation::int64;

struct AllocationCounters final
{
    int64 Allocations = 0;
    int64 Frees = 0;
};
AllocationCounters gCounters;
bool isTrackingAllocations = false;
int64 gFailAfter = -1;

void* AllocateAligned(std::size_t bytes, std::size_t alignment) noexcept
{
    if (isTrackingAllocations == true)
    {
        ++gCounters.Allocations;
    }
    if (gFailAfter == 0)
    {
        return nullptr;
    }
    if (gFailAfter > 0)
    {
        --gFailAfter;
    }
    if (alignment < alignof(std::max_align_t))
    {
        alignment = alignof(std::max_align_t);
    }
    std::size_t rounded = (bytes + alignment - 1) & ~(alignment - 1);
    if (rounded == 0)
    {
        rounded = alignment;
    }
    return std::aligned_alloc(alignment, rounded);
}

void FreeAligned(void* pointerOrNull) noexcept
{
    if (pointerOrNull != nullptr && isTrackingAllocations == true)
    {
        ++gCounters.Frees;
    }
    std::free(pointerOrNull);
}
} // namespace

// libc++ names the replaceable allocation functions' parameters with reserved
// identifiers (`__sz`), so these replacements cannot match its declarations.
// NOLINTBEGIN(readability-inconsistent-declaration-parameter-name)
void* operator new(std::size_t bytes)
{
    void* pointerOrNull = AllocateAligned(bytes, alignof(std::max_align_t));
    if (pointerOrNull == nullptr)
    {
        throw std::bad_alloc{};
    }
    return pointerOrNull;
}
void* operator new(std::size_t bytes, std::align_val_t alignment)
{
    void* pointerOrNull = AllocateAligned(bytes, static_cast<std::size_t>(alignment));
    if (pointerOrNull == nullptr)
    {
        throw std::bad_alloc{};
    }
    return pointerOrNull;
}
void* operator new(std::size_t bytes, const std::nothrow_t&) noexcept
{
    return AllocateAligned(bytes, alignof(std::max_align_t));
}
void* operator new(std::size_t bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    return AllocateAligned(bytes, static_cast<std::size_t>(alignment));
}
void operator delete(void* pointerOrNull) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, std::size_t) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, std::align_val_t) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, std::size_t, std::align_val_t) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, const std::nothrow_t&) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, std::align_val_t, const std::nothrow_t&) noexcept
{
    FreeAligned(pointerOrNull);
}
// NOLINTEND(readability-inconsistent-declaration-parameter-name)

using namespace ludus::physics::rigid;
namespace collision = ludus::physics::collision;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;
using ludus::foundation::math::Vector3;
using ludus::foundation::math::Vector3d;

namespace
{
constexpr uint32 CAPACITY = 8;
constexpr uint32 CONTACT_POINT_CAPACITY = 64;

collision::ConvexHull MakeTetrahedronHull()
{
    const StaticArray<Vector3, 4> points{Vector3{0.0f, 0.0f, 0.0f},
                                         Vector3{1.0f, 0.0f, 0.0f},
                                         Vector3{0.0f, 1.0f, 0.0f},
                                         Vector3{0.0f, 0.0f, 1.0f}};
    collision::ConvexHull hull;
    REQUIRE(collision::ConvexHull::TryCook({ .PointsShape = BorrowedView<const Vector3>(points.GetData(), 4) }, hull)
                .Result == collision::Status::Success);
    return hull;
}
} // namespace

TEST_CASE("Rigid world initialization fails every allocation without installing state", "[rigid][alloc]")
{
    collision::GeometryStore store;
    REQUIRE(store.TryInitialize({ .MaxShapes = CAPACITY }) == collision::Status::Success);
    const RigidWorldSettings settings
    {
        .MaxBodies = CAPACITY,
        .MaxColliders = CAPACITY,
        .MaxPendingCommands = CAPACITY,
        .MaxContactPairs = CAPACITY,
        .MaxContactPoints = CAPACITY,
        .MaxSolverRows = CAPACITY * CONTACT_POINT_ROW_COUNT,
        .MaxIslands = CAPACITY,
        .MaxSurfaceMaterials = CAPACITY,
        .MaxMaterialPairOverrides = CAPACITY,
        .MaxContinuousBodies = CAPACITY,
        .MaxJoints = CAPACITY,
    };
    RigidWorld world;
    int64 failedAllocation = 0;
    for (;; ++failedAllocation)
    {
        gFailAfter = failedAllocation;
        const Status status = world.TryInitialize(store, settings);
        gFailAfter = -1;
        if (status == Status::Success)
        {
            break;
        }
        REQUIRE(status == Status::AllocationFailure);
        REQUIRE(world.IsInitialized() == false);
        REQUIRE(world.GetCollisionWorld().IsInitialized() == false);
    }
    // Five body and command tables, two generations of three contact tables, the candidate scratch, four solver
    // tables, two material tables, three continuous tables, joint tables and the collision world's four.
    CHECK(failedAllocation >= 21);
    CHECK(world.GetPhase() == WorldPhase::Idle);
}

TEST_CASE("Failed contact growth keeps the admitted sizes and leaves the world usable", "[rigid][alloc]")
{
    collision::GeometryStore store;
    REQUIRE(store.TryInitialize({ .MaxShapes = CAPACITY }) == collision::Status::Success);
    constexpr ContactCapacity GROWTH
    {
        .Pairs = CAPACITY,
        .Points = CONTACT_POINT_CAPACITY,
        .Rows = static_cast<usize>(CONTACT_POINT_CAPACITY) * CONTACT_POINT_ROW_COUNT,
        .Islands = CAPACITY,
    };
    for (int64 failure = 0;; ++failure)
    {
        RigidWorld world;
        REQUIRE(world.TryGrowContactCapacity(GROWTH) == Status::InvalidPhase);
        REQUIRE(world.TryInitialize(store,
                                    {
                                        .MaxBodies = CAPACITY,
                                        .MaxColliders = CAPACITY,
                                        .MaxPendingCommands = CAPACITY,
                                        .MaxContactPairs = 1,
                                        .MaxContactPoints = 1,
                                        .MaxSolverRows = CONTACT_POINT_ROW_COUNT,
                                        .MaxIslands = 1,
                                    }) == Status::Success);
        gFailAfter = failure;
        const Status result = world.TryGrowContactCapacity(GROWTH);
        gFailAfter = -1;
        if (result == Status::Success)
        {
            CHECK(failure > 0);
            break;
        }
        REQUIRE(result == Status::AllocationFailure);
        CHECK(world.GetSettings().MaxContactPairs == 1);
        CHECK(world.GetSettings().MaxContactPoints == 1);
        CHECK(world.GetSettings().MaxSolverRows == CONTACT_POINT_ROW_COUNT);
        CHECK(world.GetSettings().MaxIslands == 1);
        REQUIRE(world.Step().Result == Status::Success);
        REQUIRE(world.TryGrowContactCapacity(GROWTH) == Status::Success);
        REQUIRE(world.Step().Result == Status::Success);
    }
}

TEST_CASE("Bodies, commands, active ticks and export allocate nothing", "[rigid][alloc]")
{
    collision::GeometryStore store;
    REQUIRE(store.TryInitialize({ .MaxShapes = CAPACITY }) == collision::Status::Success);
    collision::ConvexHull hull = MakeTetrahedronHull();
    collision::ShapeHandle box;
    collision::ShapeHandle hullShape;
    REQUIRE(store.TryAddPrimitive(collision::MakeBoxShape({0.5, 1.0, 1.5}), box) == collision::Status::Success);
    REQUIRE(store.TryAddConvexHull(ludus::foundation::Move(hull), hullShape) == collision::Status::Success);
    RigidWorld world;
    REQUIRE(world.TryInitialize(store,
                                {
                                    .MaxBodies = CAPACITY,
                                    .MaxColliders = CAPACITY,
                                    .MaxPendingCommands = CAPACITY,
                                    .MaxContactPairs = CAPACITY,
                                    .MaxContactPoints = CONTACT_POINT_CAPACITY,
                                    .MaxSolverRows = CONTACT_POINT_CAPACITY * CONTACT_POINT_ROW_COUNT,
                                    .MaxIslands = CAPACITY,
                                    .MaxSurfaceMaterials = CAPACITY,
                                    .MaxMaterialPairOverrides = CAPACITY,
                                    .MaxContinuousBodies = CAPACITY,
                                }) == Status::Success);
    // The private solver trace records into caller storage; attaching it must not allocate either.
    StaticArray<internal::SolverTraceManifold, CONTACT_POINT_CAPACITY> traceManifolds{};
    StaticArray<internal::SolverTraceIsland, CAPACITY> traceIslands{};
    StaticArray<internal::SolverTraceRow, static_cast<usize>(CONTACT_POINT_CAPACITY) * CONTACT_POINT_ROW_COUNT>
        traceRows{};
    internal::SolverTrace trace
    {
        .ManifoldBuffer =
            BorrowedView<internal::SolverTraceManifold>(traceManifolds.GetData(), traceManifolds.GetSize()),
        .IslandBuffer = BorrowedView<internal::SolverTraceIsland>(traceIslands.GetData(), traceIslands.GetSize()),
        .RowBuffer = BorrowedView<internal::SolverTraceRow>(traceRows.GetData(), traceRows.GetSize()),
    };
    RigidWorldSolver::SetTrace(world, &trace);
    const StaticArray<BodyColliderDescription, 2> colliders{
        BodyColliderDescription{ .Shape = box, .Material = 1 },
        BodyColliderDescription{ .Shape = hullShape, .Pose = { .PositionBody = {1.0, 0.0, 0.0} }, .Material = 2 },
    };
    StaticArray<BodyState, CAPACITY> states{};
    StaticArray<SweepState, CAPACITY> sweeps{};
    StaticArray<ContactPointState, CONTACT_POINT_CAPACITY> contactPoints{};
    usize contactPointTotal = 0;

    gCounters = {};
    isTrackingAllocations = true;
    const Status material = world.TrySetSurfaceMaterial(1, { .Friction = 0.4, .Restitution = 0.5 });
    const Status pairOverride = world.TrySetMaterialPairOverride(2, 1, { .Friction = 0.1 });
    BodyHandle dynamic;
    const Status createdDynamic = world.TryCreateBody(
        {
            .AngularVelocityWorld = {0.1, 5.0, 0.1},
            .Colliders = BorrowedView<const BodyColliderDescription>(colliders.GetData(), 2),
        },
        dynamic);
    // A fast continuous box swept against a static box: candidates, separation and the stop run in the region.
    BodyHandle wall;
    const Status createdWall = world.TryCreateBody(
        {
            .Motion = MotionType::Static,
            .Pose = { .PositionWorld = {0.0, -20.0, 0.0} },
            .Colliders = BorrowedView<const BodyColliderDescription>(colliders.GetData(), 1),
        },
        wall);
    BodyHandle bullet;
    const Status createdBullet = world.TryCreateBody(
        {
            .Pose = { .PositionWorld = {0.0, -12.0, 0.0} },
            .LinearVelocityWorld = {0.0, -300.0, 0.0},
            .Colliders = BorrowedView<const BodyColliderDescription>(colliders.GetData(), 1),
            .Continuous = ContinuousMode::AgainstStatic,
        },
        bullet);
    BodyHandle kinematic;
    const Status createdKinematic = world.TryCreateBody(
        {
            .Motion = MotionType::Kinematic,
            .Colliders = BorrowedView<const BodyColliderDescription>(colliders.GetData(), 1),
        },
        kinematic);
    bool isEveryStepSuccessful = true;
    for (uint32 tick = 0; tick < CAPACITY; ++tick)
    {
        const Status force =
            world.TryEnqueueForce({ .Key = { .TargetTick = tick }, .Body = dynamic, .ForceInFrame = {1.0, 0.0, 0.0} });
        const Status impulse = world.TryEnqueueImpulse(
        {
            .Key = { .TargetTick = tick, .Sequence = 1 },
            .Body = dynamic,
            .LinearImpulseInFrame = {0.0, 1.0, 0.0},
            .HasApplicationPoint = true,
            .ApplicationPointInFrame = {0.0, 0.0, 1.0},
        });
        const Status target = world.TrySetKinematicTarget(
        {
            .Key = { .TargetTick = tick, .Sequence = 2 },
            .Body = kinematic,
            .TargetPose = { .PositionWorld = {0.0, 0.1 * tick, 0.0} },
        });
        const StepResult step = world.Step();
        BodyExportResult exported;
        const Status exportStatus =
            world.TryExportBodyStates(BorrowedView<BodyState>(states.GetData(), CAPACITY), exported);
        // The kinematic box starts inside the dynamic body's box and hull, so the closed-form and the general
        // contact paths, cache matching and the contact export all run inside the tracked region.
        ContactExportResult contacts;
        const Status contactStatus =
            world.TryExportContacts(BorrowedView<ContactPointState>(contactPoints.GetData(), CONTACT_POINT_CAPACITY),
                                    contacts);
        contactPointTotal += contacts.PointCount;
        SweepExportResult swept;
        const Status sweepStatus = world.TryExportSweeps(BorrowedView<SweepState>(sweeps.GetData(), CAPACITY), swept);
        isEveryStepSuccessful =
            isEveryStepSuccessful == true && sweepStatus == Status::Success && swept.IsComplete == true;
        isEveryStepSuccessful =
            isEveryStepSuccessful == true && force == Status::Success && impulse == Status::Success &&
            target == Status::Success && step.Result == Status::Success && exportStatus == Status::Success &&
            exported.IsComplete == true && contactStatus == Status::Success && contacts.IsComplete == true;
    }
    const Status teleported = world.TryTeleportBody(dynamic, { .PositionWorld = {0.0, 5.0, 0.0} });
    const Status destroyed = world.TryDestroyBody(kinematic);
    isTrackingAllocations = false;

    RigidWorldSolver::SetTrace(world, nullptr);
    REQUIRE(createdWall == Status::Success);
    REQUIRE(createdBullet == Status::Success);
    CHECK(world.GetContinuousDiagnostics().HasSwept == true);
    REQUIRE(createdDynamic == Status::Success);
    REQUIRE(createdKinematic == Status::Success);
    CHECK(material == Status::Success);
    CHECK(pairOverride == Status::Success);
    CHECK(world.GetSolverDiagnostics().HasSolved == true);
    CHECK(trace.ManifoldCount > 0);
    CHECK(isEveryStepSuccessful == true);
    CHECK(contactPointTotal > 0);
    CHECK(teleported == Status::Success);
    CHECK(destroyed == Status::Success);
    CHECK(gCounters.Allocations == 0);
    CHECK(gCounters.Frees == 0);
}

TEST_CASE("Checkpoint reservation fails every allocation; capture, restore and hashing allocate nothing",
          "[rigid][alloc][checkpoint]")
{
    collision::GeometryStore store;
    REQUIRE(store.TryInitialize({ .MaxShapes = CAPACITY }) == collision::Status::Success);
    collision::ShapeHandle box;
    collision::ShapeHandle floor;
    REQUIRE(store.TryAddPrimitive(collision::MakeBoxShape({0.5, 0.5, 0.5}), box) == collision::Status::Success);
    REQUIRE(store.TryAddPrimitive(collision::MakeBoxShape({20.0, 0.5, 20.0}), floor) == collision::Status::Success);
    RigidWorld world;
    REQUIRE(world.TryInitialize(store,
                                {
                                    .MaxBodies = CAPACITY,
                                    .MaxColliders = CAPACITY,
                                    .MaxPendingCommands = CAPACITY,
                                    .MaxContactPairs = CAPACITY,
                                    .MaxContactPoints = CONTACT_POINT_CAPACITY,
                                    .MaxSolverRows = CONTACT_POINT_CAPACITY * CONTACT_POINT_ROW_COUNT,
                                    .MaxIslands = CAPACITY,
                                    .MaxSurfaceMaterials = CAPACITY,
                                    .MaxMaterialPairOverrides = CAPACITY,
                                    .MaxContinuousBodies = CAPACITY,
                                }) == Status::Success);

    RigidWorldCheckpoint checkpoint;
    int64 failedAllocation = 0;
    for (;; ++failedAllocation)
    {
        gFailAfter = failedAllocation;
        const Status status = checkpoint.TryReserve(world);
        gFailAfter = -1;
        if (status == Status::Success)
        {
            break;
        }
        REQUIRE(status == Status::AllocationFailure);
        // An unreserved checkpoint refuses to capture, and a retry starts clean.
        REQUIRE(checkpoint.TryCapture(world) == Status::InvalidPhase);
    }
    // Eleven rigid tables (the three published contact tables among them) and the collision world's four.
    CHECK(failedAllocation >= 15);

    // A stack on a frictional floor, a bouncing box and a continuous bullet, so capture and restore copy every table.
    REQUIRE(world.TrySetSurfaceMaterial(1, { .Friction = 0.8, .Restitution = 0.0 }) == Status::Success);
    REQUIRE(world.TrySetSurfaceMaterial(2, { .Friction = 0.2, .Restitution = 0.9 }) == Status::Success);
    REQUIRE(world.TrySetMaterialPairOverride(1, 2, { .Friction = 0.5 }) == Status::Success);
    const BodyColliderDescription floorCollider{ .Shape = floor, .Material = 1 };
    const BodyColliderDescription grippy{ .Shape = box, .Material = 1 };
    const BodyColliderDescription bouncy{ .Shape = box, .Material = 2 };
    BodyHandle ground;
    REQUIRE(world.TryCreateBody(
                {
                    .Motion = MotionType::Static,
                    .Pose = { .PositionWorld = {0.0, -0.5, 0.0} },
                    .Colliders = BorrowedView<const BodyColliderDescription>(&floorCollider, 1),
                },
                ground) == Status::Success);
    constexpr uint32 STACK = 3;
    for (uint32 level = 0; level < STACK; ++level)
    {
        BodyHandle body;
        REQUIRE(world.TryCreateBody(
                    {
                        .Pose = { .PositionWorld = {0.0, 0.5 + level, 0.0} },
                        .Colliders = BorrowedView<const BodyColliderDescription>(&grippy, 1),
                    },
                    body) == Status::Success);
    }
    BodyHandle ball;
    REQUIRE(world.TryCreateBody(
                {
                    .Pose = { .PositionWorld = {4.0, 2.0, 0.0} },
                    .LinearVelocityWorld = {1.0, 0.0, 0.0},
                    .Colliders = BorrowedView<const BodyColliderDescription>(&bouncy, 1),
                },
                ball) == Status::Success);
    BodyHandle bullet;
    REQUIRE(world.TryCreateBody(
                {
                    .Pose = { .PositionWorld = {-4.0, 8.0, 0.0} },
                    .LinearVelocityWorld = {0.0, -300.0, 0.0},
                    .Colliders = BorrowedView<const BodyColliderDescription>(&grippy, 1),
                    .Continuous = ContinuousMode::AgainstStatic,
                },
                bullet) == Status::Success);
    constexpr uint32 WARM_TICKS = 4;
    for (uint32 tick = 0; tick < WARM_TICKS; ++tick)
    {
        REQUIRE(world.Step().Result == Status::Success);
    }
    REQUIRE(world.TryEnqueueImpulse(
    {
        .Key = { .TargetTick = world.GetNextTick() + 1 },
        .Body = ball,
        .LinearImpulseInFrame = {0.0, 2.0, 0.0},
    }) == Status::Success);

    gCounters = {};
    isTrackingAllocations = true;
    const Status captured = checkpoint.TryCapture(world);
    const uint64 hash = world.ComputeStateHash();
    bool isEveryStepSuccessful = true;
    for (uint32 tick = 0; tick < CAPACITY; ++tick)
    {
        isEveryStepSuccessful = isEveryStepSuccessful == true && world.Step().Result == Status::Success;
    }
    const uint64 advancedHash = world.ComputeStateHash();
    const Status destroyed = world.TryDestroyBody(ball);
    const Status restored = checkpoint.TryRestore(world);
    const uint64 restoredHash = world.ComputeStateHash();
    const Status recaptured = checkpoint.TryCapture(world);
    const usize capturedBytes = checkpoint.GetCapturedBytes();
    isTrackingAllocations = false;

    CHECK(captured == Status::Success);
    CHECK(isEveryStepSuccessful == true);
    CHECK(world.GetContinuousDiagnostics().HasSwept == true);
    CHECK(advancedHash != hash);
    CHECK(destroyed == Status::Success);
    CHECK(restored == Status::Success);
    CHECK(restoredHash == hash);
    CHECK(recaptured == Status::Success);
    CHECK(capturedBytes > 0);
    CHECK(gCounters.Allocations == 0);
    CHECK(gCounters.Frees == 0);
}

TEST_CASE("Joint reservations, sleep and their exports allocate nothing in an active world", "[rigid][alloc]")
{
    collision::GeometryStore store;
    REQUIRE(store.TryInitialize({ .MaxShapes = CAPACITY }) == collision::Status::Success);
    collision::ShapeHandle shape;
    REQUIRE(store.TryAddPrimitive(collision::MakeSphereShape(0.5), shape) == collision::Status::Success);
    RigidWorld world;
    REQUIRE(world.TryInitialize(store,
                                {
                                    .MaxBodies = CAPACITY,
                                    .MaxColliders = CAPACITY,
                                    .MaxPendingCommands = CAPACITY,
                                    .GravityWorld = {},
                                    .MaxContactPairs = 1,
                                    .MaxContactPoints = 1,
                                    .MaxSolverRows = CONTACT_POINT_ROW_COUNT,
                                    .MaxIslands = CAPACITY,
                                    .MaxJoints = CAPACITY,
                                    .Sleep = { .IsEnabled = true, .DwellSeconds = DEFAULT_TICK_SECONDS },
                                }) == Status::Success);
    const BodyColliderDescription collider{ .Shape = shape };
    BodyHandle dynamic;
    REQUIRE(world.TryCreateBody({ .Colliders = {&collider, 1} }, dynamic) == Status::Success);
    BodyHandle anchor;
    REQUIRE(world.TryCreateBody({ .Motion = MotionType::Static, .Colliders = {&collider, 1} }, anchor) ==
            Status::Success);
    gCounters = {};
    isTrackingAllocations = true;
    JointHandle joint;
    const Status created = world.TryEnqueueCreateJoint(
        {
            .Description =
            {
                .Kind = JointKind::Fixed,
                .FirstBody = dynamic,
                .SecondBody = anchor,
                .ShouldCollideConnected = false,
            },
        },
        joint);
    const StepResult joined = world.Step();
    const StepResult settled = world.Step();
    const usize suppressed = world.GetContactDiagnostics().JointSuppressedPairCount;
    JointState jointState{};
    JointExportResult jointExport{};
    const Status exportedJoint = world.TryExportJoints({&jointState, 1}, jointExport);
    SleepState sleepState{};
    SleepExportResult sleepExport{};
    const Status exportedSleep = world.TryExportSleep({&sleepState, 1}, sleepExport);
    const Status destroyed = world.TryEnqueueDestroyJoint(
    {
        .Key =
        {
            .TargetTick = world.GetNextTick(),
        },
        .Joint = joint,
    });
    const StepResult detached = world.Step();
    isTrackingAllocations = false;
    CHECK(created == Status::Success);
    CHECK(joined.Result == Status::Success);
    CHECK(settled.Result == Status::Success);
    CHECK(suppressed == 1);
    CHECK(world.GetContactDiagnostics().PairCount == 1);
    CHECK(exportedJoint == Status::Success);
    CHECK(jointExport.IsComplete == true);
    CHECK(jointState.Joint == joint);
    CHECK(exportedSleep == Status::Success);
    CHECK(sleepExport.IsComplete == true);
    CHECK(sleepState.IsSleeping == true);
    CHECK(destroyed == Status::Success);
    CHECK(detached.Result == Status::Success);
    CHECK(gCounters.Allocations == 0);
    CHECK(gCounters.Frees == 0);
}
