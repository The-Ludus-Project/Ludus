// LUVOX cook: chunk and block classification, block sharing, determinism, exact decoding and decoder rejection.

#include "voxel_test_support.h"

#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/content/voxel_format/luvox.h>

#include <voxel_golden_corpus.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::content::voxel;
using namespace ludus::content::voxel::testing;
namespace format = ludus::content::voxel_format;
using ludus::foundation::Array;
using ludus::foundation::uint16;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::uint8;

Array<uint8> CookGolden(VoxelCookStatistics* outStatisticsOrNull = nullptr)
{
    VoxelGrid grid;
    REQUIRE(TryParseVoxelSource(GetVoxelGoldenSource(), grid).Status == VoxelStatus::Success);
    Array<uint8> bytes;
    REQUIRE(TryCookVoxelGrid(grid, bytes, outStatisticsOrNull).Status == VoxelStatus::Success);
    return bytes;
}

uint32 ReadUint32(const Array<uint8>& bytes, usize offset)
{
    uint32 value = 0;
    REQUIRE(ludus::foundation::TryReadLittleEndian(
                ludus::foundation::BorrowedView<const uint8>(bytes.GetData() + offset, bytes.GetSize() - offset),
                value) == true);
    return value;
}

uint16 ReadUint16(const Array<uint8>& bytes, usize offset)
{
    uint16 value = 0;
    REQUIRE(ludus::foundation::TryReadLittleEndian(
                ludus::foundation::BorrowedView<const uint8>(bytes.GetData() + offset, bytes.GetSize() - offset),
                value) == true);
    return value;
}

void WriteUint32(Array<uint8>& inoutBytes, usize offset, uint32 value)
{
    REQUIRE(ludus::foundation::TryWriteLittleEndian(
                value,
                ludus::foundation::BorrowedView<uint8>(inoutBytes.GetData() + offset, inoutBytes.GetSize() - offset)) ==
            true);
}

void WriteUint16(Array<uint8>& inoutBytes, usize offset, uint16 value)
{
    REQUIRE(ludus::foundation::TryWriteLittleEndian(
                value,
                ludus::foundation::BorrowedView<uint8>(inoutBytes.GetData() + offset, inoutBytes.GetSize() - offset)) ==
            true);
}

/// Table offsets of a cooked asset, read from its header.
struct Layout
{
    usize Palette;
    usize Chunks;
    usize References;
    usize Blocks;
};

Layout ReadLayout(const Array<uint8>& bytes)
{
    const usize paletteCount = ReadUint32(bytes, format::PALETTE_COUNT_OFFSET);
    const usize mixedChunks = ReadUint32(bytes, format::MIXED_CHUNK_COUNT_OFFSET);
    const usize chunkCount = usize{format::GetCoveringCount(ReadUint32(bytes, format::SIZE_X_OFFSET), 16)} *
                             format::GetCoveringCount(ReadUint32(bytes, format::SIZE_Y_OFFSET), 16) *
                             format::GetCoveringCount(ReadUint32(bytes, format::SIZE_Z_OFFSET), 16);
    Layout layout{};
    layout.Palette = format::HEADER_BYTES;
    layout.Chunks = layout.Palette + paletteCount * format::PALETTE_RECORD_BYTES;
    layout.References = layout.Chunks + chunkCount * format::CHUNK_RECORD_BYTES;
    layout.Blocks = layout.References + mixedChunks * format::BLOCK_CELLS * format::BLOCK_REFERENCE_BYTES;
    return layout;
}

/// Deterministic generator for randomized grids (64-bit LCG, Knuth's MMIX constants).
class Lcg
{
public:
    explicit Lcg(uint64 seed) : mState(seed) {}
    uint32 Next(uint32 bound)
    {
        mState = mState * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<uint32>((mState >> 33) % bound);
    }

private:
    uint64 mState;
};

