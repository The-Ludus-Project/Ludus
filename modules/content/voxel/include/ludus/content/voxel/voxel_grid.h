#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>

#include <ludus/content/voxel_format/limits.h>
#include <ludus/content/voxel_format/luvox.h>

#include <string_view>

/// @file
/// Canonical CPU voxel grid of Ludus::ContentVoxel and the status every voxel operation reports.
///
/// A VoxelGrid is the decoded, editable form of a voxel asset: a dense array of 16-bit palette
/// indices and the palette they name. The source parser (voxel_source.h), the MagicaVoxel
/// importer (magica_voxel.h) and the cooked-asset decoder (voxel_cook.h) produce it; the cooker
/// and the CPU oracle queries (voxel_raycast.h) read it. The format and coordinate conventions
/// are in docs/modules/content/voxel.md.
namespace ludus::content::voxel
{
using foundation::float32;
using foundation::uint16;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;

/// @brief One palette entry: an ordinary Ludus material for every cell holding its index.
struct VoxelMaterial final
{
    uint8 Red = 0;   ///< Base color red, sRGB encoded.
    uint8 Green = 0; ///< Base color green, sRGB encoded.
    uint8 Blue = 0;  ///< Base color blue, sRGB encoded.
    /// Perceptual roughness; voxel_format::UNORM_MAXIMUM is one.
    uint8 Roughness = static_cast<uint8>(voxel_format::UNORM_MAXIMUM);
    uint8 Metallic = 0; ///< Metalness; voxel_format::UNORM_MAXIMUM is one.
    /// Emitted luminance in nits (cd/m²), tinted by the base color; finite, in [0, MAX_EMISSION_NITS].
    float32 EmissionNits = 0.0F;

    /// Whether every field matches; emission compares by value.
    [[nodiscard]] constexpr bool operator==(const VoxelMaterial&) const noexcept = default;
};

/// @brief Bounded grid of palette indices in its own object space.
///
/// Cell (x, y, z) covers [x, x + 1) x [y, y + 1) x [z, z + 1) in cell units, with Ludus's
/// right-handed, +Y-up axes. Cells holds SizeX * SizeY * SizeZ indices, X fastest, then Y, then
/// Z. Index 0 is empty; index i > 0 names Palette[i - 1]. ValidateVoxelGrid states the
/// remaining invariants; every producer in this module returns a valid grid.
struct VoxelGrid final
{
    uint32 SizeX = 0;                         ///< Cells along X, 1..MAX_GRID_EDGE_CELLS.
    uint32 SizeY = 0;                         ///< Cells along Y, 1..MAX_GRID_EDGE_CELLS.
    uint32 SizeZ = 0;                         ///< Cells along Z, 1..MAX_GRID_EDGE_CELLS.
    uint32 CellSizeMicrometres = 0;           ///< Cell edge in micrometres.
    foundation::Array<VoxelMaterial> Palette; ///< Entries for indices 1..Palette.GetSize().
    foundation::Array<uint16> Cells;          ///< Palette index per cell, X fastest.
};

/// @brief Outcome of a voxel operation. Every failure leaves the operation's outputs unchanged.
enum class VoxelStatus : uint8
{
    /// The operation completed.
    Success,
    /// An argument is invalid, for example an empty view or an out-of-range cell size.
    InvalidArgument,
    /// The input is not well-formed JSON, `.vox` or LUVOX structure.
    InvalidSyntax,
    /// The input ends inside a header, chunk or record.
    Truncated,
    /// The input declares a version this build does not read.
    UnsupportedVersion,
    /// The input uses a feature this version does not import, for example several `.vox` models.
    Unsupported,
    /// A required field, chunk or record is absent.
    MissingField,
    /// A source object holds a field this schema does not define.
    UnknownField,
    /// A source value has the wrong JSON type.
    WrongType,
    /// A key, chunk or cell appears more than once.
    DuplicateEntry,
    /// A value lies outside its documented range.
    OutOfRange,
    /// The input exceeds a size, cell, palette, chunk or block limit.
    CapacityExceeded,
    /// Cooked bytes are well-formed but violate a canonical-form rule of luvox.h.
    NonCanonical,
    /// Storage could not be allocated.
    AllocationFailed,
};

/// Offset reported when a failure has no byte position in its input.
inline constexpr usize VOXEL_UNKNOWN_OFFSET = ~usize{0};
/// Index reported when a failure does not concern one entry of a list.
inline constexpr usize VOXEL_NO_INDEX = ~usize{0};

/// @brief Status and location of a voxel operation's first failure, so a tool can point at it.
struct VoxelResult final
{
    VoxelStatus Status = VoxelStatus::Success; ///< Overall outcome.
    /// Byte offset in the input where the failure was found, or VOXEL_UNKNOWN_OFFSET.
    usize Offset = VOXEL_UNKNOWN_OFFSET;
    /// Static name of the failing field, chunk or record (for example "palette.roughness" or "XYZI"); empty if none.
    std::string_view Field;
    /// Entry index within Field's list (palette entry, cell, box, voxel), or VOXEL_NO_INDEX.
    usize Index = VOXEL_NO_INDEX;

    /// Whether the operation succeeded.
    [[nodiscard]] constexpr bool IsSuccess() const noexcept
    {
        return Status == VoxelStatus::Success;
    }
};

/// @brief Linear index of cell (x, y, z) in VoxelGrid::Cells.
/// @pre x < grid.SizeX, y < grid.SizeY and z < grid.SizeZ.
[[nodiscard]] LUDUS_INLINE constexpr usize
GetVoxelCellIndex(const VoxelGrid& grid, uint32 x, uint32 y, uint32 z) noexcept
{
    return (usize{z} * grid.SizeY + y) * grid.SizeX + x;
}

/// @brief Palette index of cell (x, y, z), or voxel_format::EMPTY_CELL outside the grid.
/// @pre `grid` is valid (ValidateVoxelGrid).
[[nodiscard]] LUDUS_INLINE constexpr uint16 GetVoxelCell(const VoxelGrid& grid, uint32 x, uint32 y, uint32 z) noexcept
{
    if (x >= grid.SizeX || y >= grid.SizeY || z >= grid.SizeZ)
    {
        return voxel_format::EMPTY_CELL;
    }
    return grid.Cells[GetVoxelCellIndex(grid, x, y, z)];
}

/// @brief Check every VoxelGrid invariant the cooker relies on.
///
/// Sizes are 1..MAX_GRID_EDGE_CELLS with at most MAX_GRID_CELLS cells and MAX_CHUNKS chunks; the
/// cell size lies in [MIN_CELL_SIZE_MICROMETRES, MAX_CELL_SIZE_MICROMETRES]; Cells holds one
/// index per cell, each at most Palette.GetSize(); the palette has at most MAX_PALETTE_ENTRIES
/// entries, each emission finite and in [0, MAX_EMISSION_NITS].
/// @return Success, InvalidArgument, OutOfRange or CapacityExceeded with the failing field.
[[nodiscard]] VoxelResult ValidateVoxelGrid(const VoxelGrid& grid) noexcept;
} // namespace ludus::content::voxel
