// Serial reference waterway solver; see terrain_waterways.h for the rules and attribution. The solve builds every
// result in scratch and publishes it at the end, so a conflict or a failed allocation leaves the caller's outputs.

#include <ludus/content/terrain/terrain_waterways.h>

#include "internal/terrain_river_profile.h"
#include "internal/terrain_shore.h"

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_rivers.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain
{
namespace
{
namespace math = foundation::math;
using foundation::Array;
using foundation::BorrowedView;
using foundation::Move;
using foundation::core::float64;
using internal::ComputeRiverSection;
using internal::ComputeRiverSectionTarget;
using internal::GetRiverWindow;
using internal::GetSampleDistanceMetres;
using internal::IsRiverChannel;
using internal::RiverSection;
using internal::RiverWindow;
using internal::TryGetDownstream;

constexpr uint16 PLACEMENT_ALLOWED = 65535;         // ludus-style: magic-number the largest 16-bit mask value
constexpr float32 LARGEST_METRES = 0x1.fffffep127F; // ludus-style: magic-number IEEE binary32 maximum

template <typename ElementType>
[[nodiscard]] BorrowedView<const ElementType> View(const Array<ElementType>& values) noexcept
{
    return {values.GetData(), values.GetSize()};
}

template <typename ElementType>
[[nodiscard]] BorrowedView<ElementType> MutableView(Array<ElementType>& inoutValues) noexcept
{
    return {inoutValues.GetData(), inoutValues.GetSize()};
}

[[nodiscard]] math::Vector2 GetSamplePosition(const TerrainFieldGrid& grid, uint32 sample) noexcept
{
    const uint32 row = sample / grid.Columns;
    return {static_cast<float32>(sample % grid.Columns) * grid.SpacingXMetres,
            static_cast<float32>(row) * grid.SpacingZMetres};
}

[[nodiscard]] bool IsInsideGrid(const TerrainFieldGrid& grid, math::Vector2 positionMetres) noexcept
{
    return math::IsFinite(positionMetres.X) == true && math::IsFinite(positionMetres.Y) == true &&
           positionMetres.X >= 0 && positionMetres.Y >= 0 &&
           positionMetres.X <= static_cast<float32>(grid.Columns - 1) * grid.SpacingXMetres &&
           positionMetres.Y <= static_cast<float32>(grid.Rows - 1) * grid.SpacingZMetres;
}

/// Nearest index along one axis for a coordinate inside the grid; halves round up.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a coordinate and the spacing it is measured in.
[[nodiscard]] uint32 GetNearestAxisSample(float32 positionMetres, float32 spacingMetres, uint32 count) noexcept
{
    const float64 index = static_cast<float64>(positionMetres) / static_cast<float64>(spacingMetres);
    return math::Min(static_cast<uint32>(math::Floor(math::Max(index, 0.0) + 0.5)), count - 1);
}

[[nodiscard]] uint32 GetNearestSample(const TerrainFieldGrid& grid, math::Vector2 positionMetres) noexcept
{
    return GetNearestAxisSample(positionMetres.Y, grid.SpacingZMetres, grid.Rows) * grid.Columns +
           GetNearestAxisSample(positionMetres.X, grid.SpacingXMetres, grid.Columns);
}

[[nodiscard]] bool AreConstraintsValid(const TerrainFieldGrid& grid,
                                       const TerrainWaterwayConstraints& constraints) noexcept
{
    if (constraints.OutletSamples.GetSize() > MAX_TERRAIN_WATERWAY_OUTLETS ||
        constraints.Lakes.GetSize() > MAX_TERRAIN_WATERWAY_LAKES ||
        constraints.Crossings.GetSize() > MAX_TERRAIN_WATERWAY_CROSSINGS)
    {
        return false;
    }
    for (const TerrainLakeLevel& lake : constraints.Lakes)
    {
        if (IsInsideGrid(grid, lake.PositionMetres) == false || math::IsFinite(lake.LevelMetres) == false)
        {
            return false;
        }
    }
    for (const TerrainCrossing& crossing : constraints.Crossings)
    {
        if (IsInsideGrid(grid, crossing.FromMetres) == false || IsInsideGrid(grid, crossing.ToMetres) == false ||
            math::IsFinite(crossing.LandingRadiusMetres) == false || crossing.LandingRadiusMetres <= 0)
        {
            return false;
        }
    }
    return true;
}

/// One whole-domain drainage solve.
struct Routing final
{
    Array<float32> Filled;
    Array<TerrainFlowDirection> Direction;
    Array<uint32> Accumulation;

    [[nodiscard]] bool TryAllocate(usize samples)
    {
        return Filled.TryResize(samples, 0.0F) == true &&
               Direction.TryResize(samples, TerrainFlowDirection::Outlet) == true &&
               Accumulation.TryResize(samples, 0U) == true;
    }
};

/// A depression of the drained ground: standing water when it is authored or a channel crosses it.
struct Pool final
{
    float32 LevelMetres = 0;
    float32 DepthMetres = 0;
    uint32 AuthoredLake = TERRAIN_WATERWAY_NONE;
    bool IsWet = false;
};

/// Whether two closed segments in the ground plane touch.
[[nodiscard]] bool DoSegmentsTouch(math::Vector2 a, math::Vector2 b, math::Vector2 c, math::Vector2 d) noexcept
{
    const auto getSide = [](math::Vector2 from, math::Vector2 to, math::Vector2 point) noexcept -> float64 {
        return (static_cast<float64>(to.X) - static_cast<float64>(from.X)) *
                   (static_cast<float64>(point.Y) - static_cast<float64>(from.Y)) -
               (static_cast<float64>(to.Y) - static_cast<float64>(from.Y)) *
                   (static_cast<float64>(point.X) - static_cast<float64>(from.X));
    };
    const float64 sideC = getSide(a, b, c);
    const float64 sideD = getSide(a, b, d);
    const float64 sideA = getSide(c, d, a);
    const float64 sideB = getSide(c, d, b);
    // Overlapping bounds decide collinear segments, whose sides are all zero.
    return sideC * sideD <= 0 && sideA * sideB <= 0 && math::Max(a.X, b.X) >= math::Min(c.X, d.X) &&
           math::Max(c.X, d.X) >= math::Min(a.X, b.X) && math::Max(a.Y, b.Y) >= math::Min(c.Y, d.Y) &&
           math::Max(c.Y, d.Y) >= math::Min(a.Y, b.Y);
}

/// State of one solve. Each step returns Success to continue.
class WaterwaySolver final
{
public:
    WaterwaySolver(const TerrainFieldGrid& grid,
                   BorrowedView<const float32> elevationMetres,
                   const TerrainWaterwayParameters& parameters,
                   const TerrainWaterwayConstraints& constraints) noexcept
        : mGrid(grid), mElevation(elevationMetres), mParameters(parameters), mConstraints(constraints),
          mSamples(static_cast<uint32>(GetTerrainSampleCount(grid)))
    {
    }

    [[nodiscard]] TerrainWaterwayStatus Solve() noexcept
    {
        if (tryAllocate() == false)
        {
            return TerrainWaterwayStatus::AllocationFailed;
        }
        TerrainWaterwayStatus status = preparePools();
        for (bool isSettled = false; status == TerrainWaterwayStatus::Success && isSettled == false;)
        {
            status = runPass(isSettled);
        }
        if (status == TerrainWaterwayStatus::Success)
        {
            status = checkCrossingsSpanWater();
        }
        return status == TerrainWaterwayStatus::Success ? buildOutputs() : status;
    }

    [[nodiscard]] const TerrainWaterwayConflict& GetConflict() const noexcept
    {
        return mConflict;
    }

    [[nodiscard]] TerrainWaterways TakeResult() noexcept
    {
        return Move(mResult);
    }

private:
    [[nodiscard]] bool tryAllocate() noexcept
    {
        return mRoute.TryAllocate(mSamples) == true && mNextRoute.TryAllocate(mSamples) == true &&
               mRoutingGround.TryResize(mSamples, 0.0F) == true &&
               mLanding.TryResize(mSamples, TERRAIN_WATERWAY_NONE) == true &&
               mPoolOf.TryResize(mSamples, TERRAIN_WATERWAY_NONE) == true &&
               mRim.TryResize(mSamples, -LARGEST_METRES) == true && mOpenGround.TryResize(mSamples, 0.0F) == true &&
               mIsStanding.TryResize(mSamples, 0) == true && mLevel.TryResize(mSamples, 0.0F) == true &&
               mUpstreamLevel.TryResize(mSamples, 0.0F) == true && mCutLevel.TryResize(mSamples, 0.0F) == true &&
               mCuttingLake.TryResize(mSamples, TERRAIN_WATERWAY_NONE) == true &&
               mOrder.TryResize(mSamples, 0U) == true && mInflow.TryResize(mSamples, 0U) == true &&
               mTarget.TryResize(mSamples, 0.0F) == true && mOwner.TryResize(mSamples, TERRAIN_WATERWAY_NONE) == true &&
               mIsBed.TryResize(mSamples, 0) == true &&
               mResult.CarvedElevationMetres.TryResize(mSamples, 0.0F) == true &&
               mResult.WaterSurfaceMetres.TryResize(mSamples, 0.0F) == true &&
               mResult.Water.TryResize(mSamples, TerrainWaterKind::None) == true &&
               mResult.Exclusions.TryResize(mSamples, 0) == true;
    }

    [[nodiscard]] TerrainWaterwayStatus fail(const TerrainWaterwayConflict& conflict) noexcept
    {
        mConflict = conflict;
        return TerrainWaterwayStatus::Conflict;
    }

    /// Drain the routing ground. Rivers cross standing water along its bed, so their cut stays off the shore.
    [[nodiscard]] TerrainWaterwayStatus drain(Routing& outRoute) noexcept
    {
        TerrainDrainageSummary summary;
        ++mResult.Summary.DrainageSolves;
        switch (TryComputeTerrainOutletDrainage(mGrid,
                                                View(mRoutingGround),
                                                mConstraints.OutletSamples,
                                                View(mResult.CarvedElevationMetres),
                                                MutableView(outRoute.Filled),
                                                MutableView(outRoute.Direction),
                                                MutableView(outRoute.Accumulation),
                                                summary))
        {
            case TerrainFieldStatus::Success:
                return TerrainWaterwayStatus::Success;
            case TerrainFieldStatus::AllocationFailed:
                return TerrainWaterwayStatus::AllocationFailed;
            case TerrainFieldStatus::NonFiniteInput:
                return TerrainWaterwayStatus::NonFiniteInput;
            case TerrainFieldStatus::InvalidGrid:
            case TerrainFieldStatus::InvalidStorage:
            case TerrainFieldStatus::InvalidArgument:
                break;
        }
        return TerrainWaterwayStatus::InvalidArgument;
    }

    void markLanding(uint32 crossing, math::Vector2 centreMetres, float32 radiusMetres) noexcept
    {
        const uint32 nearest = GetNearestSample(mGrid, centreMetres);
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            const math::Vector2 offset = GetSamplePosition(mGrid, sample) - centreMetres;
            if ((sample == nearest || math::Dot(offset, offset) <= radiusMetres * radiusMetres) &&
                mLanding[sample] == TERRAIN_WATERWAY_NONE)
            {
                mLanding[sample] = crossing;
            }
        }
    }

    /// Fix the landings, the authored lakes' ways out and the pools before any channel is cut.
    [[nodiscard]] TerrainWaterwayStatus preparePools() noexcept
    {
        float32 highest = mElevation[0];
        for (const float32 elevation : mElevation)
        {
            highest = math::Max(highest, elevation);
        }
        mBarrierMetres = highest + math::Max(math::Abs(highest), 1.0F);
        for (uint32 crossing = 0; crossing < mConstraints.Crossings.GetSize(); ++crossing)
        {
            const TerrainCrossing& authored = mConstraints.Crossings[crossing];
            markLanding(crossing, authored.FromMetres, authored.LandingRadiusMetres);
            markLanding(crossing, authored.ToMetres, authored.LandingRadiusMetres);
        }
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            mRoutingGround[sample] = mLanding[sample] == TERRAIN_WATERWAY_NONE ? mElevation[sample] : mBarrierMetres;
        }
        for (const uint32 outlet : mConstraints.OutletSamples)
        {
            if (outlet < mSamples && mLanding[outlet] != TERRAIN_WATERWAY_NONE)
            {
                return fail(
                {
                    .Kind = TerrainWaterwayConflictKind::CrossingOnOutlet,
                    .Constraint = mLanding[outlet],
                    .Sample = outlet,
                    .ValueMetres = mElevation[outlet],
                });
            }
        }
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            mResult.CarvedElevationMetres[sample] = mElevation[sample];
            mResult.WaterSurfaceMetres[sample] = mElevation[sample];
        }
        TerrainWaterwayStatus status = drain(mRoute);
        if (status != TerrainWaterwayStatus::Success)
        {
            return status;
        }
        status = openLakes();
        if (status == TerrainWaterwayStatus::Success)
        {
            status = drain(mRoute);
        }
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            mOpenGround[sample] = mRoutingGround[sample];
        }
        return status;
    }

    /// Check each authored level against the drained ground and lower the lake's way out to it.
    [[nodiscard]] TerrainWaterwayStatus openLakes() noexcept
    {
        for (uint32 lake = 0; lake < mConstraints.Lakes.GetSize(); ++lake)
        {
            const float32 level = mConstraints.Lakes[lake].LevelMetres;
            uint32 sample = GetNearestSample(mGrid, mConstraints.Lakes[lake].PositionMetres);
            const float32 ground = mElevation[sample];
            const float32 spill = mRoute.Filled[sample];
            if (mLanding[sample] != TERRAIN_WATERWAY_NONE)
            {
                return fail(
                {
                    .Kind = TerrainWaterwayConflictKind::CrossingFlooded,
                    .Constraint = mLanding[sample],
                    .Sample = sample,
                    .ValueMetres = ground,
                    .LimitMetres = level,
                });
            }
            if (spill <= ground)
            {
                return fail(
                {
                    .Kind = TerrainWaterwayConflictKind::LakeHasNoBasin,
                    .Constraint = lake,
                    .Sample = sample,
                    .ValueMetres = level,
                    .LimitMetres = ground,
                });
            }
            if (level > spill)
            {
                return fail(
                {
                    .Kind = TerrainWaterwayConflictKind::LakeAboveSpill,
                    .Constraint = lake,
                    .Sample = sample,
                    .ValueMetres = level,
                    .LimitMetres = spill,
                });
            }
            if (ground >= level)
            {
                return fail(
                {
                    .Kind = TerrainWaterwayConflictKind::LakeIsDry,
                    .Constraint = lake,
                    .Sample = sample,
                    .ValueMetres = level,
                    .LimitMetres = ground,
                });
            }
            float32 lowest = level;
            for (uint32 next = 0; TryGetDownstream(mGrid, sample, mRoute.Direction[sample], next) == true;)
            {
                sample = next;
                if (mLanding[sample] != TERRAIN_WATERWAY_NONE)
                {
                    return fail(
                    {
                        .Kind = TerrainWaterwayConflictKind::CrossingBlocksRiver,
                        .Constraint = mLanding[sample],
                        .Sample = sample,
                        .ValueMetres = mElevation[sample],
                    });
                }
                lowest = math::Min(lowest, mRoute.Filled[sample]);
                mRoutingGround[sample] = math::Min(mRoutingGround[sample], lowest);
            }
        }
        return TerrainWaterwayStatus::Success;
    }

    /// Whether a sample lies in a depression of the current drainage or held standing water in the last pass.
    [[nodiscard]] bool isPooled(uint32 sample) const noexcept
    {
        return mRoute.Filled[sample] > mRoutingGround[sample] || mIsStanding[sample] != 0;
    }

    /// Label the pools of the current drainage. Water that already stands keeps its level, because the drainage reads
    /// its surface; a dry hollow that a river has cut open drops to the new way out.
    [[nodiscard]] TerrainWaterwayStatus findPools() noexcept
    {
        mPools.Clear();
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            mPoolOf[sample] = TERRAIN_WATERWAY_NONE;
        }
        for (uint32 seed = 0; seed < mSamples; ++seed)
        {
            if (mPoolOf[seed] != TERRAIN_WATERWAY_NONE || isPooled(seed) == false)
            {
                continue;
            }
            const uint32 pool = static_cast<uint32>(mPools.GetSize());
            Pool found;
            found.LevelMetres = mRoute.Filled[seed];
            mPoolOf[seed] = pool;
            mOrder[0] = seed;
            uint32 tail = 1;
            for (uint32 head = 0; head < tail; ++head)
            {
                const uint32 sample = mOrder[head];
                found.DepthMetres =
                    math::Max(found.DepthMetres, found.LevelMetres - mResult.CarvedElevationMetres[sample]);
                for (uint32 ordinal = 0; ordinal < TERRAIN_FLOW_NEIGHBOURS; ++ordinal)
                {
                    uint32 neighbour = 0;
                    if (TryGetDownstream(mGrid, sample, static_cast<TerrainFlowDirection>(ordinal), neighbour) ==
                            true &&
                        mPoolOf[neighbour] == TERRAIN_WATERWAY_NONE && isPooled(neighbour) == true &&
                        mRoute.Filled[neighbour] == found.LevelMetres)
                    {
                        mPoolOf[neighbour] = pool;
                        mOrder[tail] = neighbour;
                        ++tail;
                    }
                }
            }
            if (mPools.TryAdd(found) == false)
            {
                return TerrainWaterwayStatus::AllocationFailed;
            }
        }
        findRims();
        return assignLakes();
    }

    /// Give each authored lake the pool at its position, which must stand at the authored level.
    [[nodiscard]] TerrainWaterwayStatus assignLakes() noexcept
    {
        for (uint32 lake = 0; lake < mConstraints.Lakes.GetSize(); ++lake)
        {
            const uint32 sample = GetNearestSample(mGrid, mConstraints.Lakes[lake].PositionMetres);
            const float32 level = mConstraints.Lakes[lake].LevelMetres;
            const uint32 pool = mPoolOf[sample];
            const float32 standing = mRoute.Filled[sample];
            const uint32 other = pool == TERRAIN_WATERWAY_NONE ? pool : mPools[pool].AuthoredLake;
            if (pool == TERRAIN_WATERWAY_NONE || standing != level || other != TERRAIN_WATERWAY_NONE)
            {
                const TerrainWaterwayStatus status = fail(
                {
                    .Kind = TerrainWaterwayConflictKind::LakeLevelsDisagree,
                    .Constraint = lake,
                    .Sample = sample,
                    .ValueMetres = level,
                    .LimitMetres = standing,
                });
                mConflict.OtherConstraint = other != TERRAIN_WATERWAY_NONE ? other : findLakeAtLevel(lake, standing);
                return status;
            }
            mPools[pool].AuthoredLake = lake;
            mPools[pool].IsWet = true;
        }
        return TerrainWaterwayStatus::Success;
    }

    /// Ground around a pool must keep its level, so a bank beside it does not let it out.
    void findRims() noexcept
    {
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            mRim[sample] = -LARGEST_METRES;
            for (uint32 ordinal = 0; mPoolOf[sample] == TERRAIN_WATERWAY_NONE && ordinal < TERRAIN_FLOW_NEIGHBOURS;
                 ++ordinal)
            {
                uint32 neighbour = 0;
                if (TryGetDownstream(mGrid, sample, static_cast<TerrainFlowDirection>(ordinal), neighbour) == true &&
                    mPoolOf[neighbour] != TERRAIN_WATERWAY_NONE)
                {
                    mRim[sample] = math::Max(mRim[sample], mPools[mPoolOf[neighbour]].LevelMetres);
                }
            }
        }
    }

    [[nodiscard]] uint32 findLakeAtLevel(uint32 except, float32 levelMetres) const noexcept
    {
        for (uint32 lake = 0; lake < mConstraints.Lakes.GetSize(); ++lake)
        {
            if (lake != except && mConstraints.Lakes[lake].LevelMetres == levelMetres)
            {
                return lake;
            }
        }
        return TERRAIN_WATERWAY_NONE;
    }

    [[nodiscard]] bool isChannel(const Routing& route, uint32 sample) const noexcept
    {
        return IsRiverChannel(mGrid, mParameters.River, route.Accumulation[sample]);
    }

    [[nodiscard]] bool isInWetPool(uint32 sample) const noexcept
    {
        return mPoolOf[sample] != TERRAIN_WATERWAY_NONE && mPools[mPoolOf[sample]].IsWet == true;
    }

    /// Cut the current routing's channels and drain the whole domain again.
    [[nodiscard]] TerrainWaterwayStatus runPass(bool& outIsSettled) noexcept
    {
        ++mResult.Summary.Passes;
        TerrainWaterwayStatus status = findPools();
        if (status == TerrainWaterwayStatus::Success)
        {
            status = orderChannels();
        }
        if (status == TerrainWaterwayStatus::Success)
        {
            setChannelLevels();
            cutChannels();
            status = applyCut();
        }
        uint32 stray = TERRAIN_WATERWAY_NONE;
        if (status == TerrainWaterwayStatus::Success)
        {
            stray = settleChannelLevels();
            composeWater();
            status = checkLandingsAreDry();
        }
        if (status != TerrainWaterwayStatus::Success)
        {
            return status;
        }
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            // Standing water drains from its surface. A channel drains along its bed, which deepens downstream, so its
            // flat water cannot turn the route sideways.
            mIsStanding[sample] = isInWetPool(sample) == true ? uint8{1} : uint8{0};
            mRoutingGround[sample] = mIsStanding[sample] != 0
                                         ? mResult.WaterSurfaceMetres[sample]
                                         : math::Min(mOpenGround[sample], mResult.CarvedElevationMetres[sample]);
            if (mLanding[sample] != TERRAIN_WATERWAY_NONE)
            {
                mRoutingGround[sample] = mBarrierMetres;
            }
        }
        status = drain(mNextRoute);
        if (status != TerrainWaterwayStatus::Success)
        {
            return status;
        }
        for (uint32 sample = 0; sample < mSamples && stray == TERRAIN_WATERWAY_NONE; ++sample)
        {
            if (isChannel(mNextRoute, sample) == true && mOwner[sample] == TERRAIN_WATERWAY_NONE &&
                mResult.Water[sample] == TerrainWaterKind::None)
            {
                stray = sample;
            }
        }
        if (stray == TERRAIN_WATERWAY_NONE)
        {
            outIsSettled = true;
            return TerrainWaterwayStatus::Success;
        }
        if (mResult.Summary.Passes == mParameters.MaximumPasses)
        {
            return fail(
            {
                .Kind = TerrainWaterwayConflictKind::Unsettled,
                .Sample = stray,
                .ValueMetres = mResult.CarvedElevationMetres[stray],
            });
        }
        Routing cut = Move(mRoute);
        mRoute = Move(mNextRoute);
        mNextRoute = Move(cut);
        return TerrainWaterwayStatus::Success;
    }

    /// List the channels upstream first and fill the pools they cross.
    [[nodiscard]] TerrainWaterwayStatus orderChannels() noexcept
    {
        uint32 channels = 0;
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            mInflow[sample] = 0;
        }
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            if (isChannel(mRoute, sample) == false)
            {
                continue;
            }
            if (mLanding[sample] != TERRAIN_WATERWAY_NONE)
            {
                return fail(
                {
                    .Kind = TerrainWaterwayConflictKind::CrossingBlocksRiver,
                    .Constraint = mLanding[sample],
                    .Sample = sample,
                    .ValueMetres = mElevation[sample],
                });
            }
            ++channels;
            if (mPoolOf[sample] != TERRAIN_WATERWAY_NONE)
            {
                mPools[mPoolOf[sample]].IsWet = true;
            }
            uint32 target = 0;
            if (TryGetDownstream(mGrid, sample, mRoute.Direction[sample], target) == true)
            {
                ++mInflow[target];
            }
        }
        uint32 tail = 0;
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            if (isChannel(mRoute, sample) == true && mInflow[sample] == 0)
            {
                mOrder[tail] = sample;
                ++tail;
            }
        }
        for (uint32 head = 0; head < tail; ++head)
        {
            uint32 target = 0;
            if (TryGetDownstream(mGrid, mOrder[head], mRoute.Direction[mOrder[head]], target) == true)
            {
                --mInflow[target];
                if (mInflow[target] == 0)
                {
                    mOrder[tail] = target;
                    ++tail;
                }
            }
        }
        // Contributing area grows downstream, so every channel drains through channels and the walk reaches them all.
        LUDUS_ASSERT(tail == channels);
        mChannels = channels;
        return TerrainWaterwayStatus::Success;
    }

    /// Give each channel sample outside the pools its own level, then make water run downhill: no level exceeds the
    /// one upstream, and a pool backs up into the rivers that enter it.
    template <typename GetOwnLevelType>
    void setLevels(const GetOwnLevelType& getOwnLevel) noexcept
    {
        for (uint32 position = 0; position < mChannels; ++position)
        {
            mUpstreamLevel[mOrder[position]] = LARGEST_METRES;
        }
        for (uint32 position = 0; position < mChannels; ++position)
        {
            const uint32 sample = mOrder[position];
            if (isInWetPool(sample) == true)
            {
                mLevel[sample] = mPools[mPoolOf[sample]].LevelMetres;
                mCuttingLake[sample] = mPools[mPoolOf[sample]].AuthoredLake;
            }
            else
            {
                const float32 own = getOwnLevel(sample);
                if (own <= mUpstreamLevel[sample])
                {
                    mCuttingLake[sample] = TERRAIN_WATERWAY_NONE;
                }
                mLevel[sample] = math::Min(own, mUpstreamLevel[sample]);
            }
            uint32 target = 0;
            if (TryGetDownstream(mGrid, sample, mRoute.Direction[sample], target) == true &&
                mLevel[sample] < mUpstreamLevel[target])
            {
                mUpstreamLevel[target] = mLevel[sample];
                mCuttingLake[target] = mCuttingLake[sample];
            }
        }
        for (uint32 position = mChannels; position > 0; --position)
        {
            const uint32 sample = mOrder[position - 1];
            uint32 target = 0;
            if (TryGetDownstream(mGrid, sample, mRoute.Direction[sample], target) == true)
            {
                mLevel[sample] = math::Max(mLevel[sample], mLevel[target]);
            }
            // Only a pool raises the water above it, and drained ground never lies below the pool it drains to.
            LUDUS_ASSERT(mLevel[sample] <= mElevation[sample] || isInWetPool(sample) == true);
        }
    }

    [[nodiscard]] float32 getWaterDepth(uint32 channel) const noexcept
    {
        const RiverSection section = ComputeRiverSection(mGrid, mParameters.River, mRoute.Accumulation[channel]);
        return static_cast<float32>(static_cast<float64>(mParameters.River.WaterFraction) * section.DepthMetres);
    }

    void setChannelLevels() noexcept
    {
        setLevels([this](uint32 sample) noexcept -> float32 {
            // Below the original ground, and never above water or ground that an earlier pass lowered. Reading the
            // earlier bed instead would let a small tributary inside a deep river lower that river again.
            const RiverSection section = ComputeRiverSection(mGrid, mParameters.River, mRoute.Accumulation[sample]);
            const float64 bankFull =
                static_cast<float64>(mElevation[sample]) -
                (1.0 - static_cast<float64>(mParameters.River.WaterFraction)) * section.DepthMetres;
            return math::Min(static_cast<float32>(bankFull), mResult.WaterSurfaceMetres[sample]);
        });
    }

    /// Lower each river onto the ground its cut left, which a deeper neighbour may have taken further.
    /// @return A channel sample that the water no longer covers, or TERRAIN_WATERWAY_NONE.
    [[nodiscard]] uint32 settleChannelLevels() noexcept
    {
        for (uint32 position = 0; position < mChannels; ++position)
        {
            mCutLevel[mOrder[position]] = mLevel[mOrder[position]];
        }
        setLevels([this](uint32 sample) noexcept -> float32 {
            return math::Min(mCutLevel[sample], mResult.CarvedElevationMetres[sample] + getWaterDepth(sample));
        });
        uint32 dry = TERRAIN_WATERWAY_NONE;
        for (uint32 position = 0; position < mChannels; ++position)
        {
            const uint32 sample = mOrder[position];
            if (mLevel[sample] <= mResult.CarvedElevationMetres[sample] && isInWetPool(sample) == false)
            {
                dry = math::Min(dry, sample);
            }
        }
        return dry;
    }

    /// Lowest section target of every sample and the channel that sets it.
    void cutChannels() noexcept
    {
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            mOwner[sample] = TERRAIN_WATERWAY_NONE;
            mIsBed[sample] = 0;
        }
        for (uint32 channel = 0; channel < mSamples; ++channel)
        {
            if (isChannel(mRoute, channel) == false)
            {
                continue;
            }
            const RiverSection section = ComputeRiverSection(mGrid, mParameters.River, mRoute.Accumulation[channel]);
            const float32 bedMetres = mLevel[channel] - getWaterDepth(channel);
            const float32 reach = section.HalfWidthMetres + section.BankWidthMetres;
            const RiverWindow window = GetRiverWindow(mGrid, section, channel);
            for (uint32 z = window.FirstZ; z <= window.LastZ; ++z)
            {
                for (uint32 x = window.FirstX; x <= window.LastX; ++x)
                {
                    const uint32 sample = z * mGrid.Columns + x;
                    const float32 distance = GetSampleDistanceMetres(mGrid, sample, channel);
                    if (distance > reach && distance > 0)
                    {
                        continue;
                    }
                    float32 target = ComputeRiverSectionTarget(section, bedMetres, distance, mElevation[sample]);
                    if (sample != channel)
                    {
                        target = math::Max(target, mRim[sample]);
                    }
                    if (distance <= section.HalfWidthMetres || distance == 0)
                    {
                        mIsBed[sample] = 1;
                    }
                    // Channels are visited in ascending index, so a strict comparison ties to the lower index.
                    if (mOwner[sample] == TERRAIN_WATERWAY_NONE || target < mTarget[sample])
                    {
                        mTarget[sample] = target;
                        mOwner[sample] = channel;
                    }
                }
            }
        }
    }

    /// Apply the cut to the ground.
    [[nodiscard]] TerrainWaterwayStatus applyCut() noexcept
    {
        TerrainWaterwaySummary& summary = mResult.Summary;
        summary.CarvedSamples = 0;
        summary.MaximumCutMetres = 0;
        uint32 deepest = 0;
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            const bool isCut = mOwner[sample] != TERRAIN_WATERWAY_NONE && mLanding[sample] == TERRAIN_WATERWAY_NONE;
            const float32 carved = isCut == true ? math::Min(mResult.CarvedElevationMetres[sample], mTarget[sample])
                                                 : mResult.CarvedElevationMetres[sample];
            const float32 cut = mElevation[sample] - carved;
            summary.CarvedSamples += cut > 0 ? 1 : 0;
            if (cut > summary.MaximumCutMetres)
            {
                summary.MaximumCutMetres = cut;
                deepest = sample;
            }
            mResult.CarvedElevationMetres[sample] = carved;
        }
        if (summary.MaximumCutMetres > mParameters.MaximumCutMetres)
        {
            return fail(
            {
                .Kind = TerrainWaterwayConflictKind::CutTooDeep,
                .Constraint = mCuttingLake[mOwner[deepest]],
                .Sample = deepest,
                .ValueMetres = summary.MaximumCutMetres,
                .LimitMetres = mParameters.MaximumCutMetres,
            });
        }
        return TerrainWaterwayStatus::Success;
    }

    /// Stand water in the pools and channels.
    void composeWater() noexcept
    {
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            const float32 carved = mResult.CarvedElevationMetres[sample];
            TerrainWaterKind water = TerrainWaterKind::None;
            float32 surface = carved;
            if (isInWetPool(sample) == true)
            {
                const Pool& pool = mPools[mPoolOf[sample]];
                surface = math::Max(pool.LevelMetres, carved);
                water = pool.AuthoredLake != TERRAIN_WATERWAY_NONE || pool.DepthMetres >= mParameters.LakeDepthMetres
                            ? TerrainWaterKind::Lake
                            : TerrainWaterKind::River;
            }
            else if (mOwner[sample] != TERRAIN_WATERWAY_NONE && mLanding[sample] == TERRAIN_WATERWAY_NONE)
            {
                const uint32 channel = isChannel(mRoute, sample) == true ? sample : mOwner[sample];
                surface = math::Max(mLevel[channel], carved);
                water = TerrainWaterKind::River;
            }
            mResult.WaterSurfaceMetres[sample] = surface;
            mResult.Water[sample] = surface > carved ? water : TerrainWaterKind::None;
        }
    }

    /// A landing is flooded when the river beside it, or water touching it, stands above its ground.
    [[nodiscard]] TerrainWaterwayStatus checkLandingsAreDry() noexcept
    {
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            if (mLanding[sample] == TERRAIN_WATERWAY_NONE)
            {
                continue;
            }
            float32 level = mElevation[sample];
            if (mIsBed[sample] != 0)
            {
                level = math::Max(level, mLevel[mOwner[sample]]);
            }
            for (uint32 ordinal = 0; ordinal < TERRAIN_FLOW_NEIGHBOURS; ++ordinal)
            {
                uint32 neighbour = 0;
                if (TryGetDownstream(mGrid, sample, static_cast<TerrainFlowDirection>(ordinal), neighbour) == true &&
                    isInWetPool(neighbour) == true)
                {
                    level = math::Max(level, mPools[mPoolOf[neighbour]].LevelMetres);
                }
            }
            if (level > mElevation[sample])
            {
                return fail(
                {
                    .Kind = TerrainWaterwayConflictKind::CrossingFlooded,
                    .Constraint = mLanding[sample],
                    .Sample = sample,
                    .ValueMetres = mElevation[sample],
                    .LimitMetres = level,
                });
            }
        }
        return TerrainWaterwayStatus::Success;
    }

    [[nodiscard]] TerrainWaterwayStatus checkCrossingsSpanWater() noexcept
    {
        for (uint32 crossing = 0; crossing < mConstraints.Crossings.GetSize(); ++crossing)
        {
            const TerrainCrossing& authored = mConstraints.Crossings[crossing];
            bool isSpanning = false;
            for (uint32 position = 0; position < mChannels && isSpanning == false; ++position)
            {
                const uint32 sample = mOrder[position];
                uint32 target = sample;
                (void)TryGetDownstream(mGrid, sample, mRoute.Direction[sample], target);
                isSpanning = DoSegmentsTouch(authored.FromMetres,
                                             authored.ToMetres,
                                             GetSamplePosition(mGrid, sample),
                                             GetSamplePosition(mGrid, target));
            }
            if (isSpanning == false)
            {
                const math::Vector2 middle = (authored.FromMetres + authored.ToMetres) * 0.5F;
                const uint32 sample = GetNearestSample(mGrid, middle);
                return fail(
                {
                    .Kind = TerrainWaterwayConflictKind::CrossingMissesRiver,
                    .Constraint = crossing,
                    .Sample = sample,
                    .ValueMetres = mElevation[sample],
                });
            }
        }
        return TerrainWaterwayStatus::Success;
    }

    [[nodiscard]] TerrainWaterwayStatus buildOutputs() noexcept
    {
        TerrainWaterwayStatus status = extractRivers();
        if (status == TerrainWaterwayStatus::Success)
        {
            status = listLakes();
        }
        if (status == TerrainWaterwayStatus::Success)
        {
            status =
                internal::TryTraceTerrainShores(mGrid, View(mResult.CarvedElevationMetres), View(mLakeOf), mResult) ==
                        true
                    ? markExclusions()
                    : TerrainWaterwayStatus::AllocationFailed;
        }
        return status;
    }

    [[nodiscard]] TerrainWaterwayStatus extractRivers() noexcept
    {
        TerrainRiverNetworkSummary counts;
        TerrainRiverStatus status = extractRiversInto(counts);
        if (status == TerrainRiverStatus::CapacityExceeded)
        {
            if (mResult.RiverPoints.TryResize(counts.PointCount, 0U) == false ||
                mResult.RiverLevelsMetres.TryResize(counts.PointCount, 0.0F) == false ||
                mResult.RiverSegments.TryResize(counts.SegmentCount) == false)
            {
                return TerrainWaterwayStatus::AllocationFailed;
            }
            status = extractRiversInto(counts);
        }
        if (status != TerrainRiverStatus::Success)
        {
            LUDUS_ASSERT(status == TerrainRiverStatus::AllocationFailed);
            return TerrainWaterwayStatus::AllocationFailed;
        }
        for (usize point = 0; point < mResult.RiverPoints.GetSize(); ++point)
        {
            mResult.RiverLevelsMetres[point] = mLevel[mResult.RiverPoints[point]];
        }
        return TerrainWaterwayStatus::Success;
    }

    [[nodiscard]] TerrainRiverStatus extractRiversInto(TerrainRiverNetworkSummary& outCounts) noexcept
    {
        return TryExtractTerrainRivers(mGrid,
                                       View(mRoute.Direction),
                                       View(mRoute.Accumulation),
                                       mParameters.River,
                                       MutableView(mResult.RiverPoints),
                                       MutableView(mResult.RiverSegments),
                                       outCounts);
    }

    /// Number the lakes by their first sample and count what each covers.
    [[nodiscard]] TerrainWaterwayStatus listLakes() noexcept
    {
        Array<uint32> lakeOfPool;
        if (lakeOfPool.TryResize(mPools.GetSize(), TERRAIN_WATERWAY_NONE) == false ||
            mLakeOf.TryResize(mSamples, TERRAIN_WATERWAY_NONE) == false)
        {
            return TerrainWaterwayStatus::AllocationFailed;
        }
        TerrainWaterwaySummary& summary = mResult.Summary;
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            summary.RiverSamples += mResult.Water[sample] == TerrainWaterKind::River ? 1 : 0;
            if (mResult.Water[sample] != TerrainWaterKind::Lake)
            {
                continue;
            }
            ++summary.LakeSamples;
            const Pool& pool = mPools[mPoolOf[sample]];
            uint32& lake = lakeOfPool[mPoolOf[sample]];
            if (lake == TERRAIN_WATERWAY_NONE)
            {
                lake = static_cast<uint32>(mResult.Lakes.GetSize());
                if (mResult.Lakes.TryAdd(
                {
                    .LevelMetres = pool.LevelMetres,
                    .AuthoredLake = pool.AuthoredLake,
                }) == false)
                {
                    return TerrainWaterwayStatus::AllocationFailed;
                }
            }
            mLakeOf[sample] = lake;
            TerrainLake& counted = mResult.Lakes[lake];
            ++counted.Samples;
            counted.MaximumDepthMetres =
                math::Max(counted.MaximumDepthMetres, pool.LevelMetres - mResult.CarvedElevationMetres[sample]);
        }
        return TerrainWaterwayStatus::Success;
    }

    /// Mark water, landings and the ground within the bank distance of water.
    [[nodiscard]] TerrainWaterwayStatus markExclusions() noexcept
    {
        const float32 bankMetres = mParameters.BankExclusionMetres;
        const float32 unreached = LARGEST_METRES;
        // Distance along the row to the nearest water, reusing the finished section targets.
        for (uint32 z = 0; z < mGrid.Rows; ++z)
        {
            const uint32 first = z * mGrid.Columns;
            float32 distance = unreached;
            for (uint32 x = 0; x < mGrid.Columns; ++x)
            {
                distance = stepBankDistance(first + x, distance);
                mTarget[first + x] = distance;
            }
            distance = unreached;
            for (uint32 x = mGrid.Columns; x > 0; --x)
            {
                distance = stepBankDistance(first + x - 1, distance);
                mTarget[first + x - 1] = math::Min(mTarget[first + x - 1], distance);
            }
        }
        const uint32 rows =
            static_cast<uint32>(math::Min(math::Floor(static_cast<float64>(bankMetres / mGrid.SpacingZMetres)),
                                          static_cast<float64>(mGrid.Rows - 1)));
        for (uint32 sample = 0; sample < mSamples; ++sample)
        {
            uint8& flags = mResult.Exclusions[sample];
            flags = mLanding[sample] == TERRAIN_WATERWAY_NONE ? uint8{0} : TERRAIN_EXCLUSION_CROSSING;
            if (mResult.Water[sample] != TerrainWaterKind::None)
            {
                flags = static_cast<uint8>(flags | TERRAIN_EXCLUSION_WATER);
                continue;
            }
            const uint32 column = sample % mGrid.Columns;
            const uint32 row = sample / mGrid.Columns;
            bool isBank = false;
            for (uint32 z = row - math::Min(row, rows); z <= math::Min(row + rows, mGrid.Rows - 1); ++z)
            {
                const float32 along = mTarget[z * mGrid.Columns + column];
                const float32 across = static_cast<float32>(z > row ? z - row : row - z) * mGrid.SpacingZMetres;
                isBank = isBank == true ||
                         (along <= bankMetres && along * along + across * across <= bankMetres * bankMetres);
            }
            if (isBank == true)
            {
                flags = static_cast<uint8>(flags | TERRAIN_EXCLUSION_BANK);
                ++mResult.Summary.BankSamples;
            }
        }
        return TerrainWaterwayStatus::Success;
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a sample index and a distance.
    [[nodiscard]] float32 stepBankDistance(uint32 sample, float32 previousMetres) const noexcept
    {
        if (mResult.Water[sample] != TerrainWaterKind::None)
        {
            return 0;
        }
        return previousMetres > mParameters.BankExclusionMetres ? previousMetres
                                                                : previousMetres + mGrid.SpacingXMetres;
    }

    const TerrainFieldGrid& mGrid;
    BorrowedView<const float32> mElevation;
    const TerrainWaterwayParameters& mParameters;
    const TerrainWaterwayConstraints& mConstraints;
    uint32 mSamples = 0;
    uint32 mChannels = 0;
    float32 mBarrierMetres = 0;
    /// Drainage that the current cut follows, and the drainage of the surface that cut left.
    Routing mRoute;
    Routing mNextRoute;
    /// Ground or water surface the next drainage solve reads; landings are raised to the barrier.
    Array<float32> mRoutingGround;
    /// Ground before any channel, with the authored lakes' ways out lowered to their levels.
    Array<float32> mOpenGround;
    /// Crossing whose landing covers each sample.
    Array<uint32> mLanding;
    Array<Pool> mPools;
    Array<uint32> mPoolOf;
    /// Level of the highest pool beside each sample outside the pools.
    Array<float32> mRim;
    /// Whether the last pass left standing water on each sample.
    Array<uint8> mIsStanding;
    /// Water level of each channel sample and the authored lake that lowered it.
    Array<float32> mLevel;
    Array<float32> mUpstreamLevel;
    /// Levels that set the current cut.
    Array<float32> mCutLevel;
    Array<uint32> mCuttingLake;
    /// Channel samples, upstream first; also the queue of the pool search.
    Array<uint32> mOrder;
    Array<uint32> mInflow;
    /// Lowest section target, the channel that set it, and whether the sample lies within a channel's half-width.
    Array<float32> mTarget;
    Array<uint32> mOwner;
    Array<uint8> mIsBed;
    Array<uint32> mLakeOf;
    TerrainWaterwayConflict mConflict;
    TerrainWaterways mResult;
};
} // namespace

