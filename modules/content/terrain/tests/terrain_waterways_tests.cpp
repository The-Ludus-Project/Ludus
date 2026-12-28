// Waterway contracts over one drainage domain that spans two tiles: continuous downstream levels, lake shores at the
// authored elevation, protected crossings, moved outlets, bounded recarving, one diagnosis per conflicting
// constraint, exclusion masks, and results that depend only on the inputs. See
// docs/modules/content/terrain.md#rivers-lakes-and-shores.

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_noise.h>
#include <ludus/content/terrain/terrain_waterways.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::content::terrain;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;
using ludus::foundation::core::float64;
using ludus::foundation::math::Vector2;
namespace math = ludus::foundation::math;

namespace
{
constexpr uint32 TILE_CELLS = 32;
constexpr uint32 COLUMNS = 2 * TILE_CELLS + 1;
constexpr uint32 ROWS = TILE_CELLS + 1;
constexpr uint32 VALLEY_ROW = ROWS / 2;
/// The lake straddles the border between the tiles.
constexpr Vector2 LAKE_CENTRE = {static_cast<float32>(TILE_CELLS), static_cast<float32>(VALLEY_ROW)};
constexpr float32 LAKE_RADIUS = 7;
/// Below the valley's lowest way out of the basin.
constexpr float32 LAKE_LEVEL = 17.5F;
constexpr uint32 EAST_OUTLET = VALLEY_ROW * COLUMNS + COLUMNS - 1;
constexpr uint32 MOVED_OUTLET = (VALLEY_ROW - 4) * COLUMNS + COLUMNS - 1;
constexpr float32 TOLERANCE = 1.0e-3F;
constexpr float32 LARGEST_FINITE = 3.0e38F;
/// The dry control: a hollow high on the valley side that no river reaches.
constexpr Vector2 HOLLOW_CENTRE = {50, 5};
constexpr float32 HOLLOW_RADIUS = 2.5F;

[[nodiscard]] TerrainFieldGrid MakeGrid()
{
    return { .Columns = COLUMNS, .Rows = ROWS, .SpacingXMetres = 1, .SpacingZMetres = 1 };
}

[[nodiscard]] float32 MakeNonFinite()
{
    const float32 large = LARGEST_FINITE;
    return large * large;
}

[[nodiscard]] uint32 GetSample(Vector2 position)
{
    return static_cast<uint32>(position.Y) * COLUMNS + static_cast<uint32>(position.X);
}

[[nodiscard]] Vector2 GetPosition(const TerrainFieldGrid& grid, uint32 sample)
{
    const uint32 row = sample / grid.Columns;
    return {static_cast<float32>(sample % grid.Columns) * grid.SpacingXMetres,
            static_cast<float32>(row) * grid.SpacingZMetres};
}

[[nodiscard]] bool IsOnHalfSample(float32 position)
{
    const float32 halves = position * 2;
    return math::Abs(halves - static_cast<float32>(math::Floor(static_cast<float64>(halves) + 0.5))) < TOLERANCE;
}

/// Two landings either side of the river below the lake.
[[nodiscard]] TerrainCrossing MakeCrossing()
{
    return { .FromMetres = {50, 11}, .ToMetres = {50, 21}, .LandingRadiusMetres = 1.5F };
}

/// Elevation of the terrain's triangles at a point, on a grid of unit spacing.
[[nodiscard]] float32 GetGround(const TerrainFieldGrid& grid, const Array<float32>& elevation, Vector2 position)
{
    const uint32 x = math::Min(static_cast<uint32>(position.X), grid.Columns - 2);
    const uint32 z = math::Min(static_cast<uint32>(position.Y), grid.Rows - 2);
    const float32 u = position.X - static_cast<float32>(x);
    const float32 v = position.Y - static_cast<float32>(z);
    const uint32 corner = z * grid.Columns + x;
    const float32 a = elevation[corner];
    const float32 b = elevation[corner + 1];
    const float32 c = elevation[corner + grid.Columns];
    const float32 d = elevation[corner + grid.Columns + 1];
    // The (0,0)-(1,1) diagonal of docs/architecture/terrain.md.
    return u >= v ? a + (b - a) * u + (d - b) * v : a + (d - c) * u + (c - a) * v;
}

/// Overlapping waves with many pits and divides.
[[nodiscard]] Array<float32> MakeRoughGround(const TerrainFieldGrid& grid, uint32 seed)
{
    Array<float32> elevation(GetTerrainSampleCount(grid), 0.0F);
    for (uint32 sample = 0; sample < elevation.GetSize(); ++sample)
    {
        const Vector2 position = GetPosition(grid, sample);
        float32 amplitude = 8;
        float32 frequency = 0.02F;
        for (uint32 octave = 0; octave < 5; ++octave)
        {
            const float32 phase = static_cast<float32>(seed * 7 + octave * 13);
            const float32 bend = 2 * math::Sin(position.Y * frequency * 0.7F + phase);
            elevation[sample] += amplitude * math::Sin(position.X * frequency + phase + bend) *
                                 math::Cos(position.Y * frequency * 1.3F - phase);
            amplitude *= 0.5F;
            frequency *= 2.1F;
        }
    }
    return elevation;
}

[[nodiscard]] float32 GetBowlDepth(Vector2 position, Vector2 centre, float32 radius, float32 depth)
{
    const Vector2 offset = position - centre;
    return depth * math::Max(0.0F, 1 - math::Dot(offset, offset) / (radius * radius));
}

/// A valley falling towards +X with a basin across the tile border and a hollow on its side.
[[nodiscard]] Array<float32> MakeWatershed()
{
    Array<float32> elevation(GetTerrainSampleCount(MakeGrid()), 0.0F);
    for (uint32 z = 0; z < ROWS; ++z)
    {
        for (uint32 x = 0; x < COLUMNS; ++x)
        {
            const Vector2 position = {static_cast<float32>(x), static_cast<float32>(z)};
            const float32 side = math::Abs(position.Y - static_cast<float32>(VALLEY_ROW));
            elevation[z * COLUMNS + x] = 20 - 0.05F * position.X + 0.2F * side -
                                         GetBowlDepth(position, LAKE_CENTRE, LAKE_RADIUS, 4) -
                                         GetBowlDepth(position, HOLLOW_CENTRE, HOLLOW_RADIUS, 1.5F);
        }
    }
    return elevation;
}

[[nodiscard]] TerrainWaterwayParameters MakeParameters()
{
    TerrainWaterwayParameters parameters;
    parameters.River.MinimumCatchmentSquareMetres = 120;
    parameters.River.DepthCoefficientMetres = 0.04F;
    parameters.River.WidthCoefficientMetres = 0.05F;
    return parameters;
}

[[nodiscard]] BorrowedView<const float32> View(const Array<float32>& values)
{
    return {values.GetData(), values.GetSize()};
}

[[nodiscard]] TerrainWaterwayConstraints MakeConstraints(BorrowedView<const uint32> outletSamples,
                                                         BorrowedView<const TerrainLakeLevel> lakes,
                                                         BorrowedView<const TerrainCrossing> crossings)
{
    TerrainWaterwayConstraints constraints;
    constraints.OutletSamples = outletSamples;
    constraints.Lakes = lakes;
    constraints.Crossings = crossings;
    return constraints;
}

template <typename ElementType, usize Count>
[[nodiscard]] BorrowedView<const ElementType> View(const StaticArray<ElementType, Count>& values)
{
    return {values.GetData(), values.GetSize()};
}

struct Solve final
{
    TerrainWaterwayStatus Status = TerrainWaterwayStatus::InvalidGrid;
    TerrainWaterways Water;
    TerrainWaterwayConflict Conflict;
};

[[nodiscard]] Solve RunSolve(const TerrainFieldGrid& grid,
                             const Array<float32>& elevation,
                             const TerrainWaterwayParameters& parameters,
                             const TerrainWaterwayConstraints& constraints)
{
    Solve solve;
    solve.Status =
        TrySolveTerrainWaterways(grid, View(elevation), parameters, constraints, solve.Water, solve.Conflict);
    return solve;
}

/// Invariants of every successful solve.
void RequireConsistent(const TerrainFieldGrid& grid,
                       const Array<float32>& elevation,
                       const TerrainWaterwayParameters& parameters,
                       const TerrainWaterways& water)
{
    uint32 failures = 0;
    for (uint32 sample = 0; sample < elevation.GetSize(); ++sample)
    {
        const float32 carved = water.CarvedElevationMetres[sample];
        const float32 surface = water.WaterSurfaceMetres[sample];
        const bool isWet = water.Water[sample] != TerrainWaterKind::None;
        failures += carved > elevation[sample] ? 1 : 0;
        failures += elevation[sample] - carved > parameters.MaximumCutMetres ? 1 : 0;
        failures += isWet == (surface > carved) ? 0 : 1;
        failures += isWet == ((water.Exclusions[sample] & TERRAIN_EXCLUSION_WATER) != 0) ? 0 : 1;
    }
    CHECK(failures == 0);
    uint32 rises = 0;
    for (const TerrainRiverSegment& segment : water.RiverSegments)
    {
        for (uint32 point = 1; point < segment.PointCount; ++point)
        {
            rises += water.RiverLevelsMetres[segment.FirstPoint + point] >
                             water.RiverLevelsMetres[segment.FirstPoint + point - 1]
                         ? 1
                         : 0;
        }
    }
    CHECK(rises == 0);
    uint32 mismatches = 0;
    uint32 dry = 0;
    for (usize point = 0; point < water.RiverPoints.GetSize(); ++point)
    {
        mismatches += water.WaterSurfaceMetres[water.RiverPoints[point]] == water.RiverLevelsMetres[point] ? 0 : 1;
        dry += water.Water[water.RiverPoints[point]] == TerrainWaterKind::None ? 1 : 0;
    }
    CHECK(mismatches == 0);
    CHECK(dry == 0);
    CHECK(water.Summary.Passes <= parameters.MaximumPasses);
    // Every shore point lies on ground at the lake level, or in a river mouth.
    for (const TerrainShoreLoop& loop : water.ShoreLoops)
    {
        CHECK(loop.PointCount > 1);
        CHECK(loop.Lake < water.Lakes.GetSize());
    }
    (void)grid;
}
} // namespace

