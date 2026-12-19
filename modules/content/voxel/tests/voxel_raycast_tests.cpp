// CPU oracle ray queries: axis rays, starts inside, edges, corners, grazing faces, bounds and a brute-force check.

#include "voxel_test_support.h"

#include <ludus/content/voxel/voxel_raycast.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <limits>

namespace
{
using namespace ludus::content::voxel;
using namespace ludus::content::voxel::testing;
using ludus::foundation::float64;
using ludus::foundation::uint16;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::math::Vector3d;

constexpr float64 FAR = 1000.0;

VoxelRayHit Cast(const VoxelGrid& grid, Vector3d origin, Vector3d direction, float64 maxDistance = FAR)
{
    VoxelRayHit hit;
    REQUIRE(RaycastVoxelCells(grid, VoxelRay{origin, direction, maxDistance}, hit) == VoxelStatus::Success);
    return hit;
}

void RequireHit(const VoxelRayHit& hit, uint32 x, uint32 y, uint32 z, VoxelFace face, float64 distance)
{
    REQUIRE(hit.IsHit == true);
    REQUIRE(hit.CellX == x);
    REQUIRE(hit.CellY == y);
    REQUIRE(hit.CellZ == z);
    REQUIRE(hit.EnteredFace == face);
    REQUIRE(hit.Distance == Catch::Approx(distance).margin(1e-12));
}

/// A 4 x 4 x 4 grid with one occupied cell.
VoxelGrid MakeSingleCellGrid(uint32 x, uint32 y, uint32 z, uint16 material = 1)
{
    VoxelGrid grid = MakeGrid(4, 4, 4);
    SetCell(grid, x, y, z, material);
    return grid;
}

/// Independent reference: the occupied cell whose box the ray overlaps over a positive length, entered first.
struct BruteForceHit
{
    bool IsHit = false;
    uint32 X = 0;
    uint32 Y = 0;
    uint32 Z = 0;
    float64 Distance = 0.0;
};

BruteForceHit CastBruteForce(const VoxelGrid& grid, const VoxelRay& ray)
{
    BruteForceHit best;
    float64 bestDistance = std::numeric_limits<float64>::infinity();
    const float64 origin[] = {ray.Origin.X, ray.Origin.Y, ray.Origin.Z};
    const float64 direction[] = {ray.Direction.X, ray.Direction.Y, ray.Direction.Z};
    for (uint32 z = 0; z < grid.SizeZ; ++z)
    {
        for (uint32 y = 0; y < grid.SizeY; ++y)
        {
            for (uint32 x = 0; x < grid.SizeX; ++x)
            {
                if (GetVoxelCell(grid, x, y, z) == 0)
                {
                    continue;
                }
                const float64 minimum[] = {static_cast<float64>(x), static_cast<float64>(y), static_cast<float64>(z)};
                float64 entry = 0.0;
                float64 exit = ray.MaxDistance;
                for (int axis = 0; axis < 3; ++axis)
                {
                    const float64 lower = (minimum[axis] - origin[axis]) / direction[axis];
                    const float64 upper = (minimum[axis] + 1.0 - origin[axis]) / direction[axis];
                    const float64 near = lower < upper ? lower : upper;
                    const float64 far = lower < upper ? upper : lower;
                    entry = near > entry ? near : entry;
                    exit = far < exit ? far : exit;
                }
                if (entry < exit && entry < bestDistance)
                {
                    bestDistance = entry;
                    best = BruteForceHit{true, x, y, z, entry};
                }
            }
        }
    }
    return best;
}
} // namespace

