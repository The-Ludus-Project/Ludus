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
} // namespace ludus::editor
