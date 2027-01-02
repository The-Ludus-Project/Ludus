#include <ludus/content/sequence_content/camera_take.h>

#include <ludus/content/sequence_content/sequence_edit.h>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include "internal/camera_take_path.h"
#include "internal/sequence_content_common.h"

namespace ludus::content::sequence_content
{
namespace
{
namespace camera = gameplay::camera;
namespace math = foundation::math;
namespace sequencer = gameplay::sequencer;
using foundation::Array;
using foundation::float64;
using internal::CameraTakePose;
using internal::FieldPath;
using sequencer::SequenceChannel;
using sequencer::SequenceInterpolation;
using Status = SequenceContentStatus;

/// Allowance for narrowing a key's interpolation fraction and rotation to the runtime's float32 values.
constexpr float64 SAMPLING_ROUNDING = 1.0e-5;

Status Reject(SequenceContentError& outError, std::string_view member, std::string_view reason) noexcept
{
    return internal::FailWithReason(outError, Status::InvalidSequence, FieldPath("camera take").Member(member), reason);
}

bool IsPositive(float64 value) noexcept
{
    return math::IsFinite(value) == true && value > 0;
}

/// Distance between the path at one sample and a straight key span over it: World units or radians.
float64 MeasureSpan(SequenceChannel channel,
                    const CameraTakePose& left,
                    const CameraTakePose& right,
                    const CameraTakePose& sample) noexcept
{
    const float64 alpha = static_cast<float64>(sample.Tick - left.Tick) / static_cast<float64>(right.Tick - left.Tick);
    if (channel == SequenceChannel::CameraPosition)
    {
        return math::Distance(left.Shown.Position + (right.Shown.Position - left.Shown.Position) * alpha,
                              sample.Shown.Position);
    }
    return internal::MeasureAngle(
        sequencer::InterpolateSequenceRotation(left.Shown.Orientation, right.Shown.Orientation, alpha),
        sample.Shown.Orientation);
}

/// Keep the fewest samples a split at the worst error finds, so that straight spans between them stay within a bound.
///
/// Thanks to David H. Douglas and Thomas K. Peucker, "Algorithms for the Reduction of the Number of Points Required to
/// Represent a Digitized Line or its Caricature", Cartographica 10(2), 1973, pp. 112-122,
/// https://doi.org/10.3138/FM57-6770-U75U-7727, method 2. Ludus measures the error at equal times instead of the
/// distance to the line, so timing is kept as well as shape, and never spans a gap.
Status ReducePath(SequenceChannel channel,
                  float64 maximumError,
                  const Array<CameraTakePose>& poses,
                  Array<SequenceKey>& outKeys,
                  SequenceContentError& outError) noexcept
{
    struct Span final
    {
        usize First = 0;
        usize Last = 0;
    };
    Array<bool> isKept;
    Array<Span> pending;
    const auto noMemory = [&outError]() noexcept {
        return internal::Fail(outError, Status::OutOfMemory, "camera take");
    };
    if (isKept.TryResize(poses.GetSize(), false) == false)
    {
        return noMemory();
    }
    usize first = 0;
    for (usize index = 1; index <= poses.GetSize(); ++index)
    {
        if (index == poses.GetSize() || poses[index].Segment != poses[first].Segment)
        {
            isKept[first] = true;
            isKept[index - 1] = true;
            if (pending.TryAdd({first, index - 1}) == false)
            {
                return noMemory();
            }
            first = index;
        }
    }
    while (pending.IsEmpty() == false)
    {
        const Span span = pending.GetLast();
        pending.RemoveLast();
        float64 worst = maximumError;
        usize split = span.First;
        for (usize index = span.First + 1; index < span.Last; ++index)
        {
            const float64 error = MeasureSpan(channel, poses[span.First], poses[span.Last], poses[index]);
            if (error > worst)
            {
                worst = error;
                split = index;
            }
        }
        if (split != span.First)
        {
            isKept[split] = true;
            if (pending.TryAdd({span.First, split}) == false || pending.TryAdd({split, span.Last}) == false)
            {
                return noMemory();
            }
        }
    }
    for (usize index = 0; index < poses.GetSize(); ++index)
    {
        const CameraTakePose& pose = poses[index];
        if (isKept[index] == false)
        {
            continue;
        }
        const bool isBeforeGap = index + 1 < poses.GetSize() && poses[index + 1].Segment != pose.Segment;
        const SequenceKey key
        {
            .Tick = pose.Tick,
            .Channel = channel,
            .Interpolation = isBeforeGap == true ? SequenceInterpolation::Step : SequenceInterpolation::Linear,
            .PositionWorld = pose.Shown.Position,
            .Rotation = pose.Shown.Orientation,
        };
        if (outKeys.TryAdd(key) == false)
        {
            return noMemory();
        }
    }
    return Status::Success;
}

Status AddTrack(uint64 bindingId,
                const MessageText& generation,
                const Array<SequenceKey>& keys,
                SequenceDocument& inoutDocument,
                SequenceContentError& outError) noexcept
{
    const SequenceTrackRecord track
    {
        .Generation = generation,
        .TrackId = GetNextSequenceId(inoutDocument),
        .BindingId = bindingId,
        .Channel = keys[0].Channel,
    };
    const Status added = TryAddSequenceTrack(track, keys[0], inoutDocument, outError);
    return added == Status::Success
               ? TryReplaceSequenceKeys(track.TrackId, {keys.GetData(), keys.GetSize()}, inoutDocument, outError)
               : added;
}

/// Show the camera from its first to its last key, with a cut where tracking resumed after each gap.
Status
SelectTake(const CameraTakeReport& report, SequenceDocument& inoutDocument, SequenceContentError& outError) noexcept
{
    const uint64 endTick = report.LastTick + 1;
    const bool isOnlyCamera = inoutDocument.CameraSelection.GetSize() == 1 &&
                              inoutDocument.CameraSelection[0].CameraBindingId == report.BindingId;
    uint64 followingCamera = 0;
    for (const sequencer::SequenceCameraInterval& interval : inoutDocument.CameraSelection)
    {
        if (endTick >= interval.StartTick && endTick < interval.EndTick)
        {
            followingCamera = interval.CameraBindingId;
        }
    }
    for (usize index = inoutDocument.CameraSelection.GetSize(); index-- > 0;)
    {
        const uint64 cut = inoutDocument.CameraSelection[index].StartTick;
        if (index != 0 && cut > report.FirstTick && cut <= report.LastTick)
        {
            const Status removed = TryRemoveSequenceCameraCut(cut, inoutDocument, outError);
            if (removed != Status::Success)
            {
                return removed;
            }
        }
    }
    Status status = Status::Success;
    // The first camera of a sequence is already selected for the whole playback range.
    if (followingCamera != 0 && followingCamera != report.BindingId)
    {
        status = TrySetSequenceCameraCut(endTick, followingCamera, inoutDocument, outError);
    }
    if (status == Status::Success && isOnlyCamera == false)
    {
        status = TrySetSequenceCameraCut(report.FirstTick, report.BindingId, inoutDocument, outError);
    }
    for (usize index = 0; index < report.Gaps.GetSize() && status == Status::Success; ++index)
    {
        status = TrySetSequenceCameraCut(report.Gaps[index].LastTick, report.BindingId, inoutDocument, outError);
    }
    return status;
}

/// Sample the finished camera at every recorded time and reject keys that miss the chosen path.
Status CheckPlayback(const CameraTakeImport& settings,
                     const Array<CameraTakePose>& poses,
                     const SequenceDocument& document,
                     CameraTakeReport& inoutReport,
                     SequenceContentError& outError) noexcept
{
    const usize binding = FindSequenceBinding(document, inoutReport.BindingId);
    sequencer::SequenceCameraTrack source
    {
        .BindingId = inoutReport.BindingId,
        .BaseSample = document.Bindings[binding].Camera,
    };
    for (const SequenceTrackRecord& track : document.Tracks)
    {
        if (track.BindingId == inoutReport.BindingId && track.Channel == SequenceChannel::CameraPosition)
        {
            source.PositionKeys = {document.PositionKeys.GetData() + track.KeyOffset, track.KeyCount};
        }
        else if (track.BindingId == inoutReport.BindingId && track.Channel == SequenceChannel::CameraRotation)
        {
            source.RotationKeys = {document.RotationKeys.GetData() + track.KeyOffset, track.KeyCount};
        }
    }
    sequencer::PreparedSequence prepared;
    if (sequencer::TryPrepareSequence({ .Cameras = {&source, 1} }, GetSequenceContentLimits().Sampler, prepared) !=
        sequencer::SequenceStatus::Success)
    {
        return Reject(outError, "keys", "The camera cannot play. Check the starting camera and free memory.");
    }
    for (const CameraTakePose& pose : poses)
    {
        camera::CameraSample sample;
        if (sequencer::TryEvaluateSequenceCamera(prepared, inoutReport.BindingId, {pose.Tick}, sample) !=
            sequencer::SequenceStatus::Success)
        {
            return Reject(outError, "keys", "The camera cannot play. Check its lens and the key times.");
        }
        inoutReport.PositionError =
            math::Max(inoutReport.PositionError, math::Distance(sample.Pose.Position, pose.Shown.Position));
        inoutReport.RotationError = math::Max(inoutReport.RotationError,
                                              internal::MeasureAngle(sample.Pose.Orientation, pose.Shown.Orientation));
    }
    if (inoutReport.PositionError > settings.PositionError + SAMPLING_ROUNDING ||
        inoutReport.RotationError > settings.RotationError + SAMPLING_ROUNDING)
    {
        return Reject(outError, "keys", "Playback misses the requested error. Allow a larger error.");
    }
    return Status::Success;
}
} // namespace

SequenceContentStatus TryImportCameraTake(const CameraTake& take,
                                          const CameraTakeImport& settings,
                                          SequenceDocument& inoutDocument,
                                          CameraTakeReport& outReport,
                                          SequenceContentError& outError) noexcept
{
    outReport = {};
    Status status = TryValidateCameraTake(take, outError);
    if (status != Status::Success)
    {
        return status;
    }
    if (IsPositive(settings.TrackingScale) == false || IsPositive(settings.UnitsPerMetre) == false)
    {
        return Reject(outError, "scale", "Enter positive scales.");
    }
    if (IsPositive(settings.PositionError) == false || IsPositive(settings.RotationError) == false)
    {
        return Reject(outError, "error", "Enter positive position and rotation errors.");
    }
    if (settings.SmoothingUs > MAX_CAMERA_TAKE_SMOOTHING_US)
    {
        return Reject(outError, "stabilization", "Use a half window of at most two seconds.");
    }
    if (settings.Camera.Kind != sequencer::SequenceBindingKind::SequenceCamera ||
        settings.Camera.Camera.Lens.Projection == camera::CameraProjection::OrthographicFinite)
    {
        return Reject(outError, "camera", "Start from a perspective sequence camera.");
    }
    if (take.Lens == CameraTakeLens::Device && settings.Camera.HasPhysicalSettings == true)
    {
        return Reject(outError,
                      "lens",
                      "The take sets the device's field of view. Start from a camera without physical lens settings.");
    }
    if (settings.StartTick < inoutDocument.PlaybackStartTick || settings.StartTick >= inoutDocument.PlaybackEndTick)
    {
        return Reject(outError, "start", "Move the playhead inside the playback range.");
    }
    CameraTakeImport request = settings;
    if (take.Lens == CameraTakeLens::Device)
    {
        request.Camera.Camera.Lens.VerticalFov = take.VerticalFov;
    }
    Array<CameraTakePose> poses;
    status = internal::BuildCameraTakePath(take, request, inoutDocument.TicksPerSecond, poses, outReport, outError);
    if (status != Status::Success)
    {
        return status;
    }
    if (request.SmoothingUs != 0)
    {
        internal::StabilizeCameraTakePath(request.SmoothingUs, poses);
    }
    for (const CameraTakePose& pose : poses)
    {
        outReport.PositionChange =
            math::Max(outReport.PositionChange, math::Distance(pose.Raw.Position, pose.Shown.Position));
        outReport.RotationChange =
            math::Max(outReport.RotationChange, internal::MeasureAngle(pose.Raw.Orientation, pose.Shown.Orientation));
    }
    Array<SequenceKey> positions;
    Array<SequenceKey> rotations;
    status = internal::MeasureCameraTakeMarks(take, request, poses, outReport, outError);
    if (status == Status::Success)
    {
        status = ReducePath(SequenceChannel::CameraPosition, request.PositionError, poses, positions, outError);
    }
    if (status == Status::Success)
    {
        status = ReducePath(SequenceChannel::CameraRotation, request.RotationError, poses, rotations, outError);
    }
    if (status != Status::Success)
    {
        return status;
    }
    outReport.PositionKeyCount = positions.GetSize();
    outReport.RotationKeyCount = rotations.GetSize();
    if (positions.GetSize() + rotations.GetSize() > request.MaxKeys)
    {
        return Reject(
            outError,
            "keys",
            "The move needs more keys than the budget. Increase Max keys, allow a larger error or stabilize.");
    }
    SequenceDocument draft;
    status = internal::CopyDocument(inoutDocument, draft, outError);
    if (status != Status::Success)
    {
        return status;
    }
    if (outReport.LastTick == ~uint64{0})
    {
        return Reject(outError, "start", "Start the take earlier. It passes the end of the sequence clock.");
    }
    if (outReport.LastTick >= draft.PlaybackEndTick)
    {
        status = TrySetSequencePlaybackRange(draft.PlaybackStartTick, outReport.LastTick + 1, draft, outError);
    }
    request.Camera.BindingId = GetNextSequenceId(draft);
    outReport.BindingId = request.Camera.BindingId;
    if (status == Status::Success)
    {
        status = TryAddSequenceBinding(request.Camera, draft, outError);
    }
    if (status == Status::Success)
    {
        status = AddTrack(request.Camera.BindingId, request.Generation, positions, draft, outError);
    }
    if (status == Status::Success)
    {
        status = AddTrack(request.Camera.BindingId, request.Generation, rotations, draft, outError);
    }
    if (status == Status::Success)
    {
        status = SelectTake(outReport, draft, outError);
    }
    if (status == Status::Success)
    {
        status = CheckPlayback(request, poses, draft, outReport, outError);
    }
    if (status == Status::Success)
    {
        inoutDocument = foundation::Move(draft);
    }
    return status;
}
} // namespace ludus::content::sequence_content
