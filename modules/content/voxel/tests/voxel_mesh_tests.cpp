// Chunk mesh product: exposed faces, winding, chunk seams, grid bounds, sections and agreement with the CPU oracle.

#include "voxel_test_support.h"

#include <ludus/content/voxel/voxel_mesh.h>
#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/content/voxel/voxel_surface.h>

#include <voxel_golden_corpus.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <map>

namespace
{
using namespace ludus::content::voxel;
using namespace ludus::content::voxel::testing;
namespace math = ludus::foundation::math;
using ludus::foundation::Array;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint16;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;
using math::Vector3d;

constexpr usize CORNERS_PER_TRIANGLE = 3;

VoxelChunkMesh Build(const VoxelGrid& grid, VoxelChunkCoordinate chunk = {})
{
    VoxelChunkMesh mesh;
    REQUIRE(ValidateVoxelGrid(grid).IsSuccess() == true);
    REQUIRE(TryBuildVoxelChunkMesh(grid, chunk, mesh).IsSuccess() == true);
    return mesh;
}

Vector3d ToDouble(const math::Vector3& value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

/// One triangle of a grid's chunk meshes, in cell space.
struct Triangle final
{
    Vector3d A;
    Vector3d B;
    Vector3d C;
    Vector3d Normal;
    uint16 Material = 0;
};

/// Every triangle of every chunk, checking the structural rules of VoxelChunkMesh on the way.
Array<Triangle> CollectTriangles(const VoxelGrid& grid)
{
    Array<Triangle> triangles;
    const VoxelChunkCoordinate counts = GetVoxelChunkCounts(grid);
    for (uint32 z = 0; z < counts.Z; ++z)
    {
        for (uint32 y = 0; y < counts.Y; ++y)
        {
            for (uint32 x = 0; x < counts.X; ++x)
            {
                const VoxelChunkMesh mesh = Build(grid, {x, y, z});
                uint32 nextIndex = 0;
                uint16 previousMaterial = 0;
                for (const VoxelMeshSection& section : mesh.Sections)
                {
                    REQUIRE(section.Material > previousMaterial);
                    REQUIRE(section.FirstIndex == nextIndex);
                    REQUIRE(section.IndexCount > 0);
                    REQUIRE(section.IndexCount % VOXEL_FACE_INDEX_COUNT == 0);
                    previousMaterial = section.Material;
                    nextIndex += section.IndexCount;
                    for (uint32 i = section.FirstIndex; i < nextIndex; i += CORNERS_PER_TRIANGLE)
                    {
                        const VoxelMeshVertex& a = mesh.Vertices[mesh.Indices[i]];
                        const VoxelMeshVertex& b = mesh.Vertices[mesh.Indices[i + 1]];
                        const VoxelMeshVertex& c = mesh.Vertices[mesh.Indices[i + 2]];
                        REQUIRE((a.NormalGrid == b.NormalGrid && a.NormalGrid == c.NormalGrid) == true);
                        triangles.Add(Triangle{ToDouble(a.PositionGrid),
                                               ToDouble(b.PositionGrid),
                                               ToDouble(c.PositionGrid),
                                               ToDouble(a.NormalGrid),
                                               section.Material});
                    }
                }
                REQUIRE(nextIndex == mesh.Indices.GetSize());
            }
        }
    }
    return triangles;
}

VoxelFace GetFaceOfNormal(const Vector3d& normal)
{
    if (normal.X != 0.0)
    {
        return normal.X > 0.0 ? VoxelFace::PositiveX : VoxelFace::NegativeX;
    }
    if (normal.Y != 0.0)
    {
        return normal.Y > 0.0 ? VoxelFace::PositiveY : VoxelFace::NegativeY;
    }
    return normal.Z > 0.0 ? VoxelFace::PositiveZ : VoxelFace::NegativeZ;
}

/// Exposed faces counted cell by cell, independently of chunks.
usize CountExposedFaces(const VoxelGrid& grid)
{
    usize count = 0;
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
                count += x == 0 || GetVoxelCell(grid, x - 1, y, z) == 0 ? 1 : 0;
                count += GetVoxelCell(grid, x + 1, y, z) == 0 ? 1 : 0;
                count += y == 0 || GetVoxelCell(grid, x, y - 1, z) == 0 ? 1 : 0;
                count += GetVoxelCell(grid, x, y + 1, z) == 0 ? 1 : 0;
                count += z == 0 || GetVoxelCell(grid, x, y, z - 1) == 0 ? 1 : 0;
                count += GetVoxelCell(grid, x, y, z + 1) == 0 ? 1 : 0;
            }
        }
    }
    return count;
}