TEST_CASE("Voxel oracle hits cells along each axis with the entered face and distance", "[voxel][raycast]")
{
    const VoxelGrid grid = MakeSingleCellGrid(1, 2, 3);
    RequireHit(Cast(grid, {-2.0, 2.5, 3.5}, {1.0, 0.0, 0.0}), 1, 2, 3, VoxelFace::NegativeX, 3.0);
    RequireHit(Cast(grid, {6.0, 2.5, 3.5}, {-1.0, 0.0, 0.0}), 1, 2, 3, VoxelFace::PositiveX, 4.0);
    RequireHit(Cast(grid, {1.5, -1.0, 3.5}, {0.0, 1.0, 0.0}), 1, 2, 3, VoxelFace::NegativeY, 3.0);
    RequireHit(Cast(grid, {1.5, 9.0, 3.5}, {0.0, -1.0, 0.0}), 1, 2, 3, VoxelFace::PositiveY, 6.0);
    RequireHit(Cast(grid, {1.5, 2.5, -0.5}, {0.0, 0.0, 1.0}), 1, 2, 3, VoxelFace::NegativeZ, 3.5);
    RequireHit(Cast(grid, {1.5, 2.5, 4.0}, {0.0, 0.0, -2.0}), 1, 2, 3, VoxelFace::PositiveZ, 0.0);
    // The distance is the ray parameter, so an unnormalized direction scales it.
    RequireHit(Cast(grid, {-2.0, 2.5, 3.5}, {2.0, 0.0, 0.0}), 1, 2, 3, VoxelFace::NegativeX, 1.5);
    REQUIRE(Cast(grid, {-2.0, 2.5, 3.5}, {1.0, 0.0, 0.0}).Material == 1);
}

TEST_CASE("Voxel oracle handles rays that start inside the grid", "[voxel][raycast]")
{
    VoxelGrid grid = MakeSingleCellGrid(3, 1, 1, 2);
    SetCell(grid, 0, 1, 1, 3);
    // Inside an empty cell: the next occupied cell along the ray.
    RequireHit(Cast(grid, {1.25, 1.5, 1.5}, {1.0, 0.0, 0.0}), 3, 1, 1, VoxelFace::NegativeX, 1.75);
    // Inside an occupied cell: that cell, at distance zero, with no entered face.
    const VoxelRayHit inside = Cast(grid, {3.5, 1.5, 1.5}, {1.0, 0.0, 0.0});
    RequireHit(inside, 3, 1, 1, VoxelFace::None, 0.0);
    REQUIRE(inside.Material == 2);
    // On a face moving out of an occupied cell: the ray belongs to the empty cell it moves into.
    RequireHit(Cast(grid, {1.0, 1.5, 1.5}, {1.0, 0.0, 0.0}), 3, 1, 1, VoxelFace::NegativeX, 2.0);
    RequireHit(Cast(grid, {3.0, 1.5, 1.5}, {-1.0, 0.0, 0.0}), 0, 1, 1, VoxelFace::PositiveX, 2.0);
    // On the grid's own face, entering it.
    RequireHit(Cast(grid, {0.0, 1.5, 1.5}, {1.0, 0.0, 0.0}), 0, 1, 1, VoxelFace::NegativeX, 0.0);
}

TEST_CASE("Voxel oracle steps through edges and corners without visiting cells it only touches", "[voxel][raycast]")
{
    const Vector3d diagonal{1.0, 1.0, 0.0};
    // The ray crosses the edge shared by cells (0,0), (1,0), (0,1) and (1,1) in Z slice 2.
    REQUIRE(Cast(MakeSingleCellGrid(1, 0, 2), {0.5, 0.5, 2.5}, diagonal).IsHit == false);
    REQUIRE(Cast(MakeSingleCellGrid(0, 1, 2), {0.5, 0.5, 2.5}, diagonal).IsHit == false);
    RequireHit(Cast(MakeSingleCellGrid(1, 1, 2), {0.5, 0.5, 2.5}, diagonal), 1, 1, 2, VoxelFace::NegativeX, 0.5);
    RequireHit(Cast(MakeSingleCellGrid(1, 1, 2), {2.5, 2.5, 2.5}, {-1.0, -1.0, 0.0}),
               1,
               1,
               2,
               VoxelFace::PositiveX,
               0.5);

    // Through the corner shared by eight cells: only the diagonal neighbour is entered.
    const Vector3d corner{1.0, 1.0, 1.0};
    REQUIRE(Cast(MakeSingleCellGrid(1, 0, 0), {0.5, 0.5, 0.5}, corner).IsHit == false);
    REQUIRE(Cast(MakeSingleCellGrid(1, 1, 0), {0.5, 0.5, 0.5}, corner).IsHit == false);
    REQUIRE(Cast(MakeSingleCellGrid(0, 1, 1), {0.5, 0.5, 0.5}, corner).IsHit == false);
    RequireHit(Cast(MakeSingleCellGrid(1, 1, 1), {0.5, 0.5, 0.5}, corner), 1, 1, 1, VoxelFace::NegativeX, 0.5);
    RequireHit(Cast(MakeSingleCellGrid(3, 3, 3), {-1.0, -1.0, -1.0}, corner), 3, 3, 3, VoxelFace::NegativeX, 4.0);

    // Entering the grid exactly at its edge names the lowest axis's face.
    RequireHit(Cast(MakeSingleCellGrid(0, 0, 1), {-1.0, -1.0, 1.5}, diagonal), 0, 0, 1, VoxelFace::NegativeX, 1.0);
    // Touching the grid box only along an edge misses.
    REQUIRE(Cast(MakeSingleCellGrid(0, 3, 1), {-1.0, 3.0, 1.5}, {1.0, 1.0, 0.0}).IsHit == false);
}

