#include <ludus/content/sequence_content/sequence_edit.h>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/geometry/distance.hpp>
#include <ludus/foundation/geometry/path.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include "internal/sequence_content_common.h"

namespace ludus::content::sequence_content
{
namespace
{
namespace geometry = foundation::geometry;
namespace math = foundation::math;
using foundation::Array;
using foundation::float32;
using foundation::float64;
using gameplay::sequencer::SequenceChannel;
using Status = SequenceContentStatus;
constexpr geometry::WorkLimits LIMITS
{
    .MaxSpans = 4096,
    .MaxLeaves = 65536,
    .MaxDepth = 32,
    .MaxSubdivisions = 65536,
    .MaxIterations = 128,
    .MaxPreparedBytes = 16U << 20U,
};
constexpr float64 ANGLE_RADIANS = 0.001;
constexpr float64 DISTANCE_SHARE = 0.001;
constexpr uint64 MAX_EXACT_DURATION = uint64{1} << 52;

struct Knot final
{
    uint64 Tick = 0;
    usize Point = 0;
    float64 Distance = 0;
};

math::Vector3d GetPosition(const SequenceKey& key) noexcept
{
    if (key.Channel == SequenceChannel::CameraPosition)
    {
        return key.PositionWorld;
    }
    return {static_cast<float64>(key.Vector.X), static_cast<float64>(key.Vector.Y), static_cast<float64>(key.Vector.Z)};
}

bool HasClearance(const SequenceTravel& travel, math::Vector3d first, math::Vector3d last) noexcept
{
    if (last.X < first.X)
    {
        const math::Vector3d previous = first;
        first = last;
        last = previous;
    }
    if (first.X > travel.EndX || last.X < travel.StartX)
    {
        return true;
    }
    if (first.X == last.X)
    {
        return math::Min(first.Y, last.Y) >= travel.MinimumY;
    }
    const auto height = [first, last](float64 x) noexcept {
        return first.Y + (last.Y - first.Y) * ((x - first.X) / (last.X - first.X));
    };
    return math::Min(height(math::Max(first.X, travel.StartX)), height(math::Min(last.X, travel.EndX))) >=
           travel.MinimumY;
}

class TravelBake final
{
public:
    TravelBake(const SequenceTravel& travel, SequenceTravelReport& outReport, SequenceContentError& outError) noexcept
        : mTravel(travel), mReport(outReport), mError(outError)
    {
    }

    Status Build(SequenceDocument& inoutDocument) noexcept
    {
        const usize index = FindSequenceTrack(inoutDocument, mTravel.TrackId);
        if (index >= inoutDocument.Tracks.GetSize())
        {
            return reject("Select an existing position track.");
        }
        const SequenceTrackRecord& track = inoutDocument.Tracks[index];
        mChannel = track.Channel;
        if ((mChannel != SequenceChannel::Translation && mChannel != SequenceChannel::CameraPosition) ||
            track.KeyCount < 2 || track.KeyCount > LIMITS.MaxSpans || mTravel.Duration == 0 ||
            mTravel.Duration > MAX_EXACT_DURATION || mTravel.MaxKeys < 2 ||
            math::IsFinite(mTravel.PositionError) == false || mTravel.PositionError <= 0 ||
            (mTravel.Timing != TravelTiming::Authored && mTravel.Timing != TravelTiming::ConstantSpeed))
        {
            return reject(
                "Use 2 to 4096 position keys, positive duration and tolerance, and a budget of at least two keys.");
        }
        if (mTravel.ShouldCheckClearance == true &&
            (math::IsFinite(mTravel.StartX) == false || math::IsFinite(mTravel.EndX) == false ||
             math::IsFinite(mTravel.MinimumY) == false || mTravel.StartX > mTravel.EndX))
        {
            return reject("Enter finite bounds with start X at or before end X.");
        }
        for (usize i = 0; i < track.KeyCount; ++i)
        {
            SequenceKey key;
            if (TryGetSequenceKey(inoutDocument, index, i, key) == false)
            {
                return reject("Reopen the sequence and check the position keys.");
            }
            const math::Vector3d position = GetPosition(key);
            if ((mPoints.IsEmpty() == true || mPoints[mPoints.GetSize() - 1] != position) &&
                mPoints.TryAdd(position) == false)
            {
                return noMemory();
            }
            if (mKnots.TryAdd({key.Tick, mPoints.GetSize() - 1, 0}) == false)
            {
                return noMemory();
            }
        }
        const Status prepared = prepare();
        if (prepared != Status::Success)
        {
            return prepared;
        }
        SequenceKey first = makeKey(mKnots[0].Tick, mPoints[0]);
        if (mKeys.TryAdd(first) == false)
        {
            return noMemory();
        }
        for (usize i = 1; i < mKnots.GetSize(); ++i)
        {
            const Knot& left = mKnots[i - 1];
            const Knot& right = mKnots[i];
            mReport.Control = left.Point;
            if (mTravel.Timing == TravelTiming::ConstantSpeed && left.Point != right.Point &&
                i + 1 < mKnots.GetSize() && mKnots[i + 1].Point != right.Point)
            {
                continue;
            }
            const SequenceKey last = makeKey(right.Tick, mPoints[right.Point]);
            const Status baked = append(first, last, mPreviousDistance, right.Distance);
            if (baked != Status::Success)
            {
                return baked;
            }
            first = last;
            mPreviousDistance = right.Distance;
        }
        mReport.KeyCount = mKeys.GetSize();
        return TryReplaceSequenceKeys(mTravel.TrackId, {mKeys.GetData(), mKeys.GetSize()}, inoutDocument, mError);
    }

private:
    Status reject(std::string_view reason) noexcept
    {
        return internal::FailWithReason(mError, Status::InvalidSequence, internal::FieldPath("travel"), reason);
    }

