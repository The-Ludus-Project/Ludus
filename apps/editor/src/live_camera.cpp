#include "internal/live_camera.h"

namespace ludus::editor
{
namespace camera = gameplay::camera;
using foundation::uint64;

namespace
{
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
    const camera::TrackingBinding binding
    {
        .WorldId = worldId,
        .OutputId = primary.OutputId == 1 ? 2U : 1U,
        .Start = primary,
    };
    if (IsFresh(measurement) == false || mCamera.Start(binding, measurement.Sample) != camera::CameraStatus::Success)
    {
        return false;
    }
    mLast = measurement;
    mPrimaryOutputId = primary.OutputId;
    mIsTracking = true;
    return true;
}

bool LiveCamera::Rebase(const camera::CameraSample& held, uint64 worldId, const LiveMeasurement& measurement) noexcept
{
    camera::CameraSample anchor = held;
    anchor.OutputId = mPrimaryOutputId;
    return mPrimaryOutputId != 0 && Calibrate(anchor, worldId, measurement);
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
