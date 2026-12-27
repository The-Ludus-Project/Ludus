#include "../src/internal/voxel_bounds.h"
#include "voxel_bounds_fixtures.h"

#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/voxel_query.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace
{
namespace voxel = content::voxel;
constexpr float64 CPU_DISTANCE_TOLERANCE = 1e-10;
constexpr usize MODE_COUNT = 3;
constexpr StaticArray<VoxelBoundMode, MODE_COUNT> MODES{{
    VoxelBoundMode::Bare,
    VoxelBoundMode::Chebyshev,
    VoxelBoundMode::Directional,
}};

enum class CacheState : uint8
{
    Full = 0,
    Reset = 1,
    PartialHalf = 2,
    PartialAlternating = 3,
};

void ApplyCacheState(VoxelBoundHierarchy& inoutHierarchy, CacheState state) noexcept
{
    if (state == CacheState::Reset)
    {
        ResetVoxelBounds(inoutHierarchy);
    }
    else if (state == CacheState::PartialHalf)
    {
        ResetVoxelBoundSubset(inoutHierarchy, { .FirstNode = 0, .NodeCount = inoutHierarchy.Nodes.GetSize() / 2 });
    }
    else if (state == CacheState::PartialAlternating)
    {
        ResetVoxelBoundSubset(inoutHierarchy,
                              { .FirstNode = 0, .NodeCount = inoutHierarchy.Nodes.GetSize(), .Stride = 2 });
    }
}

void CheckRayMatchesOracle(const voxel::VoxelGrid& grid,
                           const VoxelInstance& instance,
                           const VoxelBoundHierarchy& hierarchy,
                           const voxel::VoxelRay& localRay)
{
    voxel::VoxelRayHit expected;
    REQUIRE(voxel::RaycastVoxelCells(grid, localRay, expected) == voxel::VoxelStatus::Success);
    const float64 scale = math::Length(localRay.Direction);
    const VoxelQueryRay ray{localRay.Origin, localRay.Direction * (1.0 / scale), 0.0, localRay.MaxDistance * scale};
    VoxelInteraction hit;
    VoxelTraversalStats stats;
    const bool isHit = TryTraceVoxelBounds(instance, hierarchy, 0, ray, hit, &stats);
    REQUIRE(isHit == expected.IsHit);
    if (expected.IsHit == false)
    {
        return;
    }
    CHECK(hit.Hit.CellX == expected.CellX);
    CHECK(hit.Hit.CellY == expected.CellY);
    CHECK(hit.Hit.CellZ == expected.CellZ);
    CHECK(hit.Hit.EnteredFace == expected.EnteredFace);
    CHECK(hit.Hit.Material == expected.Material);
    CHECK(math::Abs(hit.Hit.Distance - expected.Distance * scale) <= CPU_DISTANCE_TOLERANCE);
}
} // namespace