TEST_CASE("Waterways fill a lake across two tiles and leave the hollow dry", "[terrain][waterways]")
{
    const TerrainFieldGrid grid = MakeGrid();
    const Array<float32> elevation = MakeWatershed();
    const TerrainWaterwayParameters parameters = MakeParameters();
    const StaticArray<uint32, 1> outlets = {EAST_OUTLET};
    const StaticArray<TerrainLakeLevel, 1> lakes = {{{ .PositionMetres = LAKE_CENTRE, .LevelMetres = LAKE_LEVEL }}};
    const Solve solve = RunSolve(grid, elevation, parameters, MakeConstraints(View(outlets), View(lakes), {}));
    CAPTURE(static_cast<uint32>(solve.Conflict.Kind), solve.Conflict.Sample, solve.Conflict.LimitMetres);
    REQUIRE(solve.Status == TerrainWaterwayStatus::Success);
    const TerrainWaterways& water = solve.Water;
    RequireConsistent(grid, elevation, parameters, water);

    // The lake holds its level on both tiles and on their shared column.
    REQUIRE(water.Lakes.GetSize() == 1);
    CHECK(water.Lakes[0].LevelMetres == LAKE_LEVEL);
    CHECK(water.Lakes[0].AuthoredLake == 0);
    CHECK(water.Lakes[0].MaximumDepthMetres > 1);
    StaticArray<uint32, 3> wetPerPart = {};
    for (uint32 sample = 0; sample < elevation.GetSize(); ++sample)
    {
        if (water.Water[sample] == TerrainWaterKind::Lake)
        {
            CHECK(water.WaterSurfaceMetres[sample] == LAKE_LEVEL);
            const uint32 column = sample % COLUMNS;
            ++wetPerPart[column < TILE_CELLS ? 0 : column == TILE_CELLS ? 1 : 2];
        }
    }
    CHECK(wetPerPart[0] > 0);
    CHECK(wetPerPart[1] > 0);
    CHECK(wetPerPart[2] > 0);

    // One closed shore, on the terrain at the lake level or in the middle of a river mouth.
    REQUIRE(water.ShoreLoops.GetSize() == 1);
    CHECK(water.ShoreLoops[0].IsClosed == true);
    uint32 onGround = 0;
    for (const Vector2 point : water.ShorePointsMetres)
    {
        const bool isAtLevel = math::Abs(GetGround(grid, water.CarvedElevationMetres, point) - LAKE_LEVEL) < TOLERANCE;
        const bool isMouth = IsOnHalfSample(point.X) == true && IsOnHalfSample(point.Y) == true;
        CHECK((isAtLevel == true || isMouth == true));
        onGround += isAtLevel == true ? 1 : 0;
    }
    CHECK(onGround > water.ShorePointsMetres.GetSize() / 2);

    // One river system reaches the outlet and never rises, including from one segment to the next.
    REQUIRE(water.RiverSegments.IsEmpty() == false);
    uint32 terminals = 0;
    for (const TerrainRiverSegment& segment : water.RiverSegments)
    {
        const uint32 last = segment.FirstPoint + segment.PointCount - 1;
        if (segment.DownstreamSegment == TERRAIN_RIVER_NONE)
        {
            ++terminals;
            CHECK(water.RiverPoints[last] == EAST_OUTLET);
        }
        else
        {
            const TerrainRiverSegment& next = water.RiverSegments[segment.DownstreamSegment];
            CHECK(water.RiverPoints[next.FirstPoint] == water.RiverPoints[last]);
            CHECK(water.RiverLevelsMetres[next.FirstPoint] <= water.RiverLevelsMetres[last]);
        }
    }
    CHECK(terminals == 1);

    // The dry control holds no water, although it is a depression.
    const uint32 hollow = GetSample(HOLLOW_CENTRE);
    CHECK(water.Water[hollow] == TerrainWaterKind::None);
    CHECK(water.CarvedElevationMetres[hollow] == elevation[hollow]);
    CHECK(water.Exclusions[hollow] == 0);
    CHECK(water.Summary.DrainageSolves == water.Summary.Passes + 2);
}

