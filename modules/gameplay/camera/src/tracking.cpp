#include <ludus/gameplay/camera/tracking.hpp>

#include <ludus/foundation/math/precision.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::gameplay::camera
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::uint64;
using foundation::usize;

namespace
{
// Narrow only local displacements. Keep the World anchor and tracking origin in double precision.
constexpr float64 MAX_LOCAL_METRES = 10000;
constexpr uint64 REPLAY_PERIOD_US = 8000000;
constexpr float32 REPLAY_TRAVEL_METRES = 1.5F;
constexpr float32 REPLAY_PAN_RADIANS = 0.25F;

math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

bool IsValidPose(const CameraPose& pose) noexcept
{
    return ValidateCameraSample({ .Pose = pose }) == CameraStatus::Success;
}

bool TryMount(const TrackingSample& sample, const CameraPose& mount, CameraPose& outLens) noexcept
{
    math::Vector3 offsetDevice;
    math::Quaternion rotation;
    const CameraPose& device = sample.DeviceToTracking;
    if (IsValidPose(device) == false ||
        math::TryMakeRelative(mount.Position, {}, MAX_LOCAL_METRES, offsetDevice) != math::MathStatus::Success ||
        math::TryNormalize(device.Orientation * mount.Orientation, rotation) != math::MathStatus::Success)
    {
        return false;
    }
    const math::Vector3 offsetTracking = math::Rotate(device.Orientation, offsetDevice);
    outLens = {device.Position + Widen(offsetTracking), rotation};
    return math::IsFinite(outLens.Position);
}

bool IsLater(const TrackingSample& sample, const TrackingSample& previous) noexcept
{
    return sample.Sequence > previous.Sequence && sample.CaptureUs > previous.CaptureUs;
}
} // namespace

CameraStatus TrackedCamera::Start(const TrackingBinding& binding, const TrackingSample& first) noexcept
{
    CameraPose calibration;
    if (binding.WorldId == 0 || binding.OutputId == 0 || binding.OutputId == binding.Start.OutputId ||
        first.Stream.CameraId == 0 || first.Stream.Generation == 0 || first.Stream.Origin == 0 ||
        math::IsFinite(binding.UnitsPerMetre) == false || binding.UnitsPerMetre <= 0 ||
        ValidateCameraSample(binding.Start) != CameraStatus::Success || IsValidPose(binding.LensToDevice) == false ||
        TryMount(first, binding.LensToDevice, calibration) == false)
    {
        return CameraStatus::InvalidInput;
    }
    mBinding = binding;
    mAnchor = binding.Start.Pose;
    mCalibration = calibration;
    mView = binding.Start;
    mView.OutputId = binding.OutputId;
    mView.PresentationSequence = 0;
    mView.DiscontinuityRevision = first.Stream.Generation;
    mPast = first;
    mTimeUs = first.CaptureUs;
    mHead = 0;
    mCount = 0;
    mIsLost = false;
    mHasStarted = true;
    return CameraStatus::Success;
}

CameraStatus TrackedCamera::Submit(const TrackingSample& sample) noexcept
{
    if (mHasStarted == false || sample.Stream != mPast.Stream)
    {
        return CameraStatus::StaleHandle;
    }
    if (mIsLost == true)
    {
        return CameraStatus::NoValidPose;
    }
    const TrackingSample& last = mCount == 0 ? mPast : mPending[(mHead + mCount - 1) % TRACKING_CAPACITY];
    if (IsLater(sample, last) == false || IsValidPose(sample.DeviceToTracking) == false ||
        (sample.CaptureUs < mTimeUs && mTimeUs - sample.CaptureUs > MAX_TRACKING_AGE_US))
    {
        return CameraStatus::InvalidInput;
    }
    if (mCount == TRACKING_CAPACITY)
    {
        return CameraStatus::CapacityExceeded;
    }
    mPending[(mHead + mCount) % TRACKING_CAPACITY] = sample;
    ++mCount;
    return CameraStatus::Success;
}

void TrackedCamera::LoseTracking() noexcept
{
    if (mCount != 0)
    {
        // Preserve the ordering watermark even when a future sample was queued before loss.
        mPast = mPending[(mHead + mCount - 1) % TRACKING_CAPACITY];
    }
    mIsLost = true;
    mCount = 0;
}

