#include <ludus/content/voxel/voxel_cook.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <ludus/content/voxel_format/luvox.h>

#include "internal/voxel_detail.h"

#include <bit>

namespace ludus::content::voxel
{
namespace
{
using foundation::uint64;
using voxel_format::VoxelNodeKind;

constexpr uint32 BLOCK_EDGE = voxel_format::BLOCK_EDGE_CELLS;
constexpr uint32 CHUNK_EDGE = voxel_format::CHUNK_EDGE_CELLS;
constexpr usize BLOCK_CELLS = voxel_format::BLOCK_CELLS;
/// Bit pattern of binary32 negative zero, which canonical palettes store as positive zero.
constexpr uint32 NEGATIVE_ZERO_BITS = uint32{1} << 31;

using BlockCells = foundation::StaticArray<uint16, voxel_format::BLOCK_CELLS>;

/// Kind, palette index and child number of one chunk or block.
struct NodeRecord final
{
    VoxelNodeKind Kind = VoxelNodeKind::Empty;
    uint16 Material = 0;
    uint32 Index = 0;
};

/// Cell coordinates of a chunk or block's minimum corner.
struct CellOrigin final
{
    uint32 X = 0;
    uint32 Y = 0;
    uint32 Z = 0;
};

[[nodiscard]] CellOrigin GetBlockOrigin(const CellOrigin& chunk, usize block) noexcept
{
    const uint32 blockIndex = static_cast<uint32>(block);
    return CellOrigin
    {
        .X = chunk.X + (blockIndex % BLOCK_EDGE) * BLOCK_EDGE,
        .Y = chunk.Y + (blockIndex / BLOCK_EDGE % BLOCK_EDGE) * BLOCK_EDGE,
        .Z = chunk.Z + (blockIndex / (BLOCK_EDGE * BLOCK_EDGE)) * BLOCK_EDGE,
    };
}

[[nodiscard]] CellOrigin GetCellOffset(usize cell) noexcept
{
    const uint32 cellIndex = static_cast<uint32>(cell);
    return CellOrigin
    {
        .X = cellIndex % BLOCK_EDGE,
        .Y = cellIndex / BLOCK_EDGE % BLOCK_EDGE,
        .Z = cellIndex / (BLOCK_EDGE * BLOCK_EDGE),
    };
}

/// Kind that ReadNode stores for a word above Mixed, so narrowing to the enum's 8-bit base cannot make it valid.
constexpr VoxelNodeKind INVALID_KIND = static_cast<VoxelNodeKind>(static_cast<uint8>(VoxelNodeKind::Mixed) + 1);

[[nodiscard]] bool IsKindValid(VoxelNodeKind kind) noexcept
{
    return static_cast<uint8>(kind) <= static_cast<uint8>(VoxelNodeKind::Mixed);
}

void GatherBlock(const VoxelGrid& grid, const CellOrigin& origin, BlockCells& outCells) noexcept
{
    usize i = 0;
    for (uint32 z = 0; z < BLOCK_EDGE; ++z)
    {
        for (uint32 y = 0; y < BLOCK_EDGE; ++y)
        {
            for (uint32 x = 0; x < BLOCK_EDGE; ++x)
            {
                outCells[i] = GetVoxelCell(grid, origin.X + x, origin.Y + y, origin.Z + z);
                ++i;
            }
        }
    }
}

[[nodiscard]] NodeRecord ClassifyBlock(const BlockCells& cells) noexcept
{
    const uint16 first = cells[0];
    for (usize i = 1; i < BLOCK_CELLS; ++i)
    {
        if (cells[i] != first)
        {
            return NodeRecord{ .Kind = VoxelNodeKind::Mixed };
        }
    }
    if (first == voxel_format::EMPTY_CELL)
    {
        return NodeRecord{};
    }
    return NodeRecord{ .Kind = VoxelNodeKind::Uniform, .Material = first };
}

[[nodiscard]] bool IsBoxInside(const VoxelGrid& grid, const CellOrigin& origin, uint32 edge) noexcept
{
    return uint64{origin.X} + edge <= grid.SizeX && uint64{origin.Y} + edge <= grid.SizeY &&
           uint64{origin.Z} + edge <= grid.SizeZ;
}

[[nodiscard]] uint32 EncodeEmission(float32 emissionNits) noexcept
{
    return emissionNits == 0.0F ? 0U : std::bit_cast<uint32>(emissionNits);
}

void WriteNode(foundation::Array<uint8>& inoutBytes, usize offset, const NodeRecord& node) noexcept
{
    static_assert(voxel_format::CHUNK_KIND_FIELD == voxel_format::BLOCK_REFERENCE_KIND_FIELD &&
                      voxel_format::CHUNK_MATERIAL_FIELD == voxel_format::BLOCK_REFERENCE_MATERIAL_FIELD &&
                      voxel_format::CHUNK_MIXED_INDEX_FIELD == voxel_format::BLOCK_REFERENCE_BLOCK_FIELD,
                  "chunk records and block references share one field layout");
    detail::WriteField(inoutBytes, offset + voxel_format::CHUNK_KIND_FIELD, static_cast<uint16>(node.Kind));
    detail::WriteField(inoutBytes, offset + voxel_format::CHUNK_MATERIAL_FIELD, node.Material);
    detail::WriteField(inoutBytes, offset + voxel_format::CHUNK_MIXED_INDEX_FIELD, node.Index);
}

[[nodiscard]] NodeRecord ReadNode(foundation::BorrowedView<const uint8> bytes, usize offset) noexcept
{
    NodeRecord node;
    const uint16 kind = detail::ReadField<uint16>(bytes, offset + voxel_format::CHUNK_KIND_FIELD);
    node.Kind = kind <= static_cast<uint16>(VoxelNodeKind::Mixed) ? static_cast<VoxelNodeKind>(kind) : INVALID_KIND;
    node.Material = detail::ReadField<uint16>(bytes, offset + voxel_format::CHUNK_MATERIAL_FIELD);
    node.Index = detail::ReadField<uint32>(bytes, offset + voxel_format::CHUNK_MIXED_INDEX_FIELD);
    return node;
}

/// Byte layout of the tables that follow a header.
struct TableLayout final
{
    uint64 PaletteOffset = 0;
    uint64 ChunkOffset = 0;
    uint64 ReferenceOffset = 0;
    uint64 BlockOffset = 0;
    uint64 EndOffset = 0;
};

// NOLINTBEGIN(bugprone-easily-swappable-parameters): the record counts in file order.
[[nodiscard]] TableLayout
ComputeLayout(uint64 paletteCount, uint64 chunkCount, uint64 mixedChunkCount, uint64 blockCount) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    TableLayout layout;
    layout.PaletteOffset = voxel_format::HEADER_BYTES;
    layout.ChunkOffset = layout.PaletteOffset + paletteCount * voxel_format::PALETTE_RECORD_BYTES;
    layout.ReferenceOffset = layout.ChunkOffset + chunkCount * voxel_format::CHUNK_RECORD_BYTES;
    layout.BlockOffset = layout.ReferenceOffset + mixedChunkCount * BLOCK_CELLS * voxel_format::BLOCK_REFERENCE_BYTES;
    layout.EndOffset = layout.BlockOffset + blockCount * voxel_format::BLOCK_RECORD_BYTES;
    return layout;
}

void CountReference(const NodeRecord& reference, VoxelCookStatistics& inoutStatistics) noexcept
{
    switch (reference.Kind)
    {
        case VoxelNodeKind::Empty:
            ++inoutStatistics.EmptyBlockReferenceCount;
            break;
        case VoxelNodeKind::Uniform:
            ++inoutStatistics.UniformBlockReferenceCount;
            break;
        case VoxelNodeKind::Mixed:
            ++inoutStatistics.MixedBlockReferenceCount;
            break;
    }
}

void CountChunk(const NodeRecord& chunk, VoxelCookStatistics& inoutStatistics) noexcept
{
    switch (chunk.Kind)
    {
        case VoxelNodeKind::Empty:
            ++inoutStatistics.EmptyChunkCount;
            break;
        case VoxelNodeKind::Uniform:
            ++inoutStatistics.UniformChunkCount;
            break;
        case VoxelNodeKind::Mixed:
            ++inoutStatistics.MixedChunkCount;
            break;
    }
}
} // namespace

