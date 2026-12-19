// Native side of the shared voxel golden corpus; tools/web-voxel-probe and the SDK consumer check the same digest.

#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/content/voxel/voxel_source.h>

#include <voxel_golden_corpus.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::content::voxel;
using namespace ludus::content::voxel::testing;

TEST_CASE("Voxel golden corpus reproduces the recorded digest", "[voxel][golden]")
{
    ludus::foundation::Fingerprint128 digest{};
    REQUIRE(TryComputeVoxelGoldenDigest(digest) == true);
    CAPTURE(digest.Low, digest.High);
    REQUIRE(digest.Low == EXPECTED_VOXEL_GOLDEN_DIGEST.Low);
    REQUIRE(digest.High == EXPECTED_VOXEL_GOLDEN_DIGEST.High);
    REQUIRE(RunVoxelGoldenCorpus() == true);
}

TEST_CASE("Voxel golden rays hit the decoded corpus where the scene places its cells", "[voxel][golden]")
{
    VoxelGrid source;
    REQUIRE(TryParseVoxelSource(GetVoxelGoldenSource(), source).Status == VoxelStatus::Success);
    ludus::foundation::Array<ludus::foundation::uint8> bytes;
    REQUIRE(TryCookVoxelGrid(source, bytes).Status == VoxelStatus::Success);
    VoxelGrid grid;
    REQUIRE(TryDecodeVoxelAsset(bytes.AsView(), grid).Status == VoxelStatus::Success);
    const auto cast = [&grid](ludus::foundation::math::Vector3d origin, ludus::foundation::math::Vector3d direction) {
        VoxelRayHit hit;
        REQUIRE(RaycastVoxelCells(grid, VoxelRay{origin, direction, 1.0e9}, hit) == VoxelStatus::Success);
        return hit;
    };
    struct Expected
    {
        ludus::foundation::math::Vector3d Origin;
        ludus::foundation::math::Vector3d Direction;
        bool IsHit;
        ludus::foundation::uint32 X;
        ludus::foundation::uint32 Y;
        ludus::foundation::uint32 Z;
        ludus::foundation::uint16 Material;
        VoxelFace Face;
        ludus::foundation::float64 Distance;
    };
    const Expected expectations[] = {
        {{-1.0, 8.5, 8.5}, {1.0, 0.0, 0.0}, true, 0, 8, 8, 1, VoxelFace::NegativeX, 1.0},
        {{19.5, 8.5, 8.5}, {-1.0, 0.0, 0.0}, true, 17, 8, 8, 2, VoxelFace::PositiveX, 1.5},
        {{19.5, 5.5, 2.5}, {-1.0, 0.0, 0.0}, true, 19, 5, 2, 2, VoxelFace::None, 0.0},
        {{2.5, 30.0, 2.5}, {0.0, -1.0, 0.0}, true, 2, 17, 2, 3, VoxelFace::PositiveY, 12.0},
        {{-2.0, -2.0, 8.5}, {1.0, 1.0, 0.0}, true, 0, 0, 8, 1, VoxelFace::NegativeX, 2.0},
        {{-1.0, 16.0, 8.5}, {1.0, 0.0, 0.0}, false, 0, 0, 0, 0, VoxelFace::None, 0.0},
        {{9.5, 17.5, 30.0}, {0.0, 0.0, -1.0}, true, 9, 17, 13, 3, VoxelFace::PositiveZ, 16.0},
    };
    for (const Expected& expected : expectations)
    {
        const VoxelRayHit hit = cast(expected.Origin, expected.Direction);
        CHECK(hit.IsHit == expected.IsHit);
        CHECK(hit.CellX == expected.X);
        CHECK(hit.CellY == expected.Y);
        CHECK(hit.CellZ == expected.Z);
        CHECK(hit.Material == expected.Material);
        CHECK(hit.EnteredFace == expected.Face);
        CHECK(hit.Distance == expected.Distance);
    }
}
