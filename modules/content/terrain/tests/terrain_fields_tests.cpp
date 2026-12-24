// Derived field contracts: slope on analytic surfaces, drainage on a tilted
// plane, a bowl, a flat domain and a saddle, conservation at the outlets,
// acyclic routing, reproducibility and failure preservation. See
// docs/architecture/terrain-generation.md#validation-and-delivery.

#include <ludus/content/terrain/terrain_fields.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace ludus::content::terrain;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;
using ludus::foundation::core::float64;
namespace math = ludus::foundation::math;

namespace
{
constexpr uint32 TEST_COLUMNS = 9;
constexpr uint32 TEST_ROWS = 7;
constexpr float32 TEST_SPACING_METRES = 2;
constexpr float32 LARGEST_FINITE = 3.0e38F;

/// Infinity produced at run time, so no literal exceeds the float range.
[[nodiscard]] float32 MakeNonFinite()
{
    const float32 large = LARGEST_FINITE;
    return large * large;
}

/// Storage of one drainage solve.
struct Drainage final
{
    Array<float32> Filled;
    Array<TerrainFlowDirection> Direction;
    Array<uint32> Accumulation;
    TerrainDrainageSummary Summary;

    explicit Drainage(usize samples)
        : Filled(samples, 0.0F), Direction(samples, TerrainFlowDirection::Outlet), Accumulation(samples, 0U)
    {
    }

    [[nodiscard]] TerrainFieldStatus Solve(const TerrainFieldGrid& grid, const Array<float32>& elevation)
    {
        return TryComputeTerrainDrainage(grid,
                                         BorrowedView<const float32>(elevation.GetData(), elevation.GetSize()),
                                         BorrowedView<float32>(Filled.GetData(), Filled.GetSize()),
                                         BorrowedView<TerrainFlowDirection>(Direction.GetData(), Direction.GetSize()),
                                         BorrowedView<uint32>(Accumulation.GetData(), Accumulation.GetSize()),
                                         Summary);
    }
};

[[nodiscard]] TerrainFieldGrid MakeGrid()
{
    return
    {
        .Columns = TEST_COLUMNS,
        .Rows = TEST_ROWS,
        .SpacingXMetres = TEST_SPACING_METRES,
        .SpacingZMetres = TEST_SPACING_METRES,
    };
}

template <typename Surface>
[[nodiscard]] Array<float32> MakeElevation(const TerrainFieldGrid& grid, const Surface& surface)
{
    Array<float32> elevation(GetTerrainSampleCount(grid), 0.0F);
    for (uint32 z = 0; z < grid.Rows; ++z)
    {
        for (uint32 x = 0; x < grid.Columns; ++x)
        {
            elevation[z * grid.Columns + x] = surface(x, z);
        }
    }
    return elevation;
}

/// Follow the routing from a sample; returns the steps to an Outlet, or zero when it never arrives.
[[nodiscard]] usize CountStepsToOutlet(const TerrainFieldGrid& grid, const Drainage& drainage, uint32 start)
{
    const usize samples = GetTerrainSampleCount(grid);
    uint32 sample = start;
    for (usize step = 1; step <= samples; ++step)
    {
        const TerrainFlowDirection direction = drainage.Direction[sample];
        if (direction == TerrainFlowDirection::Outlet)
        {
            return step;
        }
        const TerrainFlowOffset offset = GetTerrainFlowOffset(direction);
        const int32 x = static_cast<int32>(sample % grid.Columns) + offset.X;
        const int32 z = static_cast<int32>(sample / grid.Columns) + offset.Z;
        REQUIRE(x >= 0);
        REQUIRE(z >= 0);
        REQUIRE(static_cast<uint32>(x) < grid.Columns);
        REQUIRE(static_cast<uint32>(z) < grid.Rows);
        sample = static_cast<uint32>(z) * grid.Columns + static_cast<uint32>(x);
    }
    return 0;
}

void CheckDrainageInvariants(const TerrainFieldGrid& grid, const Array<float32>& elevation, const Drainage& drainage)
{
    const usize samples = GetTerrainSampleCount(grid);
    CHECK(drainage.Summary.OutletAccumulation == samples);
    CHECK(drainage.Summary.OutletSamples > 0);
    for (uint32 sample = 0; sample < samples; ++sample)
    {
        CHECK(drainage.Filled[sample] >= elevation[sample]);
        CHECK(drainage.Accumulation[sample] >= 1);
        CHECK(CountStepsToOutlet(grid, drainage, sample) > 0);
        if (drainage.Direction[sample] != TerrainFlowDirection::Outlet)
        {
            const TerrainFlowOffset offset = GetTerrainFlowOffset(drainage.Direction[sample]);
            const uint32 target =
                static_cast<uint32>(static_cast<int32>(sample / grid.Columns) + offset.Z) * grid.Columns +
                static_cast<uint32>(static_cast<int32>(sample % grid.Columns) + offset.X);
            CHECK(drainage.Filled[target] <= drainage.Filled[sample]);
        }
        else
        {
            const uint32 x = sample % grid.Columns;
            const uint32 z = sample / grid.Columns;
            CHECK((x == 0 || z == 0 || x + 1 == grid.Columns || z + 1 == grid.Rows));
        }
    }
}
} // namespace

TEST_CASE("terrain field grid validation", "[content][terrain]")
{
    CHECK(IsTerrainFieldGridValid(MakeGrid()) == true);
    CHECK(IsTerrainFieldGridValid({ .Columns = 1, .Rows = 4, .SpacingXMetres = 1, .SpacingZMetres = 1 }) == false);
    CHECK(IsTerrainFieldGridValid(
              { .Columns = 4, .Rows = MAX_TERRAIN_FIELD_AXIS_SAMPLES + 1, .SpacingXMetres = 1, .SpacingZMetres = 1 }) ==
          false);
    CHECK(IsTerrainFieldGridValid({ .Columns = 4, .Rows = 4, .SpacingXMetres = 0, .SpacingZMetres = 0 }) == false);
    CHECK(IsTerrainFieldGridValid(
              { .Columns = 4, .Rows = 4, .SpacingXMetres = MakeNonFinite(), .SpacingZMetres = MakeNonFinite() }) ==
          false);
    CHECK(GetTerrainSampleCount(MakeGrid()) == static_cast<usize>(TEST_COLUMNS) * TEST_ROWS);
}