VoxelResult TryCookVoxelGrid(const VoxelGrid& grid,
                             foundation::Array<uint8>& outBytes,
                             VoxelCookStatistics* outStatisticsOrNull) noexcept
{
    const VoxelResult validation = ValidateVoxelGrid(grid);
    if (validation.IsSuccess() == false)
    {
        return validation;
    }
    const uint32 chunksX = voxel_format::GetCoveringCount(grid.SizeX, CHUNK_EDGE);
    const uint32 chunksY = voxel_format::GetCoveringCount(grid.SizeY, CHUNK_EDGE);
    const uint32 chunksZ = voxel_format::GetCoveringCount(grid.SizeZ, CHUNK_EDGE);
    const usize chunkCount = usize{chunksX} * chunksY * chunksZ;

    // Classify chunks and blocks in directory order; collect each mixed block's cells in reference order.
    foundation::Array<NodeRecord> chunks;
    foundation::Array<NodeRecord> references;
    foundation::Array<uint16> candidateCells;
    if (chunks.TryResize(chunkCount) == false)
    {
        return detail::MakeFailure(VoxelStatus::AllocationFailed, "chunks");
    }
    uint32 mixedChunkCount = 0;
    usize candidateCount = 0;
    BlockCells cells{};
    foundation::StaticArray<NodeRecord, voxel_format::BLOCK_CELLS> blocks{};
    for (usize chunk = 0; chunk < chunkCount; ++chunk)
    {
        const uint32 chunkIndex = static_cast<uint32>(chunk);
        const CellOrigin chunkOrigin
        {
            .X = chunkIndex % chunksX * CHUNK_EDGE,
            .Y = chunkIndex / chunksX % chunksY * CHUNK_EDGE,
            .Z = chunkIndex / chunksX / chunksY * CHUNK_EDGE,
        };
        bool hasMixedBlock = false;
        for (usize block = 0; block < BLOCK_CELLS; ++block)
        {
            GatherBlock(grid, GetBlockOrigin(chunkOrigin, block), cells);
            blocks[block] = ClassifyBlock(cells);
            if (blocks[block].Kind == VoxelNodeKind::Mixed)
            {
                // A mixed block makes its chunk mixed, so its cells are always referenced.
                hasMixedBlock = true;
                blocks[block].Index = static_cast<uint32>(candidateCount);
                if (candidateCells.TryAddRange(foundation::BorrowedView<const uint16>(cells.GetData(), BLOCK_CELLS)) ==
                    false)
                {
                    return detail::MakeFailure(VoxelStatus::AllocationFailed, "blocks");
                }
                ++candidateCount;
            }
        }
        bool isUniform = hasMixedBlock == false && blocks[0].Kind == VoxelNodeKind::Uniform;
        bool isEmpty = hasMixedBlock == false && blocks[0].Kind == VoxelNodeKind::Empty;
        for (usize block = 1; block < BLOCK_CELLS && (isUniform == true || isEmpty == true); ++block)
        {
            isUniform = isUniform == true && blocks[block].Kind == VoxelNodeKind::Uniform &&
                        blocks[block].Material == blocks[0].Material;
            isEmpty = isEmpty == true && blocks[block].Kind == VoxelNodeKind::Empty;
        }
        if (isEmpty == true)
        {
            chunks[chunk] = NodeRecord{};
        }
        else if (isUniform == true)
        {
            chunks[chunk] = NodeRecord{ .Kind = VoxelNodeKind::Uniform, .Material = blocks[0].Material };
        }
        else
        {
            chunks[chunk] = NodeRecord{ .Kind = VoxelNodeKind::Mixed, .Index = mixedChunkCount };
            ++mixedChunkCount;
            if (references.TryAddRange(foundation::BorrowedView<const NodeRecord>(blocks.GetData(), BLOCK_CELLS)) ==
                false)
            {
                return detail::MakeFailure(VoxelStatus::AllocationFailed, "blocks");
            }
        }
    }

    // Number distinct blocks in order of first reference; later equal blocks reuse that number.
    foundation::Array<uint32> firstEqual;
    foundation::Array<uint32> blockNumbers;
    foundation::Array<uint32> storedCandidates;
    if (detail::TryFindFirstEqualBlocks(candidateCells.AsView(), candidateCount, firstEqual) == false ||
        blockNumbers.TryResize(candidateCount) == false)
    {
        return detail::MakeFailure(VoxelStatus::AllocationFailed, "blocks");
    }
    for (usize candidate = 0; candidate < candidateCount; ++candidate)
    {
        if (firstEqual[candidate] != candidate)
        {
            blockNumbers[candidate] = blockNumbers[firstEqual[candidate]];
            continue;
        }
        if (storedCandidates.GetSize() >= voxel_format::MAX_BLOCKS)
        {
            return detail::MakeFailure(VoxelStatus::CapacityExceeded, "blocks");
        }
        blockNumbers[candidate] = static_cast<uint32>(storedCandidates.GetSize());
        if (storedCandidates.TryAdd(static_cast<uint32>(candidate)) == false)
        {
            return detail::MakeFailure(VoxelStatus::AllocationFailed, "blocks");
        }
    }

    const usize paletteCount = grid.Palette.GetSize();
    const usize blockCount = storedCandidates.GetSize();
    const TableLayout layout = ComputeLayout(paletteCount, chunkCount, mixedChunkCount, blockCount);
    foundation::Array<uint8> bytes;
    if (layout.EndOffset > voxel_format::MAX_ASSET_BYTES ||
        bytes.TryResize(static_cast<usize>(layout.EndOffset), uint8{0}) == false)
    {
        return detail::MakeFailure(VoxelStatus::AllocationFailed, "bytes");
    }
    for (usize i = 0; i < voxel_format::MAGIC.size(); ++i)
    {
        bytes[voxel_format::MAGIC_OFFSET + i] = static_cast<uint8>(voxel_format::MAGIC[i]);
    }
    detail::WriteField(bytes, voxel_format::FORMAT_VERSION_OFFSET, voxel_format::CURRENT_FORMAT_VERSION);
    detail::WriteField(bytes, voxel_format::CELL_SIZE_OFFSET, grid.CellSizeMicrometres);
    detail::WriteField(bytes, voxel_format::SIZE_X_OFFSET, grid.SizeX);
    detail::WriteField(bytes, voxel_format::SIZE_Y_OFFSET, grid.SizeY);
    detail::WriteField(bytes, voxel_format::SIZE_Z_OFFSET, grid.SizeZ);
    detail::WriteField(bytes, voxel_format::PALETTE_COUNT_OFFSET, static_cast<uint32>(paletteCount));
    detail::WriteField(bytes, voxel_format::MIXED_CHUNK_COUNT_OFFSET, mixedChunkCount);
    detail::WriteField(bytes, voxel_format::BLOCK_COUNT_OFFSET, static_cast<uint32>(blockCount));

    for (usize i = 0; i < paletteCount; ++i)
    {
        const VoxelMaterial& material = grid.Palette[i];
        const usize record = static_cast<usize>(layout.PaletteOffset) + i * voxel_format::PALETTE_RECORD_BYTES;
        detail::WriteField(bytes, record + voxel_format::PALETTE_RED_FIELD, material.Red);
        detail::WriteField(bytes, record + voxel_format::PALETTE_GREEN_FIELD, material.Green);
        detail::WriteField(bytes, record + voxel_format::PALETTE_BLUE_FIELD, material.Blue);
        detail::WriteField(bytes, record + voxel_format::PALETTE_ROUGHNESS_FIELD, material.Roughness);
        detail::WriteField(bytes, record + voxel_format::PALETTE_METALLIC_FIELD, material.Metallic);
        detail::WriteField(bytes, record + voxel_format::PALETTE_EMISSION_FIELD, EncodeEmission(material.EmissionNits));
    }

    VoxelCookStatistics statistics;
    statistics.ChunkCount = static_cast<uint32>(chunkCount);
    for (usize chunk = 0; chunk < chunkCount; ++chunk)
    {
        WriteNode(bytes,
                  static_cast<usize>(layout.ChunkOffset) + chunk * voxel_format::CHUNK_RECORD_BYTES,
                  chunks[chunk]);
        CountChunk(chunks[chunk], statistics);
    }
    for (usize reference = 0; reference < references.GetSize(); ++reference)
    {
        NodeRecord node = references[reference];
        if (node.Kind == VoxelNodeKind::Mixed)
        {
            node.Index = blockNumbers[node.Index];
        }
        WriteNode(bytes,
                  static_cast<usize>(layout.ReferenceOffset) + reference * voxel_format::BLOCK_REFERENCE_BYTES,
                  node);
        CountReference(node, statistics);
    }
    for (usize block = 0; block < blockCount; ++block)
    {
        const usize record = static_cast<usize>(layout.BlockOffset) + block * voxel_format::BLOCK_RECORD_BYTES;
        const usize source = usize{storedCandidates[block]} * BLOCK_CELLS;
        for (usize cell = 0; cell < BLOCK_CELLS; ++cell)
        {
            detail::WriteField(bytes, record + cell * sizeof(uint16), candidateCells[source + cell]);
        }
    }
    statistics.StoredBlockCount = static_cast<uint32>(blockCount);
    statistics.ByteCount = bytes.GetSize();

    outBytes.Swap(bytes);
    if (outStatisticsOrNull != nullptr)
    {
        *outStatisticsOrNull = statistics;
    }
    return VoxelResult{};
}

