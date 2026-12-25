// Centre lines, estimates and problems of a route network; see terrain_routes.h for the contracts and attribution.

#include <ludus/content/terrain/terrain_routes.h>

#include "internal/terrain_grid.h"
#include "internal/terrain_river_profile.h"
#include "internal/terrain_route_network.h"
#include "internal/terrain_route_search.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/geometry/path.hpp>
#include <ludus/foundation/geometry/status.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain
{
namespace
{
namespace geometry = foundation::geometry;
namespace math = foundation::math;
using foundation::Array;
using foundation::BorrowedView;
using foundation::Move;
using foundation::StaticArray;
using internal::CheckRouteCrossing;
using internal::CheckRouteLine;
using internal::ComputeRouteCost;
using internal::ComputeRoutePadCost;
using internal::FindRouteNode;
using internal::GetNearestSample;
using internal::GetSamplePosition;
using internal::HoldsOnePerSample;
using internal::IsInsideGrid;
using internal::MeasureRoutePad;
using internal::RouteGround;
using internal::RouteLine;
using internal::RoutePad;
using internal::RoutePath;
using internal::RouteRules;
using internal::RouteSearch;
using internal::RouteSearchStatus;

/// Searches that narrow the smallest grade that admits a route.
constexpr uint32 GRADE_REFINEMENTS = 4;
/// Shares of the bend radius a diagnosis tries.
constexpr StaticArray<float32, 2> BEND_SHARES = {0.5F, 0.25F};
/// Points of a spline are at most this many samples and this share of the bend radius apart.
constexpr float64 STATION_SAMPLES = 2;
constexpr float64 STATION_BEND_SHARE = 0.5;
/// Points of a spline are at least this share of a sample apart, whatever the bend radius.
constexpr float64 STATION_SAMPLE_SHARE = 0.5;
/// Chords per station that measure a spline's length.
constexpr uint32 CHORDS_PER_STATION = 8;
/// Waypoints closer than this to the one before are skipped.
constexpr float64 COINCIDENT_METRES = 1.0e-3;
/// Share by which a route may exceed the straight distance and still count as straight.
constexpr float64 STRAIGHT_TOLERANCE = 1.0e-6;
/// One step of binary32 rounding, for limits that must not round below the value they admit.
constexpr float32 ROUND_UP_SCALE = 1.0F + 0x1p-22F;

constexpr float32 ROAD_WIDTH_METRES = 5;
constexpr float32 ROAD_GRADE = 0.12F;
constexpr float32 ROAD_BEND_METRES = 8;
constexpr float32 ROAD_EARTHWORK_METRES = 1.5F;
constexpr float32 ROAD_SPAN_METRES = 40;
constexpr float32 ROAD_CLIMB_COST = 5;
constexpr float32 ROAD_EARTHWORK_COST = 0.05F;
constexpr float32 ROAD_CROSSING_COST = 40;
constexpr float32 ROAD_CROSSING_METRE_COST = 5;
constexpr float32 ROAD_SWITCHBACK_COST = 20;

constexpr float32 TRAIL_WIDTH_METRES = 1.5F;
constexpr float32 TRAIL_GRADE = 0.25F;
constexpr float32 TRAIL_BEND_METRES = 2;
constexpr float32 TRAIL_EARTHWORK_METRES = 0.75F;
constexpr float32 TRAIL_SPAN_METRES = 12;
constexpr float32 TRAIL_FORD_METRES = 0.5F;
constexpr float32 TRAIL_CLIMB_COST = 3;
constexpr float32 TRAIL_EARTHWORK_COST = 0.1F;
constexpr float32 TRAIL_CROSSING_COST = 10;
constexpr float32 TRAIL_CROSSING_METRE_COST = 2;
constexpr float32 TRAIL_SWITCHBACK_COST = 5;

[[nodiscard]] bool IsInRange(float32 value, float32 minimum, float32 maximum) noexcept
{
    return math::IsFinite(value) == true && value >= minimum && value <= maximum;
}

[[nodiscard]] float32 RoundUp(float64 value) noexcept
{
    float32 rounded = static_cast<float32>(value);
    while (static_cast<float64>(rounded) < value)
    {
        rounded *= ROUND_UP_SCALE;
    }
    return rounded;
}

/// The solved line of one edge before it joins the result, from the node with the lower ID.
struct EdgeLine final
{
    Array<math::Vector2> PointsMetres;
    Array<uint8> Flags;
    Array<TerrainRouteFinding> Violations;
    Array<TerrainRouteFinding> Alternatives;

    void Clear() noexcept
    {
        PointsMetres.Clear();
        Flags.Clear();
        Violations.Clear();
        Alternatives.Clear();
    }

    [[nodiscard]] bool TryAddPoint(math::Vector2 positionMetres, uint8 flags) noexcept
    {
        return PointsMetres.TryAdd(positionMetres) == true && Flags.TryAdd(flags) == true;
    }

    /// Keep the worst segment of every rule.
    [[nodiscard]] bool TryAddViolation(const TerrainRouteFinding& finding) noexcept
    {
        if (finding.Rule == TerrainRouteRule::None)
        {
            return true;
        }
        for (TerrainRouteFinding& known : Violations)
        {
            if (known.Rule == finding.Rule)
            {
                // A tighter bend is the worse one; every other value grows with the problem.
                const bool isWorse = finding.Rule == TerrainRouteRule::BendRadius ? finding.Value < known.Value
                                                                                  : finding.Value > known.Value;
                known = isWorse == true ? finding : known;
                return true;
            }
        }
        return Violations.TryAdd(finding);
    }
};

[[nodiscard]] math::Vector2 EvaluateSpan(const geometry::PathSpanSource& span, float64 parameter) noexcept
{
    const float64 rest = 1 - parameter;
    const float64 bernsteinInner = 3; // ludus-style: magic-number binomial coefficient of a cubic
    const math::Vector3d position =
        (span.Control[0] * (rest * rest * rest)) + (span.Control[1] * (bernsteinInner * rest * rest * parameter)) +
        (span.Control[2] * (bernsteinInner * rest * parameter * parameter)) +
        (span.Control[geometry::SPAN_CONTROL_COUNT - 1] * (parameter * parameter * parameter));
    return {static_cast<float32>(position.X), static_cast<float32>(position.Z)};
}

[[nodiscard]] float64 GetDistance(math::Vector2 a, math::Vector2 b) noexcept
{
    const float64 x = static_cast<float64>(a.X) - static_cast<float64>(b.X);
    const float64 z = static_cast<float64>(a.Y) - static_cast<float64>(b.Y);
    return math::Sqrt((x * x) + (z * z));
}

/// Solves edges one after another. Its search keeps cached costs while the class stays the same.
class EdgeSolver final
{
public:
    EdgeSolver(const TerrainRouteScene& scene, const TerrainRouteNetworkView& network, uint32 maximumStates) noexcept
        : mGround(scene), mNetwork(network), mMaximumStates(maximumStates)
    {
    }

    /// Solve one edge and append it to the result. False when storage runs out.
    [[nodiscard]] bool TrySolve(const TerrainRouteEdge& edge, TerrainRoutes& inoutRoutes) noexcept;

private:
    [[nodiscard]] bool tryPrepare(const RouteRules& rules, bool isRelaxed, uint32 classIndex) noexcept;
    /// Report ends that no route can use.
    [[nodiscard]] bool tryCheckEnds(const RouteRules& rules) noexcept;
    [[nodiscard]] bool
    trySearch(const TerrainRouteEdge& edge, const RouteRules& rules, TerrainRoute& inoutRoute) noexcept;
    [[nodiscard]] bool tryUsePath(const RoutePath& path) noexcept;
    /// Lay the spline through the ends and the edge's waypoints and check it.
    [[nodiscard]] bool
    tryLaySpline(const TerrainRouteEdge& edge, bool isReversed, const RouteRules& rules, EdgeLine& outLine) noexcept;
    [[nodiscard]] bool tryPlaceStations(const TerrainFieldGrid& grid, const TerrainRouteClass& routeClass) noexcept;
    [[nodiscard]] bool tryCheckStations(const RouteRules& rules, EdgeLine& outLine) const noexcept;
    [[nodiscard]] bool tryCheckBends(const TerrainRouteClass& routeClass, EdgeLine& inoutLine) const noexcept;
    /// Find single rule changes that admit a route.
    [[nodiscard]] bool tryDiagnose(const TerrainRouteEdge& edge, TerrainRoute& inoutRoute) noexcept;
    /// Search with relaxed rules. Found routes write the changed rule's value and segment.
    [[nodiscard]] RouteSearchStatus searchRelaxed(const RouteRules& rules,
                                                  TerrainRouteRule rule,
                                                  uint64& inoutStates,
                                                  TerrainRouteFinding& outFinding) noexcept;
    [[nodiscard]] TerrainRouteFinding
    findLargest(const RouteRules& rules, TerrainRouteRule rule, const RoutePath& path) const noexcept;
    void measure(const TerrainRouteClass& routeClass, TerrainRoute& inoutRoute) const noexcept;
    [[nodiscard]] bool tryAppend(const TerrainRouteClass& routeClass,
                                 bool isReversed,
                                 TerrainRoute& inoutRoute,
                                 TerrainRoutes& inoutRoutes) const noexcept;

    RouteGround mGround;
    TerrainRouteNetworkView mNetwork;
    uint32 mMaximumStates = 0;
    RouteSearch mSearch;
    /// Class whose unchanged rules mSearch holds.
    uint32 mPreparedClass = 0;
    bool mIsPrepared = false;
    uint32 mStartSample = 0;
    uint32 mEndSample = 0;
    EdgeLine mLine;
    EdgeLine mStraightLine;
    Array<math::Vector3d> mSplineWaypoints;
    Array<geometry::PathSpanSource> mSpans;
    Array<math::Vector2> mStations;
};

bool EdgeSolver::tryPrepare(const RouteRules& rules, bool isRelaxed, uint32 classIndex) noexcept
{
    if (isRelaxed == false && mIsPrepared == true && mPreparedClass == classIndex)
    {
        return true;
    }
    mIsPrepared = isRelaxed == false;
    mPreparedClass = classIndex;
    return mSearch.TryPrepare(mGround, rules);
}

bool EdgeSolver::tryCheckEnds(const RouteRules& rules) noexcept
{
    const TerrainFieldGrid& grid = mGround.GetGrid();
    const math::Vector2 startMetres = GetSamplePosition(grid, mStartSample);
    const math::Vector2 endMetres = GetSamplePosition(grid, mEndSample);
    if (mStartSample == mEndSample)
    {
        TerrainRouteFinding finding;
        finding.Rule = TerrainRouteRule::SameEnds;
        finding.FromMetres = startMetres;
        finding.ToMetres = endMetres;
        return mLine.TryAddViolation(finding);
    }
    for (const math::Vector2 positionMetres : {startMetres, endMetres})
    {
        TerrainRouteFinding finding;
        finding.FromMetres = positionMetres;
        finding.ToMetres = positionMetres;
        const float64 depth = mGround.GetDepth(positionMetres);
        if (depth > 0)
        {
            finding.Rule = TerrainRouteRule::Water;
            finding.Value = static_cast<float32>(depth);
        }
        else if (mGround.FindArea(positionMetres, positionMetres, rules.Class.WidthMetres * 0.5F, finding.Area) == true)
        {
            finding.Rule = TerrainRouteRule::ProtectedArea;
        }
        if (mLine.TryAddViolation(finding) == false)
        {
            return false;
        }
    }
    return true;
}

bool EdgeSolver::tryUsePath(const RoutePath& path) noexcept
{
    for (usize index = 0; index < path.Samples.GetSize(); ++index)
    {
        if (mLine.TryAddPoint(GetSamplePosition(mGround.GetGrid(), path.Samples[index]), path.Flags[index]) == false)
        {
            return false;
        }
    }
    return true;
}

bool EdgeSolver::trySearch(const TerrainRouteEdge& edge, const RouteRules& rules, TerrainRoute& inoutRoute) noexcept
{
    if (tryPrepare(rules, false, edge.Class) == false)
    {
        return false;
    }
    RoutePath path;
    uint64 states = 0;
    const RouteSearchStatus status = mSearch.Find({&mStartSample, 1}, {&mEndSample, 1}, mMaximumStates, path, states);
    inoutRoute.SearchStates = static_cast<uint32>(states);
    switch (status)
    {
        case RouteSearchStatus::AllocationFailed:
            return false;
        case RouteSearchStatus::Limit:
            inoutRoute.Status = TerrainRouteEdgeStatus::SearchLimit;
            break;
        case RouteSearchStatus::NoRoute:
            inoutRoute.Status = TerrainRouteEdgeStatus::NoRoute;
            if (tryDiagnose(edge, inoutRoute) == false)
            {
                return false;
            }
            break;
        case RouteSearchStatus::Found:
            inoutRoute.Status = TerrainRouteEdgeStatus::Routed;
            if (tryUsePath(path) == false)
            {
                return false;
            }
            break;
    }
    // The straight line explains why a route takes a detour, or what stands in the way of a missing one.
    if (tryLaySpline({}, false, rules, mStraightLine) == false)
    {
        return false;
    }
    if (mStraightLine.Violations.IsEmpty() == false)
    {
        inoutRoute.Direct = mStraightLine.Violations[0];
    }
    return true;
}

bool EdgeSolver::tryPlaceStations(const TerrainFieldGrid& grid, const TerrainRouteClass& routeClass) noexcept
{
    const float64 sampleMetres = static_cast<float64>(math::Min(grid.SpacingXMetres, grid.SpacingZMetres));
    const float64 spacing = math::Clamp(static_cast<float64>(routeClass.MinimumBendRadiusMetres) * STATION_BEND_SHARE,
                                        sampleMetres * STATION_SAMPLE_SHARE,
                                        sampleMetres * STATION_SAMPLES);
    const float32 width = static_cast<float32>(grid.Columns - 1) * grid.SpacingXMetres;
    const float32 depth = static_cast<float32>(grid.Rows - 1) * grid.SpacingZMetres;
    // A spline may swing slightly past the border between waypoints on it.
    const auto evaluate = [width, depth](const geometry::PathSpanSource& span,
                                         float64 parameter) noexcept -> math::Vector2 {
        const math::Vector2 position = EvaluateSpan(span, parameter);
        return {math::Clamp(position.X, 0.0F, width), math::Clamp(position.Y, 0.0F, depth)};
    };
    mStations.Clear();
    if (mStations.TryAdd(evaluate(mSpans[0], 0)) == false)
    {
        return false;
    }
    for (const geometry::PathSpanSource& span : mSpans)
    {
        // Two passes over the same chords: the length first, then a station at every equal share of it.
        const float64 chordMetres = math::Length(span.Control[geometry::SPAN_CONTROL_COUNT - 1] - span.Control[0]);
        const uint32 chords =
            CHORDS_PER_STATION * math::Max(static_cast<uint32>(math::Ceil(chordMetres / spacing)), 1U);
        float64 length = 0;
        math::Vector2 previous = evaluate(span, 0);
        for (uint32 chord = 1; chord <= chords; ++chord)
        {
            const math::Vector2 next = evaluate(span, static_cast<float64>(chord) / static_cast<float64>(chords));
            length += GetDistance(previous, next);
            previous = next;
        }
        const uint32 stations = math::Max(static_cast<uint32>(math::Ceil((length / spacing) - STRAIGHT_TOLERANCE)), 1U);
        const float64 share = length / static_cast<float64>(stations);
        float64 walked = 0;
        uint32 station = 1;
        previous = evaluate(span, 0);
        for (uint32 chord = 1; chord <= chords && station < stations; ++chord)
        {
            const float64 start = static_cast<float64>(chord - 1) / static_cast<float64>(chords);
            const float64 end = static_cast<float64>(chord) / static_cast<float64>(chords);
            const math::Vector2 next = evaluate(span, end);
            const float64 step = GetDistance(previous, next);
            while (station < stations && walked + step >= share * static_cast<float64>(station) && step > 0)
            {
                const float64 part = ((share * static_cast<float64>(station)) - walked) / step;
                if (mStations.TryAdd(evaluate(span, start + ((end - start) * part))) == false)
                {
                    return false;
                }
                ++station;
            }
            walked += step;
            previous = next;
        }
        if (mStations.TryAdd(evaluate(span, 1)) == false)
        {
            return false;
        }
    }
    return true;
}

bool EdgeSolver::tryCheckStations(const RouteRules& rules, EdgeLine& outLine) const noexcept
{
    const TerrainRouteClass& routeClass = rules.Class;
    const usize last = mStations.GetSize() - 1;
    usize previous = 0;
    for (usize index = 1; index <= last; ++index)
    {
        // Points in the water become part of the crossing that starts at the last dry one.
        if (index != last && mGround.IsEndDry(mStations[index], mStations[index - 1], routeClass.WidthMetres) == false)
        {
            continue;
        }
        const RouteLine line = mGround.MeasureLine(mStations[previous], mStations[index], routeClass.WidthMetres);
        const bool isCrossing = line.IsWet == true;
        const TerrainRouteFinding finding =
            isCrossing == true ? CheckRouteCrossing(mGround, rules, line) : CheckRouteLine(mGround, rules, line);
        const bool isProposed = isCrossing == true && routeClass.Crossing != TerrainCrossingPolicy::None;
        if (outLine.TryAddPoint(mStations[previous], isProposed == true ? TERRAIN_ROUTE_POINT_CROSSING : uint8{0}) ==
                false ||
            outLine.TryAddViolation(finding) == false)
        {
            return false;
        }
        previous = index;
    }
    return outLine.TryAddPoint(mStations[last], 0);
}

bool EdgeSolver::tryCheckBends(const TerrainRouteClass& routeClass, EdgeLine& inoutLine) const noexcept
{
    const usize count = inoutLine.PointsMetres.GetSize();
    for (usize index = 1; index + 1 < count; ++index)
    {
        const math::Vector2 before = inoutLine.PointsMetres[index - 1];
        const math::Vector2 corner = inoutLine.PointsMetres[index];
        const math::Vector2 after = inoutLine.PointsMetres[index + 1];
        const float64 firstX = static_cast<float64>(corner.X) - static_cast<float64>(before.X);
        const float64 firstZ = static_cast<float64>(corner.Y) - static_cast<float64>(before.Y);
        const float64 secondX = static_cast<float64>(after.X) - static_cast<float64>(corner.X);
        const float64 secondZ = static_cast<float64>(after.Y) - static_cast<float64>(corner.Y);
        const float64 first = GetDistance(before, corner);
        const float64 second = GetDistance(corner, after);
        const float64 cross = math::Abs((firstX * secondZ) - (firstZ * secondX));
        // tan(turn / 2) = cross / (|a||b| + a.b). Neighbouring bends share a leg, so each gets half of it.
        const float64 along = (first * second) + (firstX * secondX) + (firstZ * secondZ);
        const float64 leg = math::Min(index == 1 ? first : first * 0.5, index + 2 == count ? second : second * 0.5);
        if (cross <= first * second * STRAIGHT_TOLERANCE && along > 0)
        {
            continue;
        }
        const float64 radius = along > 0 ? leg * along / cross : 0;
        if (radius < static_cast<float64>(routeClass.MinimumBendRadiusMetres) * (1 - STRAIGHT_TOLERANCE))
        {
            TerrainRouteFinding finding;
            finding.Rule = TerrainRouteRule::BendRadius;
            finding.Value = static_cast<float32>(radius);
            finding.Limit = routeClass.MinimumBendRadiusMetres;
            finding.FromMetres = before;
            finding.ToMetres = after;
            if (inoutLine.TryAddViolation(finding) == false)
            {
                return false;
            }
        }
    }
    return true;
}

bool EdgeSolver::tryLaySpline(const TerrainRouteEdge& edge,
                              bool isReversed,
                              const RouteRules& rules,
                              EdgeLine& outLine) noexcept
{
    outLine.Clear();
    const TerrainFieldGrid& grid = mGround.GetGrid();
    const math::Vector2 endMetres = GetSamplePosition(grid, mEndSample);
    const auto lift = [](math::Vector2 position) noexcept -> math::Vector3d {
        return {static_cast<float64>(position.X), 0, static_cast<float64>(position.Y)};
    };
    mSplineWaypoints.Clear();
    if (mSplineWaypoints.TryAdd(lift(GetSamplePosition(grid, mStartSample))) == false)
    {
        return false;
    }
    for (uint32 index = 0; index < edge.WaypointCount; ++index)
    {
        const uint32 offset = isReversed == true ? edge.WaypointCount - 1 - index : index;
        const math::Vector3d waypoint = lift(mNetwork.WaypointsMetres[edge.FirstWaypoint + offset]);
        if (math::Distance(waypoint, mSplineWaypoints.GetLast()) > COINCIDENT_METRES &&
            math::Distance(waypoint, lift(endMetres)) > COINCIDENT_METRES && mSplineWaypoints.TryAdd(waypoint) == false)
        {
            return false;
        }
    }
    usize spanCount = 0;
    if (mSplineWaypoints.TryAdd(lift(endMetres)) == false || mSpans.TryResize(mSplineWaypoints.GetSize() - 1) == false)
    {
        return false;
    }
    // Every input is finite and distinct, so only the capacity could fail.
    if (geometry::TryConvertCentripetalCatmullRom(mSplineWaypoints.AsView(),
                                                  false,
                                                  COINCIDENT_METRES * 0.5,
                                                  mSpans.AsView(),
                                                  spanCount) != geometry::GeometryStatus::Success)
    {
        LUDUS_ASSERT(false);
        return false;
    }
    return tryPlaceStations(grid, rules.Class) == true && tryCheckStations(rules, outLine) == true &&
           tryCheckBends(rules.Class, outLine) == true;
}

TerrainRouteFinding
EdgeSolver::findLargest(const RouteRules& rules, TerrainRouteRule rule, const RoutePath& path) const noexcept
{
    const TerrainFieldGrid& grid = mGround.GetGrid();
    TerrainRouteFinding finding;
    finding.Rule = rule;
    float64 largest = -1;
    float64 length = 0;
    for (usize index = 0; index + 1 < path.Samples.GetSize(); ++index)
    {
        const RouteLine line = mGround.MeasureLine(GetSamplePosition(grid, path.Samples[index]),
                                                   GetSamplePosition(grid, path.Samples[index + 1]),
                                                   rules.Class.WidthMetres);
        const bool isCrossing = (path.Flags[index] & TERRAIN_ROUTE_POINT_CROSSING) != 0;
        length += line.LengthMetres;
        float64 value = 0;
        switch (rule)
        {
            case TerrainRouteRule::Grade:
                value = line.Grade;
                break;
            case TerrainRouteRule::Earthwork:
                value = isCrossing == true ? line.GroundAboveMetres : line.MaximumDeviationMetres;
                if ((path.Flags[index] & TERRAIN_ROUTE_POINT_SWITCHBACK) != 0)
                {
                    value =
                        math::Max(value, MeasureRoutePad(mGround, rules, path.Samples[index]).MaximumDeviationMetres);
                }
                break;
            case TerrainRouteRule::Water:
            case TerrainRouteRule::Span:
                value = isCrossing == true ? line.LengthMetres : 0;
                break;
            case TerrainRouteRule::FordDepth:
                value = isCrossing == true ? line.MaximumDepthMetres : 0;
                break;
            case TerrainRouteRule::ProtectedArea: {
                // Only the first area counts: the change is to give that one up.
                uint32 area = 0;
                const bool isInside =
                    mGround.FindArea(line.FromMetres, line.ToMetres, rules.Class.WidthMetres * 0.5F, area);
                finding.Area = isInside == true && largest <= 0 ? area : finding.Area;
                value = isInside == true ? 1 : 0;
                break;
            }
            case TerrainRouteRule::None:
            case TerrainRouteRule::BendRadius:
            case TerrainRouteRule::Clearance:
            case TerrainRouteRule::SameEnds:
                break;
        }
        if (value > largest)
        {
            largest = value;
            finding.FromMetres = line.FromMetres;
            finding.ToMetres = line.ToMetres;
        }
    }
    finding.Value = rule == TerrainRouteRule::ProtectedArea ? 0 : RoundUp(math::Max(largest, 0.0));
    finding.LengthMetres = static_cast<float32>(length);
    return finding;
}

RouteSearchStatus EdgeSolver::searchRelaxed(const RouteRules& rules,
                                            TerrainRouteRule rule,
                                            uint64& inoutStates,
                                            TerrainRouteFinding& outFinding) noexcept
{
    if (tryPrepare(rules, true, 0) == false)
    {
        return RouteSearchStatus::AllocationFailed;
    }
    RoutePath path;
    const RouteSearchStatus status =
        mSearch.Find({&mStartSample, 1}, {&mEndSample, 1}, mMaximumStates, path, inoutStates);
    if (status == RouteSearchStatus::Found)
    {
        outFinding = findLargest(rules, rule, path);
    }
    return status;
}

bool EdgeSolver::tryDiagnose(const TerrainRouteEdge& edge, TerrainRoute& inoutRoute) noexcept
{
    const RouteRules authored{ .Class = mGround.GetScene().Classes[edge.Class], .ShouldIgnoreAreas = false };
    uint64 states = inoutRoute.SearchStates;
    bool hasStorage = true;
    const auto tryRule =
        [this, &states, &hasStorage](const RouteRules& rules, TerrainRouteRule rule, float32 limit) noexcept -> bool {
        TerrainRouteFinding finding;
        const RouteSearchStatus status =
            hasStorage == true ? searchRelaxed(rules, rule, states, finding) : RouteSearchStatus::AllocationFailed;
        if (status == RouteSearchStatus::Found)
        {
            finding.Limit = limit;
            hasStorage = mLine.Alternatives.TryAdd(finding);
            return true;
        }
        hasStorage = status != RouteSearchStatus::AllocationFailed;
        return false;
    };

    RouteRules rules = authored;
    rules.Class.MaximumGrade = MAX_TERRAIN_ROUTE_GRADE;
    if (tryRule(rules, TerrainRouteRule::Grade, authored.Class.MaximumGrade) == true)
    {
        // Narrow the grade: the cheapest route with any grade is rarely the flattest one.
        float32 refused = authored.Class.MaximumGrade;
        for (uint32 refinement = 0; refinement < GRADE_REFINEMENTS && hasStorage == true; ++refinement)
        {
            TerrainRouteFinding& best = mLine.Alternatives.GetLast();
            rules.Class.MaximumGrade = (refused + best.Value) * 0.5F;
            TerrainRouteFinding finding;
            const RouteSearchStatus status = searchRelaxed(rules, TerrainRouteRule::Grade, states, finding);
            hasStorage = status != RouteSearchStatus::AllocationFailed;
            if (status == RouteSearchStatus::Found)
            {
                finding.Limit = best.Limit;
                best = finding;
            }
            else
            {
                refused = rules.Class.MaximumGrade;
            }
        }
    }

    rules = authored;
    rules.Class.MaximumEarthworkMetres = MAX_TERRAIN_ROUTE_METRES;
    static_cast<void>(tryRule(rules, TerrainRouteRule::Earthwork, authored.Class.MaximumEarthworkMetres));

    for (const float32 share : BEND_SHARES)
    {
        rules = authored;
        rules.Class.MinimumBendRadiusMetres *= share;
        if (rules.Class.MinimumBendRadiusMetres > 0 &&
            tryRule(rules, TerrainRouteRule::BendRadius, authored.Class.MinimumBendRadiusMetres) == true)
        {
            TerrainRouteFinding& finding = mLine.Alternatives.GetLast();
            finding.Value = rules.Class.MinimumBendRadiusMetres;
            finding.FromMetres = GetSamplePosition(mGround.GetGrid(), mStartSample);
            finding.ToMetres = GetSamplePosition(mGround.GetGrid(), mEndSample);
            break;
        }
    }

    if (authored.Class.Crossing != TerrainCrossingPolicy::None)
    {
        rules = authored;
        rules.Class.MaximumSpanMetres = MAX_TERRAIN_ROUTE_METRES;
        static_cast<void>(tryRule(rules, TerrainRouteRule::Span, authored.Class.MaximumSpanMetres));
    }
    if (authored.Class.Crossing == TerrainCrossingPolicy::Ford)
    {
        rules = authored;
        rules.Class.MaximumFordDepthMetres = MAX_TERRAIN_ROUTE_METRES;
        static_cast<void>(tryRule(rules, TerrainRouteRule::FordDepth, authored.Class.MaximumFordDepthMetres));
    }
    if (authored.Class.Crossing != TerrainCrossingPolicy::Bridge)
    {
        rules = authored;
        rules.Class.Crossing = TerrainCrossingPolicy::Bridge;
        rules.Class.MaximumSpanMetres = MAX_TERRAIN_ROUTE_METRES;
        static_cast<void>(tryRule(rules, TerrainRouteRule::Water, 0));
    }
    if (mGround.GetScene().ProtectedAreas.GetSize() > 0)
    {
        rules = authored;
        rules.ShouldIgnoreAreas = true;
        static_cast<void>(tryRule(rules, TerrainRouteRule::ProtectedArea, 0));
    }
    constexpr uint64 LARGEST_COUNT = 0xffffffffU;
    inoutRoute.SearchStates = static_cast<uint32>(math::Min(states, LARGEST_COUNT));
    return hasStorage;
}

void EdgeSolver::measure(const TerrainRouteClass& routeClass, TerrainRoute& inoutRoute) const noexcept
{
    const TerrainFieldGrid& grid = mGround.GetGrid();
    const RouteRules rules{ .Class = routeClass, .ShouldIgnoreAreas = false };
    float64 length = 0;
    float64 climb = 0;
    float64 descent = 0;
    float64 grade = 0;
    float64 cut = 0;
    float64 fill = 0;
    float64 crossingCost = 0;
    float64 cost = 0;
    for (usize index = 0; index + 1 < mLine.PointsMetres.GetSize(); ++index)
    {
        const RouteLine line =
            mGround.MeasureLine(mLine.PointsMetres[index], mLine.PointsMetres[index + 1], routeClass.WidthMetres);
        const bool isCrossing = (mLine.Flags[index] & TERRAIN_ROUTE_POINT_CROSSING) != 0;
        const float64 lineCost = ComputeRouteCost(routeClass, line, isCrossing);
        length += line.LengthMetres;
        climb += math::Max(line.RiseMetres, 0.0);
        descent += math::Max(-line.RiseMetres, 0.0);
        grade = math::Max(grade, line.Grade);
        cut += isCrossing == true ? 0 : line.CutCubicMetres;
        fill += isCrossing == true ? 0 : line.FillCubicMetres;
        crossingCost += isCrossing == true ? lineCost : 0;
        cost += lineCost;
        if ((mLine.Flags[index] & TERRAIN_ROUTE_POINT_SWITCHBACK) != 0)
        {
            const RoutePad pad = MeasureRoutePad(mGround, rules, GetNearestSample(grid, mLine.PointsMetres[index]));
            cut += pad.CutCubicMetres;
            fill += pad.FillCubicMetres;
            cost += ComputeRoutePadCost(routeClass, pad);
            ++inoutRoute.SwitchbackCount;
        }
    }
    inoutRoute.LengthMetres = static_cast<float32>(length);
    inoutRoute.ClimbMetres = static_cast<float32>(climb);
    inoutRoute.DescentMetres = static_cast<float32>(descent);
    inoutRoute.MaximumGrade = static_cast<float32>(grade);
    inoutRoute.CutCubicMetres = static_cast<float32>(cut);
    inoutRoute.FillCubicMetres = static_cast<float32>(fill);
    inoutRoute.CrossingCostMetres = static_cast<float32>(crossingCost);
    inoutRoute.CostMetres = static_cast<float32>(cost);
    if (length <= static_cast<float64>(inoutRoute.StraightMetres) * (1 + STRAIGHT_TOLERANCE))
    {
        inoutRoute.Direct = {};
    }
}

bool EdgeSolver::tryAppend(const TerrainRouteClass& routeClass,
                           bool isReversed,
                           TerrainRoute& inoutRoute,
                           TerrainRoutes& inoutRoutes) const noexcept
{
    const usize count = mLine.PointsMetres.GetSize();
    inoutRoute.FirstPoint = static_cast<uint32>(inoutRoutes.PointsMetres.GetSize());
    inoutRoute.PointCount = static_cast<uint32>(count);
    inoutRoute.FirstCrossing = static_cast<uint32>(inoutRoutes.Crossings.GetSize());
    inoutRoute.FirstViolation = static_cast<uint32>(inoutRoutes.Violations.GetSize());
    inoutRoute.ViolationCount = static_cast<uint32>(mLine.Violations.GetSize());
    inoutRoute.FirstAlternative = static_cast<uint32>(inoutRoutes.Alternatives.GetSize());
    inoutRoute.AlternativeCount = static_cast<uint32>(mLine.Alternatives.GetSize());
    for (usize index = 0; index < count; ++index)
    {
        const usize source = isReversed == true ? count - 1 - index : index;
        // A crossing belongs to the segment after its point, which is the one before it in a reversed line.
        const usize segment = isReversed == true ? source - 1 : source;
        const bool isCrossing = index + 1 < count && (mLine.Flags[segment] & TERRAIN_ROUTE_POINT_CROSSING) != 0;
        const uint8 turn = mLine.Flags[source] & TERRAIN_ROUTE_POINT_SWITCHBACK;
        const math::Vector2 positionMetres = mLine.PointsMetres[source];
        const math::Vector3 point{positionMetres.X,
                                  static_cast<float32>(mGround.GetHeight(positionMetres)),
                                  positionMetres.Y};
        const uint8 flags = static_cast<uint8>(turn | (isCrossing == true ? TERRAIN_ROUTE_POINT_CROSSING : 0));
        if (inoutRoutes.PointsMetres.TryAdd(point) == false || inoutRoutes.PointFlags.TryAdd(flags) == false)
        {
            return false;
        }
        if (isCrossing == false)
        {
            continue;
        }
        const RouteLine line =
            mGround.MeasureLine(mLine.PointsMetres[segment], mLine.PointsMetres[segment + 1], routeClass.WidthMetres);
        const TerrainRouteCrossing crossing
        {
            .Edge = inoutRoute.Edge,
            .FirstPoint = inoutRoute.FirstPoint + static_cast<uint32>(index),
            .Kind = routeClass.Crossing,
            .SpanMetres = static_cast<float32>(line.LengthMetres),
            .MaximumDepthMetres = static_cast<float32>(line.MaximumDepthMetres),
        };
        if (inoutRoutes.Crossings.TryAdd(crossing) == false)
        {
            return false;
        }
        ++inoutRoute.CrossingCount;
    }
    if (isReversed == true)
    {
        const float32 climb = inoutRoute.ClimbMetres;
        inoutRoute.ClimbMetres = inoutRoute.DescentMetres;
        inoutRoute.DescentMetres = climb;
    }
    for (const TerrainRouteFinding& violation : mLine.Violations)
    {
        if (inoutRoutes.Violations.TryAdd(violation) == false)
        {
            return false;
        }
    }
    for (const TerrainRouteFinding& alternative : mLine.Alternatives)
    {
        if (inoutRoutes.Alternatives.TryAdd(alternative) == false)
        {
            return false;
        }
    }
    return inoutRoutes.Routes.TryAdd(inoutRoute);
}

bool EdgeSolver::TrySolve(const TerrainRouteEdge& edge, TerrainRoutes& inoutRoutes) noexcept
{
    const TerrainFieldGrid& grid = mGround.GetGrid();
    const bool isReversed = edge.FromNode > edge.ToNode;
    const uint32 startNode = math::Min(edge.FromNode, edge.ToNode);
    const uint32 endNode = math::Max(edge.FromNode, edge.ToNode);
    mStartSample = GetNearestSample(grid, mNetwork.Nodes[FindRouteNode(mNetwork.Nodes, startNode)].PositionMetres);
    mEndSample = GetNearestSample(grid, mNetwork.Nodes[FindRouteNode(mNetwork.Nodes, endNode)].PositionMetres);
    const RouteRules rules{ .Class = mGround.GetScene().Classes[edge.Class], .ShouldIgnoreAreas = false };
    TerrainRoute route;
    route.Edge = edge.Id;
    route.StraightMetres =
        static_cast<float32>(GetDistance(GetSamplePosition(grid, mStartSample), GetSamplePosition(grid, mEndSample)));
    mLine.Clear();
    if (tryCheckEnds(rules) == false)
    {
        return false;
    }
    if (mLine.Violations.IsEmpty() == false)
    {
        route.Status = TerrainRouteEdgeStatus::EndBlocked;
    }
    else if (edge.WaypointCount > 0)
    {
        if (tryLaySpline(edge, isReversed, rules, mLine) == false)
        {
            return false;
        }
        route.Status =
            mLine.Violations.IsEmpty() == true ? TerrainRouteEdgeStatus::Routed : TerrainRouteEdgeStatus::Rejected;
    }
    else if (trySearch(edge, rules, route) == false)
    {
        return false;
    }
    if (mLine.PointsMetres.IsEmpty() == false)
    {
        measure(rules.Class, route);
    }
    return tryAppend(rules.Class, isReversed, route, inoutRoutes);
}

/// Groups of nodes joined by routed edges.
[[nodiscard]] uint32
CountComponents(const TerrainRouteNetworkView& network, const TerrainRoutes& routes, bool canUseCrossings) noexcept
{
    StaticArray<usize, MAX_TERRAIN_ROUTE_NODES> parents{};
    for (usize node = 0; node < network.Nodes.GetSize(); ++node)
    {
        parents[node] = node;
    }
    const auto findRoot = [&parents](usize node) noexcept -> usize {
        while (parents[node] != node)
        {
            node = parents[node];
        }
        return node;
    };
    uint32 components = static_cast<uint32>(network.Nodes.GetSize());
    for (const TerrainRouteEdge& edge : network.Edges)
    {
        for (const TerrainRoute& route : routes.Routes)
        {
            if (route.Edge != edge.Id || route.Status != TerrainRouteEdgeStatus::Routed ||
                (canUseCrossings == false && route.CrossingCount > 0))
            {
                continue;
            }
            const usize first = findRoot(FindRouteNode(network.Nodes, edge.FromNode));
            const usize second = findRoot(FindRouteNode(network.Nodes, edge.ToNode));
            if (first != second)
            {
                parents[second] = first;
                --components;
            }
        }
    }
    return components;
}

[[nodiscard]] bool AreNodesValid(const TerrainRouteScene& scene, BorrowedView<const TerrainRouteNode> nodes) noexcept
{
    for (usize index = 0; index < nodes.GetSize(); ++index)
    {
        const TerrainRouteNode& node = nodes[index];
        if (node.Id == TERRAIN_ROUTE_NONE || node.Kind > TerrainRouteNodeKind::Junction ||
            IsInsideGrid(scene.Grid, node.PositionMetres) == false || FindRouteNode(nodes, node.Id) != index)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool AreEdgesValid(const TerrainRouteScene& scene, const TerrainRouteNetworkView& network) noexcept
{
    const usize nodeCount = network.Nodes.GetSize();
    const usize waypointCount = network.WaypointsMetres.GetSize();
    for (usize index = 0; index < network.Edges.GetSize(); ++index)
    {
        const TerrainRouteEdge& edge = network.Edges[index];
        if (edge.Id == TERRAIN_ROUTE_NONE || edge.FromNode == edge.ToNode ||
            FindRouteNode(network.Nodes, edge.Id) != nodeCount ||
            FindRouteNode(network.Nodes, edge.FromNode) == nodeCount ||
            FindRouteNode(network.Nodes, edge.ToNode) == nodeCount || edge.Class >= scene.Classes.GetSize() ||
            edge.FirstWaypoint > waypointCount || edge.WaypointCount > waypointCount - edge.FirstWaypoint)
        {
            return false;
        }
        for (usize other = 0; other < index; ++other)
        {
            if (network.Edges[other].Id == edge.Id)
            {
                return false;
            }
        }
    }
    for (const math::Vector2 waypoint : network.WaypointsMetres)
    {
        if (IsInsideGrid(scene.Grid, waypoint) == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace

namespace internal
{
usize FindRouteNode(BorrowedView<const TerrainRouteNode> nodes, uint32 id) noexcept
{
    for (usize index = 0; index < nodes.GetSize(); ++index)
    {
        if (nodes[index].Id == id)
        {
            return index;
        }
    }
    return nodes.GetSize();
}

TerrainRouteStatus ValidateRouteInputs(const TerrainRouteScene& scene,
                                       const TerrainRouteNetworkView& network,
                                       uint32 maximumSearchStates) noexcept
{
    if (IsTerrainFieldGridValid(scene.Grid) == false || GetTerrainSampleCount(scene.Grid) > MAX_TERRAIN_ROUTE_SAMPLES)
    {
        return TerrainRouteStatus::InvalidGrid;
    }
    const usize samples = GetTerrainSampleCount(scene.Grid);
    if (HoldsOnePerSample(scene.ElevationMetres, samples) == false || scene.WaterSurfaceMetres.IsValid() == false ||
        (scene.WaterSurfaceMetres.GetSize() != 0 && scene.WaterSurfaceMetres.GetSize() != samples) ||
        scene.Classes.IsValid() == false || scene.ProtectedAreas.IsValid() == false ||
        network.Nodes.IsValid() == false || network.Edges.IsValid() == false ||
        network.WaypointsMetres.IsValid() == false)
    {
        return TerrainRouteStatus::InvalidStorage;
    }
    if (network.Nodes.GetSize() > MAX_TERRAIN_ROUTE_NODES || network.Edges.GetSize() > MAX_TERRAIN_ROUTE_EDGES ||
        network.WaypointsMetres.GetSize() > MAX_TERRAIN_ROUTE_WAYPOINTS)
    {
        return TerrainRouteStatus::CapacityExceeded;
    }
    if (maximumSearchStates == 0 || scene.Classes.GetSize() == 0 ||
        scene.Classes.GetSize() > MAX_TERRAIN_ROUTE_CLASSES ||
        scene.ProtectedAreas.GetSize() > MAX_TERRAIN_PROTECTED_AREAS)
    {
        return TerrainRouteStatus::InvalidArgument;
    }
    for (const TerrainRouteClass& routeClass : scene.Classes)
    {
        if (IsTerrainRouteClassValid(routeClass) == false)
        {
            return TerrainRouteStatus::InvalidArgument;
        }
    }
    for (const TerrainProtectedArea& area : scene.ProtectedAreas)
    {
        if (math::IsFinite(area.CentreMetres) == false || area.RadiusMetres <= 0 ||
            IsInRange(area.RadiusMetres, 0, MAX_TERRAIN_ROUTE_METRES) == false)
        {
            return TerrainRouteStatus::InvalidArgument;
        }
    }
    if (AreNodesValid(scene, network.Nodes) == false || AreEdgesValid(scene, network) == false)
    {
        return TerrainRouteStatus::InvalidArgument;
    }
    return AreElevationsFinite(scene.ElevationMetres) == true && AreElevationsFinite(scene.WaterSurfaceMetres) == true
               ? TerrainRouteStatus::Success
               : TerrainRouteStatus::NonFiniteInput;
}
} // namespace internal

TerrainRouteClass MakeTerrainRoadClass() noexcept
{
    return
    {
        .WidthMetres = ROAD_WIDTH_METRES,
        .MaximumGrade = ROAD_GRADE,
        .MinimumBendRadiusMetres = ROAD_BEND_METRES,
        .MaximumEarthworkMetres = ROAD_EARTHWORK_METRES,
        .Crossing = TerrainCrossingPolicy::Bridge,
        .MaximumSpanMetres = ROAD_SPAN_METRES,
        .MaximumFordDepthMetres = 0,
        .ClimbCost = ROAD_CLIMB_COST,
        .EarthworkCost = ROAD_EARTHWORK_COST,
        .CrossingCost = ROAD_CROSSING_COST,
        .CrossingCostPerMetre = ROAD_CROSSING_METRE_COST,
        .SwitchbackCost = ROAD_SWITCHBACK_COST,
    };
}

TerrainRouteClass MakeTerrainTrailClass() noexcept
{
    return
    {
        .WidthMetres = TRAIL_WIDTH_METRES,
        .MaximumGrade = TRAIL_GRADE,
        .MinimumBendRadiusMetres = TRAIL_BEND_METRES,
        .MaximumEarthworkMetres = TRAIL_EARTHWORK_METRES,
        .Crossing = TerrainCrossingPolicy::Ford,
        .MaximumSpanMetres = TRAIL_SPAN_METRES,
        .MaximumFordDepthMetres = TRAIL_FORD_METRES,
        .ClimbCost = TRAIL_CLIMB_COST,
        .EarthworkCost = TRAIL_EARTHWORK_COST,
        .CrossingCost = TRAIL_CROSSING_COST,
        .CrossingCostPerMetre = TRAIL_CROSSING_METRE_COST,
        .SwitchbackCost = TRAIL_SWITCHBACK_COST,
    };
}

bool IsTerrainRouteClassValid(const TerrainRouteClass& routeClass) noexcept
{
    return routeClass.WidthMetres > 0 && routeClass.MaximumGrade > 0 &&
           IsInRange(routeClass.WidthMetres, 0, MAX_TERRAIN_ROUTE_METRES) == true &&
           IsInRange(routeClass.MaximumGrade, 0, MAX_TERRAIN_ROUTE_GRADE) == true &&
           IsInRange(routeClass.MinimumBendRadiusMetres, 0, MAX_TERRAIN_ROUTE_METRES) == true &&
           IsInRange(routeClass.MaximumEarthworkMetres, 0, MAX_TERRAIN_ROUTE_METRES) == true &&
           routeClass.Crossing <= TerrainCrossingPolicy::Bridge &&
           IsInRange(routeClass.MaximumSpanMetres, 0, MAX_TERRAIN_ROUTE_METRES) == true &&
           IsInRange(routeClass.MaximumFordDepthMetres, 0, MAX_TERRAIN_ROUTE_METRES) == true &&
           IsInRange(routeClass.ClimbCost, 0, MAX_TERRAIN_ROUTE_COST) == true &&
           IsInRange(routeClass.EarthworkCost, 0, MAX_TERRAIN_ROUTE_COST) == true &&
           IsInRange(routeClass.CrossingCost, 0, MAX_TERRAIN_ROUTE_COST) == true &&
           IsInRange(routeClass.CrossingCostPerMetre, 1, MAX_TERRAIN_ROUTE_COST) == true &&
           IsInRange(routeClass.SwitchbackCost, 0, MAX_TERRAIN_ROUTE_COST) == true;
}

uint32 FindNearestTerrainSample(const TerrainFieldGrid& grid, math::Vector2 positionMetres) noexcept
{
    return GetNearestSample(grid, positionMetres);
}

TerrainRouteStatus TryRouteTerrainNetwork(const TerrainRouteScene& scene,
                                          const TerrainRouteNetworkView& network,
                                          uint32 maximumSearchStates,
                                          TerrainRoutes& outRoutes) noexcept
{
    const TerrainRouteStatus status = internal::ValidateRouteInputs(scene, network, maximumSearchStates);
    if (status != TerrainRouteStatus::Success)
    {
        return status;
    }
    Array<TerrainRouteEdge> edges;
    for (const TerrainRouteEdge& edge : network.Edges)
    {
        if (edges.TryAdd(edge) == false)
        {
            return TerrainRouteStatus::AllocationFailed;
        }
    }
    foundation::Sort(edges.GetData(),
                     edges.GetSize(),
                     [](const TerrainRouteEdge& a, const TerrainRouteEdge& b) noexcept -> bool { return a.Id < b.Id; });
    TerrainRoutes routes;
    EdgeSolver solver(scene, network, maximumSearchStates);
    for (const TerrainRouteEdge& edge : edges)
    {
        if (solver.TrySolve(edge, routes) == false)
        {
            return TerrainRouteStatus::AllocationFailed;
        }
        const TerrainRoute& route = routes.Routes.GetLast();
        routes.Summary.UnresolvedEdges += route.Status == TerrainRouteEdgeStatus::Routed ? 0 : 1;
        routes.Summary.SearchStates += route.SearchStates;
    }
    routes.Summary.Components = CountComponents(network, routes, true);
    routes.Summary.ComponentsWithoutCrossings = CountComponents(network, routes, false);
    outRoutes = Move(routes);
    return TerrainRouteStatus::Success;
}
} // namespace ludus::content::terrain
