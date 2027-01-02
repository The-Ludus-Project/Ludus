#include "internal/camera_take_recorder.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::editor
{
namespace sequence = content::sequence_content;
using foundation::uint64;

bool CameraTakeRecorder::Start(std::string_view device, std::string_view method) noexcept
{
    sequence::CameraTake take;
    if (take.Device.Set(device) == false || take.Method.Set(method) == false)
    {
        return false;
    }
    take.MaximumGapUs = gameplay::camera::MAX_TRACKING_AGE_US;
    mTake = foundation::Move(take);
    mIsRecording = true;
    return true;
}

bool CameraTakeRecorder::Calibrate(const gameplay::camera::CameraPose& lensToDevice) noexcept
{
    if (mIsRecording == false)
    {
        return true;
    }
    // Every calibration anchors the view again, so each one is a separate origin even in an unchanged tracking frame.
    const uint64 origin = mTake.Calibrations.GetSize() + 1;
    mIsRecording = mTake.Calibrations.GetSize() < sequence::MAX_CAMERA_TAKE_CALIBRATIONS &&
                   mTake.Calibrations.TryAdd({origin, lensToDevice}) == true;
    return mIsRecording;
}

bool CameraTakeRecorder::Record(const LiveMeasurement& measurement, const gameplay::camera::CameraSample& shot) noexcept
{
    const uint64 captureUs = measurement.Sample.CaptureUs;
    if (mIsRecording == false || mTake.Calibrations.IsEmpty() == true ||
        (mTake.Samples.IsEmpty() == false && captureUs <= GetLastCaptureUs()))
    {
        return true;
    }
    if (mTake.Samples.IsEmpty() == true)
    {
        mTake.StartToWorld = shot.Pose;
        mTake.HasStart = true;
    }
    else if (captureUs - mTake.Samples[0].CaptureUs > sequence::MAX_CAMERA_TAKE_DURATION_US)
    {
        mIsRecording = false;
        return false;
    }
    mTake.TimingUncertaintyUs = foundation::math::Max(mTake.TimingUncertaintyUs, measurement.UncertaintyUs);
    const sequence::CameraTakeSample sample
    {
        .CaptureUs = captureUs,
        .Origin = mTake.Calibrations.GetLast().Origin,
        .DeviceToTracking = measurement.Sample.DeviceToTracking,
    };
    mIsRecording = mTake.Samples.GetSize() < sequence::MAX_CAMERA_TAKE_SAMPLES && mTake.Samples.TryAdd(sample) == true;
    return mIsRecording;
}

void CameraTakeRecorder::Lose() noexcept
{
    if (mIsRecording == true && mTake.Samples.IsEmpty() == false && mTake.Samples.GetLast().Origin != 0 &&
        mTake.Samples.GetSize() < sequence::MAX_CAMERA_TAKE_SAMPLES)
    {
        mIsRecording = mTake.Samples.TryAdd({ .CaptureUs = GetLastCaptureUs() + 1 });
    }
}

bool CameraTakeRecorder::Mark(uint64 captureUs, const foundation::math::Vector3d& lensToStart) noexcept
{
    sequence::CameraTakeMark mark;
    mark.CaptureUs = captureUs;
    mark.LensToStart.Position = lensToStart;
    const bool isLater = mTake.Marks.IsEmpty() == true || captureUs > mTake.Marks.GetLast().CaptureUs;
    return isLater == true && mTake.Samples.IsEmpty() == false &&
           mTake.Marks.GetSize() < sequence::MAX_CAMERA_TAKE_MARKS && mTake.Marks.TryAdd(mark) == true;
}

void CameraTakeRecorder::Stop() noexcept
{
    mIsRecording = false;
}

uint64 CameraTakeRecorder::GetLastCaptureUs() const noexcept
{
    return mTake.Samples.IsEmpty() == true ? 0 : mTake.Samples.GetLast().CaptureUs;
}

const sequence::CameraTake& CameraTakeRecorder::GetTake() const noexcept
{
    return mTake;
}
} // namespace ludus::editor
