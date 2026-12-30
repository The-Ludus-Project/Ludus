#include <ludus/content/voxel/voxel_grid.h>

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include "internal/voxel_detail.h"

namespace ludus::content::voxel
{
namespace detail
{
VoxelResult ValidateGridSize(uint32 sizeX, uint32 sizeY, uint32 sizeZ, std::string_view field, usize offset) noexcept
{
    const foundation::StaticArray<uint32, AXIS_COUNT> sizes = {{sizeX, sizeY, sizeZ}};
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        if (sizes[axis] == 0 || sizes[axis] > voxel_format::MAX_GRID_EDGE_CELLS)
        {
            return MakeFailure(VoxelStatus::OutOfRange, field, offset, axis);
        }
    }
    const uint64 cellCount = uint64{sizeX} * sizeY * sizeZ;
    if (cellCount > voxel_format::MAX_GRID_CELLS || GetChunkCount(sizeX, sizeY, sizeZ) > voxel_format::MAX_CHUNKS)
    {
        return MakeFailure(VoxelStatus::CapacityExceeded, field, offset);
    }
    return VoxelResult{};
}

bool TryFindFirstEqualBlocks(foundation::BorrowedView<const uint16> cells,
                             usize blockCount,
                             foundation::Array<uint32>& outFirstEqual) noexcept
{
    LUDUS_ASSERT(cells.GetSize() / voxel_format::BLOCK_CELLS >= blockCount);
    foundation::Array<uint32> order;
    if (order.TryResize(blockCount) == false || outFirstEqual.TryResize(blockCount) == false)
    {
        return false;
    }
    for (usize i = 0; i < blockCount; ++i)
    {
        order[i] = static_cast<uint32>(i);
    }
    const uint16* data = cells.GetDataOrNull();
    const auto compareCells = [data](uint32 left, uint32 right) noexcept -> int {
        const uint16* leftCells = data + usize{left} * voxel_format::BLOCK_CELLS;
        const uint16* rightCells = data + usize{right} * voxel_format::BLOCK_CELLS;
        for (usize i = 0; i < voxel_format::BLOCK_CELLS; ++i)
        {
            if (leftCells[i] != rightCells[i])
            {
                return leftCells[i] < rightCells[i] ? -1 : 1;
            }
        }
        return 0;
    };
    // Order by content, then by block number, so each run of equal blocks starts at its first occurrence.
    foundation::Sort(order.GetData(), blockCount, [&compareCells](uint32 left, uint32 right) noexcept {
        const int comparison = compareCells(left, right);
        return comparison != 0 ? comparison < 0 : left < right;
    });
    usize runStart = 0;
    for (usize i = 0; i < blockCount; ++i)
    {
        if (i != runStart && compareCells(order[runStart], order[i]) != 0)
        {
            runStart = i;
        }
        outFirstEqual[order[i]] = order[runStart];
    }
    return true;
}

VoxelResult ValidateGridLayout(const VoxelGrid& grid) noexcept
{
    const VoxelResult sizeResult = ValidateGridSize(grid.SizeX, grid.SizeY, grid.SizeZ, "size");
    if (sizeResult.IsSuccess() == false)
    {
        return sizeResult;
    }
    if (grid.CellSizeMicrometres < voxel_format::MIN_CELL_SIZE_MICROMETRES ||
        grid.CellSizeMicrometres > voxel_format::MAX_CELL_SIZE_MICROMETRES)
    {
        return MakeFailure(VoxelStatus::OutOfRange, "cellSize");
    }
    const usize paletteCount = grid.Palette.GetSize();
    if (paletteCount > voxel_format::MAX_PALETTE_ENTRIES)
    {
        return MakeFailure(VoxelStatus::CapacityExceeded, "palette");
    }
    for (usize i = 0; i < paletteCount; ++i)
    {
        const float32 emission = grid.Palette[i].EmissionNits;
        if (foundation::math::IsFinite(emission) == false || emission < 0.0F ||
            emission > voxel_format::MAX_EMISSION_NITS)
        {
            return MakeFailure(VoxelStatus::OutOfRange, "palette.emission", VOXEL_UNKNOWN_OFFSET, i);
        }
    }
    const usize cellCount = usize{grid.SizeX} * grid.SizeY * grid.SizeZ;
    if (grid.Cells.GetSize() != cellCount)
    {
        return MakeFailure(VoxelStatus::InvalidArgument, "cells");
    }
    return VoxelResult{};
}
} // namespace detail

VoxelResult ValidateVoxelGrid(const VoxelGrid& grid) noexcept
{
    const VoxelResult layoutResult = detail::ValidateGridLayout(grid);
    if (layoutResult.IsSuccess() == false)
    {
        return layoutResult;
    }
    const usize paletteCount = grid.Palette.GetSize();
    for (usize i = 0; i < grid.Cells.GetSize(); ++i)
    {
        if (grid.Cells[i] > paletteCount)
        {
            return detail::MakeFailure(VoxelStatus::OutOfRange, "cells", VOXEL_UNKNOWN_OFFSET, i);
        }
    }
    return VoxelResult{};
}
} // namespace ludus::content::voxel
