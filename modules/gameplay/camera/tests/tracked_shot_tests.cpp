#include "handheld_trace.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/physical_camera.hpp>
#include <ludus/gameplay/camera/tracked_shot.hpp>
#include <ludus/gameplay/camera/tracking.hpp>

#include <catch2/catch_test_macros.hpp>
#include <limits>

namespace
{
using namespace ludus::gameplay::camera;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint64;
using ludus::foundation::usize;
namespace math = ludus::foundation::math;

/// World units of position error admitted for scaled and rebased motion.
constexpr float64 POSITION_TOLERANCE = 1e-5;
/// Same, far from the World origin, where float64 itself resolves about 1e-4 units.
constexpr float64 FAR_POSITION_TOLERANCE = 5e-4;
constexpr float64 LARGE_ORIGIN = 1e12;
constexpr float32 ANGLE_TOLERANCE_RADIANS = 1e-3F;
constexpr float32 QUARTER_TURN = math::kPiF * 0.5F;
constexpr float64 BODY_RADIUS = static_cast<float64>(DEFAULT_CAMERA_BODY_RADIUS);
constexpr uint64 FRAME_US = 10000;
constexpr float64 FRAME_SECONDS = 0.01;

math::Quaternion MakeTurn(math::Vector3 axis, float32 radians = QUARTER_TURN)
{
    math::Quaternion rotation;
    REQUIRE(math::TryFromAxisAngle(axis, radians, rotation) == math::MathStatus::Success);
    return rotation;
}

/// Drives one shot with successive handheld poses 10 ms apart.
struct Operator final
{
    TrackedShot Shot{};
    CameraSample Tracked{};
    CameraSample View{};
    uint64 TimeUs = 0;

    explicit Operator(const CameraPose& start = {})
    {
        Tracked.Pose = start;
        Tracked.Lens = { .Projection = CameraProjection::PerspectiveInfinite, .NearPlane = 0.1F };
        Tracked.OutputId = 2;
        REQUIRE(Shot.Start(Tracked, TimeUs) == CameraStatus::Success);
        View = Shot.GetShot();
    }

    void Move(math::Vector3d step, math::Quaternion turn = {})
    {
        Tracked.Pose.Position = Tracked.Pose.Position + step;
        REQUIRE(math::TryNormalize(Tracked.Pose.Orientation * turn, Tracked.Pose.Orientation) ==
                math::MathStatus::Success);
        TimeUs += FRAME_US;
        REQUIRE(Shot.Evaluate(Tracked, { .TimeUs = TimeUs }, View) == CameraStatus::Success);
    }
};

/// A wall with its surface at X = Plane, seen from smaller X, and an optional floor at Y = Floor.
class Walls final : public CameraCollisionQueries
{
public:
    float64 Plane = 0;
    float64 Floor = -std::numeric_limits<float64>::max();
    bool IsAvailable = true;

    [[nodiscard]] uint64 GetSceneRevision() const noexcept override
    {
        return 1;
    }

    [[nodiscard]] CameraQueryStatus TrySweepSphere(const CameraSphereSweep& sweep,
                                                   CameraSweepResult& outResult) const noexcept override
    {
        if (IsAvailable == false)
        {
            return CameraQueryStatus::Unavailable;
        }
        CameraSweepResult result;
        const auto test = [&](float64 distance, float64 approach, math::Vector3d normal) {
            const float64 gap = distance - sweep.Radius;
            if (gap < 0)
            {
                result = { .Outcome = CameraSweepOutcome::StartedOverlapping, .Fraction = 0 };
            }
            else if (approach > gap && gap / approach < result.Fraction)
            {
                result =
                {
                    .Outcome = CameraSweepOutcome::Hit,
                    .Fraction = gap / approach,
                    .HasNormal = true,
                    .NormalWorld = normal,
                };
            }
        };
        test(Plane - sweep.StartWorld.X, sweep.TranslationWorld.X, {-1, 0, 0});
        test(sweep.StartWorld.Y - Floor, -sweep.TranslationWorld.Y, {0, 1, 0});
        outResult = result;
        return CameraQueryStatus::Success;
    }

    [[nodiscard]] CameraQueryStatus TryOverlapSphere(const CameraSphereOverlap&,
                                                     CameraOverlapResult&) const noexcept override
    {
        return CameraQueryStatus::Unavailable;
    }
};
} // namespace