TEST_CASE("terrain slope of a plane is its gradient", "[content][terrain]")
{
    const TerrainFieldGrid grid = MakeGrid();
    constexpr float32 RISE_PER_SAMPLE_X = 0.5F;
    constexpr float32 RISE_PER_SAMPLE_Z = 1.0F;
    const Array<float32> elevation = MakeElevation(grid, [](uint32 x, uint32 z) {
        return RISE_PER_SAMPLE_X * static_cast<float32>(x) + RISE_PER_SAMPLE_Z * static_cast<float32>(z);
    });
    Array<float32> slope(GetTerrainSampleCount(grid), -1.0F);
    REQUIRE(TryComputeTerrainSlope(grid,
                                   BorrowedView<const float32>(elevation.GetData(), elevation.GetSize()),
                                   BorrowedView<float32>(slope.GetData(), slope.GetSize())) ==
            TerrainFieldStatus::Success);
    const float32 gradientX = RISE_PER_SAMPLE_X / TEST_SPACING_METRES;
    const float32 gradientZ = RISE_PER_SAMPLE_Z / TEST_SPACING_METRES;
    const float32 expected = math::Sqrt(gradientX * gradientX + gradientZ * gradientZ);
    for (usize sample = 0; sample < slope.GetSize(); ++sample)
    {
        CHECK(slope[sample] == Catch::Approx(expected));
    }

    SECTION("failures preserve the output")
    {
        Array<float32> untouched(GetTerrainSampleCount(grid), -1.0F);
        const BorrowedView<float32> outSlope(untouched.GetData(), untouched.GetSize());
        CHECK(TryComputeTerrainSlope(grid, BorrowedView<const float32>(elevation.GetData(), 3), outSlope) ==
              TerrainFieldStatus::InvalidStorage);
        Array<float32> broken = elevation;
        broken[4] = MakeNonFinite();
        CHECK(TryComputeTerrainSlope(grid, BorrowedView<const float32>(broken.GetData(), broken.GetSize()), outSlope) ==
              TerrainFieldStatus::NonFiniteInput);
        CHECK(TryComputeTerrainSlope({ .Columns = 1, .Rows = 1, .SpacingXMetres = 1, .SpacingZMetres = 1 },
                                     BorrowedView<const float32>(elevation.GetData(), 1),
                                     BorrowedView<float32>(untouched.GetData(), 1)) == TerrainFieldStatus::InvalidGrid);
        for (usize sample = 0; sample < untouched.GetSize(); ++sample)
        {
            CHECK(untouched[sample] == -1.0F);
        }
    }
}

TEST_CASE("terrain slope preserves representable gradients across the float32 range", "[content][terrain]")
{
    constexpr uint32 COLUMNS = 3;
    constexpr uint32 ROWS = 2;
    constexpr float32 STEEP = 1.0e20F;
    constexpr float32 SHALLOW = 1.0e-25F;
    struct Plane final
    {
        float32 Rise;
        float32 Spacing;
        float32 Expected;
    };
    constexpr usize PLANE_COUNT = 3;
    constexpr StaticArray<Plane, PLANE_COUNT> PLANES{{
        { .Rise = STEEP, .Spacing = 1, .Expected = STEEP },
        { .Rise = SHALLOW, .Spacing = 1, .Expected = SHALLOW },
        { .Rise = LARGEST_FINITE, .Spacing = LARGEST_FINITE, .Expected = 1 },
    }};
    for (const Plane& plane : PLANES)
    {
        CAPTURE(plane.Rise, plane.Spacing);
        const TerrainFieldGrid grid
        {
            .Columns = COLUMNS,
            .Rows = ROWS,
            .SpacingXMetres = plane.Spacing,
            .SpacingZMetres = 1,
        };
        constexpr usize SAMPLES = static_cast<usize>(COLUMNS) * ROWS;
        const StaticArray<float32, SAMPLES> elevation{{-plane.Rise, 0, plane.Rise, -plane.Rise, 0, plane.Rise}};
        StaticArray<float32, SAMPLES> slope{};
        REQUIRE(TryComputeTerrainSlope(grid, elevation, slope) == TerrainFieldStatus::Success);
        for (const float32 value : slope)
        {
            CHECK(value == plane.Expected);
        }
    }
}

TEST_CASE("terrain slope rejects a final unrepresentable magnitude without publishing a prefix", "[content][terrain]")
{
    const TerrainFieldGrid grid
    {
        .Columns = 2,
        .Rows = 2,
        .SpacingXMetres = 1,
        .SpacingZMetres = 1,
    };
    // Only the final corner combines both large components.
    constexpr usize SAMPLES = 4;
    const StaticArray<float32, SAMPLES> elevation = {0, 0, 0, LARGEST_FINITE};
    StaticArray<float32, SAMPLES> slope = {-1, -1, -1, -1};
    CHECK(TryComputeTerrainSlope(grid, elevation, slope) == TerrainFieldStatus::InvalidArgument);
    for (const float32 value : slope)
    {
        CHECK(value == -1);
    }
}

TEST_CASE("terrain fields use each axis's spacing on rectangular cells", "[content][terrain]")
{
    constexpr float32 SPACING_X_METRES = 1;
    constexpr float32 SPACING_Z_METRES = 4;
    const TerrainFieldGrid grid
    {
        .Columns = TEST_COLUMNS,
        .Rows = TEST_ROWS,
        .SpacingXMetres = SPACING_X_METRES,
        .SpacingZMetres = SPACING_Z_METRES,
    };
    CHECK(GetTerrainSampleAreaSquareMetres(grid) == SPACING_X_METRES * SPACING_Z_METRES);
    // One metre of rise per sample on both axes.
    const Array<float32> elevation =
        MakeElevation(grid, [](uint32 x, uint32 z) { return static_cast<float32>(x + z); });

    Array<float32> slope(GetTerrainSampleCount(grid), -1.0F);
    REQUIRE(TryComputeTerrainSlope(grid,
                                   BorrowedView<const float32>(elevation.GetData(), elevation.GetSize()),
                                   BorrowedView<float32>(slope.GetData(), slope.GetSize())) ==
            TerrainFieldStatus::Success);
    const float32 gradientX = 1 / SPACING_X_METRES;
    const float32 gradientZ = 1 / SPACING_Z_METRES;
    CHECK(slope[GetTerrainSampleCount(grid) / 2] ==
          Catch::Approx(math::Sqrt(gradientX * gradientX + gradientZ * gradientZ)));

    // Per metre the drop toward -X (1 / 1) beats the diagonal (2 / sqrt(17)) and -Z (1 / 4); on square cells the
    // diagonal would win.
    Drainage drainage(GetTerrainSampleCount(grid));
    REQUIRE(drainage.Solve(grid, elevation) == TerrainFieldStatus::Success);
    CheckDrainageInvariants(grid, elevation, drainage);
    for (uint32 z = 1; z < grid.Rows; ++z)
    {
        for (uint32 x = 1; x < grid.Columns; ++x)
        {
            CHECK(drainage.Direction[z * grid.Columns + x] == TerrainFlowDirection::NegativeX);
        }
    }
    const TerrainFieldGrid square
    {
        .Columns = TEST_COLUMNS,
        .Rows = TEST_ROWS,
        .SpacingXMetres = SPACING_X_METRES,
        .SpacingZMetres = SPACING_X_METRES,
    };
    Drainage squareDrainage(GetTerrainSampleCount(square));
    REQUIRE(squareDrainage.Solve(square, elevation) == TerrainFieldStatus::Success);
    CHECK(squareDrainage.Direction[TEST_COLUMNS + 1] == TerrainFlowDirection::NegativeXNegativeZ);
}