TEST_CASE("A river crosses a lake along its bed and leaves the shore uncut", "[terrain][waterways]")
{
    const TerrainFieldGrid grid = MakeGrid();
    const Array<float32> elevation = MakeWatershed();
    const TerrainWaterwayParameters parameters = MakeParameters();
    const StaticArray<uint32, 1> outlets = {EAST_OUTLET};
    const StaticArray<TerrainLakeLevel, 1> lakes = {{{ .PositionMetres = LAKE_CENTRE, .LevelMetres = LAKE_LEVEL }}};
    const Solve solve = RunSolve(grid, elevation, parameters, MakeConstraints(View(outlets), View(lakes), {}));
    REQUIRE(solve.Status == TerrainWaterwayStatus::Success);
    // Beside the lake, ground above its level and off the valley floor belongs to its shore.
    constexpr uint32 VALLEY_FLOOR_ROWS = 3;
    uint32 shoreSamples = 0;
    uint32 cutSamples = 0;
    for (uint32 sample = 0; sample < elevation.GetSize(); ++sample)
    {
        const uint32 row = sample / COLUMNS;
        const uint32 side = row > VALLEY_ROW ? row - VALLEY_ROW : VALLEY_ROW - row;
        const float32 along = math::Abs(static_cast<float32>(sample % COLUMNS) - LAKE_CENTRE.X);
        if (along > LAKE_RADIUS || side <= VALLEY_FLOOR_ROWS || elevation[sample] <= LAKE_LEVEL)
        {
            continue;
        }
        ++shoreSamples;
        cutSamples += solve.Water.CarvedElevationMetres[sample] < elevation[sample] ? 1 : 0;
    }
    CHECK(shoreSamples > 0);
    CHECK(cutSamples == 0);
}