/// A grid with repeated tiles, solid regions, noise and empty space, so every node kind and sharing occur.
VoxelGrid MakeRandomGrid(Lcg& inoutRandom)
{
    const uint32 sizeX = 1 + inoutRandom.Next(40);
    const uint32 sizeY = 1 + inoutRandom.Next(40);
    const uint32 sizeZ = 1 + inoutRandom.Next(40);
    VoxelGrid grid = MakeGrid(sizeX, sizeY, sizeZ, 1 + inoutRandom.Next(5));
    const uint32 paletteCount = static_cast<uint32>(grid.Palette.GetSize());
    const uint32 mode = inoutRandom.Next(3);
    for (uint32 z = 0; z < sizeZ; ++z)
    {
        for (uint32 y = 0; y < sizeY; ++y)
        {
            for (uint32 x = 0; x < sizeX; ++x)
            {
                uint16 value = 0;
                if (mode == 0)
                {
                    value = static_cast<uint16>(((x + 2 * y + 3 * z) % 4 == 0) ? 1 : 0);
                }
                else if (mode == 1)
                {
                    value = static_cast<uint16>(y < sizeY / 2 ? 1 + (z / 16) % paletteCount : 0);
                }
                else
                {
                    value = static_cast<uint16>(inoutRandom.Next(4) == 0 ? 1 + inoutRandom.Next(paletteCount) : 0);
                }
                SetCell(grid, x, y, z, value);
            }
        }
    }
    return grid;
}
} // namespace

TEST_CASE("Voxel cook classifies the golden chunks and shares identical blocks", "[voxel][cook]")
{
    VoxelCookStatistics statistics;
    const Array<uint8> bytes = CookGolden(&statistics);
    REQUIRE(statistics.ChunkCount == 8);
    REQUIRE(statistics.EmptyChunkCount == 4);
    REQUIRE(statistics.UniformChunkCount == 1);
    REQUIRE(statistics.MixedChunkCount == 3);
    REQUIRE(statistics.UniformBlockReferenceCount == 1);
    REQUIRE(statistics.MixedBlockReferenceCount == 19);
    REQUIRE(statistics.EmptyBlockReferenceCount == 172);
    REQUIRE(statistics.StoredBlockCount == 5);
    REQUIRE(statistics.ByteCount == bytes.GetSize());

    const Layout layout = ReadLayout(bytes);
    REQUIRE(bytes.GetSize() == layout.Blocks + 5 * format::BLOCK_RECORD_BYTES);
    // Chunk (0, 0, 0) is uniform material 1; chunk (1, 0, 0) is the first mixed chunk.
    REQUIRE(ReadUint16(bytes, layout.Chunks + format::CHUNK_KIND_FIELD) ==
            static_cast<uint16>(format::VoxelNodeKind::Uniform));
    REQUIRE(ReadUint16(bytes, layout.Chunks + format::CHUNK_MATERIAL_FIELD) == 1);
    const usize secondChunk = layout.Chunks + format::CHUNK_RECORD_BYTES;
    REQUIRE(ReadUint16(bytes, secondChunk + format::CHUNK_KIND_FIELD) ==
            static_cast<uint16>(format::VoxelNodeKind::Mixed));
    REQUIRE(ReadUint32(bytes, secondChunk + format::CHUNK_MIXED_INDEX_FIELD) == 0);
    // Its 15 half-filled blocks all name stored block 0; block (0, 1, 0) is uniform material 2.
    usize sharedReferences = 0;
    for (usize block = 0; block < format::BLOCK_CELLS; ++block)
    {
        const usize reference = layout.References + block * format::BLOCK_REFERENCE_BYTES;
        const uint16 kind = ReadUint16(bytes, reference + format::BLOCK_REFERENCE_KIND_FIELD);
        if (kind == static_cast<uint16>(format::VoxelNodeKind::Mixed))
        {
            REQUIRE(ReadUint32(bytes, reference + format::BLOCK_REFERENCE_BLOCK_FIELD) == 0);
            ++sharedReferences;
        }
        if (block == 4)
        {
            REQUIRE(kind == static_cast<uint16>(format::VoxelNodeKind::Uniform));
            REQUIRE(ReadUint16(bytes, reference + format::BLOCK_REFERENCE_MATERIAL_FIELD) == 2);
        }
    }
    REQUIRE(sharedReferences == 15);
}