TEST_CASE("A tracked shot passes handheld motion through unchanged by default")
{
    TrackingBinding binding;
    binding.Start.Pose = {{3, 4, 5}, MakeTurn({0, 1, 0})};
    TrackedCamera camera;
    TrackedShot shot;
    CameraSample tracked;
    CameraSample view;
    REQUIRE(camera.Start(binding, testing::MakeHandheldSample(0)) == CameraStatus::Success);
    REQUIRE(shot.Start(camera.GetView(), 0) == CameraStatus::Success);
    for (usize i = 1; i < testing::HANDHELD_SAMPLE_COUNT; ++i)
    {
        const TrackingSample sample = testing::MakeHandheldSample(i);
        REQUIRE(camera.Submit(sample) == CameraStatus::Success);
        REQUIRE(camera.Present({1, sample.CaptureUs}, tracked) == CameraStatus::Success);
        REQUIRE(shot.Evaluate(tracked, { .TimeUs = sample.CaptureUs }, view) == CameraStatus::Success);
        REQUIRE(math::Distance(view.Pose.Position, tracked.Pose.Position) < 1e-12);
        REQUIRE(math::SameRotation(view.Pose.Orientation, tracked.Pose.Orientation, ANGLE_TOLERANCE_RADIANS) == true);
        REQUIRE(view.OutputId == tracked.OutputId);
    }
}

TEST_CASE("Ten times the motion scales travel and leaves rotation alone, at any render origin")
{
    for (const float64 origin : {0.0, LARGE_ORIGIN})
    {
        const float64 tolerance = origin == 0 ? POSITION_TOLERANCE : FAR_POSITION_TOLERANCE;
        const CameraPose start{{origin, 4, 5}, MakeTurn({0, 1, 0})};
        Operator rig(start);
        rig.Move({0.25, 0, 0});
        CHECK(math::Distance(rig.View.Pose.Position, {origin + 0.25, 4, 5}) < tolerance);

        const CameraPose before = rig.View.Pose;
        REQUIRE(rig.Shot.SetMotion({ .Scale = 10 }) == CameraStatus::Success);
        rig.Move({});
        CHECK(rig.View.Pose == before);
        rig.Move({0.5, 0.1, 0}, MakeTurn({1, 0, 0}));
        CHECK(math::Distance(rig.View.Pose.Position, {origin + 5.25, 5, 5}) < tolerance);
        CHECK(math::SameRotation(rig.View.Pose.Orientation,
                                 start.Orientation * MakeTurn({1, 0, 0}),
                                 ANGLE_TOLERANCE_RADIANS) == true);
        CHECK(rig.View.DiscontinuityRevision == 0);

        // A renderer that moves its origin subtracts it from the same float64 position.
        const math::Vector3d renderOrigin{origin + 1, 2, 3};
        const math::Vector3d relative = rig.View.Pose.Position - renderOrigin;
        CHECK(math::Distance(relative, {4.25, 3, 2}) < tolerance);
        rig.Move({-0.5, -0.1, 0});
        CHECK(math::Distance(rig.View.Pose.Position, before.Position) < tolerance);
    }
}

TEST_CASE("Clutching walks the operator back without moving the shot, over and over")
{
    Operator rig;
    REQUIRE(rig.Shot.SetMotion({ .Scale = 10 }) == CameraStatus::Success);
    constexpr usize PASSES = 20;
    for (usize pass = 1; pass <= PASSES; ++pass)
    {
        rig.Move({0, 0, -0.5});
        const CameraPose held = rig.View.Pose;
        CHECK(math::Distance(held.Position, {0, 0, -5.0 * static_cast<float64>(pass)}) < POSITION_TOLERANCE);
        rig.Shot.HoldClutch();
        rig.Move({0, 0, 0.25});
        CHECK(rig.View.Pose == held);
        rig.Move({0, 0, 0.25});
        CHECK(rig.View.Pose == held);
        REQUIRE(rig.Shot.ReleaseClutch() == CameraStatus::Success);
        rig.Move({0, 0.01, 0.01});
        CHECK(rig.View.Pose == held);
        rig.Move({0, -0.01, -0.01});
        rig.Move({0, 0.01, 0.01});
        CHECK(math::Distance(rig.View.Pose.Position, held.Position) < POSITION_TOLERANCE);
    }
    CHECK(rig.View.DiscontinuityRevision == 0);
}

TEST_CASE("Turning while clutched keeps the framing and re-aims later travel with the shot")
{
    Operator rig;
    rig.Shot.HoldClutch();
    rig.Move({3, 0, 1}, MakeTurn({0, 1, 0}));
    REQUIRE(rig.Shot.ReleaseClutch() == CameraStatus::Success);
    rig.Move({});
    CHECK(rig.View.Pose == CameraPose{});
    // The device now faces -X, so a step that way is a step forward in the shot.
    rig.Move({-1, 0, 0});
    CHECK(math::Distance(rig.View.Pose.Position, {0, 0, -1}) < POSITION_TOLERANCE);
}