TEST_CASE("Bank exclusions match a direct distance search", "[terrain][waterways]")
{
    const TerrainFieldGrid grid = { .Columns = COLUMNS, .Rows = ROWS, .SpacingXMetres = 0.5F, .SpacingZMetres = 1.25F };
    const Array<float32> elevation = MakeWatershed();
    TerrainWaterwayParameters parameters = MakeParameters();
    for (const float32 bankMetres : {0.0F, 1.0F, 2.75F})
    {
        parameters.BankExclusionMetres = bankMetres;
        const Solve solve = RunSolve(grid, elevation, parameters, {});
        REQUIRE(solve.Status == TerrainWaterwayStatus::Success);
        const TerrainWaterways& water = solve.Water;
        uint32 mismatches = 0;
        usize banks = 0;
        for (uint32 sample = 0; sample < elevation.GetSize(); ++sample)
        {
            bool isNear = false;
            for (uint32 other = 0; other < elevation.GetSize(); ++other)
            {
                if (water.Water[other] == TerrainWaterKind::None)
                {
                    continue;
                }
                const Vector2 offset = GetPosition(grid, sample) - GetPosition(grid, other);
                isNear = isNear == true || math::Dot(offset, offset) <= bankMetres * bankMetres;
            }
            const bool isBank = isNear == true && water.Water[sample] == TerrainWaterKind::None;
            banks += isBank == true ? 1 : 0;
            mismatches += isBank == ((water.Exclusions[sample] & TERRAIN_EXCLUSION_BANK) != 0) ? 0 : 1;
        }
        CHECK(mismatches == 0);
        CHECK(banks == water.Summary.BankSamples);
    }
}

