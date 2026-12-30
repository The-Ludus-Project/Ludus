#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/terrain/regional_terrain.h>
#include <ludus/physics/collision/queries.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <limits>

namespace
{
using namespace ludus::foundation;
using namespace ludus::gameplay::terrain;
namespace surface = ludus::content::terrain;
namespace collision = ludus::physics::collision;

constexpr float32 FINE_SPACING_METRES = 1.0F;
constexpr float32 COARSE_SPACING_METRES = 10.0F;
constexpr uint32 FINE_PAGES_PER_SIDE = 2;
constexpr uint32 FINE_CELLS_PER_PAGE = 20;
constexpr uint32 FINE_SAMPLES_PER_SIDE = (FINE_PAGES_PER_SIDE * FINE_CELLS_PER_PAGE) + 1;
constexpr uint32 COARSE_PAGES_PER_SIDE = 2;
constexpr uint32 COARSE_CELLS_PER_PAGE = 10;
constexpr uint32 COARSE_SAMPLES_PER_SIDE = (COARSE_PAGES_PER_SIDE * COARSE_CELLS_PER_PAGE) + 1;
constexpr uint32 OUTER_FIRST = 7;
constexpr uint32 OUTER_LAST = 13;
constexpr float32 HEIGHT_QUANTUM_METRES = 1.0F / 1024.0F;
constexpr float64 COARSE_HIDDEN_SPIKE_METRES = 150.0;
constexpr usize RAY_CELL_BUDGET = 4096;

struct CookedPair final
{
    surface::TerrainCookedRevision Fine;
    surface::TerrainCookedRevision Coarse;
};

[[nodiscard]] float64 EvaluatePlaneHeight(float64 xMetres, float64 zMetres) noexcept
{
    return (xMetres - zMetres) * 0.25;
}

[[nodiscard]] CookedPair CookSyntheticPair(bool hasHiddenCoarseSpike, bool hasFineRidge)
{
    CookedPair pair;
    const surface::TerrainFieldGrid fineGrid{FINE_SAMPLES_PER_SIDE,
                                             FINE_SAMPLES_PER_SIDE,
                                             FINE_SPACING_METRES,
                                             FINE_SPACING_METRES};
    Array<float32> fineHeights;
    REQUIRE(fineHeights.TryResize(surface::GetTerrainSampleCount(fineGrid)) == true);
    const int64 fineHalf = static_cast<int64>(FINE_SAMPLES_PER_SIDE / 2);
    for (uint32 row = 0; row < FINE_SAMPLES_PER_SIDE; ++row)
    {
        for (uint32 column = 0; column < FINE_SAMPLES_PER_SIDE; ++column)
        {
            const float64 xMetres =
                static_cast<float64>(static_cast<int64>(column) - fineHalf) * static_cast<float64>(FINE_SPACING_METRES);
            const float64 zMetres =
                static_cast<float64>(static_cast<int64>(row) - fineHalf) * static_cast<float64>(FINE_SPACING_METRES);
            float64 heightMetres = EvaluatePlaneHeight(xMetres, zMetres);
            if (hasFineRidge == true && column == FINE_SAMPLES_PER_SIDE / 2 && row == FINE_SAMPLES_PER_SIDE / 2)
            {
                heightMetres += 6.0;
            }
            fineHeights[(static_cast<usize>(row) * FINE_SAMPLES_PER_SIDE) + column] =
                static_cast<float32>(heightMetres);
        }
    }

    const surface::TerrainFieldGrid coarseGrid{COARSE_SAMPLES_PER_SIDE,
                                               COARSE_SAMPLES_PER_SIDE,
                                               COARSE_SPACING_METRES,
                                               COARSE_SPACING_METRES};
    Array<float32> coarseHeights;
    REQUIRE(coarseHeights.TryResize(surface::GetTerrainSampleCount(coarseGrid)) == true);
    const int64 coarseHalf = static_cast<int64>(COARSE_SAMPLES_PER_SIDE / 2);
    for (uint32 row = 0; row < COARSE_SAMPLES_PER_SIDE; ++row)
    {
        for (uint32 column = 0; column < COARSE_SAMPLES_PER_SIDE; ++column)
        {
            const float64 xMetres = static_cast<float64>(static_cast<int64>(column) - coarseHalf) *
                                    static_cast<float64>(COARSE_SPACING_METRES);
            const float64 zMetres = static_cast<float64>(static_cast<int64>(row) - coarseHalf) *
                                    static_cast<float64>(COARSE_SPACING_METRES);
            float64 heightMetres = EvaluatePlaneHeight(xMetres, zMetres);
            if (hasHiddenCoarseSpike == true && column > OUTER_FIRST && column < OUTER_LAST && row > OUTER_FIRST &&
                row < OUTER_LAST)
            {
                heightMetres += COARSE_HIDDEN_SPIKE_METRES;
            }
            coarseHeights[(static_cast<usize>(row) * COARSE_SAMPLES_PER_SIDE) + column] =
                static_cast<float32>(heightMetres);
        }
    }

    surface::TerrainRevisionLayout fineLayout;
    fineLayout.Revision = 1;
    fineLayout.RecipeVersion = 1;
    fineLayout.PagesX = FINE_PAGES_PER_SIDE;
    fineLayout.PagesZ = FINE_PAGES_PER_SIDE;
    fineLayout.CellsPerPage = FINE_CELLS_PER_PAGE;
    fineLayout.SpacingMetres = FINE_SPACING_METRES;
    fineLayout.Codec = { .Encoding = surface::TerrainHeightEncoding::Signed32, .QuantumMetres = HEIGHT_QUANTUM_METRES };
    REQUIRE(surface::TryCookTerrainRevision(fineLayout, fineGrid, fineHeights.AsView(), pair.Fine) ==
            surface::TerrainCookStatus::Success);

    surface::TerrainRevisionLayout coarseLayout;
    coarseLayout.Revision = 1;
    coarseLayout.RecipeVersion = 1;
    coarseLayout.PagesX = COARSE_PAGES_PER_SIDE;
    coarseLayout.PagesZ = COARSE_PAGES_PER_SIDE;
    coarseLayout.CellsPerPage = COARSE_CELLS_PER_PAGE;
    coarseLayout.SpacingMetres = COARSE_SPACING_METRES;
    coarseLayout.Codec =
    {
        .Encoding = surface::TerrainHeightEncoding::Signed32,
        .QuantumMetres = HEIGHT_QUANTUM_METRES,
    };
    REQUIRE(surface::TryCookTerrainRevision(coarseLayout, coarseGrid, coarseHeights.AsView(), pair.Coarse) ==
            surface::TerrainCookStatus::Success);
    return pair;
}

[[nodiscard]] RegionalTerrainSource MakeSource(const CookedPair& pair, RegionalTerrainRing ring) noexcept
{
    return
    {
        .FineManifestBytes = pair.Fine.GetManifestBytes(),
        .FinePagePackBytes = pair.Fine.GetPagePackBytes(),
        .CoarseManifestBytes = pair.Coarse.GetManifestBytes(),
        .CoarsePagePackBytes = pair.Coarse.GetPagePackBytes(),
        .Ring = ring,
    };
}
} // namespace