TEST_CASE("terrain drainage on a tilted plane flows downhill to one edge", "[content][terrain]")
{
    const TerrainFieldGrid grid = MakeGrid();
    const Array<float32> elevation = MakeElevation(grid, [](uint32 x, uint32) { return static_cast<float32>(x); });
    Drainage drainage(GetTerrainSampleCount(grid));
    REQUIRE(drainage.Solve(grid, elevation) == TerrainFieldStatus::Success);
    CheckDrainageInvariants(grid, elevation, drainage);
    CHECK(drainage.Summary.FilledSamples == 0);
    CHECK(drainage.Summary.MaximumFillMetres == 0);
    CHECK(drainage.Summary.OutletSamples == TEST_ROWS);
    for (uint32 z = 0; z < grid.Rows; ++z)
    {
        CHECK(drainage.Direction[static_cast<usize>(z) * grid.Columns] == TerrainFlowDirection::Outlet);
        CHECK(drainage.Accumulation[static_cast<usize>(z) * grid.Columns] == TEST_COLUMNS);
        for (uint32 x = 1; x < grid.Columns; ++x)
        {
            CHECK(drainage.Direction[z * grid.Columns + x] == TerrainFlowDirection::NegativeX);
            CHECK(drainage.Accumulation[z * grid.Columns + x] == TEST_COLUMNS - x);
        }
    }
}

TEST_CASE("terrain drainage fills a bowl to its spill level", "[content][terrain]")
{
    const TerrainFieldGrid grid = MakeGrid();
    constexpr float32 RIM_METRES = 10;
    constexpr float32 SPILL_METRES = 4;
    constexpr float32 FLOOR_METRES = 1;
    const Array<float32> elevation = MakeElevation(grid, [&](uint32 x, uint32 z) {
        const bool isBorder = x == 0 || z == 0 || x + 1 == grid.Columns || z + 1 == grid.Rows;
        if (isBorder == true)
        {
            return x == grid.Columns / 2 && z == 0 ? SPILL_METRES : RIM_METRES;
        }
        return FLOOR_METRES;
    });
    Drainage drainage(GetTerrainSampleCount(grid));
    REQUIRE(drainage.Solve(grid, elevation) == TerrainFieldStatus::Success);
    CheckDrainageInvariants(grid, elevation, drainage);
    CHECK(drainage.Summary.FilledSamples == static_cast<usize>(TEST_COLUMNS - 2) * (TEST_ROWS - 2));
    CHECK(drainage.Summary.MaximumFillMetres == Catch::Approx(SPILL_METRES - FLOOR_METRES));
    for (uint32 z = 1; z + 1 < grid.Rows; ++z)
    {
        for (uint32 x = 1; x + 1 < grid.Columns; ++x)
        {
            CHECK(drainage.Filled[z * grid.Columns + x] == SPILL_METRES);
        }
    }
    // The rim drains into the lake and the lake leaves through the spill, the only outlet.
    const uint32 spill = grid.Columns / 2;
    CHECK(drainage.Summary.OutletSamples == 1);
    CHECK(drainage.Direction[spill] == TerrainFlowDirection::Outlet);
    CHECK(drainage.Accumulation[spill] == GetTerrainSampleCount(grid));
}

TEST_CASE("declared outlets drain the whole domain through themselves", "[content][terrain]")
{
    const TerrainFieldGrid grid = MakeGrid();
    // The plane falls towards x = 0, away from the only outlet at the far corner.
    const Array<float32> elevation = MakeElevation(grid, [](uint32 x, uint32) { return static_cast<float32>(x); });
    const usize samples = GetTerrainSampleCount(grid);
    const uint32 outlet = grid.Columns - 1;
    Drainage drainage(samples);
    const auto solve = [&](BorrowedView<const uint32> outlets) -> TerrainFieldStatus {
        return TryComputeTerrainOutletDrainage(grid,
                                               {elevation.GetData(), elevation.GetSize()},
                                               outlets,
                                               {},
                                               {drainage.Filled.GetData(), samples},
                                               {drainage.Direction.GetData(), samples},
                                               {drainage.Accumulation.GetData(), samples},
                                               drainage.Summary);
    };
    REQUIRE(solve({&outlet, 1}) == TerrainFieldStatus::Success);
    CHECK(drainage.Summary.OutletSamples == 1);
    CHECK(drainage.Direction[outlet] == TerrainFlowDirection::Outlet);
    CHECK(drainage.Accumulation[outlet] == samples);
    CHECK(drainage.Filled[0] == elevation[outlet]);

    // A refused outlet list leaves the last solve in place.
    const uint32 interior = grid.Columns + 1;
    CHECK(solve({&interior, 1}) == TerrainFieldStatus::InvalidArgument);
    const uint32 outside = static_cast<uint32>(samples);
    CHECK(solve({&outside, 1}) == TerrainFieldStatus::InvalidArgument);
    const StaticArray<uint32, 2> repeated = {outlet, outlet};
    CHECK(solve({repeated.GetData(), repeated.GetSize()}) == TerrainFieldStatus::InvalidArgument);
    CHECK(drainage.Accumulation[outlet] == samples);

    // No declared outlet opens the whole border, exactly as the original drainage does.
    REQUIRE(solve({}) == TerrainFieldStatus::Success);
    Drainage original(samples);
    REQUIRE(original.Solve(grid, elevation) == TerrainFieldStatus::Success);
    CHECK(drainage.Summary.OutletSamples == original.Summary.OutletSamples);
    for (usize sample = 0; sample < samples; ++sample)
    {
        CHECK(drainage.Filled[sample] == original.Filled[sample]);
        CHECK(drainage.Direction[sample] == original.Direction[sample]);
        CHECK(drainage.Accumulation[sample] == original.Accumulation[sample]);
    }
}

