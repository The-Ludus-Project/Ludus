// C2 collision solve against analytic half-space blockers: the near-plane guard, boom compression and recovery,
// starting overlaps, recovery candidates, query failures and transactional director publication.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/collision.hpp>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/gameplay/camera/director.hpp>
#include <ludus/gameplay/camera/evaluation.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::gameplay::camera;
namespace math = ludus::foundation::math;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;

namespace
{
constexpr usize MAX_PLANES = 4;
constexpr float64 TOLERANCE = 1.0e-9;
constexpr float32 WIDE_ASPECT = 16.0F / 9.0F;
constexpr float64 TICK_SECONDS = 1.0 / 60.0;
constexpr uint64 PLAYER = 3;

/// Solid half-space `Dot(Normal, x) <= Offset`; the normal is unit and points out of the solid.
struct HalfSpace final
{
    math::Vector3d Normal{};
    float64 Offset = 0.0;
    uint64 BlockerId = 0;
};

/// Exact sphere queries against a union of half-spaces, with scripted failures.
class HalfSpaceQueries final : public CameraCollisionQueries
{
public:
    HalfSpace Planes[MAX_PLANES]{};
    usize PlaneCount = 0;
    CameraQueryStatus ForcedStatus = CameraQueryStatus::Success;
    bool ShouldReturnMalformedFraction = false;
    mutable usize QueryCount = 0;

    void Add(math::Vector3d normal, float64 offset, uint64 blockerId)
    {
        REQUIRE(PlaneCount < MAX_PLANES);
        Planes[PlaneCount] = { .Normal = normal, .Offset = offset, .BlockerId = blockerId };
        ++PlaneCount;
    }

    [[nodiscard]] uint64 GetSceneRevision() const noexcept override
    {
        return 11;
    }

    [[nodiscard]] CameraQueryStatus TrySweepSphere(const CameraSphereSweep& sweep,
                                                   CameraSweepResult& outResult) const noexcept override
    {
        ++QueryCount;
        if (ForcedStatus != CameraQueryStatus::Success)
        {
            return ForcedStatus;
        }
        CameraSweepResult result;
        for (usize i = 0; i < PlaneCount; ++i)
        {
            const HalfSpace& plane = Planes[i];
            const float64 separation = math::Dot(plane.Normal, sweep.StartWorld) - plane.Offset - sweep.Radius;
            if (separation < 0)
            {
                outResult =
                {
                    .Outcome = CameraSweepOutcome::StartedOverlapping,
                    .Fraction = 0,
                    .BlockerId = plane.BlockerId,
                };
                return CameraQueryStatus::Success;
            }
            const float64 approach = math::Dot(plane.Normal, sweep.TranslationWorld);
            if (approach < 0)
            {
                const float64 fraction = separation / -approach;
                if (fraction < 1 && (result.Outcome == CameraSweepOutcome::Clear || fraction < result.Fraction))
                {
                    result =
                    {
                        .Outcome = CameraSweepOutcome::Hit,
                        .Fraction = fraction,
                        .HasNormal = true,
                        .NormalWorld = plane.Normal,
                        .BlockerId = plane.BlockerId,
                    };
                }
            }
        }
        if (ShouldReturnMalformedFraction == true)
        {
            result.Fraction = 2;
        }
        outResult = result;
        return CameraQueryStatus::Success;
    }

