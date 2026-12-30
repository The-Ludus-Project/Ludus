#include <ludus/content/sequence_content/sequence_edit.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include "internal/sequence_content_common.h"

namespace ludus::content::sequence_content
{
namespace
{
namespace math = foundation::math;
using foundation::Array;
using foundation::float32;
using foundation::float64;
using gameplay::sequencer::SequenceChannel;
using gameplay::sequencer::SequenceInterpolation;
using Status = SequenceContentStatus;

// The ease is symmetric, so one or two equal pieces would reproduce the straight line between the poses.
constexpr usize MIN_PIECES = 4;
// A chord over a fraction h of the span misses the ease by at most h²/8 times its largest second derivative, which
// is 6 for u²(3 - 2u).
constexpr float64 CHORD_ERROR_FACTOR = 0.75;

bool CanEase(SequenceChannel channel) noexcept
{
    return channel == SequenceChannel::Translation || channel == SequenceChannel::Scale ||
           channel == SequenceChannel::CameraPosition || channel == SequenceChannel::Rotation ||
           channel == SequenceChannel::CameraRotation;
}

/// Size of the change between two keys: track units for vectors, radians for rotations.
float64 MeasureChange(const SequenceKey& left, const SequenceKey& right) noexcept
{
    if (left.Channel == SequenceChannel::CameraPosition)
    {
        return math::Distance(left.PositionWorld, right.PositionWorld);
    }
    if (left.Channel == SequenceChannel::Rotation || left.Channel == SequenceChannel::CameraRotation)
    {
        const math::Quaternion relative = math::Conjugate(left.Rotation) * right.Rotation;
        const math::Vector3d axis{
            static_cast<float64>(relative.X),
            static_cast<float64>(relative.Y),
            static_cast<float64>(relative.Z),
        };
        return 2 * math::Atan2(math::Length(axis), math::Abs(static_cast<float64>(relative.W)));
    }
    return static_cast<float64>(math::Distance(left.Vector, right.Vector));
}

SequenceKey BlendKeys(const SequenceKey& left, const SequenceKey& right, float64 alpha) noexcept
{
    SequenceKey key = left;
    if (left.Channel == SequenceChannel::CameraPosition)
    {
        key.PositionWorld = left.PositionWorld * (1 - alpha) + right.PositionWorld * alpha;
    }
    else if (left.Channel == SequenceChannel::Rotation || left.Channel == SequenceChannel::CameraRotation)
    {
        key.Rotation = gameplay::sequencer::InterpolateSequenceRotation(left.Rotation, right.Rotation, alpha);
    }
    else
    {
        key.Vector = math::Lerp(left.Vector, right.Vector, static_cast<float32>(alpha));
    }
    return key;
}

/// Largest distance between the ease and linear playback of keys at equal whole-tick pieces of a span.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
float64 BoundError(float64 change, uint64 ticks, usize pieces) noexcept
{
    const uint64 longest = ticks / pieces + (ticks % pieces == 0 ? 0 : 1);
    const float64 fraction = static_cast<float64>(longest) / static_cast<float64>(ticks);
    return CHORD_ERROR_FACTOR * change * fraction * fraction;
}
} // namespace

SequenceContentStatus TryEaseSequenceKeys(const SequenceEase& ease,
                                          SequenceDocument& inoutDocument,
                                          SequenceEaseReport& outReport,
                                          SequenceContentError& outError) noexcept
{
    outReport = {};
    outError = {};
    const auto reject = [&outError](std::string_view reason) noexcept {
        return internal::FailWithReason(outError, Status::InvalidSequence, internal::FieldPath("ease"), reason);
    };
    const usize index = FindSequenceTrack(inoutDocument, ease.TrackId);
    if (index >= inoutDocument.Tracks.GetSize() || CanEase(inoutDocument.Tracks[index].Channel) == false)
    {
        return reject("Select an existing position, rotation or scale track.");
    }
    if (math::IsFinite(ease.MaximumError) == false || ease.MaximumError <= 0)
    {
        return reject("Enter a positive error.");
    }
    const usize budget = math::Min(ease.MaxKeys, GetSequenceContentLimits().Sampler.MaxKeys);
    Array<SequenceKey> keys;
    SequenceKey left;
    bool isMoving = false;
    for (usize i = 0; i < inoutDocument.Tracks[index].KeyCount; ++i)
    {
        SequenceKey right;
        if (TryGetSequenceKey(inoutDocument, index, i, right) == false)
        {
            return reject("Reopen the sequence and check the keys.");
        }
        const float64 change = i == 0 ? 0 : MeasureChange(left, right);
        usize pieces = 1;
        if (change > 0 && left.Interpolation == SequenceInterpolation::Linear)
        {
            isMoving = true;
            outReport.FirstTick = left.Tick;
            outReport.LastTick = right.Tick;
            const uint64 ticks = right.Tick - left.Tick;
            const float64 estimate = math::Ceil(math::Sqrt(CHORD_ERROR_FACTOR * change / ease.MaximumError));
            if (estimate > static_cast<float64>(budget))
            {
                return reject("The key budget was exhausted. Increase Max keys or allow a larger error.");
            }
            pieces = math::Max(MIN_PIECES, static_cast<usize>(estimate));
            // Whole ticks can leave one piece longer than the others, which may need a few more keys.
            while (pieces <= ticks && pieces <= budget && BoundError(change, ticks, pieces) > ease.MaximumError)
            {
                ++pieces;
            }
            if (pieces > ticks)
            {
                return reject("The poses are too close in time. Move them apart or allow a larger error.");
            }
            for (usize piece = 1; piece < pieces && keys.GetSize() < budget; ++piece)
            {
                const uint64 offset = piece * (ticks / pieces) + piece * (ticks % pieces) / pieces;
                const float64 fraction = static_cast<float64>(offset) / static_cast<float64>(ticks);
                // Thanks to John Lasseter, "Principles of Traditional Animation Applied to 3D Computer Animation",
                // SIGGRAPH '87, https://doi.org/10.1145/37401.37407, "Slow In and Out": in-betweens crowd the
                // extreme poses. A fixed cubic replaces its adjustable splines, so motion cannot pass a pose.
                SequenceKey middle = BlendKeys(left, right, math::SmoothStep01(fraction));
                middle.Tick = left.Tick + offset;
                if (keys.TryAdd(middle) == false)
                {
                    return internal::Fail(outError, Status::OutOfMemory, "ease");
                }
            }
            outReport.MaximumError = math::Max(outReport.MaximumError, BoundError(change, ticks, pieces));
        }
        if (keys.GetSize() >= budget)
        {
            return reject("The key budget was exhausted. Increase Max keys or allow a larger error.");
        }
        if (keys.TryAdd(right) == false)
        {
            return internal::Fail(outError, Status::OutOfMemory, "ease");
        }
        left = right;
    }
    if (isMoving == false)
    {
        return reject("Key two different poses joined by a Linear blend.");
    }
    outReport.KeyCount = keys.GetSize();
    return TryReplaceSequenceKeys(ease.TrackId, {keys.GetData(), keys.GetSize()}, inoutDocument, outError);
}
} // namespace ludus::content::sequence_content