TEST_CASE("terrain drainage routes a flat domain without cycles", "[content][terrain]")
{
    const TerrainFieldGrid grid = MakeGrid();
    const Array<float32> elevation = MakeElevation(grid, [](uint32, uint32) { return 3.0F; });
    Drainage drainage(GetTerrainSampleCount(grid));
    REQUIRE(drainage.Solve(grid, elevation) == TerrainFieldStatus::Success);
    CheckDrainageInvariants(grid, elevation, drainage);
    CHECK(drainage.Summary.FilledSamples == 0);
    // Every border sample is its own outlet on a flat domain.
    CHECK(drainage.Summary.OutletSamples == 2 * TEST_COLUMNS + 2 * (TEST_ROWS - 2));
}

TEST_CASE("terrain drainage splits a saddle between two basins", "[content][terrain]")
{
    const TerrainFieldGrid grid = MakeGrid();
    const uint32 ridge = grid.Columns / 2;
    const Array<float32> elevation = MakeElevation(grid, [&](uint32 x, uint32) {
        const uint32 distance = x > ridge ? x - ridge : ridge - x;
        return static_cast<float32>(ridge - distance);
    });
    Drainage drainage(GetTerrainSampleCount(grid));
    REQUIRE(drainage.Solve(grid, elevation) == TerrainFieldStatus::Success);
    CheckDrainageInvariants(grid, elevation, drainage);
    uint64 west = 0;
    uint64 east = 0;
    for (uint32 z = 0; z < grid.Rows; ++z)
    {
        west += drainage.Accumulation[static_cast<usize>(z) * grid.Columns];
        east += drainage.Accumulation[z * grid.Columns + grid.Columns - 1];
    }
    // The ridge samples tie between -X and +X and resolve to the first direction in enum order (+X).
    CHECK(east == west + TEST_ROWS);
    CHECK(east + west == GetTerrainSampleCount(grid));
}

TEST_CASE("terrain drainage of a noisy surface is conservative and reproducible", "[content][terrain]")
{
    constexpr uint32 NOISY_COLUMNS = 33;
    constexpr uint32 NOISY_ROWS = 25;
    constexpr uint32 NOISE_DOMAIN = 5;
    constexpr float32 NOISE_SCALE = 1.0F / 4294967296.0F;
    const TerrainFieldGrid grid
    {
        .Columns = NOISY_COLUMNS,
        .Rows = NOISY_ROWS,
        .SpacingXMetres = 1,
        .SpacingZMetres = 1,
    };
    math::RandomKey key;
    REQUIRE(math::TryMakeRandomKey(3, NOISE_DOMAIN, key) == math::MathStatus::Success);
    const Array<float32> elevation = MakeElevation(grid, [&](uint32 x, uint32 z) {
        const uint64 scope = (static_cast<uint64>(x) << 32U) | z;
        return static_cast<float32>(math::SampleUInt32(key, { .Scope = scope, .Event = 0 })) * NOISE_SCALE;
    });
    Drainage first(GetTerrainSampleCount(grid));
    Drainage second(GetTerrainSampleCount(grid));
    REQUIRE(first.Solve(grid, elevation) == TerrainFieldStatus::Success);
    REQUIRE(second.Solve(grid, elevation) == TerrainFieldStatus::Success);
    CheckDrainageInvariants(grid, elevation, first);
    CHECK(first.Summary.FilledSamples > 0);
    for (usize sample = 0; sample < GetTerrainSampleCount(grid); ++sample)
    {
        CHECK(first.Filled[sample] == second.Filled[sample]);
        CHECK(first.Direction[sample] == second.Direction[sample]);
        CHECK(first.Accumulation[sample] == second.Accumulation[sample]);
    }
}

TEST_CASE("terrain drainage failures preserve the outputs", "[content][terrain]")
{
    const TerrainFieldGrid grid = MakeGrid();
    Array<float32> elevation = MakeElevation(grid, [](uint32 x, uint32) { return static_cast<float32>(x); });
    Drainage drainage(GetTerrainSampleCount(grid));
    drainage.Accumulation[0] = 77;
    CHECK(TryComputeTerrainDrainage({ .Columns = 1, .Rows = 2, .SpacingXMetres = 1, .SpacingZMetres = 1 },
                                    BorrowedView<const float32>(elevation.GetData(), 2),
                                    BorrowedView<float32>(drainage.Filled.GetData(), 2),
                                    BorrowedView<TerrainFlowDirection>(drainage.Direction.GetData(), 2),
                                    BorrowedView<uint32>(drainage.Accumulation.GetData(), 2),
                                    drainage.Summary) == TerrainFieldStatus::InvalidGrid);
    CHECK(TryComputeTerrainDrainage(
              grid,
              BorrowedView<const float32>(elevation.GetData(), elevation.GetSize()),
              BorrowedView<float32>(drainage.Filled.GetData(), 2),
              BorrowedView<TerrainFlowDirection>(drainage.Direction.GetData(), drainage.Direction.GetSize()),
              BorrowedView<uint32>(drainage.Accumulation.GetData(), drainage.Accumulation.GetSize()),
              drainage.Summary) == TerrainFieldStatus::InvalidStorage);
    elevation[5] = MakeNonFinite();
    CHECK(drainage.Solve(grid, elevation) == TerrainFieldStatus::NonFiniteInput);
    CHECK(drainage.Accumulation[0] == 77);
    CHECK(drainage.Filled[0] == 0);
    CHECK(drainage.Summary.OutletSamples == 0);
}

