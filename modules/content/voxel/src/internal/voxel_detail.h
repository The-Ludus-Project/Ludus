#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/content/voxel/voxel_grid.h>

#include <string_view>

// Private helpers shared by the voxel parser, importer, cooker and decoder.
namespace ludus::content::voxel::detail
{
using foundation::uint64;

/// Spatial axes of a grid.
inline constexpr usize AXIS_COUNT = 3;

/// Build a failure result.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): offset then index, as in VoxelResult.
[[nodiscard]] constexpr VoxelResult MakeFailure(VoxelStatus status,
                                                std::string_view field,
                                                usize offset = VOXEL_UNKNOWN_OFFSET,
                                                usize index = VOXEL_NO_INDEX) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    VoxelResult result;
    result.Status = status;
    result.Field = field;
    result.Offset = offset;
    result.Index = index;
    return result;
}

/// Read a little-endian unsigned field at `offset`; the caller has checked the extent.
template <typename ValueType>
[[nodiscard]] ValueType ReadField(foundation::BorrowedView<const uint8> bytes, usize offset) noexcept
{
    LUDUS_ASSERT(offset <= bytes.GetSize() && bytes.GetSize() - offset >= sizeof(ValueType));
    ValueType value{};
    [[maybe_unused]] const bool isRead = foundation::TryReadLittleEndian(
        foundation::BorrowedView<const uint8>(bytes.GetDataOrNull() + offset, bytes.GetSize() - offset),
        value);
    LUDUS_ASSERT(isRead == true);
    return value;
}

/// Write a little-endian unsigned field at `offset` of a buffer sized by the caller.
template <typename ValueType>
void WriteField(foundation::Array<uint8>& inoutBytes, usize offset, ValueType value) noexcept
{
    LUDUS_ASSERT(offset <= inoutBytes.GetSize() && inoutBytes.GetSize() - offset >= sizeof(ValueType));
    [[maybe_unused]] const bool isWritten = foundation::TryWriteLittleEndian(
        value,
        foundation::BorrowedView<uint8>(inoutBytes.GetData() + offset, inoutBytes.GetSize() - offset));
    LUDUS_ASSERT(isWritten == true);
}

/// Number of chunks covering a grid of the given size.
[[nodiscard]] constexpr uint64 GetChunkCount(uint32 sizeX, uint32 sizeY, uint32 sizeZ) noexcept
{
    return uint64{voxel_format::GetCoveringCount(sizeX, voxel_format::CHUNK_EDGE_CELLS)} *
           voxel_format::GetCoveringCount(sizeY, voxel_format::CHUNK_EDGE_CELLS) *
           voxel_format::GetCoveringCount(sizeZ, voxel_format::CHUNK_EDGE_CELLS);
}

/// Check grid dimensions against the format's edge, cell and chunk limits.
/// @return Success, OutOfRange (an edge) or CapacityExceeded (cells or chunks), naming `field`.
[[nodiscard]] VoxelResult ValidateGridSize(uint32 sizeX,
                                           uint32 sizeY,
                                           uint32 sizeZ,
                                           std::string_view field,
                                           usize offset = VOXEL_UNKNOWN_OFFSET) noexcept;

/// Check everything ValidateVoxelGrid checks except the cells: size, cell size, palette and cell count.
/// The cost does not depend on the number of cells, so an edit checks this and only the cells it reads.
/// @return Success or the failure ValidateVoxelGrid reports.
[[nodiscard]] VoxelResult ValidateGridLayout(const VoxelGrid& grid) noexcept;

/// @brief For each of `blockCount` blocks of BLOCK_CELLS cells, find the first block with equal cells.
///
/// Sorts block numbers by content (O(n log n) comparisons whatever the input), so hostile or
/// repetitive inputs cannot degrade it. outFirstEqual[b] <= b, with equality for a first occurrence.
/// @return False if storage could not be allocated; outFirstEqual is then unspecified.
[[nodiscard]] bool TryFindFirstEqualBlocks(foundation::BorrowedView<const uint16> cells,
                                           usize blockCount,
                                           foundation::Array<uint32>& outFirstEqual) noexcept;
} // namespace ludus::content::voxel::detail