VoxelResult TryDecodeVoxelAsset(foundation::BorrowedView<const uint8> bytes,
                                VoxelGrid& outGrid,
                                VoxelCookStatistics* outStatisticsOrNull) noexcept
{
    if (bytes.IsValid() == false)
    {
        return detail::MakeFailure(VoxelStatus::InvalidArgument, "bytes");
    }
    const usize byteCount = bytes.GetSize();
    if (byteCount > voxel_format::MAX_ASSET_BYTES)
    {
        return detail::MakeFailure(VoxelStatus::CapacityExceeded, "bytes");
    }
    if (byteCount < voxel_format::HEADER_BYTES)
    {
        return detail::MakeFailure(VoxelStatus::Truncated, "header", byteCount);
    }
    for (usize i = 0; i < voxel_format::MAGIC.size(); ++i)
    {
        if (bytes[voxel_format::MAGIC_OFFSET + i] != static_cast<uint8>(voxel_format::MAGIC[i]))
        {
            return detail::MakeFailure(VoxelStatus::InvalidSyntax, "magic", voxel_format::MAGIC_OFFSET + i);
        }
    }
    if (detail::ReadField<uint32>(bytes, voxel_format::FORMAT_VERSION_OFFSET) != voxel_format::FORMAT_VERSION_1)
    {
        return detail::MakeFailure(VoxelStatus::UnsupportedVersion, "version", voxel_format::FORMAT_VERSION_OFFSET);
    }

    VoxelGrid grid;
    grid.CellSizeMicrometres = detail::ReadField<uint32>(bytes, voxel_format::CELL_SIZE_OFFSET);
    if (grid.CellSizeMicrometres < voxel_format::MIN_CELL_SIZE_MICROMETRES ||
        grid.CellSizeMicrometres > voxel_format::MAX_CELL_SIZE_MICROMETRES)
    {
        return detail::MakeFailure(VoxelStatus::OutOfRange, "cellSize", voxel_format::CELL_SIZE_OFFSET);
    }
    grid.SizeX = detail::ReadField<uint32>(bytes, voxel_format::SIZE_X_OFFSET);
    grid.SizeY = detail::ReadField<uint32>(bytes, voxel_format::SIZE_Y_OFFSET);
    grid.SizeZ = detail::ReadField<uint32>(bytes, voxel_format::SIZE_Z_OFFSET);
    const VoxelResult sizeResult =
        detail::ValidateGridSize(grid.SizeX, grid.SizeY, grid.SizeZ, "size", voxel_format::SIZE_X_OFFSET);
    if (sizeResult.IsSuccess() == false)
    {
        return sizeResult;
    }
    const uint32 paletteCount = detail::ReadField<uint32>(bytes, voxel_format::PALETTE_COUNT_OFFSET);
    const uint32 mixedChunkCount = detail::ReadField<uint32>(bytes, voxel_format::MIXED_CHUNK_COUNT_OFFSET);
    const uint32 blockCount = detail::ReadField<uint32>(bytes, voxel_format::BLOCK_COUNT_OFFSET);
    const uint32 chunksX = voxel_format::GetCoveringCount(grid.SizeX, CHUNK_EDGE);
    const uint32 chunksY = voxel_format::GetCoveringCount(grid.SizeY, CHUNK_EDGE);
    const usize chunkCount = static_cast<usize>(detail::GetChunkCount(grid.SizeX, grid.SizeY, grid.SizeZ));
    if (paletteCount > voxel_format::MAX_PALETTE_ENTRIES)
    {
        return detail::MakeFailure(VoxelStatus::CapacityExceeded, "palette", voxel_format::PALETTE_COUNT_OFFSET);
    }
    if (mixedChunkCount > chunkCount)
    {
        return detail::MakeFailure(VoxelStatus::OutOfRange, "mixedChunkCount", voxel_format::MIXED_CHUNK_COUNT_OFFSET);
    }
    if (blockCount > voxel_format::MAX_BLOCKS)
    {
        return detail::MakeFailure(VoxelStatus::CapacityExceeded, "blocks", voxel_format::BLOCK_COUNT_OFFSET);
    }
    if (uint64{blockCount} > uint64{mixedChunkCount} * BLOCK_CELLS)
    {
        return detail::MakeFailure(VoxelStatus::OutOfRange, "blocks", voxel_format::BLOCK_COUNT_OFFSET);
    }
    const TableLayout layout = ComputeLayout(paletteCount, chunkCount, mixedChunkCount, blockCount);
    if (byteCount < layout.EndOffset)
    {
        return detail::MakeFailure(VoxelStatus::Truncated, "bytes", byteCount);
    }
    if (byteCount > layout.EndOffset)
    {
        return detail::MakeFailure(VoxelStatus::InvalidSyntax, "bytes", static_cast<usize>(layout.EndOffset));
    }

    if (grid.Palette.TryResize(paletteCount) == false)
    {
        return detail::MakeFailure(VoxelStatus::AllocationFailed, "palette");
    }
    for (usize i = 0; i < paletteCount; ++i)
    {
        const usize record = static_cast<usize>(layout.PaletteOffset) + i * voxel_format::PALETTE_RECORD_BYTES;
        VoxelMaterial& material = grid.Palette[i];
        material.Red = detail::ReadField<uint8>(bytes, record + voxel_format::PALETTE_RED_FIELD);
        material.Green = detail::ReadField<uint8>(bytes, record + voxel_format::PALETTE_GREEN_FIELD);
        material.Blue = detail::ReadField<uint8>(bytes, record + voxel_format::PALETTE_BLUE_FIELD);
        material.Roughness = detail::ReadField<uint8>(bytes, record + voxel_format::PALETTE_ROUGHNESS_FIELD);
        material.Metallic = detail::ReadField<uint8>(bytes, record + voxel_format::PALETTE_METALLIC_FIELD);
        const usize emissionOffset = record + voxel_format::PALETTE_EMISSION_FIELD;
        const uint32 emissionBits = detail::ReadField<uint32>(bytes, emissionOffset);
        if (emissionBits == NEGATIVE_ZERO_BITS)
        {
            return detail::MakeFailure(VoxelStatus::NonCanonical, "palette.emission", emissionOffset, i);
        }
        material.EmissionNits = std::bit_cast<float32>(emissionBits);
        if (foundation::math::IsFinite(material.EmissionNits) == false || material.EmissionNits < 0.0F ||
            material.EmissionNits > voxel_format::MAX_EMISSION_NITS)
        {
            return detail::MakeFailure(VoxelStatus::OutOfRange, "palette.emission", emissionOffset, i);
        }
    }

    // Stored blocks: indices in range, cells not all equal, and no two blocks alike.
    foundation::Array<uint16> storedCells;
    if (storedCells.TryResize(usize{blockCount} * BLOCK_CELLS) == false)
    {
        return detail::MakeFailure(VoxelStatus::AllocationFailed, "blocks");
    }
    for (usize block = 0; block < blockCount; ++block)
    {
        const usize record = static_cast<usize>(layout.BlockOffset) + block * voxel_format::BLOCK_RECORD_BYTES;
        bool isAllEqual = true;
        for (usize cell = 0; cell < BLOCK_CELLS; ++cell)
        {
            const usize offset = record + cell * sizeof(uint16);
            const uint16 value = detail::ReadField<uint16>(bytes, offset);
            if (value > paletteCount)
            {
                return detail::MakeFailure(VoxelStatus::OutOfRange, "block", offset, block);
            }
            storedCells[block * BLOCK_CELLS + cell] = value;
            isAllEqual = isAllEqual == true && value == storedCells[block * BLOCK_CELLS];
        }
        if (isAllEqual == true)
        {
            return detail::MakeFailure(VoxelStatus::NonCanonical, "block", record, block);
        }
    }
    foundation::Array<uint32> firstEqual;
    if (detail::TryFindFirstEqualBlocks(storedCells.AsView(), blockCount, firstEqual) == false)
    {
        return detail::MakeFailure(VoxelStatus::AllocationFailed, "blocks");
    }
    for (usize block = 0; block < blockCount; ++block)
    {
        if (firstEqual[block] != block)
        {
            return detail::MakeFailure(VoxelStatus::NonCanonical,
                                       "block",
                                       static_cast<usize>(layout.BlockOffset) +
                                           block * voxel_format::BLOCK_RECORD_BYTES,
                                       block);
        }
    }

    if (grid.Cells.TryResize(usize{grid.SizeX} * grid.SizeY * grid.SizeZ, uint16{0}) == false)
    {
        return detail::MakeFailure(VoxelStatus::AllocationFailed, "cells");
    }
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a box edge and the material that fills it.
    const auto fillBox = [&grid](const CellOrigin& origin, uint32 edge, uint16 material) noexcept {
        for (uint32 z = origin.Z; z < origin.Z + edge; ++z)
        {
            for (uint32 y = origin.Y; y < origin.Y + edge; ++y)
            {
                for (uint32 x = origin.X; x < origin.X + edge; ++x)
                {
                    grid.Cells[GetVoxelCellIndex(grid, x, y, z)] = material;
                }
            }
        }
    };
    const auto isMaterialValid = [paletteCount](uint16 material) noexcept {
        return material != voxel_format::EMPTY_CELL && material <= paletteCount;
    };

    VoxelCookStatistics statistics;
    statistics.ChunkCount = static_cast<uint32>(chunkCount);
    statistics.StoredBlockCount = blockCount;
    statistics.ByteCount = byteCount;
    uint32 nextMixedChunk = 0;
    uint32 nextNewBlock = 0;
    for (usize chunk = 0; chunk < chunkCount; ++chunk)
    {
        const uint32 chunkIndex = static_cast<uint32>(chunk);
        const CellOrigin chunkOrigin
        {
            .X = chunkIndex % chunksX * CHUNK_EDGE,
            .Y = chunkIndex / chunksX % chunksY * CHUNK_EDGE,
            .Z = chunkIndex / chunksX / chunksY * CHUNK_EDGE,
        };
        const usize chunkOffset = static_cast<usize>(layout.ChunkOffset) + chunk * voxel_format::CHUNK_RECORD_BYTES;
        const NodeRecord node = ReadNode(bytes, chunkOffset);
        if (IsKindValid(node.Kind) == false)
        {
            return detail::MakeFailure(VoxelStatus::OutOfRange, "chunk", chunkOffset, chunk);
        }
        CountChunk(node, statistics);
        switch (node.Kind)
        {
            case VoxelNodeKind::Empty:
                if (node.Material != 0 || node.Index != 0)
                {
                    return detail::MakeFailure(VoxelStatus::NonCanonical, "chunk", chunkOffset, chunk);
                }
                continue;
            case VoxelNodeKind::Uniform:
                if (isMaterialValid(node.Material) == false)
                {
                    return detail::MakeFailure(VoxelStatus::OutOfRange, "chunk", chunkOffset, chunk);
                }
                if (node.Index != 0 || IsBoxInside(grid, chunkOrigin, CHUNK_EDGE) == false)
                {
                    return detail::MakeFailure(VoxelStatus::NonCanonical, "chunk", chunkOffset, chunk);
                }
                fillBox(chunkOrigin, CHUNK_EDGE, node.Material);
                continue;
            case VoxelNodeKind::Mixed:
                break;
        }
        if (node.Material != 0 || node.Index != nextMixedChunk || nextMixedChunk >= mixedChunkCount)
        {
            return detail::MakeFailure(VoxelStatus::NonCanonical, "chunk", chunkOffset, chunk);
        }
        const usize runOffset = static_cast<usize>(layout.ReferenceOffset) +
                                usize{nextMixedChunk} * BLOCK_CELLS * voxel_format::BLOCK_REFERENCE_BYTES;
        ++nextMixedChunk;
        bool isAllEmpty = true;
        bool isAllSameUniform = true;
        uint16 firstMaterial = 0;
        for (usize block = 0; block < BLOCK_CELLS; ++block)
        {
            const usize referenceOffset = runOffset + block * voxel_format::BLOCK_REFERENCE_BYTES;
            const NodeRecord reference = ReadNode(bytes, referenceOffset);
            const CellOrigin blockOrigin = GetBlockOrigin(chunkOrigin, block);
            if (IsKindValid(reference.Kind) == false)
            {
                return detail::MakeFailure(VoxelStatus::OutOfRange, "blockReference", referenceOffset);
            }
            CountReference(reference, statistics);
            if (block == 0)
            {
                firstMaterial = reference.Material;
            }
            isAllEmpty = isAllEmpty == true && reference.Kind == VoxelNodeKind::Empty;
            isAllSameUniform = isAllSameUniform == true && reference.Kind == VoxelNodeKind::Uniform &&
                               reference.Material == firstMaterial;
            switch (reference.Kind)
            {
                case VoxelNodeKind::Empty:
                    if (reference.Material != 0 || reference.Index != 0)
                    {
                        return detail::MakeFailure(VoxelStatus::NonCanonical, "blockReference", referenceOffset);
                    }
                    break;
                case VoxelNodeKind::Uniform:
                    if (isMaterialValid(reference.Material) == false)
                    {
                        return detail::MakeFailure(VoxelStatus::OutOfRange, "blockReference", referenceOffset);
                    }
                    if (reference.Index != 0 || IsBoxInside(grid, blockOrigin, BLOCK_EDGE) == false)
                    {
                        return detail::MakeFailure(VoxelStatus::NonCanonical, "blockReference", referenceOffset);
                    }
                    fillBox(blockOrigin, BLOCK_EDGE, reference.Material);
                    break;
                case VoxelNodeKind::Mixed: {
                    if (reference.Material != 0 || reference.Index > nextNewBlock || reference.Index >= blockCount)
                    {
                        return detail::MakeFailure(VoxelStatus::NonCanonical, "blockReference", referenceOffset);
                    }
                    if (reference.Index == nextNewBlock)
                    {
                        ++nextNewBlock;
                    }
                    const usize source = usize{reference.Index} * BLOCK_CELLS;
                    for (usize cell = 0; cell < BLOCK_CELLS; ++cell)
                    {
                        const CellOrigin offset = GetCellOffset(cell);
                        const uint32 x = blockOrigin.X + offset.X;
                        const uint32 y = blockOrigin.Y + offset.Y;
                        const uint32 z = blockOrigin.Z + offset.Z;
                        const uint16 value = storedCells[source + cell];
                        if (x < grid.SizeX && y < grid.SizeY && z < grid.SizeZ)
                        {
                            grid.Cells[GetVoxelCellIndex(grid, x, y, z)] = value;
                        }
                        else if (value != voxel_format::EMPTY_CELL)
                        {
                            // Cells outside the grid are empty; a block that fills them is not this grid's.
                            return detail::MakeFailure(VoxelStatus::NonCanonical, "blockReference", referenceOffset);
                        }
                    }
                    break;
                }
            }
        }
        if (isAllEmpty == true || isAllSameUniform == true)
        {
            return detail::MakeFailure(VoxelStatus::NonCanonical, "chunk", chunkOffset, chunk);
        }
    }
    if (nextMixedChunk != mixedChunkCount)
    {
        return detail::MakeFailure(VoxelStatus::NonCanonical,
                                   "mixedChunkCount",
                                   voxel_format::MIXED_CHUNK_COUNT_OFFSET);
    }
    if (nextNewBlock != blockCount)
    {
        return detail::MakeFailure(VoxelStatus::NonCanonical, "blocks", voxel_format::BLOCK_COUNT_OFFSET);
    }

    outGrid.SizeX = grid.SizeX;
    outGrid.SizeY = grid.SizeY;
    outGrid.SizeZ = grid.SizeZ;
    outGrid.CellSizeMicrometres = grid.CellSizeMicrometres;
    outGrid.Palette.Swap(grid.Palette);
    outGrid.Cells.Swap(grid.Cells);
    if (outStatisticsOrNull != nullptr)
    {
        *outStatisticsOrNull = statistics;
    }
    return VoxelResult{};
}
} // namespace ludus::content::voxel