TEST_CASE("terrain wetness grows with catchment and falls with slope", "[content][terrain]")
{
    const TerrainFieldGrid grid{ .Columns = 4, .Rows = 2, .SpacingXMetres = 1, .SpacingZMetres = 1 };
    const Array<float32> slope{0.0F, 0.5F, 0.0F, 0.5F, 0.0F, 0.0F, 0.0F, 0.0F};
    const Array<uint32> accumulation{1U, 1U, 1000U, 1000U, 1U, 1U, 1U, 1U};
    Array<float32> wetness(GetTerrainSampleCount(grid), -1.0F);
    const TerrainWetnessParameters parameters;
    REQUIRE(TryComputeTerrainWetness(grid,
                                     BorrowedView<const float32>(slope.GetData(), slope.GetSize()),
                                     BorrowedView<const uint32>(accumulation.GetData(), accumulation.GetSize()),
                                     parameters,
                                     BorrowedView<float32>(wetness.GetData(), wetness.GetSize())) ==
            TerrainFieldStatus::Success);
    for (usize sample = 0; sample < wetness.GetSize(); ++sample)
    {
        CHECK(wetness[sample] >= 0);
        CHECK(wetness[sample] <= 1);
    }
    CHECK(wetness[2] > wetness[0]);
    CHECK(wetness[1] < wetness[0]);
    CHECK(wetness[3] < wetness[2]);
    // ln(1 / 0.001) = 6.9 lies between the default bounds 2 and 12.
    const float64 expectedIndex = math::Log(1.0 / static_cast<float64>(parameters.MinimumSlope));
    const float64 expectedWetness =
        (expectedIndex - static_cast<float64>(parameters.MinimumIndex)) /
        (static_cast<float64>(parameters.MaximumIndex) - static_cast<float64>(parameters.MinimumIndex));
    CHECK(static_cast<float64>(wetness[0]) == Catch::Approx(expectedWetness));

    SECTION("parameter and input failures preserve the output")
    {
        Array<float32> untouched(GetTerrainSampleCount(grid), -1.0F);
        const BorrowedView<float32> outWetness(untouched.GetData(), untouched.GetSize());
        const BorrowedView<const float32> slopeView(slope.GetData(), slope.GetSize());
        const BorrowedView<const uint32> accumulationView(accumulation.GetData(), accumulation.GetSize());
        TerrainWetnessParameters reversed = parameters;
        reversed.MaximumIndex = reversed.MinimumIndex;
        CHECK(TryComputeTerrainWetness(grid, slopeView, accumulationView, reversed, outWetness) ==
              TerrainFieldStatus::InvalidArgument);
        TerrainWetnessParameters zeroSlope = parameters;
        zeroSlope.MinimumSlope = 0;
        CHECK(TryComputeTerrainWetness(grid, slopeView, accumulationView, zeroSlope, outWetness) ==
              TerrainFieldStatus::InvalidArgument);
        const Array<uint32> emptyCatchment{0U, 1U, 1U, 1U, 1U, 1U, 1U, 1U};
        CHECK(TryComputeTerrainWetness(grid,
                                       slopeView,
                                       BorrowedView<const uint32>(emptyCatchment.GetData(), emptyCatchment.GetSize()),
                                       parameters,
                                       outWetness) == TerrainFieldStatus::InvalidArgument);
        CHECK(TryComputeTerrainWetness(grid,
                                       BorrowedView<const float32>(slope.GetData(), 2),
                                       accumulationView,
                                       parameters,
                                       outWetness) == TerrainFieldStatus::InvalidStorage);
        for (usize sample = 0; sample < untouched.GetSize(); ++sample)
        {
            CHECK(untouched[sample] == -1.0F);
        }
    }
}

TEST_CASE("terrain field metrics survive float32 cell area overflow and underflow", "[content][terrain]")
{
    const auto checkSpacing = [](float32 spacing, float32 expectedWetness) {
        const TerrainFieldGrid grid
        {
            .Columns = 2,
            .Rows = 2,
            .SpacingXMetres = spacing,
            .SpacingZMetres = spacing,
        };
        const Array<float32> elevation{0, 1, 0, 1};
        Drainage drainage(GetTerrainSampleCount(grid));
        REQUIRE(drainage.Solve(grid, elevation) == TerrainFieldStatus::Success);
        CHECK(drainage.Direction[1] == TerrainFlowDirection::NegativeX);
        CHECK(drainage.Direction[3] == TerrainFlowDirection::NegativeX);
        constexpr usize SAMPLES = 4;
        const StaticArray<float32, SAMPLES> slope = {1, 1, 1, 1};
        StaticArray<float32, SAMPLES> wetness{};
        REQUIRE(TryComputeTerrainWetness(grid, slope, {drainage.Accumulation.GetData(), SAMPLES}, {}, wetness) ==
                TerrainFieldStatus::Success);
        for (const float32 value : wetness)
        {
            CHECK(value == expectedWetness);
        }
    };
    checkSpacing(1.0e20F, 1);
    checkSpacing(1.0e-25F, 0);
}

TEST_CASE("terrain drainage rejects an unrepresentable fill before publishing any field", "[content][terrain]")
{
    const TerrainFieldGrid grid = MakeGrid();
    Array<float32> elevation(GetTerrainSampleCount(grid), LARGEST_FINITE);
    elevation[TEST_COLUMNS + 1] = -LARGEST_FINITE;
    Drainage drainage(GetTerrainSampleCount(grid));
    drainage.Summary.OutletSamples = 1;
    CHECK(drainage.Solve(grid, elevation) == TerrainFieldStatus::InvalidArgument);
    CHECK(drainage.Summary.OutletSamples == 1);
    CHECK(drainage.Filled[0] == 0);
    CHECK(drainage.Accumulation[0] == 0);
    CHECK(drainage.Direction[0] == TerrainFlowDirection::Outlet);
}

TEST_CASE("terrain drainage distinguishes a diagonal drop rounded to a tie in float32", "[content][terrain]")
{
    const TerrainFieldGrid grid{ .Columns = 2, .Rows = 2, .SpacingXMetres = 1, .SpacingZMetres = 1 };
    // The represented depth is just above sqrt(2) - 1. The diagonal beats the unit eastward drop.
    constexpr float32 DIAGONAL_DEPTH = 0.41421357F;
    const Array<float32> elevation{1, 0, 1, -DIAGONAL_DEPTH};
    Drainage drainage(GetTerrainSampleCount(grid));
    REQUIRE(drainage.Solve(grid, elevation) == TerrainFieldStatus::Success);
    CHECK(drainage.Direction[0] == TerrainFlowDirection::PositiveXPositiveZ);
}

