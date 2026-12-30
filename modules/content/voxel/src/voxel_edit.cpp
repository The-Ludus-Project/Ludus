#include <ludus/content/voxel/voxel_edit.h>

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include "internal/voxel_detail.h"

namespace ludus::content::voxel
{
namespace
{
/// Number of face-adjacent neighbor offsets checked along X, Y, Z.
constexpr usize CHUNK_EDGE = voxel_format::CHUNK_EDGE_CELLS;
constexpr usize BLOCK_EDGE = voxel_format::BLOCK_EDGE_CELLS;

[[nodiscard]] constexpr bool IsChunkEqual(const VoxelChunkCoordinate& left, const VoxelChunkCoordinate& right) noexcept
{
    return left.X == right.X && left.Y == right.Y && left.Z == right.Z;
}

[[nodiscard]] constexpr bool IsChunkLess(const VoxelChunkCoordinate& left, const VoxelChunkCoordinate& right) noexcept
{
    if (left.Z != right.Z)
    {
        return left.Z < right.Z;
    }
    if (left.Y != right.Y)
    {
        return left.Y < right.Y;
    }
    return left.X < right.X;
}

[[nodiscard]] constexpr bool IsCellInside(const VoxelGrid& grid, uint32 x, uint32 y, uint32 z) noexcept
{
    return x < grid.SizeX && y < grid.SizeY && z < grid.SizeZ;
}

[[nodiscard]] bool TryAppendChunk(const VoxelChunkCoordinate& counts,
                                  uint32 chunkX,
                                  uint32 chunkY,
                                  uint32 chunkZ,
                                  foundation::Array<VoxelChunkCoordinate>& inoutChunks) noexcept
{
    if (chunkX >= counts.X || chunkY >= counts.Y || chunkZ >= counts.Z)
    {
        return true;
    }
    const VoxelChunkCoordinate chunk{ .X = chunkX, .Y = chunkY, .Z = chunkZ };
    return inoutChunks.TryAdd(chunk);
}

[[nodiscard]] bool TryAppendCellAndSeamChunks(const VoxelChunkCoordinate& counts,
                                              const VoxelCellCoordinate& cell,
                                              foundation::Array<VoxelChunkCoordinate>& inoutChunks) noexcept
{
    const uint32 chunkX = cell.X / static_cast<uint32>(CHUNK_EDGE);
    const uint32 chunkY = cell.Y / static_cast<uint32>(CHUNK_EDGE);
    const uint32 chunkZ = cell.Z / static_cast<uint32>(CHUNK_EDGE);
    if (TryAppendChunk(counts, chunkX, chunkY, chunkZ, inoutChunks) == false)
    {
        return false;
    }
    const uint32 localX = cell.X % static_cast<uint32>(CHUNK_EDGE);
    const uint32 localY = cell.Y % static_cast<uint32>(CHUNK_EDGE);
    const uint32 localZ = cell.Z % static_cast<uint32>(CHUNK_EDGE);
    const uint32 lastLocal = static_cast<uint32>(CHUNK_EDGE) - 1;
    if (localX == 0 && chunkX > 0 && TryAppendChunk(counts, chunkX - 1, chunkY, chunkZ, inoutChunks) == false)
    {
        return false;
    }
    if (localX == lastLocal && TryAppendChunk(counts, chunkX + 1, chunkY, chunkZ, inoutChunks) == false)
    {
        return false;
    }
    if (localY == 0 && chunkY > 0 && TryAppendChunk(counts, chunkX, chunkY - 1, chunkZ, inoutChunks) == false)
    {
        return false;
    }
    if (localY == lastLocal && TryAppendChunk(counts, chunkX, chunkY + 1, chunkZ, inoutChunks) == false)
    {
        return false;
    }
    if (localZ == 0 && chunkZ > 0 && TryAppendChunk(counts, chunkX, chunkY, chunkZ - 1, inoutChunks) == false)
    {
        return false;
    }
    if (localZ == lastLocal && TryAppendChunk(counts, chunkX, chunkY, chunkZ + 1, inoutChunks) == false)
    {
        return false;
    }
    return true;
}

void DeduplicateSortedChunks(foundation::Array<VoxelChunkCoordinate>& inoutChunks) noexcept
{
    const usize count = inoutChunks.GetSize();
    if (count <= 1)
    {
        return;
    }
    foundation::Sort(inoutChunks.GetData(), count, IsChunkLess);
    usize writeIndex = 1;
    for (usize readIndex = 1; readIndex < count; ++readIndex)
    {
        if (IsChunkEqual(inoutChunks[readIndex], inoutChunks[writeIndex - 1]) == false)
        {
            inoutChunks[writeIndex] = inoutChunks[readIndex];
            ++writeIndex;
        }
    }
    inoutChunks.Resize(writeIndex);
}

[[nodiscard]] VoxelResult ValidateBox(const VoxelGrid& grid, const VoxelCellBox& box, uint64& outCellCount) noexcept
{
    if (box.Minimum.X > box.Maximum.X || box.Minimum.Y > box.Maximum.Y || box.Minimum.Z > box.Maximum.Z)
    {
        return detail::MakeFailure(VoxelStatus::InvalidArgument, "box");
    }
    if (IsCellInside(grid, box.Minimum.X, box.Minimum.Y, box.Minimum.Z) == false ||
        IsCellInside(grid, box.Maximum.X, box.Maximum.Y, box.Maximum.Z) == false)
    {
        return detail::MakeFailure(VoxelStatus::OutOfRange, "box");
    }
    const uint64 extentX = uint64{box.Maximum.X - box.Minimum.X} + 1;
    const uint64 extentY = uint64{box.Maximum.Y - box.Minimum.Y} + 1;
    const uint64 extentZ = uint64{box.Maximum.Z - box.Minimum.Z} + 1;
    if (extentX > MAX_VOXEL_EDIT_CELLS || extentY > MAX_VOXEL_EDIT_CELLS / extentX)
    {
        return detail::MakeFailure(VoxelStatus::CapacityExceeded, "box");
    }
    const uint64 area = extentX * extentY;
    if (extentZ > MAX_VOXEL_EDIT_CELLS / area)
    {
        return detail::MakeFailure(VoxelStatus::CapacityExceeded, "box");
    }
    outCellCount = area * extentZ;
    return VoxelResult{};
}

/// Check that every cell of one chunk inside a grid of valid layout is empty or names a palette entry.
[[nodiscard]] VoxelResult ValidateChunkCells(const VoxelGrid& grid, const VoxelChunkCoordinate& chunk) noexcept
{
    constexpr uint32 EDGE = voxel_format::CHUNK_EDGE_CELLS;
    const usize paletteCount = grid.Palette.GetSize();
    const uint32 endX = foundation::math::Min((chunk.X + 1) * EDGE, grid.SizeX);
    const uint32 endY = foundation::math::Min((chunk.Y + 1) * EDGE, grid.SizeY);
    const uint32 endZ = foundation::math::Min((chunk.Z + 1) * EDGE, grid.SizeZ);
    for (uint32 z = chunk.Z * EDGE; z < endZ; ++z)
    {
        for (uint32 y = chunk.Y * EDGE; y < endY; ++y)
        {
            for (uint32 x = chunk.X * EDGE; x < endX; ++x)
            {
                const usize cellIndex = GetVoxelCellIndex(grid, x, y, z);
                if (grid.Cells[cellIndex] > paletteCount)
                {
                    return detail::MakeFailure(VoxelStatus::OutOfRange, "cells", VOXEL_UNKNOWN_OFFSET, cellIndex);
                }
            }
        }
    }
    return VoxelResult{};
}

[[nodiscard]] VoxelResult TryApplyPatch(VoxelGrid& inoutGrid, const VoxelEditPatch& patch, bool isUndo) noexcept
{
    const VoxelResult gridValidation = detail::ValidateGridLayout(inoutGrid);
    if (gridValidation.IsSuccess() == false)
    {
        return gridValidation;
    }
    const usize paletteCount = inoutGrid.Palette.GetSize();
    for (usize index = 0; index < patch.Changes.GetSize(); ++index)
    {
        const VoxelCellChange& change = patch.Changes[index];
        if (IsCellInside(inoutGrid, change.X, change.Y, change.Z) == false)
        {
            return detail::MakeFailure(VoxelStatus::OutOfRange, "patch", VOXEL_UNKNOWN_OFFSET, index);
        }
        const uint16 targetMaterial = isUndo == true ? change.PreviousMaterial : change.NewMaterial;
        if (targetMaterial > paletteCount)
        {
            return detail::MakeFailure(VoxelStatus::OutOfRange, "material", VOXEL_UNKNOWN_OFFSET, index);
        }
    }
    for (const VoxelCellChange& change : patch.Changes)
    {
        const uint16 targetMaterial = isUndo == true ? change.PreviousMaterial : change.NewMaterial;
        inoutGrid.Cells[GetVoxelCellIndex(inoutGrid, change.X, change.Y, change.Z)] = targetMaterial;
    }
    return VoxelResult{};
}

void SwapChunkMesh(VoxelChunkMesh& inoutDestination, VoxelChunkMesh& inoutSource) noexcept
{
    inoutDestination.Vertices.Swap(inoutSource.Vertices);
    inoutDestination.Indices.Swap(inoutSource.Indices);
    inoutDestination.Sections.Swap(inoutSource.Sections);
}
} // namespace

VoxelResult
InspectVoxelCell(const VoxelGrid& grid, const VoxelCellCoordinate& cell, VoxelCellInspection& outInspection) noexcept
{
    const VoxelResult gridValidation = detail::ValidateGridLayout(grid);
    if (gridValidation.IsSuccess() == false)
    {
        return gridValidation;
    }
    if (IsCellInside(grid, cell.X, cell.Y, cell.Z) == false)
    {
        return detail::MakeFailure(VoxelStatus::OutOfRange, "cell");
    }
    const uint16 material = GetVoxelCell(grid, cell.X, cell.Y, cell.Z);
    if (material > grid.Palette.GetSize())
    {
        return detail::MakeFailure(VoxelStatus::OutOfRange,
                                   "cells",
                                   VOXEL_UNKNOWN_OFFSET,
                                   GetVoxelCellIndex(grid, cell.X, cell.Y, cell.Z));
    }
    VoxelCellInspection inspection;
    inspection.Cell = cell;
    inspection.Block = VoxelBlockCoordinate
    {
        .X = cell.X / static_cast<uint32>(BLOCK_EDGE),
        .Y = cell.Y / static_cast<uint32>(BLOCK_EDGE),
        .Z = cell.Z / static_cast<uint32>(BLOCK_EDGE),
    };
    inspection.Chunk = VoxelChunkCoordinate
    {
        .X = cell.X / static_cast<uint32>(CHUNK_EDGE),
        .Y = cell.Y / static_cast<uint32>(CHUNK_EDGE),
        .Z = cell.Z / static_cast<uint32>(CHUNK_EDGE),
    };
    inspection.Material = material;
    inspection.IsOccupied = material != voxel_format::EMPTY_CELL;
    if (inspection.IsOccupied == true)
    {
        inspection.MaterialValues = grid.Palette[material - 1];
    }
    inspection.HasDirectionalBounds = false;
    outInspection = inspection;
    return VoxelResult{};
}

VoxelResult GetTouchedVoxelChunks(const VoxelGrid& grid,
                                  const VoxelCellBox& box,
                                  foundation::Array<VoxelChunkCoordinate>& outChunks) noexcept
{
    const VoxelResult gridValidation = detail::ValidateGridLayout(grid);
    if (gridValidation.IsSuccess() == false)
    {
        return gridValidation;
    }
    uint64 cellCount = 0;
    const VoxelResult boxValidation = ValidateBox(grid, box, cellCount);
    if (boxValidation.IsSuccess() == false)
    {
        return boxValidation;
    }
    const VoxelChunkCoordinate counts = GetVoxelChunkCounts(grid);
    const uint32 edge = static_cast<uint32>(CHUNK_EDGE);
    const uint32 lastLocal = edge - 1;
    const uint32 minChunkX = box.Minimum.X / edge;
    const uint32 maxChunkX = box.Maximum.X / edge;
    const uint32 minChunkY = box.Minimum.Y / edge;
    const uint32 maxChunkY = box.Maximum.Y / edge;
    const uint32 minChunkZ = box.Minimum.Z / edge;
    const uint32 maxChunkZ = box.Maximum.Z / edge;
    foundation::Array<VoxelChunkCoordinate> chunks;
    // Include every chunk intersecting the box.
    for (uint32 chunkZ = minChunkZ; chunkZ <= maxChunkZ; ++chunkZ)
    {
        for (uint32 chunkY = minChunkY; chunkY <= maxChunkY; ++chunkY)
        {
            for (uint32 chunkX = minChunkX; chunkX <= maxChunkX; ++chunkX)
            {
                if (TryAppendChunk(counts, chunkX, chunkY, chunkZ, chunks) == false)
                {
                    return detail::MakeFailure(VoxelStatus::AllocationFailed, "chunks");
                }
            }
        }
    }
    // Include face-adjacent seam neighbors only along faces where the box sits on a chunk boundary.
    if (box.Minimum.X % edge == 0 && minChunkX > 0)
    {
        for (uint32 chunkZ = minChunkZ; chunkZ <= maxChunkZ; ++chunkZ)
        {
            for (uint32 chunkY = minChunkY; chunkY <= maxChunkY; ++chunkY)
            {
                if (TryAppendChunk(counts, minChunkX - 1, chunkY, chunkZ, chunks) == false)
                {
                    return detail::MakeFailure(VoxelStatus::AllocationFailed, "chunks");
                }
            }
        }
    }
    if (box.Maximum.X % edge == lastLocal && maxChunkX + 1 < counts.X)
    {
        for (uint32 chunkZ = minChunkZ; chunkZ <= maxChunkZ; ++chunkZ)
        {
            for (uint32 chunkY = minChunkY; chunkY <= maxChunkY; ++chunkY)
            {
                if (TryAppendChunk(counts, maxChunkX + 1, chunkY, chunkZ, chunks) == false)
                {
                    return detail::MakeFailure(VoxelStatus::AllocationFailed, "chunks");
                }
            }
        }
    }
    if (box.Minimum.Y % edge == 0 && minChunkY > 0)
    {
        for (uint32 chunkZ = minChunkZ; chunkZ <= maxChunkZ; ++chunkZ)
        {
            for (uint32 chunkX = minChunkX; chunkX <= maxChunkX; ++chunkX)
            {
                if (TryAppendChunk(counts, chunkX, minChunkY - 1, chunkZ, chunks) == false)
                {
                    return detail::MakeFailure(VoxelStatus::AllocationFailed, "chunks");
                }
            }
        }
    }
    if (box.Maximum.Y % edge == lastLocal && maxChunkY + 1 < counts.Y)
    {
        for (uint32 chunkZ = minChunkZ; chunkZ <= maxChunkZ; ++chunkZ)
        {
            for (uint32 chunkX = minChunkX; chunkX <= maxChunkX; ++chunkX)
            {
                if (TryAppendChunk(counts, chunkX, maxChunkY + 1, chunkZ, chunks) == false)
                {
                    return detail::MakeFailure(VoxelStatus::AllocationFailed, "chunks");
                }
            }
        }
    }
    if (box.Minimum.Z % edge == 0 && minChunkZ > 0)
    {
        for (uint32 chunkY = minChunkY; chunkY <= maxChunkY; ++chunkY)
        {
            for (uint32 chunkX = minChunkX; chunkX <= maxChunkX; ++chunkX)
            {
                if (TryAppendChunk(counts, chunkX, chunkY, minChunkZ - 1, chunks) == false)
                {
                    return detail::MakeFailure(VoxelStatus::AllocationFailed, "chunks");
                }
            }
        }
    }
    if (box.Maximum.Z % edge == lastLocal && maxChunkZ + 1 < counts.Z)
    {
        for (uint32 chunkY = minChunkY; chunkY <= maxChunkY; ++chunkY)
        {
            for (uint32 chunkX = minChunkX; chunkX <= maxChunkX; ++chunkX)
            {
                if (TryAppendChunk(counts, chunkX, chunkY, maxChunkZ + 1, chunks) == false)
                {
                    return detail::MakeFailure(VoxelStatus::AllocationFailed, "chunks");
                }
            }
        }
    }
    DeduplicateSortedChunks(chunks);
    outChunks.Swap(chunks);
    return VoxelResult{};
}

VoxelResult GetTouchedVoxelChunks(const VoxelGrid& grid,
                                  const VoxelEditPatch& patch,
                                  foundation::Array<VoxelChunkCoordinate>& outChunks) noexcept
{
    const VoxelResult gridValidation = detail::ValidateGridLayout(grid);
    if (gridValidation.IsSuccess() == false)
    {
        return gridValidation;
    }
    const VoxelChunkCoordinate counts = GetVoxelChunkCounts(grid);
    foundation::Array<VoxelChunkCoordinate> chunks;
    for (usize index = 0; index < patch.Changes.GetSize(); ++index)
    {
        const VoxelCellChange& change = patch.Changes[index];
        if (IsCellInside(grid, change.X, change.Y, change.Z) == false)
        {
            return detail::MakeFailure(VoxelStatus::OutOfRange, "patch", VOXEL_UNKNOWN_OFFSET, index);
        }
        if (TryAppendCellAndSeamChunks(counts,
                                       VoxelCellCoordinate{ .X = change.X, .Y = change.Y, .Z = change.Z },
                                       chunks) == false)
        {
            return detail::MakeFailure(VoxelStatus::AllocationFailed, "chunks");
        }
    }
    DeduplicateSortedChunks(chunks);
    outChunks.Swap(chunks);
    return VoxelResult{};
}

VoxelResult TryApplyVoxelEdit(VoxelGrid& inoutGrid, const VoxelEditRequest& request, VoxelEditPatch& outPatch) noexcept
{
    const VoxelResult gridValidation = detail::ValidateGridLayout(inoutGrid);
    if (gridValidation.IsSuccess() == false)
    {
        return gridValidation;
    }
    uint64 cellCount = 0;
    const VoxelResult boxValidation = ValidateBox(inoutGrid, request.Box, cellCount);
    if (boxValidation.IsSuccess() == false)
    {
        return boxValidation;
    }
    const bool hasMaterialOperand =
        request.Operation == VoxelEditOperation::Add || request.Operation == VoxelEditOperation::Paint;
    if (hasMaterialOperand == true &&
        (request.Material == voxel_format::EMPTY_CELL || request.Material > inoutGrid.Palette.GetSize()))
    {
        return detail::MakeFailure(VoxelStatus::OutOfRange, "material");
    }

    foundation::Array<VoxelCellChange> changes;
    if (changes.TryEnsureCapacity(static_cast<usize>(cellCount)) == false)
    {
        return detail::MakeFailure(VoxelStatus::AllocationFailed, "changes");
    }
    for (uint32 z = request.Box.Minimum.Z; z <= request.Box.Maximum.Z; ++z)
    {
        for (uint32 y = request.Box.Minimum.Y; y <= request.Box.Maximum.Y; ++y)
        {
            for (uint32 x = request.Box.Minimum.X; x <= request.Box.Maximum.X; ++x)
            {
                const usize cellIndex = GetVoxelCellIndex(inoutGrid, x, y, z);
                const uint16 previous = inoutGrid.Cells[cellIndex];
                if (previous > inoutGrid.Palette.GetSize())
                {
                    return detail::MakeFailure(VoxelStatus::OutOfRange, "cells", VOXEL_UNKNOWN_OFFSET, cellIndex);
                }
                uint16 updated = previous;
                switch (request.Operation)
                {
                    case VoxelEditOperation::Add:
                        if (previous == voxel_format::EMPTY_CELL)
                        {
                            updated = request.Material;
                        }
                        break;
                    case VoxelEditOperation::Remove:
                        if (previous != voxel_format::EMPTY_CELL)
                        {
                            updated = voxel_format::EMPTY_CELL;
                        }
                        break;
                    case VoxelEditOperation::Paint:
                        if (previous != voxel_format::EMPTY_CELL && previous != request.Material)
                        {
                            updated = request.Material;
                        }
                        break;
                }
                if (updated != previous)
                {
                    const VoxelCellChange change
                    {
                        .X = x,
                        .Y = y,
                        .Z = z,
                        .PreviousMaterial = previous,
                        .NewMaterial = updated,
                    };
                    if (changes.TryAdd(change) == false)
                    {
                        return detail::MakeFailure(VoxelStatus::AllocationFailed, "changes");
                    }
                }
            }
        }
    }

    if (changes.IsEmpty() == true)
    {
        switch (request.Operation)
        {
            case VoxelEditOperation::Add:
                return detail::MakeFailure(VoxelStatus::DuplicateEntry, "cell");
            case VoxelEditOperation::Remove:
                return detail::MakeFailure(VoxelStatus::MissingField, "cell");
            case VoxelEditOperation::Paint:
                return detail::MakeFailure(VoxelStatus::DuplicateEntry, "material");
        }
    }

    for (const VoxelCellChange& change : changes)
    {
        inoutGrid.Cells[GetVoxelCellIndex(inoutGrid, change.X, change.Y, change.Z)] = change.NewMaterial;
    }
    VoxelEditPatch patch;
    patch.Changes.Swap(changes);
    outPatch.Revision = patch.Revision;
    outPatch.Changes.Swap(patch.Changes);
    return VoxelResult{};
}

VoxelResult TryUndoVoxelEdit(VoxelGrid& inoutGrid, const VoxelEditPatch& patch) noexcept
{
    return TryApplyPatch(inoutGrid, patch, true);
}

VoxelResult TryRedoVoxelEdit(VoxelGrid& inoutGrid, const VoxelEditPatch& patch) noexcept
{
    return TryApplyPatch(inoutGrid, patch, false);
}

std::string_view DescribeVoxelEditFailure(const VoxelResult& result, VoxelEditOperation operation) noexcept
{
    if (result.Status == VoxelStatus::Success)
    {
        return {};
    }
    if (result.Status == VoxelStatus::AllocationFailed)
    {
        return "Not enough memory to apply this voxel edit. Use a smaller box region or free memory and retry.";
    }
    if (result.Field == "box")
    {
        if (result.Status == VoxelStatus::InvalidArgument)
        {
            return "The box minimum exceeds its maximum. Swap the Min and Max coordinates so Min <= Max.";
        }
        if (result.Status == VoxelStatus::CapacityExceeded)
        {
            return "The box region exceeds the per-edit cell limit. Split the edit into smaller boxes.";
        }
        return "The edit box lies outside the grid bounds. Enter coordinates between 0 and grid size minus 1.";
    }
    if (result.Field == "material")
    {
        if (result.Status == VoxelStatus::DuplicateEntry && operation == VoxelEditOperation::Paint)
        {
            return "No occupied cell changed material. Choose a different palette material or target an occupied cell "
                   "with a different index.";
        }
        return "The material index is outside the palette. Choose a palette index from 1 to the palette size.";
    }
    if (result.Field == "cell")
    {
        if (operation == VoxelEditOperation::Add && result.Status == VoxelStatus::DuplicateEntry)
        {
            return "Every cell in the target region is already filled. Remove cells first, use Paint to recolor them, "
                   "or target an empty cell.";
        }
        if (operation == VoxelEditOperation::Remove && result.Status == VoxelStatus::MissingField)
        {
            return "Every cell in the target region is already empty. Target an occupied cell to remove it.";
        }
        return "The target cell lies outside the grid bounds. Enter coordinates between 0 and grid size minus 1.";
    }
    return "The voxel edit could not be applied. Check the grid, target coordinates and palette material, then retry.";
}

void VoxelChunkMeshCache::Clear() noexcept
{
    mChunkCounts = VoxelChunkCoordinate{};
    mChunks.Clear();
}

VoxelResult VoxelChunkMeshCache::TryBuild(const VoxelGrid& grid, usize* outRebuiltChunkCountOrNull) noexcept
{
    const VoxelResult gridValidation = ValidateVoxelGrid(grid);
    if (gridValidation.IsSuccess() == false)
    {
        return gridValidation;
    }
    const VoxelChunkCoordinate counts = GetVoxelChunkCounts(grid);
    const usize totalChunks = usize{counts.X} * counts.Y * counts.Z;
    foundation::Array<VoxelChunkMesh> builtChunks;
    if (builtChunks.TryResize(totalChunks) == false)
    {
        return detail::MakeFailure(VoxelStatus::AllocationFailed, "chunks");
    }
    for (uint32 chunkZ = 0; chunkZ < counts.Z; ++chunkZ)
    {
        for (uint32 chunkY = 0; chunkY < counts.Y; ++chunkY)
        {
            for (uint32 chunkX = 0; chunkX < counts.X; ++chunkX)
            {
                const VoxelChunkCoordinate chunk{ .X = chunkX, .Y = chunkY, .Z = chunkZ };
                const usize linearIndex = GetVoxelChunkLinearIndex(counts, chunk);
                const VoxelResult built = TryBuildVoxelChunkMesh(grid, chunk, builtChunks[linearIndex]);
                if (built.IsSuccess() == false)
                {
                    return built;
                }
            }
        }
    }
    mChunkCounts = counts;
    mChunks.Swap(builtChunks);
    if (outRebuiltChunkCountOrNull != nullptr)
    {
        *outRebuiltChunkCountOrNull = totalChunks;
    }
    return VoxelResult{};
}

VoxelResult VoxelChunkMeshCache::TryUpdateChunks(const VoxelGrid& grid,
                                                 foundation::BorrowedView<const VoxelChunkCoordinate> chunks,
                                                 usize& outRebuiltChunkCount) noexcept
{
    VoxelChunkMeshUpdate update;
    const VoxelResult prepared = TryPrepareUpdate(grid, chunks, update);
    if (prepared.IsSuccess() == false)
    {
        return prepared;
    }
    CommitUpdate(update);
    outRebuiltChunkCount = chunks.GetSize();
    return VoxelResult{};
}

VoxelResult VoxelChunkMeshCache::TryPrepareUpdate(const VoxelGrid& grid,
                                                  foundation::BorrowedView<const VoxelChunkCoordinate> chunks,
                                                  VoxelChunkMeshUpdate& outUpdate) const noexcept
{
    const VoxelResult gridValidation = detail::ValidateGridLayout(grid);
    if (gridValidation.IsSuccess() == false)
    {
        return gridValidation;
    }
    const VoxelChunkCoordinate counts = GetVoxelChunkCounts(grid);
    if (IsChunkEqual(counts, mChunkCounts) == false || mChunks.IsEmpty() == true)
    {
        return detail::MakeFailure(VoxelStatus::InvalidArgument, "chunkCounts");
    }
    VoxelChunkMeshUpdate update;
    if (update.Meshes.TryResize(chunks.GetSize()) == false || update.Chunks.TryAddRange(chunks) == false)
    {
        return detail::MakeFailure(VoxelStatus::AllocationFailed, "chunks");
    }
    for (usize index = 0; index < chunks.GetSize(); ++index)
    {
        const VoxelChunkCoordinate& chunk = chunks[index];
        if (chunk.X >= counts.X || chunk.Y >= counts.Y || chunk.Z >= counts.Z)
        {
            return detail::MakeFailure(VoxelStatus::OutOfRange, "chunk", VOXEL_UNKNOWN_OFFSET, index);
        }
        const VoxelResult cellValidation = ValidateChunkCells(grid, chunk);
        if (cellValidation.IsSuccess() == false)
        {
            return cellValidation;
        }
        const VoxelResult built = TryBuildVoxelChunkMesh(grid, chunk, update.Meshes[index]);
        if (built.IsSuccess() == false)
        {
            return built;
        }
    }
    outUpdate.Chunks.Swap(update.Chunks);
    outUpdate.Meshes.Swap(update.Meshes);
    return VoxelResult{};
}

void VoxelChunkMeshCache::CommitUpdate(VoxelChunkMeshUpdate& inoutUpdate) noexcept
{
    LUDUS_ASSERT(inoutUpdate.Chunks.GetSize() == inoutUpdate.Meshes.GetSize());
    for (usize index = 0; index < inoutUpdate.Chunks.GetSize(); ++index)
    {
        const usize linearIndex = GetVoxelChunkLinearIndex(mChunkCounts, inoutUpdate.Chunks[index]);
        LUDUS_ASSERT(linearIndex < mChunks.GetSize());
        SwapChunkMesh(mChunks[linearIndex], inoutUpdate.Meshes[index]);
    }
}

VoxelResult VoxelChunkMeshCache::TryApplyPatchAndUpdate(const VoxelGrid& grid,
                                                        const VoxelEditPatch& patch,
                                                        VoxelEditReport& outReport) noexcept
{
    foundation::Array<VoxelChunkCoordinate> touchedChunks;
    const VoxelResult touchedResult = GetTouchedVoxelChunks(grid, patch, touchedChunks);
    if (touchedResult.IsSuccess() == false)
    {
        return touchedResult;
    }
    usize rebuiltCount = 0;
    const VoxelResult updateResult = TryUpdateChunks(
        grid,
        foundation::BorrowedView<const VoxelChunkCoordinate>(touchedChunks.GetData(), touchedChunks.GetSize()),
        rebuiltCount);
    if (updateResult.IsSuccess() == false)
    {
        return updateResult;
    }
    outReport.Revision = patch.Revision;
    outReport.ChangedCellCount = patch.Changes.GetSize();
    outReport.RebuiltChunkCount = rebuiltCount;
    outReport.RebuiltChunks.Swap(touchedChunks);
    return VoxelResult{};
}

const VoxelChunkMesh* VoxelChunkMeshCache::GetChunkMeshOrNull(const VoxelChunkCoordinate& chunk) const noexcept
{
    if (mChunks.IsEmpty() == true || chunk.X >= mChunkCounts.X || chunk.Y >= mChunkCounts.Y ||
        chunk.Z >= mChunkCounts.Z)
    {
        return nullptr;
    }
    return &mChunks[GetVoxelChunkLinearIndex(mChunkCounts, chunk)];
}
} // namespace ludus::content::voxel