TEST_CASE("Losing tracking while clutched refuses the release until tracking resumes")
{
    Operator rig;
    rig.Move({1, 0, 0});
    const CameraPose held = rig.View.Pose;
    rig.Shot.HoldClutch();
    rig.Shot.LoseTracking();
    CHECK(rig.Shot.ReleaseClutch() == CameraStatus::NoValidPose);
    CHECK(rig.Shot.IsClutched() == true);
    CHECK(rig.Shot.Evaluate(rig.Tracked, { .TimeUs = rig.TimeUs }, rig.View) == CameraStatus::NoValidPose);
    CHECK(rig.View.Pose == held);

    REQUIRE(rig.Shot.Resume() == CameraStatus::Success);
    rig.Move({50, 0, 0}, MakeTurn({0, 1, 0}));
    CHECK(rig.View.Pose == held);
    REQUIRE(rig.Shot.ReleaseClutch() == CameraStatus::Success);
    rig.Move({1, 1, 1});
    CHECK(rig.View.Pose == held);

    // Loss without a clutch also continues from the held framing.
    rig.Shot.LoseTracking();
    REQUIRE(rig.Shot.Resume() == CameraStatus::Success);
    rig.Move({-20, 3, 0});
    CHECK(rig.View.Pose == held);
    CHECK(rig.View.DiscontinuityRevision == 0);
}

TEST_CASE("Only a teleport cuts, and it becomes the new starting view")
{
    Operator rig;
    rig.Move({1, 0, 0});
    REQUIRE(rig.Shot.Recenter() == CameraStatus::Success);
    const CameraPose centered = rig.View.Pose;
    rig.Move({});
    CHECK(rig.View.Pose == centered);
    CHECK(rig.View.DiscontinuityRevision == 0);

    const CameraPose destination{{100, 20, -30}, MakeTurn({0, 1, 0})};
    REQUIRE(rig.Shot.Teleport(destination) == CameraStatus::Success);
    rig.Move({0.5, 0, 0});
    CHECK(rig.View.Pose == destination);
    CHECK(rig.View.DiscontinuityRevision == 1);
    rig.Move({0, 0, -1});
    CHECK(math::Distance(rig.View.Pose.Position, {99, 20, -30}) < POSITION_TOLERANCE);
    CHECK(rig.View.DiscontinuityRevision == 1);

    CameraPose invalid = destination;
    invalid.Position.X = std::numeric_limits<float64>::infinity();
    const CameraSample kept = rig.Shot.GetShot();
    CHECK(rig.Shot.Teleport(invalid) == CameraStatus::InvalidInput);
    CHECK(rig.Shot.GetShot() == kept);
}