    [[nodiscard]] CameraQueryStatus TryOverlapSphere(const CameraSphereOverlap& overlap,
                                                     CameraOverlapResult& outResult) const noexcept override
    {
        ++QueryCount;
        if (ForcedStatus != CameraQueryStatus::Success)
        {
            return ForcedStatus;
        }
        CameraOverlapResult result;
        for (usize i = 0; i < PlaneCount; ++i)
        {
            const HalfSpace& plane = Planes[i];
            if (math::Dot(plane.Normal, overlap.CenterWorld) - plane.Offset < overlap.Radius)
            {
                result = { .IsOverlapping = true, .BlockerId = plane.BlockerId };
                break;
            }
        }
        outResult = result;
        return CameraQueryStatus::Success;
    }
};

CameraLens MakeLens(float32 verticalFov = 1.0F, float32 nearPlane = 0.1F)
{
    return { .Projection = CameraProjection::PerspectiveInfinite, .VerticalFov = verticalFov, .NearPlane = nearPlane };
}

CameraCollisionParameters MakeParameters()
{
    return { .IsEnabled = true, .BodyRadius = 0.05F };
}

/// Anchor at the origin looking along -Z with the eye `armLength` behind it on +Z.
CameraCollisionInput MakeInput(float64 armLength, const CameraLens& lens = MakeLens())
{
    return
    {
        .AnchorWorld = {0, 0, 0},
        .Desired = { .Position = {0, 0, armLength} },
        .Lens = lens,
        .ViewportAspect = WIDE_ASPECT,
        .DeltaSeconds = TICK_SECONDS,
        .Parameters = MakeParameters(),
    };
}

/// World corners of the near-plane rectangle of a perspective pose.
void ComputeNearCorners(const CameraPose& pose, const CameraLens& lens, float32 aspect, math::Vector3d (&outCorners)[4])
{
    const float32 halfHeight = lens.NearPlane * math::Sin(0.5F * lens.VerticalFov) / math::Cos(0.5F * lens.VerticalFov);
    const float32 halfWidth = aspect * halfHeight;
    const float32 signs[] = {-1.0F, 1.0F};
    usize index = 0;
    for (const float32 x : signs)
    {
        for (const float32 y : signs)
        {
            const float32 cornerX = halfWidth * x;
            const float32 cornerY = halfHeight * y;
            const math::Vector3 local{cornerX, cornerY, -lens.NearPlane};
            const math::Vector3 world = math::Rotate(pose.Orientation, local);
            outCorners[index] = pose.Position + math::Vector3d{static_cast<float64>(world.X),
                                                               static_cast<float64>(world.Y),
                                                               static_cast<float64>(world.Z)};
            ++index;
        }
    }
}

bool AreStatesEqual(const CameraCollisionState& first, const CameraCollisionState& second)
{
    return first.IsPrimed == second.IsPrimed && first.SafeEyeWorld.X == second.SafeEyeWorld.X &&
           first.SafeEyeWorld.Y == second.SafeEyeWorld.Y && first.SafeEyeWorld.Z == second.SafeEyeWorld.Z &&
           first.BoomScale == second.BoomScale && first.Candidate == second.Candidate;
}
} // namespace

TEST_CASE("The guard encloses the near-plane rectangle for every lens and aspect", "[camera][collision]")
{
    const CameraCollisionParameters parameters{ .IsEnabled = true, .BodyRadius = 0.01F, .GuardMargin = 0.0F };
    const float32 fovs[] = {0.3F, 1.0F, 2.0F, 3.0F};
    const float32 aspects[] = {0.5F, 1.0F, WIDE_ASPECT, 3.5F};
    for (const float32 fov : fovs)
    {
        for (const float32 aspect : aspects)
        {
            const CameraLens lens = MakeLens(fov, 0.1F);
            float64 radius = 0;
            REQUIRE(TryComputeCameraGuardRadius(lens, aspect, parameters, radius) == CameraStatus::Success);
            // Every orientation of the rectangle stays inside: check the corners of several rotated poses.
            const math::Quaternion orientations[] = {{},
                                                     {0.0F, 0.7071068F, 0.0F, 0.7071068F},
                                                     {0.5F, 0.5F, 0.5F, 0.5F},
                                                     {0.3826834F, 0, 0, 0.9238795F}};
            for (const math::Quaternion& orientation : orientations)
            {
                math::Vector3d corners[4];
                ComputeNearCorners({ .Orientation = orientation }, lens, aspect, corners);
                for (const math::Vector3d& corner : corners)
                {
                    CHECK(math::Length(corner) <= radius * (1 + 1.0e-5));
                }
            }
        }
    }

    float64 narrow = 0;
    float64 wide = 0;
    REQUIRE(TryComputeCameraGuardRadius(MakeLens(), 1.0F, parameters, narrow) == CameraStatus::Success);
    REQUIRE(TryComputeCameraGuardRadius(MakeLens(), 3.0F, parameters, wide) == CameraStatus::Success);
    CHECK(wide > narrow);

    // The body radius wins when it is larger, and the margin is added to the enclosing radius.
    float64 body = 0;
    REQUIRE(TryComputeCameraGuardRadius(MakeLens(), 1.0F, { .IsEnabled = true, .BodyRadius = 2.0F }, body) ==
            CameraStatus::Success);
    CHECK(body == 2.0);
    float64 margined = 0;
    REQUIRE(TryComputeCameraGuardRadius(MakeLens(),
                                        1.0F,
                                        { .IsEnabled = true, .BodyRadius = 0.01F, .GuardMargin = 0.5F },
                                        margined) == CameraStatus::Success);
    CHECK(math::Abs(margined - narrow - 0.5) <= TOLERANCE);

    // Orthographic uses its actual visible span and near distance.
    const CameraLens ortho{ .VerticalSpan = 2.0F, .MinimumVisibleWidth = 8.0F, .NearPlane = 0.0F, .FarPlane = 10 };
    float64 orthographic = 0;
    REQUIRE(TryComputeCameraGuardRadius(ortho, 2.0F, parameters, orthographic) == CameraStatus::Success);
    // Span max(2, 8 / 2) = 4: half extents 2 and 4.
    CHECK(math::Abs(orthographic - math::Sqrt(4.0 + 16.0)) <= TOLERANCE);

    float64 untouched = -1;
    CHECK(TryComputeCameraGuardRadius(MakeLens(), 0.0F, parameters, untouched) == CameraStatus::InvalidInput);
    CHECK(TryComputeCameraGuardRadius(MakeLens(),
                                      1.0F,
                                      {
                                          .BodyRadius = 0.0F,
                                      },
                                      untouched) == CameraStatus::InvalidInput);
    CHECK(untouched == -1);
}