TEST_CASE("Voxel oracle assigns rays in a face plane to the positive side", "[voxel][raycast]")
{
    // The ray runs along the plane y = 1 between cell rows y = 0 and y = 1.
    REQUIRE(Cast(MakeSingleCellGrid(2, 0, 1), {-1.0, 1.0, 1.5}, {1.0, 0.0, 0.0}).IsHit == false);
    RequireHit(Cast(MakeSingleCellGrid(2, 1, 1), {-1.0, 1.0, 1.5}, {1.0, 0.0, 0.0}),
               2,
               1,
               1,
               VoxelFace::NegativeX,
               3.0);
    // Along the grid's top face y = Size: outside, so nothing below it is hit.
    REQUIRE(Cast(MakeSingleCellGrid(2, 3, 1), {-1.0, 4.0, 1.5}, {1.0, 0.0, 0.0}).IsHit == false);
    // Along the bottom face y = 0: inside, on the positive side.
    RequireHit(Cast(MakeSingleCellGrid(2, 0, 1), {-1.0, 0.0, 1.5}, {1.0, 0.0, 0.0}),
               2,
               0,
               1,
               VoxelFace::NegativeX,
               3.0);
    // Along an edge line of the grid (y = 0 and z = 0).
    RequireHit(Cast(MakeSingleCellGrid(2, 0, 0), {-1.0, 0.0, 0.0}, {1.0, 0.0, 0.0}),
               2,
               0,
               0,
               VoxelFace::NegativeX,
               3.0);
}

TEST_CASE("Voxel oracle misses rays that leave, avoid or stop short of the occupied cells", "[voxel][raycast]")
{
    const VoxelGrid grid = MakeSingleCellGrid(1, 1, 1);
    REQUIRE(Cast(grid, {-1.0, 1.5, 1.5}, {-1.0, 0.0, 0.0}).IsHit == false);
    REQUIRE(Cast(grid, {2.5, 1.5, 1.5}, {1.0, 0.0, 0.0}).IsHit == false);
    REQUIRE(Cast(grid, {0.5, 0.5, 0.5}, {0.0, 0.0, 1.0}).IsHit == false);
    REQUIRE(Cast(grid, {-1.0, 5.0, 1.5}, {1.0, 0.0, 0.0}).IsHit == false);
    REQUIRE(Cast(grid, {4.0, 1.5, 1.5}, {1.0, 0.0, 0.0}).IsHit == false);
    REQUIRE(Cast(grid, {1.5, 1.5, 9.0}, {0.3, 0.2, -1.0}).IsHit == false);
    // MaxDistance: a hit exactly at the limit counts; one beyond it does not.
    RequireHit(Cast(grid, {-1.0, 1.5, 1.5}, {1.0, 0.0, 0.0}, 2.0), 1, 1, 1, VoxelFace::NegativeX, 2.0);
    REQUIRE(Cast(grid, {-1.0, 1.5, 1.5}, {1.0, 0.0, 0.0}, 1.999).IsHit == false);
    RequireHit(Cast(grid, {1.5, 1.5, 1.5}, {1.0, 0.0, 0.0}, 0.0), 1, 1, 1, VoxelFace::None, 0.0);
    REQUIRE(Cast(grid, {0.5, 1.5, 1.5}, {1.0, 0.0, 0.0}, 0.0).IsHit == false);
    REQUIRE(Cast(grid, {-1.0, 1.5, 1.5}, {1.0, 0.0, 0.0}, std::numeric_limits<float64>::infinity()).IsHit == true);
    REQUIRE(Cast(MakeGrid(3, 3, 3), {-1.0, 1.5, 1.5}, {1.0, 0.0, 0.0}).IsHit == false);
}