struct TriangleHit final
{
    bool IsHit = false;
    float64 Distance = std::numeric_limits<float64>::infinity();
    Vector3d Normal;
    uint16 Material = 0;
};

/// Closest front-facing triangle hit in binary64, after Moller and Trumbore, "Fast, Minimum Storage Ray/Triangle
/// Intersection", Journal of Graphics Tools 2(1), 1997, pp. 21-28.
TriangleHit CastTriangles(const Array<Triangle>& triangles, const VoxelRay& ray)
{
    TriangleHit best;
    for (const Triangle& triangle : triangles)
    {
        const Vector3d firstEdge = triangle.B - triangle.A;
        const Vector3d secondEdge = triangle.C - triangle.A;
        const Vector3d p = math::Cross(ray.Direction, secondEdge);
        const float64 determinant = math::Dot(firstEdge, p);
        if (determinant <= 0.0)
        {
            continue; // Back-facing or parallel; outward winding makes the first hit front-facing.
        }
        const Vector3d s = ray.Origin - triangle.A;
        const float64 u = math::Dot(s, p) / determinant;
        const Vector3d q = math::Cross(s, firstEdge);
        const float64 v = math::Dot(ray.Direction, q) / determinant;
        const float64 distance = math::Dot(secondEdge, q) / determinant;
        if (u >= 0.0 && v >= 0.0 && u + v <= 1.0 && distance >= 0.0 && distance < best.Distance)
        {
            best = TriangleHit{true, distance, triangle.Normal, triangle.Material};
        }
    }
    return best;
}

/// Deterministic values in [0, 1).
class Random final
{
public:
    float64 GetNext()
    {
        mState = mState * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<float64>(mState >> 11) / static_cast<float64>(uint64{1} << 53);
    }

private:
    uint64 mState = 0x0ddba11ULL;
};

/// Two chunks per axis, with sizes that are not multiples of the chunk edge.
VoxelGrid MakeRandomGrid(Random& inoutRandom, float64 density)
{
    VoxelGrid grid = MakeGrid(21, 18, 19);
    for (uint16& cell : grid.Cells)
    {
        cell = static_cast<uint16>(
            inoutRandom.GetNext() < density ? 1 + static_cast<uint32>(inoutRandom.GetNext() * 4.0) : 0);
    }
    return grid;
}

struct RayCounts
{
    int Cast = 0;
    int MinimumHits = 0;
};

/// Cast rays that start outside the grid at both surfaces and require the same face, material and distance.
void RequireOracleAgreement(const VoxelGrid& grid, Random& inoutRandom, const RayCounts& counts)
{
    const Array<Triangle> triangles = CollectTriangles(grid);
    const Vector3d center{0.5 * grid.SizeX, 0.5 * grid.SizeY, 0.5 * grid.SizeZ};
    int hits = 0;
    for (int trial = 0; trial < counts.Cast; ++trial)
    {
        CAPTURE(trial);
        const Vector3d toOrigin{inoutRandom.GetNext() * 2.0 - 1.0,
                                inoutRandom.GetNext() * 2.0 - 1.0,
                                inoutRandom.GetNext() * 2.0 - 1.0};
        const Vector3d target{inoutRandom.GetNext() * grid.SizeX,
                              inoutRandom.GetNext() * grid.SizeY,
                              inoutRandom.GetNext() * grid.SizeZ};
        VoxelRay ray;
        ray.Origin = center + toOrigin * (60.0 / math::Length(toOrigin));
        ray.Direction = target - ray.Origin;
        ray.MaxDistance = 100.0;
        VoxelRayHit oracle;
        REQUIRE(RaycastVoxelCells(grid, ray, oracle) == VoxelStatus::Success);
        const TriangleHit hit = CastTriangles(triangles, ray);
        REQUIRE(hit.IsHit == oracle.IsHit);
        if (oracle.IsHit == true)
        {
            ++hits;
            REQUIRE(GetFaceOfNormal(hit.Normal) == oracle.EnteredFace);
            REQUIRE(hit.Material == oracle.Material);
            REQUIRE(hit.Distance == Catch::Approx(oracle.Distance).margin(1e-12));
        }
    }
    REQUIRE(hits >= counts.MinimumHits);
}
} // namespace