TEST_CASE("Regional terrain collision welds seams and never queries coarse beneath the fine patch",
          "[terrain][regional][collision]")
{
    const CookedPair pair = CookSyntheticPair(true, true);
    RegionalTerrainCollision regional;
    REQUIRE(regional.TryInitialize(MakeSource(pair, {OUTER_FIRST, OUTER_LAST})) == RegionalTerrainStatus::Success);
    REQUIRE(regional.IsInitialized() == true);

    const RegionalTerrainMetrics& metrics = regional.GetMetrics();
    CHECK(metrics.FineSamplesPerSide == FINE_SAMPLES_PER_SIDE);
    CHECK(metrics.CoarseSamplesPerSide == COARSE_SAMPLES_PER_SIDE);
    CHECK(metrics.FinePageCount == 4);
    CHECK(metrics.CoarsePageCount == 4);
    CHECK(metrics.StripTriangleCount == static_cast<usize>(4) * (static_cast<usize>(FINE_SAMPLES_PER_SIDE - 1) +
                                                                 static_cast<usize>(OUTER_LAST - OUTER_FIRST)));
    CHECK(metrics.FineHalfExtentMetres == Catch::Approx(20.0));
    CHECK(metrics.TransitionHalfExtentMetres == Catch::Approx(30.0));
    CHECK(metrics.CoarseHalfExtentMetres == Catch::Approx(100.0));

    // Fine centre hits the native 1 m ridge, never the +150 m spike hidden in the coarse revision.
    RegionalTerrainSample centerSample;
    REQUIRE(regional.TrySampleHeight(0.0, 0.0, centerSample) == RegionalTerrainStatus::Success);
    CHECK(centerSample.Zone == RegionalTerrainZone::Fine);
    CHECK(centerSample.HeightMetres == Catch::Approx(6.0).margin(1e-3));

    // Sample across fine -> strip -> coarse boundaries on all four cardinal directions.
    const float64 boundaryRadii[] = {19.99, 20.0, 20.01, 25.0, 29.99, 30.0, 30.01, 60.0};
    for (const float64 radius : boundaryRadii)
    {
        for (const float64 sign : {-1.0, 1.0})
        {
            RegionalTerrainSample sampleX;
            REQUIRE(regional.TrySampleHeight(sign * radius, 0.0, sampleX) == RegionalTerrainStatus::Success);
            CHECK(sampleX.HeightMetres == Catch::Approx(EvaluatePlaneHeight(sign * radius, 0.0)).margin(2e-3));
            CHECK(sampleX.NormalWorld.Y > 0.9);
            if (radius <= 20.0)
            {
                CHECK(sampleX.Zone == RegionalTerrainZone::Fine);
            }
            else if (radius <= 30.0)
            {
                CHECK(sampleX.Zone == RegionalTerrainZone::TransitionStrip);
            }
            else
            {
                CHECK(sampleX.Zone == RegionalTerrainZone::Coarse);
            }

            RegionalTerrainSample sampleZ;
            REQUIRE(regional.TrySampleHeight(0.0, sign * radius, sampleZ) == RegionalTerrainStatus::Success);
            CHECK(sampleZ.HeightMetres == Catch::Approx(EvaluatePlaneHeight(0.0, sign * radius)).margin(2e-3));
            CHECK(sampleZ.NormalWorld.Y > 0.9);
        }
    }

    // Raycasts from above hit the exact surface across all three zones and ignore the coarse spike inside the hole.
    RegionalTerrainHit fineHit;
    REQUIRE(regional.TryRaycast({0.0, 200.0, 0.0}, {0.0, -1.0, 0.0}, 400.0, RAY_CELL_BUDGET, fineHit) ==
            RegionalTerrainStatus::Success);
    CHECK(fineHit.Zone == RegionalTerrainZone::Fine);
    CHECK(fineHit.PositionWorld.Y == Catch::Approx(6.0).margin(1e-3));

    RegionalTerrainHit stripHit;
    REQUIRE(regional.TryRaycast({25.0, 200.0, 0.0}, {0.0, -1.0, 0.0}, 400.0, RAY_CELL_BUDGET, stripHit) ==
            RegionalTerrainStatus::Success);
    CHECK(stripHit.Zone == RegionalTerrainZone::TransitionStrip);
    CHECK(stripHit.PositionWorld.Y == Catch::Approx(EvaluatePlaneHeight(25.0, 0.0)).margin(2e-3));

    // A ray exceeding PhysicsCollision's MAX_QUERY_DISTANCE_METERS is clipped to the strip AABB and still hits.
    RegionalTerrainHit longStripHit;
    REQUIRE(regional.TryRaycast({25.0, 200.0, 0.0}, {0.0, -1.0, 0.0}, 1000001.0, RAY_CELL_BUDGET, longStripHit) ==
            RegionalTerrainStatus::Success);
    CHECK(longStripHit.Zone == RegionalTerrainZone::TransitionStrip);
    CHECK(longStripHit.PositionWorld.Y == Catch::Approx(stripHit.PositionWorld.Y).margin(1e-4));

    // A zero-length segment starting directly on the transition strip reports a contact at distance zero.
    RegionalTerrainHit zeroStripHit;
    REQUIRE(regional.TryRaycast(stripHit.PositionWorld, {0.0, -1.0, 0.0}, 0.0, RAY_CELL_BUDGET, zeroStripHit) ==
            RegionalTerrainStatus::Success);
    CHECK(zeroStripHit.Zone == RegionalTerrainZone::TransitionStrip);
    CHECK(zeroStripHit.DistanceMetres == Catch::Approx(0.0));

    RegionalTerrainHit coarseHit;
    REQUIRE(regional.TryRaycast({60.0, 200.0, 0.0}, {0.0, -1.0, 0.0}, 400.0, RAY_CELL_BUDGET, coarseHit) ==
            RegionalTerrainStatus::Success);
    CHECK(coarseHit.Zone == RegionalTerrainZone::Coarse);
    CHECK(coarseHit.PositionWorld.Y == Catch::Approx(EvaluatePlaneHeight(60.0, 0.0)).margin(2e-3));

    // A grazing ray crossing directly above the fine patch and across the strip does not hit the hidden coarse spike.
    RegionalTerrainHit grazingHit;
    REQUIRE(regional.TryRaycast({-80.0, 120.0, 0.0}, {1.0, -0.5, 0.0}, 300.0, RAY_CELL_BUDGET, grazingHit) ==
            RegionalTerrainStatus::Miss);

    // The cell budget is shared across overlapping fine pages rather than reset per page.
    constexpr usize SINGLE_FINE_PAGE_CELLS = static_cast<usize>(FINE_CELLS_PER_PAGE) * FINE_CELLS_PER_PAGE;
    RegionalTerrainHit budgetHit;
    CHECK(regional.TryRaycast({-15.0, 120.0, -15.0}, {1.0, -0.1, 1.0}, 100.0, SINGLE_FINE_PAGE_CELLS, budgetHit) ==
          RegionalTerrainStatus::BudgetExceeded);

    // Strip mesh exposes classified internal edges for smooth sliding across the transition apron.
    const collision::TriangleMesh& stripMesh = regional.GetTransitionStripMesh();
    CHECK(stripMesh.IsCooked() == true);
    CHECK(stripMesh.GetTriangleCount() == metrics.StripTriangleCount);
}