TEST_CASE("Locked axes keep their value in the starting view's frame across clutching")
{
    // The starting view faces +X, so its right is +Z.
    const CameraPose start{{0, 2, 0}, MakeTurn({0, 1, 0}, -QUARTER_TURN)};
    Operator rig(start);
    SECTION("A dolly follows only the starting forward axis")
    {
        REQUIRE(rig.Shot.SetMotion({ .Scale = 2, .Locks = { .IsRightLocked = true, .IsUpLocked = true } }) ==
                CameraStatus::Success);
        rig.Move({1, 0.3, -0.4});
        CHECK(math::Distance(rig.View.Pose.Position, {2, 2, 0}) < POSITION_TOLERANCE);
        // Aim elsewhere, then clutch. The line stays where it was.
        rig.Move({}, MakeTurn({0, 1, 0}, 0.5F));
        rig.Shot.HoldClutch();
        rig.Move({-1, 0.2, 0.2});
        REQUIRE(rig.Shot.ReleaseClutch() == CameraStatus::Success);
        rig.Move({});
        rig.Move({1, -0.3, 0.7});
        CHECK(math::Distance(rig.View.Pose.Position, {4, 2, 0}) < POSITION_TOLERANCE);
    }
    SECTION("A roll lock keeps the horizon while pan and tilt follow")
    {
        REQUIRE(rig.Shot.SetMotion({ .Locks = { .IsRollLocked = true } }) == CameraStatus::Success);
        const math::Quaternion aim = MakeTurn({0, 1, 0}, 0.4F) * MakeTurn({1, 0, 0}, 0.3F);
        rig.Move({}, aim * MakeTurn({0, 0, 1}, 0.2F));
        CHECK(math::SameRotation(rig.View.Pose.Orientation, start.Orientation * aim, ANGLE_TOLERANCE_RADIANS) == true);
        CHECK(math::Abs(math::Rotate(rig.View.Pose.Orientation, {1, 0, 0}).Y) < ANGLE_TOLERANCE_RADIANS);
    }
    SECTION("Pan and tilt locks keep the angle at which they were set")
    {
        const math::Quaternion aim = MakeTurn({0, 1, 0}, 0.4F) * MakeTurn({1, 0, 0}, 0.3F);
        rig.Move({}, aim);
        REQUIRE(rig.Shot.SetMotion(
        {
            .Locks =
            {
                .IsPanLocked = true,
                .IsTiltLocked = true,
            },
        }) == CameraStatus::Success);
        rig.Move({});
        CHECK(math::SameRotation(rig.View.Pose.Orientation, start.Orientation * aim, ANGLE_TOLERANCE_RADIANS) == true);
        rig.Move({1, 0, 0}, MakeTurn({0, 1, 0}, 0.3F) * MakeTurn({1, 0, 0}, 0.2F));
        const math::Vector3 forward = math::Rotate(rig.View.Pose.Orientation, {0, 0, -1});
        const math::Vector3 expected = math::Rotate(start.Orientation * aim, {0, 0, -1});
        CHECK(math::Length(forward - expected) < ANGLE_TOLERANCE_RADIANS);
    }
    SECTION("Looking straight up with a lock holds the last aim instead of spinning")
    {
        REQUIRE(rig.Shot.SetMotion({ .Locks = { .IsRollLocked = true } }) == CameraStatus::Success);
        rig.Move({}, MakeTurn({1, 0, 0}));
        CHECK(rig.View.Pose.Orientation == start.Orientation);
    }
    SECTION("All three turns locked keep the orientation exactly")
    {
        REQUIRE(rig.Shot.SetMotion(
        {
            .Locks = { .IsPanLocked = true, .IsTiltLocked = true, .IsRollLocked = true },
        }) == CameraStatus::Success);
        rig.Move({0, 1, 0}, MakeTurn({0.2F, 1, 0.4F}, 1));
        CHECK(rig.View.Pose.Orientation == start.Orientation);
        CHECK(math::Distance(rig.View.Pose.Position, {0, 3, 0}) < POSITION_TOLERANCE);
    }
}

TEST_CASE("Invalid controls keep the previous motion and framing")
{
    Operator rig;
    REQUIRE(rig.Shot.SetMotion({ .Scale = 10 }) == CameraStatus::Success);
    rig.Move({1, 0, 0});
    const CameraSample kept = rig.Shot.GetShot();
    constexpr float64 INFINITE = std::numeric_limits<float64>::infinity();
    for (const float64 scale : {0.0, -1.0, MAX_SHOT_MOTION_SCALE * 2, INFINITE})
    {
        CHECK(rig.Shot.SetMotion({ .Scale = scale }) == CameraStatus::InvalidInput);
    }
    for (const float32 halfLife : {-0.1F, MAX_SHOT_STABILIZATION_HALF_LIFE_SECONDS * 2})
    {
        CHECK(rig.Shot.SetMotion({ .StabilizationHalfLifeSeconds = halfLife }) == CameraStatus::InvalidInput);
    }
    CHECK(rig.Shot.GetMotion().Scale == 10);
    CHECK(rig.Shot.Evaluate(rig.Tracked, { .TimeUs = rig.TimeUs - 1 }, rig.View) == CameraStatus::InvalidInput);
    CameraSample invalid = rig.Tracked;
    invalid.Pose.Orientation = {0, 0, 0, 0};
    CHECK(rig.Shot.Evaluate(invalid, { .TimeUs = rig.TimeUs }, rig.View) == CameraStatus::InvalidInput);
    CHECK(rig.Shot.GetShot() == kept);

    TrackedShot unstarted;
    PhysicalCameraDiagnostic diagnostic;
    CHECK(unstarted.Evaluate(rig.Tracked, {}, rig.View) == CameraStatus::StaleHandle);
    CHECK(unstarted.ReleaseClutch() == CameraStatus::StaleHandle);
    CHECK(unstarted.Recenter() == CameraStatus::StaleHandle);
    CHECK(unstarted.Teleport({}) == CameraStatus::StaleHandle);
    CHECK(unstarted.Resume() == CameraStatus::StaleHandle);
    CHECK(unstarted.SetLens({}, 1, diagnostic) == CameraStatus::StaleHandle);
}