TEST_CASE("Voxel oracle rejects invalid rays without changing the hit", "[voxel][raycast]")
{
    const VoxelGrid grid = MakeSingleCellGrid(1, 1, 1);
    const float64 nan = std::numeric_limits<float64>::quiet_NaN();
    const float64 infinity = std::numeric_limits<float64>::infinity();
    const VoxelRay invalid[] = {
        VoxelRay{{0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, FAR},
        VoxelRay{{nan, 0.0, 0.0}, {1.0, 0.0, 0.0}, FAR},
        VoxelRay{{0.0, infinity, 0.0}, {1.0, 0.0, 0.0}, FAR},
        VoxelRay{{0.0, 0.0, 0.0}, {1.0, nan, 0.0}, FAR},
        VoxelRay{{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, -1.0},
        VoxelRay{{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, nan},
    };
    for (const VoxelRay& ray : invalid)
    {
        VoxelRayHit hit;
        hit.CellX = 99;
        REQUIRE(RaycastVoxelCells(grid, ray, hit) == VoxelStatus::InvalidArgument);
        REQUIRE(hit.CellX == 99);
    }
}

TEST_CASE("Voxel oracle matches a brute-force box intersection over random rays", "[voxel][raycast]")
{
    VoxelGrid grid = MakeGrid(13, 9, 11);
    uint64 state = 0x0ddba11ULL;
    const auto next = [&state]() {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<float64>(state >> 11) / static_cast<float64>(uint64{1} << 53);
    };
    for (uint32 z = 0; z < grid.SizeZ; ++z)
    {
        for (uint32 y = 0; y < grid.SizeY; ++y)
        {
            for (uint32 x = 0; x < grid.SizeX; ++x)
            {
                SetCell(grid, x, y, z, static_cast<uint16>(next() < 0.04 ? 1 + static_cast<uint32>(next() * 4) : 0));
            }
        }
    }
    int hits = 0;
    for (int trial = 0; trial < 4000; ++trial)
    {
        CAPTURE(trial);
        VoxelRay ray;
        ray.Origin = Vector3d{next() * 21.0 - 4.0, next() * 17.0 - 4.0, next() * 19.0 - 4.0};
        ray.Direction = Vector3d{next() * 2.0 - 1.0, next() * 2.0 - 1.0, next() * 2.0 - 1.0};
        ray.MaxDistance = trial % 5 == 0 ? next() * 10.0 : FAR;
        VoxelRayHit hit;
        REQUIRE(RaycastVoxelCells(grid, ray, hit) == VoxelStatus::Success);
        const BruteForceHit expected = CastBruteForce(grid, ray);
        REQUIRE(hit.IsHit == expected.IsHit);
        if (expected.IsHit == true)
        {
            hits += 1;
            REQUIRE(hit.CellX == expected.X);
            REQUIRE(hit.CellY == expected.Y);
            REQUIRE(hit.CellZ == expected.Z);
            REQUIRE(hit.Distance == Catch::Approx(expected.Distance).margin(1e-9));
            REQUIRE(hit.Material == GetVoxelCell(grid, hit.CellX, hit.CellY, hit.CellZ));
        }
    }
    REQUIRE(hits > 200);
}