TEST_CASE("Voxel empty-space bounds match the V1 oracle when full, missing, reset and partly rebuilt",
          "[voxel-query][voxel-bounds]")
{
    // Grid spans 4x2x2 chunks (64x32x32 cells).
    // Empty chunk seam at x = 16, empty cell 16, solid wall/post starting at x = 17 (one cell past the seam).
    // Also includes an empty box surrounded by walls for interior-start and face-grazing rays.
    voxel::VoxelGrid grid;
    REQUIRE(voxel::TryParseVoxelSource(R"({"format":"ludus.voxel-source","version":1,"size":[64,32,32],
        "cellSizeMetres":1.0,"palette":[{"baseColor":[255,0,0]},{"baseColor":[0,255,0]},{"baseColor":[0,0,255]}],
        "boxes":[
            {"minimum":[17,4,4],"maximum":[18,12,12],"material":1},
            {"minimum":[32,0,0],"maximum":[48,16,16],"material":2},
            {"minimum":[52,16,16],"maximum":[60,28,28],"material":3}
        ],
        "cells":[
            [16,20,20,1],
            [18,20,20,1],
            [17,22,22,2]
        ]})",
                                       grid)
                .IsSuccess() == true);
    Array<uint8> bytes;
    REQUIRE(voxel::TryCookVoxelGrid(grid, bytes).IsSuccess() == true);
    VoxelAsset asset;
    REQUIRE(asset.Load({bytes.GetData(), bytes.GetSize()}).IsSuccess() == true);
    const VoxelInstance instance{101, math::Affine3::Identity(), &asset};

    constexpr StaticArray<voxel::VoxelRay, 24> STRESS_RAYS{{
        // Start inside an empty box (chunk 0 and interior between walls).
        {{8.5, 8.5, 8.5}, {1, 0, 0}, 64},
        {{8.5, 8.5, 8.5}, {-1, 0, 0}, 64},
        {{8.5, 8.5, 8.5}, {0, 1, 0}, 64},
        {{8.5, 8.5, 8.5}, {0, -1, 0}, 64},
        {{8.5, 8.5, 8.5}, {0, 0, 1}, 64},
        {{8.5, 8.5, 8.5}, {0, 0, -1}, 64},
        {{8.5, 8.5, 8.5}, {1, 0.25, 0.125}, 64},
        // Graze a box face (positive and negative faces, parallel rays).
        {{0.5, 4.0, 4.0}, {1, 0, 0}, 64},
        {{0.5, 12.0, 4.0}, {1, 0, 0}, 64},
        {{0.5, 4.0, 12.0}, {1, 0, 0}, 64},
        {{0.5, 16.0, 16.0}, {1, 0, 0}, 64},
        {{0.5, 0.0, 0.0}, {1, 0, 0}, 64},
        {{63.5, 16.0, 16.0}, {-1, 0, 0}, 64},
        // Run along axes across multiple chunk seams.
        {{-1, 6.5, 6.5}, {1, 0, 0}, 80},
        {{65, 22.5, 22.5}, {-1, 0, 0}, 80},
        {{36.5, 33, 8.5}, {0, -1, 0}, 80},
        {{56.5, 22.5, -1}, {0, 0, 1}, 80},
        // Cross a chunk seam (x = 16) into a box that ends one cell later (solid at x = 17).
        {{2.5, 8.5, 8.5}, {1, 0, 0}, 32},
        {{15.9, 8.5, 8.5}, {1, 0, 0}, 10},
        {{15.5, 22.5, 22.5}, {1, 0, 0}, 10},
        {{15.5, 20.5, 20.5}, {1, 0, 0}, 10},
        {{2.5, 2.5, 2.5}, {14.5, 6.0, 6.0}, 4},
        // Diagonal grazing chunk and block corners.
        {{0.5, 0.5, 0.5}, {1, 0.5, 0.5}, 80},
        {{14.0, 18.0, 18.0}, {1, 1, 1}, 32},
    }};

    for (const VoxelBoundMode mode : MODES)
    {
        for (const CacheState cacheState :
             {CacheState::Full, CacheState::Reset, CacheState::PartialHalf, CacheState::PartialAlternating})
        {
            VoxelBoundHierarchy hierarchy;
            VoxelBoundBuildStats buildStats;
            REQUIRE(TryBuildVoxelBoundHierarchy(asset, mode, hierarchy, &buildStats) == true);
            ApplyCacheState(hierarchy, cacheState);
            for (const voxel::VoxelRay& ray : STRESS_RAYS)
            {
                CAPTURE(static_cast<uint32>(mode), static_cast<uint32>(cacheState));
                CheckRayMatchesOracle(grid, instance, hierarchy, ray);
            }
        }
    }

    // Verify excluded cells inside a uniform chunk still behave identically with directional bounds.
    VoxelBoundHierarchy directional;
    REQUIRE(TryBuildVoxelBoundHierarchy(asset, VoxelBoundMode::Directional, directional) == true);
    VoxelQueryRay uniformRay{{30.0, 8.5, 8.5}, {1, 0, 0}, 0, 10.0};
    VoxelInteraction hit;
    REQUIRE(TryTraceVoxelBounds(instance, directional, 0, uniformRay, hit) == true);
    REQUIRE(hit.Hit.CellX == 32);
    uniformRay.FirstExcluded = {hit.InstanceIndex, hit.PrimitiveIndex};
    REQUIRE(TryTraceVoxelBounds(instance, directional, 0, uniformRay, hit) == true);
    CHECK(hit.Hit.CellX == 33);
}

