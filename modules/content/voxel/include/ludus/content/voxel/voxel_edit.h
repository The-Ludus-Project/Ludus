#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/content/voxel/voxel_grid.h>
#include <ludus/content/voxel/voxel_mesh.h>

#include <string_view>

/// @file
/// Cell editing, compact undo/redo patches, incremental chunk mesh caching and cell inspection for
/// Ludus::ContentVoxel (voxel worlds V5).
///
/// An edit mutates the canonical CPU VoxelGrid and records only changed cells in a VoxelEditPatch.
/// Rebuilding meshes uses VoxelChunkMeshCache so only chunks owning changed cells and their
/// face-adjacent seam neighbors are rebuilt. Every failed edit leaves the grid, patch and cache
/// unchanged. See docs/architecture/voxel-worlds.md, "Edit in the World".
namespace ludus::content::voxel
{
using foundation::uint64;

/// Most cells a single box edit may visit before failing with CapacityExceeded.
inline constexpr uint64 MAX_VOXEL_EDIT_CELLS = uint64{1} << 20;

/// Editing operation applied to a cell or inclusive cell box.
enum class VoxelEditOperation : uint8
{
    /// Fill empty cells in the region with the requested palette material.
    Add,
    /// Clear occupied cells in the region to EMPTY_CELL.
    Remove,
    /// Replace the material of occupied cells in the region without filling empty cells.
    Paint,
};

/// Integer coordinates of one cell in a VoxelGrid.
struct VoxelCellCoordinate final
{
    uint32 X = 0; ///< Cell coordinate along X.
    uint32 Y = 0; ///< Cell coordinate along Y.
    uint32 Z = 0; ///< Cell coordinate along Z.

    /// Whether every coordinate matches.
    [[nodiscard]] constexpr bool operator==(const VoxelCellCoordinate&) const noexcept = default;
};

/// Integer coordinates of one 4³ block in a VoxelGrid.
struct VoxelBlockCoordinate final
{
    uint32 X = 0; ///< Block coordinate along X; covers cells [4 X, 4 X + 4).
    uint32 Y = 0; ///< Block coordinate along Y.
    uint32 Z = 0; ///< Block coordinate along Z.

    /// Whether every coordinate matches.
    [[nodiscard]] constexpr bool operator==(const VoxelBlockCoordinate&) const noexcept = default;
};

/// Inclusive cell box [Min, Max]. A single-cell edit sets Min equal to Max.
struct VoxelCellBox final
{
    VoxelCellCoordinate Minimum{}; ///< Smallest cell coordinate along each axis.
    VoxelCellCoordinate Maximum{}; ///< Largest cell coordinate along each axis, inclusive.

    /// Build a box covering one cell.
    [[nodiscard]] static constexpr VoxelCellBox Single(uint32 x, uint32 y, uint32 z) noexcept
    {
        return VoxelCellBox
        {
            .Minimum = { .X = x, .Y = y, .Z = z },
            .Maximum = { .X = x, .Y = y, .Z = z },
        };
    }

    /// Whether the box covers exactly one cell.
    [[nodiscard]] constexpr bool IsSingleCell() const noexcept
    {
        return Minimum == Maximum;
    }
};

/// Request to add, remove or paint cells in an inclusive box.
struct VoxelEditRequest final
{
    VoxelEditOperation Operation = VoxelEditOperation::Add; ///< Action to perform.
    VoxelCellBox Box{};                                     ///< Inclusive region in grid cell coordinates.
    uint16 Material = 0;                                    ///< Palette index in [1, Palette.GetSize()] for Add/Paint.
};

/// One cell transition recorded by a successful edit for exact undo and redo.
struct VoxelCellChange final
{
    uint32 X = 0;                ///< Cell coordinate along X.
    uint32 Y = 0;                ///< Cell coordinate along Y.
    uint32 Z = 0;                ///< Cell coordinate along Z.
    uint16 PreviousMaterial = 0; ///< Material before the edit (0 for empty).
    uint16 NewMaterial = 0;      ///< Material after the edit (0 for empty).

