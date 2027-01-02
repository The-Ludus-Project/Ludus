#include "internal/live_camera.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::editor
{
namespace camera = gameplay::camera;
namespace math = foundation::math;
using foundation::float32;
using foundation::uint64;

namespace
{
// ARKit keeps the same sensor axes when the iPad is turned. Align lens up
// with projected gravity once so a sideways slide is still sideways in
// portrait. Keep the mount fixed after calibration so real rolls survive.
// https://developer.apple.com/documentation/arkit/arcamera/transform
bool TryMakeMount(math::Quaternion deviceToTracking, camera::CameraPose& outMount) noexcept
{
    math::Quaternion rotation;
    if (math::TryNormalize(deviceToTracking, rotation) != math::MathStatus::Success)
    {
        return false;
    }
    const math::Vector3 upDevice = math::Rotate(math::Conjugate(rotation), {0, 1, 0});
    outMount = {};
    // Near a vertical optical axis gravity cannot reliably establish roll.
    constexpr float32 MIN_PROJECTED_UP_LENGTH = 0.01F;
    if (math::Length(math::Vector2{upDevice.X, upDevice.Y}) < MIN_PROJECTED_UP_LENGTH)
    {
        return true;
    }
    return math::TryFromAxisAngle({0, 0, 1}, math::Atan2(-upDevice.X, upDevice.Y), outMount.Orientation) ==
           math::MathStatus::Success;
}

bool IsFresh(const LiveMeasurement& measurement) noexcept
{
    return measurement.Sample.Sequence != 0 && measurement.Sample.CaptureUs <= measurement.NowUs &&
           measurement.UncertaintyUs <= camera::MAX_TRACKING_AGE_US &&
           measurement.NowUs - measurement.Sample.CaptureUs <= camera::MAX_TRACKING_AGE_US - measurement.UncertaintyUs;
}
} // namespace

bool LiveCamera::Calibrate(const camera::CameraSample& primary,
                           uint64 worldId,
                           const LiveMeasurement& measurement) noexcept
{
    camera::TrackingBinding binding
    {
        .WorldId = worldId,
        .OutputId = primary.OutputId == 1 ? 2U : 1U,
        .Start = primary,
    };
    if (IsFresh(measurement) == false ||
        TryMakeMount(measurement.Sample.DeviceToTracking.Orientation, binding.LensToDevice) == false ||
        mCamera.Start(binding, measurement.Sample) != camera::CameraStatus::Success)
    {
        return false;
    }
    mLast = measurement;
    mPrimaryOutputId = primary.OutputId;
    mAnchor = primary.Pose;
    mLensToDevice = binding.LensToDevice;
    mIsTracking = true;
    return true;
}

bool LiveCamera::Rebase(const camera::CameraSample& held, uint64 worldId, const LiveMeasurement& measurement) noexcept
{
    camera::CameraSample anchor = held;
    anchor.OutputId = mPrimaryOutputId;
    return mPrimaryOutputId != 0 && Calibrate(anchor, worldId, measurement);
}

math::Vector3 LiveCamera::GetShotOffset(const camera::CameraSample& shot) const noexcept
{
    // Narrow only the local displacement after subtracting the World anchor.
    const math::Vector3d deltaWorld = shot.Pose.Position - mAnchor.Position;
    const math::Vector3 offsetWorld{static_cast<float32>(deltaWorld.X),
                                    static_cast<float32>(deltaWorld.Y),
                                    static_cast<float32>(deltaWorld.Z)};
    return math::Rotate(math::Conjugate(mAnchor.Orientation), offsetWorld);
}

void LiveCamera::Hold() noexcept
{
    mCamera.LoseTracking();
    mIsTracking = false;
}

bool LiveCamera::Present(const LiveMeasurement& measurement, uint64 worldId, camera::CameraSample& outShot) noexcept
{
    const camera::TrackingSample& sample = measurement.Sample;
    if (mIsTracking == false || IsFresh(measurement) == false || measurement.Holds != mLast.Holds ||
        sample.Stream != mLast.Sample.Stream || sample.Sequence < mLast.Sample.Sequence ||
        (sample.Sequence != mLast.Sample.Sequence && mCamera.Submit(sample) != camera::CameraStatus::Success) ||
        mCamera.Present({worldId, measurement.NowUs}, outShot) != camera::CameraStatus::Success)
    {
        Hold();
        return false;
    }
    mLast = measurement;
    return true;
}
} // namespace ludus::editor