    Status noMemory() noexcept
    {
        return internal::Fail(mError, Status::OutOfMemory, "travel");
    }

    Status prepare() noexcept
    {
        const uint64 start = mKnots[0].Tick;
        const uint64 duration = mKnots[mKnots.GetSize() - 1].Tick - start;
        uint64 end = 0;
        if (duration == 0 || duration > MAX_EXACT_DURATION || foundation::TryAdd(start, mTravel.Duration, end) == false)
        {
            return reject("Shorten the duration to stay within the sequence clock.");
        }
        uint64 previous = start;
        for (usize i = 1; i < mKnots.GetSize(); ++i)
        {
            Knot& knot = mKnots[i];
            const float64 fraction = static_cast<float64>(knot.Tick - start) / static_cast<float64>(duration);
            const float64 scaled = fraction * static_cast<float64>(mTravel.Duration);
            // Compare the remainder directly so a value just below half a tick cannot round up on addition.
            const uint64 whole = static_cast<uint64>(scaled);
            const uint64 offset = scaled - static_cast<float64>(whole) >= 0.5 ? whole + 1 : whole;
            knot.Tick = i + 1 == mKnots.GetSize() ? end : start + offset;
            if (knot.Tick <= previous)
            {
                return reject("Increase duration to give each waypoint a distinct tick.");
            }
            previous = knot.Tick;
        }
        mReport.Revision = mTravel.Revision;
        if (mPoints.GetSize() == 1)
        {
            return Status::Success;
        }
        Array<geometry::PathSpanSource> spans;
        if (spans.TryResize(mPoints.GetSize() - 1) == false)
        {
            return noMemory();
        }
        mResidual = mTravel.PositionError * DISTANCE_SHARE;
        usize count = 0;
        const geometry::PathPreparation settings
        {
            .Tolerance =
            {
                .PositionError = mTravel.PositionError,
                .DistanceError = mResidual,
                .TangentAngleError = ANGLE_RADIANS,
                .ProjectionGap = mResidual,
                .NormalAngleError = ANGLE_RADIANS,
                .CoincidenceDistance = mResidual,
            },
            .Limits = LIMITS,
        };
        if (geometry::TryConvertCentripetalCatmullRom({mPoints.GetData(), mPoints.GetSize()},
                                                      false,
                                                      mResidual,
                                                      {spans.GetData(), spans.GetSize()},
                                                      count) != geometry::GeometryStatus::Success ||
            geometry::TryPreparePath(
                { .Origin = mPoints[0], .Spans = {spans.GetData(), count}, .Revision = mTravel.Revision },
                settings,
                mPath,
                nullptr) != geometry::GeometryStatus::Success ||
            geometry::TryBuildDistanceMap(mPath.GetView(), { .Limits = LIMITS }, mMap, nullptr) !=
                geometry::GeometryStatus::Success)
        {
            return reject("Separate near-coincident controls or relax the path tolerance.");
        }
        mReport.Length = mMap.GetView().TotalEstimate;
        mResidual += mPath.GetView().PositionFloor;
        if (mChannel == SequenceChannel::Translation)
        {
            // Restoring an object-local origin narrows back to the runtime's float transform.
            mResidual += geometry::ComputePositionFloor(math::Length(mPoints[0]) + mReport.Length);
        }
        if (2 * mResidual >= mTravel.PositionError)
        {
            return reject("Move the origin closer or relax the tolerance to cover numeric precision.");
        }
        for (Knot& knot : mKnots)
        {
            if (knot.Point == 0)
            {
                continue;
            }
            if (knot.Point == count)
            {
                knot.Distance = mReport.Length;
                continue;
            }
            geometry::DistanceBound bound;
            if (geometry::TryBoundDistance(mPath.GetView(), mMap.GetView(), {knot.Point, 0}, bound) !=
                geometry::GeometryStatus::Success)
            {
                return reject("Simplify the path at the failing waypoint.");
            }
            knot.Distance = bound.Estimate;
        }
        return Status::Success;
    }

