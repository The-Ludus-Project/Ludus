// Separation queries at caller-chosen poses and sweep-candidate searches, as continuous collision uses them:
// analytic distances for every supported pair kind, a mesh measured triangle by triangle, the reach, and the
// failure contracts.

#include "contact_test_support.h"
#include "test_meshes.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/collision/status.h>

#include <catch2/catch_test_macros.hpp>

#include <limits>

using namespace ludus::physics::collision;
using namespace ludus::physics::collision::test;
using ludus::foundation::StaticArray;

namespace
{
constexpr float64 EXACT_TOLERANCE = 1.0e-9;
constexpr float64 REACH = 10.0;

float64 GetMaxDifference(Vector3d first, Vector3d second)
{
    const Vector3d difference = first - second;
    return math::Max(math::Abs(difference.X), math::Max(math::Abs(difference.Y), math::Abs(difference.Z)));
}

SeparationResult MeasureOrFail(const CollisionReadView& view,
                               ColliderHandle moving,
                               const RigidPose& pose,
                               ColliderHandle other,
                               float64 maxDistance = REACH)
{
    SeparationResult result;
    REQUIRE(view.MeasureSeparation(
                { .Moving = moving, .MovingPoseWorld = pose, .Other = other, .MaxDistanceMeters = maxDistance },
                result) == Status::Success);
    return result;
}
} // namespace

TEST_CASE("Separation is measured at the pose the caller gives, not the stored one", "[collision][separation]")
{
    ContactScene scene;
    // The moving sphere is stored far away; only the measured pose matters.
    const ColliderHandle sphere =
        scene.AddCollider({ .Shape = MakeSphereSpec(0.5), .Pose = { .PositionWorld = {50.0, 0.0, 0.0} } });
    const ColliderHandle post = scene.AddCollider({ .Shape = MakeSphereSpec(0.25) });
    const ColliderHandle box =
        scene.AddCollider({ .Shape = MakeBoxSpec({0.5, 0.5, 0.5}), .Pose = { .PositionWorld = {0.0, -10.0, 0.0} } });
    const ColliderHandle capsule =
        scene.AddCollider({ .Shape = MakeCapsuleSpec(1.0, 0.1), .Pose = { .PositionWorld = {10.0, 0.0, 0.0} } });
    CollisionReadView view;
    REQUIRE(scene.World.TryAcquireReadView(view) == Status::Success);

    SECTION("two spheres: center distance minus both radii, normal toward the moving one")
    {
        const SeparationResult result = MeasureOrFail(view, sphere, { .PositionWorld = {0.0, 2.0, 0.0} }, post);
        REQUIRE(result.IsWithinReach == true);
        CHECK(math::Abs(result.SeparationMeters - 1.25) <= EXACT_TOLERANCE);
        CHECK(GetMaxDifference(result.NormalWorld, {0.0, 1.0, 0.0}) <= EXACT_TOLERANCE);
        // Midway between the post's surface at y = 0.25 and the sphere's at y = 1.5.
        CHECK(GetMaxDifference(result.PositionWorld, {0.0, 0.875, 0.0}) <= EXACT_TOLERANCE);
        CHECK(result.TriangleIndex == INVALID_TRIANGLE_INDEX);
    }
    SECTION("a sphere against a box face and a box corner")
    {
        const SeparationResult face = MeasureOrFail(view, sphere, { .PositionWorld = {0.0, -8.0, 0.0} }, box);
        REQUIRE(face.IsWithinReach == true);
        CHECK(math::Abs(face.SeparationMeters - 1.0) <= EXACT_TOLERANCE);
        const SeparationResult corner = MeasureOrFail(view, sphere, { .PositionWorld = {1.5, -8.5, 1.5} }, box);
        REQUIRE(corner.IsWithinReach == true);
        CHECK(math::Abs(corner.SeparationMeters - (math::Sqrt(3.0) - 0.5)) <= EXACT_TOLERANCE);
    }
    SECTION("a turned capsule against a sphere")
    {
        // The capsule turned a quarter turn about +Z lies along X, 3 m above the post.
        const SeparationResult result = MeasureOrFail(
            view,
            capsule,
            { .PositionWorld = {0.5, 3.0, 0.0}, .OrientationWorld = MakeTurn({0.0f, 0.0f, 1.0f}, 1.5707963f) },
            post);
        REQUIRE(result.IsWithinReach == true);
        CHECK(math::Abs(result.SeparationMeters - (3.0 - 0.1 - 0.25)) <= 1.0e-6);
    }
    SECTION("beyond the reach reports the reach as a lower bound")
    {
        const SeparationResult result = MeasureOrFail(view, sphere, { .PositionWorld = {0.0, 2.0, 0.0} }, post, 1.0);
        CHECK(result.IsWithinReach == false);
        CHECK(result.SeparationMeters == 1.0);
    }
    SECTION("overlap reports the penetration depth")
    {
        const SeparationResult result = MeasureOrFail(view, sphere, { .PositionWorld = {0.0, 0.5, 0.0} }, post);
        REQUIRE(result.IsWithinReach == true);
        CHECK(math::Abs(result.SeparationMeters + 0.25) <= EXACT_TOLERANCE);
    }
    SECTION("invalid requests change nothing")
    {
        SeparationResult result{ .SeparationMeters = 7.0 };
        CHECK(view.MeasureSeparation({ .Moving = sphere, .Other = sphere, .MaxDistanceMeters = 1.0 }, result) ==
              Status::InvalidArgument);
        CHECK(view.MeasureSeparation({ .Moving = sphere, .Other = {}, .MaxDistanceMeters = 1.0 }, result) ==
              Status::InvalidHandle);
        CHECK(view.MeasureSeparation({ .Moving = sphere, .Other = post, .MaxDistanceMeters = -1.0 }, result) ==
              Status::OutOfRange);
        CHECK(view.MeasureSeparation(
                  { .Moving = sphere, .Other = post, .MaxDistanceMeters = std::numeric_limits<float64>::infinity() },
                  result) == Status::NonFiniteInput);
        CHECK(view.MeasureSeparation(
                  {
                      .Moving = sphere,
                      .MovingPoseWorld = { .OrientationWorld = {0.0f, 0.0f, 0.0f, 2.0f} },
                      .Other = post,
                      .MaxDistanceMeters = 1.0,
                  },
                  result) == Status::InvalidArgument);
        CHECK(result.SeparationMeters == 7.0);
        CollisionReadView inactive;
        CHECK(inactive.MeasureSeparation({ .Moving = sphere, .Other = post }, result) == Status::InvalidPhase);
    }
}

