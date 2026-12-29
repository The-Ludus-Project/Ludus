#include <ludus/gameplay/sequencer/camera_rail.hpp>

#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::sequencer
{
using foundation::float64;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;
namespace geometry = foundation::geometry;
namespace math = foundation::math;

namespace
{
constexpr usize MAX_DISTANCE_ITERATIONS = 128;

SequenceStatus GetSequenceStatus(geometry::GeometryStatus status) noexcept
{
    switch (status)
    {
        case geometry::GeometryStatus::Success:
            return SequenceStatus::Success;
        case geometry::GeometryStatus::MissingCache:
            return SequenceStatus::Unprepared;
        case geometry::GeometryStatus::InvalidArgument:
            return SequenceStatus::InvalidArgument;
        case geometry::GeometryStatus::BudgetExceeded:
            return SequenceStatus::BudgetExceeded;
        default:
            return SequenceStatus::OutOfRange;
    }
}

geometry::TrackTime
GetShotTime(SequenceTime time, const SequenceCameraInterval& interval, uint32 ticksPerSecond) noexcept
{
    const uint64 elapsedTicks = time.Tick - interval.StartTick;
    // Keep the whole seconds separate from the exact remainder until conversion to the scalar track's clock.
    const uint64 elapsedSeconds = elapsedTicks / ticksPerSecond;
    const uint64 remainingTicks = elapsedTicks % ticksPerSecond;
    const float64 fractionalTick = static_cast<float64>(time.Numerator) / time.Denominator;
    const float64 fractionalSecond = (static_cast<float64>(remainingTicks) + fractionalTick) / ticksPerSecond;
    return {static_cast<float64>(elapsedSeconds) + fractionalSecond};
}

SequenceStatus TryEvaluateDistance(const SequenceRailShot& shot,
                                   geometry::TrackTime time,
                                   SequenceRailCameraSample& inoutSample) noexcept
{
    // Thanks to Kim L. Shelley and Donald P. Greenberg, "Path Specification and
    // Path Coherence", SIGGRAPH '82, pp. 157–166, https://doi.org/10.1145/800064.801276.
    // Timing supplies a distance independently of the spatial curve and its orientation and lens.
    if (shot.TimingOrNull != nullptr)
    {
        geometry::TrackSample timing;
        const SequenceStatus status = GetSequenceStatus(geometry::TryEvaluateTrack(shot.TimingOrNull->GetView(),
                                                                                   time,
                                                                                   geometry::BoundaryPolicy::Hold,
                                                                                   geometry::SpanSide::Outgoing,
                                                                                   timing));
        if (status != SequenceStatus::Success)
        {
            return status;
        }
        inoutSample.RequestedDistance = static_cast<float64>(timing.Value);
        inoutSample.RequestedSpeed = static_cast<float64>(timing.DerivativePerSecond);
        return SequenceStatus::Success;
    }
    if (math::IsFinite(shot.StartDistance) == false || math::IsFinite(shot.Speed) == false)
    {
        return SequenceStatus::InvalidArgument;
    }
    inoutSample.RequestedDistance = shot.StartDistance + shot.Speed * time.Seconds;
    inoutSample.RequestedSpeed = shot.Speed;
    return SequenceStatus::Success;
}

SequenceStatus TryApplyRail(const geometry::PathView& path,
                            const geometry::DistanceMapView& distance,
                            const geometry::FramesView& frames,
                            const SequenceRailShot& shot,
                            geometry::TrackTime time,
                            SequenceRailCameraSample& inoutSample) noexcept
{
    if (shot.ShouldUseTransportedFrame == false && shot.RollOrNull != nullptr)
    {
        return SequenceStatus::InvalidArgument;
    }

    SequenceStatus status = TryEvaluateDistance(shot, time, inoutSample);
    if (status != SequenceStatus::Success)
    {
        return status;
    }
    const geometry::DistanceQuery query
    {
        .Distance = {inoutSample.RequestedDistance},
        .Policy = shot.DistanceBoundary,
        .MaxIterations = MAX_DISTANCE_ITERATIONS,
    };
    geometry::DistanceResolution resolution;
    status = GetSequenceStatus(geometry::TryResolveDistance(path, distance, query, resolution));
    if (status != SequenceStatus::Success)
    {
        return status;
    }

    math::Vector3 positionRelative;
    if (shot.ShouldUseTransportedFrame == true)
    {
        geometry::TrackSample roll;
        if (shot.RollOrNull != nullptr)
        {
            status = GetSequenceStatus(geometry::TryEvaluateTrack(shot.RollOrNull->GetView(),
                                                                  time,
                                                                  geometry::BoundaryPolicy::Hold,
                                                                  geometry::SpanSide::Outgoing,
                                                                  roll));
            if (status != SequenceStatus::Success)
            {
                return status;
            }
        }
        geometry::TransportedFrame frame;
        status = GetSequenceStatus(
            geometry::TryEvaluateFrame(path, frames, resolution.Parameter, static_cast<float64>(roll.Value), frame));
        if (status != SequenceStatus::Success)
        {
            return status;
        }
        const math::Matrix3 cameraToWorld{{frame.Binormal, frame.Normal, -frame.Tangent}};
        if (math::TryToRotation(cameraToWorld, inoutSample.Camera.Pose.Orientation) != math::MathStatus::Success)
        {
            return SequenceStatus::OutOfRange;
        }
        positionRelative = frame.Position;
    }
    else
    {
        status = GetSequenceStatus(geometry::TryEvaluatePath(path, resolution.Parameter, positionRelative));
        if (status != SequenceStatus::Success)
        {
            return status;
        }
    }
    const math::Vector3d offsetWorld{
        static_cast<float64>(positionRelative.X),
        static_cast<float64>(positionRelative.Y),
        static_cast<float64>(positionRelative.Z),
    };
    inoutSample.Camera.Pose.Position = path.Origin + offsetWorld;
    inoutSample.HasRail = true;
    inoutSample.PathRevision = path.Revision;
    return camera::ValidateCameraSample(inoutSample.Camera) == camera::CameraStatus::Success
               ? SequenceStatus::Success
               : SequenceStatus::OutOfRange;
}
} // namespace

bool PreparedCameraRail::IsPrepared() const noexcept
{
    return mPath.IsEmpty() == false;
}

float64 PreparedCameraRail::GetLength() const noexcept
{
    return mDistance.IsEmpty() ? 0.0 : mDistance.GetView().TotalEstimate;
}

geometry::GeometryStatus TryPrepareCameraRail(geometry::PreparedPath&& other,
                                              const geometry::DistancePreparation& distance,
                                              const geometry::FramePreparation* framesOrNull,
                                              PreparedCameraRail& outRail,
                                              geometry::GeometryDiagnostic* outDiagnosticOrNull) noexcept
{
    PreparedCameraRail candidate;
    const geometry::PathView path = other.GetView();
    const geometry::GeometryStatus distanceStatus =
        geometry::TryBuildDistanceMap(path, distance, candidate.mDistance, outDiagnosticOrNull);
    if (distanceStatus != geometry::GeometryStatus::Success)
    {
        return distanceStatus;
    }
    if (framesOrNull != nullptr)
    {
        const geometry::GeometryStatus frameStatus = geometry::TryBuildFrames(path,
                                                                              candidate.mDistance.GetView(),
                                                                              *framesOrNull,
                                                                              candidate.mFrames,
                                                                              outDiagnosticOrNull);
        if (frameStatus != geometry::GeometryStatus::Success)
        {
            return frameStatus;
        }
    }
    candidate.mPath = foundation::Move(other);
    outRail = foundation::Move(candidate);
    return geometry::GeometryStatus::Success;
}

SequenceStatus TryEvaluateSequenceRailCamera(const PreparedSequencePlan& plan,
                                             SequenceTime time,
                                             bool shouldLoop,
                                             foundation::BorrowedView<const SequenceRailShot> shots,
                                             SequenceRailCameraSample& outSample) noexcept
{
    return TryEvaluateSequenceRailCamera(plan, time, shouldLoop, shots, {}, outSample);
}

SequenceStatus TryEvaluateSequenceRailCamera(const PreparedSequencePlan& plan,
                                             SequenceTime time,
                                             bool shouldLoop,
                                             foundation::BorrowedView<const SequenceRailShot> shots,
                                             const camera::PhysicalCameraView& view,
                                             SequenceRailCameraSample& outSample) noexcept
{
    if (shots.IsValid() == false)
    {
        return SequenceStatus::InvalidArgument;
    }
    SequenceRailCameraSample candidate;
    if (shouldLoop == true && plan.IsPrepared() == true && time.Tick >= plan.GetPlaybackEndTick())
    {
        const uint64 startTick = plan.GetPlaybackStartTick();
        const uint64 elapsedTicks = time.Tick - startTick;
        const uint64 duration = plan.GetPlaybackEndTick() - startTick;
        candidate.LoopIndex = elapsedTicks / duration;
        time.Tick = startTick + elapsedTicks % duration;
    }
    SequenceStatus status = TryEvaluateSequenceCameraSelection(plan, time, candidate.Selection);
    if (status != SequenceStatus::Success)
    {
        return status;
    }
    const foundation::BorrowedView<const SequenceCameraInterval> intervals = plan.GetCameraSelection();
    if (shots.IsEmpty() == false && shots.GetSize() != intervals.GetSize())
    {
        return SequenceStatus::InvalidArgument;
    }
    const uint64 bindingId = candidate.Selection.CameraBindingId;
    status = TryEvaluateSequenceCamera(plan.GetSequence(), bindingId, time, view, candidate.Camera);
    if (status != SequenceStatus::Success)
    {
        return status;
    }
    if (shots.IsEmpty() == false)
    {
        const usize intervalIndex = candidate.Selection.IntervalIndex;
        const SequenceRailShot& shot = shots[intervalIndex];
        const PreparedCameraRail* railOrNull = shot.RailOrNull;
        if (railOrNull != nullptr)
        {
            if (plan.GetSequence().HasCameraPositionKeys(bindingId) == true)
            {
                return SequenceStatus::ConflictingWriter;
            }
            const geometry::TrackTime localTime = GetShotTime(time, intervals[intervalIndex], plan.GetTicksPerSecond());
            status = TryApplyRail(railOrNull->mPath.GetView(),
                                  railOrNull->mDistance.GetView(),
                                  railOrNull->mFrames.GetView(),
                                  shot,
                                  localTime,
                                  candidate);
            if (status != SequenceStatus::Success)
            {
                return status;
            }
        }
    }

    outSample = candidate;
    return SequenceStatus::Success;
}
} // namespace ludus::gameplay::sequencer
