#include "internal/camera_take_path.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/tracking.hpp>

#include "internal/sequence_content_common.h"

namespace ludus::content::sequence_content::internal
{
namespace camera = gameplay::camera;
namespace math = foundation::math;
using foundation::Array;
using foundation::float32;
using Status = SequenceContentStatus;

namespace
{
constexpr uint64 MICROSECONDS_PER_SECOND = 1'000'000;
constexpr uint64 TAKE_WORLD = 1;
/// Least travel between marks, in metres, that can calibrate scale above handheld tracking noise.
constexpr float64 MIN_SCALE_TRAVEL_METRES = 0.25;
/// Least normalized determinant for a local fit. Below it the samples do not determine a parabola.
constexpr float64 MIN_FIT_DETERMINANT = 1.0e-9;

math::Vector3d Widen(const math::Vector3& value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

/// Rotate in float64, so a distant subject or mark keeps its precision.
math::Vector3d RotateWide(const math::Quaternion& rotation, const math::Vector3d& value) noexcept
{
    const math::Vector3d axis{static_cast<float64>(rotation.X),
                              static_cast<float64>(rotation.Y),
                              static_cast<float64>(rotation.Z)};
    const math::Vector3d twice = math::Cross(axis, value) * 2.0;
    return value + twice * static_cast<float64>(rotation.W) + math::Cross(axis, twice);
}

/// Rotation vector of a unit quaternion along its shorter arc, in radians.
math::Vector3d GetRotationVector(const math::Quaternion& rotation) noexcept
{
    const float64 sign = rotation.W < 0 ? -1.0 : 1.0;
    const math::Vector3d axis = Widen({rotation.X, rotation.Y, rotation.Z}) * sign;
    const float64 sine = math::Length(axis);
    if (sine == 0)
    {
        return {};
    }
    return axis * (2 * math::Atan2(sine, static_cast<float64>(rotation.W) * sign) / sine);
}

/// Apply a rotation vector in the local axes of a unit rotation.
math::Quaternion TurnBy(const math::Quaternion& rotation, const math::Vector3d& turn) noexcept
{
    math::Quaternion relative;
    math::Quaternion result;
    const math::Vector3 axis{static_cast<float32>(turn.X), static_cast<float32>(turn.Y), static_cast<float32>(turn.Z)};
    if (math::TryFromAxisAngle(axis, static_cast<float32>(math::Length(turn)), relative) != math::MathStatus::Success ||
        math::TryNormalize(rotation * relative, result) != math::MathStatus::Success)
    {
        return rotation;
    }
    return result;
}

const CameraTakeCalibration* FindCalibrationOrNull(const CameraTake& take, uint64 origin) noexcept
{
    for (const CameraTakeCalibration& calibration : take.Calibrations)
    {
        if (calibration.Origin == origin)
        {
            return &calibration;
        }
    }
    return nullptr;
}

/// Fit a parabola to weighted values over [-1, 1] and return its value at zero.
class LocalFit final
{
public:
    void Add(float64 offset, float64 weight, const math::Vector3d& value) noexcept
    {
        const float64 first = weight * offset;
        const float64 second = first * offset;
        mWeight += weight;
        mFirst += first;
        mSecond += second;
        mThird += second * offset;
        mFourth += second * offset * offset;
        mValue = mValue + value * weight;
        mSlope = mSlope + value * first;
        mCurve = mCurve + value * second;
    }
    /// Solve the normal equations for the constant term by cofactors. Zero, which keeps the centre sample, when the
    /// window holds too few samples.
    [[nodiscard]] math::Vector3d GetCentre() const noexcept
    {
        const float64 valueFactor = mSecond * mFourth - mThird * mThird;
        const float64 slopeFactor = mFirst * mFourth - mSecond * mThird;
        const float64 curveFactor = mFirst * mThird - mSecond * mSecond;
        const float64 determinant = mWeight * valueFactor - mFirst * slopeFactor + mSecond * curveFactor;
        if (determinant <= MIN_FIT_DETERMINANT * mWeight * mWeight * mWeight)
        {
            return {};
        }
        return (mValue * valueFactor - mSlope * slopeFactor + mCurve * curveFactor) * (1 / determinant);
    }

private:
    math::Vector3d mValue{};
    math::Vector3d mSlope{};
    math::Vector3d mCurve{};
    float64 mWeight = 0;
    float64 mFirst = 0;
    float64 mSecond = 0;
    float64 mThird = 0;
    float64 mFourth = 0;
};

/// Smooth one segment. Each sample is the centre of a window that shrinks toward the segment ends, so both ends stay
/// fixed and the motion gains no delay.
///
/// Thanks to William S. Cleveland, "Robust Locally Weighted Regression and Smoothing Scatterplots", Journal of the
/// American Statistical Association 74(368), 1979, pp. 829-836, https://doi.org/10.1080/01621459.1979.10481038,
/// section 2: a locally weighted polynomial follows real motion at uneven sample times, where a weighted average lags
/// or flattens it. Ludus fits a parabola, so a dolly keeps its acceleration, and uses a raised cosine instead of the
/// tricube weight, a fixed time window instead of a fixed neighbour count, and no robustness passes. Rotations are
/// fitted as rotation vectors about the centre sample.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void StabilizeSegment(uint64 smoothingUs, usize first, usize last, Array<CameraTakePose>& inoutPoses) noexcept
{
    for (usize index = first; index <= last; ++index)
    {
        CameraTakePose& pose = inoutPoses[index];
        const uint64 centre = pose.CaptureUs;
        const uint64 window =
            math::Min(smoothingUs,
                      math::Min(centre - inoutPoses[first].CaptureUs, inoutPoses[last].CaptureUs - centre));
        if (window == 0)
        {
            continue;
        }
        const math::Quaternion centreToLocal = math::Conjugate(pose.Raw.Orientation);
        LocalFit position;
        LocalFit rotation;
        const auto add = [&](usize neighbour) noexcept {
            const CameraTakePose& other = inoutPoses[neighbour];
            const float64 distance =
                static_cast<float64>(other.CaptureUs > centre ? other.CaptureUs - centre : centre - other.CaptureUs);
            const float64 fraction = distance / static_cast<float64>(window);
            const float64 offset = other.CaptureUs < centre ? -fraction : fraction;
            const float64 weight = 0.5 * (1 + math::Cos(math::kPi * fraction));
            position.Add(offset, weight, other.Raw.Position - pose.Raw.Position);
            rotation.Add(offset, weight, GetRotationVector(centreToLocal * other.Raw.Orientation));
        };
        for (usize neighbour = index; centre - inoutPoses[neighbour].CaptureUs < window; --neighbour)
        {
            add(neighbour);
        }
        for (usize neighbour = index + 1; inoutPoses[neighbour].CaptureUs - centre < window; ++neighbour)
        {
            add(neighbour);
        }
        pose.Shown.Position = pose.Raw.Position + position.GetCentre();
        pose.Shown.Orientation = TurnBy(pose.Raw.Orientation, rotation.GetCentre());
    }
}

/// Project a World point to frame heights from the image centre.
bool TryProject(const camera::CameraPose& lensToWorld,
                float64 verticalFov,
                const math::Vector3d& pointWorld,
                math::Vector3d& outPoint) noexcept
{
    const math::Vector3d view = RotateWide(math::Conjugate(lensToWorld.Orientation), pointWorld - lensToWorld.Position);
    if (view.Z >= 0)
    {
        return false;
    }
    const float64 half = verticalFov * 0.5;
    const float64 scale = math::Cos(half) / (2 * math::Sin(half) * -view.Z);
    outPoint = {view.X * scale, view.Y * scale, 0};
    return true;
}
} // namespace

float64 MeasureAngle(const math::Quaternion& left, const math::Quaternion& right) noexcept
{
    return math::Length(GetRotationVector(math::Conjugate(left) * right));
}

Status BuildCameraTakePath(const CameraTake& take,
                           const CameraTakeImport& settings,
                           uint32 ticksPerSecond,
                           Array<CameraTakePose>& outPoses,
                           CameraTakeReport& outReport,
                           SequenceContentError& outError) noexcept
{
    camera::TrackedCamera evaluator;
    camera::CameraSample view = settings.Camera.Camera;
    const uint64 outputId = view.OutputId == 1 ? 2U : 1U;
    uint64 firstUs = 0;
    bool isLost = false;
    if (outPoses.TryEnsureCapacity(take.Samples.GetSize()) == false)
    {
        return Fail(outError, Status::OutOfMemory, "take");
    }
    for (usize index = 0; index < take.Samples.GetSize(); ++index)
    {
        const CameraTakeSample& sample = take.Samples[index];
        if (sample.Origin == 0)
        {
            isLost = true;
            continue;
        }
        const bool isFirst = outPoses.IsEmpty();
        const bool isNewOrigin = isFirst == true || outPoses.GetLast().Origin != sample.Origin;
        camera::TrackingSample tracking
        {
            .Stream = { .Origin = sample.Origin },
            .Sequence = index + 1,
            .CaptureUs = sample.CaptureUs,
            .DeviceToTracking = sample.DeviceToTracking,
        };
        tracking.DeviceToTracking.Position = sample.DeviceToTracking.Position * settings.TrackingScale;
        camera::CameraStatus status = camera::CameraStatus::Success;
        if (isNewOrigin == true)
        {
            const CameraTakeCalibration* calibrationOrNull = FindCalibrationOrNull(take, sample.Origin);
            LUDUS_ASSERT(calibrationOrNull != nullptr);
            // Continue from the held shot, as live tracking does when the operator resumes.
            view.OutputId = settings.Camera.Camera.OutputId;
            status = evaluator.Start(
                {
                    .WorldId = TAKE_WORLD,
                    .OutputId = outputId,
                    .Start = view,
                    .LensToDevice = calibrationOrNull->LensToDevice,
                    .UnitsPerMetre = settings.UnitsPerMetre,
                },
                tracking);
            view = evaluator.GetView();
        }
        else
        {
            status = evaluator.Submit(tracking);
            if (status == camera::CameraStatus::Success)
            {
                status = evaluator.Present({TAKE_WORLD, sample.CaptureUs}, view);
            }
        }
        if (status != camera::CameraStatus::Success)
        {
            return FailWithReason(outError,
                                  Status::InvalidSequence,
                                  FieldPath("samples").Element(index),
                                  "Keep the move within 10 km, check the scale and use a valid starting camera.");
        }
        firstUs = isFirst == true ? sample.CaptureUs : firstUs;
        const uint64 offsetUs = sample.CaptureUs - firstUs;
        const uint64 scaled = offsetUs * ticksPerSecond;
        const uint64 offsetTicks = (scaled + MICROSECONDS_PER_SECOND / 2) / MICROSECONDS_PER_SECOND;
        const uint64 exact = offsetTicks * MICROSECONDS_PER_SECOND;
        outReport.TimingError =
            math::Max(outReport.TimingError,
                      static_cast<float64>(exact > scaled ? exact - scaled : scaled - exact) /
                          static_cast<float64>(MICROSECONDS_PER_SECOND) / static_cast<float64>(ticksPerSecond));
        CameraTakePose pose
        {
            .CaptureUs = sample.CaptureUs,
            .Tick = settings.StartTick + offsetTicks,
            .Origin = sample.Origin,
            .Raw = view.Pose,
            .Shown = view.Pose,
        };
        if (pose.Tick < settings.StartTick)
        {
            return FailWithReason(outError,
                                  Status::InvalidSequence,
                                  FieldPath("samples").Element(index),
                                  "Start the take earlier. It passes the end of the sequence clock.");
        }
        if (isFirst == false)
        {
            const CameraTakePose& previous = outPoses.GetLast();
            const uint64 intervalUs = sample.CaptureUs - previous.CaptureUs;
            if (pose.Tick <= previous.Tick)
            {
                return FailWithReason(outError,
                                      Status::InvalidSequence,
                                      FieldPath("samples").Element(index),
                                      "Two poses share one tick. Convert the sequence to 705600000 ticks per second.");
            }
            const bool isGap = isNewOrigin == true || isLost == true || intervalUs > take.MaximumGapUs;
            pose.Segment = previous.Segment + (isGap == true ? 1 : 0);
            if (isGap == true)
            {
                const CameraTakeGap gap
                {
                    .Kind = isNewOrigin == true
                                ? CameraTakeBreak::Recentered
                                : (isLost == true ? CameraTakeBreak::TrackingLost : CameraTakeBreak::Interval),
                    .FirstTick = previous.Tick,
                    .LastTick = pose.Tick,
                };
                if (outReport.Gaps.TryAdd(gap) == false)
                {
                    return Fail(outError, Status::OutOfMemory, "take");
                }
            }
            else
            {
                outReport.LongestIntervalUs = math::Max(outReport.LongestIntervalUs, intervalUs);
            }
        }
        isLost = false;
        if (outPoses.TryAdd(pose) == false)
        {
            return Fail(outError, Status::OutOfMemory, "take");
        }
    }
    outReport.TrackedCount = outPoses.GetSize();
    outReport.FirstTick = outPoses[0].Tick;
    outReport.LastTick = outPoses.GetLast().Tick;
    return Status::Success;
}

void StabilizeCameraTakePath(uint64 smoothingUs, Array<CameraTakePose>& inoutPoses) noexcept
{
    usize first = 0;
    for (usize index = 1; index <= inoutPoses.GetSize(); ++index)
    {
        if (index == inoutPoses.GetSize() || inoutPoses[index].Segment != inoutPoses[first].Segment)
        {
            StabilizeSegment(smoothingUs, first, index - 1, inoutPoses);
            first = index;
        }
    }
}

Status MeasureCameraTakeMarks(const CameraTake& take,
                              const CameraTakeImport& settings,
                              const Array<CameraTakePose>& poses,
                              CameraTakeReport& inoutReport,
                              SequenceContentError& outError) noexcept
{
    const camera::CameraPose& start = settings.Camera.Camera.Pose;
    const float64 units = settings.UnitsPerMetre;
    const float64 verticalFov = static_cast<float64>(settings.Camera.Camera.Lens.VerticalFov);
    const math::Vector3d subjectWorld = start.Position + RotateWide(start.Orientation, take.SubjectStart * units);
    float64 measuredSquared = 0;
    float64 knownByMeasured = 0;
    usize next = 1;
    for (const CameraTakeMark& mark : take.Marks)
    {
        CameraTakeMarkReport report;
        while (next < poses.GetSize() && poses[next].CaptureUs < mark.CaptureUs)
        {
            ++next;
        }
        if (next < poses.GetSize() && mark.CaptureUs >= poses[next - 1].CaptureUs &&
            (poses[next].Segment == poses[next - 1].Segment || mark.CaptureUs == poses[next].CaptureUs))
        {
            report.IsTracked = true;
            const CameraTakePose& left = poses[next - 1];
            const CameraTakePose& right = poses[next];
            const float64 alpha = static_cast<float64>(mark.CaptureUs - left.CaptureUs) /
                                  static_cast<float64>(right.CaptureUs - left.CaptureUs);
            const camera::CameraPose known
            {
                .Position = start.Position + RotateWide(start.Orientation, mark.LensToStart.Position * units),
                .Orientation = start.Orientation * mark.LensToStart.Orientation,
            };
            math::Vector3d knownPoint;
            const bool canFrame = take.HasSubject == true && mark.HasRotation == true &&
                                  TryProject(known, verticalFov, subjectWorld, knownPoint) == true;
            report.HasFraming = canFrame;
            const auto measure = [&](const camera::CameraPose& from, const camera::CameraPose& to) noexcept {
                CameraTakeError error;
                const camera::CameraPose pose
                {
                    .Position = from.Position + (to.Position - from.Position) * alpha,
                    .Orientation =
                        gameplay::sequencer::InterpolateSequenceRotation(from.Orientation, to.Orientation, alpha),
                };
                error.Position = math::Distance(pose.Position, known.Position) / units;
                error.Rotation = mark.HasRotation == true ? MeasureAngle(pose.Orientation, known.Orientation) : 0;
                math::Vector3d point;
                if (canFrame == true)
                {
                    report.HasFraming =
                        report.HasFraming == true && TryProject(pose, verticalFov, subjectWorld, point) == true;
                    error.Framing = math::Distance(point, knownPoint);
                }
                return error;
            };
            report.Raw = measure(left.Raw, right.Raw);
            report.Stabilized = measure(left.Shown, right.Shown);
            if (right.Origin == poses[0].Origin)
            {
                const math::Vector3d rawWorld = left.Raw.Position + (right.Raw.Position - left.Raw.Position) * alpha;
                const math::Vector3d measured =
                    RotateWide(math::Conjugate(start.Orientation), rawWorld - start.Position) * (1 / units);
                measuredSquared += math::Dot(measured, measured);
                knownByMeasured += math::Dot(mark.LensToStart.Position, measured);
            }
        }
        if (inoutReport.Marks.TryAdd(report) == false)
        {
            return Fail(outError, Status::OutOfMemory, "take");
        }
    }
    if (measuredSquared >= MIN_SCALE_TRAVEL_METRES * MIN_SCALE_TRAVEL_METRES && knownByMeasured > 0)
    {
        inoutReport.FittedScale = settings.TrackingScale * knownByMeasured / measuredSquared;
    }
    return Status::Success;
}
} // namespace ludus::content::sequence_content::internal
