// A CollisionWorldCheckpoint restores colliders, hierarchy and free-slot order exactly, keeps captured shapes alive
// through leases, and refuses every misuse without changing the world.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/collision_checkpoint.h>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/collision/status.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::physics::collision;
using ludus::foundation::StaticArray;
using ludus::foundation::math::Vector3d;

namespace
{
constexpr uint32 SHAPE_CAPACITY = 4;
constexpr uint32 COLLIDER_CAPACITY = 8;
constexpr usize ROW = 4;
constexpr float64 SPACING = 2.0;
constexpr float64 HALF_EXTENT = 0.5;
constexpr float64 RAY_LENGTH = 20.0;

uint32 GetLeasesOrFail(const GeometryStore& store, ShapeHandle shape)
{
    uint32 leases = 0;
    REQUIRE(store.TryGetLeaseCount(shape, leases) == Status::Success);
    return leases;
}

/// The binding of the first collider a ray along +x from `originX` hits, or 0 for a miss.
uint64 CastAlongXOrFail(CollisionWorld& inoutWorld, float64 originX)
{
    CollisionReadView view;
    REQUIRE(inoutWorld.TryAcquireReadView(view) == Status::Success);
    WorldRaycastResult hit;
    REQUIRE(view.RaycastClosest(
                {
                    .OriginWorld = {originX, 0.0, 0.0},
                    .DirectionWorld = {1.0, 0.0, 0.0},
                    .MaxDistanceMeters = RAY_LENGTH,
                },
                hit) == Status::Success);
    return hit.HasHit == true ? hit.Binding : 0;
}
} // namespace

TEST_CASE("A collision checkpoint restores colliders, hierarchy, handles and leases exactly", "[collision][checkpoint]")
{
    GeometryStore store;
    REQUIRE(store.TryInitialize({ .MaxShapes = SHAPE_CAPACITY }) == Status::Success);
    ShapeHandle cube;
    ShapeHandle extra;
    REQUIRE(store.TryAddPrimitive(MakeBoxShape({HALF_EXTENT, HALF_EXTENT, HALF_EXTENT}), cube) == Status::Success);
    REQUIRE(store.TryAddPrimitive(MakeSphereShape(HALF_EXTENT), extra) == Status::Success);
    CollisionWorld world;
    REQUIRE(world.TryInitialize(store, { .MaxColliders = COLLIDER_CAPACITY }) == Status::Success);
    StaticArray<ColliderHandle, ROW> row{};
    for (usize index = 0; index < ROW; ++index)
    {
        REQUIRE(world.TryCreateCollider(
                    {
                        .Shape = cube,
                        .Pose = { .PositionWorld = {SPACING * static_cast<float64>(index), 0.0, 0.0} },
                        .Binding = index + 1,
                    },
                    row[index]) == Status::Success);
    }
    CollisionWorldCheckpoint checkpoint;
    REQUIRE(checkpoint.TryReserve(world) == Status::Success);
    REQUIRE(checkpoint.TryCapture(world) == Status::Success);
    CHECK(checkpoint.IsCaptured() == true);
    CHECK(checkpoint.GetCapturedBytes() > 0);
    const uint32 cubeLeases = GetLeasesOrFail(store, cube);
    const uint64 capturedEpoch = world.GetEpoch();
    const uint32 capturedHeight = world.GetColliderHierarchyHeight();

    // The first collider created after the capture; the restored free-slot order hands out this handle again.
    ColliderHandle firstAfterCapture;
    REQUIRE(world.TryCreateCollider(
                {
                    .Shape = cube,
                    .Pose =
                    {
                        .PositionWorld = {0.0, -5.0, 0.0},
                    },
                },
                firstAfterCapture) == Status::Success);
    // Change everything the checkpoint holds: destroy, move, disable and create, with a shape only the world holds.
    ColliderHandle created;
    REQUIRE(world.TryDestroyCollider(row[1]) == Status::Success);
    REQUIRE(world.TrySetColliderPose(row[2], { .PositionWorld = {0.0, 5.0, 0.0} }) == Status::Success);
    REQUIRE(world.TrySetColliderEnabled(row[3], false) == Status::Success);
    REQUIRE(world.TryCreateCollider({ .Shape = extra, .Pose = { .PositionWorld = {1.0, 0.0, 0.0} }, .Binding = 9 },
                                    created) == Status::Success);
    REQUIRE(store.TryRelease(extra) == Status::Success);
    CHECK(CastAlongXOrFail(world, -1.0) == 1);
    CHECK(CastAlongXOrFail(world, 0.6) == 9);
    const uint64 changedEpoch = world.GetEpoch();

    REQUIRE(checkpoint.TryRestore(world) == Status::Success);
    CHECK(world.GetColliderCount() == ROW);
    CHECK(world.IsAlive(row[1]) == true);
    CHECK(world.IsAlive(created) == false);
    CHECK(world.IsAlive(firstAfterCapture) == false);
    CHECK(world.GetColliderHierarchyHeight() == capturedHeight);
    CHECK(world.GetEpoch() > changedEpoch);
    CHECK(world.GetEpoch() > capturedEpoch);
    ColliderDescription description;
    REQUIRE(world.TryGetCollider(row[2], description) == Status::Success);
    CHECK(description.Pose.PositionWorld == Vector3d{2.0 * SPACING, 0.0, 0.0});
    REQUIRE(world.TryGetCollider(row[3], description) == Status::Success);
    CHECK(description.IsEnabled == true);
    // The hierarchy answers for the restored colliders, in order along the row.
    for (usize index = 0; index < ROW; ++index)
    {
        CHECK(CastAlongXOrFail(world, SPACING * static_cast<float64>(index) - 1.0) == index + 1);
    }
    // The world's leases followed its colliders: the extra shape lost its last lease and was destroyed.
    CHECK(GetLeasesOrFail(store, cube) == cubeLeases);
    CHECK(store.IsAlive(extra) == false);
    // The free-slot order is the captured one: the next collider receives the same handle as before.
    ColliderHandle again;
    REQUIRE(world.TryCreateCollider({ .Shape = cube, .Pose = { .PositionWorld = {0.0, -5.0, 0.0} } }, again) ==
            Status::Success);
    CHECK(again == firstAfterCapture);
}