bool AreTerrainWaterwayParametersValid(const TerrainFieldGrid& grid,
                                       const TerrainWaterwayParameters& parameters) noexcept
{
    return IsTerrainFieldGridValid(grid) == true && AreTerrainRiverParametersValid(parameters.River) == true &&
           math::IsFinite(parameters.LakeDepthMetres) == true && parameters.LakeDepthMetres >= 0 &&
           math::IsFinite(parameters.MaximumCutMetres) == true && parameters.MaximumCutMetres > 0 &&
           math::IsFinite(parameters.BankExclusionMetres) == true && parameters.BankExclusionMetres >= 0 &&
           (grid.Rows <= MAX_TERRAIN_BANK_EXCLUSION_ROWS ||
            parameters.BankExclusionMetres <=
                static_cast<float32>(MAX_TERRAIN_BANK_EXCLUSION_ROWS) * grid.SpacingZMetres) &&
           parameters.MaximumPasses > 0 && parameters.MaximumPasses <= MAX_TERRAIN_WATERWAY_PASSES;
}

uint32 FindNearestTerrainBorderSample(const TerrainFieldGrid& grid, math::Vector2 positionMetres) noexcept
{
    uint32 nearest = 0;
    float32 nearestSquared = LARGEST_METRES;
    for (uint32 sample = 0; sample < GetTerrainSampleCount(grid); ++sample)
    {
        const uint32 x = sample % grid.Columns;
        const uint32 z = sample / grid.Columns;
        if (x != 0 && z != 0 && x + 1 != grid.Columns && z + 1 != grid.Rows)
        {
            continue;
        }
        const math::Vector2 offset = GetSamplePosition(grid, sample) - positionMetres;
        const float32 squared = math::Dot(offset, offset);
        if (squared < nearestSquared)
        {
            nearestSquared = squared;
            nearest = sample;
        }
    }
    return nearest;
}