TEST_CASE("Regional terrain collision rejects invalid rings and preserves state on failure",
          "[terrain][regional][collision]")
{
    const CookedPair pair = CookSyntheticPair(false, false);
    RegionalTerrainCollision regional;
    REQUIRE(regional.TryInitialize(MakeSource(pair, {OUTER_FIRST, OUTER_LAST})) == RegionalTerrainStatus::Success);

    // Ring too small to enclose the fine footprint.
    CHECK(regional.TryInitialize(MakeSource(pair, {9, 11})) == RegionalTerrainStatus::InvalidArgument);
    // Asymmetric ring.
    CHECK(regional.TryInitialize(MakeSource(pair, {6, 13})) == RegionalTerrainStatus::InvalidArgument);
    // Ring touching the coarse border.
    CHECK(regional.TryInitialize(MakeSource(pair, {0, COARSE_SAMPLES_PER_SIDE - 1})) ==
          RegionalTerrainStatus::InvalidArgument);
    // Prior valid state survives every failure.
    CHECK(regional.IsInitialized() == true);

    RegionalTerrainSample sample;
    CHECK(regional.TrySampleHeight(200.0, 0.0, sample) == RegionalTerrainStatus::OutsideDomain);
    CHECK(regional.TrySampleHeight(std::numeric_limits<float64>::quiet_NaN(), 0.0, sample) ==
          RegionalTerrainStatus::InvalidArgument);
}