TEST_CASE("The physical lens changes framing and optics, and a refused value keeps the last lens")
{
    CameraSample start;
    start.Lens = { .Projection = CameraProjection::PerspectiveInfinite, .NearPlane = 0.1F };
    TrackedShot shot;
    REQUIRE(shot.Start(start, 0) == CameraStatus::Success);
    PhysicalCameraSettings settings;
    settings.Lens =
    {
        .Authority = CameraFieldOfViewAuthority::FocalLength,
        .VerticalFov = 0,
        .FocalLengthMillimetres = 50,
        .FNumber = 2,
        .FocusDistance = 3,
    };
    settings.Exposure = { .Policy = CameraExposurePolicy::Manual, .ManualExposureValue100 = 9 };
    settings.Effects.DepthOfField = CameraEffectPolicy::Physical;
    PhysicalCameraDiagnostic diagnostic;
    REQUIRE(shot.SetLens(settings, DEFAULT_CAMERA_VIEWPORT_ASPECT, diagnostic) == CameraStatus::Success);
    const CameraSample accepted = shot.GetShot();
    constexpr float32 FIFTY_MILLIMETRE_FOV_DEGREES = 26.99F;
    CHECK(math::Abs(math::RadiansToDegrees(accepted.Lens.VerticalFov) - FIFTY_MILLIMETRE_FOV_DEGREES) < 0.01F);
    CHECK(math::Abs(accepted.Optics.ApertureDiameter - 0.025F) < 1e-6F);
    CHECK(accepted.Optics.FocusDistance == 3);
    CHECK(accepted.Optics.ExposureValue100 == 9);
    CHECK(accepted.Optics.ExposureSource == CameraExposureSource::Camera);
    CHECK(accepted.Lens.NearPlane == start.Lens.NearPlane);

    SECTION("Aperture")
    {
        settings.Lens.FNumber = 0;
        CHECK(shot.SetLens(settings, DEFAULT_CAMERA_VIEWPORT_ASPECT, diagnostic) == CameraStatus::InvalidInput);
        CHECK(diagnostic.Setting == PhysicalCameraSetting::FNumber);
    }
    SECTION("Focus")
    {
        settings.Lens.FocusDistance = -1;
        CHECK(shot.SetLens(settings, DEFAULT_CAMERA_VIEWPORT_ASPECT, diagnostic) == CameraStatus::InvalidInput);
        CHECK(diagnostic.Setting == PhysicalCameraSetting::FocusDistance);
    }
    SECTION("Exposure")
    {
        settings.Exposure.ManualExposureValue100 = MAX_CAMERA_EXPOSURE_VALUE_100 * 2;
        CHECK(shot.SetLens(settings, DEFAULT_CAMERA_VIEWPORT_ASPECT, diagnostic) != CameraStatus::Success);
        CHECK(diagnostic.Setting == PhysicalCameraSetting::ManualExposureValue100);
    }
    CHECK(shot.GetShot() == accepted);
    CameraSample view;
    REQUIRE(shot.Evaluate(start, { .TimeUs = 1 }, view) == CameraStatus::Success);
    CHECK(view.Lens == accepted.Lens);
    CHECK(view.Optics == accepted.Optics);
}