TerrainWaterwayStatus TrySolveTerrainWaterways(const TerrainFieldGrid& grid,
                                               BorrowedView<const float32> elevationMetres,
                                               const TerrainWaterwayParameters& parameters,
                                               const TerrainWaterwayConstraints& constraints,
                                               TerrainWaterways& outWaterways,
                                               TerrainWaterwayConflict& outConflict) noexcept
{
    if (IsTerrainFieldGridValid(grid) == false)
    {
        return TerrainWaterwayStatus::InvalidGrid;
    }
    if (internal::HoldsOnePerSample(elevationMetres, GetTerrainSampleCount(grid)) == false ||
        constraints.OutletSamples.IsValid() == false || constraints.Lakes.IsValid() == false ||
        constraints.Crossings.IsValid() == false)
    {
        return TerrainWaterwayStatus::InvalidStorage;
    }
    if (AreTerrainWaterwayParametersValid(grid, parameters) == false || AreConstraintsValid(grid, constraints) == false)
    {
        return TerrainWaterwayStatus::InvalidArgument;
    }
    if (internal::AreElevationsFinite(elevationMetres) == false)
    {
        return TerrainWaterwayStatus::NonFiniteInput;
    }
    WaterwaySolver solver(grid, elevationMetres, parameters, constraints);
    const TerrainWaterwayStatus status = solver.Solve();
    if (status == TerrainWaterwayStatus::Success)
    {
        outWaterways = solver.TakeResult();
    }
    else if (status == TerrainWaterwayStatus::Conflict)
    {
        outConflict = solver.GetConflict();
    }
    return status;
}

bool TryWriteTerrainPlacementMask(BorrowedView<const uint8> exclusions,
                                  uint8 excludedFlags,
                                  BorrowedView<uint16> outMask) noexcept
{
    if (exclusions.IsValid() == false || outMask.IsValid() == false || exclusions.GetSize() != outMask.GetSize())
    {
        return false;
    }
    for (usize sample = 0; sample < exclusions.GetSize(); ++sample)
    {
        outMask[sample] = (exclusions[sample] & excludedFlags) == 0 ? PLACEMENT_ALLOWED : uint16{0};
    }
    return true;
}
} // namespace ludus::content::terrain