TEST_CASE("A single voxel becomes six outward faces with unmirrored texture axes", "[voxel][mesh]")
{
    VoxelGrid grid = MakeGrid(4, 4, 4);
    SetCell(grid, 1, 2, 3, 2);
    const VoxelChunkMesh mesh = Build(grid);
    REQUIRE(mesh.Vertices.GetSize() == 24);
    REQUIRE(mesh.Indices.GetSize() == 36);
    REQUIRE(mesh.Sections.GetSize() == 1);
    CHECK(mesh.Sections[0].Material == 2);
    const Vector3d center{1.5, 2.5, 3.5};
    float64 area = 0.0;
    for (usize i = 0; i < mesh.Indices.GetSize(); i += CORNERS_PER_TRIANGLE)
    {
        const VoxelMeshVertex& a = mesh.Vertices[mesh.Indices[i]];
        const VoxelMeshVertex& b = mesh.Vertices[mesh.Indices[i + 1]];
        const VoxelMeshVertex& c = mesh.Vertices[mesh.Indices[i + 2]];
        const Vector3d normal = ToDouble(a.NormalGrid);
        const Vector3d firstEdge = ToDouble(b.PositionGrid) - ToDouble(a.PositionGrid);
        const Vector3d secondEdge = ToDouble(c.PositionGrid) - ToDouble(a.PositionGrid);
        const Vector3d cross = math::Cross(firstEdge, secondEdge);
        CHECK(cross == normal);
        area += 0.5 * math::Length(cross);
        // Every corner lies on the face plane half a cell out from the center.
        CHECK(math::Dot(ToDouble(a.PositionGrid) - center, normal) == 0.5);
        CHECK(math::Dot(ToDouble(b.PositionGrid) - center, normal) == 0.5);
        CHECK(math::Dot(ToDouble(c.PositionGrid) - center, normal) == 0.5);
        // V runs down, so an unmirrored face has a negative texture-space area for a front-facing triangle.
        const float32 textureArea = (b.Uv.X - a.Uv.X) * (c.Uv.Y - a.Uv.Y) - (c.Uv.X - a.Uv.X) * (b.Uv.Y - a.Uv.Y);
        CHECK(textureArea == -1.0F);
        if (normal.Y == 0.0)
        {
            // Side faces keep +Y up.
            CHECK(a.Uv.Y == -a.PositionGrid.Y);
        }
    }
    CHECK(area == 6.0);
}

TEST_CASE("Chunk seams hide faces between filled cells and keep faces beside empty ones", "[voxel][mesh]")
{
    // Cells 15 and 16 lie on either side of the seam between chunks 0 and 1 on each axis.
    for (usize axis = 0; axis < 3; ++axis)
    {
        CAPTURE(axis);
        const auto set = [axis](VoxelGrid& inoutGrid, uint32 along, uint16 material) {
            SetCell(inoutGrid, axis == 0 ? along : 1, axis == 1 ? along : 1, axis == 2 ? along : 1, material);
        };
        const VoxelChunkCoordinate second{axis == 0 ? 1U : 0U, axis == 1 ? 1U : 0U, axis == 2 ? 1U : 0U};
        VoxelGrid grid = MakeGrid(axis == 0 ? 20 : 3, axis == 1 ? 20 : 3, axis == 2 ? 20 : 3);
        set(grid, 15, 1);
        CHECK(Build(grid).Indices.GetSize() == usize{6} * VOXEL_FACE_INDEX_COUNT);
        CHECK(Build(grid, second).Indices.IsEmpty() == true);
        // A filled neighbour hides the shared face in both chunks, even when the materials differ.
        set(grid, 16, 2);
        CHECK(Build(grid).Indices.GetSize() == usize{5} * VOXEL_FACE_INDEX_COUNT);
        CHECK(Build(grid, second).Indices.GetSize() == usize{5} * VOXEL_FACE_INDEX_COUNT);
        CHECK(Build(grid, second).Sections[0].Material == 2);
    }
}