TEST_CASE("A wall behind the camera shortens the boom at once and recovery is damped", "[camera][collision]")
{
    HalfSpaceQueries queries;
    // Solid for z >= 2: the boom toward +4 must stop short.
    queries.Add({0, 0, -1}, -2, 9);
    CameraCollisionState state;
    CameraCollisionResult result;
    CameraCollisionInput input = MakeInput(4);
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    const float64 guard = result.GuardRadius;
    CHECK(result.IsBoomCompressed == true);
    CHECK(result.BlockerId == 9);
    CHECK(result.SceneRevision == 11);
    CHECK(math::Abs(result.Pose.Position.Z - (2 - guard - CAMERA_COLLISION_SKIN)) <= 1.0e-12);
    CHECK(result.Pose.Orientation == input.Desired.Orientation);
    CHECK(result.QueryCount <= MAX_CAMERA_COLLISION_QUERIES);
    CHECK(state.IsPrimed == true);
    const float64 compressed = result.Pose.Position.Z;

    // Remove the wall: the boom recovers with the half-life, never beyond the desired eye.
    queries.PlaneCount = 0;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.IsBoomCompressed == false);
    CHECK(result.Pose.Position.Z > compressed);
    CHECK(result.Pose.Position.Z < 4);

    // A pause advances no recovery but would still shorten at once.
    input.DeltaSeconds = 0;
    const float64 paused = result.Pose.Position.Z;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Pose.Position.Z == paused);
    queries.Add({0, 0, -1}, -1, 9);
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(math::Abs(result.Pose.Position.Z - (1 - guard - CAMERA_COLLISION_SKIN)) <= 1.0e-12);

    // Clear again: enough ticks reach the full arm exactly.
    queries.PlaneCount = 0;
    input.DeltaSeconds = TICK_SECONDS;
    for (uint32 tick = 0; tick < 600 && result.Pose.Position.Z != 4; ++tick)
    {
        REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    }
    CHECK(result.Pose.Position.Z == 4);
    CHECK(state.BoomScale == 1);
}

TEST_CASE("Hysteresis holds a partly compressed boom until the safe length grows enough", "[camera][collision]")
{
    HalfSpaceQueries queries;
    queries.Add({0, 0, -1}, -2, 1);
    CameraCollisionState state;
    CameraCollisionResult result;
    CameraCollisionInput input = MakeInput(4);
    input.Parameters.RecoveryHalfLifeSeconds = 0;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    const float64 held = result.Pose.Position.Z;

    // The wall retreats by less than the hysteresis: the boom holds.
    queries.Planes[0].Offset = -(2 + 0.5 * static_cast<float64>(DEFAULT_CAMERA_RECOVERY_HYSTERESIS));
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Pose.Position.Z == held);

    // By more than the hysteresis: a zero half-life snaps to the new safe length.
    queries.Planes[0].Offset = -2.5;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(math::Abs(result.Pose.Position.Z - (2.5 - result.GuardRadius - CAMERA_COLLISION_SKIN)) <= 1.0e-12);
}