TEST_CASE("terrain aspect pins compass orientation on cardinal and diagonal ramps at two spacings",
          "[content][terrain]")
{
    struct RampCase final
    {
        float32 GradientX = 0;
        float32 GradientZ = 0;
        float64 ExpectedRadians = 0;
        float64 ExpectedDirectionX = 0;
        float64 ExpectedDirectionZ = 0;
    };
    const StaticArray<RampCase, 6> cases = {
        // North-facing (-Z downhill): h increases with +Z
        RampCase
        {
            .GradientX = 0.0F,
            .GradientZ = 0.5F,
            .ExpectedRadians = 0.0,
            .ExpectedDirectionX = 0.0,
            .ExpectedDirectionZ = -1.0,
        },
        // East-facing (+X downhill): h decreases with +X
        RampCase
        {
            .GradientX = -0.5F,
            .GradientZ = 0.0F,
            .ExpectedRadians = math::kHalfPi,
            .ExpectedDirectionX = 1.0,
            .ExpectedDirectionZ = 0.0,
        },
        // South-facing (+Z downhill): h decreases with +Z
        RampCase
        {
            .GradientX = 0.0F,
            .GradientZ = -0.5F,
            .ExpectedRadians = math::kPi,
            .ExpectedDirectionX = 0.0,
            .ExpectedDirectionZ = 1.0,
        },
        // West-facing (-X downhill): h increases with +X
        RampCase
        {
            .GradientX = 0.5F,
            .GradientZ = 0.0F,
            .ExpectedRadians = 1.5 * math::kPi,
            .ExpectedDirectionX = -1.0,
            .ExpectedDirectionZ = 0.0,
        },
        // North-East downhill (+X, -Z): h decreases with +X and increases with +Z
        RampCase
        {
            .GradientX = -0.4F,
            .GradientZ = 0.4F,
            .ExpectedRadians = 0.25 * math::kPi,
            .ExpectedDirectionX = math::Sqrt(0.5),
            .ExpectedDirectionZ = -math::Sqrt(0.5),
        },
        // South-West downhill (-X, +Z): h increases with +X and decreases with +Z
        RampCase
        {
            .GradientX = 0.4F,
            .GradientZ = -0.4F,
            .ExpectedRadians = 1.25 * math::kPi,
            .ExpectedDirectionX = -math::Sqrt(0.5),
            .ExpectedDirectionZ = math::Sqrt(0.5),
        },
    };

    const StaticArray<TerrainFieldGrid, 2> grids = {
        TerrainFieldGrid{ .Columns = 7, .Rows = 7, .SpacingXMetres = 1.0F, .SpacingZMetres = 1.0F },
        TerrainFieldGrid{ .Columns = 7, .Rows = 7, .SpacingXMetres = 4.0F, .SpacingZMetres = 2.5F },
    };

    for (const TerrainFieldGrid& grid : grids)
    {
        for (const RampCase& ramp : cases)
        {
            const Array<float32> elevation = MakeElevation(grid, [&](uint32 x, uint32 z) {
                return (ramp.GradientX * static_cast<float32>(x) * grid.SpacingXMetres) +
                       (ramp.GradientZ * static_cast<float32>(z) * grid.SpacingZMetres);
            });
            Array<TerrainAspectSample> aspect(GetTerrainSampleCount(grid));
            REQUIRE(TryComputeTerrainAspect(grid, elevation.AsView(), {}, aspect.AsView()) ==
                    TerrainFieldStatus::Success);
            for (const TerrainAspectSample& sample : aspect)
            {
                REQUIRE(sample.IsDefined == true);
                CHECK(static_cast<float64>(sample.Radians) == Catch::Approx(ramp.ExpectedRadians).margin(1.0e-5));
                const ludus::foundation::math::Vector3d direction =
                    ComputeTerrainCompassDirectionWorld(static_cast<float64>(sample.Radians));
                CHECK(direction.X == Catch::Approx(ramp.ExpectedDirectionX).margin(1.0e-5));
                CHECK(direction.Y == 0.0);
                CHECK(direction.Z == Catch::Approx(ramp.ExpectedDirectionZ).margin(1.0e-5));
            }
        }
    }
}

TEST_CASE("terrain aspect is explicitly undefined on flat ground", "[content][terrain]")
{
    const TerrainFieldGrid grid = MakeGrid();
    const Array<float32> elevation(GetTerrainSampleCount(grid), 42.0F);
    Array<TerrainAspectSample> aspect(GetTerrainSampleCount(grid));
    REQUIRE(TryComputeTerrainAspect(grid, elevation.AsView(), {}, aspect.AsView()) == TerrainFieldStatus::Success);
    for (const TerrainAspectSample& sample : aspect)
    {
        CHECK(sample.IsDefined == false);
        CHECK(sample.Radians == 0.0F);
    }

    // Slope below custom threshold is also flat; above threshold is defined.
    const Array<float32> gentleSlope =
        MakeElevation(grid, [&](uint32 x, uint32) { return -0.01F * static_cast<float32>(x) * grid.SpacingXMetres; });
    REQUIRE(TryComputeTerrainAspect(grid, gentleSlope.AsView(), { .MinimumSlope = 0.02F }, aspect.AsView()) ==
            TerrainFieldStatus::Success);
    CHECK(aspect[0].IsDefined == false);
    REQUIRE(TryComputeTerrainAspect(grid, gentleSlope.AsView(), { .MinimumSlope = 0.005F }, aspect.AsView()) ==
            TerrainFieldStatus::Success);
    CHECK(aspect[0].IsDefined == true);
    CHECK(static_cast<float64>(aspect[0].Radians) == Catch::Approx(math::kHalfPi).margin(1.0e-5));
}

