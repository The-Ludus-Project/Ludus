#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/voxel_query.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
namespace voxel = content::voxel;
constexpr float64 METRE_TOLERANCE = 1e-10;
constexpr usize RAY_COUNT = 12;
constexpr StaticArray<voxel::VoxelRay, RAY_COUNT> RAYS{{
    {{-1, 2, 2}, {1, 0, 0}, 17},
    {{-1, 2, 2}, {1, 0, 0}, 16.999},
    {{16, 2, 2}, {1, 0, 0}, 0},
    {{18, 2, 2}, {-1, 0, 0}, 10},
    {{16.5, 2, 2}, {-1, 0, 0}, 1},
    {{-1, 16, 0}, {1, 0, 0}, 64},
    {{-1, 0, 0}, {1, 0, 0}, 64},
    {{15, 1, 2}, {1, 1, 0}, 8},
    {{15, 1, 1}, {1, 1, 1}, 8},
    {{40, 10, 10}, {-1, 0, 0}, 10},
    {{20, 17, 4}, {0, -1, 0}, 40},
    {{31.5, 4, 14}, {-1, 0, -1}, 32},
}};
} // namespace
TEST_CASE("Three-level voxel queries match the V1 cell oracle across clips, seams and ties", "[voxel-query]")
{
    voxel::VoxelGrid grid;
    REQUIRE(voxel::TryParseVoxelSource(R"({"format":"ludus.voxel-source","version":1,"size":[48,16,16],
        "cellSizeMetres":0.5,"palette":[{"baseColor":[0,255,0]},{"baseColor":[255,0,0]}],
        "boxes":[{"minimum":[32,0,0],"maximum":[48,16,16],"material":2},
                 {"minimum":[20,4,4],"maximum":[24,8,8],"material":1}],
        "cells":[[16,2,2,1],[16,1,2,2],[16,2,1,2]]})",
                                       grid)
                .IsSuccess() == true);
    Array<uint8> bytes;
    REQUIRE(voxel::TryCookVoxelGrid(grid, bytes).IsSuccess() == true);
    VoxelAsset asset;
    REQUIRE(asset.Load({bytes.GetData(), bytes.GetSize()}).IsSuccess() == true);
    REQUIRE(asset.Load({bytes.GetData(), bytes.GetSize() - 1}).IsSuccess() == false);
    // Object rotation about Z, unequal scale and translation. World = (3-2*y, 4+x, 5+z/2).
    VoxelInstance instance{42, {{{0, 2, 0}, {-4, 0, 0}, {0, 0, 1}}, {3, 4, 5}}, &asset};
    for (const voxel::VoxelRay& local : RAYS)
    {
        voxel::VoxelRayHit expected;
        REQUIRE(voxel::RaycastVoxelCells(grid, local, expected) == voxel::VoxelStatus::Success);
        const math::Vector3d direction = {-2 * local.Direction.Y, local.Direction.X, local.Direction.Z * 0.5};
        const float64 scale = math::Length(direction);
        const VoxelQueryRay ray{{3 - 2 * local.Origin.Y, 4 + local.Origin.X, 5 + local.Origin.Z * 0.5},
                                direction * (1 / scale),
                                0,
                                local.MaxDistance * scale};
        VoxelInteraction result;
        CHECK(IsVoxelOccluded({&instance, 1}, ray) == expected.IsHit);
        REQUIRE(TryTraceVoxels({&instance, 1}, ray, result) == expected.IsHit);
        if (expected.IsHit == false)
        {
            continue;
        }
        CHECK(result.Hit.CellX == expected.CellX);
        CHECK(result.Hit.CellY == expected.CellY);
        CHECK(result.Hit.CellZ == expected.CellZ);
        CHECK(result.Hit.EnteredFace == expected.EnteredFace);
        CHECK(result.Hit.Material == expected.Material);
        CHECK(math::Abs(result.Hit.Distance - expected.Distance * scale) <= METRE_TOLERANCE);
    }
    const VoxelQueryRay through{{-1, 0, 6}, {0, 1, 0}, 0, 50};
    VoxelInteraction hit;
    REQUIRE(TryTraceVoxels({&instance, 1}, through, hit) == true);
    CHECK(hit.NormalWorld.Y == -1);
    CHECK(hit.PositionWorld.Y == 20);
    VoxelQueryRay uniform{{-17, 35, 10}, {0, 1, 0}, 0, 3};
    REQUIRE(TryTraceVoxels({&instance, 1}, uniform, hit) == true);
    REQUIRE(hit.Hit.CellX == 32);
    uniform.FirstExcluded = {hit.InstanceIndex, hit.PrimitiveIndex};
    REQUIRE(TryTraceVoxels({&instance, 1}, uniform, hit) == true);
    REQUIRE(hit.Hit.CellX == 33);
    uniform.SecondExcluded = {hit.InstanceIndex, hit.PrimitiveIndex};
    uniform.MaximumDistanceWorld = 2;
    CHECK(IsVoxelOccluded({&instance, 1}, uniform) == false);
    uniform.MaximumDistanceWorld = 3;
    REQUIRE(TryTraceVoxels({&instance, 1}, uniform, hit) == true);
    CHECK(hit.Hit.CellX == 34);
    CHECK(hit.Hit.EnteredFace == voxel::VoxelFace::NegativeX);
    StaticArray<VoxelInstance, 2> instances{{instance, instance}};
    instances[1].SourceId = 5;
    REQUIRE(TryTraceVoxels({instances.GetData(), instances.GetSize()}, through, hit) == true);
    CHECK(hit.InstanceIndex == 1);
    instance.ObjectToWorld.Columns[0] = {};
    CHECK(TryTraceVoxels({&instance, 1}, through, hit) == false);
    CHECK(hit.PositionWorld.Y == 20);
}
} // namespace ludus::graphics::renderer