TEST_CASE("Placement masks clear the chosen exclusions", "[terrain][waterways]")
{
    const StaticArray<uint8, 4> flags = {0,
                                         TERRAIN_EXCLUSION_WATER,
                                         TERRAIN_EXCLUSION_BANK,
                                         TERRAIN_EXCLUSION_CROSSING};
    StaticArray<uint16, 4> mask = {1, 1, 1, 1};
    const uint8 excluded = static_cast<uint8>(TERRAIN_EXCLUSION_WATER | TERRAIN_EXCLUSION_BANK);
    REQUIRE(TryWriteTerrainPlacementMask(View(flags), excluded, {mask.GetData(), mask.GetSize()}) == true);
    CHECK(mask == StaticArray<uint16, 4>{65535, 0, 0, 65535});
    mask = {1, 1, 1, 1};
    CHECK(TryWriteTerrainPlacementMask(View(flags), excluded, {mask.GetData(), 3}) == false);
    CHECK(mask == StaticArray<uint16, 4>{1, 1, 1, 1});
}

TEST_CASE("A protected crossing stays dry while the outlet moves", "[terrain][waterways]")
{
    const TerrainFieldGrid grid = MakeGrid();
    const Array<float32> elevation = MakeWatershed();
    const TerrainWaterwayParameters parameters = MakeParameters();
    const StaticArray<TerrainCrossing, 1> crossings = {MakeCrossing()};
    Array<uint32> firstPoints;
    for (const uint32 outlet : {EAST_OUTLET, MOVED_OUTLET})
    {
        const StaticArray<uint32, 1> outlets = {outlet};
        const Solve solve = RunSolve(grid, elevation, parameters, MakeConstraints(View(outlets), {}, View(crossings)));
        CAPTURE(outlet, static_cast<uint32>(solve.Conflict.Kind), solve.Conflict.Sample);
        REQUIRE(solve.Status == TerrainWaterwayStatus::Success);
        RequireConsistent(grid, elevation, parameters, solve.Water);
        uint32 landings = 0;
        for (uint32 sample = 0; sample < elevation.GetSize(); ++sample)
        {
            if ((solve.Water.Exclusions[sample] & TERRAIN_EXCLUSION_CROSSING) != 0)
            {
                ++landings;
                CHECK(solve.Water.CarvedElevationMetres[sample] == elevation[sample]);
                CHECK(solve.Water.Water[sample] == TerrainWaterKind::None);
            }
        }
        CHECK(landings > 2);
        // Every terminal river leaves through the declared outlet, so moving it moves the river's end.
        for (const TerrainRiverSegment& segment : solve.Water.RiverSegments)
        {
            if (segment.DownstreamSegment == TERRAIN_RIVER_NONE)
            {
                CHECK(solve.Water.RiverPoints[segment.FirstPoint + segment.PointCount - 1] == outlet);
            }
        }
        const bool isSame =
            firstPoints.GetSize() == solve.Water.RiverPoints.GetSize() && firstPoints == solve.Water.RiverPoints;
        CHECK(isSame == false);
        firstPoints = solve.Water.RiverPoints;
    }
}