    /// Whether coordinates and both material indices match.
    [[nodiscard]] constexpr bool operator==(const VoxelCellChange&) const noexcept = default;
};

/// Compact reversible delta produced by TryApplyVoxelEdit.
struct VoxelEditPatch final
{
    uint64 Revision = 0;                        ///< Revision assigned to this edit.
    foundation::Array<VoxelCellChange> Changes; ///< Changed cells in ascending X, Y, Z order.
};

/// Summary of an incremental chunk rebuild after an edit, undo or redo.
struct VoxelEditReport final
{
    uint64 Revision = 0;                                   ///< Revision of the applied patch.
    usize ChangedCellCount = 0;                            ///< Cells whose material changed.
    usize RebuiltChunkCount = 0;                           ///< Chunks rebuilt (touched plus seam neighbors).
    foundation::Array<VoxelChunkCoordinate> RebuiltChunks; ///< Coordinates of every rebuilt chunk, sorted.
};

/// Inspection facts for one cell in a valid VoxelGrid.
struct VoxelCellInspection final
{
    VoxelCellCoordinate Cell{};        ///< Cell coordinate.
    VoxelBlockCoordinate Block{};      ///< Enclosing 4³ block coordinate.
    VoxelChunkCoordinate Chunk{};      ///< Enclosing 16³ chunk coordinate.
    uint16 Material = 0;               ///< Palette index at Cell; 0 when empty.
    VoxelMaterial MaterialValues{};    ///< Palette entry when occupied; default when empty.
    bool IsOccupied = false;           ///< True when Material != EMPTY_CELL.
    bool HasDirectionalBounds = false; ///< True when LUVOX carries V3 directional empty-space bounds.
};

/// Monotonic revision gate preventing stale chunk rebuilds from publishing over newer ones.
class VoxelMeshRevisionState final
{
public:
    /// Reset both requested and published revisions to initialRevision.
    void Reset(uint64 initialRevision = 0) noexcept
    {
        mRequestedRevision = initialRevision;
        mPublishedRevision = initialRevision;
    }

    /// Reserve and return the next revision to build.
    [[nodiscard]] uint64 RequestNext() noexcept
    {
        ++mRequestedRevision;
        return mRequestedRevision;
    }

    /// Publish candidateRevision only when it matches the latest request and advances PublishedRevision.
    /// Returns false without changing state when candidateRevision is stale or already published.
    [[nodiscard]] bool TryPublish(uint64 candidateRevision) noexcept
    {
        if (candidateRevision <= mPublishedRevision || candidateRevision != mRequestedRevision)
        {
            return false;
        }
        mPublishedRevision = candidateRevision;
        return true;
    }

    /// Latest requested revision.
    [[nodiscard]] LUDUS_INLINE uint64 GetRequestedRevision() const noexcept
    {
        return mRequestedRevision;
    }

    /// Latest published revision shown to consumers.
    [[nodiscard]] LUDUS_INLINE uint64 GetPublishedRevision() const noexcept
    {
        return mPublishedRevision;
    }

    /// True while a newer revision has been requested but not yet published.
    [[nodiscard]] LUDUS_INLINE bool HasPendingRevision() const noexcept
    {
        return mRequestedRevision > mPublishedRevision;
    }

private:
    uint64 mRequestedRevision = 0;
    uint64 mPublishedRevision = 0;
};

/// Linear index of a chunk within a grid with GetVoxelChunkCounts equal to counts.
[[nodiscard]] LUDUS_INLINE constexpr usize GetVoxelChunkLinearIndex(const VoxelChunkCoordinate& counts,
                                                                    const VoxelChunkCoordinate& chunk) noexcept
{
    return (usize{chunk.Z} * counts.Y + chunk.Y) * counts.X + chunk.X;
}

// An edit must cost the same in a large grid as in a small one. The functions below therefore check the size, the
// palette and the cells they read, and TryBuild and the cook check every cell. Call ValidateVoxelGrid once for a grid
// whose cells come from elsewhere.

/// Inspect the cell, block, chunk and material of cell in a valid grid.
/// @return Success, or OutOfRange when cell lies outside the grid or its material outside the palette (outInspection
/// unchanged).
[[nodiscard]] VoxelResult
InspectVoxelCell(const VoxelGrid& grid, const VoxelCellCoordinate& cell, VoxelCellInspection& outInspection) noexcept;

/// Collect the unique, sorted list of chunks containing box and any face-adjacent seam neighbors
/// whose exposed faces depend on cells on the box boundary. Reads no cell.
[[nodiscard]] VoxelResult GetTouchedVoxelChunks(const VoxelGrid& grid,
                                                const VoxelCellBox& box,
                                                foundation::Array<VoxelChunkCoordinate>& outChunks) noexcept;

/// Collect the unique, sorted list of chunks containing changed cells in patch and any
/// face-adjacent seam neighbors whose exposed faces depend on those changed cells. Reads no cell.
[[nodiscard]] VoxelResult GetTouchedVoxelChunks(const VoxelGrid& grid,
                                                const VoxelEditPatch& patch,
                                                foundation::Array<VoxelChunkCoordinate>& outChunks) noexcept;

/// Validate and apply an Add, Remove or Paint edit to inoutGrid, recording changed cells in outPatch.
/// On failure (invalid box, out-of-range cell/material, capacity exceeded, no-op region or allocation
/// failure), inoutGrid and outPatch are left unchanged. Only the cells of the box are checked against the palette.
[[nodiscard]] VoxelResult
TryApplyVoxelEdit(VoxelGrid& inoutGrid, const VoxelEditRequest& request, VoxelEditPatch& outPatch) noexcept;

/// Undo a previously applied patch by restoring PreviousMaterial for every changed cell.
/// Fails without changing inoutGrid if any coordinate is out of range or any PreviousMaterial exceeds the palette.
[[nodiscard]] VoxelResult TryUndoVoxelEdit(VoxelGrid& inoutGrid, const VoxelEditPatch& patch) noexcept;

/// Redo a previously undone patch by restoring NewMaterial for every changed cell.
/// Fails without changing inoutGrid if any coordinate is out of range or any NewMaterial exceeds the palette.
[[nodiscard]] VoxelResult TryRedoVoxelEdit(VoxelGrid& inoutGrid, const VoxelEditPatch& patch) noexcept;

/// Human-readable cause and fix for a failed edit operation.
[[nodiscard]] std::string_view DescribeVoxelEditFailure(const VoxelResult& result,
                                                        VoxelEditOperation operation) noexcept;

/// Chunk meshes built for one edit and not yet shown, from VoxelChunkMeshCache::TryPrepareUpdate.
struct VoxelChunkMeshUpdate final
{
    foundation::Array<VoxelChunkCoordinate> Chunks; ///< Chunks the update replaces, each listed once.
    foundation::Array<VoxelChunkMesh> Meshes;       ///< Replacement mesh of each entry of Chunks.
};

/// Per-chunk triangle mesh cache supporting atomic incremental updates on touched chunks.
class VoxelChunkMeshCache final
{
public:
    /// Discard every cached chunk mesh and reset chunk counts to zero.
    void Clear() noexcept;