TEST_CASE("A blocked shot stops at the wall, slides along it and leaves without undoing blocked travel twice")
{
    Operator rig;
    Walls walls;
    walls.Plane = 1;
    const auto move = [&](math::Vector3d step) {
        rig.Tracked.Pose.Position = rig.Tracked.Pose.Position + step;
        rig.TimeUs += FRAME_US;
        return rig.Shot.Evaluate(rig.Tracked,
                                 { .TimeUs = rig.TimeUs, .ViewportAspect = 1, .CollisionOrNull = &walls },
                                 rig.View);
    };
    REQUIRE(rig.Shot.SetMotion({ .IsCollisionEnabled = true }) == CameraStatus::Success);

    SECTION("Slide")
    {
        REQUIRE(move({0.25, 0, 0}) == CameraStatus::Success);
        CHECK(rig.Shot.GetContact() == ShotContact::Clear);
        CHECK(rig.View.Pose.Position.X == 0.25);
        REQUIRE(move({3, 0, -2}) == CameraStatus::Success);
        CHECK(rig.Shot.GetContact() == ShotContact::Blocked);
        CHECK(rig.View.Pose.Position.X < walls.Plane - BODY_RADIUS);
        CHECK(rig.View.Pose.Position.X > walls.Plane - BODY_RADIUS - 0.25);
        CHECK(math::Abs(rig.View.Pose.Position.Z + 2) < POSITION_TOLERANCE);
        // Returning the device to its mark returns the shot.
        REQUIRE(move({-3.25, 0, 2}) == CameraStatus::Success);
        CHECK(rig.Shot.GetContact() == ShotContact::Clear);
        CHECK(math::Length(rig.View.Pose.Position) < POSITION_TOLERANCE);
    }
    SECTION("Recentering at the wall drops the blocked travel")
    {
        REQUIRE(move({3, 0, 0}) == CameraStatus::Success);
        const CameraPose held = rig.View.Pose;
        REQUIRE(rig.Shot.Recenter() == CameraStatus::Success);
        REQUIRE(move({}) == CameraStatus::Success);
        CHECK(math::Distance(rig.View.Pose.Position, held.Position) < POSITION_TOLERANCE);
        REQUIRE(move({-0.25, 0, 0}) == CameraStatus::Success);
        CHECK(math::Distance(rig.View.Pose.Position, held.Position - math::Vector3d{0.25, 0, 0}) < POSITION_TOLERANCE);
    }
    SECTION("A corner stops both axes")
    {
        walls.Floor = -1;
        REQUIRE(move({3, -3, 0}) == CameraStatus::Success);
        CHECK(rig.View.Pose.Position.X < walls.Plane - BODY_RADIUS);
        CHECK(rig.View.Pose.Position.Y > walls.Floor + BODY_RADIUS);
        REQUIRE(move({3, -3, 0}) == CameraStatus::Success);
        CHECK(rig.View.Pose.Position.X < walls.Plane - BODY_RADIUS);
        CHECK(rig.View.Pose.Position.Y > walls.Floor + BODY_RADIUS);
    }
    SECTION("A camera inside a wall can turn but not travel")
    {
        walls.Plane = 0;
        REQUIRE(move({-1, 0, 0}) == CameraStatus::Success);
        CHECK(rig.Shot.GetContact() == ShotContact::StartedInside);
        CHECK(rig.View.Pose.Position == math::Vector3d{});
        REQUIRE(rig.Shot.SetMotion({}) == CameraStatus::Success);
        REQUIRE(move({-1, 0, 0}) == CameraStatus::Success);
        CHECK(rig.Shot.GetContact() == ShotContact::Clear);
        CHECK(math::Distance(rig.View.Pose.Position, {-1, 0, 0}) < POSITION_TOLERANCE);
    }
    SECTION("Without an answer the shot holds")
    {
        walls.IsAvailable = false;
        const CameraSample kept = rig.Shot.GetShot();
        CHECK(move({0.1, 0, 0}) == CameraStatus::QueryUnavailable);
        CHECK(rig.Shot.GetShot() == kept);
        CHECK(rig.Shot.Evaluate(rig.Tracked, { .TimeUs = rig.TimeUs }, rig.View) == CameraStatus::QueryUnavailable);
        CHECK(rig.View == kept);
    }
}

TEST_CASE("Stabilization keeps its history through a continuous rebase and drops it on a cut")
{
    constexpr float32 HALF_LIFE = 0.1F;
    constexpr float64 SPEED = 1.0;
    constexpr float64 STEP = SPEED * FRAME_SECONDS;
    const float64 steadyTrail = static_cast<float64>(HALF_LIFE) / math::Log(2.0) * SPEED;
    Operator rig;
    REQUIRE(rig.Shot.SetMotion({ .StabilizationHalfLifeSeconds = HALF_LIFE }) == CameraStatus::Success);
    constexpr usize SETTLING_FRAMES = 300;
    for (usize i = 0; i < SETTLING_FRAMES; ++i)
    {
        rig.Move({STEP, 0, 0});
    }
    CHECK(math::Abs(rig.Tracked.Pose.Position.X - rig.View.Pose.Position.X - steadyTrail) < POSITION_TOLERANCE);

    SECTION("Recenter and scale changes keep the camera's speed")
    {
        const float64 before = rig.View.Pose.Position.X;
        REQUIRE(rig.Shot.Recenter() == CameraStatus::Success);
        REQUIRE(rig.Shot.SetMotion({ .Scale = 1, .StabilizationHalfLifeSeconds = HALF_LIFE }) == CameraStatus::Success);
        rig.Move({STEP, 0, 0});
        CHECK(math::Abs(rig.View.Pose.Position.X - before - STEP) < POSITION_TOLERANCE);
        CHECK(rig.View.DiscontinuityRevision == 0);
    }
    SECTION("Turning stabilization off keeps the framing")
    {
        const float64 before = rig.View.Pose.Position.X;
        REQUIRE(rig.Shot.SetMotion({}) == CameraStatus::Success);
        rig.Move({});
        CHECK(rig.View.Pose.Position.X == before);
    }
    SECTION("A clutch leaves nothing trailing")
    {
        rig.Shot.HoldClutch();
        const CameraPose held = rig.View.Pose;
        rig.Move({-1, 0, 0});
        REQUIRE(rig.Shot.ReleaseClutch() == CameraStatus::Success);
        rig.Move({});
        rig.Move({});
        CHECK(rig.View.Pose == held);
    }
    SECTION("A teleport lands exactly")
    {
        const CameraPose destination{{50, 1, 2}, {}};
        REQUIRE(rig.Shot.Teleport(destination) == CameraStatus::Success);
        rig.Move({});
        rig.Move({});
        CHECK(rig.View.Pose == destination);
        CHECK(rig.View.DiscontinuityRevision == 1);
    }
}

