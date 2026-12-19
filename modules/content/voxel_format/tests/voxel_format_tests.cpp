// Header self-sufficiency and layout contract for Ludus::VoxelFormat.

#include <ludus/content/voxel_format/luvox.h>

#include <catch2/catch_test_macros.hpp>

namespace format = ludus::content::voxel_format;

TEST_CASE("LUVOX header offsets match the v1 wire format", "[voxel_format]")
{
    REQUIRE(format::MAGIC.size() == 8);
    REQUIRE(format::MAGIC.back() == '\0');
    REQUIRE(format::FORMAT_VERSION_OFFSET == 8);
    REQUIRE(format::CELL_SIZE_OFFSET == 12);
    REQUIRE(format::SIZE_X_OFFSET == 16);
    REQUIRE(format::SIZE_Y_OFFSET == 20);
    REQUIRE(format::SIZE_Z_OFFSET == 24);
    REQUIRE(format::PALETTE_COUNT_OFFSET == 28);
    REQUIRE(format::MIXED_CHUNK_COUNT_OFFSET == 32);
    REQUIRE(format::BLOCK_COUNT_OFFSET == 36);
    REQUIRE(format::HEADER_BYTES == 40);
}

TEST_CASE("LUVOX record fields match the v1 wire format", "[voxel_format]")
{
    REQUIRE(format::PALETTE_ROUGHNESS_FIELD == 3);
    REQUIRE(format::PALETTE_METALLIC_FIELD == 4);
    REQUIRE(format::PALETTE_EMISSION_FIELD == 5);
    REQUIRE(format::PALETTE_RECORD_BYTES == 9);
    REQUIRE(format::CHUNK_MATERIAL_FIELD == 2);
    REQUIRE(format::CHUNK_MIXED_INDEX_FIELD == 4);
    REQUIRE(format::CHUNK_RECORD_BYTES == 8);
    REQUIRE(format::BLOCK_REFERENCE_MATERIAL_FIELD == 2);
    REQUIRE(format::BLOCK_REFERENCE_BLOCK_FIELD == 4);
    REQUIRE(format::BLOCK_REFERENCE_BYTES == 8);
    REQUIRE(format::BLOCK_RECORD_BYTES == 128);
}

TEST_CASE("LUVOX hierarchy constants describe 4^3 blocks of 4^3 cells", "[voxel_format]")
{
    REQUIRE(format::BLOCK_CELLS == 64);
    REQUIRE(format::CHUNK_EDGE_CELLS == 16);
    REQUIRE(format::GetCoveringCount(1, format::CHUNK_EDGE_CELLS) == 1);
    REQUIRE(format::GetCoveringCount(16, format::CHUNK_EDGE_CELLS) == 1);
    REQUIRE(format::GetCoveringCount(17, format::CHUNK_EDGE_CELLS) == 2);
    REQUIRE(format::GetCoveringCount(format::MAX_GRID_EDGE_CELLS, format::BLOCK_EDGE_CELLS) == 512);
    REQUIRE(format::MAX_PALETTE_ENTRIES == 65535);
}