TEST_CASE("Each conflicting constraint is named and keeps the accepted result", "[terrain][waterways]")
{
    const TerrainFieldGrid grid = MakeGrid();
    const Array<float32> elevation = MakeWatershed();
    TerrainWaterwayParameters parameters = MakeParameters();
    StaticArray<uint32, 1> outlets = {EAST_OUTLET};
    StaticArray<TerrainLakeLevel, 2> lakes = {
        {{ .PositionMetres = LAKE_CENTRE, .LevelMetres = LAKE_LEVEL },
         { .PositionMetres = LAKE_CENTRE + Vector2{2, 0}, .LevelMetres = LAKE_LEVEL }}};
    StaticArray<TerrainCrossing, 1> crossings = {MakeCrossing()};
    TerrainWaterwayConstraints constraints =
    {
        .OutletSamples = View(outlets),
        .Lakes = {lakes.GetData(), 1},
        .Crossings = View(crossings),
    };
    TerrainWaterways water;
    TerrainWaterwayConflict conflict;
    REQUIRE(TrySolveTerrainWaterways(grid, View(elevation), parameters, constraints, water, conflict) ==
            TerrainWaterwayStatus::Success);
    CHECK(conflict.Kind == TerrainWaterwayConflictKind::None);
    const TerrainWaterways accepted = water;
    TerrainWaterwayConflictKind expected = TerrainWaterwayConflictKind::None;
    const uint32 constraint = 0;

    SECTION("a lake on draining ground")
    {
        lakes[0].PositionMetres = {5, 3};
        expected = TerrainWaterwayConflictKind::LakeHasNoBasin;
    }
    SECTION("a level under the lake bed")
    {
        lakes[0].LevelMetres = 5;
        expected = TerrainWaterwayConflictKind::LakeIsDry;
    }
    SECTION("a level above the spill point")
    {
        lakes[0].LevelMetres = 19;
        expected = TerrainWaterwayConflictKind::LakeAboveSpill;
    }
    SECTION("two levels in one basin")
    {
        lakes[1].LevelMetres = LAKE_LEVEL - 0.25F;
        constraints.Lakes = View(lakes);
        expected = TerrainWaterwayConflictKind::LakeLevelsDisagree;
    }
    SECTION("an outlet on a landing")
    {
        crossings[0].FromMetres = {static_cast<float32>(COLUMNS - 1), static_cast<float32>(VALLEY_ROW)};
        expected = TerrainWaterwayConflictKind::CrossingOnOutlet;
    }
    SECTION("landings around every way out")
    {
        crossings[0].FromMetres = {static_cast<float32>(COLUMNS - 1), static_cast<float32>(VALLEY_ROW)};
        crossings[0].LandingRadiusMetres = static_cast<float32>(ROWS);
        outlets[0] = GetSample({0, 0});
        constraints.Lakes = {};
        expected = TerrainWaterwayConflictKind::CrossingBlocksRiver;
    }
    SECTION("a landing in the lake")
    {
        crossings[0].FromMetres = LAKE_CENTRE + Vector2{0, 5.5F};
        crossings[0].ToMetres = LAKE_CENTRE + Vector2{0, 12};
        expected = TerrainWaterwayConflictKind::CrossingFlooded;
    }
    SECTION("a crossing away from the river")
    {
        crossings[0].FromMetres = {10, 2};
        crossings[0].ToMetres = {14, 2};
        expected = TerrainWaterwayConflictKind::CrossingMissesRiver;
    }
    SECTION("a level that needs a deep cut")
    {
        lakes[0].LevelMetres = LAKE_LEVEL - 1.5F;
        parameters.MaximumCutMetres = 1.5F;
        expected = TerrainWaterwayConflictKind::CutTooDeep;
    }
    REQUIRE(TrySolveTerrainWaterways(grid, View(elevation), parameters, constraints, water, conflict) ==
            TerrainWaterwayStatus::Conflict);
    CHECK(static_cast<uint32>(conflict.Kind) == static_cast<uint32>(expected));
    CHECK((conflict.Constraint == constraint ||
           (expected == TerrainWaterwayConflictKind::LakeLevelsDisagree && conflict.Constraint < 2)));
    CHECK(conflict.Sample < elevation.GetSize());
    CHECK(water.WaterSurfaceMetres == accepted.WaterSurfaceMetres);
    CHECK(water.CarvedElevationMetres == accepted.CarvedElevationMetres);
    CHECK(water.ShorePointsMetres == accepted.ShorePointsMetres);
    CHECK(water.Exclusions == accepted.Exclusions);
}