TEST_CASE("Near-plane corners stay clear of a side wall at wide fields of view", "[camera][collision]")
{
    const float32 fovs[] = {0.8F, 1.6F, 2.4F};
    const float32 aspects[] = {1.0F, WIDE_ASPECT, 3.5F};
    for (const float32 fov : fovs)
    {
        for (const float32 aspect : aspects)
        {
            HalfSpaceQueries queries;
            // Solid for x >= 2.5; the desired eye at x = 2.4 is clear as a point but not with its near plane.
            queries.Add({-1, 0, 0}, -2.5, 4);
            CameraCollisionInput input = MakeInput(0);
            input.Desired.Position = {2.4, 0, 3};
            input.Lens = MakeLens(fov, 0.2F);
            input.ViewportAspect = aspect;
            CameraCollisionState state;
            CameraCollisionResult result;
            REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
            math::Vector3d corners[4];
            ComputeNearCorners(result.Pose, input.Lens, aspect, corners);
            for (const math::Vector3d& corner : corners)
            {
                CHECK(corner.X < 2.5);
            }
            CHECK(result.IsBoomCompressed == true);
            CHECK(result.Pose.Position.X + result.GuardRadius <= 2.5);
        }
    }
}

TEST_CASE("An obstructed anchor holds the revalidated pose or reports no valid pose", "[camera][collision]")
{
    HalfSpaceQueries queries;
    CameraCollisionInput input = MakeInput(4);
    CameraCollisionState state;
    CameraCollisionResult result;

    // Unprimed and obstructed: nothing to hold. State and result are preserved.
    queries.Add({0, 0, 1}, 0.05, 2);
    const CameraCollisionResult sentinel{ .QueryCount = 77 };
    result = sentinel;
    CHECK(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::NoValidPose);
    CHECK(state.IsPrimed == false);
    CHECK(result.QueryCount == 77);

    // Primed in a clear scene, then a door closes over the anchor only: hold the last safe eye.
    queries.PlaneCount = 0;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    queries.Add({0, 0, 1}, 0.05, 2);
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::HeldPose);
    CHECK(result.IsAnchorObstructed == true);
    CHECK(result.Pose.Position.Z == 4);

    // The held eye is obstructed too: no valid pose, and the retained state is unchanged.
    queries.Add({0, 0, -1}, -3, 5);
    const CameraCollisionState before = state;
    const CameraCollisionResult accepted = result;
    CHECK(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::NoValidPose);
    CHECK(AreStatesEqual(state, before) == true);
    CHECK(result.Pose == accepted.Pose);
}

TEST_CASE("Recovery candidates try the alternate shoulder and the centered boom in order", "[camera][collision]")
{
    HalfSpaceQueries queries;
    // A wall close on the right shoulder (solid for x >= 0.4).
    queries.Add({-1, 0, 0}, -0.4, 6);
    CameraCollisionInput input = MakeInput(0);
    input.Desired.Position = {0.8, 0, 3};
    input.Parameters.MinimumBoomLength = 2;
    CameraCollisionState state;
    CameraCollisionResult result;

    // Without candidates the desired shot is rejected and there is nothing to hold.
    CHECK(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::NoValidPose);

    input.Parameters.ShouldTryAlternateShoulder = true;
    input.Parameters.ShouldTryCenteredBoom = true;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::AlternateShoulder);
    CHECK(math::Abs(result.Pose.Position.X + 0.8) <= 1.0e-6);
    CHECK(state.Candidate == CameraCollisionCandidate::AlternateShoulder);

    // Block the left side as well: the centered boom remains.
    HalfSpaceQueries both;
    both.Add({-1, 0, 0}, -0.4, 6);
    both.Add({1, 0, 0}, -0.4, 7);
    CameraCollisionState fresh;
    REQUIRE(TrySolveCameraCollision(input, both, fresh, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::CenteredBoom);
    CHECK(math::Abs(result.Pose.Position.X) <= 1.0e-6);
    CHECK(result.QueryCount <= MAX_CAMERA_COLLISION_QUERIES);
}

TEST_CASE("Region bounds reject a wide boom and let the next candidate try", "[camera][collision]")
{
    HalfSpaceQueries queries;
    CameraCollisionInput input = MakeInput(4);
    input.Desired.Position.X = 2;
    input.Parameters.ShouldTryAlternateShoulder = true;
    input.Parameters.ShouldTryCenteredBoom = true;
    input.Parameters.RegionBounds = { .IsEnabled = true, .MinimumWorld = {-1, 0, 0}, .MaximumWorld = {0, 0, 4} };
    CameraCollisionState state;
    CameraCollisionResult result;

    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::CenteredBoom);
    CHECK(result.Pose.Position == math::Vector3d{0, 0, 4});
    CHECK(result.QueryCount == queries.QueryCount);
    CHECK(result.QueryCount <= MAX_CAMERA_COLLISION_QUERIES);
}

