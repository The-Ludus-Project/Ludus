#include <ludus/runtime/sequence_capture/plan.hpp>

#include <ludus/content/limits.h>
#include <ludus/foundation/base/checked_integer.hpp>

#include "png_encoder.h"

namespace ludus::runtime::sequence_capture
{
namespace
{
namespace sequencer = gameplay::sequencer;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

SequenceCaptureStatus ToCaptureStatus(sequencer::SequenceStatus status) noexcept
{
    switch (status)
    {
        case sequencer::SequenceStatus::Success:
            return SequenceCaptureStatus::Success;
        case sequencer::SequenceStatus::OutOfRange:
            return SequenceCaptureStatus::OutOfRange;
        case sequencer::SequenceStatus::OutOfMemory:
            return SequenceCaptureStatus::OutOfMemory;
        case sequencer::SequenceStatus::BudgetExceeded:
            return SequenceCaptureStatus::LimitExceeded;
        default:
            return SequenceCaptureStatus::InvalidSequence;
    }
}

sequencer::SequenceFrameSchedule GetSchedule(const SequenceCapturePlan& plan) noexcept
{
    const sequencer::PreparedSequencePlan& sequence = plan.GetSequencePlan();
    return
    {
        .Rate = plan.GetRate(),
        .TicksPerSecond = sequence.GetTicksPerSecond(),
        .StartTick = sequence.GetPlaybackStartTick(),
    };
}

/// Whether ordinal's time lies at or after the exclusive playback end. Ordinals whose time
/// is not representable lie beyond every representable end.
bool IsAtOrAfterEnd(uint64 ordinal, const sequencer::SequenceFrameSchedule& schedule, uint64 endTick) noexcept
{
    sequencer::SequenceTime time;
    if (sequencer::TryGetSequenceFrameTime(schedule, ordinal, time) != sequencer::SequenceStatus::Success)
    {
        return true;
    }
    // The fraction is below one tick and endTick is whole, so the whole tick decides.
    return time.Tick >= endTick;
}

/// Count the ordinals whose time lies before endTick. Ordinal times increase strictly with
/// the ordinal, so the smallest ordinal at or after the end is found by doubling then bisection.
uint64 CountPlaybackFrames(const sequencer::SequenceFrameSchedule& schedule, uint64 endTick) noexcept
{
    uint64 below = 0;
    uint64 above = 1;
    while (IsAtOrAfterEnd(above, schedule, endTick) == false)
    {
        below = above;
        if (foundation::TryMultiply(above, uint64{2}, above) == false)
        {
            return below + 1;
        }
    }
    while (above - below > 1)
    {
        const uint64 middle = below + (above - below) / 2;
        if (IsAtOrAfterEnd(middle, schedule, endTick) == true)
        {
            above = middle;
        }
        else
        {
            below = middle;
        }
    }
    return above;
}

SequenceCaptureStatus Fail(SequenceCaptureStatus status, SequenceCaptureDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic.Status = status;
    return status;
}
} // namespace

SequenceCapturePlan::SequenceCapturePlan(SequenceCapturePlan&& other) noexcept
    : mScene(foundation::Move(other.mScene)), mRate(other.mRate), mFirstOrdinal(other.mFirstOrdinal),
      mEndOrdinal(other.mEndOrdinal), mPlaybackFrameCount(other.mPlaybackFrameCount), mWidth(other.mWidth),
      mHeight(other.mHeight)
{
    other.mFirstOrdinal = 0;
    other.mEndOrdinal = 0;
    other.mPlaybackFrameCount = 0;
}

SequenceCapturePlan& SequenceCapturePlan::operator=(SequenceCapturePlan&& other) noexcept
{
    if (this != &other)
    {
        mScene = foundation::Move(other.mScene);
        mRate = other.mRate;
        mFirstOrdinal = other.mFirstOrdinal;
        mEndOrdinal = other.mEndOrdinal;
        mPlaybackFrameCount = other.mPlaybackFrameCount;
        mWidth = other.mWidth;
        mHeight = other.mHeight;
        other.mFirstOrdinal = 0;
        other.mEndOrdinal = 0;
        other.mPlaybackFrameCount = 0;
    }
    return *this;
}

SequenceCaptureStatus TryGetSequenceCaptureImageBytes(uint32 width, uint32 height, usize& outBytes) noexcept
{
    if (width == 0 || height == 0)
    {
        return SequenceCaptureStatus::InvalidArgument;
    }
    usize bytes = 0;
    if (content::png::TryGetPngBytes(width, height, bytes) == false)
    {
        return SequenceCaptureStatus::LimitExceeded;
    }
    outBytes = bytes;
    return SequenceCaptureStatus::Success;
}

SequenceCaptureStatus TryPrepareSequenceCapture(const sequencer::SequenceDefinition& definition,
                                                const sequencer::SequenceSceneCatalog& catalog,
                                                const SequenceCaptureSettings& settings,
                                                SequenceCapturePlan& outPlan,
                                                SequenceCaptureDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    if (settings.Rate.Numerator == 0 || settings.Rate.Denominator == 0 || settings.Width == 0 || settings.Height == 0 ||
        settings.Width > MAX_SEQUENCE_CAPTURE_EXTENT || settings.Height > MAX_SEQUENCE_CAPTURE_EXTENT)
    {
        return Fail(SequenceCaptureStatus::InvalidArgument, outDiagnostic);
    }
    usize imageBytes = 0;
    if (TryGetSequenceCaptureImageBytes(settings.Width, settings.Height, imageBytes) !=
            SequenceCaptureStatus::Success ||
        imageBytes > content::MAX_SAVE_BYTES)
    {
        return Fail(SequenceCaptureStatus::LimitExceeded, outDiagnostic);
    }
    const sequencer::SequenceStatus validation =
        sequencer::TryValidateSequenceDefinition(definition, settings.Limits, outDiagnostic.Sequence);
    if (validation != sequencer::SequenceStatus::Success)
    {
        return Fail(ToCaptureStatus(validation), outDiagnostic);
    }
    SequenceCapturePlan candidate;
    const sequencer::SequenceExtractionSettings extraction{ .Limits = settings.Limits };
    const sequencer::SequenceStatus preparation =
        sequencer::TryPrepareSequenceScene(definition, catalog, extraction, candidate.mScene, outDiagnostic.Sequence);
    if (preparation == sequencer::SequenceStatus::UnsupportedChannel)
    {
        // A renderer that cannot apply the track would silently drop it, so it is an explicit failure.
        outDiagnostic.TrackId = outDiagnostic.Sequence.TrackId;
        return Fail(SequenceCaptureStatus::UnsupportedAnimation, outDiagnostic);
    }
    if (preparation != sequencer::SequenceStatus::Success)
    {
        return Fail(ToCaptureStatus(preparation), outDiagnostic);
    }
    candidate.mRate = settings.Rate;
    candidate.mWidth = settings.Width;
    candidate.mHeight = settings.Height;
    const uint64 playbackFrames =
        CountPlaybackFrames(GetSchedule(candidate), candidate.GetSequencePlan().GetPlaybackEndTick());
    uint64 endOrdinal = playbackFrames;
    if (settings.FrameCount != 0 && foundation::TryAdd(settings.FirstOrdinal, settings.FrameCount, endOrdinal) == false)
    {
        return Fail(SequenceCaptureStatus::OutOfRange, outDiagnostic);
    }
    if (settings.FirstOrdinal >= endOrdinal || endOrdinal > playbackFrames)
    {
        return Fail(SequenceCaptureStatus::OutOfRange, outDiagnostic);
    }
    if (endOrdinal - settings.FirstOrdinal > MAX_SEQUENCE_CAPTURE_FRAMES)
    {
        return Fail(SequenceCaptureStatus::LimitExceeded, outDiagnostic);
    }
    candidate.mFirstOrdinal = settings.FirstOrdinal;
    candidate.mEndOrdinal = endOrdinal;
    candidate.mPlaybackFrameCount = playbackFrames;
    // Whole-span check: interpolated lenses can collapse between valid keys.
    for (uint64 ordinal = candidate.mFirstOrdinal; ordinal < candidate.mEndOrdinal; ++ordinal)
    {
        SequenceCaptureFrame frame;
        const SequenceCaptureStatus sampled = TryGetSequenceCaptureFrame(candidate, ordinal, frame);
        if (sampled != SequenceCaptureStatus::Success)
        {
            outDiagnostic.HasOrdinal = true;
            outDiagnostic.Ordinal = ordinal;
            return Fail(sampled, outDiagnostic);
        }
    }
    outPlan = foundation::Move(candidate);
    return SequenceCaptureStatus::Success;
}

SequenceCaptureStatus
TryGetSequenceCaptureFrame(const SequenceCapturePlan& plan, uint64 ordinal, SequenceCaptureFrame& outFrame) noexcept
{
    if (plan.IsPrepared() == false)
    {
        return SequenceCaptureStatus::InvalidState;
    }
    if (ordinal < plan.GetFirstOrdinal() || ordinal >= plan.GetEndOrdinal())
    {
        return SequenceCaptureStatus::OutOfRange;
    }
    const sequencer::PreparedSequencePlan& sequence = plan.GetSequencePlan();
    SequenceCaptureFrame frame;
    frame.Ordinal = ordinal;
    sequencer::SequenceStatus status = sequencer::TryGetSequenceFrameTime(GetSchedule(plan), ordinal, frame.Time);
    if (status != sequencer::SequenceStatus::Success)
    {
        return ToCaptureStatus(status);
    }
    sequencer::SequenceCameraSelection selection;
    status = sequencer::TryEvaluateSequenceCameraSelection(sequence, frame.Time, selection);
    if (status != sequencer::SequenceStatus::Success)
    {
        return ToCaptureStatus(status);
    }
    // A camera with physical settings fits its sensor to the output, so its field of view depends on the extent.
    const gameplay::camera::PhysicalCameraView view
    {
        .ViewportAspect =
            static_cast<foundation::float32>(plan.GetWidth()) / static_cast<foundation::float32>(plan.GetHeight()),
    };
    status = sequencer::TryEvaluateSequenceCamera(sequence.GetSequence(),
                                                  selection.CameraBindingId,
                                                  frame.Time,
                                                  view,
                                                  frame.Camera);
    if (status != sequencer::SequenceStatus::Success)
    {
        return ToCaptureStatus(status);
    }
    frame.CameraBindingId = selection.CameraBindingId;
    frame.CameraIntervalIndex = selection.IntervalIndex;
    frame.Camera.PresentationSequence = ordinal;
    frame.Camera.DiscontinuityRevision = selection.IntervalIndex;
    if (gameplay::camera::ValidateCameraSample(frame.Camera) != gameplay::camera::CameraStatus::Success)
    {
        return SequenceCaptureStatus::OutOfRange;
    }
    outFrame = frame;
    return SequenceCaptureStatus::Success;
}

SequenceCaptureStatus TrySelectSequenceProof(const SequenceCapturePlan& plan,
                                             foundation::Array<uint64>& outOrdinals) noexcept
{
    if (plan.IsPrepared() == false)
    {
        return SequenceCaptureStatus::InvalidArgument;
    }
    const uint64 first = plan.GetFirstOrdinal();
    const uint64 end = plan.GetEndOrdinal();
    uint64 cut = end;
    usize interval = 0;
    for (uint64 ordinal = first; ordinal < end; ++ordinal)
    {
        SequenceCaptureFrame frame;
        const SequenceCaptureStatus sampled = TryGetSequenceCaptureFrame(plan, ordinal, frame);
        if (sampled != SequenceCaptureStatus::Success)
        {
            return sampled;
        }
        if (ordinal != first && interval != frame.CameraIntervalIndex)
        {
            cut = ordinal;
            break;
        }
        interval = frame.CameraIntervalIndex;
    }
    foundation::Array<uint64> proof;
    for (uint64 ordinal = first; ordinal < end; ++ordinal)
    {
        const bool isNeighbor = cut < end && (ordinal < cut ? cut - ordinal <= 2 : ordinal - cut <= 1);
        if ((ordinal == first || ordinal == first + plan.GetFrameCount() / 2 || ordinal == end - 1 ||
             isNeighbor == true) &&
            proof.TryAdd(ordinal) == false)
        {
            return SequenceCaptureStatus::OutOfMemory;
        }
    }
    outOrdinals = foundation::Move(proof);
    return SequenceCaptureStatus::Success;
}

SequenceCaptureStatus
TryExtractSequenceCaptureOverrides(const SequenceCapturePlan& plan,
                                   uint64 ordinal,
                                   foundation::BorrowedView<sequencer::SequenceTargetOverride> outOverrides) noexcept
{
    if (plan.IsPrepared() == false)
    {
        return SequenceCaptureStatus::InvalidState;
    }
    if (ordinal < plan.GetFirstOrdinal() || ordinal >= plan.GetEndOrdinal())
    {
        return SequenceCaptureStatus::OutOfRange;
    }
    sequencer::SequenceTime time;
    sequencer::SequenceStatus status = sequencer::TryGetSequenceFrameTime(GetSchedule(plan), ordinal, time);
    if (status == sequencer::SequenceStatus::Success)
    {
        status = sequencer::TryExtractSequenceOverrides(plan.GetScene(), time, outOverrides);
    }
    return status == sequencer::SequenceStatus::InvalidArgument ? SequenceCaptureStatus::InvalidArgument
                                                                : ToCaptureStatus(status);
}
} // namespace ludus::runtime::sequence_capture