TEST_CASE("A filled grid exposes exactly its bounds and shares lattice corners", "[voxel][mesh]")
{
    VoxelGrid grid = MakeGrid(20, 18, 17);
    for (uint16& cell : grid.Cells)
    {
        cell = 1;
    }
    const usize expectedFaces = usize{2} * (20 * 18 + 18 * 17 + 20 * 17);
    CHECK(CollectTriangles(grid).GetSize() == 2 * expectedFaces);
    // Chunk (0, 0, 0) exposes three 16 x 16 sides, each with 17 x 17 shared corners.
    const VoxelChunkMesh corner = Build(grid);
    CHECK(corner.Indices.GetSize() == usize{3} * 16 * 16 * VOXEL_FACE_INDEX_COUNT);
    CHECK(corner.Vertices.GetSize() == usize{3} * 17 * 17);
}

TEST_CASE("Every exposed face of a random grid is emitted once", "[voxel][mesh]")
{
    Random random;
    for (const float64 density : {0.05, 0.5, 0.9})
    {
        CAPTURE(density);
        const VoxelGrid grid = MakeRandomGrid(random, density);
        const usize expected = CountExposedFaces(grid);
        REQUIRE(expected > 0);
        CHECK(CollectTriangles(grid).GetSize() == 2 * expected);
    }
}

TEST_CASE("Chunk mesh triangles agree with the cell oracle on face, material and distance", "[voxel][mesh][raycast]")
{
    Random random;
    SECTION("Random cells across chunk seams")
    {
        RequireOracleAgreement(MakeRandomGrid(random, 0.03), random, { .Cast = 3000, .MinimumHits = 1000 });
    }
    SECTION("Dense cells")
    {
        RequireOracleAgreement(MakeRandomGrid(random, 0.5), random, { .Cast = 1000, .MinimumHits = 900 });
    }
    SECTION("The golden corpus")
    {
        VoxelGrid grid;
        REQUIRE(TryParseVoxelSource(GetVoxelGoldenSource(), grid).IsSuccess() == true);
        RequireOracleAgreement(grid, random, { .Cast = 3000, .MinimumHits = 1500 });
    }
}

TEST_CASE("Chunk mesh rejects a chunk outside the grid and keeps its output", "[voxel][mesh]")
{
    VoxelGrid grid = MakeGrid(17, 4, 4);
    SetCell(grid, 0, 0, 0, 1);
    VoxelChunkMesh mesh = Build(grid);
    const usize vertexCount = mesh.Vertices.GetSize();
    REQUIRE(vertexCount > 0);
    CHECK(GetVoxelChunkCounts(grid).X == 2);
    for (const VoxelChunkCoordinate chunk : {VoxelChunkCoordinate{2, 0, 0}, {0, 1, 0}, {0, 0, 1}})
    {
        const VoxelResult result = TryBuildVoxelChunkMesh(grid, chunk, mesh);
        CHECK(result.Status == VoxelStatus::InvalidArgument);
        CHECK(result.Field == "chunk");
        CHECK(mesh.Vertices.GetSize() == vertexCount);
    }
    // An empty chunk succeeds with an empty mesh.
    REQUIRE(TryBuildVoxelChunkMesh(grid, {1, 0, 0}, mesh).IsSuccess() == true);
    CHECK(mesh.Vertices.IsEmpty() == true);
    CHECK(mesh.Sections.IsEmpty() == true);
}