TEST_CASE("Region bounds test the compressed eye even when the anchor is outside", "[camera][collision]")
{
    HalfSpaceQueries queries;
    queries.Add({0, 0, -1}, -2, 6);
    CameraCollisionInput input = MakeInput(4);
    input.Parameters.RegionBounds = { .IsEnabled = true, .MinimumWorld = {-1, -1, 1}, .MaximumWorld = {1, 1, 2} };
    CameraCollisionState state;
    CameraCollisionResult result;

    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::Desired);
    CHECK(result.IsBoomCompressed == true);
    CHECK(result.Pose.Position.Z > 1);
    CHECK(result.Pose.Position.Z + result.GuardRadius < 2);
}

TEST_CASE("Infeasible region bounds preserve the last accepted solve", "[camera][collision]")
{
    HalfSpaceQueries queries;
    CameraCollisionInput input = MakeInput(4);
    input.Parameters.RegionBounds = { .IsEnabled = true, .MinimumWorld = {-1, -1, 3}, .MaximumWorld = {1, 1, 5} };
    CameraCollisionState state;
    CameraCollisionResult result;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);

    input.Desired.Position.Z = 6;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::HeldPose);
    CHECK(result.Pose.Position.Z == 4);
    const CameraCollisionState before = state;
    const CameraCollisionResult accepted = result;
    input.Parameters.RegionBounds.MinimumWorld.Z = 1;
    input.Parameters.RegionBounds.MaximumWorld.Z = 2;

    SECTION("Neither the desired boom nor the held eye fits the box")
    {
        input.Parameters.MinimumBoomLength = 3;
    }
    SECTION("The desired eye fits but the movement starts outside the amended box")
    {
        input.Desired.Position.Z = 2;
    }

    queries.QueryCount = 0;
    CHECK(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::NoValidPose);
    CHECK(AreStatesEqual(state, before) == true);
    CHECK(result.Pose == accepted.Pose);
    CHECK(result.DesiredEyeWorld == accepted.DesiredEyeWorld);
    CHECK(result.Candidate == accepted.Candidate);
    CHECK(result.QueryCount == accepted.QueryCount);
    CHECK(queries.QueryCount <= MAX_CAMERA_COLLISION_QUERIES);
}

TEST_CASE("A blocker over the retained eye forces a cut to the boom eye", "[camera][collision]")
{
    HalfSpaceQueries queries;
    CameraCollisionInput input = MakeInput(4);
    CameraCollisionState state;
    CameraCollisionResult result;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);

    // The shot swings to the side and a blocker now covers the old eye but not the new boom.
    input.Desired.Position = {3, 0, 2};
    queries.Add({0, 0, -1}, -3.5, 8);
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.IsCut == true);
    CHECK(result.Pose.Position.X == 3);
    CHECK(result.Pose.Position.Z == 2);
}

TEST_CASE("Unavailable or malformed queries fail without changing state", "[camera][collision]")
{
    HalfSpaceQueries queries;
    CameraCollisionInput input = MakeInput(4);
    CameraCollisionState state;
    CameraCollisionResult result;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    const CameraCollisionState before = state;
    const CameraCollisionResult accepted = result;
    input.Desired.Position = {0, 0, 5};

    queries.ForcedStatus = CameraQueryStatus::Unavailable;
    CHECK(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::QueryUnavailable);
    queries.ForcedStatus = CameraQueryStatus::InvalidInput;
    CHECK(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::QueryUnavailable);
    queries.ForcedStatus = CameraQueryStatus::Success;
    queries.ShouldReturnMalformedFraction = true;
    CHECK(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::QueryUnavailable);
    CHECK(AreStatesEqual(state, before) == true);
    CHECK(result.Pose == accepted.Pose);

    // Malformed input: disabled parameters, nonfinite anchor, missing aspect.
    queries.ShouldReturnMalformedFraction = false;
    CameraCollisionInput disabled = input;
    disabled.Parameters.IsEnabled = false;
    CHECK(TrySolveCameraCollision(disabled, queries, state, result) == CameraStatus::InvalidInput);
    CameraCollisionInput noAspect = input;
    noAspect.ViewportAspect = 0;
    CHECK(TrySolveCameraCollision(noAspect, queries, state, result) == CameraStatus::InvalidInput);
    CameraCollisionInput nonfinite = input;
    nonfinite.AnchorWorld.X = math::Sqrt(-1.0);
    CHECK(TrySolveCameraCollision(nonfinite, queries, state, result) == CameraStatus::InvalidInput);
    CHECK(AreStatesEqual(state, before) == true);
}