    [[nodiscard]] SequenceKey makeKey(uint64 tick, math::Vector3d position) const noexcept
    {
        SequenceKey key{ .Tick = tick, .Channel = mChannel };
        if (mChannel == SequenceChannel::CameraPosition)
        {
            key.PositionWorld = position;
        }
        else
        {
            key.Vector = {static_cast<float32>(position.X),
                          static_cast<float32>(position.Y),
                          static_cast<float32>(position.Z)};
        }
        return key;
    }

    Status append(const SequenceKey& first, const SequenceKey& last, float64 fromDistance, float64 toDistance) noexcept
    {
        if (mKeys.GetSize() >= mTravel.MaxKeys || mKeys.GetSize() >= GetSequenceContentLimits().Sampler.MaxKeys)
        {
            return reject("The key budget was exhausted. Increase Max keys or relax position error.");
        }
        mReport.FirstTick = first.Tick;
        mReport.LastTick = last.Tick;
        const math::Vector3d start = GetPosition(first);
        const math::Vector3d end = GetPosition(last);
        const float64 length = toDistance - fromDistance;
        // For arc fraction t, distances to the ends are at most tL and (1-t)L.
        // The weighted squared-distance identity bounds chord error by sqrt(L²-c²)/2.
        // Allow for the distance inversion and narrowed endpoints on both sides.
        const float64 chord = math::Max(0.0, math::Distance(start, end) - 2 * mResidual);
        const float64 bound =
            length == 0 ? 0 : 0.5 * math::Sqrt(math::Max(0.0, length * length - chord * chord)) + 2 * mResidual;
        if (bound > mTravel.PositionError)
        {
            const uint64 ticks = last.Tick - first.Tick;
            if (ticks < 2)
            {
                return reject("The tick resolution cannot meet the error. Increase duration or the timebase.");
            }
            const uint64 half = ticks / 2;
            const float64 distance = fromDistance + length * (static_cast<float64>(half) / static_cast<float64>(ticks));
            geometry::DistanceResolution resolved;
            math::Vector3 point;
            if (geometry::TryResolveDistance(mPath.GetView(),
                                             mMap.GetView(),
                                             { .Distance = {distance}, .MaxIterations = LIMITS.MaxIterations },
                                             resolved) != geometry::GeometryStatus::Success ||
                geometry::TryEvaluatePath(mPath.GetView(), resolved.Parameter, point) !=
                    geometry::GeometryStatus::Success)
            {
                return reject("Distance inversion failed. Simplify the bend or relax position error.");
            }
            const SequenceKey middle = makeKey(first.Tick + half,
                                               mPoints[0] + math::Vector3d{static_cast<float64>(point.X),
                                                                           static_cast<float64>(point.Y),
                                                                           static_cast<float64>(point.Z)});
            const Status left = append(first, middle, fromDistance, distance);
            return left == Status::Success ? append(middle, last, distance, toDistance) : left;
        }
        if (mTravel.ShouldCheckClearance == true && HasClearance(mTravel, start, end) == false)
        {
            for (usize i = 1; i < mKnots.GetSize(); ++i)
            {
                if (mKnots[i].Distance >= fromDistance + length * 0.5)
                {
                    mReport.Control = i - 1;
                    break;
                }
            }
            return reject("Raise the path control over the obstacle or move the crossing.");
        }
        mReport.MaximumError = math::Max(mReport.MaximumError, bound);
        return mKeys.TryAdd(last) == true ? Status::Success : noMemory();
    }

    const SequenceTravel& mTravel;
    SequenceTravelReport& mReport;
    SequenceContentError& mError;
    SequenceChannel mChannel = SequenceChannel::Translation;
    Array<math::Vector3d> mPoints;
    Array<Knot> mKnots;
    geometry::PreparedPath mPath;
    geometry::PreparedDistanceMap mMap;
    Array<SequenceKey> mKeys;
    float64 mResidual = 0;
    float64 mPreviousDistance = 0;
};
} // namespace

SequenceContentStatus TryBakeSequenceTravel(const SequenceTravel& travel,
                                            SequenceDocument& inoutDocument,
                                            SequenceTravelReport& outReport,
                                            SequenceContentError& outError) noexcept
{
    outReport = {};
    outError = {};
    return TravelBake(travel, outReport, outError).Build(inoutDocument);
}
} // namespace ludus::content::sequence_content