TEST_CASE("Material meshes hold every chunk's faces once, by palette index", "[voxel][mesh]")
{
    Random random;
    const VoxelGrid grid = MakeRandomGrid(random, 0.2);
    VoxelChunkMeshCache cache;
    REQUIRE(cache.TryBuild(grid).IsSuccess() == true);
    Array<VoxelMaterialMesh> meshes;
    REQUIRE(TryBuildVoxelMaterialMeshes(cache, meshes) == true);

    // Sum each material's outward area moments: they identify the faces without depending on vertex order.
    struct Moment final
    {
        usize IndexCount = 0;
        math::Vector3d Sum{};
    };
    std::map<uint16, Moment> expected;
    const auto accumulate = [](Moment& inoutMoment, math::Vector3 position, math::Vector3 normal) {
        ++inoutMoment.IndexCount;
        const float64 along = static_cast<float64>(math::Dot(position, normal));
        inoutMoment.Sum = inoutMoment.Sum + math::Vector3d{static_cast<float64>(position.X) * along,
                                                           static_cast<float64>(position.Y) * along,
                                                           static_cast<float64>(position.Z) * along};
    };
    const VoxelChunkCoordinate counts = cache.GetChunkCounts();
    for (uint32 z = 0; z < counts.Z; ++z)
    {
        for (uint32 y = 0; y < counts.Y; ++y)
        {
            for (uint32 x = 0; x < counts.X; ++x)
            {
                const VoxelChunkMesh* chunkOrNull = cache.GetChunkMeshOrNull({x, y, z});
                REQUIRE(chunkOrNull != nullptr);
                for (const VoxelMeshSection& section : chunkOrNull->Sections)
                {
                    for (usize i = 0; i < section.IndexCount; ++i)
                    {
                        const VoxelMeshVertex& vertex =
                            chunkOrNull->Vertices[chunkOrNull->Indices[section.FirstIndex + i]];
                        accumulate(expected[section.Material], vertex.PositionGrid, vertex.NormalGrid);
                    }
                }
            }
        }
    }
    REQUIRE(meshes.GetSize() == expected.size());
    for (const VoxelMaterialMesh& mesh : meshes)
    {
        REQUIRE(expected.contains(mesh.Material) == true);
        REQUIRE(mesh.NormalGrid.GetSize() == mesh.PositionGrid.GetSize());
        REQUIRE(mesh.Uv.GetSize() == mesh.PositionGrid.GetSize());
        Moment actual;
        for (const uint32 index : mesh.Indices)
        {
            REQUIRE(index < mesh.PositionGrid.GetSize());
            accumulate(actual, mesh.PositionGrid[index], mesh.NormalGrid[index]);
        }
        CHECK(actual.IndexCount == expected[mesh.Material].IndexCount);
        CHECK(actual.Sum == expected[mesh.Material].Sum);
    }
}

TEST_CASE("A palette entry's emission keeps its luminance and tint", "[voxel][mesh]")
{
    constexpr float32 NITS = 200.0F;
    const VoxelSurface red = ResolveVoxelSurface(
    {
        .Red = 255,
        .Roughness = 51,
        .Metallic = 255,
        .EmissionNits = NITS,
    });
    CHECK(red.BaseColor.X == 1.0F);
    CHECK(red.BaseColor.Y == 0.0F);
    CHECK(red.Roughness == Catch::Approx(0.2F));
    CHECK(red.Metallic == 1.0F);
    CHECK(red.EmissionNits.X == Catch::Approx(NITS / 0.2126F));
    CHECK(red.EmissionNits.Y == 0.0F);
    const VoxelSurface black = ResolveVoxelSurface({ .EmissionNits = NITS });
    CHECK(black.EmissionNits.X == NITS);
    CHECK(black.EmissionNits.Z == NITS);
    CHECK(ResolveVoxelSurface({ .Red = 255 }).EmissionNits.X == 0.0F);
}