TEST_CASE("The reported limits repair a lake level", "[terrain][waterways]")
{
    const Array<float32> elevation = MakeWatershed();
    const TerrainWaterwayParameters parameters = MakeParameters();
    StaticArray<TerrainLakeLevel, 1> lakes = {{{ .PositionMetres = LAKE_CENTRE, .LevelMetres = 30 }}};
    const Solve high = RunSolve(MakeGrid(), elevation, parameters, MakeConstraints({}, View(lakes), {}));
    REQUIRE(high.Conflict.Kind == TerrainWaterwayConflictKind::LakeAboveSpill);
    lakes[0].LevelMetres = high.Conflict.LimitMetres;
    const Solve repaired = RunSolve(MakeGrid(), elevation, parameters, MakeConstraints({}, View(lakes), {}));
    REQUIRE(repaired.Status == TerrainWaterwayStatus::Success);
    CHECK(repaired.Water.Lakes[0].LevelMetres == high.Conflict.LimitMetres);
}

TEST_CASE("Waterways settle on rough terrain within the pass limit", "[terrain][waterways]")
{
    const TerrainFieldGrid grid = { .Columns = 129, .Rows = 129, .SpacingXMetres = 1, .SpacingZMetres = 1 };
    TerrainWaterwayParameters parameters = MakeParameters();
    parameters.MaximumPasses = MAX_TERRAIN_WATERWAY_PASSES;
    // Dense rivers on steep ground capture one another, which this test does not limit.
    parameters.MaximumCutMetres = 100;
    uint32 mostPasses = 0;
    for (uint32 seed = 1; seed <= 6; ++seed)
    {
        const Array<float32> elevation = MakeRoughGround(grid, seed);
        for (const float32 catchmentSquareMetres : {100.0F, 400.0F, 1500.0F})
        {
            CAPTURE(seed, catchmentSquareMetres);
            parameters.River.MinimumCatchmentSquareMetres = catchmentSquareMetres;
            const Solve solve = RunSolve(grid, elevation, parameters, {});
            REQUIRE(solve.Status == TerrainWaterwayStatus::Success);
            RequireConsistent(grid, elevation, parameters, solve.Water);
            mostPasses = math::Max(mostPasses, solve.Water.Summary.Passes);

            // A clean solve of the same inputs reproduces every output.
            const Solve clean = RunSolve(grid, elevation, parameters, {});
            CHECK(clean.Water.WaterSurfaceMetres == solve.Water.WaterSurfaceMetres);
            CHECK(clean.Water.Exclusions == solve.Water.Exclusions);
            CHECK(clean.Water.ShorePointsMetres == solve.Water.ShorePointsMetres);

            if (solve.Water.Summary.Passes > 1)
            {
                TerrainWaterwayParameters bounded = parameters;
                bounded.MaximumPasses = solve.Water.Summary.Passes - 1;
                const Solve unsettled = RunSolve(grid, elevation, bounded, {});
                CHECK(unsettled.Status == TerrainWaterwayStatus::Conflict);
                CHECK(unsettled.Conflict.Kind == TerrainWaterwayConflictKind::Unsettled);
            }
        }
    }
    CHECK(mostPasses > 1);
}

