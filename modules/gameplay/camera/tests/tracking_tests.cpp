#include <ludus/foundation/math/precision.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/tracking.hpp>

#include <catch2/catch_test_macros.hpp>
#include <limits>

namespace
{
using namespace ludus::gameplay::camera;
using ludus::foundation::float64;
using ludus::foundation::uint64;
namespace math = ludus::foundation::math;
constexpr float64 POSITION_TOLERANCE = 1e-5;
constexpr float64 LARGE_ORIGIN = 1e12;

math::Quaternion MakeTurn(math::Vector3 axis)
{
    math::Quaternion rotation;
    REQUIRE(math::TryFromAxisAngle(axis, math::kPiF * 0.5F, rotation) == math::MathStatus::Success);
    return rotation;
}

TEST_CASE("Tracked camera preserves the shot, rotates each local axis and scales only displacement")
{
    const math::Quaternion yaw = MakeTurn({0, 1, 0});
    TrackingBinding binding;
    binding.Start.Pose = {{3, 4, 5}, yaw};
    binding.UnitsPerMetre = 10;
    TrackedCamera camera;
    for (const math::Vector3d axis : {math::Vector3d{1, 0, 0}, math::Vector3d{0, 1, 0}, math::Vector3d{0, 0, 1}})
    {
        REQUIRE(camera.Start(binding, {}) == CameraStatus::Success);
        CameraSample view;
        REQUIRE(camera.Present({1, 0}, view) == CameraStatus::Success);
        CHECK(view.Pose == binding.Start.Pose);
        CHECK(view.Lens == binding.Start.Lens);
        CHECK(view.OutputId == binding.OutputId);
        const math::Quaternion turn = MakeTurn({static_cast<ludus::foundation::float32>(axis.X),
                                                static_cast<ludus::foundation::float32>(axis.Y),
                                                static_cast<ludus::foundation::float32>(axis.Z)});
        REQUIRE(camera.Submit({{}, 1, 1, {axis * 0.5, turn}}) == CameraStatus::Success);
        REQUIRE(camera.Present({1, 1}, view) == CameraStatus::Success);
        CHECK(math::Distance(view.Pose.Position,
                             binding.Start.Pose.Position + math::Vector3d{axis.Z, axis.Y, -axis.X} * 5) <
              POSITION_TOLERANCE);
        CHECK(math::Abs(math::Dot(view.Pose.Orientation, yaw * turn) - 1) < 1e-5F);
    }
}

TEST_CASE("Calibration removes rotated tracker axes and keeps the rigid mount lever arm")
{
    TrackingBinding binding;
    binding.LensToDevice.Position = {0, 0, -1};
    const math::Quaternion yaw = MakeTurn({0, 1, 0});
    TrackingSample start;
    start.DeviceToTracking = {{5, 2, 3}, yaw};
    TrackedCamera camera;
    REQUIRE(camera.Start(binding, start) == CameraStatus::Success);
    REQUIRE(camera.Submit({{}, 1, 1, {{5, 2, 2}, yaw}}) == CameraStatus::Success);
    CameraSample view;
    REQUIRE(camera.Present({1, 1}, view) == CameraStatus::Success);
    CHECK(math::Distance(view.Pose.Position, {1, 0, 0}) < POSITION_TOLERANCE);
    REQUIRE(camera.Submit({{}, 2, 2, {{5, 2, 3}, yaw * yaw}}) == CameraStatus::Success);
    REQUIRE(camera.Present({1, 2}, view) == CameraStatus::Success);
    CHECK(math::Distance(view.Pose.Position, {-1, 0, 1}) < POSITION_TOLERANCE);
    CHECK(math::Abs(math::Dot(view.Pose.Orientation, yaw) - 1) < 1e-5F);
}

TEST_CASE("Tracking rejects late, invalid and foreign packets and rebases only on explicit recovery")
{
    TrackedCamera camera;
    CameraSample view;
    REQUIRE(camera.Start({}, {}) == CameraStatus::Success);
    REQUIRE(camera.Submit({{}, 2, 20, {{1, 0, 0}}}) == CameraStatus::Success);
    CHECK(camera.Submit({{}, 2, 20}) == CameraStatus::InvalidInput);
    CHECK(camera.Submit({{}, 3, 19}) == CameraStatus::InvalidInput);
    CHECK(camera.Submit({{}, 1, 21}) == CameraStatus::InvalidInput);
    CHECK(camera.Submit({{1, 2, 1}, 3, 21}) == CameraStatus::StaleHandle);
    CHECK(camera.Submit({{1, 1, 2}, 3, 21}) == CameraStatus::StaleHandle);
    CHECK(camera.Submit({{2, 1, 1}, 3, 21}) == CameraStatus::StaleHandle);
    CHECK(camera.Submit({{}, 3, 21, {{std::numeric_limits<float64>::infinity(), 0, 0}}}) == CameraStatus::InvalidInput);
    CHECK(camera.Submit({{}, 3, 21, {{}, {0, 0, 0, 0}}}) == CameraStatus::InvalidInput);
    CHECK(camera.Present({2, 10}, view) == CameraStatus::StaleHandle);
    REQUIRE(camera.Present({1, 10}, view) == CameraStatus::Success);
    CHECK(view.Pose.Position.X == 0.5);
    CHECK(camera.Present({1, 9}, view) == CameraStatus::InvalidInput);
    constexpr uint64 STALE_US = 21 + MAX_TRACKING_AGE_US;
    REQUIRE(camera.Present({1, STALE_US - 1}, view) == CameraStatus::Success);
    const CameraSample held = view;
    CHECK(camera.Present({1, STALE_US}, view) == CameraStatus::NoValidPose);
    CHECK(view == held);
    CHECK(camera.Submit({{}, 3, STALE_US}) == CameraStatus::NoValidPose);
    CHECK(camera.Resume({{}, 3, 21}, STALE_US + 1) == CameraStatus::InvalidInput);
    CHECK(camera.Resume({{1, 2, 1}, 3, STALE_US}, STALE_US) == CameraStatus::StaleHandle);
    const TrackingStream next{1, 1, 2};
    REQUIRE(camera.Resume({next, 0, STALE_US, {{99, 0, 0}}}, STALE_US) == CameraStatus::Success);
    REQUIRE(camera.Present({1, STALE_US}, view) == CameraStatus::Success);
    CHECK(view.Pose == held.Pose);
    REQUIRE(camera.Submit({next, 1, STALE_US + 1, {{100, 0, 0}}}) == CameraStatus::Success);
    REQUIRE(camera.Present({1, STALE_US + 1}, view) == CameraStatus::Success);
    CHECK(view.Pose.Position.X == 2);
    const TrackingSample queued{next, 2, STALE_US + 3, {{101, 0, 0}}};
    REQUIRE(camera.Submit(queued) == CameraStatus::Success);
    camera.LoseTracking();
    CHECK(camera.Resume(queued, queued.CaptureUs) == CameraStatus::InvalidInput);
    CHECK(camera.Present({1, STALE_US + 2}, view) == CameraStatus::NoValidPose);
    CHECK(camera.GetView() == view);
    REQUIRE(camera.Start({}, {}) == CameraStatus::Success);
    CHECK(camera.GetView().Pose == CameraPose{});
}

TEST_CASE("Tracking queue wraps without dropping the next unread pose")
{
    TrackedCamera camera;
    REQUIRE(camera.Start({}, {}) == CameraStatus::Success);
    for (uint64 i = 1; i <= TRACKING_CAPACITY; ++i)
    {
        REQUIRE(camera.Submit({{}, i, i, {{static_cast<float64>(i), 0, 0}}}) == CameraStatus::Success);
    }
    const TrackingSample extra{{}, TRACKING_CAPACITY + 1, TRACKING_CAPACITY + 1, {{42, 0, 0}}};
    CHECK(camera.Submit(extra) == CameraStatus::CapacityExceeded);
    CameraSample view;
    REQUIRE(camera.Present({1, 1}, view) == CameraStatus::Success);
    CHECK(view.Pose.Position.X == 1);
    REQUIRE(camera.Submit(extra) == CameraStatus::Success);
    REQUIRE(camera.Present({1, extra.CaptureUs}, view) == CameraStatus::Success);
    CHECK(view.Pose.Position.X == 42);
}

TEST_CASE("Absolute replay agrees across presentation rates and render origin changes")
{
    TrackingBinding binding;
    binding.Start.Pose.Position.X = LARGE_ORIGIN;
    TrackedCamera slow;
    TrackedCamera fast;
    REQUIRE(slow.Start(binding, MakeTrackingReplaySample({}, 0)) == CameraStatus::Success);
    REQUIRE(fast.Start(binding, MakeTrackingReplaySample({}, 0)) == CameraStatus::Success);
    CameraSample view;
    CameraSample control;
    for (uint64 timeUs = 10000; timeUs <= 8000000; timeUs += 10000)
    {
        const TrackingSample sample = MakeTrackingReplaySample({}, timeUs);
        REQUIRE(fast.Submit(sample) == CameraStatus::Success);
        REQUIRE(fast.Present({1, timeUs}, view) == CameraStatus::Success);
        if (timeUs % 40000 == 0)
        {
            REQUIRE(slow.Submit(sample) == CameraStatus::Success);
            REQUIRE(slow.Present({1, timeUs}, control) == CameraStatus::Success);
            CHECK(view.Pose == control.Pose);
        }
        if (timeUs == 2000000)
        {
            math::Vector3 relative;
            REQUIRE(math::TryMakeRelative(view.Pose.Position, {LARGE_ORIGIN + 1, 0, 0}, 10, relative) ==
                    math::MathStatus::Success);
            CHECK(relative.X == 0.5F);
            REQUIRE(math::TryMakeRelative(view.Pose.Position, {LARGE_ORIGIN, 0, 0}, 10, relative) ==
                    math::MathStatus::Success);
            CHECK(relative.X == 1.5F);
        }
    }
    CHECK(view.Pose == binding.Start.Pose);
}
} // namespace
