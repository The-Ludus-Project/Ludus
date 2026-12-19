#include <ludus/content/voxel/magica_voxel.h>

#include "internal/voxel_detail.h"

#include <string_view>

namespace ludus::content::voxel
{
namespace
{
using detail::MakeFailure;
using detail::ReadField;
using foundation::uint64;

/// File magic at offset 0, followed by a uint32 version.
constexpr std::string_view FILE_MAGIC = "VOX ";
/// Width of a chunk identifier.
constexpr usize CHUNK_ID_BYTES = 4;
/// Chunk header: identifier, uint32 content bytes, uint32 children bytes.
constexpr usize CHUNK_HEADER_BYTES = CHUNK_ID_BYTES + sizeof(uint32) + sizeof(uint32);
/// File header: magic and version.
constexpr usize FILE_HEADER_BYTES = FILE_MAGIC.size() + sizeof(uint32);
/// SIZE content: three uint32 extents.
constexpr usize SIZE_CONTENT_BYTES = detail::AXIS_COUNT * sizeof(uint32);
/// Bytes of one XYZI voxel: x, y, z and the palette index.
constexpr usize VOXEL_RECORD_BYTES = 4;
/// Entries in the RGBA chunk; entry i colors index i + 1, and the last entry is unused.
constexpr usize RGBA_ENTRY_COUNT = 256;
/// Bytes of one RGBA entry.
constexpr usize RGBA_ENTRY_BYTES = 4;
/// RGBA content size.
constexpr usize RGBA_CONTENT_BYTES = RGBA_ENTRY_COUNT * RGBA_ENTRY_BYTES;
/// Byte positions within an RGBA entry and an XYZI voxel.
constexpr usize RED_BYTE = 0;
constexpr usize GREEN_BYTE = 1;
constexpr usize BLUE_BYTE = 2;
constexpr usize VOXEL_X_BYTE = 0;
constexpr usize VOXEL_Y_BYTE = 1;
constexpr usize VOXEL_Z_BYTE = 2;
constexpr usize VOXEL_INDEX_BYTE = 3;

[[nodiscard]] bool IsChunkId(foundation::BorrowedView<const uint8> bytes, usize offset, std::string_view id) noexcept
{
    for (usize i = 0; i < CHUNK_ID_BYTES; ++i)
    {
        if (bytes[offset + i] != static_cast<uint8>(id[i]))
        {
            return false;
        }
    }
    return true;
}

/// One chunk's extents, checked to lie inside its parent.
struct Chunk final
{
    usize Offset = 0;        ///< Start of the chunk header.
    usize ContentOffset = 0; ///< Start of the content.
    usize ContentBytes = 0;  ///< Content size.
    usize End = 0;           ///< One past the chunk's children.
};

/// Read the chunk header at `offset`, which must lie in [offset, parentEnd).
[[nodiscard]] VoxelResult
ReadChunk(foundation::BorrowedView<const uint8> bytes, usize offset, usize parentEnd, Chunk& outChunk) noexcept
{
    if (parentEnd - offset < CHUNK_HEADER_BYTES)
    {
        return MakeFailure(VoxelStatus::Truncated, "chunk", offset);
    }
    const uint64 contentBytes = ReadField<uint32>(bytes, offset + CHUNK_ID_BYTES);
    const uint64 childrenBytes = ReadField<uint32>(bytes, offset + CHUNK_ID_BYTES + sizeof(uint32));
    const uint64 end = uint64{offset} + CHUNK_HEADER_BYTES + contentBytes + childrenBytes;
    if (end > parentEnd)
    {
        return MakeFailure(VoxelStatus::Truncated, "chunk", offset);
    }
    outChunk.Offset = offset;
    outChunk.ContentOffset = offset + CHUNK_HEADER_BYTES;
    outChunk.ContentBytes = static_cast<usize>(contentBytes);
    outChunk.End = static_cast<usize>(end);
    return VoxelResult{};
}
} // namespace

VoxelResult TryImportMagicaVoxel(foundation::BorrowedView<const uint8> bytes,
                                 uint32 cellSizeMicrometres,
                                 VoxelGrid& outGrid) noexcept
{
    if (bytes.IsValid() == false)
    {
        return MakeFailure(VoxelStatus::InvalidArgument, "bytes");
    }
    if (cellSizeMicrometres < voxel_format::MIN_CELL_SIZE_MICROMETRES ||
        cellSizeMicrometres > voxel_format::MAX_CELL_SIZE_MICROMETRES)
    {
        return MakeFailure(VoxelStatus::InvalidArgument, "cellSize");
    }
    const usize byteCount = bytes.GetSize();
    if (byteCount > MAX_MAGICA_VOXEL_BYTES)
    {
        return MakeFailure(VoxelStatus::CapacityExceeded, "bytes");
    }
    if (byteCount < FILE_HEADER_BYTES)
    {
        return MakeFailure(VoxelStatus::Truncated, "header", byteCount);
    }
    if (IsChunkId(bytes, 0, FILE_MAGIC) == false)
    {
        return MakeFailure(VoxelStatus::InvalidSyntax, "magic", 0);
    }
    const uint32 version = ReadField<uint32>(bytes, FILE_MAGIC.size());
    if (version != MAGICA_VOXEL_VERSION_150 && version != MAGICA_VOXEL_VERSION_200)
    {
        return MakeFailure(VoxelStatus::UnsupportedVersion, "version", FILE_MAGIC.size());
    }

    Chunk main;
    VoxelResult result = ReadChunk(bytes, FILE_HEADER_BYTES, byteCount, main);
    if (result.IsSuccess() == false)
    {
        return result;
    }
    if (IsChunkId(bytes, main.Offset, "MAIN") == false)
    {
        return MakeFailure(VoxelStatus::InvalidSyntax, "MAIN", main.Offset);
    }
    if (main.End != byteCount)
    {
        return MakeFailure(VoxelStatus::InvalidSyntax, "MAIN", main.End);
    }

    // Find the one model's SIZE and XYZI chunks and the palette; skip every other chunk.
    bool hasPack = false;
    Chunk size;
    Chunk voxels;
    Chunk palette;
    bool hasSize = false;
    bool hasVoxels = false;
    bool hasPalette = false;
    usize offset = main.ContentOffset + main.ContentBytes;
    while (offset < main.End)
    {
        Chunk chunk;
        result = ReadChunk(bytes, offset, main.End, chunk);
        if (result.IsSuccess() == false)
        {
            return result;
        }
        if (IsChunkId(bytes, offset, "PACK") == true)
        {
            if (hasPack == true)
            {
                return MakeFailure(VoxelStatus::DuplicateEntry, "PACK", offset);
            }
            if (chunk.ContentBytes != sizeof(uint32))
            {
                return MakeFailure(VoxelStatus::InvalidSyntax, "PACK", offset);
            }
            if (ReadField<uint32>(bytes, chunk.ContentOffset) != 1)
            {
                return MakeFailure(VoxelStatus::Unsupported, "PACK", chunk.ContentOffset);
            }
            hasPack = true;
        }
        else if (IsChunkId(bytes, offset, "SIZE") == true)
        {
            if (hasSize == true)
            {
                return MakeFailure(VoxelStatus::Unsupported, "SIZE", offset);
            }
            if (chunk.ContentBytes != SIZE_CONTENT_BYTES)
            {
                return MakeFailure(VoxelStatus::InvalidSyntax, "SIZE", offset);
            }
            size = chunk;
            hasSize = true;
        }
        else if (IsChunkId(bytes, offset, "XYZI") == true)
        {
            if (hasSize == false)
            {
                return MakeFailure(VoxelStatus::InvalidSyntax, "XYZI", offset);
            }
            if (hasVoxels == true)
            {
                return MakeFailure(VoxelStatus::Unsupported, "XYZI", offset);
            }
            if (chunk.ContentBytes < sizeof(uint32) ||
                uint64{ReadField<uint32>(bytes, chunk.ContentOffset)} * VOXEL_RECORD_BYTES !=
                    chunk.ContentBytes - sizeof(uint32))
            {
                return MakeFailure(VoxelStatus::InvalidSyntax, "XYZI", offset);
            }
            voxels = chunk;
            hasVoxels = true;
        }
        else if (IsChunkId(bytes, offset, "RGBA") == true)
        {
            if (hasPalette == true)
            {
                return MakeFailure(VoxelStatus::DuplicateEntry, "RGBA", offset);
            }
            if (chunk.ContentBytes != RGBA_CONTENT_BYTES)
            {
                return MakeFailure(VoxelStatus::InvalidSyntax, "RGBA", offset);
            }
            palette = chunk;
            hasPalette = true;
        }
        offset = chunk.End;
    }
    if (hasSize == false)
    {
        return MakeFailure(VoxelStatus::MissingField, "SIZE");
    }
    if (hasVoxels == false)
    {
        return MakeFailure(VoxelStatus::MissingField, "XYZI");
    }
    if (hasPalette == false)
    {
        return MakeFailure(VoxelStatus::MissingField, "RGBA");
    }

    // MagicaVoxel is Z-up: its (x, y, z) extents become Ludus (x, z, y).
    const uint32 voxSizeX = ReadField<uint32>(bytes, size.ContentOffset);
    const uint32 voxSizeY = ReadField<uint32>(bytes, size.ContentOffset + sizeof(uint32));
    const uint32 voxSizeZ = ReadField<uint32>(bytes, size.ContentOffset + 2 * sizeof(uint32));
    VoxelGrid grid;
    grid.SizeX = voxSizeX;
    grid.SizeY = voxSizeZ;
    grid.SizeZ = voxSizeY;
    grid.CellSizeMicrometres = cellSizeMicrometres;
    result = detail::ValidateGridSize(grid.SizeX, grid.SizeY, grid.SizeZ, "SIZE", size.ContentOffset);
    if (result.IsSuccess() == false)
    {
        return result;
    }
    if (grid.Cells.TryResize(usize{grid.SizeX} * grid.SizeY * grid.SizeZ, uint16{0}) == false)
    {
        return MakeFailure(VoxelStatus::AllocationFailed, "cells");
    }

    const usize voxelCount = ReadField<uint32>(bytes, voxels.ContentOffset);
    uint16 highestIndex = 0;
    for (usize i = 0; i < voxelCount; ++i)
    {
        const usize record = voxels.ContentOffset + sizeof(uint32) + i * VOXEL_RECORD_BYTES;
        const uint32 x = bytes[record + VOXEL_X_BYTE];
        const uint32 y = bytes[record + VOXEL_Y_BYTE];
        const uint32 z = bytes[record + VOXEL_Z_BYTE];
        const uint16 index = bytes[record + VOXEL_INDEX_BYTE];
        if (x >= voxSizeX || y >= voxSizeY || z >= voxSizeZ || index == voxel_format::EMPTY_CELL)
        {
            return MakeFailure(VoxelStatus::OutOfRange, "XYZI", record, i);
        }
        uint16& cell = grid.Cells[GetVoxelCellIndex(grid, x, z, voxSizeY - 1 - y)];
        if (cell != voxel_format::EMPTY_CELL)
        {
            return MakeFailure(VoxelStatus::DuplicateEntry, "XYZI", record, i);
        }
        cell = index;
        highestIndex = index > highestIndex ? index : highestIndex;
    }

    if (grid.Palette.TryResize(highestIndex) == false)
    {
        return MakeFailure(VoxelStatus::AllocationFailed, "palette");
    }
    for (usize i = 0; i < highestIndex; ++i)
    {
        const usize entry = palette.ContentOffset + i * RGBA_ENTRY_BYTES;
        VoxelMaterial material;
        material.Red = bytes[entry + RED_BYTE];
        material.Green = bytes[entry + GREEN_BYTE];
        material.Blue = bytes[entry + BLUE_BYTE];
        grid.Palette[i] = material;
    }

    outGrid.SizeX = grid.SizeX;
    outGrid.SizeY = grid.SizeY;
    outGrid.SizeZ = grid.SizeZ;
    outGrid.CellSizeMicrometres = grid.CellSizeMicrometres;
    outGrid.Palette.Swap(grid.Palette);
    outGrid.Cells.Swap(grid.Cells);
    return VoxelResult{};
}
} // namespace ludus::content::voxel