TEST_CASE("Rig definitions validate collision parameters", "[camera][collision]")
{
    CameraRigDefinition definition{ .Collision = { .IsEnabled = true } };
    CHECK(ValidateCameraRigDefinition(definition) == CameraStatus::Success);
    definition.Collision.RecoveryHysteresis = -1;
    CHECK(ValidateCameraRigDefinition(definition) == CameraStatus::InvalidInput);
    definition.Collision = { .BodyRadius = math::Sqrt(-1.0F) };
    CHECK(ValidateCameraRigDefinition(definition) == CameraStatus::InvalidInput);
}

TEST_CASE("Rig definitions require finite, ordered region bounds", "[camera][collision]")
{
    CameraRigDefinition definition
    {
        .Collision =
        {
            .IsEnabled = true,
            .RegionBounds =
            {
                .IsEnabled = true,
                .MinimumWorld = {100'000'000, -1, 2},
                .MaximumWorld = {100'000'000.5, 1, 2},
            },
        },
    };
    CHECK(ValidateCameraRigDefinition(definition) == CameraStatus::Success);
    SECTION("Inverted limits are invalid even when disabled")
    {
        definition.Collision.RegionBounds.IsEnabled = false;
        definition.Collision.RegionBounds.MinimumWorld.Y = 2;
    }
    SECTION("Nonfinite corners are invalid")
    {
        definition.Collision.RegionBounds.MaximumWorld.Z = math::Sqrt(-1.0);
    }
    CHECK(ValidateCameraRigDefinition(definition) == CameraStatus::InvalidInput);
}

TEST_CASE("A blend that leaves the incoming region holds a revalidated eye", "[camera][collision][director]")
{
    HalfSpaceQueries queries;
    CameraDirector director;
    CameraRigRequest request{ .Definition = { .Lens = MakeLens(), .Collision = MakeParameters() } };
    CameraFrameInput frame
    {
        .DeltaSeconds = 0.0625,
        .CollisionQueriesOrNull = &queries,
        .ViewportAspect = WIDE_ASPECT,
    };
    CameraSample sample;
    CameraDirectorTrace trace;
    REQUIRE(director.SetBaseRig(request) == CameraStatus::Success);
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);

    request.Definition.Pose.Position.X = 4;
    request.Definition.Collision.RegionBounds = { .IsEnabled = true, .MaximumWorld = {1, 0, 0} };
    request.Transition = { .DurationSeconds = 0.25F, .Easing = CameraEasing::Linear };
    REQUIRE(director.SetBaseRig(request) == CameraStatus::Success);
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(trace.IsBlending == true);
    CHECK(trace.Collision.Candidate == CameraCollisionCandidate::Desired);
    CHECK(sample.Pose.Position.X == 1);

    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(trace.IsBlending == true);
    CHECK(trace.Collision.DesiredEyeWorld.X == 2);
    CHECK(trace.Collision.Candidate == CameraCollisionCandidate::HeldPose);
    CHECK(trace.CutReason == CameraCutReason::None);
    CHECK(sample.Pose.Position.X == 1);
}

TEST_CASE("A blend cannot enter a region along a path from an unconstrained eye", "[camera][collision][director]")
{
    HalfSpaceQueries queries;
    CameraDirector director;
    CameraRigRequest request{ .Definition = { .Pose = { .Position = {-2, 0, 0} }, .Lens = MakeLens() } };
    CameraFrameInput frame
    {
        .DeltaSeconds = 0.09375,
        .CollisionQueriesOrNull = &queries,
        .ViewportAspect = WIDE_ASPECT,
    };
    CameraSample sample;
    CameraDirectorTrace trace;
    REQUIRE(director.SetBaseRig(request) == CameraStatus::Success);
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    const CameraSample published = sample;
    trace.Collision.QueryCount = 77;

    // The 75% blend eye is inside at X = 1, but the path from X = -2 starts outside.
    request.Definition.Pose.Position.X = 2;
    request.Definition.Collision = MakeParameters();
    request.Definition.Collision.RegionBounds = { .IsEnabled = true, .MaximumWorld = {2, 0, 0} };
    request.Transition = { .DurationSeconds = 0.125F, .Easing = CameraEasing::Linear };
    REQUIRE(director.SetBaseRig(request) == CameraStatus::Success);
    CHECK(director.TryUpdate(frame, sample, &trace) == CameraStatus::NoValidPose);
    CHECK(sample == published);
    CHECK(director.GetPublished() == published);
    CHECK(trace.Collision.QueryCount == 77);

    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(trace.CutReason == CameraCutReason::Recovery);
    CHECK(sample.Pose.Position.X == 2);
}