TEST_CASE("Separation from a mesh is the nearest triangle, and a moving mesh is unsupported", "[collision][separation]")
{
    const MeshData grid = MakeGrid(4);
    ContactScene scene;
    const ColliderHandle floor = scene.AddCollider({ .Shape = MakeMeshSpec(grid) });
    const ColliderHandle sphere =
        scene.AddCollider({ .Shape = MakeSphereSpec(0.5), .Pose = { .PositionWorld = {2.0, 5.0, 2.0} } });
    CollisionReadView view;
    REQUIRE(scene.World.TryAcquireReadView(view) == Status::Success);
    const SeparationResult result = MeasureOrFail(view, sphere, { .PositionWorld = {1.3, 0.8, 2.6} }, floor);
    REQUIRE(result.IsWithinReach == true);
    CHECK(math::Abs(result.SeparationMeters - 0.3) <= 1.0e-6);
    CHECK(GetMaxDifference(result.NormalWorld, {0.0, 1.0, 0.0}) <= 1.0e-6);
    CHECK(result.TriangleIndex != INVALID_TRIANGLE_INDEX);
    SeparationResult unsupported;
    CHECK(view.MeasureSeparation({ .Moving = floor, .Other = sphere, .MaxDistanceMeters = 1.0 }, unsupported) ==
          Status::Unsupported);
}

TEST_CASE("Triangles whose plane a path never crosses are left out", "[collision][separation]")
{
    const MeshData grid = MakeGrid(4); // Faces +Y at y = 0 over x, z in [0, 4].
    ContactScene scene;
    const ColliderHandle floor = scene.AddCollider({ .Shape = MakeMeshSpec(grid) });
    const ColliderHandle sphere = scene.AddCollider({ .Shape = MakeSphereSpec(0.5) });
    CollisionReadView view;
    REQUIRE(scene.World.TryAcquireReadView(view) == Status::Success);
    constexpr float64 DEPTH = 0.01;
    const auto measure = [&](Vector3d start, Vector3d end, SeparationResult& outResult) {
        const StaticArray<RigidPose, 2> path{RigidPose{ .PositionWorld = start }, RigidPose{ .PositionWorld = end }};
        return view.MeasureSeparation(
            {
                .Moving = sphere,
                .MovingPoseWorld = path[0],
                .Other = floor,
                .MaxDistanceMeters = REACH,
                .PathPosesWorld = BorrowedView<const RigidPose>(path.GetData(), path.GetSize()),
                .PathDepthMeters = DEPTH,
            },
            outResult);
    };
    SeparationResult result;
    // Sliding in from the side at floor height, above or below, never meets the surface.
    REQUIRE(measure({-1.0, 0.495, 2.0}, {2.0, 0.495, 2.0}, result) == Status::Success);
    CHECK(result.IsWithinReach == false);
    REQUIRE(measure({-1.0, -0.495, 2.0}, {2.0, -0.495, 2.0}, result) == Status::Success);
    CHECK(result.IsWithinReach == false);
    // Deeper than the admitted depth, or crossing from one side to the other, it does.
    REQUIRE(measure({-1.0, 0.485, 2.0}, {2.0, 0.485, 2.0}, result) == Status::Success);
    CHECK(result.IsWithinReach == true);
    REQUIRE(measure({2.0, 2.0, 2.0}, {2.0, -2.0, 2.0}, result) == Status::Success);
    REQUIRE(result.IsWithinReach == true);
    CHECK(math::Abs(result.SeparationMeters - 1.5) <= EXACT_TOLERANCE);

    const SeparationResult kept = result;
    CHECK(measure({std::numeric_limits<float64>::quiet_NaN(), 0.0, 0.0}, {}, result) == Status::NonFiniteInput);
    CHECK(view.MeasureSeparation({ .Moving = sphere, .Other = floor, .PathDepthMeters = -1.0 }, result) ==
          Status::OutOfRange);
    CHECK(result.SeparationMeters == kept.SeparationMeters);
}

