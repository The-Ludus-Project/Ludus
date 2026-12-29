#pragma once

// Cooked tiles of a regional plan. The planner writes these records and the runtime reads them; neither owns them.
//
// A tile is little-endian without padding, in this order:
//   1. One RegionTileHeader.
//   2. uint16 count, then that many RegionCellRecord: the through road in travel order.
//   3. uint16 count, then that many RegionRoadRecord in ascending slot order.
//   4. uint8 count, then that many lots in ascending slot order: a RegionLotRecord followed by its CellCount
//      RegionCellRecord in ascending slot order.
//   5. The SHA-256 digest of everything before it, REGION_TILE_DIGEST_BYTES long.
//
// Each record names its fields once, in VisitFields. Widths and both codecs follow from that list, so host padding and
// byte order never reach a file.

#include <ludus/foundation/base/core.h>

#include <ludus/content/plan_format/plan_cell.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/byte_order.hpp>

namespace ludus::content::plan_format
{
/// Layout version of a cooked tile.
inline constexpr uint32 REGION_TILE_SCHEMA = 1;
/// Most tiles in one region. They form a strip along +X.
inline constexpr usize MAX_REGION_TILES = 4;
/// Most lots and interior parcels of one block.
inline constexpr usize MAX_REGION_LOTS = 64;
/// Bytes of the trailing digest.
inline constexpr usize REGION_TILE_DIGEST_BYTES = 32;
/// Largest admitted cooked tile.
inline constexpr usize MAX_REGION_TILE_BYTES = usize{64} * 1024;

/// Road link flag: the road or street continues along +X.
inline constexpr uint8 REGION_LINK_EAST = 1;
/// Road link flag: the road or street continues along +Z.
inline constexpr uint8 REGION_LINK_SOUTH = 2;
/// Road link flag: the road or street continues along -X.
inline constexpr uint8 REGION_LINK_WEST = 4;
/// Road link flag: the road or street continues along -Z.
inline constexpr uint8 REGION_LINK_NORTH = 8;
/// Every road link flag.
inline constexpr uint8 REGION_LINK_ALL = REGION_LINK_EAST | REGION_LINK_SOUTH | REGION_LINK_WEST | REGION_LINK_NORTH;

/// Road kind flag: the through road uses the cell.
inline constexpr uint8 REGION_ROAD_THROUGH = 1;
/// Road kind flag: the cell belongs to the authored street.
inline constexpr uint8 REGION_ROAD_STREET = 2;
/// Every road kind flag.
inline constexpr uint8 REGION_ROAD_ALL = REGION_ROAD_THROUGH | REGION_ROAD_STREET;

/// @brief What a parcel is for.
enum class RegionLotUse : uint8
{
    /// A lot with enough street frontage to build on.
    Buildable,
    /// Land without the required frontage that the author admitted as an interior.
    Interior,
};

/// @brief The link from one cell to a neighbor.
/// @param from The cell that holds the link.
/// @param to The cell it leads to.
/// @return A REGION_LINK_* flag, or zero when the cells are not neighbors.
[[nodiscard]] constexpr uint8 GetRegionLink(PlanPoint from, PlanPoint to) noexcept
{
    if (from.Z == to.Z)
    {
        return from.X + 1 == to.X ? REGION_LINK_EAST : (to.X + 1 == from.X ? REGION_LINK_WEST : uint8{0});
    }
    if (from.X == to.X)
    {
        return from.Z + 1 == to.Z ? REGION_LINK_SOUTH : (to.Z + 1 == from.Z ? REGION_LINK_NORTH : uint8{0});
    }
    return 0;
}

/// @brief Fixed fields at the start of a tile.
struct RegionTileHeader final
{
    /// REGION_TILE_SCHEMA.
    uint32 Schema = 0;
    /// Nonzero ID of the region.
    uint32 Region = 0;
    /// Position in the strip, counted from the west.
    uint16 Tile = 0;
    /// Tiles in the strip, up to MAX_REGION_TILES.
    uint16 TileCount = 0;
    /// Tile edge in cells. TileCount times CellsPerSide is at most MAX_PLAN_AXIS.
    uint16 CellsPerSide = 0;
    /// Interface on the western boundary; zero only for the first tile.
    uint16 EntryInterface = 0;
    /// Interface on the eastern boundary; zero only for the last tile.
    uint16 ExitInterface = 0;

    /// Pass every field to a visitor in file order.
    template <typename SelfType, typename VisitorType>
    static constexpr void VisitFields(SelfType& inoutSelf, const VisitorType& visit) noexcept
    {
        visit(inoutSelf.Schema);
        visit(inoutSelf.Region);
        visit(inoutSelf.Tile);
        visit(inoutSelf.TileCount);
        visit(inoutSelf.CellsPerSide);
        visit(inoutSelf.EntryInterface);
        visit(inoutSelf.ExitInterface);
    }
};

/// @brief One cell, relative to the region's first cell.
struct RegionCellRecord final
{
    /// The cell.
    PlanPoint At;