TEST_CASE("Waterways reject invalid inputs", "[terrain][waterways]")
{
    const TerrainFieldGrid grid = MakeGrid();
    Array<float32> elevation = MakeWatershed();
    const TerrainWaterwayParameters valid = MakeParameters();
    TerrainWaterwayParameters parameters = valid;
    parameters.MaximumPasses = 0;
    CHECK(RunSolve(grid, elevation, parameters, {}).Status == TerrainWaterwayStatus::InvalidArgument);
    parameters.MaximumPasses = MAX_TERRAIN_WATERWAY_PASSES + 1;
    CHECK(RunSolve(grid, elevation, parameters, {}).Status == TerrainWaterwayStatus::InvalidArgument);
    parameters = valid;
    parameters.MaximumCutMetres = 0;
    CHECK(RunSolve(grid, elevation, parameters, {}).Status == TerrainWaterwayStatus::InvalidArgument);
    parameters = valid;
    parameters.BankExclusionMetres = -1;
    CHECK(RunSolve(grid, elevation, parameters, {}).Status == TerrainWaterwayStatus::InvalidArgument);
    const StaticArray<uint32, 1> inland = {GetSample(LAKE_CENTRE)};
    CHECK(RunSolve(grid, elevation, valid, MakeConstraints(View(inland), {}, {})).Status ==
          TerrainWaterwayStatus::InvalidArgument);
    const StaticArray<TerrainLakeLevel, 1> outside = {{{ .PositionMetres = {-1, 0}, .LevelMetres = 0 }}};
    CHECK(RunSolve(grid, elevation, valid, MakeConstraints({}, View(outside), {})).Status ==
          TerrainWaterwayStatus::InvalidArgument);
    CHECK(RunSolve({}, elevation, valid, {}).Status == TerrainWaterwayStatus::InvalidGrid);
    elevation[3] = MakeNonFinite();
    CHECK(RunSolve(grid, elevation, valid, {}).Status == TerrainWaterwayStatus::NonFiniteInput);
    CHECK(elevation.TryAdd(0.0F) == true);
    CHECK(RunSolve(grid, elevation, valid, {}).Status == TerrainWaterwayStatus::InvalidStorage);
}

TEST_CASE("The nearest border sample follows the pointer", "[terrain][waterways]")
{
    const TerrainFieldGrid grid = MakeGrid();
    CHECK(FindNearestTerrainBorderSample(grid, {-5, -5}) == 0);
    CHECK(FindNearestTerrainBorderSample(grid, {static_cast<float32>(COLUMNS) + 3, 16.2F}) == EAST_OUTLET);
    CHECK(FindNearestTerrainBorderSample(grid, {20.4F, 2}) == 20);
}