TEST_CASE("Triangles a path starts in touch with are left out and the rest of the mesh still counts",
          "[collision][separation]")
{
    const MeshData grid = MakeGrid(4);
    ContactScene scene;
    const ColliderHandle floor = scene.AddCollider({ .Shape = MakeMeshSpec(grid) });
    const ColliderHandle sphere = scene.AddCollider({ .Shape = MakeSphereSpec(0.5) });
    CollisionReadView view;
    REQUIRE(scene.World.TryAcquireReadView(view) == Status::Success);
    constexpr float64 GAP = 0.003;
    constexpr float64 TOUCH = 0.01;
    // Over the middle of a triangle, and moving down through the floor.
    const StaticArray<RigidPose, 2> path{RigidPose{ .PositionWorld = {1.3, 0.5 + GAP, 1.6} },
                                         RigidPose{ .PositionWorld = {1.3, -1.0, 1.6} }};
    SeparationInput input
    {
        .Moving = sphere,
        .MovingPoseWorld = path[0],
        .Other = floor,
        .MaxDistanceMeters = REACH,
        .PathPosesWorld = BorrowedView<const RigidPose>(path.GetData(), path.GetSize()),
    };
    SeparationResult nearest;
    REQUIRE(view.MeasureSeparation(input, nearest) == Status::Success);
    CHECK(math::Abs(nearest.SeparationMeters - GAP) <= EXACT_TOLERANCE);
    CHECK(nearest.HasTouchedTriangle == false);
    input.PathTouchMeters = TOUCH;
    SeparationResult next;
    REQUIRE(view.MeasureSeparation(input, next) == Status::Success);
    CHECK(next.HasTouchedTriangle == true);
    REQUIRE(next.IsWithinReach == true);
    CHECK(next.SeparationMeters > TOUCH);
    CHECK(next.TriangleIndex != nearest.TriangleIndex);
    input.PathTouchMeters = -TOUCH;
    CHECK(view.MeasureSeparation(input, next) == Status::OutOfRange);
}

TEST_CASE("Sweep candidates reach beyond the contact offset", "[collision][separation]")
{
    ContactScene scene;
    const ColliderHandle mover = scene.AddCollider({ .Shape = MakeSphereSpec(0.5) });
    const ColliderHandle near =
        scene.AddCollider({ .Shape = MakeSphereSpec(0.5), .Pose = { .PositionWorld = {3.0, 0.0, 0.0} } });
    scene.AddCollider({ .Shape = MakeSphereSpec(0.5), .Pose = { .PositionWorld = {30.0, 0.0, 0.0} } });
    CollisionReadView view;
    REQUIRE(scene.World.TryAcquireReadView(view) == Status::Success);
    StaticArray<ColliderHandle, CONTACT_SCENE_COLLIDERS> buffer{};
    const BorrowedView<ColliderHandle> candidates(buffer.GetData(), buffer.GetSize());
    ContactCandidateResult found;
    REQUIRE(view.FindSweepCandidates({ .Collider = mover, .ReachMeters = 2.5 }, candidates, found) == Status::Success);
    REQUIRE(found.CandidateCount == 1);
    CHECK(buffer[0] == near);
    REQUIRE(view.FindSweepCandidates({ .Collider = mover, .ReachMeters = 1.5 }, candidates, found) == Status::Success);
    CHECK(found.CandidateCount == 0);
    REQUIRE(
        view.FindSweepCandidates({ .Collider = mover, .ReachMeters = 40.0, .Traversal = QueryTraversal::AllTriangles },
                                 candidates,
                                 found) == Status::Success);
    CHECK(found.CandidateCount == 2);
    CHECK(view.FindSweepCandidates(
              {
                  .Collider = mover,
                  .ReachMeters = -1.0,
              },
              candidates,
              found) == Status::OutOfRange);
    CHECK(view.FindSweepCandidates({ .Collider = mover, .ReachMeters = 2.0 * MAX_QUERY_DISTANCE_METERS },
                                   candidates,
                                   found) == Status::OutOfRange);
    CHECK(view.FindSweepCandidates({ .Collider = {}, .ReachMeters = 1.0 }, candidates, found) == Status::InvalidHandle);
}