TEST_CASE("A collision checkpoint keeps a destroyed collider's shape alive until it is released",
          "[collision][checkpoint]")
{
    GeometryStore store;
    REQUIRE(store.TryInitialize({ .MaxShapes = SHAPE_CAPACITY }) == Status::Success);
    ShapeHandle sphere;
    REQUIRE(store.TryAddPrimitive(MakeSphereShape(HALF_EXTENT), sphere) == Status::Success);
    CollisionWorld world;
    REQUIRE(world.TryInitialize(store, { .MaxColliders = COLLIDER_CAPACITY }) == Status::Success);
    ColliderHandle collider;
    REQUIRE(world.TryCreateCollider({ .Shape = sphere, .Binding = 1 }, collider) == Status::Success);
    REQUIRE(store.TryRelease(sphere) == Status::Success);
    {
        CollisionWorldCheckpoint checkpoint;
        REQUIRE(checkpoint.TryReserve(world) == Status::Success);
        REQUIRE(checkpoint.TryCapture(world) == Status::Success);
        REQUIRE(world.TryDestroyCollider(collider) == Status::Success);
        CHECK(store.IsAlive(sphere) == true);
        CHECK(GetLeasesOrFail(store, sphere) == 1);
        REQUIRE(checkpoint.TryRestore(world) == Status::Success);
        CHECK(world.IsAlive(collider) == true);
        CHECK(GetLeasesOrFail(store, sphere) == 2);
        // A recapture of the same state takes its new leases before releasing the old ones.
        REQUIRE(checkpoint.TryCapture(world) == Status::Success);
        CHECK(GetLeasesOrFail(store, sphere) == 2);
        CHECK(CastAlongXOrFail(world, -1.0) == 1);
    }
    // The checkpoint's destruction released its lease; the world's collider still holds one.
    CHECK(GetLeasesOrFail(store, sphere) == 1);
    REQUIRE(world.TryDestroyCollider(collider) == Status::Success);
    CHECK(store.IsAlive(sphere) == false);
}

TEST_CASE("A collision checkpoint refuses misuse without changing the world or itself", "[collision][checkpoint]")
{
    GeometryStore store;
    REQUIRE(store.TryInitialize({ .MaxShapes = SHAPE_CAPACITY }) == Status::Success);
    ShapeHandle cube;
    REQUIRE(store.TryAddPrimitive(MakeBoxShape({HALF_EXTENT, HALF_EXTENT, HALF_EXTENT}), cube) == Status::Success);
    CollisionWorld world;
    CollisionWorld other;
    CollisionWorldCheckpoint checkpoint;
    CHECK(checkpoint.TryReserve(world) == Status::InvalidPhase);
    REQUIRE(world.TryInitialize(store, { .MaxColliders = COLLIDER_CAPACITY }) == Status::Success);
    REQUIRE(other.TryInitialize(store, { .MaxColliders = COLLIDER_CAPACITY }) == Status::Success);
    ColliderHandle collider;
    REQUIRE(world.TryCreateCollider({ .Shape = cube, .Binding = 1 }, collider) == Status::Success);

    CHECK(checkpoint.TryCapture(world) == Status::InvalidPhase);
    CHECK(checkpoint.TryRestore(world) == Status::InvalidPhase);
    REQUIRE(checkpoint.TryReserve(world) == Status::Success);
    CHECK(checkpoint.TryReserve(world) == Status::InvalidPhase);
    CHECK(checkpoint.TryRestore(world) == Status::InvalidPhase);
    CHECK(checkpoint.TryCapture(other) == Status::InvalidPhase);
    CHECK(checkpoint.IsCaptured() == false);
    REQUIRE(checkpoint.TryCapture(world) == Status::Success);
    CHECK(checkpoint.TryRestore(other) == Status::InvalidPhase);
    CHECK(other.GetColliderCount() == 0);

    REQUIRE(world.TryDestroyCollider(collider) == Status::Success);
    const uint32 leases = GetLeasesOrFail(store, cube);
    {
        CollisionReadView view;
        REQUIRE(world.TryAcquireReadView(view) == Status::Success);
        CHECK(checkpoint.TryCapture(world) == Status::InvalidPhase);
        CHECK(checkpoint.TryRestore(world) == Status::InvalidPhase);
    }
    {
        // A read view of another world over the same store freezes the store's leases too.
        CollisionReadView view;
        REQUIRE(other.TryAcquireReadView(view) == Status::Success);
        CHECK(checkpoint.TryRestore(world) == Status::InvalidPhase);
    }
    CHECK(world.IsAlive(collider) == false);
    CHECK(GetLeasesOrFail(store, cube) == leases);
    REQUIRE(checkpoint.TryRestore(world) == Status::Success);
    CHECK(world.IsAlive(collider) == true);
}