TEST_CASE("Voxel cook decodes uniform, empty and shared blocks back to the source cells", "[voxel][cook]")
{
    VoxelGrid source;
    REQUIRE(TryParseVoxelSource(GetVoxelGoldenSource(), source).Status == VoxelStatus::Success);
    Array<uint8> bytes;
    REQUIRE(TryCookVoxelGrid(source, bytes).Status == VoxelStatus::Success);
    VoxelGrid decoded;
    VoxelCookStatistics statistics;
    REQUIRE(TryDecodeVoxelAsset(bytes.AsView(), decoded, &statistics).Status == VoxelStatus::Success);
    REQUIRE(AreGridsEqual(decoded, source) == true);
    REQUIRE(statistics.StoredBlockCount == 5);
    REQUIRE(statistics.MixedBlockReferenceCount == 19);
    // A uniform chunk, a shared block in two positions, the uniform block and an empty chunk.
    REQUIRE(GetVoxelCell(decoded, 7, 7, 7) == 1);
    REQUIRE(GetVoxelCell(decoded, 17, 1, 1) == 2);
    REQUIRE(GetVoxelCell(decoded, 18, 1, 1) == 0);
    REQUIRE(GetVoxelCell(decoded, 17, 13, 14) == 2);
    REQUIRE(GetVoxelCell(decoded, 19, 13, 14) == 0);
    REQUIRE(GetVoxelCell(decoded, 19, 6, 2) == 2);
    REQUIRE(GetVoxelCell(decoded, 18, 17, 16) == 0);
}

TEST_CASE("Voxel cook is deterministic and decodes exactly across randomized grids", "[voxel][cook]")
{
    Lcg random(0x7e11d00dULL);
    for (int trial = 0; trial < 200; ++trial)
    {
        CAPTURE(trial);
        const VoxelGrid grid = MakeRandomGrid(random);
        Array<uint8> first;
        Array<uint8> second;
        VoxelCookStatistics statistics;
        REQUIRE(TryCookVoxelGrid(grid, first, &statistics).Status == VoxelStatus::Success);
        REQUIRE(TryCookVoxelGrid(grid, second).Status == VoxelStatus::Success);
        REQUIRE(first == second);
        REQUIRE(statistics.StoredBlockCount <= statistics.MixedBlockReferenceCount);
        VoxelGrid decoded;
        VoxelCookStatistics decodedStatistics;
        REQUIRE(TryDecodeVoxelAsset(first.AsView(), decoded, &decodedStatistics).Status == VoxelStatus::Success);
        REQUIRE(AreGridsEqual(decoded, grid) == true);
        REQUIRE(decodedStatistics.StoredBlockCount == statistics.StoredBlockCount);
        REQUIRE(decodedStatistics.MixedChunkCount == statistics.MixedChunkCount);
        // Decoding and recooking reproduces the bytes: the decoder accepts only canonical assets.
        Array<uint8> recooked;
        REQUIRE(TryCookVoxelGrid(decoded, recooked).Status == VoxelStatus::Success);
        REQUIRE(recooked == first);
    }
}

TEST_CASE("Voxel cook writes positive zero for unlit palette entries", "[voxel][cook]")
{
    VoxelGrid grid = MakeGrid(1, 1, 1, 1);
    grid.Palette[0].EmissionNits = -0.0F;
    Array<uint8> bytes;
    REQUIRE(TryCookVoxelGrid(grid, bytes).Status == VoxelStatus::Success);
    REQUIRE(ReadUint32(bytes, format::HEADER_BYTES + format::PALETTE_EMISSION_FIELD) == 0);
}

TEST_CASE("Voxel cook rejects an invalid grid without changing the output", "[voxel][cook]")
{
    Array<uint8> bytes;
    bytes.Add(42);
    VoxelGrid outOfPalette = MakeGrid(2, 2, 2, 1);
    SetCell(outOfPalette, 1, 1, 1, 2);
    REQUIRE(TryCookVoxelGrid(outOfPalette, bytes).Status == VoxelStatus::OutOfRange);
    VoxelGrid emissive = MakeGrid(2, 2, 2, 1);
    emissive.Palette[0].EmissionNits = 20000.0F;
    REQUIRE(TryCookVoxelGrid(emissive, bytes).Status == VoxelStatus::OutOfRange);
    VoxelGrid wrongCells = MakeGrid(2, 2, 2, 1);
    wrongCells.Cells.RemoveLast();
    REQUIRE(TryCookVoxelGrid(wrongCells, bytes).Status == VoxelStatus::InvalidArgument);
    VoxelGrid empty;
    REQUIRE(TryCookVoxelGrid(empty, bytes).Status == VoxelStatus::OutOfRange);
    VoxelGrid noCellSize = MakeGrid(1, 1, 1);
    noCellSize.CellSizeMicrometres = 0;
    REQUIRE(TryCookVoxelGrid(noCellSize, bytes).Status == VoxelStatus::OutOfRange);
    REQUIRE(bytes.GetSize() == 1);
    REQUIRE(bytes[0] == 42);
}