    /// Build every chunk mesh for grid into the cache. On failure the previous cache is preserved.
    [[nodiscard]] VoxelResult TryBuild(const VoxelGrid& grid, usize* outRebuiltChunkCountOrNull = nullptr) noexcept;

    /// Rebuild only the requested chunks against grid and swap them in atomically.
    /// On failure (grid size mismatch, invalid chunk coordinate or allocation failure), every
    /// cached chunk mesh remains unchanged and outRebuiltChunkCount is unchanged.
    [[nodiscard]] VoxelResult TryUpdateChunks(const VoxelGrid& grid,
                                              foundation::BorrowedView<const VoxelChunkCoordinate> chunks,
                                              usize& outRebuiltChunkCount) noexcept;

    /// Build the replacement meshes of `chunks` against `grid` without changing the cache.
    ///
    /// With CommitUpdate this splits TryUpdateChunks in two, so that a caller can prepare other products of the same
    /// edit, such as colliders, and show all of them or none.
    /// @param grid Valid grid whose chunk counts equal the cached ones. Its layout and the cells of `chunks` are
    /// checked; the other cells are not read, except those beside a listed chunk, which count as filled or empty.
    /// @param chunks Chunks to rebuild, each listed once.
    /// @param outUpdate Receives the meshes; unchanged on failure.
    /// @return Success; InvalidArgument for a grid of another size or an empty cache; OutOfRange for a chunk outside
    /// the grid or a checked cell outside the palette; AllocationFailed; or a ValidateVoxelGrid failure.
    [[nodiscard]] VoxelResult TryPrepareUpdate(const VoxelGrid& grid,
                                               foundation::BorrowedView<const VoxelChunkCoordinate> chunks,
                                               VoxelChunkMeshUpdate& outUpdate) const noexcept;
    /// Show a prepared update. Never allocates and cannot fail; `inoutUpdate` receives the replaced meshes.
    /// @pre `inoutUpdate` came from TryPrepareUpdate on this cache, and the cache was not rebuilt since.
    void CommitUpdate(VoxelChunkMeshUpdate& inoutUpdate) noexcept;
    /// Compute touched chunks (including seam neighbors) from patch and update only those chunks.
    /// On failure the cache and outReport are left unchanged.
    [[nodiscard]] VoxelResult
    TryApplyPatchAndUpdate(const VoxelGrid& grid, const VoxelEditPatch& patch, VoxelEditReport& outReport) noexcept;

    /// Borrow the cached mesh for chunk, or nullptr if empty or chunk is out of range.
    [[nodiscard]] const VoxelChunkMesh* GetChunkMeshOrNull(const VoxelChunkCoordinate& chunk) const noexcept;

    /// Chunk counts along X, Y and Z of the cached grid.
    [[nodiscard]] LUDUS_INLINE VoxelChunkCoordinate GetChunkCounts() const noexcept
    {
        return mChunkCounts;
    }

    /// Total number of chunks in the cache (X * Y * Z).
    [[nodiscard]] LUDUS_INLINE usize GetLinearChunkCount() const noexcept
    {
        return mChunks.GetSize();
    }

    /// True when no grid has been built into the cache yet.
    [[nodiscard]] LUDUS_INLINE bool IsEmpty() const noexcept
    {
        return mChunks.IsEmpty();
    }

private:
    VoxelChunkCoordinate mChunkCounts{};
    foundation::Array<VoxelChunkMesh> mChunks;
};
} // namespace ludus::content::voxel