TEST_CASE("Voxel empty-space bounds match V1 oracle on Sparse courtyard and Dense lattice camera rays",
          "[voxel-query][voxel-bounds]")
{
    for (const bool isSparse : {true, false})
    {
        voxel::VoxelGrid grid;
        REQUIRE((isSparse == true ? testing::TryBuildSparseCourtyardGrid(grid)
                                  : testing::TryBuildDenseLatticeGrid(grid)) == true);
        Array<uint8> bytes;
        REQUIRE(voxel::TryCookVoxelGrid(grid, bytes).IsSuccess() == true);
        VoxelAsset asset;
        REQUIRE(asset.Load({bytes.GetData(), bytes.GetSize()}).IsSuccess() == true);
        const VoxelInstance cellInstance{77, math::Affine3::Identity(), &asset};
        VoxelBoundHierarchy bare;
        VoxelBoundHierarchy chebyshev;
        VoxelBoundHierarchy directional;
        REQUIRE(TryBuildVoxelBoundHierarchy(asset, VoxelBoundMode::Bare, bare) == true);
        REQUIRE(TryBuildVoxelBoundHierarchy(asset, VoxelBoundMode::Chebyshev, chebyshev) == true);
        REQUIRE(TryBuildVoxelBoundHierarchy(asset, VoxelBoundMode::Directional, directional) == true);
        const testing::VoxelBenchmarkCamera camera = testing::MakeBenchmarkCamera(isSparse);
        constexpr uint32 GRID_SAMPLES = 16;
        for (uint32 py = 0; py < GRID_SAMPLES; ++py)
        {
            for (uint32 px = 0; px < GRID_SAMPLES; ++px)
            {
                const math::Vector3d direction =
                    testing::MakePrimaryRayDirection(camera, {px, py, GRID_SAMPLES, GRID_SAMPLES});
                const voxel::VoxelRay localRay{camera.OriginCell, direction, camera.MaxDistanceCell};
                // Scale cell size explicitly so world distance matches cell units.
                const VoxelQueryRay ray{camera.OriginCell * testing::VOXEL_BENCH_CELL_METRES,
                                        direction,
                                        0,
                                        camera.MaxDistanceCell * testing::VOXEL_BENCH_CELL_METRES};
                voxel::VoxelRayHit expected;
                REQUIRE(voxel::RaycastVoxelCells(grid, localRay, expected) == voxel::VoxelStatus::Success);
                const StaticArray<const VoxelBoundHierarchy*, MODE_COUNT> hierarchies{
                    {&bare, &chebyshev, &directional}};
                for (usize mode = 0; mode < MODE_COUNT; ++mode)
                {
                    VoxelInteraction hit;
                    const bool isHit = TryTraceVoxelBounds(cellInstance, *hierarchies[mode], 0, ray, hit);
                    REQUIRE(isHit == expected.IsHit);
                    if (expected.IsHit == true)
                    {
                        CHECK(hit.Hit.CellX == expected.CellX);
                        CHECK(hit.Hit.CellY == expected.CellY);
                        CHECK(hit.Hit.CellZ == expected.CellZ);
                        CHECK(hit.Hit.EnteredFace == expected.EnteredFace);
                        CHECK(hit.Hit.Material == expected.Material);
                        CHECK(math::Abs(hit.Hit.Distance - expected.Distance * testing::VOXEL_BENCH_CELL_METRES) <=
                              CPU_DISTANCE_TOLERANCE);
                    }
                }
            }
        }
    }
}

TEST_CASE("Measure CPU voxel empty-space bound build time and step counts", "[.benchmark][voxel-bounds]")
{
    constexpr usize BUILD_RUNS = 5;
    for (const bool isSparse : {true, false})
    {
        const char* label = isSparse == true ? "SparseCourtyard" : "DenseLattice";
        voxel::VoxelGrid grid;
        REQUIRE((isSparse == true ? testing::TryBuildSparseCourtyardGrid(grid)
                                  : testing::TryBuildDenseLatticeGrid(grid)) == true);
        Array<uint8> bytes;
        REQUIRE(voxel::TryCookVoxelGrid(grid, bytes).IsSuccess() == true);
        VoxelAsset asset;
        REQUIRE(asset.Load({bytes.GetData(), bytes.GetSize()}).IsSuccess() == true);
        for (const VoxelBoundMode mode : MODES)
        {
            StaticArray<uint64, BUILD_RUNS> timings{};
            VoxelBoundHierarchy hierarchy;
            VoxelBoundBuildStats stats{};
            for (usize run = 0; run < BUILD_RUNS; ++run)
            {
                REQUIRE(TryBuildVoxelBoundHierarchy(asset, mode, hierarchy, &stats) == true);
                timings[run] = stats.BuildNanoseconds;
            }
            std::sort(timings.begin(), timings.end());
            const float64 medianMilliseconds = static_cast<float64>(timings[BUILD_RUNS / 2]) /
                                               static_cast<float64>(foundation::time::NANOSECONDS_PER_MILLISECOND);
            WARN(label << " mode=" << static_cast<uint32>(mode) << " build_median_ms=" << medianMilliseconds
                       << " nodes=" << stats.NodeCount << " inline_bytes=" << stats.InlineNodeBytes
                       << " side_bytes=" << stats.SideTableBoundBytes << " empty_chunks=" << stats.EmptyChunkCount
                       << " empty_blocks=" << stats.EmptyBlockCount << " empty_cells=" << stats.EmptyCellCount
                       << " nonzero_bounds=" << stats.NonZeroBoundCount << " cooked_luvox_bytes=" << bytes.GetSize());
        }
    }
}
} // namespace ludus::graphics::renderer::internal
