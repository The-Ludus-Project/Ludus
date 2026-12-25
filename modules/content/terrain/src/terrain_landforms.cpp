// Serial reference evaluation of landform guides; see terrain_landforms.h for the rules and attribution.

#include <ludus/content/terrain/terrain_landforms.h>

#include "internal/terrain_river_profile.h"

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_noise.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain
{
namespace
{
namespace math = foundation::math;
using foundation::BorrowedView;
using foundation::Move;
using foundation::core::float64;

/// Random domain of the relief variation. Elevation and surface noise of a World terrain use domains 1 and 2.
constexpr uint32 LANDFORM_RANDOM_DOMAIN = 3;
/// Amplitude ratio between octaves of the variation.
constexpr float64 VARIATION_ROUGHNESS = 0.5;
/// Shortest wavelength of the variation's first octave, for a guide without width and falloff.
constexpr float32 SHORTEST_VARIATION_METRES = 1;
/// Position tolerance along a unit segment when deciding whether two paths meet at the end of one.
constexpr float64 PATH_END_TOLERANCE = 1.0e-9;

[[nodiscard]] bool IsRaising(TerrainLandformKind kind) noexcept
{
    return kind == TerrainLandformKind::Ridge || kind == TerrainLandformKind::Plateau;
}

[[nodiscard]] bool IsKnownKind(TerrainLandformKind kind) noexcept
{
    switch (kind)
    {
        case TerrainLandformKind::Ridge:
        case TerrainLandformKind::Valley:
        case TerrainLandformKind::Basin:
        case TerrainLandformKind::Plateau:
            return true;
    }
    return false;
}

[[nodiscard]] bool IsInRange(float32 value, float32 minimum, float32 maximum) noexcept
{
    return math::IsFinite(value) == true && value >= minimum && value <= maximum;
}

[[nodiscard]] bool IsLockValid(const TerrainLandformLock& lock) noexcept
{
    return math::IsFinite(lock.PositionMetres) == true &&
           IsInRange(lock.RadiusMetres, 0, MAX_TERRAIN_LANDFORM_REACH_METRES) == true && lock.RadiusMetres > 0 &&
           IsInRange(lock.ReliefMetres, -MAX_TERRAIN_LANDFORM_RELIEF_METRES, MAX_TERRAIN_LANDFORM_RELIEF_METRES) ==
               true;
}

[[nodiscard]] bool IsGuideValid(const TerrainLandformGuide& guide) noexcept
{
    if (IsKnownKind(guide.Kind) == false || guide.PointsMetres.IsValid() == false || guide.Locks.IsValid() == false)
    {
        return false;
    }
    const bool isOutline = IsTerrainLandformOutline(guide.Kind);
    const usize points = guide.PointsMetres.GetSize();
    if (points < (isOutline == true ? MIN_TERRAIN_LANDFORM_OUTLINE_POINTS : MIN_TERRAIN_LANDFORM_PATH_POINTS) ||
        points > MAX_TERRAIN_LANDFORM_POINTS || guide.Locks.GetSize() > MAX_TERRAIN_LANDFORM_LOCKS ||
        IsInRange(guide.WidthMetres, 0, MAX_TERRAIN_LANDFORM_REACH_METRES) == false ||
        IsInRange(guide.ReliefMetres, 0, MAX_TERRAIN_LANDFORM_RELIEF_METRES) == false || guide.ReliefMetres <= 0 ||
        IsInRange(guide.FalloffMetres, 0, MAX_TERRAIN_LANDFORM_REACH_METRES) == false ||
        IsInRange(guide.Variation, 0, 1) == false)
    {
        return false;
    }
    for (usize index = 0; index < points; ++index)
    {
        if (math::IsFinite(guide.PointsMetres[index]) == false)
        {
            return false;
        }
        // Equal neighbours would leave a segment without a direction.
        const usize next = (index + 1) % points;
        if ((next != 0 || isOutline == true) && guide.PointsMetres[index] == guide.PointsMetres[next])
        {
            return false;
        }
    }
    for (const TerrainLandformLock& lock : guide.Locks)
    {
        if (IsLockValid(lock) == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] usize GetSegmentCount(const TerrainLandformGuide& guide) noexcept
{
    const usize points = guide.PointsMetres.GetSize();
    return IsTerrainLandformOutline(guide.Kind) == true ? points : points - 1;
}

[[nodiscard]] math::Vector2 GetSegmentEnd(const TerrainLandformGuide& guide, usize segment) noexcept
{
    return guide.PointsMetres[(segment + 1) % guide.PointsMetres.GetSize()];
}

/// Even-odd test. Outlines that cross themselves are refused, so the rule never decides an ambiguous area.
[[nodiscard]] bool IsInsideOutline(const TerrainLandformGuide& guide, math::Vector2 positionMetres) noexcept
{
    bool isInside = false;
    for (usize segment = 0; segment < GetSegmentCount(guide); ++segment)
    {
        const math::Vector2 start = guide.PointsMetres[segment];
        const math::Vector2 end = GetSegmentEnd(guide, segment);
        if ((start.Y > positionMetres.Y) == (end.Y > positionMetres.Y))
        {
            continue;
        }
        const float64 along = (static_cast<float64>(positionMetres.Y) - static_cast<float64>(start.Y)) /
                              (static_cast<float64>(end.Y) - static_cast<float64>(start.Y));
        const float64 crossingX =
            static_cast<float64>(start.X) + (along * (static_cast<float64>(end.X) - static_cast<float64>(start.X)));
        if (static_cast<float64>(positionMetres.X) < crossingX)
        {
            isInside = isInside == false;
        }
    }
    return isInside;
}

/// Distance to the path, or to the area of an outline.
[[nodiscard]] float32 ComputeGuideDistance(const TerrainLandformGuide& guide, math::Vector2 positionMetres) noexcept
{
    return IsTerrainLandformOutline(guide.Kind) == true && IsInsideOutline(guide, positionMetres) == true
               ? 0
               : FindNearestTerrainLandformPoint(guide, positionMetres).DistanceMetres;
}

/// One inside the full band, zero beyond the falloff and smooth between them.
[[nodiscard]] float32 ComputeFalloffWeight(float32 distanceMetres, float32 fullMetres, float32 falloffMetres) noexcept
{
    if (distanceMetres <= fullMetres)
    {
        return 1;
    }
    if (distanceMetres >= fullMetres + falloffMetres)
    {
        return 0;
    }
    return 1 - math::SmoothStep01(math::Clamp((distanceMetres - fullMetres) / falloffMetres, 0.0F, 1.0F));
}

/// Seeded factor from 1 - Variation through 1.
[[nodiscard]] float32 ComputeVariationFactor(const TerrainLandformGuide& guide, math::Vector2 positionMetres) noexcept
{
    math::RandomKey key;
    if (guide.Variation == 0 ||
        math::TryMakeRandomKey(guide.Seed, LANDFORM_RANDOM_DOMAIN, key) != math::MathStatus::Success)
    {
        return 1;
    }
    TerrainNoiseShape shape;
    shape.MaximumElevationMetres = 1;
    shape.FeatureSizeMetres =
        static_cast<float64>(math::Max(guide.WidthMetres + guide.FalloffMetres, SHORTEST_VARIATION_METRES));
    shape.Roughness = VARIATION_ROUGHNESS;
    // The layout is part of TERRAIN_LANDFORMS_LAYOUT_VERSION, so it does not follow the latest noise layout.
    shape.Layout = TerrainNoiseLayout::QuinticFade;
    const float64 x = static_cast<float64>(positionMetres.X);
    const float64 z = static_cast<float64>(positionMetres.Y);
    if (CanSampleTerrainNoise(shape, math::Max(math::Abs(x), math::Abs(z))) == false)
    {
        return 1;
    }
    return 1 - (guide.Variation * static_cast<float32>(ComputeTerrainElevation(shape, key, x, z)));
}

/// Plan rectangle outside which a guide and its locks have no effect.
struct Footprint final
{
    math::Vector2 MinimumMetres{};
    math::Vector2 MaximumMetres{};

    [[nodiscard]] bool Contains(math::Vector2 positionMetres) const noexcept
    {
        return positionMetres.X >= MinimumMetres.X && positionMetres.X <= MaximumMetres.X &&
               positionMetres.Y >= MinimumMetres.Y && positionMetres.Y <= MaximumMetres.Y;
    }
};

[[nodiscard]] Footprint ComputeFootprint(const TerrainLandformGuide& guide) noexcept
{
    Footprint footprint{guide.PointsMetres[0], guide.PointsMetres[0]};
    const auto include = [&](math::Vector2 centre, float32 reach) noexcept -> void {
        footprint.MinimumMetres.X = math::Min(footprint.MinimumMetres.X, centre.X - reach);
        footprint.MinimumMetres.Y = math::Min(footprint.MinimumMetres.Y, centre.Y - reach);
        footprint.MaximumMetres.X = math::Max(footprint.MaximumMetres.X, centre.X + reach);
        footprint.MaximumMetres.Y = math::Max(footprint.MaximumMetres.Y, centre.Y + reach);
    };
    for (const math::Vector2 point : guide.PointsMetres)
    {
        include(point, (guide.WidthMetres * 0.5F) + guide.FalloffMetres);
    }
    for (const TerrainLandformLock& lock : guide.Locks)
    {
        include(lock.PositionMetres, lock.RadiusMetres + guide.FalloffMetres);
    }
    return footprint;
}

[[nodiscard]] bool IsInsideLock(BorrowedView<const TerrainLandformGuide> guides, math::Vector2 positionMetres) noexcept
{
    for (const TerrainLandformGuide& guide : guides)
    {
        for (const TerrainLandformLock& lock : guide.Locks)
        {
            if (math::Distance(lock.PositionMetres, positionMetres) <= lock.RadiusMetres)
            {
                return true;
            }
        }
    }
    return false;
}

/// Crossing of two segments as positions along each, from 0 at the start through 1 at the end.
struct SegmentCrossing final
{
    float64 Along = 0;
    float64 OtherAlong = 0;
};

/// Crossing point of two segments; false when they are parallel or do not reach each other.
[[nodiscard]] bool TryCrossSegments(const TerrainLandformGuide& guide,
                                    usize segment,
                                    const TerrainLandformGuide& other,
                                    usize otherSegment,
                                    SegmentCrossing& outCrossing) noexcept
{
    const math::Vector2 start = guide.PointsMetres[segment];
    const math::Vector2 end = GetSegmentEnd(guide, segment);
    const math::Vector2 otherStart = other.PointsMetres[otherSegment];
    const math::Vector2 otherEnd = GetSegmentEnd(other, otherSegment);
    const float64 directionX = static_cast<float64>(end.X) - static_cast<float64>(start.X);
    const float64 directionZ = static_cast<float64>(end.Y) - static_cast<float64>(start.Y);
    const float64 otherX = static_cast<float64>(otherEnd.X) - static_cast<float64>(otherStart.X);
    const float64 otherZ = static_cast<float64>(otherEnd.Y) - static_cast<float64>(otherStart.Y);
    const float64 offsetX = static_cast<float64>(otherStart.X) - static_cast<float64>(start.X);
    const float64 offsetZ = static_cast<float64>(otherStart.Y) - static_cast<float64>(start.Y);
    const float64 determinant = (directionX * otherZ) - (directionZ * otherX);
    if (determinant == 0)
    {
        return false;
    }
    const SegmentCrossing crossing
    {
        .Along = ((offsetX * otherZ) - (offsetZ * otherX)) / determinant,
        .OtherAlong = ((offsetX * directionZ) - (offsetZ * directionX)) / determinant,
    };
    const auto isOnSegment = [](float64 along) noexcept -> bool {
        return along >= -PATH_END_TOLERANCE && along <= 1 + PATH_END_TOLERANCE;
    };
    if (isOnSegment(crossing.Along) == false || isOnSegment(crossing.OtherAlong) == false)
    {
        return false;
    }
    outCrossing = crossing;
    return true;
}

[[nodiscard]] math::Vector2 GetPointAlong(const TerrainLandformGuide& guide, usize segment, float64 along) noexcept
{
    return math::Lerp(guide.PointsMetres[segment],
                      GetSegmentEnd(guide, segment),
                      static_cast<float32>(math::Clamp(along, 0.0, 1.0)));
}

/// Whether a position along a path's segment is one of the path's two ends.
[[nodiscard]] bool IsPathEnd(const TerrainLandformGuide& guide, usize segment, float64 along) noexcept
{
    return (segment == 0 && along <= PATH_END_TOLERANCE) ||
           (segment + 1 == GetSegmentCount(guide) && along >= 1 - PATH_END_TOLERANCE);
}

[[nodiscard]] bool FindOutlineCrossing(BorrowedView<const TerrainLandformGuide> guides,
                                       TerrainLandformConflict& outConflict) noexcept
{
    for (usize index = 0; index < guides.GetSize(); ++index)
    {
        const TerrainLandformGuide& guide = guides[index];
        if (IsTerrainLandformOutline(guide.Kind) == false)
        {
            continue;
        }
        const usize segments = GetSegmentCount(guide);
        for (usize first = 0; first + 2 < segments; ++first)
        {
            // Neighbours share a control, and the last segment is the first one's neighbour.
            const usize last = first == 0 ? segments - 1 : segments;
            for (usize second = first + 2; second < last; ++second)
            {
                SegmentCrossing crossing;
                const auto isWithin = [](float64 along) noexcept -> bool {
                    return along > PATH_END_TOLERANCE && along < 1 - PATH_END_TOLERANCE;
                };
                // An outline that only touches itself still has a definite inside.
                if (TryCrossSegments(guide, first, guide, second, crossing) == true &&
                    isWithin(crossing.Along) == true && isWithin(crossing.OtherAlong) == true)
                {
                    outConflict = {};
                    outConflict.Kind = TerrainLandformConflictKind::OutlineCrossesItself;
                    outConflict.Guide = static_cast<uint32>(index);
                    outConflict.Item = static_cast<uint32>(first);
                    outConflict.OtherItem = static_cast<uint32>(second);
                    outConflict.PositionMetres = GetPointAlong(guide, first, crossing.Along);
                    return true;
                }
            }
        }
    }
    return false;
}

[[nodiscard]] bool FindLockOffGuide(BorrowedView<const TerrainLandformGuide> guides,
                                    TerrainLandformConflict& outConflict) noexcept
{
    for (usize index = 0; index < guides.GetSize(); ++index)
    {
        for (usize item = 0; item < guides[index].Locks.GetSize(); ++item)
        {
            const TerrainLandformLock& lock = guides[index].Locks[item];
            const float32 distance = ComputeGuideDistance(guides[index], lock.PositionMetres);
            if (distance > lock.RadiusMetres)
            {
                outConflict = {};
                outConflict.Kind = TerrainLandformConflictKind::LockOffGuide;
                outConflict.Guide = static_cast<uint32>(index);
                outConflict.Item = static_cast<uint32>(item);
                outConflict.PositionMetres = lock.PositionMetres;
                outConflict.ValueMetres = distance;
                outConflict.LimitMetres = lock.RadiusMetres;
                return true;
            }
        }
    }
    return false;
}

/// The first lock before (guideIndex, item) that overlaps it at another relief.
[[nodiscard]] bool FindEarlierDisagreement(BorrowedView<const TerrainLandformGuide> guides,
                                           usize guideIndex,
                                           usize item,
                                           TerrainLandformConflict& outConflict) noexcept
{
    const TerrainLandformLock& lock = guides[guideIndex].Locks[item];
    for (usize otherIndex = 0; otherIndex <= guideIndex; ++otherIndex)
    {
        const usize count = otherIndex == guideIndex ? item : guides[otherIndex].Locks.GetSize();
        for (usize otherItem = 0; otherItem < count; ++otherItem)
        {
            const TerrainLandformLock& other = guides[otherIndex].Locks[otherItem];
            if (other.ReliefMetres != lock.ReliefMetres &&
                math::Distance(other.PositionMetres, lock.PositionMetres) < other.RadiusMetres + lock.RadiusMetres)
            {
                outConflict = {};
                outConflict.Kind = TerrainLandformConflictKind::LocksDisagree;
                outConflict.Guide = static_cast<uint32>(guideIndex);
                outConflict.OtherGuide = static_cast<uint32>(otherIndex);
                outConflict.Item = static_cast<uint32>(item);
                outConflict.OtherItem = static_cast<uint32>(otherItem);
                outConflict.PositionMetres = lock.PositionMetres;
                outConflict.ValueMetres = other.ReliefMetres;
                outConflict.LimitMetres = lock.ReliefMetres;
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] bool FindDisagreeingLocks(BorrowedView<const TerrainLandformGuide> guides,
                                        TerrainLandformConflict& outConflict) noexcept
{
    for (usize index = 0; index < guides.GetSize(); ++index)
    {
        for (usize item = 0; item < guides[index].Locks.GetSize(); ++item)
        {
            if (FindEarlierDisagreement(guides, index, item, outConflict) == true)
            {
                return true;
            }
        }
    }
    return false;
}

/// The first unlocked place where a valley runs through a ridge.
[[nodiscard]] bool FindPathCrossing(BorrowedView<const TerrainLandformGuide> guides,
                                    usize ridgeIndex,
                                    usize valleyIndex,
                                    TerrainLandformConflict& outConflict) noexcept
{
    const TerrainLandformGuide& ridge = guides[ridgeIndex];
    const TerrainLandformGuide& valley = guides[valleyIndex];
    for (usize segment = 0; segment < GetSegmentCount(ridge); ++segment)
    {
        for (usize otherSegment = 0; otherSegment < GetSegmentCount(valley); ++otherSegment)
        {
            SegmentCrossing crossing;
            if (TryCrossSegments(ridge, segment, valley, otherSegment, crossing) == false ||
                IsPathEnd(ridge, segment, crossing.Along) == true ||
                IsPathEnd(valley, otherSegment, crossing.OtherAlong) == true)
            {
                continue;
            }
            const math::Vector2 position = GetPointAlong(ridge, segment, crossing.Along);
            if (IsInsideLock(guides, position) == true)
            {
                continue;
            }
            outConflict = {};
            outConflict.Kind = TerrainLandformConflictKind::RidgeCrossesValley;
            outConflict.Guide = static_cast<uint32>(ridgeIndex);
            outConflict.OtherGuide = static_cast<uint32>(valleyIndex);
            outConflict.Item = static_cast<uint32>(segment);
            outConflict.OtherItem = static_cast<uint32>(otherSegment);
            outConflict.PositionMetres = position;
            outConflict.ValueMetres = ridge.ReliefMetres;
            outConflict.LimitMetres = -valley.ReliefMetres;
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool FindRidgeThroughValley(BorrowedView<const TerrainLandformGuide> guides,
                                          TerrainLandformConflict& outConflict) noexcept
{
    for (usize ridge = 0; ridge < guides.GetSize(); ++ridge)
    {
        if (guides[ridge].Kind != TerrainLandformKind::Ridge)
        {
            continue;
        }
        for (usize valley = 0; valley < guides.GetSize(); ++valley)
        {
            if (guides[valley].Kind == TerrainLandformKind::Valley &&
                FindPathCrossing(guides, ridge, valley, outConflict) == true)
            {
                return true;
            }
        }
    }
    return false;
}

/// Accumulates guides and locks in index order at one position.
class SampleEvaluator final
{
public:
    explicit SampleEvaluator(math::Vector2 positionMetres) noexcept : mPosition(positionMetres) {}

    void AddGuide(const TerrainLandformGuide& guide, uint32 index) noexcept
    {
        const float32 weight =
            ComputeFalloffWeight(ComputeGuideDistance(guide, mPosition), guide.WidthMetres * 0.5F, guide.FalloffMetres);
        if (weight > 0)
        {
            const float32 relief = guide.ReliefMetres * weight * ComputeVariationFactor(guide, mPosition);
            float32& largest = IsRaising(guide.Kind) == true ? mSample.RaisedMetres : mSample.LoweredMetres;
            if (relief > largest)
            {
                largest = relief;
                (IsRaising(guide.Kind) == true ? mSample.RaisingGuide : mSample.LoweringGuide) = index;
            }
        }
        for (usize item = 0; item < guide.Locks.GetSize(); ++item)
        {
            addLock(index, guide, item);
        }
    }

    [[nodiscard]] TerrainLandformSample Finish() noexcept
    {
        const float32 guided = mSample.RaisedMetres - mSample.LoweredMetres;
        mSample.ReliefMetres = guided;
        if (mSample.LockWeight == 1)
        {
            mSample.ReliefMetres = mHeldRelief;
        }
        else if (mSample.LockWeight > 0)
        {
            const float32 held = static_cast<float32>(mBlendedRelief / mBlendedWeight);
            mSample.ReliefMetres = math::Lerp(guided, held, mSample.LockWeight);
        }
        if (mSample.LockWeight >= 0.5F)
        {
            mSample.ProducingGuide = mSample.LockGuide;
        }
        else
        {
            mSample.ProducingGuide = mSample.LoweredMetres > mSample.RaisedMetres    ? mSample.LoweringGuide
                                     : mSample.RaisingGuide != TERRAIN_LANDFORM_NONE ? mSample.RaisingGuide
                                                                                     : mSample.LockGuide;
        }
        return mSample;
    }

private:
    void addLock(uint32 index, const TerrainLandformGuide& guide, usize item) noexcept
    {
        const TerrainLandformLock& lock = guide.Locks[item];
        const float32 weight = ComputeFalloffWeight(math::Distance(lock.PositionMetres, mPosition),
                                                    lock.RadiusMetres,
                                                    guide.FalloffMetres);
        if (weight == 0)
        {
            return;
        }
        if (weight < 1)
        {
            // The blend weight grows without bound towards a lock's radius, so where falloffs of different locks
            // overlap the relief stays continuous up to the exact value each one holds.
            const float64 blend = static_cast<float64>(weight) / (1 - static_cast<float64>(weight));
            mBlendedRelief += blend * static_cast<float64>(lock.ReliefMetres);
            mBlendedWeight += blend;
        }
        else if (mSample.LockWeight < 1)
        {
            // Overlapping radii hold one relief, so the first one decides.
            mHeldRelief = lock.ReliefMetres;
        }
        if (weight > mSample.LockWeight)
        {
            mSample.LockWeight = weight;
            mSample.LockGuide = index;
            mSample.Lock = static_cast<uint32>(item);
        }
    }

    math::Vector2 mPosition;
    TerrainLandformSample mSample;
    float64 mBlendedRelief = 0;
    float64 mBlendedWeight = 0;
    float32 mHeldRelief = 0;
};
} // namespace

bool IsTerrainLandformOutline(TerrainLandformKind kind) noexcept
{
    return kind == TerrainLandformKind::Basin || kind == TerrainLandformKind::Plateau;
}

bool AreTerrainLandformGuidesValid(BorrowedView<const TerrainLandformGuide> guides) noexcept
{
    if (guides.IsValid() == false || guides.GetSize() > MAX_TERRAIN_LANDFORM_GUIDES)
    {
        return false;
    }
    for (const TerrainLandformGuide& guide : guides)
    {
        if (IsGuideValid(guide) == false)
        {
            return false;
        }
    }
    return true;
}

bool FindTerrainLandformConflict(BorrowedView<const TerrainLandformGuide> guides,
                                 TerrainLandformConflict& outConflict) noexcept
{
    return FindOutlineCrossing(guides, outConflict) == true || FindLockOffGuide(guides, outConflict) == true ||
           FindDisagreeingLocks(guides, outConflict) == true || FindRidgeThroughValley(guides, outConflict) == true;
}

TerrainLandformSample EvaluateTerrainLandforms(BorrowedView<const TerrainLandformGuide> guides,
                                               math::Vector2 positionMetres) noexcept
{
    SampleEvaluator evaluator(positionMetres);
    for (usize index = 0; index < guides.GetSize(); ++index)
    {
        evaluator.AddGuide(guides[index], static_cast<uint32>(index));
    }
    return evaluator.Finish();
}

TerrainLandformNearest FindNearestTerrainLandformPoint(const TerrainLandformGuide& guide,
                                                       math::Vector2 positionMetres) noexcept
{
    TerrainLandformNearest nearest;
    float32 nearestSquared = 0;
    for (usize segment = 0; segment < GetSegmentCount(guide); ++segment)
    {
        const math::Vector2 start = guide.PointsMetres[segment];
        const math::Vector2 direction = GetSegmentEnd(guide, segment) - start;
        const float32 lengthSquared = math::LengthSquared(direction);
        const float32 along =
            lengthSquared > 0 ? math::Clamp(math::Dot(positionMetres - start, direction) / lengthSquared, 0.0F, 1.0F)
                              : 0;
        const math::Vector2 point = start + (direction * along);
        const float32 distanceSquared = math::LengthSquared(positionMetres - point);
        if (segment == 0 || distanceSquared < nearestSquared)
        {
            nearestSquared = distanceSquared;
            nearest.PointMetres = point;
            nearest.Segment = static_cast<uint32>(segment);
        }
    }
    nearest.DistanceMetres = math::Sqrt(nearestSquared);
    return nearest;
}

TerrainLandformStatus TryApplyTerrainLandforms(const TerrainFieldGrid& grid,
                                               math::Vector2 originMetres,
                                               BorrowedView<const float32> elevationMetres,
                                               BorrowedView<const TerrainLandformGuide> guides,
                                               TerrainLandforms& outLandforms,
                                               TerrainLandformConflict& outConflict) noexcept
{
    if (IsTerrainFieldGridValid(grid) == false)
    {
        return TerrainLandformStatus::InvalidGrid;
    }
    const usize samples = GetTerrainSampleCount(grid);
    if (internal::HoldsOnePerSample(elevationMetres, samples) == false || guides.IsValid() == false)
    {
        return TerrainLandformStatus::InvalidStorage;
    }
    if (math::IsFinite(originMetres) == false || AreTerrainLandformGuidesValid(guides) == false)
    {
        return TerrainLandformStatus::InvalidArgument;
    }
    if (internal::AreElevationsFinite(elevationMetres) == false)
    {
        return TerrainLandformStatus::NonFiniteInput;
    }
    TerrainLandformConflict conflict;
    if (FindTerrainLandformConflict(guides, conflict) == true)
    {
        outConflict = conflict;
        return TerrainLandformStatus::Conflict;
    }
    TerrainLandforms landforms;
    if (landforms.ElevationMetres.TryResize(samples, 0.0F) == false ||
        landforms.ProducingGuides.TryResize(samples, TERRAIN_LANDFORM_NONE) == false)
    {
        return TerrainLandformStatus::AllocationFailed;
    }
    foundation::StaticArray<Footprint, MAX_TERRAIN_LANDFORM_GUIDES> footprints{};
    for (usize index = 0; index < guides.GetSize(); ++index)
    {
        footprints[index] = ComputeFootprint(guides[index]);
    }
    for (usize sample = 0; sample < samples; ++sample)
    {
        const usize column = sample % grid.Columns;
        const usize row = sample / grid.Columns;
        const math::Vector2 position = originMetres + math::Vector2{static_cast<float32>(column) * grid.SpacingXMetres,
                                                                    static_cast<float32>(row) * grid.SpacingZMetres};
        SampleEvaluator evaluator(position);
        for (usize index = 0; index < guides.GetSize(); ++index)
        {
            if (footprints[index].Contains(position) == true)
            {
                evaluator.AddGuide(guides[index], static_cast<uint32>(index));
            }
        }
        const TerrainLandformSample result = evaluator.Finish();
        const float32 elevation = elevationMetres[sample] + result.ReliefMetres;
        if (math::IsFinite(elevation) == false)
        {
            return TerrainLandformStatus::NonFiniteInput;
        }
        landforms.ElevationMetres[sample] = elevation;
        landforms.ProducingGuides[sample] = result.ProducingGuide;
    }
    outLandforms = Move(landforms);
    return TerrainLandformStatus::Success;
}
} // namespace ludus::content::terrain