TEST_CASE("Translation impulses cannot move a published eye out of its region", "[camera][collision][director]")
{
    HalfSpaceQueries queries;
    CameraDirector director;
    CameraRigRequest request{ .Definition = { .Lens = MakeLens(), .Collision = MakeParameters() } };
    request.Definition.Collision.RegionBounds = { .IsEnabled = true };
    REQUIRE(director.SetBaseRig(request) == CameraStatus::Success);
    REQUIRE(director.AddImpulse({ .EventId = 1, .DurationSeconds = 0.25F, .TranslationLocal = {1, 0, 0} }) ==
            CameraStatus::Success);
    const CameraFrameInput frame
    {
        .DeltaSeconds = 0.0625,
        .CollisionQueriesOrNull = &queries,
        .ViewportAspect = WIDE_ASPECT,
    };
    CameraSample sample;
    CameraDirectorTrace trace;
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(trace.IsEffectSuppressed == true);
    CHECK(sample.Pose.Position == math::Vector3d{});
    CHECK(queries.QueryCount == trace.Collision.QueryCount);
}

TEST_CASE("The director constrains collision rigs transactionally", "[camera][collision][director]")
{
    CameraDirector director;
    const CameraRigRequest request
    {
        .Definition =
        {
            .Recipe = CameraRecipe::Orbit,
            .Lens = MakeLens(),
            .Orbit = { .PivotOffset = {0, 1.5F, 0}, .ArmLength = 6 },
            .Collision = MakeParameters(),
        },
        .BindingId = PLAYER,
    };
    REQUIRE(director.SetBaseRig(request) == CameraStatus::Success);
    const CameraTargetSample targets[] = {{ .Position = {0, 0, 0}, .BindingId = PLAYER }};
    CameraFrameInput frame
    {
        .CurrentTick = 1,
        .DeltaSeconds = TICK_SECONDS,
        .Targets = targets,
    };
    CameraSample sample;
    CameraDirectorTrace trace;

    // A collision rig needs queries and a viewport aspect; failures publish nothing.
    CHECK(director.TryUpdate(frame, sample, &trace) == CameraStatus::QueryUnavailable);
    HalfSpaceQueries queries;
    frame.CollisionQueriesOrNull = &queries;
    CHECK(director.TryUpdate(frame, sample, &trace) == CameraStatus::InvalidInput);
    CHECK(director.HasPublished() == false);

    // A wall at z = 3 shortens the 6 m arm; the published sample and trace carry the constrained eye.
    frame.ViewportAspect = WIDE_ASPECT;
    queries.Add({0, 0, -1}, -3, 12);
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(trace.CutReason == CameraCutReason::FirstPublication);
    CHECK(trace.IsCollisionSolved == true);
    CHECK(trace.Collision.IsBoomCompressed == true);
    CHECK(trace.Collision.BlockerId == 12);
    CHECK(sample.Pose.Position.Z < 3 - trace.Collision.GuardRadius + TOLERANCE);
    CHECK(trace.Collision.DesiredEyeWorld.Z == 6);
    const CameraSample accepted = sample;

    // Anchor inside the wall with no candidate: NoValidPose preserves the publication; recovery then cuts.
    HalfSpaceQueries blocked;
    blocked.Add({0, 0, 1}, 10, 13);
    frame.CollisionQueriesOrNull = &blocked;
    frame.CurrentTick = 2;
    // The held eye is inside the blocked scene too.
    CHECK(director.TryUpdate(frame, sample, &trace) == CameraStatus::NoValidPose);
    CHECK(sample == accepted);
    CHECK(director.GetPublished() == accepted);
    frame.CollisionQueriesOrNull = &queries;
    frame.CurrentTick = 3;
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(trace.CutReason == CameraCutReason::Recovery);
    CHECK(sample.DiscontinuityRevision == accepted.DiscontinuityRevision + 1);

    // A blocker over the last safe eye while the control swings: a collision correction cut.
    frame.Control.Yaw = 0.8F;
    frame.CurrentTick = 4;
    HalfSpaceQueries swung;
    swung.Add({0, 0, -1}, -(sample.Pose.Position.Z - 0.05), 14);
    frame.CollisionQueriesOrNull = &swung;
    const uint64 revision = sample.DiscontinuityRevision;
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(trace.Collision.IsCut == true);
    CHECK(trace.CutReason == CameraCutReason::CollisionCorrection);
    CHECK(sample.DiscontinuityRevision == revision + 1);

    // Disabling collision publishes the unconstrained shot and reports no solve.
    CameraRigRequest free = request;
    free.Definition.Collision.IsEnabled = false;
    REQUIRE(director.SetBaseRig(free) == CameraStatus::Success);
    frame.CollisionQueriesOrNull = nullptr;
    frame.CurrentTick = 5;
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(trace.IsCollisionSolved == false);
}