    /// Pass every field to a visitor in file order.
    template <typename SelfType, typename VisitorType>
    static constexpr void VisitFields(SelfType& inoutSelf, const VisitorType& visit) noexcept
    {
        visit(inoutSelf.At.X);
        visit(inoutSelf.At.Z);
    }
};

/// @brief One road cell.
struct RegionRoadRecord final
{
    /// The cell.
    PlanPoint At;
    /// REGION_LINK_* flags.
    uint8 Links = 0;
    /// REGION_ROAD_* flags; never zero.
    uint8 Kinds = 0;

    /// Pass every field to a visitor in file order.
    template <typename SelfType, typename VisitorType>
    static constexpr void VisitFields(SelfType& inoutSelf, const VisitorType& visit) noexcept
    {
        visit(inoutSelf.At.X);
        visit(inoutSelf.At.Z);
        visit(inoutSelf.Links);
        visit(inoutSelf.Kinds);
    }
};

/// @brief One parcel, followed by its cells.
struct RegionLotRecord final
{
    /// ID of the block.
    uint16 Block = 0;
    /// GetPlanSlot of the parcel's identity cell.
    uint16 Slot = 0;
    /// A RegionLotUse value.
    uint8 Use = 0;
    /// The street it fronts; zero only for an interior.
    uint16 Street = 0;
    /// Cell edges shared with the street.
    uint16 Frontage = 0;
    /// The bound assignment, or zero.
    uint16 Assignment = 0;
    /// The assigned style; zero only without an assignment.
    uint16 Style = 0;
    /// Cells that follow, 1 through MAX_PLAN_CELLS.
    uint16 CellCount = 0;

    /// Pass every field to a visitor in file order.
    template <typename SelfType, typename VisitorType>
    static constexpr void VisitFields(SelfType& inoutSelf, const VisitorType& visit) noexcept
    {
        visit(inoutSelf.Block);
        visit(inoutSelf.Slot);
        visit(inoutSelf.Use);
        visit(inoutSelf.Street);
        visit(inoutSelf.Frontage);
        visit(inoutSelf.Assignment);
        visit(inoutSelf.Style);
        visit(inoutSelf.CellCount);
    }
};

/// @brief Serialized width of a record: the sum of its field widths.
/// @return Bytes.
template <typename RecordType>
[[nodiscard]] consteval usize GetRecordBytes() noexcept
{
    const RecordType record;
    usize size = 0;
    RecordType::VisitFields(record, [&]<typename FieldType>(const FieldType&) noexcept { size += sizeof(FieldType); });
    return size;
}

/// Bytes of one RegionTileHeader.
inline constexpr usize REGION_TILE_HEADER_BYTES = GetRecordBytes<RegionTileHeader>();
/// Bytes of one RegionCellRecord.
inline constexpr usize REGION_CELL_RECORD_BYTES = GetRecordBytes<RegionCellRecord>();
/// Bytes of one RegionRoadRecord.
inline constexpr usize REGION_ROAD_RECORD_BYTES = GetRecordBytes<RegionRoadRecord>();
/// Bytes of one RegionLotRecord, without its cells.
inline constexpr usize REGION_LOT_RECORD_BYTES = GetRecordBytes<RegionLotRecord>();

static_assert(REGION_TILE_HEADER_BYTES == 18 && REGION_CELL_RECORD_BYTES == 4 && REGION_ROAD_RECORD_BYTES == 6 &&
                  REGION_LOT_RECORD_BYTES == 15,
              "A changed record needs a new REGION_TILE_SCHEMA");

/// @brief Write a record's fields.
/// @param record The record.
/// @param outBytes At least GetRecordBytes of the record. Later bytes are untouched.
/// @return False, with nothing written, when the view is invalid or too short.
template <typename RecordType>
[[nodiscard]] constexpr bool TryEncodeRecord(const RecordType& record,
                                             foundation::BorrowedView<uint8> outBytes) noexcept
{
    if (outBytes.IsValid() == false || outBytes.GetSize() < GetRecordBytes<RecordType>())
    {
        return false;
    }
    usize offset = 0;
    bool isOk = true;
    RecordType::VisitFields(record, [&]<typename FieldType>(const FieldType& field) noexcept {
        isOk =
            foundation::TryWriteLittleEndian(field, {outBytes.GetDataOrNull() + offset, sizeof(FieldType)}) == true &&
            isOk == true;
        offset += sizeof(FieldType);
    });
    return isOk;
}

/// @brief Read a record's fields. Values are not checked against the limits above.
/// @param bytes At least GetRecordBytes of the record.
/// @param outRecord Replaced only on success.
/// @return False when the view is invalid or too short.
template <typename RecordType>
[[nodiscard]] constexpr bool TryDecodeRecord(foundation::BorrowedView<const uint8> bytes,
                                             RecordType& outRecord) noexcept
{
    if (bytes.IsValid() == false || bytes.GetSize() < GetRecordBytes<RecordType>())
    {
        return false;
    }
    RecordType record;
    usize offset = 0;
    bool isOk = true;
    RecordType::VisitFields(record, [&]<typename FieldType>(FieldType& outField) noexcept {
        isOk = foundation::TryReadLittleEndian(
                   foundation::BorrowedView<const uint8>{bytes.GetDataOrNull() + offset, sizeof(FieldType)},
                   outField) == true &&
               isOk == true;
        offset += sizeof(FieldType);
    });
    if (isOk == true)
    {
        outRecord = record;
    }
    return isOk;
}
} // namespace ludus::content::plan_format
