#pragma once

// Decoded tiles of a regional plan, for games that load published tiles without the planner. Format:
// ludus/content/plan_format/region_tile_format.h.

#include <ludus/foundation/base/core.h>

#include <ludus/content/plan_format/plan_cell.h>
#include <ludus/content/plan_format/region_tile_format.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

namespace ludus::content::region_tiles
{
using foundation::uint16;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;

/// @brief Persistent identity of a road cell or parcel. Independent of tiles and of arrival order.
struct RegionIdentity final
{
    /// The region.
    uint32 Region = 0;
    /// The block of a parcel; zero for a road cell.
    uint16 Block = 0;
    /// GetPlanSlot of the identity cell.
    uint16 Slot = 0;
    /// Field-wise equality.
    [[nodiscard]] bool operator==(const RegionIdentity&) const noexcept = default;
};

/// @brief One road cell.
struct RegionRoad final
{
    /// Region, block zero and the cell's slot.
    RegionIdentity Identity;
    /// The cell, relative to the region's first cell.
    plan_format::PlanPoint At;
    /// REGION_LINK_* flags.
    uint8 Links = 0;
    /// Whether the through road uses the cell.
    bool IsThrough = false;
    /// Whether the cell belongs to the authored street.
    bool IsStreet = false;
    /// Field-wise equality.
    [[nodiscard]] bool operator==(const RegionRoad&) const noexcept = default;
};

/// @brief One parcel of the block. The tile that owns its identity cell publishes all of it.
struct RegionLot final
{
    /// Region, block, and the slot of the lot's first frontage cell, or of its first cell for an interior.
    RegionIdentity Identity;
    /// Building land or an admitted interior.
    plan_format::RegionLotUse Use = plan_format::RegionLotUse::Buildable;
    /// The street it fronts; zero for an interior.
    uint16 Street = 0;
    /// Cell edges shared with the street.
    uint16 Frontage = 0;
    /// The assignment bound to the lot, or zero.
    uint16 Assignment = 0;
    /// The assigned style, or zero.
    uint16 Style = 0;
    /// Cells in row order. They may lie in a neighboring tile.
    foundation::Array<plan_format::PlanPoint> Cells;
};

/// @brief The accepted content one tile publishes.
struct RegionTile final
{
    /// Region the tile belongs to.
    uint32 Region = 0;
    /// Position in the strip, counted from the west.
    uint16 Tile = 0;
    /// Tile edge in cells.
    uint16 CellsPerSide = 0;
    /// Interface on the western boundary, or zero for the first tile.
    uint16 EntryInterface = 0;
    /// Interface on the eastern boundary, or zero for the last tile.
    uint16 ExitInterface = 0;
    /// Cells of the through road from west to east, in travel order. A detour to a stop can visit a cell twice.
    foundation::Array<plan_format::PlanPoint> Route;
    /// Road cells of the tile in row order.
    foundation::Array<RegionRoad> Roads;
    /// Parcels whose identity cell lies in the tile.
    foundation::Array<RegionLot> Lots;
};

/// @brief Decode and verify the bytes of one tile product.
/// @param bytes A complete product, including its trailing digest.
/// @param outTile Replaced only on success.
/// @return False for more than MAX_REGION_TILE_BYTES, another schema, truncated or trailing bytes, a digest mismatch,
///         a cell outside the region, a broken route, or an allocation failure.
[[nodiscard]] bool TryDecodeRegionTile(foundation::BorrowedView<const uint8> bytes, RegionTile& outTile) noexcept;
} // namespace ludus::content::region_tiles
