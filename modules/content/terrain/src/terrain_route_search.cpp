// Line evaluation and least-cost search of routes; see terrain_routes.h for the rules and attribution.

#include "internal/terrain_route_search.h"

#include "internal/terrain_grid.h"

#include <ludus/content/terrain/terrain_routes.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain::internal
{
namespace
{
namespace math = foundation::math;
using foundation::BorrowedView;
using foundation::core::int64;

/// Water this shallow is dry ground, so rounding at a shore starts no crossing.
constexpr float64 WET_DEPTH_METRES = 0.01;
/// tan(22.5 degrees), half of the largest bend: an arc of radius R needs R tan(turn / 2) on both legs.
constexpr float64 BEND_TANGENT = 0.41421356237309503;
/// Cosine of the largest bend, 45 degrees, less a margin so that exact 45 degree turns pass on every spacing.
constexpr float64 BEND_COSINE = 0.70710678118654757 - 1.0e-9;
/// Cosine of the largest switchback, 160 degrees; a sharper one would run back along its own leg.
constexpr float64 SWITCHBACK_COSINE = -0.93969262078590843;
/// Share of a step by which a leg may miss its shortest length, for rounding.
constexpr float64 STEP_TOLERANCE = 1.0e-6;
/// Steps after which a crossing of unlimited span is given up.
constexpr uint32 MAX_CROSSING_STEPS = 256;
/// Element::Steps before the element was computed, and of an element that breaks a rule.
constexpr uint32 UNKNOWN_STEPS = 0;
constexpr uint32 BLOCKED_STEPS = 0xffffffffU;
constexpr float64 UNKNOWN_COST = -1;
constexpr float64 BLOCKED_COST = -2;
constexpr float64 UNREACHED_COST = 0x1.fffffffffffffp1023; // ludus-style: magic-number IEEE binary64 maximum
/// Marks a parent as a source sample instead of a state.
constexpr uint32 SOURCE_PARENT = 0x80000000U;
/// Straight-line estimates shrink by this share so that rounding never makes one exceed the true cost.
constexpr float64 ESTIMATE_SCALE = 1 - 1.0e-9;
constexpr uint32 LATERAL_SAMPLES = 3;

[[nodiscard]] float64 GetDistance(math::Vector2 a, math::Vector2 b) noexcept
{
    const float64 x = static_cast<float64>(a.X) - static_cast<float64>(b.X);
    const float64 z = static_cast<float64>(a.Y) - static_cast<float64>(b.Y);
    return math::Sqrt((x * x) + (z * z));
}

[[nodiscard]] uint32 ComputeGreatestCommonDivisor(uint32 a, uint32 b) noexcept
{
    while (b != 0)
    {
        const uint32 remainder = a % b;
        a = b;
        b = remainder;
    }
    return a;
}

[[nodiscard]] uint32 GetMagnitude(int32 value) noexcept
{
    return static_cast<uint32>(value < 0 ? -value : value);
}

[[nodiscard]] TerrainRouteFinding
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the measured value, then its limit.
MakeFinding(TerrainRouteRule rule, const RouteLine& line, float64 value, float32 limit) noexcept
{
    TerrainRouteFinding finding;
    finding.Rule = rule;
    finding.Value = static_cast<float32>(value);
    finding.Limit = limit;
    finding.FromMetres = line.FromMetres;
    finding.ToMetres = line.ToMetres;
    return finding;
}

/// Positions across the width at one point of a line: one side, the centre and the other side.
[[nodiscard]] foundation::StaticArray<math::Vector2, LATERAL_SAMPLES>
GetCrossSection(math::Vector2 centreMetres, math::Vector2 fromMetres, math::Vector2 toMetres, float32 widthMetres)
{
    const float64 length = GetDistance(fromMetres, toMetres);
    const float64 scale = length > 0 ? 0.5 * static_cast<float64>(widthMetres) / length : 0;
    const float32 sideX =
        static_cast<float32>(-(static_cast<float64>(toMetres.Y) - static_cast<float64>(fromMetres.Y)) * scale);
    const float32 sideZ =
        static_cast<float32>((static_cast<float64>(toMetres.X) - static_cast<float64>(fromMetres.X)) * scale);
    return {math::Vector2{centreMetres.X - sideX, centreMetres.Y - sideZ},
            centreMetres,
            math::Vector2{centreMetres.X + sideX, centreMetres.Y + sideZ}};
}
} // namespace

RouteGround::RouteGround(const TerrainRouteScene& scene) noexcept : mScene(scene) {}

float64 RouteGround::interpolate(BorrowedView<const float32> values, math::Vector2 positionMetres) const noexcept
{
    const TerrainFieldGrid& grid = mScene.Grid;
    const float64 column =
        math::Clamp(static_cast<float64>(positionMetres.X) / static_cast<float64>(grid.SpacingXMetres),
                    0.0,
                    static_cast<float64>(grid.Columns - 1));
    const float64 row = math::Clamp(static_cast<float64>(positionMetres.Y) / static_cast<float64>(grid.SpacingZMetres),
                                    0.0,
                                    static_cast<float64>(grid.Rows - 1));
    const uint32 x = math::Min(static_cast<uint32>(column), grid.Columns - 2);
    const uint32 z = math::Min(static_cast<uint32>(row), grid.Rows - 2);
    const float64 u = column - static_cast<float64>(x);
    const float64 v = row - static_cast<float64>(z);
    const usize corner = (static_cast<usize>(z) * grid.Columns) + x;
    const float64 right = static_cast<float64>(values[corner + 1]);
    const float64 below = static_cast<float64>(values[corner + grid.Columns]);
    if (u + v <= 1)
    {
        const float64 first = static_cast<float64>(values[corner]);
        return first + ((right - first) * u) + ((below - first) * v);
    }
    const float64 last = static_cast<float64>(values[corner + grid.Columns + 1]);
    return last + ((below - last) * (1 - u)) + ((right - last) * (1 - v));
}

float64 RouteGround::GetHeight(math::Vector2 positionMetres) const noexcept
{
    return interpolate(mScene.ElevationMetres, positionMetres);
}

float64 RouteGround::GetDepth(math::Vector2 positionMetres) const noexcept
{
    if (mScene.WaterSurfaceMetres.GetSize() == 0)
    {
        return 0;
    }
    const float64 depth = interpolate(mScene.WaterSurfaceMetres, positionMetres) - GetHeight(positionMetres);
    return depth > WET_DEPTH_METRES ? depth : 0;
}

bool RouteGround::IsEndDry(math::Vector2 endMetres, math::Vector2 otherMetres, float32 widthMetres) const noexcept
{
    const foundation::StaticArray<math::Vector2, LATERAL_SAMPLES> section =
        GetCrossSection(endMetres, otherMetres, endMetres, widthMetres);
    for (const math::Vector2 positionMetres : section)
    {
        if (GetDepth(positionMetres) > 0)
        {
            return false;
        }
    }
    return true;
}

RouteLine RouteGround::MeasureLine(math::Vector2 fromMetres, math::Vector2 toMetres, float32 widthMetres) const noexcept
{
    RouteLine line;
    line.FromMetres = fromMetres;
    line.ToMetres = toMetres;
    line.LengthMetres = GetDistance(fromMetres, toMetres);
    const float64 start = GetHeight(fromMetres);
    line.RiseMetres = GetHeight(toMetres) - start;
    line.Grade = line.LengthMetres > 0 ? math::Abs(line.RiseMetres) / line.LengthMetres : 0;
    const float64 spacing = static_cast<float64>(math::Min(mScene.Grid.SpacingXMetres, mScene.Grid.SpacingZMetres));
    const uint32 intervals = math::Max(static_cast<uint32>(math::Ceil(line.LengthMetres / spacing)), 1U);
    const float64 width = static_cast<float64>(widthMetres);
    // Trapezoid weights: the width between the three positions, and the stations along the line.
    const foundation::StaticArray<float64, LATERAL_SAMPLES> lateralMetres = {width * 0.5 * 0.5,
                                                                             width * 0.5,
                                                                             width * 0.5 * 0.5};
    const float64 stationMetres = line.LengthMetres / static_cast<float64>(intervals);
    for (uint32 station = 0; station <= intervals; ++station)
    {
        const float32 along = static_cast<float32>(static_cast<float64>(station) / static_cast<float64>(intervals));
        const math::Vector2 centreMetres = fromMetres + ((toMetres - fromMetres) * along);
        const float64 design = start + (line.RiseMetres * static_cast<float64>(along));
        const float64 spanMetres = station == 0 || station == intervals ? stationMetres * 0.5 : stationMetres;
        const foundation::StaticArray<math::Vector2, LATERAL_SAMPLES> section =
            GetCrossSection(centreMetres, fromMetres, toMetres, widthMetres);
        for (uint32 lateral = 0; lateral < LATERAL_SAMPLES; ++lateral)
        {
            const float64 above = GetHeight(section[lateral]) - design;
            const float64 volume = math::Abs(above) * lateralMetres[lateral] * spanMetres;
            line.CutCubicMetres += above > 0 ? volume : 0;
            line.FillCubicMetres += above < 0 ? volume : 0;
            line.MaximumDeviationMetres = math::Max(line.MaximumDeviationMetres, math::Abs(above));
            line.GroundAboveMetres = math::Max(line.GroundAboveMetres, above);
            const float64 depth = GetDepth(section[lateral]);
            if (depth > 0)
            {
                line.IsWet = true;
                line.MaximumDepthMetres = math::Max(line.MaximumDepthMetres, depth);
                line.WaterAboveMetres = math::Max(line.WaterAboveMetres, above + depth);
            }
        }
    }
    return line;
}

bool RouteGround::FindArea(math::Vector2 fromMetres,
                           math::Vector2 toMetres,
                           float32 reachMetres,
                           uint32& outArea) const noexcept
{
    const float64 directionX = static_cast<float64>(toMetres.X) - static_cast<float64>(fromMetres.X);
    const float64 directionZ = static_cast<float64>(toMetres.Y) - static_cast<float64>(fromMetres.Y);
    const float64 lengthSquared = (directionX * directionX) + (directionZ * directionZ);
    for (usize index = 0; index < mScene.ProtectedAreas.GetSize(); ++index)
    {
        const TerrainProtectedArea& area = mScene.ProtectedAreas[index];
        const float64 offsetX = static_cast<float64>(area.CentreMetres.X) - static_cast<float64>(fromMetres.X);
        const float64 offsetZ = static_cast<float64>(area.CentreMetres.Y) - static_cast<float64>(fromMetres.Y);
        const float64 along =
            lengthSquared > 0 ? math::Clamp(((offsetX * directionX) + (offsetZ * directionZ)) / lengthSquared, 0.0, 1.0)
                              : 0;
        const float64 x = offsetX - (directionX * along);
        const float64 z = offsetZ - (directionZ * along);
        const float64 reach = static_cast<float64>(area.RadiusMetres) + static_cast<float64>(reachMetres);
        if ((x * x) + (z * z) < reach * reach)
        {
            outArea = static_cast<uint32>(index);
            return true;
        }
    }
    return false;
}

TerrainRouteFinding CheckRouteLine(const RouteGround& ground, const RouteRules& rules, const RouteLine& line) noexcept
{
    uint32 area = 0;
    if (rules.ShouldIgnoreAreas == false &&
        ground.FindArea(line.FromMetres, line.ToMetres, rules.Class.WidthMetres * 0.5F, area) == true)
    {
        TerrainRouteFinding finding = MakeFinding(TerrainRouteRule::ProtectedArea, line, 0, 0);
        finding.Area = area;
        return finding;
    }
    if (line.IsWet == true)
    {
        return MakeFinding(TerrainRouteRule::Water, line, line.LengthMetres, 0);
    }
    if (line.Grade > static_cast<float64>(rules.Class.MaximumGrade))
    {
        return MakeFinding(TerrainRouteRule::Grade, line, line.Grade, rules.Class.MaximumGrade);
    }
    if (line.MaximumDeviationMetres > static_cast<float64>(rules.Class.MaximumEarthworkMetres))
    {
        return MakeFinding(TerrainRouteRule::Earthwork,
                           line,
                           line.MaximumDeviationMetres,
                           rules.Class.MaximumEarthworkMetres);
    }
    return {};
}

TerrainRouteFinding
CheckRouteCrossing(const RouteGround& ground, const RouteRules& rules, const RouteLine& line) noexcept
{
    const TerrainRouteClass& routeClass = rules.Class;
    if (routeClass.Crossing == TerrainCrossingPolicy::None)
    {
        return MakeFinding(TerrainRouteRule::Water, line, line.LengthMetres, 0);
    }
    uint32 area = 0;
    if (rules.ShouldIgnoreAreas == false &&
        ground.FindArea(line.FromMetres, line.ToMetres, routeClass.WidthMetres * 0.5F, area) == true)
    {
        TerrainRouteFinding finding = MakeFinding(TerrainRouteRule::ProtectedArea, line, 0, 0);
        finding.Area = area;
        return finding;
    }
    if (line.LengthMetres > static_cast<float64>(routeClass.MaximumSpanMetres))
    {
        return MakeFinding(TerrainRouteRule::Span, line, line.LengthMetres, routeClass.MaximumSpanMetres);
    }
    if (line.Grade > static_cast<float64>(routeClass.MaximumGrade))
    {
        return MakeFinding(TerrainRouteRule::Grade, line, line.Grade, routeClass.MaximumGrade);
    }
    if (routeClass.Crossing == TerrainCrossingPolicy::Ford)
    {
        return line.MaximumDepthMetres > static_cast<float64>(routeClass.MaximumFordDepthMetres)
                   ? MakeFinding(TerrainRouteRule::FordDepth,
                                 line,
                                 line.MaximumDepthMetres,
                                 routeClass.MaximumFordDepthMetres)
                   : TerrainRouteFinding{};
    }
    if (line.WaterAboveMetres > 0)
    {
        return MakeFinding(TerrainRouteRule::Clearance, line, line.WaterAboveMetres, 0);
    }
    if (line.GroundAboveMetres > static_cast<float64>(routeClass.MaximumEarthworkMetres))
    {
        return MakeFinding(TerrainRouteRule::Clearance,
                           line,
                           line.GroundAboveMetres,
                           routeClass.MaximumEarthworkMetres);
    }
    return {};
}

float64 ComputeRouteCost(const TerrainRouteClass& routeClass, const RouteLine& line, bool isCrossing) noexcept
{
    const float64 climb = static_cast<float64>(routeClass.ClimbCost) * math::Abs(line.RiseMetres);
    if (isCrossing == true)
    {
        return climb + static_cast<float64>(routeClass.CrossingCost) +
               (static_cast<float64>(routeClass.CrossingCostPerMetre) * line.LengthMetres);
    }
    return line.LengthMetres + climb +
           (static_cast<float64>(routeClass.EarthworkCost) * (line.CutCubicMetres + line.FillCubicMetres));
}

RoutePad MeasureRoutePad(const RouteGround& ground, const RouteRules& rules, uint32 sample) noexcept
{
    const TerrainFieldGrid& grid = ground.GetGrid();
    const math::Vector2 centreMetres = GetSamplePosition(grid, sample);
    const float32 radius = rules.Class.MinimumBendRadiusMetres + (rules.Class.WidthMetres * 0.5F);
    RoutePad pad;
    const math::Vector2 reachMetres{radius, radius};
    uint32 area = 0;
    if (IsInsideGrid(grid, centreMetres - reachMetres) == false ||
        IsInsideGrid(grid, centreMetres + reachMetres) == false ||
        (rules.ShouldIgnoreAreas == false && ground.FindArea(centreMetres, centreMetres, radius, area) == true))
    {
        return pad;
    }
    const float64 height = ground.GetHeight(centreMetres);
    const float64 areaSquareMetres = static_cast<float64>(GetTerrainSampleAreaSquareMetres(grid));
    const uint32 reachX =
        static_cast<uint32>(math::Floor(static_cast<float64>(radius) / static_cast<float64>(grid.SpacingXMetres)));
    const uint32 reachZ =
        static_cast<uint32>(math::Floor(static_cast<float64>(radius) / static_cast<float64>(grid.SpacingZMetres)));
    const uint32 column = sample % grid.Columns;
    const uint32 row = sample / grid.Columns;
    for (uint32 z = row - math::Min(row, reachZ); z <= math::Min(row + reachZ, grid.Rows - 1); ++z)
    {
        for (uint32 x = column - math::Min(column, reachX); x <= math::Min(column + reachX, grid.Columns - 1); ++x)
        {
            const math::Vector2 positionMetres = GetSamplePosition(grid, (z * grid.Columns) + x);
            if (GetDistance(positionMetres, centreMetres) > static_cast<float64>(radius))
            {
                continue;
            }
            const float64 above = ground.GetHeight(positionMetres) - height;
            if (math::Abs(above) > static_cast<float64>(rules.Class.MaximumEarthworkMetres) ||
                ground.GetDepth(positionMetres) > 0)
            {
                return pad;
            }
            pad.MaximumDeviationMetres = math::Max(pad.MaximumDeviationMetres, math::Abs(above));
            pad.CutCubicMetres += above > 0 ? above * areaSquareMetres : 0;
            pad.FillCubicMetres += above < 0 ? -above * areaSquareMetres : 0;
        }
    }
    pad.IsAdmitted = true;
    return pad;
}

float64 ComputeRoutePadCost(const TerrainRouteClass& routeClass, const RoutePad& pad) noexcept
{
    return static_cast<float64>(routeClass.SwitchbackCost) +
           (static_cast<float64>(routeClass.EarthworkCost) * (pad.CutCubicMetres + pad.FillCubicMetres));
}

bool RouteSearch::TryPrepare(const RouteGround& ground, const RouteRules& rules) noexcept
{
    mGroundOrNull = &ground;
    mRules = rules;
    mSampleCount = static_cast<uint32>(GetTerrainSampleCount(ground.GetGrid()));
    mFirstTargetState = mSampleCount * ROUTE_HEADINGS;
    makeHeadings();
    mElements.Clear();
    mPadCosts.Clear();
    return mElements.TryResize(mFirstTargetState) == true && mPadCosts.TryResize(mSampleCount, UNKNOWN_COST) == true;
}

void RouteSearch::makeHeadings() noexcept
{
    const TerrainFieldGrid& grid = mGroundOrNull->GetGrid();
    const float64 legMetres = 2 * static_cast<float64>(mRules.Class.MinimumBendRadiusMetres) * BEND_TANGENT;
    const auto countSteps = [](float64 metres, float64 stepMetres) noexcept -> uint32 {
        return math::Max(static_cast<uint32>(math::Ceil((metres / stepMetres) - STEP_TOLERANCE)), 1U);
    };
    uint32 count = 0;
    for (int32 z = -ROUTE_MASK_REACH; z <= ROUTE_MASK_REACH; ++z)
    {
        for (int32 x = -ROUTE_MASK_REACH; x <= ROUTE_MASK_REACH; ++x)
        {
            if (ComputeGreatestCommonDivisor(GetMagnitude(x), GetMagnitude(z)) != 1)
            {
                continue;
            }
            const float64 stepX = static_cast<float64>(x) * static_cast<float64>(grid.SpacingXMetres);
            const float64 stepZ = static_cast<float64>(z) * static_cast<float64>(grid.SpacingZMetres);
            Heading& heading = mHeadings[count];
            heading.X = x;
            heading.Z = z;
            heading.LengthMetres = math::Sqrt((stepX * stepX) + (stepZ * stepZ));
            heading.TurnSteps = countSteps(legMetres, heading.LengthMetres);
            heading.EndSteps = countSteps(legMetres * 0.5, heading.LengthMetres);
            ++count;
        }
    }
    LUDUS_ASSERT(count == ROUTE_HEADINGS);
    for (uint32 from = 0; from < ROUTE_HEADINGS; ++from)
    {
        for (uint32 to = 0; to < ROUTE_HEADINGS; ++to)
        {
            const Heading& first = mHeadings[from];
            const Heading& second = mHeadings[to];
            const float64 spacingX = static_cast<float64>(grid.SpacingXMetres);
            const float64 spacingZ = static_cast<float64>(grid.SpacingZMetres);
            const float64 cosine = ((static_cast<float64>(first.X * second.X) * spacingX * spacingX) +
                                    (static_cast<float64>(first.Z * second.Z) * spacingZ * spacingZ)) /
                                   (first.LengthMetres * second.LengthMetres);
            mTurns[(static_cast<usize>(from) * ROUTE_HEADINGS) + to] = cosine >= BEND_COSINE         ? Turn::Bend
                                                                       : cosine >= SWITCHBACK_COSINE ? Turn::Switchback
                                                                                                     : Turn::Refused;
        }
    }
}

bool RouteSearch::tryStep(uint32 sample, const Heading& heading, uint32 steps, uint32& outSample) const noexcept
{
    const TerrainFieldGrid& grid = mGroundOrNull->GetGrid();
    const int64 x = static_cast<int64>(sample % grid.Columns) + (static_cast<int64>(heading.X) * steps);
    const int64 z = static_cast<int64>(sample / grid.Columns) + (static_cast<int64>(heading.Z) * steps);
    if (x < 0 || z < 0 || x >= static_cast<int64>(grid.Columns) || z >= static_cast<int64>(grid.Rows))
    {
        return false;
    }
    outSample = (static_cast<uint32>(z) * grid.Columns) + static_cast<uint32>(x);
    return true;
}

RouteSearch::Element RouteSearch::computeElement(uint32 sample, uint32 heading) const noexcept
{
    const RouteGround& ground = *mGroundOrNull;
    const TerrainFieldGrid& grid = ground.GetGrid();
    const TerrainRouteClass& routeClass = mRules.Class;
    Element element;
    element.Steps = BLOCKED_STEPS;
    uint32 end = 0;
    if (tryStep(sample, mHeadings[heading], 1, end) == false)
    {
        return element;
    }
    const math::Vector2 fromMetres = GetSamplePosition(grid, sample);
    RouteLine line = ground.MeasureLine(fromMetres, GetSamplePosition(grid, end), routeClass.WidthMetres);
    if (line.IsWet == false)
    {
        if (CheckRouteLine(ground, mRules, line).Rule == TerrainRouteRule::None)
        {
            element.Cost = ComputeRouteCost(routeClass, line, false);
            element.Steps = 1;
        }
        return element;
    }
    if (routeClass.Crossing == TerrainCrossingPolicy::None ||
        ground.IsEndDry(fromMetres, line.ToMetres, routeClass.WidthMetres) == false)
    {
        return element;
    }
    // Extend the crossing to the first dry bank.
    for (uint32 steps = 1; steps <= MAX_CROSSING_STEPS; ++steps)
    {
        if (mHeadings[heading].LengthMetres * static_cast<float64>(steps) >
                static_cast<float64>(routeClass.MaximumSpanMetres) ||
            tryStep(sample, mHeadings[heading], steps, end) == false)
        {
            return element;
        }
        const math::Vector2 toMetres = GetSamplePosition(grid, end);
        if (ground.IsEndDry(toMetres, fromMetres, routeClass.WidthMetres) == false)
        {
            continue;
        }
        line = ground.MeasureLine(fromMetres, toMetres, routeClass.WidthMetres);
        if (CheckRouteCrossing(ground, mRules, line).Rule == TerrainRouteRule::None)
        {
            element.Cost = ComputeRouteCost(routeClass, line, true);
            element.Steps = steps;
            element.IsCrossing = true;
        }
        return element;
    }
    return element;
}

bool RouteSearch::tryGetElement(uint32 sample, uint32 heading, Element& outElement) noexcept
{
    Element& cached = mElements[(static_cast<usize>(sample) * ROUTE_HEADINGS) + heading];
    if (cached.Steps == UNKNOWN_STEPS)
    {
        cached = computeElement(sample, heading);
    }
    outElement = cached;
    return cached.Steps != BLOCKED_STEPS;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): where a leg starts, its direction, its length.
bool RouteSearch::tryWalk(uint32 sample, uint32 heading, uint32 steps, bool isExact, Leg& outLeg) noexcept
{
    Leg leg;
    leg.Sample = sample;
    while (leg.Steps < steps)
    {
        Element element;
        if (tryGetElement(leg.Sample, heading, element) == false ||
            tryStep(leg.Sample, mHeadings[heading], element.Steps, leg.Sample) == false)
        {
            return false;
        }
        leg.Cost += element.Cost;
        leg.Steps += element.Steps;
    }
    if (isExact == true && leg.Steps != steps)
    {
        return false;
    }
    outLeg = leg;
    return true;
}

bool RouteSearch::tryGetTurnCost(uint32 sample, Turn turn, float64& outCost) noexcept
{
    if (turn == Turn::Refused)
    {
        return false;
    }
    if (turn == Turn::Bend)
    {
        outCost = 0;
        return true;
    }
    float64& cached = mPadCosts[sample];
    if (cached == UNKNOWN_COST)
    {
        const RoutePad pad = MeasureRoutePad(*mGroundOrNull, mRules, sample);
        cached = pad.IsAdmitted == true ? ComputeRoutePadCost(mRules.Class, pad) : BLOCKED_COST;
    }
    outCost = cached;
    return cached != BLOCKED_COST;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the ends in walking order, then the results.
bool RouteSearch::findHeading(uint32 fromSample, uint32 toSample, uint32& outHeading, uint32& outSteps) const noexcept
{
    const TerrainFieldGrid& grid = mGroundOrNull->GetGrid();
    const int32 x = static_cast<int32>(toSample % grid.Columns) - static_cast<int32>(fromSample % grid.Columns);
    const int32 z = static_cast<int32>(toSample / grid.Columns) - static_cast<int32>(fromSample / grid.Columns);
    const uint32 steps = ComputeGreatestCommonDivisor(GetMagnitude(x), GetMagnitude(z));
    if (steps == 0)
    {
        return false;
    }
    for (uint32 heading = 0; heading < ROUTE_HEADINGS; ++heading)
    {
        if (mHeadings[heading].X * static_cast<int32>(steps) == x &&
            mHeadings[heading].Z * static_cast<int32>(steps) == z)
        {
            outHeading = heading;
            outSteps = steps;
            return true;
        }
    }
    return false;
}

float64 RouteSearch::estimate(uint32 sample) const noexcept
{
    const TerrainFieldGrid& grid = mGroundOrNull->GetGrid();
    const math::Vector2 positionMetres = GetSamplePosition(grid, sample);
    float64 nearest = UNREACHED_COST;
    for (const uint32 target : mTargets)
    {
        nearest = math::Min(nearest, GetDistance(positionMetres, GetSamplePosition(grid, target)));
    }
    return nearest * ESTIMATE_SCALE;
}

bool RouteSearch::tryPush(Entry entry) noexcept
{
    if (mQueue.TryAdd(entry) == false)
    {
        return false;
    }
    usize position = mQueue.GetSize() - 1;
    while (position > 0)
    {
        const usize parent = (position - 1) / 2;
        const Entry above = mQueue[parent];
        if (above.Estimate < entry.Estimate || (above.Estimate == entry.Estimate && above.State <= entry.State))
        {
            break;
        }
        mQueue[position] = above;
        position = parent;
    }
    mQueue[position] = entry;
    return true;
}

RouteSearch::Entry RouteSearch::pop() noexcept
{
    const auto isBefore = [](const Entry& a, const Entry& b) noexcept -> bool {
        return a.Estimate < b.Estimate || (a.Estimate == b.Estimate && a.State < b.State);
    };
    const Entry first = mQueue[0];
    const Entry last = mQueue[mQueue.GetSize() - 1];
    mQueue.RemoveLast();
    const usize count = mQueue.GetSize();
    if (count == 0)
    {
        return first;
    }
    usize position = 0;
    while (true)
    {
        usize child = (2 * position) + 1;
        if (child >= count)
        {
            break;
        }
        if (child + 1 < count && isBefore(mQueue[child + 1], mQueue[child]) == true)
        {
            ++child;
        }
        if (isBefore(mQueue[child], last) == false)
        {
            break;
        }
        mQueue[position] = mQueue[child];
        position = child;
    }
    mQueue[position] = last;
    return first;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the state, the sample it lies on, its parent.
bool RouteSearch::tryRelax(uint32 state, uint32 sample, uint32 parent, float64 cost) noexcept
{
    // An equal cost keeps the smaller parent, so the path does not depend on the order of the queue's history.
    if (mIsSettled[state] != 0 || cost > mCosts[state] || (cost == mCosts[state] && parent >= mParents[state]))
    {
        return true;
    }
    const bool isCheaper = cost < mCosts[state];
    mCosts[state] = cost;
    mParents[state] = parent;
    return isCheaper == false ||
           tryPush({ .Estimate = cost + (state >= mFirstTargetState ? 0 : estimate(sample)), .State = state }) == true;
}

bool RouteSearch::tryStart(BorrowedView<const uint32> sources) noexcept
{
    for (const uint32 source : sources)
    {
        const uint32 parent = SOURCE_PARENT | source;
        for (uint32 heading = 0; heading < ROUTE_HEADINGS; ++heading)
        {
            Leg leg;
            if (tryWalk(source, heading, mHeadings[heading].EndSteps, false, leg) == true &&
                tryRelax((leg.Sample * ROUTE_HEADINGS) + heading, leg.Sample, parent, leg.Cost) == false)
            {
                return false;
            }
        }
        // A straight route has no bend and may be shorter than a leg.
        for (usize target = 0; target < mTargets.GetSize(); ++target)
        {
            uint32 heading = 0;
            uint32 steps = 0;
            Leg leg;
            if (findHeading(source, mTargets[target], heading, steps) == true && steps < mHeadings[heading].EndSteps &&
                tryWalk(source, heading, steps, true, leg) == true &&
                tryRelax(mFirstTargetState + static_cast<uint32>(target), leg.Sample, parent, leg.Cost) == false)
            {
                return false;
            }
        }
    }
    return true;
}

bool RouteSearch::tryExpand(uint32 state) noexcept
{
    const uint32 sample = state / ROUTE_HEADINGS;
    const uint32 heading = state % ROUTE_HEADINGS;
    const float64 cost = mCosts[state];
    for (uint32 next = 0; next < ROUTE_HEADINGS; ++next)
    {
        Leg leg;
        float64 turnCost = 0;
        // Straight on needs one more step; a turn starts a leg that is long enough to turn from again.
        if (next != heading &&
            tryGetTurnCost(sample, mTurns[(static_cast<usize>(heading) * ROUTE_HEADINGS) + next], turnCost) == false)
        {
            continue;
        }
        if (tryWalk(sample, next, next == heading ? 1 : mHeadings[next].TurnSteps, false, leg) == true &&
            tryRelax((leg.Sample * ROUTE_HEADINGS) + next, leg.Sample, state, cost + turnCost + leg.Cost) == false)
        {
            return false;
        }
    }
    return true;
}

bool RouteSearch::tryFinish(uint32 state) noexcept
{
    const uint32 sample = state / ROUTE_HEADINGS;
    const uint32 heading = state % ROUTE_HEADINGS;
    const float64 cost = mCosts[state];
    for (usize target = 0; target < mTargets.GetSize(); ++target)
    {
        const uint32 targetState = mFirstTargetState + static_cast<uint32>(target);
        if (mTargets[target] == sample)
        {
            if (tryRelax(targetState, sample, state, cost) == false)
            {
                return false;
            }
            continue;
        }
        // The last leg has no bend at its end, so it may be shorter than one between two bends.
        uint32 next = 0;
        uint32 steps = 0;
        float64 turnCost = 0;
        Leg leg;
        if (findHeading(sample, mTargets[target], next, steps) == true && next != heading &&
            steps >= mHeadings[next].EndSteps && steps < mHeadings[next].TurnSteps &&
            tryGetTurnCost(sample, mTurns[(static_cast<usize>(heading) * ROUTE_HEADINGS) + next], turnCost) == true &&
            tryWalk(sample, next, steps, true, leg) == true &&
            tryRelax(targetState, leg.Sample, state, cost + turnCost + leg.Cost) == false)
        {
            return false;
        }
    }
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a path runs from the sources to the targets.
RouteSearchStatus RouteSearch::Find(BorrowedView<const uint32> sources,
                                    BorrowedView<const uint32> targets,
                                    uint32 maximumStates,
                                    RoutePath& outPath,
                                    uint64& inoutStates) noexcept
{
    LUDUS_ASSERT(targets.GetSize() <= MAX_TERRAIN_ROUTE_NODES);
    mTargets = targets;
    const usize states = static_cast<usize>(mFirstTargetState) + MAX_TERRAIN_ROUTE_NODES;
    mCosts.Clear();
    mParents.Clear();
    mIsSettled.Clear();
    mQueue.Clear();
    if (mCosts.TryResize(states, UNREACHED_COST) == false || mParents.TryResize(states, 0U) == false ||
        mIsSettled.TryResize(states, uint8{0}) == false || tryStart(sources) == false)
    {
        return RouteSearchStatus::AllocationFailed;
    }
    uint32 settled = 0;
    while (mQueue.IsEmpty() == false)
    {
        const uint32 state = pop().State;
        if (mIsSettled[state] != 0)
        {
            continue;
        }
        if (state >= mFirstTargetState)
        {
            return tryReconstruct(state, outPath) == true ? RouteSearchStatus::Found
                                                          : RouteSearchStatus::AllocationFailed;
        }
        if (settled == maximumStates)
        {
            return RouteSearchStatus::Limit;
        }
        ++settled;
        ++inoutStates;
        mIsSettled[state] = 1;
        if (tryFinish(state) == false || tryExpand(state) == false)
        {
            return RouteSearchStatus::AllocationFailed;
        }
    }
    return RouteSearchStatus::NoRoute;
}

bool RouteSearch::tryReconstruct(uint32 state, RoutePath& outPath) noexcept
{
    // Samples where legs start, from the target back to the source.
    foundation::Array<uint32> corners;
    if (corners.TryAdd(mTargets[state - mFirstTargetState]) == false)
    {
        return false;
    }
    uint32 parent = mParents[state];
    while ((parent & SOURCE_PARENT) == 0)
    {
        if (corners.TryAdd(parent / ROUTE_HEADINGS) == false)
        {
            return false;
        }
        parent = mParents[parent];
    }
    RoutePath path;
    path.Cost = mCosts[state];
    uint32 sample = parent & ~SOURCE_PARENT;
    uint32 previous = ROUTE_HEADINGS;
    if (path.Samples.TryAdd(sample) == false || path.Flags.TryAdd(uint8{0}) == false)
    {
        return false;
    }
    for (usize corner = corners.GetSize(); corner > 0; --corner)
    {
        uint32 heading = 0;
        uint32 steps = 0;
        if (findHeading(sample, corners[corner - 1], heading, steps) == false)
        {
            // The last leg already ended on the target.
            continue;
        }
        if (previous != ROUTE_HEADINGS &&
            mTurns[(static_cast<usize>(previous) * ROUTE_HEADINGS) + heading] == Turn::Switchback)
        {
            path.Flags[path.Flags.GetSize() - 1] |= TERRAIN_ROUTE_POINT_SWITCHBACK;
        }
        previous = heading;
        while (sample != corners[corner - 1])
        {
            Element element;
            if (tryGetElement(sample, heading, element) == false ||
                tryStep(sample, mHeadings[heading], element.Steps, sample) == false)
            {
                LUDUS_ASSERT(false);
                return false;
            }
            if (element.IsCrossing == true)
            {
                path.Flags[path.Flags.GetSize() - 1] |= TERRAIN_ROUTE_POINT_CROSSING;
            }
            if (path.Samples.TryAdd(sample) == false || path.Flags.TryAdd(uint8{0}) == false)
            {
                return false;
            }
        }
    }
    outPath = foundation::Move(path);
    return true;
}
} // namespace ludus::content::terrain::internal
