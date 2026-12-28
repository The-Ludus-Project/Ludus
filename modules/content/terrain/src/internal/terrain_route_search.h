#pragma once

// Line evaluation and least-cost path search of the route solver (terrain_routes.cpp) and the network proposal
// (terrain_route_proposal.cpp). See terrain_routes.h for the rules and attribution.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_routes.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain::internal
{
/// Largest offset of a segment along one axis, in samples: mask M4 of Galin et al., section 5.1.
inline constexpr int32 ROUTE_MASK_REACH = 4;
/// Coprime offsets of that mask.
inline constexpr uint32 ROUTE_HEADINGS = 48;

/// Rules of one search. Diagnosis relaxes one of them at a time.
struct RouteRules final
{
    TerrainRouteClass Class;
    bool ShouldIgnoreAreas = false;
};

/// One straight line over the ground.
struct RouteLine final
{
    foundation::math::Vector2 FromMetres{};
    foundation::math::Vector2 ToMetres{};
    float64 LengthMetres = 0;
    /// Height at the end minus height at the start.
    float64 RiseMetres = 0;
    /// Steepest rise over run.
    float64 Grade = 0;
    float64 CutCubicMetres = 0;
    float64 FillCubicMetres = 0;
    /// Largest difference between the ground and the line anywhere across the width.
    float64 MaximumDeviationMetres = 0;
    /// Highest ground above the line, anywhere across the width.
    float64 GroundAboveMetres = 0;
    /// Highest water above the line, anywhere across the width.
    float64 WaterAboveMetres = 0;
    /// Deepest water below the ground's surface.
    float64 MaximumDepthMetres = 0;
    /// Whether any part of the width meets water.
    bool IsWet = false;
};

/// Ground, water and areas of one solve.
class RouteGround final
{
public:
    explicit RouteGround(const TerrainRouteScene& scene) noexcept;

    [[nodiscard]] LUDUS_INLINE const TerrainFieldGrid& GetGrid() const noexcept
    {
        return mScene.Grid;
    }
    [[nodiscard]] LUDUS_INLINE const TerrainRouteScene& GetScene() const noexcept
    {
        return mScene;
    }
    /// Ground height on the terrain's triangles, whose diagonals join a cell's (0,0) to its (1,1) sample. Positions
    /// clamp to the grid.
    [[nodiscard]] float64 GetHeight(foundation::math::Vector2 positionMetres) const noexcept;
    /// Water above the ground; at most WET_DEPTH_METRES counts as dry.
    [[nodiscard]] float64 GetDepth(foundation::math::Vector2 positionMetres) const noexcept;
    /// Whether the width across a line's end is dry.
    [[nodiscard]] bool IsEndDry(foundation::math::Vector2 endMetres,
                                foundation::math::Vector2 otherMetres,
                                float32 widthMetres) const noexcept;
    /// Measure the straight line between the ground at two different positions.
    [[nodiscard]] RouteLine MeasureLine(foundation::math::Vector2 fromMetres,
                                        foundation::math::Vector2 toMetres,
                                        float32 widthMetres) const noexcept;
    /// First protected area within a distance of a segment.
    [[nodiscard]] bool FindArea(foundation::math::Vector2 fromMetres,
                                foundation::math::Vector2 toMetres,
                                float32 reachMetres,
                                uint32& outArea) const noexcept;

private:
    [[nodiscard]] float64 interpolate(foundation::BorrowedView<const float32> values,
                                      foundation::math::Vector2 positionMetres) const noexcept;

    TerrainRouteScene mScene;
};

/// Check a measured line that stays dry. Returns the first broken rule, or None.
[[nodiscard]] TerrainRouteFinding
CheckRouteLine(const RouteGround& ground, const RouteRules& rules, const RouteLine& line) noexcept;

/// Check a measured line between two dry banks. Returns the first broken rule, or None.
[[nodiscard]] TerrainRouteFinding
CheckRouteCrossing(const RouteGround& ground, const RouteRules& rules, const RouteLine& line) noexcept;

/// Cost of a dry line or a crossing in metres of level route.
[[nodiscard]] float64
ComputeRouteCost(const TerrainRouteClass& routeClass, const RouteLine& line, bool isCrossing) noexcept;

/// Cut and fill of the level pad of a switchback.
struct RoutePad final
{
    float64 CutCubicMetres = 0;
    float64 FillCubicMetres = 0;
    /// Largest cut or fill.
    float64 MaximumDeviationMetres = 0;
    /// False when the pad is wet, protected, outside the grid or needs too much earthwork.
    bool IsAdmitted = false;
};

/// Measure and check the pad around a sample.
[[nodiscard]] RoutePad MeasureRoutePad(const RouteGround& ground, const RouteRules& rules, uint32 sample) noexcept;

/// Cost of an admitted pad.
[[nodiscard]] float64 ComputeRoutePadCost(const TerrainRouteClass& routeClass, const RoutePad& pad) noexcept;

/// How a search ended.
enum class RouteSearchStatus : uint8
{
    Found,
    NoRoute,
    Limit,
    AllocationFailed,
};

/// A path over ground samples.
struct RoutePath final
{
    foundation::Array<uint32> Samples;
    /// TERRAIN_ROUTE_POINT_* flags, one per sample.
    foundation::Array<uint8> Flags;
    float64 Cost = 0;
};

/// A* over (sample, heading). A state means that a leg along the heading reached the sample and is long enough to
/// turn from. Storage is reused between searches.
class RouteSearch final
{
public:
    /// Adopt a ground and rules and forget cached costs. The ground must outlive the searches.
    [[nodiscard]] bool TryPrepare(const RouteGround& ground, const RouteRules& rules) noexcept;

    /// Find the cheapest path from any source to any target.
    /// @param sources Distinct samples.
    /// @param targets Distinct samples, at most MAX_TERRAIN_ROUTE_NODES, none of them a source.
    /// @param maximumStates States to settle before stopping with Limit.
    /// @param outPath Written only when Found.
    /// @param inoutStates Raised by the settled states.
    [[nodiscard]] RouteSearchStatus Find(foundation::BorrowedView<const uint32> sources,
                                         foundation::BorrowedView<const uint32> targets,
                                         uint32 maximumStates,
                                         RoutePath& outPath,
                                         uint64& inoutStates) noexcept;

private:
    enum class Turn : uint8
    {
        Refused,
        Bend,
        Switchback,
    };

    struct Heading final
    {
        int32 X = 0;
        int32 Z = 0;
        float64 LengthMetres = 0;
        /// Steps of a leg between two turns.
        uint32 TurnSteps = 1;
        /// Steps of the first or last leg.
        uint32 EndSteps = 1;
    };

    /// One graded step, or one crossing of several steps.
    struct Element final
    {
        float64 Cost = 0;
        uint32 Steps = 0;
        bool IsCrossing = false;
    };

    struct Leg final
    {
        float64 Cost = 0;
        uint32 Sample = 0;
        uint32 Steps = 0;
    };

    struct Entry final
    {
        float64 Estimate = 0;
        uint32 State = 0;
    };

    void makeHeadings() noexcept;
    [[nodiscard]] bool tryStep(uint32 sample, const Heading& heading, uint32 steps, uint32& outSample) const noexcept;
    [[nodiscard]] bool tryGetElement(uint32 sample, uint32 heading, Element& outElement) noexcept;
    [[nodiscard]] Element computeElement(uint32 sample, uint32 heading) const noexcept;
    /// Follow a heading for at least a number of steps, or for exactly that many.
    [[nodiscard]] bool tryWalk(uint32 sample, uint32 heading, uint32 steps, bool isExact, Leg& outLeg) noexcept;
    [[nodiscard]] bool tryGetTurnCost(uint32 sample, Turn turn, float64& outCost) noexcept;
    /// Heading and steps that join two samples in a straight line.
    [[nodiscard]] bool
    findHeading(uint32 fromSample, uint32 toSample, uint32& outHeading, uint32& outSteps) const noexcept;
    [[nodiscard]] float64 estimate(uint32 sample) const noexcept;
    [[nodiscard]] bool tryRelax(uint32 state, uint32 sample, uint32 parent, float64 cost) noexcept;
    [[nodiscard]] bool tryPush(Entry entry) noexcept;
    [[nodiscard]] Entry pop() noexcept;
    [[nodiscard]] bool tryStart(foundation::BorrowedView<const uint32> sources) noexcept;
    [[nodiscard]] bool tryExpand(uint32 state) noexcept;
    [[nodiscard]] bool tryFinish(uint32 state) noexcept;
    [[nodiscard]] bool tryReconstruct(uint32 state, RoutePath& outPath) noexcept;

    const RouteGround* mGroundOrNull = nullptr;
    RouteRules mRules;
    foundation::StaticArray<Heading, ROUTE_HEADINGS> mHeadings{};
    foundation::StaticArray<Turn, static_cast<usize>(ROUTE_HEADINGS) * ROUTE_HEADINGS> mTurns{};
    uint32 mSampleCount = 0;
    /// First of the states that stand for reached targets.
    uint32 mFirstTargetState = 0;
    foundation::Array<Element> mElements;
    foundation::Array<float64> mPadCosts;
    foundation::Array<float64> mCosts;
    foundation::Array<uint32> mParents;
    foundation::Array<uint8> mIsSettled;
    foundation::Array<Entry> mQueue;
    foundation::BorrowedView<const uint32> mTargets;
};
} // namespace ludus::content::terrain::internal