namespace
{
/// Positions and orientations the recorded trace produces at one stabilization setting and frame step.
struct Path final
{
    ludus::foundation::StaticArray<CameraPose, testing::HANDHELD_SAMPLE_COUNT> Poses{};
    ludus::foundation::StaticArray<uint64, testing::HANDHELD_SAMPLE_COUNT> TimesUs{};
};

/// Evaluate every `stride`-th recorded sample; the others stay at their defaults.
void Replay(float32 halfLife, usize stride, Path& outPath)
{
    TrackedCamera camera;
    TrackedShot shot;
    REQUIRE(camera.Start({}, testing::MakeHandheldSample(0)) == CameraStatus::Success);
    REQUIRE(shot.Start(camera.GetView(), 0) == CameraStatus::Success);
    REQUIRE(shot.SetMotion({ .StabilizationHalfLifeSeconds = halfLife }) == CameraStatus::Success);
    for (usize i = stride; i < testing::HANDHELD_SAMPLE_COUNT; i += stride)
    {
        const TrackingSample sample = testing::MakeHandheldSample(i);
        CameraSample tracked;
        CameraSample view;
        REQUIRE(camera.Submit(sample) == CameraStatus::Success);
        REQUIRE(camera.Present({1, sample.CaptureUs}, tracked) == CameraStatus::Success);
        REQUIRE(shot.Evaluate(tracked, { .TimeUs = sample.CaptureUs }, view) == CameraStatus::Success);
        outPath.Poses[i] = view.Pose;
        outPath.TimesUs[i] = sample.CaptureUs;
    }
}

/// Root mean square distance and angle from a smooth path.
struct Shake final
{
    float64 Metres = 0;
    float64 Radians = 0;
};

/// Samples on each side of the local fit: 0.1 s, so motion slower than about 4 Hz counts as the deliberate move.
constexpr usize SHAKE_HALF_WINDOW = 10;

/// Measure what a local quadratic fit leaves. Unlike an average, the fit follows the operator's acceleration, and its
/// centred window adds no delay. Thanks to A. Savitzky and M. J. E. Golay, "Smoothing and Differentiation of Data by
/// Simplified Least Squares Procedures", Analytical Chemistry 36(8), 1964, pp. 1627-1639,
/// https://doi.org/10.1021/ac60214a047, for the fit as one fixed set of weights.
Shake MeasureShake(const Path& path)
{
    constexpr float64 HALF = static_cast<float64>(SHAKE_HALF_WINDOW);
    constexpr float64 WEIGHT_SCALE = 3.0 / ((2 * HALF - 1) * (2 * HALF + 1) * (2 * HALF + 3));
    Shake shake;
    usize count = 0;
    for (usize i = SHAKE_HALF_WINDOW; i + SHAKE_HALF_WINDOW < testing::HANDHELD_SAMPLE_COUNT; ++i)
    {
        math::Vector3d position;
        math::Vector3 turn;
        for (usize j = 0; j <= 2 * SHAKE_HALF_WINDOW; ++j)
        {
            const float64 offset = static_cast<float64>(j) - HALF;
            const float64 weight = WEIGHT_SCALE * (3 * HALF * HALF + 3 * HALF - 1 - 5 * offset * offset);
            const CameraPose& neighbour = path.Poses[i + j - SHAKE_HALF_WINDOW];
            position = position + neighbour.Position * weight;
            turn = turn + math::ToRotationVector(math::Conjugate(path.Poses[i].Orientation) * neighbour.Orientation) *
                              static_cast<float32>(weight);
        }
        shake.Metres += math::LengthSquared(path.Poses[i].Position - position);
        shake.Radians += static_cast<float64>(math::LengthSquared(turn));
        ++count;
    }
    shake.Metres = math::Sqrt(shake.Metres / static_cast<float64>(count));
    shake.Radians = math::Sqrt(shake.Radians / static_cast<float64>(count));
    return shake;
}

/// Delay in milliseconds at which the raw path best matches the stabilized one.
float64 MeasureLagMilliseconds(const Path& raw, const Path& stabilized)
{
    constexpr usize MAX_LAG_MILLISECONDS = 400;
    constexpr usize SKIPPED_SAMPLES = 60;
    float64 best = std::numeric_limits<float64>::max();
    float64 lag = 0;
    for (usize candidate = 0; candidate <= MAX_LAG_MILLISECONDS; ++candidate)
    {
        float64 error = 0;
        usize source = 0;
        for (usize i = SKIPPED_SAMPLES; i < testing::HANDHELD_SAMPLE_COUNT; ++i)
        {
            const uint64 timeUs = stabilized.TimesUs[i] - candidate * 1000;
            while (raw.TimesUs[source + 1] < timeUs)
            {
                ++source;
            }
            const float64 weight = static_cast<float64>(timeUs - raw.TimesUs[source]) /
                                   static_cast<float64>(raw.TimesUs[source + 1] - raw.TimesUs[source]);
            const math::Vector3d delayed =
                raw.Poses[source].Position + (raw.Poses[source + 1].Position - raw.Poses[source].Position) * weight;
            error += math::LengthSquared(stabilized.Poses[i].Position - delayed);
        }
        if (error < best)
        {
            best = error;
            lag = static_cast<float64>(candidate);
        }
    }
    return lag;
}
} // namespace

