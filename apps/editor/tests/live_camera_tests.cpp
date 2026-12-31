#include "internal/live_camera.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/tracking.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
TEST_CASE("A live camera holds for a fresh local rebase after loss, reset and reconnect",
          "[editor][virtual-camera][tracker]")
{
    using gameplay::camera::CameraSample;
    LiveMeasurement measurement;
    measurement.Sample.Sequence = 1;
    measurement.Sample.CaptureUs = 1000;
    measurement.NowUs = 2000;
    measurement.UncertaintyUs = 500;
    CameraSample primary;
    primary.Pose.Position = {10, 20, 30};
    const CameraSample original = primary;
    LiveCamera camera;
    CameraSample shot;
    REQUIRE(camera.Calibrate(primary, 1, measurement) == true);
    REQUIRE(camera.Present(measurement, 1, shot) == true);
    CHECK(shot.Pose == primary.Pose);
    CHECK(shot.OutputId != primary.OutputId);
    const foundation::uint64 output = shot.OutputId;
    measurement.Sample.DeviceToTracking = {{1, 2, -1}, {0.5F, 0.5F, 0.5F, 0.5F}};
    ++measurement.Sample.Sequence;
    ++measurement.Sample.CaptureUs;
    REQUIRE(camera.Present(measurement, 1, shot) == true);
    CHECK(shot.Pose.Position == foundation::math::Vector3d{11, 22, 29});
    CHECK(shot.Pose.Orientation == measurement.Sample.DeviceToTracking.Orientation);
    CHECK(shot.Lens == primary.Lens);
    const CameraSample held = shot;

    SECTION("Quality loss between two presentations")
    {
        ++measurement.Holds;
    }
    SECTION("AR tracking reset")
    {
        ++measurement.Sample.Stream.Origin;
    }
    SECTION("New grant")
    {
        ++measurement.Sample.Stream.Generation;
    }
    SECTION("Stale even with a small clock error")
    {
        measurement.NowUs = measurement.Sample.CaptureUs + gameplay::camera::MAX_TRACKING_AGE_US;
        REQUIRE(camera.Calibrate(primary, 1, measurement) == false);
    }
    SECTION("World replacement")
    {
        CHECK(camera.Present(measurement, 2, shot) == false);
    }

    REQUIRE(camera.Present(measurement, 1, shot) == false);
    REQUIRE(camera.IsTracking() == false);
    CHECK(shot == held);
    measurement.Sample.DeviceToTracking = {{-5, 1, 8}, {}};
    ++measurement.Sample.Sequence;
    measurement.Sample.CaptureUs = ++measurement.NowUs;
    REQUIRE(camera.Present(measurement, 1, shot) == false);
    REQUIRE(camera.Rebase(held, 1, measurement) == true);
    REQUIRE(camera.Present(measurement, 1, shot) == true);
    CHECK(shot.Pose == held.Pose);
    CHECK(shot.OutputId == output);
    CHECK(primary == original);
}

TEST_CASE("A slide stays horizontal regardless of the iPad sensor roll at calibration",
          "[editor][virtual-camera][tracker]")
{
    namespace math = foundation::math;
    gameplay::camera::CameraSample primary;
    primary.Pose.Position = {100000, -350, 45};
    // The chosen World camera maps local right to World up.
    primary.Pose.Orientation = {0.5F, 0.5F, 0.5F, 0.5F};
    LiveMeasurement measurement;
    measurement.Sample.Sequence = 1;
    measurement.Sample.CaptureUs = 1000;
    measurement.NowUs = 1001;
    constexpr foundation::float32 HALF_ROOT_TWO = 0.70710678F;
    for (const math::Quaternion mounting : {math::Quaternion{},
                                            math::Quaternion{0, 0, HALF_ROOT_TWO, HALF_ROOT_TWO},
                                            math::Quaternion{0, 0, -HALF_ROOT_TWO, HALF_ROOT_TWO},
                                            math::Quaternion{0, 0, 1, 0}})
    {
        LiveCamera camera;
        gameplay::camera::CameraSample shot;
        measurement.Sample.DeviceToTracking = {{10, 20, 30}, mounting};
        REQUIRE(camera.Calibrate(primary, 1, measurement) == true);
        REQUIRE(camera.Present(measurement, 1, shot) == true);
        CHECK(shot.Pose == primary.Pose);
        const auto move = [&](math::Vector3d positionTracking, math::Quaternion orientation) {
            measurement.Sample.DeviceToTracking = {positionTracking, orientation};
            ++measurement.Sample.Sequence;
            ++measurement.Sample.CaptureUs;
            ++measurement.NowUs;
            REQUIRE(camera.Present(measurement, 1, shot) == true);
        };
        move({10.5, 20, 30}, mounting);
        CHECK(math::Length(shot.Pose.Position - primary.Pose.Position - math::Vector3d{0, 0.5, 0}) < 0.00001);
        CHECK(math::Length(camera.GetShotOffset(shot) - math::Vector3{0.5F, 0, 0}) < 0.00001F);
        CHECK(math::SameRotation(shot.Pose.Orientation, primary.Pose.Orientation, 0.001F) == true);
        move({10, 20.5, 29.5}, mounting);
        CHECK(math::Length(camera.GetShotOffset(shot) - math::Vector3{0, 0.5F, -0.5F}) < 0.00001F);
        const math::Quaternion roll{0, 0, HALF_ROOT_TWO, HALF_ROOT_TWO};
        move({10, 20, 30}, roll * mounting);
        CHECK(math::SameRotation(shot.Pose.Orientation, primary.Pose.Orientation * roll, 0.001F) == true);
        CHECK(camera.GetShotOffset(shot) == math::Vector3{});
        const gameplay::camera::CameraSample held = shot;
        camera.Hold();
        measurement.Sample.DeviceToTracking = {{3, 4, 5}, mounting};
        REQUIRE(camera.Rebase(held, 1, measurement) == true);
        REQUIRE(camera.Present(measurement, 1, shot) == true);
        CHECK(shot.Pose == held.Pose);
        move({3.5, 4, 5}, mounting);
        CHECK(math::Length(camera.GetShotOffset(shot) - math::Vector3{0.5F, 0, 0}) < 0.00001F);
    }
}
} // namespace ludus::editor