CameraStatus TrackedCamera::Resume(const TrackingSample& sample, uint64 nowUs) noexcept
{
    if (mHasStarted == false || sample.Stream.CameraId != mPast.Stream.CameraId ||
        sample.Stream.Generation != mPast.Stream.Generation || sample.Stream.Origin < mPast.Stream.Origin)
    {
        return CameraStatus::StaleHandle;
    }
    CameraPose calibration;
    const TrackingSample& last = mCount == 0 ? mPast : mPending[(mHead + mCount - 1) % TRACKING_CAPACITY];
    if (nowUs < mTimeUs || sample.CaptureUs > nowUs || nowUs - sample.CaptureUs > MAX_TRACKING_AGE_US ||
        sample.CaptureUs <= last.CaptureUs ||
        (sample.Stream.Origin == mPast.Stream.Origin && sample.Sequence <= last.Sequence) ||
        TryMount(sample, mBinding.LensToDevice, calibration) == false)
    {
        return CameraStatus::InvalidInput;
    }
    mAnchor = mView.Pose;
    mCalibration = calibration;
    mPast = sample;
    mTimeUs = nowUs;
    mCount = 0;
    mIsLost = false;
    return CameraStatus::Success;
}

CameraStatus TrackedCamera::Present(TrackingPresentation presentation, CameraSample& outView) noexcept
{
    if (mHasStarted == false || presentation.WorldId != mBinding.WorldId)
    {
        return CameraStatus::StaleHandle;
    }
    const uint64 timeUs = presentation.TimeUs;
    if (timeUs < mTimeUs)
    {
        return CameraStatus::InvalidInput;
    }
    mTimeUs = timeUs;
    if (mIsLost == true)
    {
        return CameraStatus::NoValidPose;
    }
    while (mCount != 0 && mPending[mHead].CaptureUs <= timeUs)
    {
        mPast = mPending[mHead];
        mHead = (mHead + 1) % TRACKING_CAPACITY;
        --mCount;
    }
    const uint64 age = timeUs - mPast.CaptureUs;
    if (age > MAX_TRACKING_AGE_US)
    {
        LoseTracking();
        return CameraStatus::NoValidPose;
    }
    TrackingSample sample = mPast;
    if (age != 0 && mCount != 0 && mPending[mHead].CaptureUs - timeUs <= MAX_TRACKING_AGE_US)
    {
        const TrackingSample& next = mPending[mHead];
        const float64 weight = static_cast<float64>(age) / static_cast<float64>(next.CaptureUs - mPast.CaptureUs);
        CameraPose& pose = sample.DeviceToTracking;
        pose.Position = pose.Position + (next.DeviceToTracking.Position - pose.Position) * weight;
        pose.Orientation =
            math::SlerpShortest(pose.Orientation, next.DeviceToTracking.Orientation, static_cast<float32>(weight));
    }

    CameraPose lens;
    math::Vector3 displacementTracking;
    if (TryMount(sample, mBinding.LensToDevice, lens) == false ||
        math::TryMakeRelative(lens.Position, mCalibration.Position, MAX_LOCAL_METRES, displacementTracking) !=
            math::MathStatus::Success)
    {
        LoseTracking();
        return CameraStatus::OutOfRange;
    }
    CameraSample view = mView;
    view.Pose = mAnchor;
    if (lens != mCalibration)
    {
        const math::Quaternion trackingToWorld = mAnchor.Orientation * math::Conjugate(mCalibration.Orientation);
        const math::Vector3 displacementWorld = math::Rotate(trackingToWorld, displacementTracking);
        view.Pose.Position = mAnchor.Position + Widen(displacementWorld) * mBinding.UnitsPerMetre;
        if (math::TryNormalize(trackingToWorld * lens.Orientation, view.Pose.Orientation) !=
                math::MathStatus::Success ||
            ValidateCameraSample(view) != CameraStatus::Success)
        {
            LoseTracking();
            return CameraStatus::OutOfRange;
        }
    }
    ++view.PresentationSequence;
    mView = view;
    outView = view;
    return CameraStatus::Success;
}

TrackingSample MakeTrackingReplaySample(TrackingStream stream, uint64 elapsedUs) noexcept
{
    const float32 phase = 2 * math::kPiF * static_cast<float32>(elapsedUs % REPLAY_PERIOD_US) / REPLAY_PERIOD_US;
    const float32 travel = math::Sin(phase);
    const float32 halfYaw = REPLAY_PAN_RADIANS * travel * 0.5F;
    return
    {
        .Stream = stream,
        .Sequence = elapsedUs,
        .CaptureUs = elapsedUs,
        .DeviceToTracking =
        {
            .Position = {static_cast<float64>(REPLAY_TRAVEL_METRES * travel), 0, 0},
            .Orientation = {0, math::Sin(halfYaw), 0, math::Cos(halfYaw)},
        },
    };
}
} // namespace ludus::gameplay::camera