TEST_CASE("Stabilization trades measured shake for measured lag on a recorded handheld move")
{
    constexpr float64 MILLIMETRES_PER_METRE = 1000;
    /// Expected values in docs/architecture/virtual-camera.md#choose-stabilization.
    struct Expectation final
    {
        float32 HalfLifeSeconds = 0;
        float64 ShakeMillimetres = 0;
        float64 ShakeDegrees = 0;
        float64 LagMilliseconds = 0;
    };
    constexpr Expectation EXPECTATIONS[]{
        {0, 0.230, 0.160, 0},
        {0.025F, 0.088, 0.064, 36},
        {0.05F, 0.064, 0.036, 72},
        {0.1F, 0.051, 0.019, 141},
        {0.2F, 0.039, 0.010, 262},
    };
    constexpr float64 SHAKE_TOLERANCE = 0.002;
    constexpr float64 LAG_TOLERANCE_MILLISECONDS = 3;
    Path raw;
    Replay(0, 1, raw);
    for (const Expectation& expectation : EXPECTATIONS)
    {
        CAPTURE(expectation.HalfLifeSeconds);
        Path stabilized;
        Replay(expectation.HalfLifeSeconds, 1, stabilized);
        const Shake shake = MeasureShake(stabilized);
        CHECK(math::Abs(shake.Metres * MILLIMETRES_PER_METRE - expectation.ShakeMillimetres) < SHAKE_TOLERANCE);
        CHECK(math::Abs(math::RadiansToDegrees(shake.Radians) - expectation.ShakeDegrees) < SHAKE_TOLERANCE);
        CHECK(math::Abs(MeasureLagMilliseconds(raw, stabilized) - expectation.LagMilliseconds) <
              LAG_TOLERANCE_MILLISECONDS);
    }
}

TEST_CASE("Stabilized framing agrees between presentation rates")
{
    constexpr float32 HALF_LIFE = 0.1F;
    constexpr usize STRIDE = 4;
    constexpr float64 MAX_DISTANCE_METRES = 5e-4;
    constexpr float32 MAX_ANGLE_RADIANS = 2e-3F;
    Path fast;
    Path slow;
    Replay(HALF_LIFE, 1, fast);
    Replay(HALF_LIFE, STRIDE, slow);
    for (usize i = STRIDE; i < testing::HANDHELD_SAMPLE_COUNT; i += STRIDE)
    {
        REQUIRE(math::Distance(fast.Poses[i].Position, slow.Poses[i].Position) < MAX_DISTANCE_METRES);
        REQUIRE(math::SameRotation(fast.Poses[i].Orientation, slow.Poses[i].Orientation, MAX_ANGLE_RADIANS) == true);
    }
}