TEST_CASE("Detours reserve every local check and propagate unavailable probes", "[camera][collision]")
{
    // Force the maximum-work sequence. Each movement hits, the waypoint fails its last sweep and
    // every local stop fails its overlap. Only the retained eye clears the final overlap.
    class BudgetQueries final : public CameraCollisionQueries
    {
    public:
        float64 Guard = 0;
        usize UnavailableAt = 0;
        mutable usize Count = 0;
        mutable usize Overlaps = 0;

        [[nodiscard]] uint64 GetSceneRevision() const noexcept override
        {
            return 1;
        }

        [[nodiscard]] CameraQueryStatus TrySweepSphere(const CameraSphereSweep& sweep,
                                                       CameraSweepResult& outResult) const noexcept override
        {
            ++Count;
            if (sweep.Radius != Guard || Count == UnavailableAt)
            {
                return CameraQueryStatus::Unavailable;
            }
            // The first candidate spends seven queries, then four for each alternate.
            const bool isMovement = Count == 2 || Count == 9 || Count == 13;
            const bool isWaypointReach = Count == 5;
            outResult = {};
            if (isMovement == true || isWaypointReach == true)
            {
                outResult = { .Outcome = CameraSweepOutcome::Hit, .Fraction = 0.5 };
            }
            return CameraQueryStatus::Success;
        }

        [[nodiscard]] CameraQueryStatus TryOverlapSphere(const CameraSphereOverlap& overlap,
                                                         CameraOverlapResult& outResult) const noexcept override
        {
            ++Count;
            if (overlap.Radius != Guard || Count == UnavailableAt)
            {
                return CameraQueryStatus::Unavailable;
            }
            ++Overlaps;
            outResult = { .IsOverlapping = Overlaps <= MAX_CAMERA_COLLISION_CANDIDATES };
            return CameraQueryStatus::Success;
        }
    };

    CameraCollisionInput input = MakeInput(4, MakeLens(2));
    input.Desired.Position.X = 1;
    input.Parameters.ShouldTryAlternateShoulder = true;
    input.Parameters.ShouldTryCenteredBoom = true;
    const CameraCollisionState start{ .IsPrimed = true, .SafeEyeWorld = {1, 0, 2} };
    BudgetQueries queries;
    REQUIRE(TryComputeCameraGuardRadius(input.Lens, input.ViewportAspect, input.Parameters, queries.Guard) ==
            CameraStatus::Success);
    REQUIRE(queries.Guard > static_cast<float64>(input.Parameters.BodyRadius));
    CameraCollisionState state = start;
    CameraCollisionResult result;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::HeldPose);
    CHECK(result.Pose.Position == start.SafeEyeWorld);
    CHECK(result.Detour == CameraDetourOutcome::AnchorPathBlocked);
    CHECK(result.QueryCount == queries.Count);
    CHECK(result.QueryCount == MAX_CAMERA_COLLISION_QUERIES);

    for (usize failure = 1; failure <= MAX_CAMERA_COLLISION_QUERIES; ++failure)
    {
        CAPTURE(failure);
        queries.Count = 0;
        queries.Overlaps = 0;
        queries.UnavailableAt = failure;
        state = start;
        CHECK(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::QueryUnavailable);
        CHECK(queries.Count == failure);
        CHECK(AreStatesEqual(state, start) == true);
        CHECK(result.Pose.Position == start.SafeEyeWorld);
        CHECK(result.QueryCount == MAX_CAMERA_COLLISION_QUERIES);
    }
}
