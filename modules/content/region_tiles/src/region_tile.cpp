#include <ludus/content/region_tiles/region_tile.h>

#include <ludus/content/content.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::region_tiles
{
namespace
{
using foundation::BorrowedView;
using foundation::StaticArray;
using namespace plan_format;

static_assert(REGION_TILE_DIGEST_BYTES == sizeof(Digest::Data));

/// Reads records in order. A failed read consumes nothing.
class Cursor final
{
public:
    explicit Cursor(BorrowedView<const uint8> bytes) noexcept : mBytes(bytes) {}

    template <typename RecordType>
    [[nodiscard]] bool TryRead(RecordType& outRecord) noexcept
    {
        return TryDecodeRecord(mBytes, outRecord) == true && trySkip(GetRecordBytes<RecordType>()) == true;
    }
    template <foundation::UnsignedInteger CountType>
    [[nodiscard]] bool TryReadCount(CountType& outCount) noexcept
    {
        return foundation::TryReadLittleEndian(mBytes, outCount) == true && trySkip(sizeof(CountType)) == true;
    }
    [[nodiscard]] LUDUS_INLINE usize GetRemainingSize() const noexcept
    {
        return mBytes.GetSize();
    }

private:
    [[nodiscard]] bool trySkip(usize size) noexcept
    {
        mBytes = {mBytes.GetDataOrNull() + size, mBytes.GetSize() - size};
        return true;
    }

    BorrowedView<const uint8> mBytes;
};

[[nodiscard]] bool IsHome(const RegionTileHeader& header, PlanPoint point) noexcept
{
    return point.X / header.CellsPerSide == header.Tile && point.Z < header.CellsPerSide;
}

[[nodiscard]] bool TryReadHeader(Cursor& inoutCursor, RegionTileHeader& outHeader) noexcept
{
    return inoutCursor.TryRead(outHeader) == true && outHeader.Schema == REGION_TILE_SCHEMA && outHeader.Region != 0 &&
           outHeader.CellsPerSide != 0 && outHeader.TileCount <= MAX_REGION_TILES &&
           outHeader.Tile < outHeader.TileCount &&
           uint32{outHeader.TileCount} * outHeader.CellsPerSide <= MAX_PLAN_AXIS &&
           (outHeader.EntryInterface == 0) == (outHeader.Tile == 0) &&
           (outHeader.ExitInterface == 0) == (outHeader.Tile + 1U == outHeader.TileCount);
}

[[nodiscard]] bool
TryReadRoute(Cursor& inoutCursor, const RegionTileHeader& header, foundation::Array<PlanPoint>& outRoute) noexcept
{
    uint16 count = 0;
    if (inoutCursor.TryReadCount(count) == false || count == 0 ||
        count * REGION_CELL_RECORD_BYTES > inoutCursor.GetRemainingSize() || outRoute.TryResize(count) == false)
    {
        return false;
    }
    for (usize i = 0; i < count; ++i)
    {
        RegionCellRecord record;
        if (inoutCursor.TryRead(record) == false || IsHome(header, record.At) == false ||
            (i != 0 && GetRegionLink(outRoute[i - 1], record.At) == 0))
        {
            return false;
        }
        outRoute[i] = record.At;
    }
    // A road that crosses a boundary reaches the tile's edge column.
    return (header.EntryInterface == 0 || outRoute.GetFirst().X == header.Tile * header.CellsPerSide) &&
           (header.ExitInterface == 0 || outRoute.GetLast().X + 1U == (header.Tile + 1U) * header.CellsPerSide);
}

[[nodiscard]] bool TryReadRoads(Cursor& inoutCursor, const RegionTileHeader& header, RegionTile& inoutTile) noexcept
{
    uint16 count = 0;
    if (inoutCursor.TryReadCount(count) == false ||
        count > static_cast<usize>(header.CellsPerSide) * header.CellsPerSide ||
        inoutTile.Roads.TryResize(count) == false)
    {
        return false;
    }
    StaticArray<uint8, MAX_PLAN_CELLS> kinds{};
    for (usize i = 0; i < count; ++i)
    {
        RegionRoadRecord record;
        if (inoutCursor.TryRead(record) == false || IsHome(header, record.At) == false ||
            record.Links > REGION_LINK_ALL || record.Kinds == 0 || record.Kinds > REGION_ROAD_ALL ||
            (i != 0 && inoutTile.Roads[i - 1].Identity.Slot >= GetPlanSlot(record.At)))
        {
            return false;
        }
        RegionRoad& road = inoutTile.Roads[i];
        road.Identity = {header.Region, 0, GetPlanSlot(record.At)};
        road.At = record.At;
        road.Links = record.Links;
        road.IsThrough = (record.Kinds & REGION_ROAD_THROUGH) != 0;
        road.IsStreet = (record.Kinds & REGION_ROAD_STREET) != 0;
        kinds[road.Identity.Slot] = record.Kinds;
    }
    for (const PlanPoint point : inoutTile.Route)
    {
        if ((kinds[GetPlanSlot(point)] & REGION_ROAD_THROUGH) == 0)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool TryReadLot(Cursor& inoutCursor, const RegionTileHeader& header, RegionLot& outLot) noexcept
{
    RegionLotRecord record;
    if (inoutCursor.TryRead(record) == false || record.Use > static_cast<uint8>(RegionLotUse::Interior) ||
        record.Slot >= MAX_PLAN_CELLS || IsHome(header, GetPlanPoint(record.Slot)) == false || record.CellCount == 0 ||
        record.CellCount > MAX_PLAN_CELLS || (record.Assignment != 0) != (record.Style != 0) ||
        outLot.Cells.TryResize(record.CellCount) == false)
    {
        return false;
    }
    outLot.Identity = {header.Region, record.Block, record.Slot};
    outLot.Use = static_cast<RegionLotUse>(record.Use);
    outLot.Street = record.Street;
    outLot.Frontage = record.Frontage;
    outLot.Assignment = record.Assignment;
    outLot.Style = record.Style;
    bool hasIdentity = false;
    for (usize i = 0; i < record.CellCount; ++i)
    {
        RegionCellRecord cell;
        if (inoutCursor.TryRead(cell) == false || cell.At.X >= header.TileCount * header.CellsPerSide ||
            cell.At.Z >= header.CellsPerSide || (i != 0 && GetPlanSlot(outLot.Cells[i - 1]) >= GetPlanSlot(cell.At)))
        {
            return false;
        }
        outLot.Cells[i] = cell.At;
        hasIdentity = hasIdentity == true || GetPlanSlot(cell.At) == record.Slot;
    }
    return hasIdentity == true && (outLot.Use == RegionLotUse::Buildable) == (outLot.Street != 0);
}

[[nodiscard]] bool TryReadTile(Cursor& inoutCursor, RegionTile& outTile) noexcept
{
    RegionTileHeader header;
    if (TryReadHeader(inoutCursor, header) == false || TryReadRoute(inoutCursor, header, outTile.Route) == false ||
        TryReadRoads(inoutCursor, header, outTile) == false)
    {
        return false;
    }
    outTile.Region = header.Region;
    outTile.Tile = header.Tile;
    outTile.CellsPerSide = header.CellsPerSide;
    outTile.EntryInterface = header.EntryInterface;
    outTile.ExitInterface = header.ExitInterface;
    uint8 count = 0;
    if (inoutCursor.TryReadCount(count) == false || count > MAX_REGION_LOTS || outTile.Lots.TryResize(count) == false)
    {
        return false;
    }
    for (usize i = 0; i < count; ++i)
    {
        if (TryReadLot(inoutCursor, header, outTile.Lots[i]) == false ||
            (i != 0 && outTile.Lots[i - 1].Identity.Slot >= outTile.Lots[i].Identity.Slot))
        {
            return false;
        }
    }
    return inoutCursor.GetRemainingSize() == 0;
}
} // namespace

bool TryDecodeRegionTile(BorrowedView<const uint8> bytes, RegionTile& outTile) noexcept
{
    if (bytes.IsValid() == false || bytes.GetSize() < REGION_TILE_DIGEST_BYTES ||
        bytes.GetSize() > MAX_REGION_TILE_BYTES)
    {
        return false;
    }
    const usize size = bytes.GetSize() - REGION_TILE_DIGEST_BYTES;
    const Digest digest = Hash({bytes.GetDataOrNull(), size});
    for (usize i = 0; i < REGION_TILE_DIGEST_BYTES; ++i)
    {
        if (bytes[size + i] != digest.Data[i])
        {
            return false;
        }
    }
    RegionTile tile;
    Cursor cursor({bytes.GetDataOrNull(), size});
    if (TryReadTile(cursor, tile) == false)
    {
        return false;
    }
    outTile = foundation::Move(tile);
    return true;
}
} // namespace ludus::content::region_tiles