TEST_CASE("terrain curvature matches closed-form geometry on plane, ridge, gully and dome at two spacings",
          "[content][terrain]")
{
    const StaticArray<float32, 2> spacings = {1.0F, 4.0F};
    for (const float32 spacing : spacings)
    {
        const TerrainFieldGrid grid
        {
            .Columns = 9,
            .Rows = 9,
            .SpacingXMetres = spacing,
            .SpacingZMetres = spacing,
        };
        const usize samples = GetTerrainSampleCount(grid);
        Array<TerrainCurvatureSample> curvature(samples);

        // Tilted plane has zero curvature everywhere, including domain borders.
        const Array<float32> plane = MakeElevation(grid, [&](uint32 x, uint32 z) {
            return (0.3F * static_cast<float32>(x) * spacing) - (0.2F * static_cast<float32>(z) * spacing) + 10.0F;
        });
        REQUIRE(TryComputeTerrainCurvature(grid, plane.AsView(), {}, curvature.AsView()) ==
                TerrainFieldStatus::Success);
        for (const TerrainCurvatureSample& sample : curvature)
        {
            CHECK(sample.MeanPerMetre == Catch::Approx(0.0F).margin(1.0e-5F));
            CHECK(sample.ProfilePerMetre == Catch::Approx(0.0F).margin(1.0e-5F));
            CHECK(sample.TangentialPerMetre == Catch::Approx(0.0F).margin(1.0e-5F));
        }

        // Parabolic ridge h(x, z) = 50 - a * (x - x0)^2 (convex upward: positive curvature).
        constexpr float64 COEFFICIENT = 0.02;
        const float64 centerX = 4.0 * static_cast<float64>(spacing);
        const Array<float32> ridge = MakeElevation(grid, [&](uint32 x, uint32) {
            const float64 dx = (static_cast<float64>(x) * static_cast<float64>(spacing)) - centerX;
            return static_cast<float32>(50.0 - (COEFFICIENT * dx * dx));
        });
        REQUIRE(TryComputeTerrainCurvature(grid, ridge.AsView(), {}, curvature.AsView()) ==
                TerrainFieldStatus::Success);
        for (uint32 x = 1; x + 1 < grid.Columns; ++x)
        {
            const TerrainCurvatureSample& sample = curvature[(4U * grid.Columns) + x];
            const float64 dx = (static_cast<float64>(x) * static_cast<float64>(spacing)) - centerX;
            const float64 slope = -2.0 * COEFFICIENT * dx;
            const float64 normalLength = math::Sqrt(1.0 + (slope * slope));
            const float64 normalLengthCubed = (1.0 + (slope * slope)) * normalLength;
            const float64 expectedMean = COEFFICIENT / normalLengthCubed;
            CHECK(static_cast<float64>(sample.MeanPerMetre) == Catch::Approx(expectedMean).margin(1.0e-4));
            if (x == 4)
            {
                CHECK(sample.ProfilePerMetre == 0.0F);
                CHECK(sample.TangentialPerMetre == 0.0F);
            }
            else
            {
                const float64 expectedProfile = (2.0 * COEFFICIENT) / normalLengthCubed;
                CHECK(static_cast<float64>(sample.ProfilePerMetre) == Catch::Approx(expectedProfile).margin(1.0e-4));
                CHECK(sample.TangentialPerMetre == Catch::Approx(0.0F).margin(1.0e-5F));
                CHECK(static_cast<float64>(sample.MeanPerMetre) ==
                      Catch::Approx(0.5 * (static_cast<float64>(sample.ProfilePerMetre) +
                                           static_cast<float64>(sample.TangentialPerMetre)))
                          .margin(1.0e-5));
            }
        }

        // Parabolic gully h(x, z) = a * (x - x0)^2 (concave upward: negative curvature).
        const Array<float32> gully = MakeElevation(grid, [&](uint32 x, uint32) {
            const float64 dx = (static_cast<float64>(x) * static_cast<float64>(spacing)) - centerX;
            return static_cast<float32>(COEFFICIENT * dx * dx);
        });
        REQUIRE(TryComputeTerrainCurvature(grid, gully.AsView(), {}, curvature.AsView()) ==
                TerrainFieldStatus::Success);
        CHECK(curvature[(4U * grid.Columns) + 4U].MeanPerMetre < 0.0F);
        CHECK(curvature[(4U * grid.Columns) + 2U].ProfilePerMetre < 0.0F);
    }
}

TEST_CASE("terrain local relief distinguishes relative prominence from absolute elevation", "[content][terrain]")
{
    const TerrainFieldGrid grid{ .Columns = 9, .Rows = 9, .SpacingXMetres = 2.0F, .SpacingZMetres = 2.0F };
    const Array<float32> baseRidge = MakeElevation(grid, [&](uint32 x, uint32) {
        const float32 distance = math::Abs(static_cast<float32>(x) - 4.0F) * grid.SpacingXMetres;
        return 10.0F - distance;
    });
    const Array<float32> shiftedRidge =
        MakeElevation(grid, [&](uint32 x, uint32 z) { return baseRidge[(z * grid.Columns) + x] + 1500.0F; });

    const TerrainLocalReliefParameters parameters{ .RadiusMetres = 4.0F };
    Array<TerrainLocalReliefSample> baseRelief(GetTerrainSampleCount(grid));
    Array<TerrainLocalReliefSample> shiftedRelief(GetTerrainSampleCount(grid));
    REQUIRE(TryComputeTerrainLocalRelief(grid, baseRidge.AsView(), parameters, baseRelief.AsView()) ==
            TerrainFieldStatus::Success);
    REQUIRE(TryComputeTerrainLocalRelief(grid, shiftedRidge.AsView(), parameters, shiftedRelief.AsView()) ==
            TerrainFieldStatus::Success);

    const usize crestIndex = (4U * grid.Columns) + 4U;
    CHECK(baseRelief[crestIndex].RelativeElevationMetres > 0.0F);
    CHECK(baseRelief[crestIndex].ElevationSpanMetres == Catch::Approx(4.0F).margin(1.0e-4F));
    // Constant datum offset leaves local relief unchanged.
    for (usize index = 0; index < baseRelief.GetSize(); ++index)
    {
        CHECK(shiftedRelief[index].RelativeElevationMetres ==
              Catch::Approx(baseRelief[index].RelativeElevationMetres).margin(1.0e-3F));
        CHECK(shiftedRelief[index].ElevationSpanMetres ==
              Catch::Approx(baseRelief[index].ElevationSpanMetres).margin(1.0e-3F));
    }

    // Interior of a tilted plane has zero relative elevation over a symmetric disk.
    const Array<float32> plane = MakeElevation(grid, [&](uint32 x, uint32 z) {
        return (0.5F * static_cast<float32>(x) * grid.SpacingXMetres) -
               (0.25F * static_cast<float32>(z) * grid.SpacingZMetres);
    });
    Array<TerrainLocalReliefSample> planeRelief(GetTerrainSampleCount(grid));
    REQUIRE(TryComputeTerrainLocalRelief(grid, plane.AsView(), parameters, planeRelief.AsView()) ==
            TerrainFieldStatus::Success);
    CHECK(planeRelief[crestIndex].RelativeElevationMetres == Catch::Approx(0.0F).margin(1.0e-5F));
}