TEST_CASE("Voxel decoder rejects truncated, oversized and non-canonical assets without changing the grid",
          "[voxel][cook]")
{
    const Array<uint8> golden = CookGolden();
    const Layout layout = ReadLayout(golden);

    for (usize length = 0; length < golden.GetSize(); length += 7)
    {
        CAPTURE(length);
        VoxelGrid grid = MakeSentinelGrid();
        const VoxelResult result =
            TryDecodeVoxelAsset(ludus::foundation::BorrowedView<const uint8>(golden.GetData(), length), grid);
        CHECK(result.Status == VoxelStatus::Truncated);
        CHECK(IsSentinelGrid(grid) == true);
    }

    struct Corruption
    {
        const char* Name;
        Array<uint8> Bytes;
        VoxelStatus Status;
    };
    Array<Corruption> corruptions;
    const auto corrupt = [&](const char* name, VoxelStatus status, auto&& edit) {
        Array<uint8> bytes = golden;
        edit(bytes);
        corruptions.Add(Corruption{name, bytes, status});
    };
    corrupt("trailing byte", VoxelStatus::InvalidSyntax, [](Array<uint8>& inoutBytes) { inoutBytes.Add(0); });
    corrupt("magic", VoxelStatus::InvalidSyntax, [](Array<uint8>& inoutBytes) { inoutBytes[0] = 'X'; });
    corrupt("version", VoxelStatus::UnsupportedVersion, [](Array<uint8>& inoutBytes) {
        WriteUint32(inoutBytes, format::FORMAT_VERSION_OFFSET, 2);
    });
    corrupt("cell size", VoxelStatus::OutOfRange, [](Array<uint8>& inoutBytes) {
        WriteUint32(inoutBytes, format::CELL_SIZE_OFFSET, 0);
    });
    corrupt("grid edge", VoxelStatus::OutOfRange, [](Array<uint8>& inoutBytes) {
        WriteUint32(inoutBytes, format::SIZE_Y_OFFSET, 4096);
    });
    corrupt("palette count", VoxelStatus::CapacityExceeded, [](Array<uint8>& inoutBytes) {
        WriteUint32(inoutBytes, format::PALETTE_COUNT_OFFSET, 70000);
    });
    corrupt("mixed chunk count", VoxelStatus::OutOfRange, [](Array<uint8>& inoutBytes) {
        WriteUint32(inoutBytes, format::MIXED_CHUNK_COUNT_OFFSET, 9);
    });
    corrupt("block count", VoxelStatus::OutOfRange, [](Array<uint8>& inoutBytes) {
        WriteUint32(inoutBytes, format::BLOCK_COUNT_OFFSET, 3 * 64 + 1);
    });
    corrupt("negative zero emission", VoxelStatus::NonCanonical, [&](Array<uint8>& inoutBytes) {
        WriteUint32(inoutBytes, layout.Palette + format::PALETTE_EMISSION_FIELD, uint32{1} << 31);
    });
    corrupt("NaN emission", VoxelStatus::OutOfRange, [&](Array<uint8>& inoutBytes) {
        WriteUint32(inoutBytes, layout.Palette + format::PALETTE_EMISSION_FIELD, 0x7fc00000U);
    });
    corrupt("chunk kind", VoxelStatus::OutOfRange, [&](Array<uint8>& inoutBytes) {
        WriteUint16(inoutBytes, layout.Chunks + format::CHUNK_KIND_FIELD, 3);
    });
    corrupt("chunk kind above 8 bits", VoxelStatus::OutOfRange, [&](Array<uint8>& inoutBytes) {
        // 0x0100 narrows to Empty in an 8-bit enum; the decoder must still reject it.
        WriteUint16(inoutBytes, layout.Chunks + format::CHUNK_KIND_FIELD, 0x0100);
    });
    corrupt("uniform material past palette", VoxelStatus::OutOfRange, [&](Array<uint8>& inoutBytes) {
        WriteUint16(inoutBytes, layout.Chunks + format::CHUNK_MATERIAL_FIELD, 4);
    });
    corrupt("empty chunk with material", VoxelStatus::NonCanonical, [&](Array<uint8>& inoutBytes) {
        WriteUint16(inoutBytes, layout.Chunks + 3 * format::CHUNK_RECORD_BYTES + format::CHUNK_MATERIAL_FIELD, 1);
    });
    corrupt("uniform chunk past the grid", VoxelStatus::NonCanonical, [&](Array<uint8>& inoutBytes) {
        const usize chunk = layout.Chunks + 3 * format::CHUNK_RECORD_BYTES;
        WriteUint16(inoutBytes, chunk + format::CHUNK_KIND_FIELD, static_cast<uint16>(format::VoxelNodeKind::Uniform));
        WriteUint16(inoutBytes, chunk + format::CHUNK_MATERIAL_FIELD, 1);
    });
    corrupt("mixed chunk number", VoxelStatus::NonCanonical, [&](Array<uint8>& inoutBytes) {
        WriteUint32(inoutBytes, layout.Chunks + format::CHUNK_RECORD_BYTES + format::CHUNK_MIXED_INDEX_FIELD, 1);
    });
    corrupt("mixed chunk of empty blocks", VoxelStatus::NonCanonical, [&](Array<uint8>& inoutBytes) {
        // The third mixed chunk, (0, 0, 1), holds one mixed block; make it empty.
        const usize run = layout.References + usize{2} * format::BLOCK_CELLS * format::BLOCK_REFERENCE_BYTES;
        for (usize block = 0; block < format::BLOCK_CELLS; ++block)
        {
            const usize reference = run + block * format::BLOCK_REFERENCE_BYTES;
            WriteUint16(inoutBytes, reference + format::BLOCK_REFERENCE_KIND_FIELD, 0);
            WriteUint32(inoutBytes, reference + format::BLOCK_REFERENCE_BLOCK_FIELD, 0);
        }
    });
    corrupt("block number skips ahead", VoxelStatus::NonCanonical, [&](Array<uint8>& inoutBytes) {
        // Block (0, 0, 0) of chunk (1, 0, 0) is the first reference; it must name block 0.
        WriteUint32(inoutBytes, layout.References + format::BLOCK_REFERENCE_BLOCK_FIELD, 1);
    });
    corrupt("block cell past palette", VoxelStatus::OutOfRange, [&](Array<uint8>& inoutBytes) {
        WriteUint16(inoutBytes, layout.Blocks, 9);
    });
    corrupt("uniform stored block", VoxelStatus::NonCanonical, [&](Array<uint8>& inoutBytes) {
        for (usize cell = 0; cell < format::BLOCK_CELLS; ++cell)
        {
            WriteUint16(inoutBytes, layout.Blocks + cell * sizeof(uint16), 2);
        }
    });
    corrupt("duplicate stored block", VoxelStatus::NonCanonical, [&](Array<uint8>& inoutBytes) {
        for (usize cell = 0; cell < format::BLOCK_CELLS; ++cell)
        {
            const uint16 value = ReadUint16(inoutBytes, layout.Blocks + cell * sizeof(uint16));
            WriteUint16(inoutBytes, layout.Blocks + format::BLOCK_RECORD_BYTES + cell * sizeof(uint16), value);
        }
    });
    corrupt("block fills cells outside the grid", VoxelStatus::NonCanonical, [&](Array<uint8>& inoutBytes) {
        // Stored block 1 is box C's block at (0, 16, 0); its local y = 2 cells lie at y = 18, outside the grid.
        const usize block = layout.Blocks + format::BLOCK_RECORD_BYTES;
        const usize localCell = (0 * 4 + 2) * 4 + 0;
        WriteUint16(inoutBytes, block + localCell * sizeof(uint16), 1);
    });

    for (const Corruption& corruption : corruptions)
    {
        CAPTURE(corruption.Name);
        VoxelGrid grid = MakeSentinelGrid();
        VoxelCookStatistics statistics;
        statistics.ChunkCount = 77;
        const VoxelResult result = TryDecodeVoxelAsset(corruption.Bytes.AsView(), grid, &statistics);
        CHECK(result.Status == corruption.Status);
        CHECK(IsSentinelGrid(grid) == true);
        CHECK(statistics.ChunkCount == 77);
    }
}