TEST_CASE("terrain reference exposure distinguishes sun-facing, flat, lee and horizon-occluded ground",
          "[content][terrain]")
{
    const TerrainFieldGrid grid{ .Columns = 9, .Rows = 9, .SpacingXMetres = 2.0F, .SpacingZMetres = 2.0F };
    const usize center = (4U * grid.Columns) + 4U;
    const TerrainExposureParameters southSun
    {
        .AzimuthRadians = math::kPiF,
        .ElevationRadians = math::kHalfPiF * 0.5F,
        .HorizonSearchDistanceMetres = 0.0F,
    };

    const Array<float32> flat(GetTerrainSampleCount(grid), 5.0F);
    const Array<float32> southFacing =
        MakeElevation(grid, [&](uint32, uint32 z) { return -0.5F * static_cast<float32>(z) * grid.SpacingZMetres; });
    const Array<float32> northFacing =
        MakeElevation(grid, [&](uint32, uint32 z) { return 0.5F * static_cast<float32>(z) * grid.SpacingZMetres; });

    Array<float32> flatExposure(GetTerrainSampleCount(grid));
    Array<float32> southExposure(GetTerrainSampleCount(grid));
    Array<float32> northExposure(GetTerrainSampleCount(grid));
    REQUIRE(TryComputeTerrainExposure(grid, flat.AsView(), southSun, flatExposure.AsView()) ==
            TerrainFieldStatus::Success);
    REQUIRE(TryComputeTerrainExposure(grid, southFacing.AsView(), southSun, southExposure.AsView()) ==
            TerrainFieldStatus::Success);
    REQUIRE(TryComputeTerrainExposure(grid, northFacing.AsView(), southSun, northExposure.AsView()) ==
            TerrainFieldStatus::Success);

    const float64 expectedFlat = math::Sin(static_cast<float64>(southSun.ElevationRadians));
    CHECK(static_cast<float64>(flatExposure[center]) == Catch::Approx(expectedFlat).margin(1.0e-5));
    CHECK(southExposure[center] > flatExposure[center]);
    CHECK(flatExposure[center] > northExposure[center]);

    // Adding a tall wall to the South (+Z) occludes the valley floor when static horizon search is enabled.
    Array<float32> walledValley(GetTerrainSampleCount(grid), 0.0F);
    for (uint32 x = 0; x < grid.Columns; ++x)
    {
        walledValley[(6U * grid.Columns) + x] = 20.0F;
    }
    const TerrainExposureParameters withHorizon
    {
        .AzimuthRadians = math::kPiF,
        .ElevationRadians = math::kHalfPiF * 0.5F,
        .HorizonSearchDistanceMetres = 10.0F,
    };
    Array<float32> occludedExposure(GetTerrainSampleCount(grid));
    REQUIRE(TryComputeTerrainExposure(grid, walledValley.AsView(), withHorizon, occludedExposure.AsView()) ==
            TerrainFieldStatus::Success);
    CHECK(occludedExposure[center] == 0.0F);
    CHECK(occludedExposure[(6U * grid.Columns) + 4U] > 0.0F);

    // Overhead sun (pi/2) is accepted and gives exposure 1 on flat ground.
    const TerrainExposureParameters zenith
    {
        .AzimuthRadians = 0.0F,
        .ElevationRadians = math::kHalfPiF,
        .HorizonSearchDistanceMetres = 10.0F,
    };
    Array<float32> zenithExposure(GetTerrainSampleCount(grid));
    REQUIRE(TryComputeTerrainExposure(grid, flat.AsView(), zenith, zenithExposure.AsView()) ==
            TerrainFieldStatus::Success);
    CHECK(zenithExposure[center] == Catch::Approx(1.0F).margin(1.0e-5F));
}

TEST_CASE("terrain attribute kernels validate arguments and preserve outputs on failure", "[content][terrain]")
{
    const TerrainFieldGrid grid = MakeGrid();
    const Array<float32> elevation(GetTerrainSampleCount(grid), 1.0F);

    Array<TerrainAspectSample> aspect(GetTerrainSampleCount(grid), { .Radians = 2.0F, .IsDefined = true });
    CHECK(TryComputeTerrainAspect(grid, elevation.AsView(), { .MinimumSlope = -0.1F }, aspect.AsView()) ==
          TerrainFieldStatus::InvalidArgument);
    CHECK(aspect[0].Radians == 2.0F);
    CHECK(aspect[0].IsDefined == true);

    Array<TerrainCurvatureSample> curvature(
        GetTerrainSampleCount(grid),
        { .MeanPerMetre = 3.0F, .ProfilePerMetre = 4.0F, .TangentialPerMetre = 5.0F });
    CHECK(TryComputeTerrainCurvature(grid,
                                     elevation.AsView(),
                                     {
                                         .MinimumSlope = MakeNonFinite(),
                                     },
                                     curvature.AsView()) == TerrainFieldStatus::NonFiniteInput);
    CHECK(curvature[0].MeanPerMetre == 3.0F);

    Array<TerrainLocalReliefSample> relief(GetTerrainSampleCount(grid),
                                           { .RelativeElevationMetres = 7.0F, .ElevationSpanMetres = 8.0F });
    CHECK(TryComputeTerrainLocalRelief(grid, elevation.AsView(), { .RadiusMetres = 0.0F }, relief.AsView()) ==
          TerrainFieldStatus::InvalidArgument);
    CHECK(TryComputeTerrainLocalRelief(grid, elevation.AsView(), { .RadiusMetres = 1000.0F }, relief.AsView()) ==
          TerrainFieldStatus::InvalidArgument);
    CHECK(relief[0].RelativeElevationMetres == 7.0F);

    Array<float32> exposure(GetTerrainSampleCount(grid), 0.75F);
    CHECK(TryComputeTerrainExposure(
              grid,
              elevation.AsView(),
              { .AzimuthRadians = 0.0F, .ElevationRadians = -0.1F, .HorizonSearchDistanceMetres = 0.0F },
              exposure.AsView()) == TerrainFieldStatus::InvalidArgument);
    CHECK(TryComputeTerrainExposure(grid,
                                    elevation.AsView(),
                                    {
                                        .AzimuthRadians = 0.0F,
                                        .ElevationRadians = 0.5F,
                                        .HorizonSearchDistanceMetres = 1000.0F,
                                    },
                                    exposure.AsView()) == TerrainFieldStatus::InvalidArgument);
    CHECK(exposure[0] == 0.75F);
}
